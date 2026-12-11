#include "Tools.h"

#include "../Format.h"

#include "Vocabulary.h"

#include "Message.h"

#include <algorithm>
#include <cmath>

namespace aa::agent
{

namespace
{
    /*
        strict: true guarantees the model's arguments validate against the schema
        exactly, which is worth having when the JSON drives filter coefficients.

        It comes with a constraint worth knowing: under strict mode the API does not
        support numerical bounds (minimum / maximum). The SDKs strip them and
        validate client-side; calling the endpoint directly, as we do, there is
        nothing to strip them for us. So the ranges live in the descriptions — where
        the model reads them anyway — and are enforced in C++ by the clamps in
        BandAllocator and again at the DSP boundary.
    */
    juce::var makeSchemaObject (const juce::var& properties, const juce::StringArray& required)
    {
        juce::var schema;
        auto* object = newObject (schema);

        object->setProperty ("type", "object");
        object->setProperty ("properties", properties);
        object->setProperty ("additionalProperties", false);

        juce::Array<juce::var> requiredArray;

        for (const auto& name : required)
            requiredArray.add (name);

        object->setProperty ("required", requiredArray);

        return schema;
    }

    juce::var makeTool (const juce::String& name,
                        const juce::String& description,
                        const juce::var& inputSchema)
    {
        juce::var tool;
        auto* object = newObject (tool);

        object->setProperty ("name", name);
        object->setProperty ("description", description);
        object->setProperty ("input_schema", inputSchema);

        object->setProperty ("strict", true);

        return tool;
    }

    /** One schema property. The three named wrappers below differ only in the
        type string, so they are wrappers rather than three copies.
    */
    juce::var typedProperty (const char* type, const juce::String& description)
    {
        juce::var property;
        auto* object = newObject (property);

        object->setProperty ("type", type);
        object->setProperty ("description", description);

        return property;
    }

    juce::var stringProperty  (const juce::String& d) { return typedProperty ("string",  d); }
    juce::var numberProperty  (const juce::String& d) { return typedProperty ("number",  d); }
    juce::var booleanProperty (const juce::String& d) { return typedProperty ("boolean", d); }

    juce::var enumProperty (const juce::StringArray& values, const juce::String& description)
    {
        juce::var property;
        auto* object = newObject (property);

        juce::Array<juce::var> allowed;

        for (const auto& value : values)
            allowed.add (value);

        object->setProperty ("type", "string");
        object->setProperty ("enum", allowed);
        object->setProperty ("description", description);

        return property;
    }
}

//==============================================================================
const std::vector<Region>& regions()
{
    // Ascending, and deliberately overlapping only a little: these are the words
    // mixers actually use, and the gaps between them are where "center_hz" earns
    // its place.
    static const std::vector<Region> list
    {
        { "sub",         45.0f },
        { "low",         90.0f },
        { "body",       180.0f },
        { "mud",        300.0f },
        { "low_mid",    500.0f },
        { "mid",       1200.0f },
        { "presence",  3500.0f },
        { "brilliance",8000.0f },
        { "air",      13000.0f }
    };

    return list;
}

float regionCentreHz (const juce::String& name)
{
    for (const auto& region : regions())
        if (name == region.name)
            return region.centreHz;

    return 0.0f;
}

bool shapeFromName (const juce::String& name, dsp::BandType& type)
{
    return dsp::bandTypeFromSchemaName (name.toRawUTF8(), type);
}

//==============================================================================
juce::var toolDefinitions()
{
    juce::Array<juce::var> tools;

    //--- adjust_eq ------------------------------------------------------------
    {
        juce::StringArray regionNames;
        juce::String      regionList;

        for (const auto& region : regions())
        {
            regionNames.add (region.name);
            regionList += (regionList.isEmpty() ? "" : ", ")
                        + juce::String (region.name) + " (~" + formatHz (region.centreHz) + ")";
        }

        juce::var moveProperties;
        auto* moveObject = newObject (moveProperties);

        moveObject->setProperty ("region", enumProperty (regionNames,
            "Which region to move. Regions map to: " + regionList + "."));

        moveObject->setProperty ("center_hz", numberProperty (
            "Exact centre frequency in Hz, 20 to 20000. Set it whenever the user names a "
            "frequency or a range edge (\"above 6 kHz\" is a high_shelf with center_hz "
            "6000), or when the measurement puts the problem between two regions. It "
            "overrides the region. Leave it out otherwise and let the region decide."));

        moveObject->setProperty ("shape", enumProperty (
            { "bell", "low_shelf", "high_shelf", "high_pass", "low_pass", "notch" },
            "Filter shape. Use a shelf at the extremes, a bell in between: when two or "
            "more bands at one end of the measurement are up or down together that is a "
            "shelf, not a bell, placed where the deviation starts. Shelves have a fixed "
            "slope and ignore Q. A notch is bottomless - it removes one frequency entirely - "
            "so use it only for hum, a whistle or a tone that should not be there at all; "
            "a resonance or ring that should come down rather than vanish is a narrow bell "
            "cut, Q 3 or more, never a notch."));

        moveObject->setProperty ("gain_db", numberProperty (
            "Change in decibels, ADDED to whatever is already there. Range -12 to 12; "
            "anything beyond is clamped. Ignored for high_pass, low_pass and notch."));

        moveObject->setProperty ("q", numberProperty (
            "Optional Q, 0.3 to 8, following the width of the problem: a bump or hole "
            "spread over two or three bands is broad, 0.7 (the default); one band wide, "
            "1.4; a single named frequency, 3 or more. Shelves ignore Q. A notch is as "
            "narrow as its Q, so give it 3 or more."));

        juce::var moveSchema = makeSchemaObject (moveProperties, { "region", "shape", "gain_db" });

        juce::var movesArray;
        auto* movesObject = newObject (movesArray);
        movesObject->setProperty ("type", "array");
        movesObject->setProperty ("items", moveSchema);
        movesObject->setProperty ("description", "One or more moves, applied in order.");

        juce::var properties;
        auto* propertiesObject = newObject (properties);
        propertiesObject->setProperty ("moves", movesArray);
        propertiesObject->setProperty ("rationale", stringProperty (
            "One sentence explaining the move, shown to the user. Say what you changed "
            "and why, in a mixer's language, not a filter designer's."));

        tools.add (makeTool ("adjust_eq",
            "Apply EQ moves. Gains are ADDITIVE to the current curve, so a second small "
            "move in the same region grows the band that is already there rather than "
            "stacking a new one. Use center_hz when the user names a frequency or the "
            "measurement puts the problem between two regions; the region words are for "
            "requests that name neither. Size an unqualified request from the measurement, "
            "not from habit. Prefer cuts to boosts: taking away the frequency that bothers "
            "someone usually sounds better than adding its neighbours, and it costs no "
            "headroom. Never exceed 6 dB on words alone, or 8 dB when the measurement shows "
            "the problem is that big; if the user asks for something drastic, make that move "
            "and say you have gone as far as is sensible in one step. "
            "Note that adjust_dynamics works the other way round - it sets values rather "
            "than adding to them.",
            makeSchemaObject (properties, { "moves", "rationale" })));
    }

    //--- adjust_dynamics ------------------------------------------------------
    {
        juce::var properties;
        auto* propertiesObject = newObject (properties);

        propertiesObject->setProperty ("acts_on", enumProperty ({ "loud", "quiet" },
            "Which side of the threshold is processed: \"loud\" for everything above it "
            "or \"quiet\" for everything below it. Loud plus a ratio above 1 is a "
            "compressor; quiet plus a ratio above 1 is an expander, and a gate once the "
            "ratio is 8 or more - a gate gets range_db 20 unless you send one. Defaults to loud."));

        propertiesObject->setProperty ("threshold_db", numberProperty (
            "Level in dB FS where the processor starts working, -60 to 0. On the loud "
            "side, lower catches more of the signal - this is the control that means "
            "\"more compression\". On the quiet side it is the level below which the "
            "signal is pushed further down, so it goes just under the quietest part you "
            "want to keep."));

        propertiesObject->setProperty ("ratio", numberProperty (
            "How hard it works, 0.1 to 20. Above 1 it pushes the processed side away "
            "from the threshold: 2 is gentle levelling, 4 ordinary control, 8 or more "
            "obvious. Below 1 it works the other way and pulls that side toward the "
            "threshold - 0.5 on the quiet side lifts quiet passages by half their "
            "distance. 1 does nothing."));

        propertiesObject->setProperty ("attack_ms", numberProperty (
            "How fast it engages, 0.1 to 200 ms. On the loud side, fast catches transients "
            "and makes a sound tamer while slow lets the attack through first, which is "
            "what makes a hit sound punchier. On the quiet side this is the opening time - "
            "a gate with a slow attack clips the front off every note."));

        propertiesObject->setProperty ("release_ms", numberProperty (
            "How fast it lets go, 5 to 2000 ms - on the quiet side, how fast it closes. "
            "Too fast pumps, too slow leaves the level held between hits. The release also "
            "stretches on its own when the processor has been working hard, so it is more "
            "forgiving than the number alone suggests."));

        propertiesObject->setProperty ("knee_db", numberProperty (
            "Width of the soft knee in dB, 0 to 24. 0 is abrupt, 6 is usual, 12 or more "
            "makes the onset gradual and is easier to get away with on vocals."));

        propertiesObject->setProperty ("makeup_db", numberProperty (
            "Gain added after compression, -12 to 24 dB, to bring the level back up to "
            "where it was. Compression makes things quieter; without makeup the user "
            "hears the change as \"worse\"."));

        propertiesObject->setProperty ("range_db", numberProperty (
            "The furthest the gain is ever moved, 0 to 60 dB. 60 is the maximum and means "
            "no limit, which is right for compression. It is what turns an expander into a "
            "usable gate: a range of 20 shuts quiet passages by 20 dB and no further, so "
            "reverb tails and room sound survive instead of being swallowed."));

        propertiesObject->setProperty ("sidechain_hp_hz", numberProperty (
            "High-pass on the detector only, 20 to 500 Hz, or 0 for off. Stops a kick or "
            "a bass note from ducking the whole track. It never filters the audio."));

        propertiesObject->setProperty ("enabled", booleanProperty (
            "Rarely needed. Setting any other parameter turns the processor on by "
            "itself; send false to switch it off without changing its settings."));

        propertiesObject->setProperty ("rationale", stringProperty (
            "One sentence explaining the move, shown to the user. Say what you changed "
            "and why, in a mixer's language, not a compressor designer's."));

        tools.add (makeTool ("adjust_dynamics",
            "Set the dynamics processor. It is a compressor, an expander, a gate, an "
            "upward compressor or an upward expander depending on acts_on and ratio - one "
            "processor, not five. Unlike adjust_eq these values are ABSOLUTE - each one "
            "replaces what was there, and anything you leave out is left alone. Send only "
            "the parameters you mean to change. \"A bit more compression\" is a lower "
            "threshold, not a higher ratio. It turns on automatically when "
            "you set anything, and starts disabled otherwise. "
            "The reply includes a fresh output measurement of what the move did, so you do "
            "not need to call get_analysis afterwards - read the before-and-after numbers "
            "in the reply instead.",
            makeSchemaObject (properties, { "rationale" })));
    }

    //--- get_current_settings -------------------------------------------------
    {
        juce::var properties;
        newObject (properties);

        tools.add (makeTool ("get_current_settings",
            "Read the current EQ bands and dynamics settings. They are already included "
            "at the start of each turn, so only call this after making changes and needing "
            "to see the result.",
            makeSchemaObject (properties, {})));
    }

    //--- get_analysis ---------------------------------------------------------
    {
        juce::var properties;
        auto* propertiesObject = newObject (properties);

        propertiesObject->setProperty ("where", enumProperty ({ "output", "pre_dynamics", "input" },
            "Where in the chain to measure, all three derived from the same captured "
            "audio. \"output\" is what the user hears - the EQ curve and then the dynamics "
            "processor run over the capture - and it is the one that says whether a move "
            "worked. \"pre_dynamics\" is what the dynamics processor is being handed, which "
            "is where to look before setting a threshold. \"input\" is the signal as it "
            "arrived, before this plugin touched it."));

        tools.add (makeTool ("get_analysis",
            "Measure the last audio that played: a ten-band spectrum with an average and a "
            "peak level per band, crest factor, loudness, PSR and loudness range, and "
            "transient density. At the output, with the dynamics processor on, it also says "
            "what the processing did to the signal - PSR, loudness and range either side of "
            "it, plus the deepest gain change and how much of the window it was working "
            "over. "
            "The output measurement is already included at the start of each turn, so call "
            "this to see what a move you just made did, or to compare two points in the "
            "chain. The measurement carries its own age - if it is old, allow for the track "
            "having moved on rather than describing it as the present.",
            makeSchemaObject (properties, {})));
    }

    //--- undo_last_move -------------------------------------------------------
    {
        juce::var properties;
        newObject (properties);

        tools.add (makeTool ("undo_last_move",
            "Undo the most recent move you made. Use it when the user says that went too "
            "far or asks to go back. It cannot take back an edit the user made by hand - "
            "only moves that came from these tools are on the stack - so do not promise "
            "to revert something they did themselves.",
            makeSchemaObject (properties, {})));
    }

    //--- reset_settings -------------------------------------------------------
    {
        juce::var properties;
        auto* propertiesObject = newObject (properties);

        propertiesObject->setProperty ("scope", enumProperty ({ "all", "eq", "dynamics" },
            "What to clear: \"all\" for the whole plugin, \"eq\" for the bands alone, or "
            "\"dynamics\" for the dynamics processor alone. Scope it when the user means "
            "only one of the two. Defaults to all."));

        propertiesObject->setProperty ("rationale", stringProperty (
            "One sentence explaining why, shown to the user."));

        tools.add (makeTool ("reset_settings",
            "Put everything back to its default: a flat EQ, the dynamics processor off "
            "and its settings as they ship. Use it when the user asks to start over, "
            "clear it, or go back to flat - rather than undoing repeatedly or zeroing "
            "bands one at a time, and not to walk back one move, which is what "
            "undo_last_move is for. Say what you cleared. It can be undone like any other move.",
            makeSchemaObject (properties, { "rationale" })));
    }

    //--- set_bypass -----------------------------------------------------------
    {
        juce::var properties;
        auto* propertiesObject = newObject (properties);

        propertiesObject->setProperty ("bypassed", booleanProperty (
            "True to bypass the whole plugin, false to enable it."));

        tools.add (makeTool ("set_bypass",
            "Bypass or un-bypass the plugin, for when the user wants to hear the "
            "difference.",
            makeSchemaObject (properties, { "bypassed" })));
    }

    //--- lookup_vocabulary ----------------------------------------------------
    {
        juce::var properties;
        auto* propertiesObject = newObject (properties);

        propertiesObject->setProperty ("word", stringProperty (
            "The timbre word to look up, as the user said it: \"woolly\", \"honky\", "
            "\"crunchy\"."));

        tools.add (makeTool ("lookup_vocabulary",
            "Look up what a word means in this plugin's vocabulary, which the user can "
            "edit. Call it for a timbre word that is not in your table before moving; it "
            "is cheap. It changes nothing.",
            makeSchemaObject (properties, { "word" })));
    }

    return tools;
}

//==============================================================================
/** What this combination of side and ratio is called on a piece of gear. The
    model is told the name as well as the numbers, because "expander" carries
    everything "ratio 4:1 below the threshold" does and it carries it in one word.
*/
static juce::String dynamicsProcessorName (const DynamicsState& dynamics)
{
    if (dynamics.actsOn == dsp::DynamicsTarget::quiet)
    {
        if (dynamics.ratio < 1.0f)
            return "upward compressor";

        // A gate is an expander with a steep ratio and a limited range: below the
        // threshold it shuts by a fixed amount rather than falling away forever.
        return dynamics.ratio >= 8.0f && dynamics.rangeDb <= 40.0f ? "gate" : "expander";
    }

    return dynamics.ratio < 1.0f ? "upward expander" : "compressor";
}

static juce::String describeDynamics (const DynamicsState& dynamics)
{
    if (! dynamics.enabled)
        return "Dynamics: off.";

    const auto ratioText = formatRatio (dynamics.ratio);

    juce::String line = "Dynamics: " + dynamicsProcessorName (dynamics) + ", " + ratioText
                      + (dynamics.actsOn == dsp::DynamicsTarget::quiet ? " below " : " above ")
                      + juce::String (dynamics.thresholdDb, 1) + " dB, attack "
                      + juce::String (dynamics.attackMs, 1) + " ms, release "
                      + juce::String (juce::roundToInt (dynamics.releaseMs)) + " ms, knee "
                      + juce::String (dynamics.kneeDb, 1) + " dB";

    // Only worth a line when it is actually holding the gain back.
    if (dynamics.rangeDb < 60.0f)
        line += ", range " + juce::String (dynamics.rangeDb, 1) + " dB";

    if (! juce::approximatelyEqual (dynamics.makeupDb, 0.0f))
        line += ", makeup " + formatDb (dynamics.makeupDb);

    if (dynamics.sidechainHpHz >= 20.0f)
        line += ", sidechain high-pass at " + formatHz (dynamics.sidechainHpHz);

    return line + ".";
}

juce::String describeCurrentSettings (PluginAccess& tools)
{
    const auto bands = tools.readBands();

    juce::StringArray lines;

    for (int i = 0; i < dsp::EqModule::numBands; ++i)
    {
        const auto& band = bands[static_cast<size_t> (i)];

        if (! band.enabled)
            continue;

        juce::String line = "Band " + juce::String (i + 1) + ": "
                          + dsp::bandTypeName (band.type)
                          + " at " + formatHz (band.frequencyHz);

        if (dsp::bandTypeUsesGain (band.type))
            line += ", " + formatDb (band.gainDb);

        if (dsp::bandTypeUsesQ (band.type))
            line += ", Q " + juce::String (band.q, 2);

        lines.add (line);
    }

    if (lines.isEmpty())
        lines.add ("The EQ is flat - no bands are active.");

    lines.add (describeDynamics (tools.readDynamics()));

    if (tools.isBypassed())
        lines.add ("The plugin is currently bypassed.");

    return lines.joinIntoString ("\n");
}

//==============================================================================
namespace
{
    ToolResult errorResult (const juce::String& message)
    {
        ToolResult result;
        result.content = message;
        result.isError = true;
        return result;
    }

    bool isNumber (const juce::var& value)
    {
        return value.isDouble() || value.isInt() || value.isInt64();
    }

    /*
        Reads one move, or says exactly what is wrong with it.

        The wording matters more than it looks: this text goes back to the model as
        a tool_result, and a precise complaint ("gain_db must be a number, not the
        string \"2 dB\"") gets a corrected retry, where "invalid input" gets the
        same mistake again.

        This is the only guard on the OpenAI-compatible wire, where we deliberately
        do not send `strict` — which is exactly the wire the small local models use.
    */
    bool parseMove (const juce::var& moveVar, int number, MoveRequest& request, juce::String& error)
    {
        const auto label = "Move " + juce::String (number) + ": ";

        if (! moveVar.isObject())
        {
            error = label + "expected an object with region, shape and gain_db.";
            return false;
        }

        const auto shapeName = moveVar.getProperty ("shape", "").toString();

        if (! shapeFromName (shapeName, request.shape))
        {
            error = label + "unknown shape \"" + shapeName
                  + "\". Use bell, low_shelf, high_shelf, high_pass, low_pass or notch.";
            return false;
        }

        //--- frequency --------------------------------------------------------
        const auto regionName = moveVar.getProperty ("region", "").toString();
        const auto centreVar  = moveVar.getProperty ("center_hz", {});

        if (! centreVar.isVoid() && ! isNumber (centreVar))
        {
            error = label + "center_hz must be a number in Hz, not " + centreVar.toString() + ".";
            return false;
        }

        const auto centreHz = static_cast<float> (static_cast<double> (centreVar));

        if (! centreVar.isVoid() && ! std::isfinite (centreHz))
        {
            error = label + "center_hz is not a finite number.";
            return false;
        }

        if (! centreVar.isVoid())
        {
            // Clamping is reported rather than done quietly: silently moving a
            // request to 20 kHz teaches the model nothing about why.
            if (centreHz < 20.0f || centreHz > 20000.0f)
            {
                error = label + "center_hz " + formatHz (centreHz)
                      + " is outside the 20 Hz to 20 kHz range this EQ covers.";
                return false;
            }

            request.frequencyHz = centreHz;
        }
        else
        {
            request.frequencyHz = regionCentreHz (regionName);

            if (request.frequencyHz <= 0.0f)
            {
                error = label + (regionName.isEmpty()
                                     ? juce::String ("no region and no center_hz. Give one of them.")
                                     : "unknown region \"" + regionName + "\".");
                return false;
            }
        }

        //--- gain -------------------------------------------------------------
        const auto gainVar     = moveVar.getProperty ("gain_db", {});
        const auto needsGain   = dsp::bandTypeUsesGain (request.shape);

        if (needsGain)
        {
            if (gainVar.isVoid())
            {
                error = label + "gain_db is required for a " + shapeName + ".";
                return false;
            }

            if (! isNumber (gainVar))
            {
                error = label + "gain_db must be a number of decibels, not "
                      + (gainVar.isString() ? "the string \"" + gainVar.toString() + "\""
                                            : gainVar.toString()) + ".";
                return false;
            }
        }

        request.gainDb = static_cast<float> (static_cast<double> (gainVar));

        if (! std::isfinite (request.gainDb))
        {
            error = label + "gain_db is not a finite number.";
            return false;
        }

        /*
            A zero-gain move on a shape that has gain would claim a band, enable it
            and change nothing — a no-op that reports success, which is worse than
            an error because the model believes it worked.
        */
        if (needsGain && std::abs (request.gainDb) < 1.0e-4f)
        {
            error = label + "gain_db is 0, which would do nothing. "
                            "Send a non-zero change, or undo_last_move to go back.";
            return false;
        }

        //--- Q ----------------------------------------------------------------
        const auto qVar = moveVar.getProperty ("q", {});

        if (! qVar.isVoid() && ! isNumber (qVar))
        {
            error = label + "q must be a number, not " + qVar.toString() + ".";
            return false;
        }

        const auto requestedQ = static_cast<float> (static_cast<double> (qVar));

        if (! qVar.isVoid() && (! std::isfinite (requestedQ) || requestedQ <= 0.0f))
        {
            error = label + "q must be a positive number between 0.1 and 10.";
            return false;
        }

        request.q = requestedQ > 0.0f ? std::clamp (requestedQ, 0.1f, 10.0f) : dsp::defaultQ;

        return true;
    }

    ToolResult executeAdjustEq (const juce::var& input, PluginAccess& tools)
    {
        const auto* moves = input.getProperty ("moves", {}).getArray();

        if (moves == nullptr || moves->isEmpty())
            return errorResult ("No moves were given. Send at least one move.");

        // Work against a local copy that is updated as we go. Without this, two
        // moves in the same call would each see the same free slots and both claim
        // the same band — the second silently overwriting the first.
        auto bands = tools.readBands();

        juce::StringArray applied;
        juce::StringArray chips;
        bool              changed = false;

        // One snapshot for the whole gesture, taken lazily just before the first
        // write: one undo step takes back everything this call did, and a call where
        // every move was refused leaves no undo entry to press through.
        bool snapshotTaken = false;

        int moveNumber = 0;
        int rejected   = 0;

        for (const auto& moveVar : *moves)
        {
            ++moveNumber;

            MoveRequest  request;
            juce::String error;

            if (! parseMove (moveVar, moveNumber, request, error))
            {
                applied.add (error);
                ++rejected;
                continue;
            }

            const auto regionName = moveVar.getProperty ("region", "").toString();
            const auto shapeName  = juce::String (dsp::bandTypeName (request.shape));

            const auto allocation = BandAllocator::allocate (bands, request);

            if (allocation.isRefusal())
            {
                applied.add (BandAllocator::describe (allocation));
                ++rejected;
                continue;
            }

            if (! snapshotTaken)
            {
                tools.snapshotForUndo();

                // Same instant, different purpose: undo discards the move, the A/B
                // hold keeps it and lets the user flip back to how it sounded before.
                tools.holdComparisonState();

                snapshotTaken = true;
            }

            bands[static_cast<size_t> (allocation.band)] = allocation.result;
            tools.writeBand (allocation.band, allocation.result);
            changed = true;

            applied.add (BandAllocator::describe (allocation));

            juce::String chip = juce::String (regionName).replaceCharacter ('_', ' ')
                              + " " + formatDb (allocation.result.gainDb) + " "
                              + shapeName
                              + " @ " + formatHz (allocation.result.frequencyHz);

            chips.add (chip);
        }

        if (changed)
            tools.applyAutoGain();

        ToolResult result;
        result.content           = applied.joinIntoString ("\n");
        result.chipLabel         = chips.joinIntoString (", ");

        /*
            is_error is set only when nothing landed at all.

            A partial success must NOT be flagged as an error, because gains are
            additive: a model that reads "error" after two of three moves applied
            will retry the whole call and apply those two a second time. The text
            names which moves failed, so it can retry just those.
        */
        if (! changed)
        {
            result.isError = true;

            if (rejected > 0)
                result.content += "\nNothing was changed. Fix the above and call adjust_eq again.";
        }
        else if (rejected > 0)
        {
            result.content += "\nThe other moves were applied. Do not send them again - "
                              "gains are additive and they would be applied twice.";
        }

        return result;
    }

    //==========================================================================
    /** Reads one dynamics parameter if the model sent it, clamps it to range, and
        says so when clamping changed the value.

        Clamped rather than refused, which is the opposite of what parseMove does
        with an out-of-range frequency. The reason is that these values are
        absolute: a threshold of -80 asks for something the plugin cannot do but
        leaves no doubt about the intent, and landing on -60 is what the user
        asked for as nearly as the plugin can manage. An out-of-range EQ centre,
        by contrast, is usually a misunderstanding worth sending back.
    */
    bool readDynamicsValue (const juce::var& input,
                            const char*      key,
                            float            lowest,
                            float            highest,
                            const juce::String& unit,
                            float&           value,
                            juce::StringArray& notes,
                            juce::String&    error)
    {
        const auto sent = input.getProperty (key, {});

        if (sent.isVoid())
            return false;

        if (! isNumber (sent))
        {
            error = juce::String (key) + " must be a number, not "
                  + (sent.isString() ? "the string \"" + sent.toString() + "\""
                                     : sent.toString()) + ".";
            return false;
        }

        const auto requested = static_cast<float> (static_cast<double> (sent));

        if (! std::isfinite (requested))
        {
            error = juce::String (key) + " is not a finite number.";
            return false;
        }

        value = std::clamp (requested, lowest, highest);

        if (! juce::approximatelyEqual (value, requested))
            notes.add (juce::String (key) + " " + juce::String (requested, 1) + unit
                       + " is outside the range this processor covers; it was set to "
                       + juce::String (value, 1) + unit + ".");

        return true;
    }

    ToolResult executeAdjustDynamics (const juce::var& input, PluginAccess& tools)
    {
        auto state = tools.readDynamics();

        juce::StringArray notes;
        juce::String      error;

        auto changedAnything = false;
        auto anythingGiven   = false;

        //--- the parameters ---------------------------------------------------
        const auto read = [&] (const char* key, float lowest, float highest, const juce::String& unit, float& target)
        {
            if (error.isNotEmpty())
                return;

            if (readDynamicsValue (input, key, lowest, highest, unit, target, notes, error))
                changedAnything = anythingGiven = true;
        };

        using namespace dsp::dynamicsLimits;

        read ("threshold_db", thresholdDb[0], thresholdDb[1], " dB", state.thresholdDb);
        read ("ratio",        ratio[0],       ratio[1],       ":1",  state.ratio);
        read ("attack_ms",    attackMs[0],    attackMs[1],    " ms", state.attackMs);
        read ("release_ms",   releaseMs[0],   releaseMs[1],   " ms", state.releaseMs);
        read ("knee_db",      kneeDb[0],      kneeDb[1],      " dB", state.kneeDb);
        read ("makeup_db",    makeupDb[0],    makeupDb[1],    " dB", state.makeupDb);
        read ("range_db",     rangeDb[0],     rangeDb[1],     " dB", state.rangeDb);

        //--- which side of the threshold it works on --------------------------
        const auto actsOnVar = input.getProperty ("acts_on", {});

        if (error.isEmpty() && ! actsOnVar.isVoid())
        {
            const auto requested = actsOnVar.toString().trim().toLowerCase();

            if (requested == "quiet" || requested == "loud")
            {
                const auto quiet = requested == "quiet";

                anythingGiven     = true;
                changedAnything   = changedAnything || quiet != (state.actsOn == dsp::DynamicsTarget::quiet);
                state.actsOn = (quiet) ? dsp::DynamicsTarget::quiet : dsp::DynamicsTarget::loud;
            }
            else
            {
                // Named rather than described, for the same reason the numeric
                // complaints are: the model retries a precise one correctly.
                error = "acts_on must be \"loud\" or \"quiet\", not \""
                          + actsOnVar.toString() + "\".";
            }
        }

        /*
            A gate without a range swallows reverb tails and room sound, and the
            prompt rule saying so was the one the model ignored most. So the
            default is in code: a quiet-side move with a steep ratio that sends no
            range_db, on a processor still at its no-limit default, gets 20 dB.
        */
        if (error.isEmpty() && input.getProperty ("range_db", {}).isVoid()
            && state.actsOn == dsp::DynamicsTarget::quiet && state.ratio >= 8.0f
            && state.rangeDb >= dsp::dynamicsLimits::rangeDb[1])
        {
            state.rangeDb   = 20.0f;
            changedAnything = true;
            notes.add ("range_db was not given, so this gate closes by 20 dB and no further; "
                       "send range_db to change that.");
        }

        if (error.isEmpty())
        {
            // Zero is the one value outside the range that means something: off.
            const auto sidechain = input.getProperty ("sidechain_hp_hz", {});

            if (! sidechain.isVoid() && isNumber (sidechain)
                && static_cast<double> (sidechain) <= 0.0)
            {
                state.sidechainHpHz = 0.0f;
                changedAnything     = true;
            }
            else
            {
                read ("sidechain_hp_hz", dsp::dynamicsLimits::sidechainHpHz[0], dsp::dynamicsLimits::sidechainHpHz[1],
                      " Hz", state.sidechainHpHz);
            }
        }

        if (error.isNotEmpty())
            return errorResult (error + " Nothing was changed.");

        //--- enabled ----------------------------------------------------------
        const auto enabledVar = input.getProperty ("enabled", {});
        const auto wasEnabled = state.enabled;

        if (! enabledVar.isVoid())
        {
            state.enabled   = static_cast<bool> (enabledVar);
            anythingGiven   = true;
            changedAnything = changedAnything || state.enabled != wasEnabled;
        }
        else if (changedAnything)
        {
            /*
                Setting a threshold on a processor that is switched off changes
                nothing audible, reports success, and leaves the model believing it
                worked - the same silent no-op that a zero-gain EQ move would be.
                The module starts disabled, so anything the agent sets is a request
                for it to be doing something.
            */
            state.enabled = true;
        }

        if (! changedAnything)
        {
            if (! anythingGiven)
                return errorResult ("No dynamics parameters were given. Send at least one of "
                                    "acts_on, threshold_db, ratio, attack_ms, release_ms, knee_db, "
                                    "makeup_db, range_db or sidechain_hp_hz.");

            // Something was sent, but it is what the processor already was. Saying
            // "nothing was given" here sent the model looking for a missing field.
            return errorResult (juce::String ("Nothing changed: the dynamics processor is already ")
                                + (state.enabled ? "on" : "off") + " and acting on the "
                                + (state.actsOn == dsp::DynamicsTarget::quiet ? "quiet" : "loud")
                                + " side. Send a different value, or another parameter.");
        }

        //--- commit -----------------------------------------------------------
        // Same pairing as an EQ move: undo throws the change away, the A/B hold
        // keeps it and lets the user flip back to how it sounded before.
        tools.snapshotForUndo();
        tools.holdComparisonState();

        tools.writeDynamics (state);

        /*
            Auto-gain, the same as an EQ move, and only possible since step 6: the
            trim is now the measured loudness difference across the whole chain
            rather than an estimate from the EQ curve, so it can level-match
            compression and its makeup gain. Without it an over-generous makeup
            wins every A/B by being louder, which is exactly the dishonesty the
            trim exists to remove.
        */
        tools.applyAutoGain();

        ToolResult result;
        result.content = describeDynamics (state);

        if (! notes.isEmpty())
            result.content += "\n" + notes.joinIntoString ("\n");

        if (! wasEnabled && state.enabled && enabledVar.isVoid())
            result.content += "\nThe dynamics processor was off and has been switched on.";

        /*
            The measurement comes back with the move, rather than waiting to be
            asked for.

            Two reasons, and the second is the one that matters. The cheap one is
            rounds: a set-then-check pattern used two API round trips where the
            second carried no new instruction, and rounds are budgeted - see
            ChatAgent::maximumToolRounds. The real one is that a check the model
            has to remember to make is a check it sometimes skips, and then it
            reports a threshold set above everything that played as a job done.
            Handing it back unasked makes "did that work?" unskippable.

            Only while the processor is on. Switched off, the output is the
            pre-dynamics audio and there is nothing the move did to describe.

            `measurementLabel` names the point, here as everywhere - the label is
            never written by hand, or the tool result and the per-turn context
            drift apart and the model cannot tell which it is reading.
        */
        if (state.enabled)
            result.content += "\n\n" + describeAnalysis (tools.measureAnalysis (MeasurePoint::output),
                                                         measurementLabel (MeasurePoint::output, true));

        // Short enough for a transcript chip: what it is, and where it is working.
        result.chipLabel = state.enabled
                             ? dynamicsProcessorName (state) + " @ "
                                 + juce::String (state.thresholdDb, 1) + " dB"
                             : "dynamics off";


        return result;
    }
}

ToolResult executeTool (const juce::String& name, const juce::var& input, PluginAccess& tools)
{
    if (name == "adjust_eq")
        return executeAdjustEq (input, tools);

    if (name == "adjust_dynamics")
        return executeAdjustDynamics (input, tools);

    if (name == "get_current_settings")
    {
        ToolResult result;
        result.content = describeCurrentSettings (tools);
        return result;
    }

    if (name == "get_analysis")
    {
        const auto where = input.getProperty ("where", "output").toString();

        const auto point = where == "input"        ? MeasurePoint::input
                         : where == "pre_dynamics" ? MeasurePoint::preDynamics
                                                   : MeasurePoint::output;

        ToolResult result;

        // Read-only: no chip, no undo snapshot, nothing to revert. Measuring is
        // not a move, and a chip for one would be noise in the transcript.
        result.content = describeAnalysis (tools.measureAnalysis (point),
                                           measurementLabel (point, tools.readDynamics().enabled));
        return result;
    }

    if (name == "undo_last_move")
    {
        ToolResult result;

        if (tools.undoLastMove())
        {
            result.content           = "Undone. Current settings:\n" + describeCurrentSettings (tools);
            result.chipLabel         = "undo";
        }
        else
        {
            result.content = "There is nothing to undo.";
            result.isError = true;
        }

        return result;
    }

    if (name == "reset_settings")
    {
        using Scope = PluginAccess::ResetScope;

        const auto requested = input.getProperty ("scope", "all").toString().trim().toLowerCase();

        auto scope = Scope::all;

        if (requested == "eq")            scope = Scope::eq;
        else if (requested == "dynamics") scope = Scope::dynamics;
        else if (requested.isNotEmpty() && requested != "all")
            return errorResult ("scope must be \"all\", \"eq\" or \"dynamics\", not \""
                                  + requested + "\". Nothing was changed.");

        // The same pairing as any other move: undo throws the reset away, the A/B
        // hold keeps it, so "clear it" is not a one-way door.
        tools.snapshotForUndo();
        tools.holdComparisonState();

        tools.resetToDefaults (scope);

        ToolResult result;
        result.content = (scope == Scope::eq       ? juce::String ("The EQ is back to flat.")
                        : scope == Scope::dynamics ? juce::String ("The dynamics processor is back to its defaults and switched off.")
                                                   : juce::String ("Everything is back to its defaults: the EQ is flat and the dynamics processor is off."))
                       + "\nCurrent settings:\n" + describeCurrentSettings (tools);

        result.chipLabel         = scope == Scope::eq       ? "reset eq"
                                 : scope == Scope::dynamics ? "reset dynamics"
                                                            : "reset all";
        return result;
    }

    if (name == "set_bypass")
    {
        const auto bypassed = static_cast<bool> (input.getProperty ("bypassed", false));

        tools.setBypassed (bypassed);

        ToolResult result;
        result.content           = bypassed ? "The plugin is now bypassed."
                                            : "The plugin is now active.";
        result.chipLabel         = bypassed ? "bypass on" : "bypass off";
        return result;
    }

    if (name == "lookup_vocabulary")
    {
        const auto word = input.getProperty ("word", {}).toString().trim();

        if (word.isEmpty())
            return errorResult ("lookup_vocabulary needs a word.");

        // Read-only, like get_analysis: no chip, no snapshot. An unknown word is
        // an answer, not a failure - the model is told to use its own reading.
        ToolResult result;

        if (const auto* entry = vocabulary().find (word))
        {
            result.content = entry->word + ": " + entry->meaning;

            if (entry->synonyms.size() > 0)
                result.content << " Also: " << entry->synonyms.joinIntoString (", ") << ".";

            if (entry->source.isNotEmpty())
                result.content << " (" << entry->source << ")";
        }
        else
        {
            result.content = "No entry for '" + word + "'. Use the measurement and your own reading.";
        }

        return result;
    }

    return errorResult ("There is no tool called \"" + name + "\".");
}

} // namespace aa::agent
