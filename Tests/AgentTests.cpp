/*
    Checks for the agent layer that need no network and no API key: the wire
    format, the tool surface, and the band allocator.

    The allocator is the part worth testing hardest. Its failure mode is not a
    crash — it is four overlapping bells stacked on one region after a three-turn
    conversation, which looks like the model being stupid and is actually us.
*/

#include "agent/BandAllocator.h"
#include "agent/Message.h"
#include "agent/Tools.h"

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
    struct FakeEq final : EqAccess
    {
        BandStates              bands {};
        bool                    bypassed      = false;
        std::vector<BandStates> undoStack;
        int                     autoGainCalls = 0;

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

        void applyAutoGain() override { ++autoGainCalls; }
    };

    juce::var parseInput (const juce::String& json)
    {
        return juce::JSON::parse (json);
    }
}

//==============================================================================
int main()
{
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
        })"), eq);

        check (! result.isError, "a two-move call succeeds");
        check (result.changedParameters, "and reports that it changed something");
        checkEqual (enabledBandCount (eq.bands), 2, "two moves in one call land on two bands");
        checkEqual (eq.autoGainCalls, 1, "auto gain runs once for the whole call");
        checkEqual (static_cast<int> (eq.undoStack.size()), 1, "and one undo snapshot covers it");
        check (result.chipLabel.contains ("air") && result.chipLabel.contains ("mud"),
               "the chip names both moves");

        // Undo takes back the whole gesture, not one band of it.
        check (eq.undoLastMove(), "undo succeeds");
        checkEqual (enabledBandCount (eq.bands), 0, "and takes back both moves at once");
    }

    {
        FakeEq eq;

        check (executeTool ("adjust_eq", parseInput (R"({"moves": [], "rationale": "x"})"), eq).isError,
               "an empty move list is an error");

        check (executeTool ("adjust_eq", parseInput (
                   R"({"moves":[{"region":"nowhere","shape":"bell","gain_db":3}],"rationale":"x"})"), eq).isError,
               "an unknown region is an error rather than a crash");

        check (executeTool ("adjust_eq", parseInput (
                   R"({"moves":[{"region":"air","shape":"comb","gain_db":3}],"rationale":"x"})"), eq).isError,
               "an unknown shape is an error rather than a crash");

        check (executeTool ("undo_last_move", juce::var(), eq).isError,
               "undo with nothing to undo is an error the model can read");

        check (executeTool ("no_such_tool", juce::var(), eq).isError, "an unknown tool is an error");

        // center_hz overrides the region, which is what "cut at 3 kHz exactly" needs.
        executeTool ("adjust_eq", parseInput (
            R"({"moves":[{"region":"mid","center_hz":3000,"shape":"bell","gain_db":-3}],"rationale":"x"})"), eq);

        bool found = false;

        for (const auto& band : eq.bands)
            if (band.enabled && std::abs (band.frequencyHz - 3000.0f) < 1.0f)
                found = true;

        check (found, "center_hz overrides the region's centre");

        executeTool ("set_bypass", parseInput (R"({"bypassed": true})"), eq);
        check (eq.bypassed, "set_bypass works");
        check (describeCurrentSettings (eq).contains ("bypassed"), "and the settings summary says so");
    }

    //--- Tool schemas ---------------------------------------------------------
    {
        const auto tools = toolDefinitions();
        const auto* array = tools.getArray();

        check (array != nullptr && array->size() == 4, "four tools are defined");

        bool sawAdjust = false;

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
        }

        check (sawAdjust, "adjust_eq is among them");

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
        const auto request = toRequestJson (transcript);
        const auto* turns  = request.getArray();
        check (turns != nullptr && turns->size() == 3, "the request has one entry per turn");
        check ((*turns)[2].getProperty ("content", {}).getArray()->size() == 2,
               "both tool results ride in a single user message");
    }

    //--- Response parsing -----------------------------------------------------
    {
        const auto toolUse = parseResponse (200, R"({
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

        const auto plain = parseResponse (200, R"({
            "stop_reason": "end_turn", "content": [{"type": "text", "text": "Done."}], "usage": {}
        })");

        check (plain.ok && ! plain.wantsToolUse(), "an end_turn response is a plain reply");

        // A refusal is HTTP 200 with a stop_reason that has to be checked first.
        const auto refusal = parseResponse (200, R"({"stop_reason": "refusal", "content": [], "usage": {}})");
        check (! refusal.ok, "a refusal is not treated as a usable reply");

        const auto unauthorised = parseResponse (401, R"({"error": {"message": "invalid x-api-key"}})");
        check (! unauthorised.ok && ! unauthorised.retryable, "401 is fatal");
        check (unauthorised.errorMessage.containsIgnoreCase ("key"), "and says so in the user's language");

        const auto rateLimited = parseResponse (429, "{}");
        check (! rateLimited.ok && rateLimited.retryable, "429 is retryable");

        const auto serverError = parseResponse (529, "{}");
        check (serverError.retryable, "529 is retryable");

        const auto badRequest = parseResponse (400, R"({"error": {"message": "messages: must not be empty"}})");
        check (badRequest.errorMessage.contains ("must not be empty"),
               "a 400 surfaces the API's own message rather than a shrug");
        check (! badRequest.retryable, "400 is not retryable");

        const auto offline = parseResponse (0, "");
        check (! offline.ok && offline.retryable, "a failed connection is retryable");

        check (! parseResponse (200, "not json at all").ok, "garbage does not parse as success");
    }

    std::printf ("\n%d checks, %d failed\n", checksRun, checksFailed);

    return checksFailed == 0 ? 0 : 1;
}
