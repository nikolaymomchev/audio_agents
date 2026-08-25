/*
    Checks for the agent layer that need no network and no API key: the wire
    format, the tool surface, and the band allocator.

    The allocator is the part worth testing hardest. Its failure mode is not a
    crash — it is four overlapping bells stacked on one region after a three-turn
    conversation, which looks like the model being stupid and is actually us.
*/

#include "agent/BandAllocator.h"
#include "agent/Analysis.h"
#include "agent/SystemPrompt.h"
#include "agent/ChatAgent.h"
#include "agent/LlmClient.h"
#include "agent/OpenAiWire.h"
#include "agent/AnthropicWire.h"
#include "agent/Message.h"
#include "agent/Tools.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <string>

using namespace aa;
using namespace aa::agent;

namespace
{
    int checksRun    = 0;
    int checksFailed = 0;

    void check (bool condition, const std::string& what)
    {
        ++checksRun;

        if (! condition)
        {
            ++checksFailed;
            std::printf ("  FAIL  %s\n", what.c_str());
        }
    }

    void checkEqual (int actual, int expected, const std::string& what)
    {
        ++checksRun;

        if (actual != expected)
        {
            ++checksFailed;
            std::printf ("  FAIL  %s: expected %d, got %d\n", what.c_str(), expected, actual);
        }
    }

    void checkClose (double actual, double expected, double tolerance, const std::string& what)
    {
        ++checksRun;

        if (std::abs (actual - expected) > tolerance)
        {
            ++checksFailed;
            std::printf ("  FAIL  %s: expected %.3f, got %.3f\n", what.c_str(), expected, actual);
        }
    }

    int enabledBandCount (const BandStates& bands)
    {
        int count = 0;

        for (const auto& band : bands)
            if (band.enabled)
                ++count;

        return count;
    }

    //==========================================================================
    /** Stands in for the parameter tree, so the tools can be driven without an
        AudioProcessor.
    */
    struct FakeEq final : EqAccess,
                          DynamicsAccess,
                          PluginAccess
    {
        /** What a tool call is run against. One fake implements all three seams,
            the same way the parameter tree does on the plugin side.
        */
        ToolContext context() noexcept { return { *this, *this, *this }; }

        DynamicsState dynamics {};

        DynamicsState readDynamics() const override                   { return dynamics; }
        void          writeDynamics (const DynamicsState& d) override { dynamics = d; }

        BandStates              bands {};
        bool                    bypassed      = false;
        std::vector<BandStates> undoStack;
        int                     autoGainCalls = 0;
        BandStates              held {};
        int                     holdCalls     = 0;

        BandStates readBands() const override                 { return bands; }
        void       writeBand (int i, const BandState& s) override { bands[static_cast<size_t> (i)] = s; }

        bool isBypassed() const override    { return bypassed; }
        void setBypassed (bool b) override  { bypassed = b; }

        void snapshotForUndo() override     { undoStack.push_back (bands); }

        bool undoLastMove() override
        {
            if (undoStack.empty())
                return false;

            bands = undoStack.back();
            undoStack.pop_back();
            return true;
        }

        /** The A/B reference: what the curve looked like before the last move. */
        void holdComparisonState() override { held = bands; ++holdCalls; }

        void applyAutoGain() override { ++autoGainCalls; }

        /** Stands in for the capture buffer. The numbers are arbitrary but
            distinct, so a test can tell the pre-EQ measurement from the post-EQ
            one, and the age can be moved to check what gets said about it.
        */
        bool  audioCaptured = true;
        bool  live          = true;
        float ageSeconds    = 0.0f;
        float postLevelDb   = -20.0f;
        float preLevelDb    = -14.0f;

        AnalysisSnapshot measureAnalysis (bool preChain) const override
        {
            AnalysisSnapshot snapshot;
            snapshot.hasAudio = audioCaptured;

            if (! audioCaptured)
                return snapshot;

            snapshot.averageDb.fill (preChain ? preLevelDb : postLevelDb);
            snapshot.peakDb  .fill ((preChain ? preLevelDb : postLevelDb) + 6.0f);

            snapshot.crestDb             = 12.0f;
            snapshot.loudnessLufs        = -14.0f;
            snapshot.transientsPerSecond = 4.0f;
            snapshot.capturedSeconds     = 10.0f;
            snapshot.isLive              = live;
            snapshot.secondsSinceCapture = ageSeconds;

            return snapshot;
        }
    };

    juce::var parseInput (const juce::String& json)
    {
        return juce::JSON::parse (json);
    }
}

//==============================================================================
int main()
{
    // Restoring agent state broadcasts a change, which needs a message thread
    // to broadcast on.
    juce::ScopedJuceInitialiser_GUI juceInitialiser;

    std::printf ("Agent checks\n");

    //--- Regions and shapes ---------------------------------------------------
    {
        check (regionCentreHz ("air") > 10000.0f, "air is up top");
        check (regionCentreHz ("sub") < 60.0f, "sub is down low");
        checkClose (regionCentreHz ("nonsense"), 0.0, 1.0e-6, "an unknown region resolves to nothing");

        float previous = 0.0f;

        for (const auto& region : regions())
        {
            check (region.centreHz > previous,
                   std::string ("regions ascend in frequency (") + region.name + ")");
            previous = region.centreHz;
        }

        dsp::BandType type {};
        check (shapeFromName ("high_shelf", type) && type == dsp::BandType::highShelf, "high_shelf parses");
        check (! shapeFromName ("bandpass", type), "an unknown shape is rejected");
    }

    //--- The allocator: folding ----------------------------------------------
    {
        // The flagship case. "A bit more air", three times, must grow one shelf.
        BandStates bands {};

        MoveRequest air;
        air.frequencyHz = regionCentreHz ("air");
        air.shape       = dsp::BandType::highShelf;
        air.gainDb      = 1.5f;

        auto first = BandAllocator::allocate (bands, air);
        check (first.outcome == Allocation::Outcome::claimed, "the first air move claims a slot");
        bands[static_cast<size_t> (first.band)] = first.result;

        auto second = BandAllocator::allocate (bands, air);
        check (second.outcome == Allocation::Outcome::folded, "the second air move folds in");
        checkEqual (second.band, first.band, "and lands on the same band");
        checkClose (second.result.gainDb, 3.0, 0.01, "gains add");
        bands[static_cast<size_t> (second.band)] = second.result;

        auto third = BandAllocator::allocate (bands, air);
        bands[static_cast<size_t> (third.band)] = third.result;
        checkClose (third.result.gainDb, 4.5, 0.01, "and keep adding");

        checkEqual (enabledBandCount (bands), 1, "three air moves leave exactly one band enabled");

        // A negative move folds too, which is what makes "a bit less than that" work.
        MoveRequest less = air;
        less.gainDb = -2.0f;

        auto fourth = BandAllocator::allocate (bands, less);
        check (fourth.outcome == Allocation::Outcome::folded, "a reduction folds into the same band");
        checkClose (fourth.result.gainDb, 2.5, 0.01, "and subtracts");
    }

    //--- The allocator: what must NOT fold ------------------------------------
    {
        BandStates bands {};
        bands[6] = { true, dsp::BandType::highShelf, 13000.0f, 3.0f, 0.707f };

        MoveRequest presence;
        presence.frequencyHz = regionCentreHz ("presence");
        presence.shape       = dsp::BandType::bell;
        presence.gainDb      = 2.0f;

        const auto allocation = BandAllocator::allocate (bands, presence);
        check (allocation.outcome == Allocation::Outcome::claimed, "a distant region claims its own band");
        check (allocation.band != 6, "and does not touch the air shelf");

        // Same region, different shape: a bell at 13k must not fold into a shelf at
        // 13k, because they are different gestures on the curve.
        MoveRequest bellAtAir;
        bellAtAir.frequencyHz = 13000.0f;
        bellAtAir.shape       = dsp::BandType::bell;
        bellAtAir.gainDb      = 2.0f;

        check (BandAllocator::allocate (bands, bellAtAir).outcome == Allocation::Outcome::claimed,
               "a different shape at the same frequency does not fold");

        // A low cut and a high cut are both cuts, and must stay apart.
        BandStates cuts {};

        MoveRequest lowCut;
        lowCut.frequencyHz = regionCentreHz ("mud");
        lowCut.shape       = dsp::BandType::bell;
        lowCut.gainDb      = -3.0f;

        MoveRequest highCut;
        highCut.frequencyHz = regionCentreHz ("brilliance");
        highCut.shape       = dsp::BandType::bell;
        highCut.gainDb      = -3.0f;

        auto a = BandAllocator::allocate (cuts, lowCut);
        cuts[static_cast<size_t> (a.band)] = a.result;
        auto b = BandAllocator::allocate (cuts, highCut);
        cuts[static_cast<size_t> (b.band)] = b.result;

        check (a.band != b.band, "a low cut and a high cut land on different bands");
        checkEqual (enabledBandCount (cuts), 2, "and both are enabled");
    }

    //--- The allocator: slot choice, reuse, refusal ---------------------------
    {
        BandStates bands {};

        MoveRequest sub;
        sub.frequencyHz = 45.0f;
        sub.shape       = dsp::BandType::lowShelf;
        sub.gainDb      = 2.0f;

        // Slot 0 sits at 30 Hz by default, which is nearer 45 Hz in octaves than
        // slot 1 at 100 Hz. Its default type does not matter: every slot is
        // type-changeable, which is the whole point of the eight-identical-slots
        // layout.
        const auto allocation = BandAllocator::allocate (bands, sub);
        checkEqual (allocation.band, 0, "a 45 Hz move takes the slot whose home is nearest in octaves");
        check (allocation.result.type == dsp::BandType::lowShelf, "and becomes the requested shape");

        // Clamping: the agent's ceiling is tighter than the UI's.
        MoveRequest huge;
        huge.frequencyHz = 1000.0f;
        huge.shape       = dsp::BandType::bell;
        huge.gainDb      = 40.0f;

        const auto clamped = BandAllocator::allocate (bands, huge);
        check (clamped.wasClamped, "an absurd gain is clamped");
        checkClose (clamped.result.gainDb, BandAllocator::maximumMoveDb, 0.01, "to the per-move ceiling");

        // Fill every band with something audible, then ask for one more.
        BandStates full {};

        for (int i = 0; i < dsp::EqModule::numBands; ++i)
            full[static_cast<size_t> (i)] = { true, dsp::BandType::bell,
                                              100.0f * static_cast<float> (i + 1), 6.0f, 1.0f };

        MoveRequest another;
        another.frequencyHz = 15000.0f;
        another.shape       = dsp::BandType::bell;
        another.gainDb      = 3.0f;

        check (BandAllocator::allocate (full, another).isRefusal(),
               "a full EQ refuses rather than trampling a band");

        // One band doing nothing is fair game.
        full[3].gainDb = 0.2f;

        const auto reuse = BandAllocator::allocate (full, another);
        check (reuse.outcome == Allocation::Outcome::reused, "a band at 0.2 dB is spare");
        checkEqual (reuse.band, 3, "and it is the one that gets reused");
    }

    //--- Tools ----------------------------------------------------------------
    {
        FakeEq eq;

        const auto result = executeTool ("adjust_eq", parseInput (R"({
            "moves": [
                { "region": "air", "shape": "high_shelf", "gain_db": 1.5 },
                { "region": "mud", "shape": "bell", "gain_db": -2.5, "q": 1.4 }
            ],
            "rationale": "Lift the top, clear the middle."
        })"), eq.context());

        check (! result.isError, "a two-move call succeeds");
        check (result.changedParameters, "and reports that it changed something");
        checkEqual (enabledBandCount (eq.bands), 2, "two moves in one call land on two bands");
        checkEqual (eq.autoGainCalls, 1, "auto gain runs once for the whole call");
        checkEqual (static_cast<int> (eq.undoStack.size()), 1, "and one undo snapshot covers it");
        checkEqual (eq.holdCalls, 1, "and one A/B hold, taken at the same instant");
        check (enabledBandCount (eq.held) == 0,
               "the held curve is the one from before the call, not after it");
        check (result.chipLabel.contains ("air") && result.chipLabel.contains ("mud"),
               "the chip names both moves");

        // Undo takes back the whole gesture, not one band of it.
        check (eq.undoLastMove(), "undo succeeds");
        checkEqual (enabledBandCount (eq.bands), 0, "and takes back both moves at once");
    }

    {
        FakeEq eq;

        check (executeTool ("adjust_eq", parseInput (R"({"moves": [], "rationale": "x"})"), eq.context()).isError,
               "an empty move list is an error");

        check (executeTool ("adjust_eq", parseInput (
                   R"({"moves":[{"region":"nowhere","shape":"bell","gain_db":3}],"rationale":"x"})"), eq.context()).isError,
               "an unknown region is an error rather than a crash");

        check (executeTool ("adjust_eq", parseInput (
                   R"({"moves":[{"region":"air","shape":"comb","gain_db":3}],"rationale":"x"})"), eq.context()).isError,
               "an unknown shape is an error rather than a crash");

        check (executeTool ("undo_last_move", juce::var(), eq.context()).isError,
               "undo with nothing to undo is an error the model can read");

        check (executeTool ("no_such_tool", juce::var(), eq.context()).isError, "an unknown tool is an error");

        // center_hz overrides the region, which is what "cut at 3 kHz exactly" needs.
        executeTool ("adjust_eq", parseInput (
            R"({"moves":[{"region":"mid","center_hz":3000,"shape":"bell","gain_db":-3}],"rationale":"x"})"), eq.context());

        bool found = false;

        for (const auto& band : eq.bands)
            if (band.enabled && std::abs (band.frequencyHz - 3000.0f) < 1.0f)
                found = true;

        check (found, "center_hz overrides the region's centre");

        executeTool ("set_bypass", parseInput (R"({"bypassed": true})"), eq.context());
        check (eq.bypassed, "set_bypass works");
        check (describeCurrentSettings (eq.context()).contains ("bypassed"), "and the settings summary says so");
    }

    //--- adjust_dynamics ------------------------------------------------------
    {
        /*
            The compressor's tool is absolute where the EQ's is additive, which is
            the single most consequential difference between the two and the one a
            model is most likely to get wrong. These checks are about that: values
            replace, omissions are left alone, and a call that changes nothing is
            an error rather than a quiet success.
        */
        FakeEq eq;

        check (describeCurrentSettings (eq.context()).contains ("Compressor: off"),
               "the compressor starts off, and the settings say so");

        const auto first = executeTool ("adjust_dynamics", parseInput (
            R"({"threshold_db": -24, "ratio": 3, "rationale": "levelling the vocal"})"), eq.context());

        check (! first.isError, "a dynamics move succeeds");
        checkClose (eq.dynamics.thresholdDb, -24.0, 0.01, "the threshold is set");
        checkClose (eq.dynamics.ratio, 3.0, 0.01, "and the ratio");
        check (eq.dynamics.enabled, "and setting anything switches the compressor on");
        check (first.content.contains ("switched on"), "which the model is told about");
        check (first.chipLabel.isNotEmpty(), "a dynamics move leaves a chip");

        checkEqual (static_cast<int> (eq.undoStack.size()), 1, "and takes one undo snapshot");
        checkEqual (eq.holdCalls, 1, "and anchors one A/B hold");

        // Absolute, and only what was named: the second call must not disturb the
        // threshold the first one set.
        const auto second = executeTool ("adjust_dynamics", parseInput (
            R"({"attack_ms": 30, "rationale": "letting the transient through"})"), eq.context());

        check (! second.isError, "a second move succeeds");
        checkClose (eq.dynamics.attackMs, 30.0, 0.01, "the attack is set");
        checkClose (eq.dynamics.thresholdDb, -24.0, 0.01,
                    "and the threshold it did not mention is left where it was");
        checkClose (eq.dynamics.ratio, 3.0, 0.01, "as is the ratio");

        // Out of range is clamped and reported, not refused: the intent is clear
        // even when the number is not reachable.
        const auto clamped = executeTool ("adjust_dynamics", parseInput (
            R"({"ratio": 100, "rationale": "squash it"})"), eq.context());

        check (! clamped.isError, "an out-of-range value is not an error");
        checkClose (eq.dynamics.ratio, 20.0, 0.01, "it is clamped to the range");
        check (clamped.content.contains ("outside the range"), "and the clamp is reported");

        // A tool call that would change nothing is worse than an error, because
        // the model believes it worked.
        check (executeTool ("adjust_dynamics", parseInput (R"({"rationale": "x"})"), eq.context()).isError,
               "a call with no parameters is an error");

        check (executeTool ("adjust_dynamics", parseInput (
                   R"({"threshold_db": "quite low", "rationale": "x"})"), eq.context()).isError,
               "and so is a threshold that is not a number");

        checkClose (eq.dynamics.ratio, 20.0, 0.01,
                    "a rejected call leaves the settings alone");

        // Switching off must not need every other parameter resent.
        const auto off = executeTool ("adjust_dynamics", parseInput (
            R"({"enabled": false, "rationale": "back to flat"})"), eq.context());

        check (! off.isError && ! eq.dynamics.enabled, "enabled false switches it off");
        checkClose (eq.dynamics.ratio, 20.0, 0.01, "without disturbing its settings");

        check (describeCurrentSettings (eq.context()).contains ("Compressor: off"),
               "and the settings say so again");

        // Zero is the one out-of-range value that means something.
        executeTool ("adjust_dynamics", parseInput (
            R"({"sidechain_hp_hz": 0, "rationale": "no need"})"), eq.context());

        checkClose (eq.dynamics.sidechainHpHz, 0.0, 0.01, "a sidechain of 0 means off");

        executeTool ("adjust_dynamics", parseInput (
            R"({"sidechain_hp_hz": 80, "rationale": "keep the kick out of it"})"), eq.context());

        checkClose (eq.dynamics.sidechainHpHz, 80.0, 0.01, "and a real frequency is kept");

        check (describeCurrentSettings (eq.context()).contains ("sidechain high-pass"),
               "which the settings summary mentions");

        // No auto-gain on a dynamics move: the trim it computes is derived from the
        // EQ curve alone, so calling it here would be a no-op dressed as one.
        checkEqual (eq.autoGainCalls, 0, "a dynamics move does not touch the auto gain");
    }

    //--- Analysis: the fold, the table, the tool ------------------------------
    {
        /*
            These numbers become sentences the model reasons from - "8 kHz is
            sitting 9 dB below your 4 kHz" - so the fold has to put energy in the
            band it actually belongs to. A shift of one band here is the model
            confidently cutting the wrong region.
        */
        constexpr int   displayBands = 48;
        constexpr float lowestHz     = 20.0f;
        constexpr float highestHz    = 20000.0f;

        auto displayCentre = [=] (int index)
        {
            const auto proportion = (static_cast<float> (index) + 0.5f) / static_cast<float> (displayBands);
            return lowestHz * std::pow (highestHz / lowestHz, proportion);
        };

        std::array<float, displayBands> levels {};
        levels.fill (-60.0f);

        // A peak at 1 kHz, which is report band 5.
        for (int i = 0; i < displayBands; ++i)
            if (std::abs (std::log2 (displayCentre (i) / 1000.0f)) < 0.25f)
                levels[static_cast<size_t> (i)] = -20.0f;

        const auto folded = foldToReportBands (levels.data(), displayBands, lowestHz, highestHz);

        checkClose (AnalysisSnapshot::bandCentreHz (5), 1000.0, 1.0, "report band 5 is the 1 kHz octave");
        check (folded[5] > folded[4] + 15.0f && folded[5] > folded[6] + 15.0f,
               "a peak at 1 kHz lands in the 1 kHz band and not in its neighbours");
        check (folded[0] < -50.0f && folded[9] < -50.0f, "and the rest stay where they were");

        levels.fill (-30.0f);

        const auto flat = foldToReportBands (levels.data(), displayBands, lowestHz, highestHz);

        for (int band = 0; band < AnalysisSnapshot::numBands; ++band)
            checkClose (flat[static_cast<size_t> (band)], -30.0, 0.01,
                        "a flat spectrum folds to a flat table");

        // Labels: the unit is said once, and the top of the range is short.
        check (AnalysisSnapshot::bandLabel (0) == "31Hz", "the first band carries the unit");
        check (AnalysisSnapshot::bandLabel (1) == "63", "and the nominal band names are used, not rounded centres");
        check (AnalysisSnapshot::bandLabel (5) == "1k", "with kilohertz abbreviated");
        check (AnalysisSnapshot::bandLabel (9) == "16k", "up to 16k");
    }

    {
        AnalysisSnapshot snapshot;
        snapshot.hasAudio            = true;
        snapshot.isLive              = true;
        snapshot.capturedSeconds     = 10.0f;
        snapshot.averageDb.fill (-22.0f);
        snapshot.peakDb  .fill (-16.0f);
        snapshot.crestDb             = 12.4f;
        snapshot.loudnessLufs        = -14.2f;
        snapshot.transientsPerSecond = 4.2f;

        const auto table = describeAnalysis (snapshot, "post-EQ");

        check (table.contains ("31Hz -22/-16") && table.contains ("16k -22/-16"),
               "every band is in the table, average and peak");
        check (table.contains ("Crest 12.4 dB") && table.contains ("-14.2 LUFS")
                   && table.contains ("Transients 4.2/s"),
               "and the three summary numbers with it");
        check (table.contains ("playing now"), "a live measurement says so");

        // The age is what stops a stale measurement being read as the present.
        snapshot.isLive              = false;
        snapshot.secondsSinceCapture = 45.0f;

        check (describeAnalysis (snapshot, "post-EQ").contains ("45 s ago"),
               "and a stale one carries how stale it is");

        // Nothing captured is the case that decides whether this embarrasses itself.
        const auto silent = describeAnalysis (AnalysisSnapshot(), "post-EQ");

        check (silent.contains ("nothing has been captured"), "silence is stated rather than measured");
        check (! silent.contains ("-100"), "and no floor is quoted as if it were a level");
    }

    //--- The line the user reads, which must never guess -----------------------
    {
        AnalysisSnapshot snapshot;
        snapshot.hasAudio        = true;
        snapshot.capturedSeconds = 10.0f;
        snapshot.averageDb.fill (-25.0f);
        snapshot.peakDb  .fill (-19.0f);
        snapshot.loudnessLufs        = -8.0f;
        snapshot.crestDb             = 14.0f;
        snapshot.transientsPerSecond = 4.0f;

        const auto line = describeCharacter (snapshot);

        check (line.contains ("wideband"), "a flat spectrum is described as wideband");
        check (line.contains ("very loud") && line.contains ("-8.0 LUFS"),
               "the level is named and quoted");
        check (line.contains ("percussive"), "and dense hits are called percussive");

        // Narrow material, quiet, sustained.
        snapshot.averageDb.fill (-90.0f);
        snapshot.averageDb[3] = -30.0f;
        snapshot.loudnessLufs        = -40.0f;
        snapshot.crestDb             = 9.0f;
        snapshot.transientsPerSecond = 0.1f;

        const auto narrow = describeCharacter (snapshot);

        check (narrow.contains ("narrow") && narrow.contains ("250"),
               "a single occupied octave is described as narrow, and located");
        check (narrow.contains ("very quiet"), "a quiet take is called quiet");
        check (narrow.contains ("sustained"), "and one with no hits is called sustained");

        check (describeCharacter (AnalysisSnapshot()) == "nothing captured yet - play the track",
               "with nothing captured it says so rather than describing a floor");
    }

    {
        FakeEq eq;

        const auto output = executeTool ("get_analysis", juce::var(), eq.context());

        check (! output.isError, "get_analysis succeeds with no arguments");
        check (output.content.contains ("post-EQ"), "and defaults to what is leaving the plugin");
        check (output.content.contains ("-20"), "reading the captured audio through the curve");
        check (output.chipLabel.isEmpty() && ! output.changedParameters,
               "measuring is not a move, so it leaves no chip");

        const auto input = executeTool ("get_analysis", parseInput (R"({"where": "input"})"), eq.context());

        check (input.content.contains ("pre-EQ") && input.content.contains ("-14"),
               "and \"input\" reads the other side of the EQ");

        eq.audioCaptured = false;

        check (executeTool ("get_analysis", juce::var(), eq.context()).content.contains ("nothing has been captured"),
               "a track that has never played is reported as such, not as a dark mix");
    }

    // The measurement rides in the volatile half of the prompt, never the cached one.
    {
        FakeEq eq;

        check (turnContext (eq.context(), "male vocal").contains ("<analysis>"),
               "the turn context carries the analysis");
        check (! systemPrompt().contains ("Spectrum (dB FS"),
               "and the cached prefix carries none of it");
    }

    //--- Tool schemas ---------------------------------------------------------
    {
        const auto tools = toolDefinitions();
        const auto* array = tools.getArray();

        check (array != nullptr && array->size() == 6, "six tools are defined");

        bool sawAdjust    = false;
        bool sawDynamics  = false;

        for (const auto& tool : *array)
        {
            const auto name   = tool.getProperty ("name", "").toString();
            const auto schema = tool.getProperty ("input_schema", {});

            check (tool.getProperty ("description", "").toString().isNotEmpty(),
                   ("tool " + name + " has a description").toStdString());

            // strict mode requires both of these on every object in the schema.
            check (schema.hasProperty ("additionalProperties")
                       && ! static_cast<bool> (schema.getProperty ("additionalProperties", true)),
                   ("tool " + name + " sets additionalProperties false").toStdString());

            check (schema.getProperty ("required", {}).isArray(),
                   ("tool " + name + " has a required list").toStdString());

            if (name == "adjust_eq")
            {
                sawAdjust = true;

                const auto items = schema.getProperty ("properties", {})
                                         .getProperty ("moves", {})
                                         .getProperty ("items", {});

                check (! static_cast<bool> (items.getProperty ("additionalProperties", true)),
                       "the nested move schema also sets additionalProperties false");

                // Numerical bounds are unsupported under strict mode, so they must not
                // be in the schema — the ranges live in the descriptions instead.
                const auto gain = items.getProperty ("properties", {}).getProperty ("gain_db", {});
                check (! gain.hasProperty ("minimum") && ! gain.hasProperty ("maximum"),
                       "no minimum/maximum survives into a strict schema");
                check (gain.getProperty ("description", "").toString().contains ("-12"),
                       "the range is stated in the description instead");
            }

            if (name == "adjust_dynamics")
            {
                sawDynamics = true;

                const auto required = schema.getProperty ("required", {});

                // Everything except the rationale is optional, because the tool
                // sets only what it is given and leaves the rest alone.
                check (required.isArray() && required.size() == 1,
                       "adjust_dynamics requires only a rationale");

                const auto properties = schema.getProperty ("properties", {});

                for (const auto* key : { "threshold_db", "ratio", "attack_ms", "release_ms",
                                         "knee_db", "makeup_db", "sidechain_hp_hz" })
                    check (properties.hasProperty (key),
                           (juce::String ("adjust_dynamics takes ") + key).toStdString());

                // The additive/absolute split is the one thing a model can get
                // catastrophically wrong across the two tools, so both descriptions
                // have to say which they are.
                check (tool.getProperty ("description", "").toString().contains ("ABSOLUTE"),
                       "and says out loud that its values are absolute");
            }
        }

        check (sawAdjust, "adjust_eq is among them");
        check (sawDynamics, "and so is adjust_dynamics");

        // Whatever we build has to survive a round trip through JSON.
        check (juce::JSON::parse (juce::JSON::toString (tools)).isArray(),
               "the tool array serialises and parses back");
    }

    //--- Transcript round-trip ------------------------------------------------
    {
        Transcript transcript;
        transcript.push_back (Turn::userText ("a bit more room at the top"));

        Turn assistant;
        assistant.role = Role::assistant;
        assistant.content.push_back (ContentBlock::makeText ("Lifting the top end."));
        assistant.content.push_back (ContentBlock::makeToolUse ("toolu_1", "adjust_eq",
                                                                parseInput (R"({"moves":[],"rationale":"x"})")));
        assistant.content.push_back (ContentBlock::makeToolUse ("toolu_2", "get_current_settings", juce::var()));
        transcript.push_back (assistant);

        Turn results;
        results.role = Role::user;
        results.content.push_back (ContentBlock::makeToolResult ("toolu_1", "done"));
        results.content.push_back (ContentBlock::makeToolResult ("toolu_2", "failed", true));
        transcript.push_back (results);

        const auto json      = juce::JSON::toString (toStateJson (transcript));
        const auto recovered = transcriptFromStateJson (juce::JSON::parse (json));

        checkEqual (static_cast<int> (recovered.size()), 3, "every turn survives a round trip");
        check (recovered[1].hasToolUse(), "the assistant turn still has its tool calls");
        checkEqual (static_cast<int> (recovered[1].content.size()), 3, "including both of them");
        check (recovered[1].content[1].toolName == "adjust_eq", "tool names survive");
        check (recovered[2].content[1].isError, "is_error survives");

        // Two parallel results must stay in one user turn: splitting them teaches the
        // model to stop making parallel calls.
        const auto request = toAnthropicMessages (transcript);
        const auto* turns  = request.getArray();
        check (turns != nullptr && turns->size() == 3, "the request has one entry per turn");
        check ((*turns)[2].getProperty ("content", {}).getArray()->size() == 2,
               "both tool results ride in a single user message");
    }

    //--- Session state round-trip ---------------------------------------------
    {
        /*
            What get/setStateInformation carries. The transcript is only half of it:
            a session that reopens with the conversation but on the wrong provider
            cannot answer "a bit less than that" without asking for a key it was
            never going to need.
        */
        FakeEq fakeEq;
        ChatAgent saved { fakeEq.context() };

        saved.fromState (juce::JSON::parse (R"({
            "transcript": [
                {"role": "user", "content": [{"type": "text", "text": "cut the mud"}]},
                {"role": "assistant", "content": [
                    {"type": "tool_use", "id": "toolu_1", "name": "adjust_eq", "input": {"moves": []}}]},
                {"role": "user", "content": [
                    {"type": "tool_result", "tool_use_id": "toolu_1", "content": "done",
                     "chip": "mud -1.5 dB bell @ 300 Hz"}]}
            ],
            "trackDescription": "male vocal",
            "provider": "ollama",
            "baseUrl": "http://localhost:11434/v1/chat/completions",
            "model": "llama3.1",
            "usage": {"inputTokens": 1200, "outputTokens": 90, "cacheReadTokens": 1100,
                      "cacheCreationTokens": 0, "estimatedCostUsd": 0.0, "costKnown": true}
        })"));

        checkEqual (static_cast<int> (saved.getTranscript().size()), 3, "the transcript comes back");
        check (saved.getTrackDescription() == "male vocal", "and the track description with it");
        check (saved.getProvider() == Provider::ollama, "the provider survives");
        check (saved.getModel() == "llama3.1", "and the model is not reset to the provider default");

        // What reopening a project does: state out of one instance and into another.
        ChatAgent reloaded { fakeEq.context() };
        reloaded.fromState (saved.toState());

        checkEqual (static_cast<int> (reloaded.getTranscript().size()), 3, "a second trip changes nothing");
        check (reloaded.getTranscript()[2].content[0].chipLabel == "mud -1.5 dB bell @ 300 Hz",
               "the chip label survives, so a restored move is still revertable");
        checkEqual (reloaded.getUsage().inputTokens, 1200, "the running token total survives");
        check (reloaded.getBaseUrl() == "http://localhost:11434/v1/chat/completions",
               "so does a base URL the user typed");

        // The one thing that must never ride into a project file.
        check (! juce::JSON::toString (saved.toState()).toLowerCase().contains ("key"),
               "no API key goes anywhere near the session state");
    }

    //--- Response parsing -----------------------------------------------------
    {
        const auto toolUse = parseAnthropicResponse (200, R"({
            "id": "msg_1", "model": "claude-opus-5", "stop_reason": "tool_use",
            "content": [
                {"type": "text", "text": "Lifting the top."},
                {"type": "tool_use", "id": "toolu_9", "name": "adjust_eq", "input": {"moves": []}}
            ],
            "usage": {"input_tokens": 1200, "output_tokens": 90, "cache_read_input_tokens": 1100}
        })");

        check (toolUse.ok, "a tool_use response parses");
        check (toolUse.wantsToolUse(), "and is recognised as wanting a tool");
        checkEqual (static_cast<int> (toolUse.content.size()), 2, "both blocks survive");
        check (toolUse.plainText() == "Lifting the top.", "the text block is readable");
        checkEqual (toolUse.cacheReadTokens, 1100, "cache hits are reported");
        check (toolUse.asAssistantTurn().role == Role::assistant, "it converts to an assistant turn");

        const auto plain = parseAnthropicResponse (200, R"({
            "stop_reason": "end_turn", "content": [{"type": "text", "text": "Done."}], "usage": {}
        })");

        check (plain.ok && ! plain.wantsToolUse(), "an end_turn response is a plain reply");

        // A refusal is HTTP 200 with a stop_reason that has to be checked first.
        const auto refusal = parseAnthropicResponse (200, R"({"stop_reason": "refusal", "content": [], "usage": {}})");
        check (! refusal.ok, "a refusal is not treated as a usable reply");

        const auto unauthorised = parseAnthropicResponse (401, R"({"error": {"message": "invalid x-api-key"}})");
        check (! unauthorised.ok && ! unauthorised.retryable, "401 is fatal");
        check (unauthorised.errorMessage.containsIgnoreCase ("key"), "and says so in the user's language");

        const auto rateLimited = parseAnthropicResponse (429, "{}");
        check (! rateLimited.ok && rateLimited.retryable, "429 is retryable");

        const auto serverError = parseAnthropicResponse (529, "{}");
        check (serverError.retryable, "529 is retryable");

        const auto badRequest = parseAnthropicResponse (400, R"({"error": {"message": "messages: must not be empty"}})");
        check (badRequest.errorMessage.contains ("must not be empty"),
               "a 400 surfaces the API's own message rather than a shrug");
        check (! badRequest.retryable, "400 is not retryable");

        const auto offline = parseAnthropicResponse (0, "");
        check (! offline.ok && offline.retryable, "a failed connection is retryable");

        check (! parseAnthropicResponse (200, "not json at all").ok, "garbage does not parse as success");
    }

    //--- OpenAI-compatible wire: tools ----------------------------------------
    {
        const auto tools = toOpenAiTools (toolDefinitions());
        const auto* array = tools.getArray();

        check (array != nullptr && ! array->isEmpty(), "the tool array survives translation");

        const auto first    = (*array)[0];
        const auto function = first.getProperty ("function", {});

        check (first.getProperty ("type", "").toString() == "function",
               "each tool is wrapped as a function");
        check (function.getProperty ("name", "").toString().isNotEmpty(),
               "the name comes across");
        check (function.getProperty ("parameters", {}).isObject(),
               "input_schema is renamed to parameters");
        check (! function.hasProperty ("strict"),
               "strict is not forwarded: OpenAI's version demands more than our schemas promise");
        check (! first.hasProperty ("input_schema"),
               "no Anthropic-shaped leftovers");
    }

    //--- OpenAI-compatible wire: messages -------------------------------------
    {
        Transcript transcript;
        transcript.push_back (Turn::userText ("make it brighter"));

        juce::var arguments;
        auto* argumentsObject = new juce::DynamicObject();
        arguments = juce::var (argumentsObject);
        argumentsObject->setProperty ("region", "air");

        Turn assistant;
        assistant.role = Role::assistant;
        assistant.content.push_back (ContentBlock::makeText ("Lifting the top end."));
        assistant.content.push_back (ContentBlock::makeToolUse ("call_1", "adjust_eq", arguments));
        transcript.push_back (assistant);

        Turn results;
        results.role = Role::user;
        results.content.push_back (ContentBlock::makeToolResult ("call_1", "done"));
        results.content.push_back (ContentBlock::makeToolResult ("call_2", "no free band", true));
        transcript.push_back (results);

        const auto messages = toOpenAiMessages (transcript, "SYSTEM");
        const auto* array   = messages.getArray();

        check (array != nullptr && array->size() == 5,
               "system + user + assistant + one message per tool result");

        check ((*array)[0].getProperty ("role", "").toString() == "system",
               "the system prompt leads the messages array rather than sitting outside it");
        check ((*array)[1].getProperty ("role", "").toString() == "user", "then the user turn");

        const auto assistantMessage = (*array)[2];
        check (assistantMessage.getProperty ("role", "").toString() == "assistant",
               "then the assistant turn");

        const auto* calls = assistantMessage.getProperty ("tool_calls", {}).getArray();
        check (calls != nullptr && calls->size() == 1, "carrying its tool call");

        if (calls != nullptr && ! calls->isEmpty())
        {
            const auto call     = (*calls)[0];
            const auto function = call.getProperty ("function", {});
            const auto argsVar  = function.getProperty ("arguments", {});

            check (argsVar.isString(),
                   "arguments go over the wire as a JSON string, not an object");
            check (juce::JSON::parse (argsVar.toString()).getProperty ("region", "").toString() == "air",
                   "and that string parses back to what went in");
        }

        check ((*array)[3].getProperty ("role", "").toString() == "tool",
               "tool results become their own messages here");
        check ((*array)[3].getProperty ("tool_call_id", "").toString() == "call_1",
               "each keyed to the call it answers");
        check ((*array)[4].getProperty ("content", "").toString().startsWith ("Error:"),
               "a failed result says so in words: this format has no is_error flag");
    }

    //--- OpenAI-compatible wire: response parsing -----------------------------
    {
        const auto toolCall = parseOpenAiResponse (200, R"({
            "model": "deepseek-chat",
            "choices": [{
                "finish_reason": "tool_calls",
                "message": {
                    "role": "assistant",
                    "content": "On it.",
                    "tool_calls": [{
                        "id": "call_9",
                        "type": "function",
                        "function": { "name": "adjust_eq", "arguments": "{\"region\": \"air\"}" }
                    }]
                }
            }],
            "usage": {
                "prompt_tokens": 100,
                "completion_tokens": 20,
                "prompt_tokens_details": { "cached_tokens": 40 }
            }
        })");

        check (toolCall.ok, "a tool call parses");
        check (toolCall.wantsToolUse(), "finish_reason tool_calls becomes stop_reason tool_use");
        check (toolCall.content.size() == 2, "text and the call both survive");

        const auto* block = toolCall.content.size() == 2 ? &toolCall.content[1] : nullptr;
        check (block != nullptr && block->type == ContentBlock::Type::toolUse, "the second is the call");
        check (block != nullptr && block->toolName == "adjust_eq", "with its name");
        check (block != nullptr && block->input.getProperty ("region", "").toString() == "air",
               "and its arguments parsed out of the JSON string");

        // prompt_tokens includes cached tokens here but not on Anthropic, so the
        // two have to be separated or every cached token gets billed twice.
        checkEqual (toolCall.inputTokens,     60, "cached tokens are subtracted from the input count");
        checkEqual (toolCall.cacheReadTokens, 40, "and reported as cache reads");
        checkEqual (toolCall.outputTokens,    20, "completion_tokens is the output count");

        const auto plain = parseOpenAiResponse (200, R"({
            "choices": [{ "finish_reason": "stop", "message": { "content": "Done." } }],
            "usage": { "prompt_tokens": 10, "completion_tokens": 2 }
        })");

        check (plain.ok && ! plain.wantsToolUse(), "finish_reason stop ends the turn");
        check (plain.stopReason == "end_turn", "and is renamed to the vocabulary we use");
        check (plain.plainText() == "Done.", "the text comes out of choices[0].message");
        checkEqual (plain.cacheReadTokens, 0, "no cache details means no cache reads");

        // Some servers label a turn "stop" and then emit tool calls anyway. Believe
        // the calls, or the move silently never happens.
        const auto mislabelled = parseOpenAiResponse (200, R"({
            "choices": [{
                "finish_reason": "stop",
                "message": { "tool_calls": [{ "id": "c1", "function": { "name": "set_bypass", "arguments": "{}" } }] }
            }]
        })");

        check (mislabelled.wantsToolUse(),
               "tool calls outrank a finish_reason that forgot to mention them");

        // Ollama answers with a bare string here rather than an error object.
        const auto bareError = parseOpenAiResponse (500, R"({"error": "model not found"})");
        check (bareError.errorMessage.contains ("model not found"),
               "a string-shaped error is read as well as an object-shaped one");
        check (bareError.retryable, "500 is retryable");

        const auto unauthorised = parseOpenAiResponse (401, R"({"error": {"message": "bad key"}})");
        check (! unauthorised.ok && ! unauthorised.retryable, "401 is fatal");
        check (unauthorised.errorMessage.containsIgnoreCase ("key"), "and names the cause");

        const auto offline = parseOpenAiResponse (0, "");
        check (! offline.ok && offline.retryable, "a failed connection is retryable");
        check (offline.errorMessage.containsIgnoreCase ("running"),
               "and suggests the local-server case, which is the likely one here");

        check (! parseOpenAiResponse (200, R"({"choices": []})").ok,
               "an empty choices array is not a success");
        check (! parseOpenAiResponse (200, "not json at all").ok,
               "garbage does not parse as success");
    }

    //--- Malformed tool input -------------------------------------------------
    {
        /*
            The executor is the only guard on the OpenAI-compatible wire, where we
            do not send `strict` — and that is the wire the small local models use.
            Every case here must come back as an error the model can act on, never
            as a silent no-op that reports success.
        */
        const auto rejects = [] (const char* json, const char* mustMention)
        {
            FakeEq eq;
            const auto result = executeTool ("adjust_eq", parseInput (json), eq.context());

            check (result.isError, std::string ("rejected: ") + mustMention);
            check (result.content.containsIgnoreCase (mustMention),
                   std::string ("and says why (") + mustMention + ")");
            checkEqual (enabledBandCount (eq.bands), 0, "and changes nothing");
            checkEqual ((int) eq.undoStack.size(), 0, "and leaves no undo entry");
        };

        rejects (R"({"moves":[{"region":"air","shape":"high_shelf"}],"rationale":"x"})", "required");
        rejects (R"({"moves":[{"region":"air","shape":"high_shelf","gain_db":"2 dB"}],"rationale":"x"})", "number");
        rejects (R"({"moves":[{"region":"air","shape":"high_shelf","gain_db":0}],"rationale":"x"})", "nothing");
        rejects (R"({"moves":[{"shape":"bell","gain_db":2}],"rationale":"x"})", "region");
        rejects (R"({"moves":[{"center_hz":30000,"shape":"bell","gain_db":2}],"rationale":"x"})", "20 kHz");
        rejects (R"({"moves":[{"center_hz":"loud","shape":"bell","gain_db":2}],"rationale":"x"})", "center_hz");
        rejects (R"({"moves":[{"region":"air","shape":"bell","gain_db":2,"q":"wide"}],"rationale":"x"})", "q must");
        rejects (R"({"moves":["nonsense"],"rationale":"x"})", "expected an object");

        // A pass filter has no gain, so a missing gain_db is fine there.
        {
            FakeEq eq;
            const auto ok = executeTool ("adjust_eq",
                parseInput (R"({"moves":[{"region":"sub","shape":"high_pass"}],"rationale":"x"})"), eq.context());

            check (! ok.isError, "a high_pass needs no gain_db");
            checkEqual (enabledBandCount (eq.bands), 1, "and still lands");
        }

        // Partial success must not be an error: gains are additive, so a model that
        // retries the whole call would apply the good move twice.
        {
            FakeEq eq;
            const auto partial = executeTool ("adjust_eq", parseInput (
                R"({"moves":[{"region":"air","shape":"high_shelf","gain_db":2},
                             {"region":"nowhere","shape":"bell","gain_db":2}],"rationale":"x"})"), eq.context());

            check (! partial.isError, "a partial success is not flagged as an error");
            checkEqual (enabledBandCount (eq.bands), 1, "the good move landed");
            check (partial.content.containsIgnoreCase ("nowhere"), "the bad one is named");
            check (partial.content.containsIgnoreCase ("twice"),
                   "and the model is warned not to resend what already applied");
        }
    }

    //--- Anthropic: fallbacks are model-gated, not provider-gated -------------
    {
        // A live 400 taught us this: Sonnet 5 rejects the parameter outright.
        LlmRequest request;
        request.provider = Provider::anthropic;
        request.transcript = { Turn::userText ("hello") };

        request.model = "claude-sonnet-5";
        check (! LlmClient::buildRequestBody (request).contains ("fallbacks"),
               "Sonnet 5 is not sent the fallbacks parameter");
        check (! LlmClient::buildHeaders (request).contains ("server-side-fallback"),
               "nor the beta header that goes with it");

        request.model = "claude-opus-5";
        check (LlmClient::buildRequestBody (request).contains ("\"fallbacks\""),
               "Opus 5 still gets fallbacks, which is where a refusal would otherwise land");
        check (LlmClient::buildHeaders (request).contains ("server-side-fallback"),
               "with its beta header");

        request.fastMode = true;
        check (LlmClient::buildHeaders (request).contains ("fast-mode"),
               "fast mode adds its own beta alongside");

        request.model    = "claude-sonnet-5";
        request.fastMode = true;
        const auto sonnetFastHeaders = LlmClient::buildHeaders (request);
        check (sonnetFastHeaders.contains ("fast-mode")
                   && ! sonnetFastHeaders.contains ("server-side-fallback"),
               "the two betas are independent");
        check (! sonnetFastHeaders.contains (",,") && ! sonnetFastHeaders.endsWith (","),
               "and the beta list never has a dangling separator");
    }

    //--- Provider registry ----------------------------------------------------
    {
        check (providerInfo (Provider::anthropic).wire == Wire::anthropic,
               "Anthropic uses its own wire");

        for (const auto& info : allProviders())
            if (info.provider != Provider::anthropic)
                check (info.wire == Wire::openAiCompatible,
                       std::string (info.id) + " speaks the OpenAI-compatible wire");

        check (! providerInfo (Provider::ollama).requiresKey, "a local model needs no key");
        check (providerInfo (Provider::anthropic).requiresKey, "a hosted one does");

        for (const auto& info : allProviders())
            check (providerFromId (info.id) == info.provider,
                   std::string ("the id for ") + info.id + " round-trips through state");

        check (providerFromId ("something we have never heard of") == Provider::anthropic,
               "an unknown id falls back rather than crashing a session reload");

        LlmRequest request;
        request.provider = Provider::deepSeek;
        check (resolveEndpoint (request).contains ("deepseek"),
               "an empty base URL resolves to the provider default");

        request.baseUrl = "http://localhost:1234/v1/chat/completions";
        check (resolveEndpoint (request) == request.baseUrl, "an explicit one wins");
    }

    std::printf ("\n%d checks, %d failed\n", checksRun, checksFailed);

    return checksFailed == 0 ? 0 : 1;
}
