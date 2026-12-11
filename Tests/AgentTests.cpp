/*
    Checks for the agent layer that need no network and no API key: the wire
    format, the tool surface, and the band allocator.

    The allocator is the part worth testing hardest. Its failure mode is not a
    crash — it is four overlapping bells stacked on one region after a three-turn
    conversation, which looks like the model being stupid and is actually us.
*/

#include "Checks.h"
#include "FakeEq.h"
#include "agent/BandAllocator.h"
#include "agent/Analysis.h"
#include "agent/SystemPrompt.h"
#include "agent/ChatAgent.h"
#include "agent/LlmClient.h"
#include "agent/OpenAiWire.h"
#include "agent/AnthropicWire.h"
#include "agent/Message.h"
#include "agent/Tools.h"
#include "agent/Vocabulary.h"
#include "dsp/OfflineAnalysis.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace aa;
using namespace aa::agent;
using aa::tests::FakeEq;

namespace
{
    int enabledBandCount (const BandStates& bands)
    {
        int count = 0;

        for (const auto& band : bands)
            if (band.enabled)
                ++count;

        return count;
    }

    /** The one enabled band, or a default one if there is not exactly one. */
    BandState theOnlyBand (const BandStates& bands)
    {
        if (enabledBandCount (bands) != 1)
            return {};

        for (const auto& band : bands)
            if (band.enabled)
                return band;

        return {};
    }

    //--- a scripted model, for driving the loop -------------------------------
    /*
        Stands in for the HTTP client. Each request is answered by the script,
        synchronously, with the request kept so a test can look at exactly what
        the model would have been sent: which turns, whether the tools were
        attached, where the volatile context landed.

        The reply is computed before the request is stored and the callback is
        invoked after, because the callback re-enters the loop and the loop calls
        straight back in here for the next round.
    */
    struct ScriptedModel
    {
        std::function<Response (const LlmRequest&, int)> script;
        std::vector<LlmRequest>                          requests;

        ChatAgent::Transport transport()
        {
            return [this] (LlmRequest request, LlmClient::Callback callback)
            {
                const auto index = static_cast<int> (requests.size());
                auto       reply = script (request, index);

                requests.push_back (std::move (request));
                callback (std::move (reply));
                return true;
            };
        }
    };

    Response textReply (const juce::String& text, int inputTokens = 0, int outputTokens = 0)
    {
        Response reply;
        reply.ok           = true;
        reply.stopReason   = "end_turn";
        reply.inputTokens  = inputTokens;
        reply.outputTokens = outputTokens;
        reply.content.push_back (ContentBlock::makeText (text));
        return reply;
    }

    Response toolReply (std::vector<ContentBlock> blocks)
    {
        Response reply;
        reply.ok         = true;
        reply.stopReason = "tool_use";
        reply.content    = std::move (blocks);
        return reply;
    }

    Response failedReply (const juce::String& message)
    {
        Response reply;
        reply.ok           = false;
        reply.errorMessage = message;
        return reply;
    }

    /** One +1 dB air move, which folds on repetition: after n of them the shelf
        reads +n dB, so the number of rounds that actually ran is readable off
        the fake.
    */
    ContentBlock airMove (const juce::String& id)
    {
        return ContentBlock::makeToolUse (id, "adjust_eq", juce::JSON::parse (
            R"({"moves":[{"region":"air","shape":"high_shelf","gain_db":1}],"rationale":"more air"})"));
    }

    /** The invariant both wires enforce and getStateInformation would otherwise
        freeze: every tool_use in an assistant turn is answered by a tool_result
        in the turn that follows it.
    */
    bool everyToolCallIsAnswered (const Transcript& transcript)
    {
        for (size_t i = 0; i < transcript.size(); ++i)
        {
            const auto& turn = transcript[i];

            if (turn.role != Role::assistant)
                continue;

            for (const auto& block : turn.content)
            {
                if (block.type != ContentBlock::Type::toolUse)
                    continue;

                bool answered = false;

                if (i + 1 < transcript.size() && transcript[i + 1].role == Role::user)
                    for (const auto& result : transcript[i + 1].content)
                        if (result.type == ContentBlock::Type::toolResult && result.toolUseId == block.toolUseId)
                            answered = true;

                if (! answered)
                    return false;
            }
        }

        return true;
    }

    /** A fresh agent on the one provider that needs no key, so the loop can run
        without touching the user's key store.
    */
    struct LoopFixture
    {
        FakeEq        eq;
        ChatAgent     agent { eq.context() };
        ScriptedModel model;

        LoopFixture()
        {
            agent.setProvider (Provider::ollama);
            agent.setTransport (model.transport());
        }
    };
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

    //--- The allocator: the edges of the rules --------------------------------
    {
        // The fold threshold is a third of an octave. Either side of it is the
        // difference between "that band grew" and "a second bell appeared".
        BandStates bands {};
        bands[3] = { true, dsp::BandType::bell, 1000.0f, 2.0f, 1.0f };

        MoveRequest nearby;
        nearby.frequencyHz = 1000.0f * std::pow (2.0f, 0.30f);
        nearby.shape       = dsp::BandType::bell;
        nearby.gainDb      = 1.0f;

        MoveRequest farther = nearby;
        farther.frequencyHz = 1000.0f * std::pow (2.0f, 0.40f);

        const auto folded = BandAllocator::allocate (bands, nearby);
        check (folded.outcome == Allocation::Outcome::folded, "0.3 octaves away folds");
        checkClose (folded.result.frequencyHz, 1000.0, 0.01,
                    "and the band keeps its own frequency rather than drifting toward the request");
        check (BandAllocator::allocate (bands, farther).outcome == Allocation::Outcome::claimed,
               "0.4 octaves away is a new band");

        // Two candidates inside the window: the nearer one wins.
        bands[4] = { true, dsp::BandType::bell, 1300.0f, 2.0f, 1.0f };
        checkEqual (BandAllocator::allocate (bands, nearby).band, 4, "of two bands in range, the nearer one takes the fold");

        // Folding is bounded by the band's own ceiling, not the per-move one.
        BandStates high {};
        high[2] = { true, dsp::BandType::bell, 500.0f, 17.0f, 1.0f };

        MoveRequest three;
        three.frequencyHz = 500.0f;
        three.shape       = dsp::BandType::bell;
        three.gainDb      = 3.0f;

        const auto topped = BandAllocator::allocate (high, three);
        checkClose (topped.result.gainDb, 18.0, 0.01, "a fold stops at the band's 18 dB ceiling");
        check (! topped.wasClamped, "which is not reported as a per-move clamp, since the move itself was in range");

        // The ceiling cuts both ways.
        MoveRequest deepCut;
        deepCut.frequencyHz = 1000.0f;
        deepCut.shape       = dsp::BandType::bell;
        deepCut.gainDb      = -40.0f;

        const auto cut = BandAllocator::allocate (BandStates {}, deepCut);
        check (cut.wasClamped, "an absurd cut is clamped too");
        checkClose (cut.result.gainDb, -BandAllocator::maximumMoveDb, 0.01, "to minus the per-move ceiling");
        check (BandAllocator::describe (cut).contains ("clamped"),
               "and the description says so, so the model learns the limit");

        // A pass filter has no gain: whatever was asked for, the band carries none.
        MoveRequest highPass;
        highPass.frequencyHz = 80.0f;
        highPass.shape       = dsp::BandType::highPass;
        highPass.gainDb      = 6.0f;

        checkClose (BandAllocator::allocate (BandStates {}, highPass).result.gainDb, 0.0, 1.0e-6,
                    "a high-pass is allocated with zero gain whatever gain was sent");

        // And a band holding one is never "spare": zero gain says nothing about
        // whether a cut is audible.
        BandStates fullWithCut {};

        for (int i = 0; i < dsp::EqModule::numBands; ++i)
            fullWithCut[static_cast<size_t> (i)] = { true, dsp::BandType::bell,
                                                     100.0f * static_cast<float> (i + 1), 6.0f, 1.0f };

        fullWithCut[0] = { true, dsp::BandType::highPass, 60.0f, 0.0f, 0.707f };

        MoveRequest bell;
        bell.frequencyHz = 15000.0f;
        bell.shape       = dsp::BandType::bell;
        bell.gainDb      = 3.0f;

        check (BandAllocator::allocate (fullWithCut, bell).isRefusal(),
               "a high-pass at 0 dB is not reused as if it were doing nothing");
    }

    //--- Tools ----------------------------------------------------------------
    {
        FakeEq eq;

        const auto result = executeTool ("adjust_eq", juce::JSON::parse (R"({
            "moves": [
                { "region": "air", "shape": "high_shelf", "gain_db": 1.5 },
                { "region": "mud", "shape": "bell", "gain_db": -2.5, "q": 1.4 }
            ],
            "rationale": "Lift the top, clear the middle."
        })"), eq.context());

        check (! result.isError, "a two-move call succeeds");
        check (result.chipLabel.isNotEmpty(), "and reports that it changed something");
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

        check (executeTool ("adjust_eq", juce::JSON::parse (R"({"moves": [], "rationale": "x"})"), eq.context()).isError,
               "an empty move list is an error");

        check (executeTool ("adjust_eq", juce::JSON::parse (
                   R"({"moves":[{"region":"nowhere","shape":"bell","gain_db":3}],"rationale":"x"})"), eq.context()).isError,
               "an unknown region is an error rather than a crash");

        check (executeTool ("adjust_eq", juce::JSON::parse (
                   R"({"moves":[{"region":"air","shape":"comb","gain_db":3}],"rationale":"x"})"), eq.context()).isError,
               "an unknown shape is an error rather than a crash");

        check (executeTool ("undo_last_move", juce::var(), eq.context()).isError,
               "undo with nothing to undo is an error the model can read");

        check (executeTool ("no_such_tool", juce::var(), eq.context()).isError, "an unknown tool is an error");

        // center_hz overrides the region, which is what "cut at 3 kHz exactly" needs.
        executeTool ("adjust_eq", juce::JSON::parse (
            R"({"moves":[{"region":"mid","center_hz":3000,"shape":"bell","gain_db":-3}],"rationale":"x"})"), eq.context());

        bool found = false;

        for (const auto& band : eq.bands)
            if (band.enabled && std::abs (band.frequencyHz - 3000.0f) < 1.0f)
                found = true;

        check (found, "center_hz overrides the region's centre");

        executeTool ("set_bypass", juce::JSON::parse (R"({"bypassed": true})"), eq.context());
        check (eq.bypassed, "set_bypass works");
        check (describeCurrentSettings (eq.context()).contains ("bypassed"), "and the settings summary says so");

        const auto unbypassed = executeTool ("set_bypass", juce::var(), eq.context());
        check (! eq.bypassed && unbypassed.chipLabel == "bypass off",
               "set_bypass with no argument un-bypasses rather than erroring");
    }

    //--- The read-only, undo and reset tools ----------------------------------
    {
        FakeEq eq;

        // The settings line is what the model reads every turn, so its shape
        // matters: a shelf has no Q to report and a bell does.
        executeTool ("adjust_eq", juce::JSON::parse (
            R"({"moves":[{"region":"air","shape":"high_shelf","gain_db":1.5},
                         {"region":"mud","shape":"bell","gain_db":-2.5,"q":1.4}],"rationale":"x"})"), eq.context());

        const auto settings = describeCurrentSettings (eq.context());
        check (settings.contains ("high shelf at 13.0 kHz, +1.5 dB") && ! settings.contains ("+1.5 dB, Q"),
               "a shelf is described without a Q, since it has none");
        check (settings.contains ("bell at 300 Hz, -2.5 dB, Q 1.40"), "and a bell with its Q");

        const auto read = executeTool ("get_current_settings", juce::var(), eq.context());
        check (! read.isError && read.content == settings, "get_current_settings returns that same text");
        check (read.chipLabel.isEmpty(), "and reading is not a move");

        // Undo, the success path.
        const auto undone = executeTool ("undo_last_move", juce::var(), eq.context());
        check (! undone.isError && undone.chipLabel == "undo",
               "undoing a move is itself a move, with a chip");
        check (undone.content.startsWith ("Undone") && undone.content.contains ("flat"),
               "and reports the settings it left behind");
        checkEqual (enabledBandCount (eq.bands), 0, "the fake agrees");
    }

    {
        FakeEq eq;

        executeTool ("adjust_eq", juce::JSON::parse (
            R"({"moves":[{"region":"air","shape":"high_shelf","gain_db":1.5}],"rationale":"x"})"), eq.context());
        executeTool ("adjust_dynamics", juce::JSON::parse (R"({"threshold_db": -24, "rationale": "x"})"), eq.context());
        eq.bypassed = true;

        const auto snapshotsBefore = static_cast<int> (eq.undoStack.size());

        // Scoped to one module: the other is left exactly as it was.
        const auto eqOnly = executeTool ("reset_settings",
                                         juce::JSON::parse (R"({"scope": "eq", "rationale": "start the EQ over"})"),
                                         eq.context());

        check (! eqOnly.isError && eqOnly.chipLabel == "reset eq", "reset_settings scoped to eq leaves an eq chip");
        checkEqual (enabledBandCount (eq.bands), 0, "and flattens the EQ");
        check (eq.dynamics.enabled, "without touching the dynamics processor");
        check (eq.bypassed, "or the bypass");
        checkEqual (static_cast<int> (eq.undoStack.size()), snapshotsBefore + 1, "it takes an undo snapshot like any move");
        check (eqOnly.content.contains ("flat") && eqOnly.content.contains ("Current settings:"),
               "and says what it did, with the settings after it");

        // A scope the schema does not list is refused, with nothing touched.
        const auto bad = executeTool ("reset_settings",
                                      juce::JSON::parse (R"({"scope": "bands", "rationale": "x"})"), eq.context());

        check (bad.isError && bad.content.contains ("scope must"), "an unknown scope is an error that names the choices");
        checkEqual (eq.resetCalls, 1, "and resets nothing");
        checkEqual (static_cast<int> (eq.undoStack.size()), snapshotsBefore + 1, "and takes no snapshot");

        // Case and whitespace are forgiven, since the field is a free string.
        const auto dynamicsOnly = executeTool ("reset_settings",
                                               juce::JSON::parse (R"({"scope": " Dynamics ", "rationale": "x"})"),
                                               eq.context());

        check (dynamicsOnly.chipLabel == "reset dynamics" && ! eq.dynamics.enabled,
               "the scope is read case-insensitively and trimmed");

        // No scope at all is everything.
        eq.dynamics.enabled = true;

        const auto all = executeTool ("reset_settings", juce::JSON::parse (R"({"rationale": "x"})"), eq.context());

        check (all.chipLabel == "reset all" && ! eq.dynamics.enabled && ! eq.bypassed,
               "omitting the scope resets the whole plugin, bypass included");
    }

    //--- adjust_eq when every band is busy ------------------------------------
    {
        FakeEq eq;

        for (int i = 0; i < dsp::EqModule::numBands; ++i)
            eq.bands[static_cast<size_t> (i)] = { true, dsp::BandType::bell,
                                                  100.0f * static_cast<float> (i + 1), 6.0f, 1.0f };

        const auto refused = executeTool ("adjust_eq", juce::JSON::parse (
            R"({"moves":[{"region":"air","shape":"bell","gain_db":2}],"rationale":"x"})"), eq.context());

        check (refused.isError, "a full EQ refuses the move");
        check (refused.content.contains ("No band available"), "and tells the model why");
        checkEqual (static_cast<int> (eq.undoStack.size()), 0, "a call that landed nothing leaves no undo entry");
        checkEqual (eq.holdCalls, 0, "and no A/B hold");
        checkEqual (eq.autoGainCalls, 0, "and does not re-trim");

        // Oddities the strict schema would catch but the OpenAI wire will not.
        FakeEq fresh;

        check (executeTool ("adjust_eq", juce::JSON::parse (R"({"moves": "air", "rationale": "x"})"), fresh.context()).isError,
               "moves that are not an array is an error, not a crash");
        check (executeTool ("adjust_eq", juce::var(), fresh.context()).isError,
               "and so is no input at all, which is what a malformed OpenAI call arrives as");

        const auto wideQ = executeTool ("adjust_eq", juce::JSON::parse (
            R"({"moves":[{"region":"mid","shape":"bell","gain_db":2,"q":50}],"rationale":"x"})"), fresh.context());

        check (! wideQ.isError, "an out-of-range Q is accepted");
        checkClose (theOnlyBand (fresh.bands).q, 10.0, 0.01, "and clamped to the top of the range");

        FakeEq passes;
        const auto highPass = executeTool ("adjust_eq", juce::JSON::parse (
            R"({"moves":[{"region":"sub","shape":"high_pass","gain_db":6}],"rationale":"x"})"), passes.context());

        check (! highPass.isError, "a high_pass with a gain_db is not refused");
        checkClose (theOnlyBand (passes.bands).gainDb, 0.0, 1.0e-6, "the gain is simply ignored, as the schema says");
    }

    //--- a refusal is a rejection: the partial-call warning must survive it ----
    {
        /*
            The allocator's refusal used to `continue` without counting as a
            rejected move. On a call where move 1 landed and move 2 found no band,
            the model was therefore told to "undo a previous move" and nothing
            else - an invitation to resend the whole call, which would apply move
            1 twice. Gains are additive; the warning exists for exactly this.
        */
        FakeEq eq;

        for (int i = 0; i < dsp::EqModule::numBands - 1; ++i)
            eq.bands[static_cast<size_t> (i)] = { true, dsp::BandType::bell,
                                                  100.0f * static_cast<float> (i + 1), 6.0f, 1.0f };

        const auto partial = executeTool ("adjust_eq", juce::JSON::parse (
            R"({"moves":[{"region":"air","shape":"high_shelf","gain_db":2},
                         {"region":"brilliance","shape":"bell","gain_db":2}],"rationale":"x"})"), eq.context());

        check (! partial.isError, "one move landing in the last free band is not an error");
        checkEqual (enabledBandCount (eq.bands), dsp::EqModule::numBands, "the EQ is now full");
        check (partial.content.contains ("No band available"), "the refused move is explained");
        check (partial.content.containsIgnoreCase ("twice"),
               "and the model is warned not to resend the one that landed");
    }

    //--- notch is a real shape, so the tool offers it ---------------------------
    {
        FakeEq eq;

        const auto hum = executeTool ("adjust_eq", juce::JSON::parse (
            R"({"moves":[{"center_hz":50,"shape":"notch","q":8}],"rationale":"mains hum"})"), eq.context());

        check (! hum.isError, "a notch needs no gain_db, like the pass filters");
        check (theOnlyBand (eq.bands).type == dsp::BandType::notch, "and lands as a notch");
        checkClose (theOnlyBand (eq.bands).frequencyHz, 50.0, 0.01, "at the frequency asked for");
        checkClose (theOnlyBand (eq.bands).gainDb, 0.0, 1.0e-6, "with no gain");

        FakeEq gained;
        const auto withGain = executeTool ("adjust_eq", juce::JSON::parse (
            R"({"moves":[{"region":"mud","shape":"notch","gain_db":-6}],"rationale":"x"})"), gained.context());

        check (! withGain.isError, "a notch with a gain_db is not refused");
        checkClose (theOnlyBand (gained.bands).gainDb, 0.0, 1.0e-6, "the gain is ignored, as for a pass filter");

        const auto schema = juce::JSON::toString (toolDefinitions());
        check (schema.contains ("\"notch\""), "the schema lists notch as a shape");

        /*
            The first restore suite put a notch on every +6 dB resonance it was
            asked to tame - nine of nine, F around -1.8 - because the shape's
            description offered it for "a ringing resonance". The wording now says
            what a notch is, and the prompt says what a resonance gets instead.
        */
        check (schema.contains ("bottomless"), "and says a notch is bottomless");
        check (schema.contains ("narrow bell cut"), "and sends a resonance to a bell instead");
        check (! schema.containsIgnoreCase ("ringing"), "without offering it for a ring");

        // Named frequencies went to the nearest region word ("above 6 kHz" became
        // an 8 kHz shelf) until center_hz was said to win.
        check (schema.contains ("overrides the region"), "center_hz is said to override the region");
        // The word table: the model's own reading put "boxy" at 250 Hz and gave
        // "warm" no top roll-off; SAFE's measured curves say otherwise.
        check (systemPrompt().contains ("WHAT THE WORDS MEAN"), "the prompt carries a word table");
        check (systemPrompt().contains ("boxy     too much between 500 Hz and 1 kHz"), "with SAFE's boxy");
        check (systemPrompt().contains ("WHEN THE REQUEST NAMES NO PROBLEM"),
               "the prompt has a diagnosis procedure for a request that names no problem");
        check (systemPrompt().contains ("reporting, not fixing"),
               "which reports rather than moves: the thresholds it first carried fired on five of twelve clean controls");

        FakeEq bad;
        const auto unknown = executeTool ("adjust_eq", juce::JSON::parse (
            R"({"moves":[{"region":"air","shape":"comb","gain_db":3}],"rationale":"x"})"), bad.context());
        check (unknown.content.contains ("notch"), "and the unknown-shape error names it too");
    }

    //--- The vocabulary: a word table the user can edit ---------------------------
    {
        /*
            The word table is the plugin's promise about its vocabulary, generated
            from the same entries the lookup tool answers from, so the prompt and
            the user's file cannot drift. A user-added word is a rule the model
            applies literally, which is why the defaults stop at the words with a
            measured or textbook meaning.
        */
        vocabulary().reset();

        const auto schema = juce::JSON::toString (toolDefinitions());
        check (schema.contains ("\"lookup_vocabulary\""), "the schema lists lookup_vocabulary");

        FakeEq eq;

        const auto boxy = executeTool ("lookup_vocabulary", juce::JSON::parse (R"({"word":"boxy"})"), eq.context());
        check (! boxy.isError, "a known word is not an error");
        check (boxy.content.contains ("500 Hz and 1 kHz"), "and boxy answers with SAFE's range");
        check (boxy.chipLabel.isEmpty(), "a lookup changes nothing");

        const auto box = executeTool ("lookup_vocabulary", juce::JSON::parse (R"({"word":" BOX "})"), eq.context());
        check (box.content.startsWith ("boxy:"), "a synonym matches, whatever the case and spacing");

        const auto woolly = executeTool ("lookup_vocabulary", juce::JSON::parse (R"({"word":"woolly"})"), eq.context());
        check (! woolly.isError, "an unknown word is an answer, not a failure");
        check (woolly.content.contains ("No entry for 'woolly'"), "and says so");

        const auto blank = executeTool ("lookup_vocabulary", juce::JSON::parse (R"({"word":""})"), eq.context());
        check (blank.isError, "but no word at all is refused");

        // The prompt table is generated, and says what the entries say.
        check (systemPrompt().contains (vocabulary().describeCoreTable()), "the prompt carries the generated table");
        check (vocabulary().describeCoreTable().contains ("  boxy     too much between 500 Hz and 1 kHz"),
               "formatted as the table always was");
        check (systemPrompt().contains ("lookup_vocabulary"), "and the prompt points at the tool for other words");

        // A user file merges over the defaults: a known word is replaced, a new one added.
        const auto file = juce::File::createTempFile (".json");
        file.replaceWithText (R"({"comment":"x","entries":[
            {"word":"boxy","meaning":"too much at 400 Hz, by decree.","source":"me","core":true},
            {"word":"woolly","synonyms":["wool"],"meaning":"too much 200 to 400 Hz with no top.","source":"me"}]})");

        check (vocabulary().loadFile (file), "a well-formed file loads");
        check (vocabulary().find ("boxy") != nullptr && vocabulary().find ("boxy")->meaning.contains ("400 Hz, by decree"),
               "and replaces the default for a word it names");
        check (vocabulary().find ("wool") != nullptr && vocabulary().find ("wool")->word == "woolly",
               "and adds a word it does not, reachable by synonym");
        check (vocabulary().find ("warm") != nullptr, "leaving the other defaults alone");
        check (systemPrompt().contains ("by decree") && ! systemPrompt().contains ("woolly"),
               "the prompt table follows the file, core entries only");
        checkEqual (static_cast<int> (vocabulary().entries().size()),
                    static_cast<int> (defaultVocabulary().size()) + 1, "one entry more than the defaults");

        const auto woollyNow = executeTool ("lookup_vocabulary", juce::JSON::parse (R"({"word":"woolly"})"), eq.context());
        check (woollyNow.content.startsWith ("woolly: too much 200 to 400 Hz"), "and the tool answers from the file");

        // A bad file changes nothing and says why.
        vocabulary().reset();
        file.replaceWithText ("{ this is not json");
        check (! vocabulary().loadFile (file), "a malformed file is refused");
        check (vocabulary().lastError().isNotEmpty(), "with a reason");
        checkEqual (static_cast<int> (vocabulary().entries().size()),
                    static_cast<int> (defaultVocabulary().size()), "and the defaults stand");

        file.replaceWithText (R"([{"word":"ok","meaning":"fine"},{"meaning":"no word"}])");
        check (! vocabulary().loadFile (file), "an entry without a word refuses the whole file");
        check (vocabulary().find ("ok") == nullptr, "including the entries that were fine");

        // The template round-trips.
        file.deleteFile();
        check (vocabulary().writeTemplateIfMissing (file) && file.existsAsFile(), "the template is written when missing");
        check (vocabulary().loadFile (file), "and loads back");
        checkEqual (static_cast<int> (vocabulary().entries().size()),
                    static_cast<int> (defaultVocabulary().size()), "as exactly the defaults");

        file.deleteFile();
        vocabulary().reset();
    }

    //--- center_hz of zero is a bad frequency, not a missing one ---------------
    {
        FakeEq eq;

        const auto zero = executeTool ("adjust_eq", juce::JSON::parse (
            R"({"moves":[{"center_hz":0,"shape":"bell","gain_db":2}],"rationale":"x"})"), eq.context());

        check (zero.isError, "center_hz 0 is refused");
        check (zero.content.contains ("20 Hz"), "as out of range, not as absent");
        checkEqual (enabledBandCount (eq.bands), 0, "and nothing lands");

        // With a region alongside it, zero must not silently fall back to the region.
        const auto zeroWithRegion = executeTool ("adjust_eq", juce::JSON::parse (
            R"({"moves":[{"region":"air","center_hz":-5,"shape":"bell","gain_db":2}],"rationale":"x"})"), eq.context());

        check (zeroWithRegion.isError, "a negative center_hz is refused even when a region is given");
        checkEqual (enabledBandCount (eq.bands), 0, "and the region is not used instead");
    }

    //--- adjust_dynamics: a value that matches the current state ---------------
    {
        FakeEq eq;

        const auto alreadyOff = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"enabled": false, "rationale": "x"})"), eq.context());

        check (alreadyOff.isError, "enabled false on an off processor changes nothing, so it is an error");
        check (alreadyOff.content.contains ("already off"), "that says the processor is already off");
        check (! alreadyOff.content.contains ("No dynamics parameters were given"),
               "and not that nothing was sent");
        checkEqual (static_cast<int> (eq.undoStack.size()), 0, "no undo entry for a no-op");

        const auto sameSide = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"acts_on": "loud", "rationale": "x"})"), eq.context());

        check (sameSide.isError && sameSide.content.contains ("already"),
               "acts_on matching the current side is reported as already so");
        check (! eq.dynamics.enabled, "and does not switch the processor on");

        const auto nothing = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"rationale": "x"})"), eq.context());

        check (nothing.isError && nothing.content.contains ("No dynamics parameters were given"),
               "an empty call still gets the missing-parameters message");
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

        check (describeCurrentSettings (eq.context()).contains ("Dynamics: off"),
               "the dynamics processor starts off, and the settings say so");

        const auto first = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"threshold_db": -24, "ratio": 3, "rationale": "levelling the vocal"})"), eq.context());

        check (! first.isError, "a dynamics move succeeds");
        checkClose (eq.dynamics.thresholdDb, -24.0, 0.01, "the threshold is set");
        checkClose (eq.dynamics.ratio, 3.0, 0.01, "and the ratio");
        check (eq.dynamics.enabled, "and setting anything switches the compressor on");
        check (first.content.contains ("switched on"), "which the model is told about");
        check (first.chipLabel.isNotEmpty(), "a dynamics move leaves a chip");

        checkEqual (static_cast<int> (eq.undoStack.size()), 1, "and takes one undo snapshot");
        checkEqual (eq.holdCalls, 1, "and anchors one A/B hold");

        /*
            The move hands back its own measurement, unasked. Two things depend on
            it: the round budget, since a set-then-check pattern otherwise costs two
            API round trips for one instruction, and honesty, since a check the
            model has to remember to make is one it sometimes skips - and skipping
            it is how a threshold set above everything that played gets reported as
            a job done.
        */
        check (first.content.contains ("Analysis (output"),
               "a dynamics move reports what the move did, without being asked");
        check (first.content.contains ("Dynamics did this:"),
               "including the before-and-after the processor is judged on");

        // The label is the one measurementLabel writes, so this cannot drift from
        // what get_analysis and the per-turn context call the same point.
        check (first.content.contains ("post-EQ and post-dynamics"),
               "and it names the point in the chain it was taken at");

        // Absolute, and only what was named: the second call must not disturb the
        // threshold the first one set.
        const auto second = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"attack_ms": 30, "rationale": "letting the transient through"})"), eq.context());

        check (! second.isError, "a second move succeeds");
        checkClose (eq.dynamics.attackMs, 30.0, 0.01, "the attack is set");
        checkClose (eq.dynamics.thresholdDb, -24.0, 0.01,
                    "and the threshold it did not mention is left where it was");
        checkClose (eq.dynamics.ratio, 3.0, 0.01, "as is the ratio");

        // Out of range is clamped and reported, not refused: the intent is clear
        // even when the number is not reachable.
        const auto clamped = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"ratio": 100, "rationale": "squash it"})"), eq.context());

        check (! clamped.isError, "an out-of-range value is not an error");
        checkClose (eq.dynamics.ratio, 20.0, 0.01, "it is clamped to the range");
        check (clamped.content.contains ("outside the range"), "and the clamp is reported");

        // A tool call that would change nothing is worse than an error, because
        // the model believes it worked.
        check (executeTool ("adjust_dynamics", juce::JSON::parse (R"({"rationale": "x"})"), eq.context()).isError,
               "a call with no parameters is an error");

        check (executeTool ("adjust_dynamics", juce::JSON::parse (
                   R"({"threshold_db": "quite low", "rationale": "x"})"), eq.context()).isError,
               "and so is a threshold that is not a number");

        checkClose (eq.dynamics.ratio, 20.0, 0.01,
                    "a rejected call leaves the settings alone");

        // Switching off must not need every other parameter resent.
        const auto off = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"enabled": false, "rationale": "back to flat"})"), eq.context());

        check (! off.isError && ! eq.dynamics.enabled, "enabled false switches it off");
        checkClose (eq.dynamics.ratio, 20.0, 0.01, "without disturbing its settings");

        // Switched off there is no processing to describe, and the output is the
        // pre-dynamics audio: a "what it did" table there would be a table of
        // nothing, which the model would read as the move having failed.
        check (! off.content.contains ("Dynamics did this:"),
               "switching it off reports no dynamics measurement, having done none");

        check (describeCurrentSettings (eq.context()).contains ("Dynamics: off"),
               "and the settings say so again");

        // Zero is the one out-of-range value that means something.
        executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"sidechain_hp_hz": 0, "rationale": "no need"})"), eq.context());

        checkClose (eq.dynamics.sidechainHpHz, 0.0, 0.01, "a sidechain of 0 means off");

        executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"sidechain_hp_hz": 80, "rationale": "keep the kick out of it"})"), eq.context());

        checkClose (eq.dynamics.sidechainHpHz, 80.0, 0.01, "and a real frequency is kept");

        check (describeCurrentSettings (eq.context()).contains ("sidechain high-pass"),
               "which the settings summary mentions");

        // Auto-gain on every dynamics move, since step 6 made the trim a measured
        // loudness difference across the whole chain rather than a guess from the
        // EQ curve. Six moves, six calls: it is absolute, so repeating it is safe.
        checkEqual (eq.autoGainCalls, 6, "a dynamics move level-matches like an EQ move");
    }

    //--- adjust_dynamics: the other quadrants, and what gets refused ----------
    {
        /*
            acts_on plus a ratio either side of 1:1 is what makes one processor
            five, and the name the model reads back is how it knows which one it
            built. These pin the names to the settings that earn them.
        */
        FakeEq eq;

        // The settings line alone: the measurement table appended below it has a
        // "range" of its own, which is the loudness range and not this one.
        const auto settingsLine = [] (const ToolResult& result)
        {
            return result.content.upToFirstOccurrenceOf ("\n", false, false);
        };

        const auto gate = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"acts_on": "quiet", "threshold_db": -40, "ratio": 10, "range_db": 20, "rationale": "shut the bleed"})"),
            eq.context());

        check (! gate.isError && eq.dynamics.actsOn == dsp::DynamicsTarget::quiet, "acts_on quiet points the processor below the threshold");
        checkClose (eq.dynamics.rangeDb, 20.0, 0.01, "and range_db is set");
        check (settingsLine (gate).contains ("Dynamics: gate, 10.0:1 below -40.0 dB"),
               "a steep ratio with a limited range is called a gate");
        check (settingsLine (gate).contains ("range 20.0 dB"), "and the range is reported, since it is holding the gain back");
        check (gate.chipLabel.startsWith ("gate @"), "the chip says the same");

        const auto expander = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"range_db": 60, "rationale": "let it fall away"})"), eq.context());

        check (settingsLine (expander).contains ("Dynamics: expander,") && ! settingsLine (expander).contains ("range"),
               "with the range opened up it is an expander, and a range of 60 is not reported");

        // A gate made without a range_db gets 20 dB from the code, not from a
        // prompt rule the model may skip: the processor is at its no-limit
        // default, the move is on the quiet side with a steep ratio.
        FakeEq fresh;
        const auto bareGate = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"acts_on": "quiet", "threshold_db": -45, "ratio": 10, "rationale": "shut the bleed"})"),
            fresh.context());

        check (! bareGate.isError, "a gate without range_db is not an error");
        checkClose (fresh.dynamics.rangeDb, 20.0, 0.01, "and gets the 20 dB default");
        check (bareGate.content.contains ("range_db was not given"), "which the reply says");

        FakeEq another;
        const auto bareCompressor = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"acts_on": "loud", "threshold_db": -20, "ratio": 10, "rationale": "clamp it"})"),
            another.context());
        // The default is for gates only: a hard compressor keeps the open range.
        check (! bareCompressor.isError && ! bareCompressor.content.contains ("range_db was not given"),
               "a loud-side move with the same ratio is left at the open range");

        const auto upward = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"ratio": 0.5, "rationale": "lift the verses"})"), eq.context());

        check (upward.content.contains ("upward compressor, 1:2.0 below"),
               "a ratio under 1 on the quiet side is an upward compressor, written the way the ratio reads");

        const auto upwardExpander = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"acts_on": "LOUD", "rationale": "x"})"), eq.context());

        check (! upwardExpander.isError && upwardExpander.content.contains ("upward expander"),
               "acts_on is read case-insensitively, and ratio under 1 on the loud side is an upward expander");

        // The refusals. Each must leave the settings alone and take no snapshot.
        const auto snapshots = static_cast<int> (eq.undoStack.size());
        const auto before    = eq.dynamics;

        const auto sideways = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"acts_on": "sideways", "threshold_db": -30, "rationale": "x"})"), eq.context());

        check (sideways.isError && sideways.content.contains ("acts_on must be"),
               "an acts_on that is neither side is an error that names the two choices");
        checkClose (eq.dynamics.thresholdDb, before.thresholdDb, 0.01,
                    "and the threshold sent alongside it is not applied");
        checkEqual (static_cast<int> (eq.undoStack.size()), snapshots, "and no snapshot is taken for a refused call");

        check (executeTool ("adjust_dynamics", juce::JSON::parse (R"({"attack_ms": "fast", "rationale": "x"})"), eq.context())
                   .content.contains ("attack_ms must be a number"),
               "a non-numeric time constant is named in the complaint");

        // Clamping at the far end, and the note that goes with it.
        const auto deep = executeTool ("adjust_dynamics", juce::JSON::parse (
            R"({"threshold_db": -80, "rationale": "x"})"), eq.context());

        checkClose (eq.dynamics.thresholdDb, -60.0, 0.01, "a threshold below the floor lands on the floor");
        check (deep.content.contains ("threshold_db -80.0 dB is outside the range"), "and the model is told where it asked for");

        // enabled on its own is a change when the processor was off.
        FakeEq off;
        const auto on = executeTool ("adjust_dynamics", juce::JSON::parse (R"({"enabled": true, "rationale": "x"})"), off.context());

        check (! on.isError && off.dynamics.enabled, "enabled true alone switches the processor on");
        check (on.content.contains ("Dynamics did this:"), "and, being on, it reports a measurement");
    }

    //--- Analysis: the table and the tool -------------------------------------
    {
        // The band centres and labels the model reads; the octave measurement
        // that fills them is exercised in SpectrumTests, against real audio.
        checkClose (aa::dsp::WindowAnalysis::lowestOctaveHz * 32.0f, 1000.0, 1.0, "report band 5 is the 1 kHz octave");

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
        check (output.content.contains ("output"), "and defaults to what is leaving the plugin");
        check (output.content.contains ("-20"), "reading the captured audio through the chain");
        check (output.chipLabel.isEmpty(),
               "measuring is not a move, so it leaves no chip");

        const auto input = executeTool ("get_analysis", juce::JSON::parse (R"({"where": "input"})"), eq.context());

        // The whole band entry, not just the level: the output's peak is also
        // -14, so a bare "-14" would pass against the wrong measurement.
        check (input.content.contains ("pre-EQ") && input.content.contains ("31Hz -14/-8"),
               "and \"input\" reads the other side of the EQ");

        const auto middle = executeTool ("get_analysis",
                                         juce::JSON::parse (R"({"where": "pre_dynamics"})"), eq.context());

        check (middle.content.contains ("31Hz -18/-12"),
               "\"pre_dynamics\" is the third point, between the two modules");

        check (executeTool ("get_analysis", juce::JSON::parse (R"({"where": "somewhere"})"), eq.context())
                   .content.contains ("31Hz -20/-14"),
               "an unknown point falls back to the output rather than failing a read");

        /*
            The dynamics telemetry is the whole reason there are three points: a
            threshold and a ratio say what the processor would do to a level, and
            only the measurement says what it did to this audio.
        */
        check (! output.content.contains ("Dynamics did this:"),
               "a switched-off processor reports nothing, rather than zero dB of something");

        eq.dynamics.enabled = true;

        const auto working = executeTool ("get_analysis", juce::var(), eq.context());

        check (working.content.contains ("Dynamics did this:") && working.content.contains ("PSR"),
               "with it on, the output measurement says what the processing did to the signal");
        check (working.content.contains ("range") && working.content.contains ("LU"),
               "including the loudness range either side of it, which is the evenness question");
        check (working.content.contains ("40% of the window"),
               "with the gain change kept as one supporting number");

        check (! executeTool ("get_analysis", juce::JSON::parse (R"({"where": "input"})"), eq.context())
                    .content.contains ("Dynamics did this:"),
               "which is said at the output only - the other points are before it");

        eq.audioCaptured = false;

        check (executeTool ("get_analysis", juce::var(), eq.context()).content.contains ("nothing has been captured"),
               "a track that has never played is reported as such, not as a dark mix");
    }

    // Labels are generated from one function so the tool result, the per-turn
    // context and the table header cannot describe the same point differently.
    {
        check (measurementLabel (MeasurePoint::output, true).contains ("post-dynamics"),
               "an output measurement says it is past the dynamics processor");
        check (! measurementLabel (MeasurePoint::output, false).contains ("dynamics"),
               "but not while the processor is switched off, when there is nothing to be past");
        check (measurementLabel (MeasurePoint::preDynamics, true) == "post-EQ, pre-dynamics",
               "and the middle point says which side of the processor it is on");
    }

    // A dynamics move level-matches, now that the trim is measured across the
    // whole chain rather than estimated from the EQ curve.
    {
        FakeEq eq;

        executeTool ("adjust_dynamics",
                     juce::JSON::parse (R"({"threshold_db": -20, "makeup_db": 6, "rationale": "glue"})"),
                     eq.context());

        checkEqual (eq.autoGainCalls, 1, "a dynamics move applies auto-gain, so makeup cannot win the A/B");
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

        check (array != nullptr && array->size() == 8, "eight tools are defined");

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
                                                                juce::JSON::parse (R"({"moves":[],"rationale":"x"})")));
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
        check (joinTextBlocks (toolUse.content) == "Lifting the top.", "the text block is readable");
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

        // The fields the loop prices and the blocks it must not keep.
        const auto detailed = parseAnthropicResponse (200, R"({
            "model": "claude-opus-5", "stop_reason": "end_turn",
            "content": [
                {"type": "thinking", "thinking": "..."},
                {"type": "text", "text": "Done."}
            ],
            "usage": {"input_tokens": 10, "output_tokens": 5, "cache_creation_input_tokens": 2000}
        })");

        check (detailed.ok && detailed.model == "claude-opus-5", "the answering model is read, for pricing a fallback");
        checkEqual (detailed.cacheCreationTokens, 2000, "cache writes are reported");
        checkEqual (static_cast<int> (detailed.content.size()), 1, "a thinking block is dropped rather than stored");

        const auto forbidden = parseAnthropicResponse (403, "{}");
        check (! forbidden.ok && ! forbidden.retryable && forbidden.errorMessage.contains ("permission"),
               "403 is fatal and says it is a permissions problem, not a key typo");

        check (parseAnthropicResponse (500, "{}").errorMessage.contains ("500"),
               "a bare server error quotes its status");
    }

    //--- Request bodies: tools come and go ------------------------------------
    {
        /*
            The wrap-up request omits the tools, and CLAUDE.md promises both wires
            drop the field rather than send an empty array. This is that promise
            as a check, since an empty tools array is a 400 on one API and
            silently ignored on the other.
        */
        LlmRequest request;
        request.provider     = Provider::anthropic;
        request.model        = "claude-sonnet-5";
        request.systemPrompt = "SYSTEM";
        request.transcript   = { Turn::userText ("hello") };

        check (! LlmClient::buildRequestBody (request).contains ("\"tools\""),
               "no tools means no tools field on the Anthropic wire");

        request.tools = toolDefinitions();
        const auto withTools = juce::JSON::parse (LlmClient::buildRequestBody (request));

        // The wrap-up: tools still on the wire, tool_choice none beside them.
        request.noToolCalls = true;
        check (LlmClient::buildRequestBody (request).contains ("\"tool_choice\"")
                   && LlmClient::buildRequestBody (request).contains ("\"tools\""),
               "the wrap-up keeps the tools and forbids calling them");
        request.noToolCalls = false;
        check (withTools.getProperty ("tools", {}).isArray(), "and an array when there is one");
        check (withTools.getProperty ("system", {})[0].getProperty ("cache_control", {}).isObject(),
               "the system block carries the cache breakpoint");

        /*
            The history breakpoints go on the last two assistant turns and
            nowhere else. The last user turn carries the injected context, which
            is different in every request, so a breakpoint there would write a
            prefix nothing later ever reads.
        */
        {
            Turn reply;
            reply.role = Role::assistant;
            reply.content.push_back (ContentBlock::makeText ("sure"));
            reply.content.push_back (ContentBlock::makeToolUse ("t1", "set_eq_band", juce::var (new juce::DynamicObject())));

            Turn result;
            result.content.push_back (ContentBlock::makeToolResult ("t1", "ok"));

            request.transcript = { Turn::userText ("one"), reply, result,
                                   reply, Turn::userText ("two"), reply, Turn::userText ("three") };

            const auto messages = juce::JSON::parse (LlmClient::buildRequestBody (request)).getProperty ("messages", {});

            auto marked = [&] (int turn)
            {
                const auto content = messages[turn].getProperty ("content", {});
                return content[content.size() - 1].getProperty ("cache_control", {}).isObject();
            };

            check (marked (5) && marked (3), "the last two assistant turns carry cache breakpoints");
            check (! marked (1), "the one before them does not");
            check (! marked (6) && ! marked (4) && ! marked (2), "no user turn does, injected or not");

            request.transcript = { Turn::userText ("hello") };
        }
        check (! withTools.hasProperty ("fallbacks"), "Sonnet is not sent fallbacks");

        request.provider = Provider::ollama;
        request.model    = "qwen2.5:7b";
        request.tools    = juce::var();

        const auto openAiBare = juce::JSON::parse (LlmClient::buildRequestBody (request));
        check (! openAiBare.hasProperty ("tools"), "no tools means no tools field on the OpenAI wire either");
        check (openAiBare.getProperty ("messages", {})[0].getProperty ("role", "").toString() == "system",
               "and the system prompt rides as the first message");

        request.tools = juce::Array<juce::var>();
        check (! juce::JSON::parse (LlmClient::buildRequestBody (request)).hasProperty ("tools"),
               "an empty array is dropped too, since some servers reject it");

        check (! LlmClient::buildHeaders (request).contains ("Authorization"),
               "a keyless provider sends no Authorization header");

        request.apiKey = "sk-test";
        check (LlmClient::buildHeaders (request).contains ("Authorization: Bearer sk-test"),
               "and a key becomes a bearer token");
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
        check (joinTextBlocks (plain.content) == "Done.", "the text comes out of choices[0].message");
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

        // The rest of the finish_reason vocabulary.
        const auto truncated = parseOpenAiResponse (200, R"({
            "choices": [{ "finish_reason": "length", "message": { "content": "On it, and" } }]
        })");

        check (truncated.ok && truncated.stopReason == "max_tokens" && ! truncated.wantsToolUse(),
               "a truncated reply is still a reply, renamed to max_tokens");

        check (! parseOpenAiResponse (200, R"({
            "choices": [{ "finish_reason": "content_filter", "message": { "content": "" } }]
        })").ok, "content_filter is a refusal, and not a usable reply");

        /*
            Malformed arguments are the small-model failure mode. The call has to
            survive the parse so the executor can answer it with an error the
            model can correct, rather than vanish and leave the model believing
            the move was made.
        */
        const auto broken = parseOpenAiResponse (200, R"({
            "choices": [{
                "finish_reason": "tool_calls",
                "message": { "tool_calls": [{ "id": "c7", "function": { "name": "adjust_eq", "arguments": "{not json" } }] }
            }]
        })");

        check (broken.ok && broken.wantsToolUse() && broken.content.size() == 1,
               "a call with unparseable arguments is kept");
        check (broken.content.size() == 1 && broken.content[0].toolUseId == "c7"
                   && broken.content[0].input.isVoid(),
               "with its id, and an empty input");

        FakeEq eq;
        const auto answered = executeTool (broken.content[0].toolName, broken.content[0].input, eq.context());
        check (answered.isError && enabledBandCount (eq.bands) == 0,
               "which the executor turns into an error rather than a move");

        // Cached tokens can exceed the prompt count on a confused server; the
        // subtraction must not go negative.
        const auto overCached = parseOpenAiResponse (200, R"({
            "choices": [{ "finish_reason": "stop", "message": { "content": "x" } }],
            "usage": { "prompt_tokens": 10, "completion_tokens": 1, "prompt_tokens_details": { "cached_tokens": 50 } }
        })");

        checkEqual (overCached.inputTokens, 0, "cache reads are capped at the prompt count");
        checkEqual (overCached.cacheReadTokens, 10, "rather than driving the input count negative");
    }

    //--- The state codec: what a damaged or old project file does -------------
    {
        check (transcriptFromStateJson (juce::var()).empty(), "no transcript is an empty transcript");
        check (transcriptFromStateJson (juce::JSON::parse (R"("not an array")")).empty(),
               "and so is the wrong type, rather than a crash on reload");

        const auto recovered = transcriptFromStateJson (juce::JSON::parse (R"([
            {"role": "user", "content": []},
            {"role": "assistant", "content": [{"type": "something_new", "text": "hi"}]},
            {"role": "narrator", "content": [{"type": "text", "text": "x"}]}
        ])"));

        checkEqual (static_cast<int> (recovered.size()), 2, "a turn with no content is dropped");
        check (recovered[0].role == Role::assistant && recovered[0].content[0].type == ContentBlock::Type::text,
               "an unknown block type degrades to text");
        check (recovered[1].role == Role::user, "and an unknown role degrades to user");

        // A chip never goes out on a wire.
        const auto result = ContentBlock::makeToolResult ("t1", "done", false, "mud -2 dB");
        check (toVar (result, true).hasProperty ("chip") && ! toVar (result, false).hasProperty ("chip"),
               "the chip label is in saved state and not in the request");
        check (! toVar (result, false).hasProperty ("is_error"),
               "and is_error is only written when it is true");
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
            const auto result = executeTool ("adjust_eq", juce::JSON::parse (json), eq.context());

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
                juce::JSON::parse (R"({"moves":[{"region":"sub","shape":"high_pass"}],"rationale":"x"})"), eq.context());

            check (! ok.isError, "a high_pass needs no gain_db");
            checkEqual (enabledBandCount (eq.bands), 1, "and still lands");
        }

        // Partial success must not be an error: gains are additive, so a model that
        // retries the whole call would apply the good move twice.
        {
            FakeEq eq;
            const auto partial = executeTool ("adjust_eq", juce::JSON::parse (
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

    //--- Agent settings -------------------------------------------------------
    {
        FakeEq    eq;
        ChatAgent agent { eq.context() };

        agent.setModel ("claude-opus-5");
        agent.setBaseUrl ("  http://proxy.local/v1/messages  ");
        check (agent.getBaseUrl() == "http://proxy.local/v1/messages", "a typed base URL is trimmed");

        agent.setModel ("");
        check (agent.getModel() == "claude-opus-5", "an empty model id is ignored rather than stored");

        agent.setProvider (Provider::deepSeek);
        check (agent.getModel() == "deepseek-chat" && agent.getBaseUrl().isEmpty(),
               "switching provider resets the model and endpoint, since the old ones mean nothing to it");

        agent.setModel ("deepseek-reasoner");
        agent.setProvider (Provider::deepSeek);
        check (agent.getModel() == "deepseek-reasoner", "but re-selecting the same provider changes nothing");
    }

    //--- The loop: one turn, no tools -----------------------------------------
    {
        /*
            Everything from here to the end drives ChatAgent through a scripted
            transport rather than a socket - the loop, the context injection, the
            round cap and the wrap-up were otherwise exercised only by ChatProbe,
            which costs inference.
        */
        LoopFixture fixture;
        auto& agent = fixture.agent;
        auto& model = fixture.model;

        model.script = [] (const LlmRequest&, int) { return textReply ("Nothing to change.", 100, 10); };

        agent.send ("   hello   ");

        check (agent.getStatus() == ChatAgent::Status::idle, "a plain reply ends the turn");
        checkEqual (static_cast<int> (model.requests.size()), 1, "with one request");
        checkEqual (static_cast<int> (agent.getTranscript().size()), 2, "and a two-turn transcript");
        check (agent.getTranscript()[0].content.size() == 1 && agent.getTranscript()[0].content[0].text == "hello",
               "the user turn is stored trimmed, and without the injected context");
        check (agent.getTranscript()[1].role == Role::assistant
                   && joinTextBlocks (agent.getTranscript()[1].content) == "Nothing to change.",
               "the reply is stored as the assistant turn");
        checkEqual (agent.getToolRoundsUsed(), 0, "no tool rounds were used");
        check (! agent.wasStoppedAtRoundCap(), "and the cap was not hit");

        // What went out.
        const auto& request = model.requests[0];

        check (request.provider == Provider::ollama && request.model == "qwen2.5:7b",
               "the request carries the agent's provider and model");
        check (request.systemPrompt == systemPrompt(), "and the fixed system prompt");
        check (request.tools.isArray() && request.tools.getArray()->size() == toolDefinitions().getArray()->size(),
               "with every tool attached");
        checkEqual (static_cast<int> (request.transcript.size()), 1, "the transcript sent is the one turn");
        check (request.transcript[0].content.size() == 2
                   && request.transcript[0].content[0].text.contains ("<current_settings>")
                   && request.transcript[0].content[0].text.contains ("<analysis>")
                   && request.transcript[0].content[1].text == "hello",
               "with the volatile context injected ahead of what the user typed");

        // Usage is accumulated and, on a local model, free.
        checkEqual (agent.getUsage().inputTokens, 100, "input tokens are counted");
        checkEqual (agent.getUsage().outputTokens, 10, "and output tokens");
        check (agent.getUsage().costKnown && agent.getUsage().estimatedCostUsd == 0.0,
               "a local model costs nothing, and that is known rather than guessed");

        agent.send ("   ");
        checkEqual (static_cast<int> (model.requests.size()), 1, "a blank message sends nothing");

        // The track description rides in the context, not the transcript.
        agent.setTrackDescription ("male vocal");
        agent.send ("more air");

        check (model.requests[1].transcript.back().content[0].text.contains ("<track>male vocal</track>"),
               "the track description is injected per turn");
        check (model.requests[1].transcript[0].content.size() == 1,
               "and only into the newest user turn, not the earlier ones");
        checkEqual (agent.getUsage().inputTokens, 200, "usage keeps accumulating across turns");
    }

    //--- The loop: a lookup before a move ---------------------------------------
    {
        LoopFixture fixture;
        auto& agent = fixture.agent;
        auto& model = fixture.model;
        auto& eq    = fixture.eq;

        model.script = [] (const LlmRequest&, int index)
        {
            if (index == 0)
                return toolReply ({ ContentBlock::makeToolUse ("toolu_v", "lookup_vocabulary",
                                                               juce::JSON::parse (R"({"word":"woolly"})")) });
            if (index == 1)
                return toolReply ({ ContentBlock::makeToolUse ("toolu_e", "adjust_eq", juce::JSON::parse (
                                        R"({"moves":[{"region":"mud","shape":"bell","gain_db":-3}],"rationale":"wool"})")) });

            return textReply ("Took some of the wool out around 300 Hz.");
        };

        agent.send ("it sounds woolly");

        check (agent.getStatus() == ChatAgent::Status::idle, "the turn ends after the lookup and the move");
        checkEqual (static_cast<int> (model.requests.size()), 3, "three requests: lookup, move, reply");

        // The lookup's answer went back to the model as a plain tool result.
        const auto& afterLookup = model.requests[1].transcript;
        auto sawAnswer = false;

        for (const auto& turn : afterLookup)
            for (const auto& block : turn.content)
                if (block.type == ContentBlock::Type::toolResult && block.toolUseId == "toolu_v")
                    sawAnswer = block.text.contains ("No entry for 'woolly'") && ! block.isError && block.chipLabel.isEmpty();

        check (sawAnswer, "the lookup result reached the next request, not an error and without a chip");
        checkClose (theOnlyBand (eq.bands).gainDb, -3.0, 1.0e-6, "and the move that followed landed");
    }

    //--- The loop: a tool round -----------------------------------------------
    {
        LoopFixture fixture;
        auto& agent = fixture.agent;
        auto& model = fixture.model;
        auto& eq    = fixture.eq;

        model.script = [] (const LlmRequest&, int index)
        {
            if (index == 0)
                return toolReply ({ ContentBlock::makeText ("Lifting the top."),
                                    ContentBlock::makeToolUse ("toolu_1", "adjust_eq", juce::JSON::parse (
                                        R"({"moves":[{"region":"air","shape":"high_shelf","gain_db":1.5}],"rationale":"air"})")) });

            return textReply ("Done - a touch more air.");
        };

        agent.send ("a bit more air");

        check (agent.getStatus() == ChatAgent::Status::idle, "the turn ends on the plain reply");
        checkEqual (static_cast<int> (model.requests.size()), 2, "two requests: the call and the reply");
        checkEqual (agent.getToolRoundsUsed(), 1, "one tool round");
        checkEqual (enabledBandCount (eq.bands), 1, "the move was executed against the plugin");
        checkClose (theOnlyBand (eq.bands).gainDb, 1.5, 0.01, "as asked");

        const auto& transcript = agent.getTranscript();
        checkEqual (static_cast<int> (transcript.size()), 4, "user, assistant call, tool result, assistant reply");
        check (transcript[1].hasToolUse(), "the tool call is kept in the transcript");
        check ((transcript[2]).hasToolResult() && transcript[2].content[0].toolUseId == "toolu_1",
               "and answered by a result keyed to its id");
        check (! transcript[2].content[0].isError && transcript[2].content[0].chipLabel.contains ("air"),
               "that carries the chip the transcript draws");
        check (everyToolCallIsAnswered (transcript), "nothing is left unanswered");

        // The second request: history plus results, no context re-injected.
        const auto& second = model.requests[1];
        checkEqual (static_cast<int> (second.transcript.size()), 3, "the second request carries the call and its result");
        check ((second.transcript[2]).hasToolResult() && second.transcript[2].content.size() == 1,
               "a tool-result turn is sent as is, with no context injected into it");
        check (second.tools.isArray(), "and the tools are still on offer");

        // Mid-round, nothing is injected anywhere: the context goes into the
        // newest plain-text user turn only, and the newest user turn here holds
        // results. The model works from those until the next thing the user says.
        check (second.transcript[0].content.size() == 1,
               "the opening user turn goes out bare on a mid-round request");
    }

    //--- The loop: parallel calls, one of them bad ----------------------------
    {
        LoopFixture fixture;
        auto& agent = fixture.agent;
        auto& model = fixture.model;

        model.script = [] (const LlmRequest&, int index)
        {
            if (index == 0)
                return toolReply ({ ContentBlock::makeToolUse ("a", "get_current_settings", juce::var()),
                                    ContentBlock::makeToolUse ("b", "no_such_tool", juce::var()),
                                    ContentBlock::makeToolUse ("c", "adjust_eq", juce::JSON::parse (
                                        R"({"moves":[{"region":"mud","shape":"bell","gain_db":-2}],"rationale":"mud"})")) });

            return textReply ("Done.");
        };

        agent.send ("do several things");

        const auto& results = agent.getTranscript()[2];

        check ((results).hasToolResult() && results.content.size() == 3,
               "three parallel calls are answered in one user turn");
        check (results.content[0].toolUseId == "a" && results.content[1].toolUseId == "b"
                   && results.content[2].toolUseId == "c",
               "in the order they were made");
        check (! results.content[0].isError && results.content[1].isError && ! results.content[2].isError,
               "with the bad one flagged and the others not");
        check (results.content[0].chipLabel.isEmpty() && results.content[2].chipLabel.isNotEmpty(),
               "and a chip only on the one that moved something");
        check (agent.getStatus() == ChatAgent::Status::idle && model.requests.size() == 2,
               "a failed tool does not end the turn - the model gets to react to it");
    }

    //--- The loop: the shapes that must end a turn cleanly --------------------
    {
        // stop_reason tool_use with no tool_use block: an empty user turn would
        // be a 400, so the turn simply ends.
        LoopFixture fixture;
        auto& agent = fixture.agent;
        auto& model = fixture.model;

        model.script = [] (const LlmRequest&, int index)
        {
            if (index == 0)
            {
                auto reply = toolReply ({ ContentBlock::makeText ("Let me think.") });
                return reply;
            }

            return textReply ("Done.");
        };

        agent.send ("hello");

        check (agent.getStatus() == ChatAgent::Status::idle, "a tool_use stop with no call ends the turn idle");
        checkEqual (static_cast<int> (model.requests.size()), 1, "without sending an empty tool-result turn");
        checkEqual (static_cast<int> (agent.getTranscript().size()), 2, "and the transcript ends on the assistant");

        // A failed request: the error is surfaced and the transcript stays legal.
        model.script = [] (const LlmRequest&, int index)
        {
            return index == 1 ? failedReply ("That API key was rejected. Check it in settings.")
                              : textReply ("Done.");
        };

        agent.send ("again");

        check (agent.getStatus() == ChatAgent::Status::failed, "a failed request fails the turn");
        check (agent.lastError().contains ("rejected"), "with the client's message");
        checkEqual (static_cast<int> (agent.getTranscript().size()), 3, "the user turn stays; no assistant turn is invented");
        check (everyToolCallIsAnswered (agent.getTranscript()), "and nothing dangles");

        // Failed is not waiting: the next message goes out and clears the error.
        agent.send ("once more");

        check (agent.getStatus() == ChatAgent::Status::idle && agent.lastError().isEmpty(),
               "a turn after a failure runs and clears the error");
    }

    //--- The loop: nothing sends while a turn is in flight --------------------
    {
        FakeEq    eq;
        ChatAgent agent { eq.context() };
        agent.setProvider (Provider::ollama);

        // A transport that never answers, which is what a slow provider looks like.
        LlmClient::Callback held;
        int                 sends = 0;

        agent.setTransport ([&] (LlmRequest, LlmClient::Callback callback)
        {
            held = std::move (callback);
            ++sends;
            return true;
        });

        agent.send ("first");
        check (agent.getStatus() == ChatAgent::Status::waiting, "the turn is in flight");

        agent.send ("second");
        checkEqual (sends, 1, "a second message while waiting is not sent");
        checkEqual (static_cast<int> (agent.getTranscript().size()), 1, "nor added to the transcript");

        agent.cancel();
        check (agent.getStatus() == ChatAgent::Status::idle, "cancel returns the agent to idle");
        checkEqual (static_cast<int> (agent.getTranscript().size()), 1, "with the question still in the transcript");

        agent.send ("third");
        checkEqual (sends, 2, "and a new message can go out");

        agent.clearTranscript();
        check (agent.getTranscript().empty() && agent.getStatus() == ChatAgent::Status::idle,
               "clearing mid-turn cancels and empties");

        // The held callbacks are never invoked; the real client drops a reply to
        // a cancelled request by generation, which is its own concern.
        held = nullptr;
    }

    //--- The loop: the round cap and the wrap-up ------------------------------
    {
        /*
            The two bugs CLAUDE.md records here: a capped turn used to fail, over
            a curve that had already moved, and a turn that ended with a tool_use
            nobody answered bricked the conversation and the saved project with
            it. The model below never stops calling tools, so the cap is the only
            thing that can end the turn.
        */
        LoopFixture fixture;
        auto& agent = fixture.agent;
        auto& model = fixture.model;
        auto& eq    = fixture.eq;

        constexpr int cap = ChatAgent::maximumToolRounds;

        model.script = [] (const LlmRequest& request, int index)
        {
            // The wrap-up is the request that forbids tool calls; the obedient model replies.
            if (request.noToolCalls)
                return textReply ("I added air in steps and ran out of room to keep checking.");

            return toolReply ({ airMove ("t" + juce::String (index)) });
        };

        agent.send ("keep adding air until it sounds right");

        check (agent.getStatus() == ChatAgent::Status::idle, "running out of rounds is not an error");
        check (agent.lastError().isEmpty(), "and leaves no error message");
        check (agent.wasStoppedAtRoundCap(), "but the cap is recorded, since the reply reads like a finished turn");
        check (agent.getToolRoundsUsed() >= cap, "and the round count says the budget was spent");

        checkEqual (static_cast<int> (model.requests.size()), cap + 2,
                    "one opening request, one per executed round, and the wrap-up");
        checkClose (theOnlyBand (eq.bands).gainDb, static_cast<double> (cap), 0.01,
                    "exactly the capped number of moves were executed; the one that hit the cap was not");
        checkEqual (eq.autoGainCalls, cap, "and the trim ran once per executed move");

        for (int i = 0; i <= cap; ++i)
            check (model.requests[static_cast<size_t> (i)].tools.isArray()
                       && ! model.requests[static_cast<size_t> (i)].noToolCalls,
                   "request " + std::to_string (i) + " offers the tools");

        check (model.requests.back().tools.isArray() && model.requests.back().noToolCalls,
               "the wrap-up request keeps them on the wire and forbids calling them");

        const auto& transcript = agent.getTranscript();

        check (everyToolCallIsAnswered (transcript), "every tool call is answered, the refused one included");
        check (transcript.back().role == Role::assistant && ! transcript.back().hasToolUse(),
               "and the transcript ends on the model's reply");

        const auto& closing = transcript[transcript.size() - 2];
        check ((closing).hasToolResult() && closing.content[0].isError,
               "the refused call is answered with an error result");
        check (closing.content[0].text.contains ("Stopped after 8 rounds")
                   && closing.content[0].text.contains ("Reply to the user now"),
               "that says why and asks for the sentence");
        check (closing.content[0].chipLabel.isEmpty(), "and draws no chip, since nothing moved");

        // The wrap-up transcript as the model saw it: legal, and ending on the
        // instruction rather than on an unanswered call.
        const auto& wrapUp = model.requests.back().transcript;
        check (everyToolCallIsAnswered (wrapUp) && (wrapUp.back()).hasToolResult(),
               "the wrap-up request ends on the closing results");

        // A reopened project gets the same legal transcript, with the cap flag
        // reset: it describes a turn that is over.
        ChatAgent reloaded { eq.context() };
        reloaded.fromState (agent.toState());

        check (everyToolCallIsAnswered (reloaded.getTranscript()) && reloaded.getTranscript().size() == transcript.size(),
               "the saved transcript reopens whole and legal");
        check (! reloaded.wasStoppedAtRoundCap(), "and a reloaded agent does not claim a cap it did not hit");

        // The next turn starts fresh.
        model.script = [] (const LlmRequest&, int) { return textReply ("Sure."); };
        agent.send ("thanks");

        check (! agent.wasStoppedAtRoundCap() && agent.getToolRoundsUsed() == 0,
               "a new turn resets the cap flag and the round count");
    }

    //--- The loop: a provider that ignores tool_choice none ---------------------
    {
        LoopFixture fixture;
        auto& agent = fixture.agent;
        auto& model = fixture.model;

        model.script = [] (const LlmRequest&, int index) { return toolReply ({ airMove ("t" + juce::String (index)) }); };

        agent.send ("never stop");

        check (agent.getStatus() == ChatAgent::Status::failed, "a tool call after tool calls were forbidden fails the turn");
        check (agent.lastError().contains ("forbidden"), "and says what happened");
        checkEqual (static_cast<int> (model.requests.size()), 10, "nothing further is sent");
        check (everyToolCallIsAnswered (agent.getTranscript()), "yet the transcript is still legal");
        check (agent.getTranscript().back().hasToolResult()
                   && agent.getTranscript().back().content[0].text.contains ("not allowed"),
               "with the last call closed by a result that says so");
        check (agent.wasStoppedAtRoundCap(), "and the cap is still on record");
    }

    //--- The rate card ---------------------------------------------------------
    {
        // The row the plugin ships with: claude-sonnet-5 at 2 USD in, 10 USD out
        // per million. It was 3/15 for a while, Sonnet 4.6's rate.
        const auto sonnet = ChatAgent::listPrice (Provider::anthropic, "claude-sonnet-5", false);
        check (sonnet.known && sonnet.inputPerMTok == 2.0 && sonnet.outputPerMTok == 10.0,
               "claude-sonnet-5 is priced at 2/10 per million");

        const auto haiku = ChatAgent::listPrice (Provider::anthropic, "claude-haiku-5-5", false);
        check (haiku.known && haiku.inputPerMTok == 0.1 && haiku.outputPerMTok == 0.5, "claude-haiku-5-5 at 0.1/0.5");

        check (! ChatAgent::listPrice (Provider::custom, "anything", false).known,
               "a provider without a rate card is unknown, not free");
        check (ChatAgent::listPrice (Provider::ollama, "qwen2.5:7b", false).inputPerMTok == 0.0,
               "and a local model is free");
    }

    //--- The loop: cost on a provider without a rate card ---------------------
    {
        FakeEq        eq;
        ChatAgent     agent { eq.context() };
        ScriptedModel model;

        agent.setProvider (Provider::custom);
        agent.setBaseUrl ("http://localhost:1234/v1/chat/completions");
        agent.setModel ("local-model");
        agent.setTransport (model.transport());

        model.script = [] (const LlmRequest&, int) { return textReply ("Hi.", 50, 5); };

        agent.send ("hello");

        check (agent.getStatus() == ChatAgent::Status::idle, "a custom endpoint needs no key");
        checkEqual (agent.getUsage().inputTokens, 50, "tokens are still counted");
        check (! agent.getUsage().costKnown, "but the cost is marked unknown rather than shown as zero");

        // The flag survives a save and reload, so the UI's caveat does too.
        ChatAgent reloaded { eq.context() };
        reloaded.fromState (agent.toState());
        check (! reloaded.getUsage().costKnown, "and the unknown-cost flag is saved with the session");
    }

    return reportChecks();
}
