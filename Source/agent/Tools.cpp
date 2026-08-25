#include "Tools.h"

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
    constexpr bool useStrictSchemas = true;

    juce::DynamicObject* newObject (juce::var& holder)
    {
        auto* object = new juce::DynamicObject();
        holder = juce::var (object);
        return object;
    }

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

        if (useStrictSchemas)
            object->setProperty ("strict", true);

        return tool;
    }

    juce::var stringProperty (const juce::String& description)
    {
        juce::var property;
        newObject (property)->setProperty ("type", "string");
        property.getDynamicObject()->setProperty ("description", description);
        return property;
    }

    juce::var numberProperty (const juce::String& description)
    {
        juce::var property;
        newObject (property)->setProperty ("type", "number");
        property.getDynamicObject()->setProperty ("description", description);
        return property;
    }

    juce::var booleanProperty (const juce::String& description)
    {
        juce::var property;
        newObject (property)->setProperty ("type", "boolean");
        property.getDynamicObject()->setProperty ("description", description);
        return property;
    }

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

    juce::String formatHz (float hz)
    {
        return hz >= 1000.0f ? juce::String (hz / 1000.0f, 1) + " kHz"
                             : juce::String (juce::roundToInt (hz)) + " Hz";
    }

    juce::String formatDb (float db)
    {
        return (db >= 0.0f ? "+" : "") + juce::String (db, 1) + " dB";
    }

    const char* shapeSchemaName (dsp::BandType type)
    {
        switch (type)
        {
            case dsp::BandType::bell:      return "bell";
            case dsp::BandType::lowShelf:  return "low_shelf";
            case dsp::BandType::highShelf: return "high_shelf";
            case dsp::BandType::highPass:  return "high_pass";
            case dsp::BandType::lowPass:   return "low_pass";
            case dsp::BandType::notch:     return "notch";
            default:                       return "bell";
        }
    }

    bool shapeUsesGain (dsp::BandType type)
    {
        return type == dsp::BandType::bell
            || type == dsp::BandType::lowShelf
            || type == dsp::BandType::highShelf;
    }

    bool shapeUsesQ (dsp::BandType type)
    {
        // Shelves have a fixed slope in the matched design, so Q is meaningless for
        // them — see Biquad.h. Saying so in the tool result stops the model from
        // trying to narrow a shelf and being confused when nothing moves.
        return type != dsp::BandType::lowShelf && type != dsp::BandType::highShelf;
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
    if (name == "bell")       { type = dsp::BandType::bell;      return true; }
    if (name == "low_shelf")  { type = dsp::BandType::lowShelf;  return true; }
    if (name == "high_shelf") { type = dsp::BandType::highShelf; return true; }
    if (name == "high_pass")  { type = dsp::BandType::highPass;  return true; }
    if (name == "low_pass")   { type = dsp::BandType::lowPass;   return true; }
    if (name == "notch")      { type = dsp::BandType::notch;     return true; }

    return false;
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
            "Optional exact centre frequency in Hz, 20 to 20000. Only set this when the "
            "user names a frequency; otherwise leave it out and let the region decide."));

        moveObject->setProperty ("shape", enumProperty (
            { "bell", "low_shelf", "high_shelf", "high_pass", "low_pass" },
            "Filter shape. Use a shelf at the extremes and a bell in between."));

        moveObject->setProperty ("gain_db", numberProperty (
            "Change in decibels, ADDED to whatever is already there. Range -12 to 12; "
            "anything beyond is clamped. Ignored for high_pass and low_pass."));

        moveObject->setProperty ("q", numberProperty (
            "Optional Q, 0.3 to 8. Default 0.7 for tonal shaping, 1.4 for corrective "
            "work, 3 or more only for a named problem frequency. Shelves ignore Q: "
            "they have a fixed slope."));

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
            "stacking a new one. Prefer named regions over raw Hz unless the user names a "
            "frequency. Prefer cuts to boosts. Never exceed 6 dB in a single move. "
            "Note that adjust_dynamics works the other way round - it sets values rather "
            "than adding to them.",
            makeSchemaObject (properties, { "moves", "rationale" })));
    }

    //--- adjust_dynamics ------------------------------------------------------
    {
        juce::var properties;
        auto* propertiesObject = newObject (properties);

        propertiesObject->setProperty ("threshold_db", numberProperty (
            "Level in dB FS where compression starts, -60 to 0. Lower catches more of "
            "the signal. This is the control that means \"more compression\"."));

        propertiesObject->setProperty ("ratio", numberProperty (
            "How hard it holds above the threshold, 1 to 20. 2 is gentle levelling, 4 is "
            "ordinary control, 8 or more is obvious. 1 does nothing."));

        propertiesObject->setProperty ("attack_ms", numberProperty (
            "How fast it clamps down, 0.1 to 200 ms. Fast catches transients and makes a "
            "sound tamer; slow lets the attack through first and is what makes a hit "
            "sound punchier."));

        propertiesObject->setProperty ("release_ms", numberProperty (
            "How fast it lets go, 5 to 2000 ms. Too fast pumps, too slow leaves the "
            "level held down between hits. The release also stretches on its own when "
            "the compressor has been working hard, so it is more forgiving than the "
            "number alone suggests."));

        propertiesObject->setProperty ("knee_db", numberProperty (
            "Width of the soft knee in dB, 0 to 24. 0 is abrupt, 6 is usual, 12 or more "
            "makes the onset gradual and is easier to get away with on vocals."));

        propertiesObject->setProperty ("makeup_db", numberProperty (
            "Gain added after compression, -12 to 24 dB, to bring the level back up to "
            "where it was. Compression makes things quieter; without makeup the user "
            "hears the change as \"worse\"."));

        propertiesObject->setProperty ("sidechain_hp_hz", numberProperty (
            "High-pass on the detector only, 20 to 500 Hz, or 0 for off. Stops a kick or "
            "a bass note from ducking the whole track. It never filters the audio."));

        propertiesObject->setProperty ("enabled", booleanProperty (
            "Rarely needed. Setting any other parameter turns the compressor on by "
            "itself; send false to switch it off without changing its settings."));

        propertiesObject->setProperty ("rationale", stringProperty (
            "One sentence explaining the move, shown to the user. Say what you changed "
            "and why, in a mixer's language, not a compressor designer's."));

        tools.add (makeTool ("adjust_dynamics",
            "Set the compressor. Unlike adjust_eq these values are ABSOLUTE - each one "
            "replaces what was there, and anything you leave out is left alone. Send only "
            "the parameters you mean to change. \"A bit more compression\" is a lower "
            "threshold, not a higher ratio. The compressor turns on automatically when "
            "you set anything, and starts disabled otherwise.",
            makeSchemaObject (properties, { "rationale" })));
    }

    //--- get_current_settings -------------------------------------------------
    {
        juce::var properties;
        newObject (properties);

        tools.add (makeTool ("get_current_settings",
            "Read the current EQ bands and compressor settings. They are already included "
            "at the start of each turn, so only call this after making changes and needing "
            "to see the result.",
            makeSchemaObject (properties, {})));
    }

    //--- get_analysis ---------------------------------------------------------
    {
        juce::var properties;
        auto* propertiesObject = newObject (properties);

        juce::var where;
        auto* whereObject = newObject (where);
        whereObject->setProperty ("type", "string");
        whereObject->setProperty ("enum", juce::var (juce::Array<juce::var> { "output", "input" }));
        whereObject->setProperty ("description",
            "\"output\" for the signal leaving the plugin, which is what the user hears - "
            "the captured audio run through the curve as it stands now. \"input\" for the "
            "signal as it arrived, before this EQ touched it.");

        propertiesObject->setProperty ("where", where);

        tools.add (makeTool ("get_analysis",
            "Measure the last audio that played: a ten-band spectrum with an average and a "
            "peak level per band, crest factor, loudness and transient density. The output "
            "measurement is already included at the start of each turn, so call this to see "
            "what a move you just made did, or with \"input\" to compare what arrived against "
            "what is leaving. The measurement carries its own age - if it is old, allow for "
            "the track having moved on rather than describing it as the present.",
            makeSchemaObject (properties, {})));
    }

    //--- undo_last_move -------------------------------------------------------
    {
        juce::var properties;
        newObject (properties);

        tools.add (makeTool ("undo_last_move",
            "Undo the most recent change, whether it came from you or from the user's "
            "hand. Use it when the user says that went too far or asks to go back.",
            makeSchemaObject (properties, {})));
    }

    //--- set_bypass -----------------------------------------------------------
    {
        juce::var properties;
        auto* propertiesObject = newObject (properties);

        juce::var bypassed;
        newObject (bypassed)->setProperty ("type", "boolean");
        bypassed.getDynamicObject()->setProperty ("description",
            "True to bypass the whole plugin, false to enable it.");

        propertiesObject->setProperty ("bypassed", bypassed);

        tools.add (makeTool ("set_bypass",
            "Bypass or un-bypass the plugin, for when the user wants to hear the "
            "difference.",
            makeSchemaObject (properties, { "bypassed" })));
    }

    return tools;
}

//==============================================================================
static juce::String describeDynamics (const DynamicsState& dynamics)
{
    if (! dynamics.enabled)
        return "Compressor: off.";

    juce::String line = "Compressor: " + juce::String (dynamics.ratio, 1) + ":1 above "
                      + juce::String (dynamics.thresholdDb, 1) + " dB, attack "
                      + juce::String (dynamics.attackMs, 1) + " ms, release "
                      + juce::String (juce::roundToInt (dynamics.releaseMs)) + " ms, knee "
                      + juce::String (dynamics.kneeDb, 1) + " dB";

    if (! juce::approximatelyEqual (dynamics.makeupDb, 0.0f))
        line += ", makeup " + formatDb (dynamics.makeupDb);

    if (dynamics.sidechainHpHz >= 20.0f)
        line += ", sidechain high-pass at " + formatHz (dynamics.sidechainHpHz);

    return line + ".";
}

juce::String describeCurrentSettings (const ToolContext& tools)
{
    const auto bands = tools.eq.readBands();

    juce::StringArray lines;

    for (int i = 0; i < dsp::EqModule::numBands; ++i)
    {
        const auto& band = bands[static_cast<size_t> (i)];

        if (! band.enabled)
            continue;

        juce::String line = "Band " + juce::String (i + 1) + ": "
                          + juce::String (shapeSchemaName (band.type)).replaceCharacter ('_', ' ')
                          + " at " + formatHz (band.frequencyHz);

        if (shapeUsesGain (band.type))
            line += ", " + formatDb (band.gainDb);

        if (shapeUsesQ (band.type))
            line += ", Q " + juce::String (band.q, 2);

        lines.add (line);
    }

    if (lines.isEmpty())
        lines.add ("The EQ is flat - no bands are active.");

    lines.add (describeDynamics (tools.dynamics.readDynamics()));

    if (tools.plugin.isBypassed())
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
                  + "\". Use bell, low_shelf, high_shelf, high_pass or low_pass.";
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

        if (centreHz > 0.0f)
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
        const auto needsGain   = shapeUsesGain (request.shape);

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

        request.q = requestedQ > 0.0f ? std::clamp (requestedQ, 0.1f, 10.0f) : 0.707f;

        return true;
    }

    ToolResult executeAdjustEq (const juce::var& input, const ToolContext& tools)
    {
        const auto* moves = input.getProperty ("moves", {}).getArray();

        if (moves == nullptr || moves->isEmpty())
            return errorResult ("No moves were given. Send at least one move.");

        // Work against a local copy that is updated as we go. Without this, two
        // moves in the same call would each see the same free slots and both claim
        // the same band — the second silently overwriting the first.
        auto bands = tools.eq.readBands();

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
            const auto shapeName  = juce::String (shapeSchemaName (request.shape));

            const auto allocation = BandAllocator::allocate (bands, request);

            if (allocation.isRefusal())
            {
                applied.add (BandAllocator::describe (allocation));
                continue;
            }

            if (! snapshotTaken)
            {
                tools.plugin.snapshotForUndo();

                // Same instant, different purpose: undo discards the move, the A/B
                // hold keeps it and lets the user flip back to how it sounded before.
                tools.plugin.holdComparisonState();

                snapshotTaken = true;
            }

            bands[static_cast<size_t> (allocation.band)] = allocation.result;
            tools.eq.writeBand (allocation.band, allocation.result);
            changed = true;

            applied.add (BandAllocator::describe (allocation));

            juce::String chip = juce::String (regionName).replaceCharacter ('_', ' ')
                              + " " + formatDb (allocation.result.gainDb) + " "
                              + shapeName.replaceCharacter ('_', ' ')
                              + " @ " + formatHz (allocation.result.frequencyHz);

            chips.add (chip);
        }

        if (changed)
            tools.plugin.applyAutoGain();

        ToolResult result;
        result.content           = applied.joinIntoString ("\n");
        result.chipLabel         = chips.joinIntoString (", ");
        result.changedParameters = changed;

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
                       + " is outside the range this compressor covers; it was set to "
                       + juce::String (value, 1) + unit + ".");

        return true;
    }

    ToolResult executeAdjustDynamics (const juce::var& input, const ToolContext& tools)
    {
        auto state = tools.dynamics.readDynamics();

        juce::StringArray notes;
        juce::String      error;

        auto changedAnything = false;

        //--- the parameters ---------------------------------------------------
        const auto read = [&] (const char* key, float lowest, float highest, const juce::String& unit, float& target)
        {
            if (error.isNotEmpty())
                return;

            if (readDynamicsValue (input, key, lowest, highest, unit, target, notes, error))
                changedAnything = true;
        };

        read ("threshold_db",    -60.0f,    0.0f, " dB", state.thresholdDb);
        read ("ratio",             1.0f,   20.0f, ":1",  state.ratio);
        read ("attack_ms",         0.1f,  200.0f, " ms", state.attackMs);
        read ("release_ms",        5.0f, 2000.0f, " ms", state.releaseMs);
        read ("knee_db",           0.0f,   24.0f, " dB", state.kneeDb);
        read ("makeup_db",       -12.0f,   24.0f, " dB", state.makeupDb);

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
                read ("sidechain_hp_hz", 20.0f, 500.0f, " Hz", state.sidechainHpHz);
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
            changedAnything = changedAnything || state.enabled != wasEnabled;
        }
        else if (changedAnything)
        {
            /*
                Setting a threshold on a compressor that is switched off changes
                nothing audible, reports success, and leaves the model believing it
                worked - the same silent no-op that a zero-gain EQ move would be.
                The module starts disabled, so anything the agent sets is a request
                for it to be doing something.
            */
            state.enabled = true;
        }

        if (! changedAnything)
            return errorResult ("No compressor parameters were given. Send at least one of "
                                "threshold_db, ratio, attack_ms, release_ms, knee_db, "
                                "makeup_db or sidechain_hp_hz.");

        //--- commit -----------------------------------------------------------
        // Same pairing as an EQ move: undo throws the change away, the A/B hold
        // keeps it and lets the user flip back to how it sounded before.
        tools.plugin.snapshotForUndo();
        tools.plugin.holdComparisonState();

        tools.dynamics.writeDynamics (state);

        /*
            No applyAutoGain here, deliberately. The trim it sets is computed from
            the EQ curve alone, so on a dynamics move it would recompute the same
            number it already had. Level-matching a compressor means measuring the
            loudness either side of it, which is stage 4 step 6.
        */

        ToolResult result;
        result.content = describeDynamics (state);

        if (! notes.isEmpty())
            result.content += "\n" + notes.joinIntoString ("\n");

        if (! wasEnabled && state.enabled && enabledVar.isVoid())
            result.content += "\nThe compressor was off and has been switched on.";

        result.chipLabel = state.enabled
                             ? "comp " + juce::String (state.ratio, 1) + ":1 @ "
                                 + juce::String (state.thresholdDb, 1) + " dB"
                             : "comp off";

        result.changedParameters = true;

        return result;
    }
}

ToolResult executeTool (const juce::String& name, const juce::var& input, const ToolContext& tools)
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
        const auto where    = input.getProperty ("where", "output").toString();
        const auto preChain = where == "input";

        ToolResult result;

        // Read-only: no chip, no undo snapshot, nothing to revert. Measuring is
        // not a move, and a chip for one would be noise in the transcript.
        result.content = describeAnalysis (tools.plugin.measureAnalysis (preChain),
                                           preChain ? "pre-EQ" : "post-EQ");
        return result;
    }

    if (name == "undo_last_move")
    {
        ToolResult result;

        if (tools.plugin.undoLastMove())
        {
            result.content           = "Undone. Current settings:\n" + describeCurrentSettings (tools);
            result.chipLabel         = "undo";
            result.changedParameters = true;
        }
        else
        {
            result.content = "There is nothing to undo.";
            result.isError = true;
        }

        return result;
    }

    if (name == "set_bypass")
    {
        const auto bypassed = static_cast<bool> (input.getProperty ("bypassed", false));

        tools.plugin.setBypassed (bypassed);

        ToolResult result;
        result.content           = bypassed ? "The plugin is now bypassed."
                                            : "The plugin is now active.";
        result.chipLabel         = bypassed ? "bypass on" : "bypass off";
        result.changedParameters = true;
        return result;
    }

    return errorResult ("There is no tool called \"" + name + "\".");
}

} // namespace aa::agent
