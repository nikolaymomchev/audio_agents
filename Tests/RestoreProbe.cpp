/*
    The degrade-and-restore battery's C++ side: three subcommands that the
    Inspect task in eval/battery.py drives, one job directory per run.

      RestoreProbe prepare <jobdir>   reads job.json ({"item": ..., "clips_dir": ...}),
                                      cuts the degraded material and prints, as JSON,
                                      what the agent is to be sent: the user text
                                      (measurement context plus the item's sentence),
                                      the system prompt and the prompt hash.
      RestoreProbe serve <jobdir>     the plugin's tools as an MCP server over stdio,
                                      against that material. Mirrors the state to
                                      state.json after every call.
      RestoreProbe score <jobdir>     scores state.json against the untouched clip
                                      with eval::score and prints the verdict; with
                                      --baselines also the oracle, no-move and random
                                      records.

    The loop around the model, the reply judge, repetition, parallelism and the
    run log are Inspect's. What stays here is what only this code can do: build
    the material with the plugin's own filters, serve the plugin's real tools
    and score with the one scorer RestoreTests proves offline.

    Nothing but JSON goes to stdout; diagnostics go to <jobdir>/server.log.
*/

#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>
#include <juce_events/juce_events.h>

#include "Material.h"
#include "MaterialEq.h"
#include "ProbeSupport.h"
#include "Restore.h"
#include "agent/SystemPrompt.h"
#include "agent/Tools.h"

using namespace aa;
using namespace aa::agent;
using namespace aa::eval;
using aa::tests::MaterialEq;
using aa::tests::argumentValue;

namespace
{
    // Synthetic clips are cut the way CalibrationProbe cuts them, so the two
    // synthetic controls hear the same material the probe always did.
    constexpr double syntheticSampleRate = 48000.0;
    constexpr double syntheticSeconds    = 20.0;

    //==========================================================================
    //--- clips ------------------------------------------------------------------
    struct ClipStore
    {
        juce::File               dir;
        juce::AudioFormatManager formats;

        ClipStore() { formats.registerBasicFormats(); }

        /** A clip by id: a FLAC from the corpus, or one of Material.h's
            synthetic sources. The file's own sample rate is used throughout,
            so a 16 kHz bass stem is measured and scored at 16 kHz.
        */
        bool load (const juce::String& clipId, juce::AudioBuffer<float>& out, double& sampleRate, juce::String& error)
        {
            if (clipId.startsWith ("synthetic:"))
            {
                const auto name = clipId.fromFirstOccurrenceOf (":", false, false);
                sampleRate = syntheticSampleRate;

                if (aa::tests::material::makeSynthetic (name, sampleRate, syntheticSeconds, out))
                    return true;

                error = "no synthetic source called " + name;
                return false;
            }

            const auto file = dir.getChildFile (clipId + ".flac");
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));

            if (reader == nullptr)
            {
                error = "cannot read " + file.getFullPathName();
                return false;
            }

            const auto numSamples = static_cast<int> (reader->lengthInSamples);

            out.setSize (static_cast<int> (reader->numChannels), numSamples);
            reader->read (&out, 0, numSamples, 0, true, true);
            sampleRate = reader->sampleRate;

            return numSamples > 0;
        }
    };
    //==========================================================================
    //--- the material for an item -----------------------------------------------
    struct Prepared
    {
        bool         ok = false;
        juce::String error;
        Material     material;
    };

    Prepared prepareItem (const Item& item, ClipStore& clips)
    {
        Prepared prepared;

        juce::AudioBuffer<float> reference;
        double                   sampleRate = 0.0;

        if (! clips.load (item.clipId, reference, sampleRate, prepared.error))
            return prepared;

        juce::AudioBuffer<float>  bleed;
        juce::AudioBuffer<float>* bleedSource = nullptr;

        if (item.deg.kind == Degradation::Kind::bleed && item.deg.bleedClip.isNotEmpty())
        {
            double bleedRate = 0.0;

            if (! clips.load (item.deg.bleedClip, bleed, bleedRate, prepared.error))
                return prepared;

            bleedSource = &bleed;
        }

        prepared.material = prepareMaterial (item, reference, sampleRate, bleedSource);
        prepared.ok       = true;

        return prepared;
    }

    /** The measuring fake an item's turn runs against: the degraded audio
        behind the real analysis, starting from the item's preset bands.
    */
    MaterialEq makeEq (const Material& material)
    {
        MaterialEq eq;
        eq.material   = material.input;
        eq.sampleRate = material.sampleRate;
        eq.bands      = material.presetBands;
        return eq;
    }

    //==========================================================================
    //--- state as JSON ------------------------------------------------------------
    /*
        The agent-layer structs, spelled the way the tool schema spells them. This
        is what the serve process hands back to the runner, and what a run's
        `final_state` carries, so a line in the output can be re-scored later
        without the model.
    */
    juce::var stateToVar (const BandStates& bands, const DynamicsState& dynamics)
    {
        juce::Array<juce::var> bandList;

        for (const auto& band : bands)
            bandList.add (object ({ { "enabled", band.enabled },
                                    { "type",    dsp::bandTypeSchemaName (band.type) },
                                    { "hz",      band.frequencyHz },
                                    { "gain_db", band.gainDb },
                                    { "q",       band.q } }));

        return object ({ { "bands", bandList },
                         { "dynamics", object ({ { "enabled",         dynamics.enabled },
                                                 { "threshold_db",    dynamics.thresholdDb },
                                                 { "ratio",           dynamics.ratio },
                                                 { "attack_ms",       dynamics.attackMs },
                                                 { "release_ms",      dynamics.releaseMs },
                                                 { "knee_db",         dynamics.kneeDb },
                                                 { "makeup_db",       dynamics.makeupDb },
                                                 { "sidechain_hp_hz", dynamics.sidechainHpHz },
                                                 { "acts_on",         dynamics.actsOn == dsp::DynamicsTarget::quiet ? "quiet" : "loud" },
                                                 { "range_db",        dynamics.rangeDb } }) } });
    }

    bool stateFromVar (const juce::var& state, BandStates& bands, DynamicsState& dynamics, juce::String& error)
    {
        const auto bandList = state.getProperty ("bands", juce::var());

        if (! bandList.isArray() || bandList.size() != static_cast<int> (bands.size()))
        {
            error = "state has no band list of " + juce::String (static_cast<int> (bands.size()));
            return false;
        }

        for (size_t i = 0; i < bands.size(); ++i)
        {
            const auto& b    = bandList[static_cast<int> (i)];
            auto&       band = bands[i];

            band.enabled     = static_cast<bool> (b.getProperty ("enabled", false));
            band.frequencyHz = floatProperty (b, "hz", 1000.0f);
            band.gainDb      = floatProperty (b, "gain_db", 0.0f);
            band.q           = floatProperty (b, "q", 0.707f);

            if (! dsp::bandTypeFromSchemaName (b.getProperty ("type", "bell").toString().toRawUTF8(), band.type))
            {
                error = "band " + juce::String (static_cast<int> (i)) + " has an unknown type";
                return false;
            }
        }

        const auto d = state.getProperty ("dynamics", juce::var());

        if (! d.isObject())
        {
            error = "state has no dynamics object";
            return false;
        }

        dynamics.enabled       = static_cast<bool> (d.getProperty ("enabled", false));
        dynamics.thresholdDb   = floatProperty (d, "threshold_db", -18.0f);
        dynamics.ratio         = floatProperty (d, "ratio", 4.0f);
        dynamics.attackMs      = floatProperty (d, "attack_ms", 10.0f);
        dynamics.releaseMs     = floatProperty (d, "release_ms", 100.0f);
        dynamics.kneeDb        = floatProperty (d, "knee_db", 6.0f);
        dynamics.makeupDb      = floatProperty (d, "makeup_db", 0.0f);
        dynamics.sidechainHpHz = floatProperty (d, "sidechain_hp_hz", 0.0f);
        dynamics.actsOn = (d.getProperty ("acts_on", "loud").toString() == "quiet") ? dsp::DynamicsTarget::quiet : dsp::DynamicsTarget::loud;
        dynamics.rangeDb       = floatProperty (d, "range_db", 60.0f);

        return true;
    }

    juce::var scoresToVar (const Scores& s)
    {
        return object ({ { "has_curve",          s.hasCurve },
                         { "f",                  s.F },
                         { "rms_before",         s.rmsBefore },
                         { "rms_after",          s.rmsAfter },
                         { "centre_residual_db", s.centreResidualDb },
                         { "collateral_db",      s.collateralDb },

                         { "lsd_before",    s.lsdBefore },
                         { "lsd_after",     s.lsdAfter },
                         { "lsd_f",         s.lsdF },
                         { "mrstft_before", s.mrstftBefore },
                         { "mrstft_after",  s.mrstftAfter },
                         { "mrstft_f",      s.mrstftF },

                         { "psr_ref",    s.psrRef },
                         { "psr_before", s.psrBefore },
                         { "psr_out",    s.psrOut },
                         { "psr_f",      s.psrF },
                         { "lra_ref",    s.lraRef },
                         { "lra_before", s.lraBefore },
                         { "lra_out",    s.lraOut },
                         { "lra_f",      s.lraF },
                         { "has_lra",    s.hasLra },
                         { "transients_ref", s.transientsRef },
                         { "transients_out", s.transientsOut },

                         { "has_sections",        s.hasSections },
                         { "section_diff_ref",    s.sectionDiffRef },
                         { "section_diff_before", s.sectionDiffBefore },
                         { "section_diff_out",    s.sectionDiffOut },

                         { "has_gaps",             s.hasGaps },
                         { "gap_energy_before_db", s.gapEnergyBeforeDb },
                         { "gap_energy_out_db",    s.gapEnergyOutDb },
                         { "gap_f",                s.gapF },

                         { "largest_eq_move_db", s.largestEqMoveDb },
                         { "dynamics_engaged",   s.dynamicsEngaged } });
    }

    //==========================================================================
    //--- what a turn produced ---------------------------------------------------
    struct ToolCall
    {
        juce::String name;
        juce::var    input;
        bool         isError = false;
        juce::String content;
    };

    juce::var toolCallsToVar (const std::vector<ToolCall>& calls)
    {
        juce::Array<juce::var> list;

        for (const auto& call : calls)
            list.add (object ({ { "name",     call.name },
                                { "input",    call.input },
                                { "is_error", call.isError },
                                { "content",  call.content } }));

        return list;
    }

    /** Tokens and cost, summed over however many models answered. */

    //==========================================================================
    //--- the job ------------------------------------------------------------------
    /** What prepare, serve and score share: the item and the material, rebuilt
        from job.json by each process the same way, so what the agent is told,
        what its tools act on and what is scored are one clip.
    */
    struct Job
    {
        juce::File jobDir;
        Item       item;
        Material   material;
        juce::String error;

        bool load()
        {
            const auto job = juce::JSON::parse (jobDir.getChildFile ("job.json"));

            if (! job.isObject())
            {
                error = "no job.json in " + jobDir.getFullPathName();
                return false;
            }

            if (! Item::fromVar (job.getProperty ("item", juce::var()), item, error))
                return false;

            ClipStore clips;
            clips.dir = juce::File (job.getProperty ("clips_dir", "").toString());

            const auto prepared = prepareItem (item, clips);

            if (! prepared.ok)
            {
                error = prepared.error;
                return false;
            }

            material = prepared.material;
            return true;
        }

        /** A gap item whose clip never gets under the bed cannot be scored at
            this bed level; prepare says so and the task skips it.
        */
        bool unscorable() const
        {
            return (item.deg.kind == Degradation::Kind::bleed || item.deg.kind == Degradation::Kind::noiseFloor)
                && ! material.hasGaps;
        }
    };

    void printJson (const juce::var& v)
    {
        const auto text = juce::JSON::toString (v, true) + "\n";
        std::fwrite (text.toRawUTF8(), 1, text.getNumBytesAsUTF8(), stdout);
        std::fflush (stdout);
    }

    int fail (const juce::String& error)
    {
        printJson (object ({ { "ok", false }, { "error", error } }));
        return 1;
    }

    //==========================================================================
    //--- prepare: what the agent is to be sent --------------------------------------
    int prepare (const juce::File& jobDir)
    {
        Job job;
        job.jobDir = jobDir;

        if (! job.load())
            return fail (job.error);

        auto eq = makeEq (job.material);

        // The user text is the same context block ChatAgent::buildMessages
        // inserts ahead of the user's words, then the sentence, as on the wire.
        const auto system      = systemPrompt();
        const auto fingerprint = system + juce::JSON::toString (toolDefinitions());

        printJson (object ({ { "ok",            true },
                             { "unscorable",    job.unscorable() },
                             { "gap_coverage",  job.material.gapCoverage },
                             { "user_text",     turnContext (eq.context(), job.item.track) + "\n\n" + job.item.sentence },
                             { "system_prompt", system },
                             { "prompt_hash",   juce::SHA256 (fingerprint.toRawUTF8(), fingerprint.getNumBytesAsUTF8()).toHexString() } }));
        return 0;
    }

    //==========================================================================
    //--- score: what the agent left, against the clean clip -------------------------
    juce::var scoreRecord (const Item& item, const Material& material, const BandStates& bands, const DynamicsState& dynamics)
    {
        const auto scores = score (item, material, bands, dynamics);

        return object ({ { "verdict",     verdictName (verdict (item, material, scores, bands, dynamics)) },
                         { "primary",     primaryScore (item, scores) },
                         { "scores",      scoresToVar (scores) },
                         { "final_state", stateToVar (bands, dynamics) } });
    }

    /** The same scorer with no model: no move, the exact inverse, random moves. */
    juce::var baselines (const Item& item, const Material& material, int draws)
    {
        auto out = object ({ { "nomove", scoreRecord (item, material, material.presetBands, {}) } });

        if (const auto call = oracleCall (item, material); ! call.isVoid())
        {
            auto eq = makeEq (material);

            const auto result = executeTool (oracleToolName (item), call, eq.context());
            auto record = scoreRecord (item, material, eq.bands, eq.dynamics);

            std::vector<ToolCall> calls { { oracleToolName (item), call, result.isError, result.content } };
            record.getDynamicObject()->setProperty ("tool_calls", toolCallsToVar (calls));
            out.getDynamicObject()->setProperty ("oracle", record);
        }

        const auto random = randomBaseline (item, material, draws, 20251204);
        out.getDynamicObject()->setProperty ("random", object ({ { "primary", random.mean },
                                                                  { "p90",     random.p90 },
                                                                  { "draws",   random.draws } }));
        return out;
    }

    int scoreJob (const juce::File& jobDir, const juce::StringArray& args)
    {
        Job job;
        job.jobDir = jobDir;

        if (! job.load())
            return fail (job.error);

        const auto stateFile = jobDir.getChildFile ("state.json");

        auto          eq = makeEq (job.material);
        juce::String  stateError;

        if (! stateFile.existsAsFile() || ! stateFromVar (juce::JSON::parse (stateFile), eq.bands, eq.dynamics, stateError))
            return fail ("the tool server left no state: " + stateError + " | "
                         + jobDir.getChildFile ("server.log").loadFileAsString().substring (0, 300).trim());

        std::vector<ToolCall> calls;

        if (const auto callsFile = jobDir.getChildFile ("calls.jsonl"); callsFile.existsAsFile())
        {
            juce::StringArray lines;
            lines.addLines (callsFile.loadFileAsString());

            for (const auto& line : lines)
                if (const auto c = juce::JSON::parse (line); c.isObject())
                    calls.push_back ({ c.getProperty ("name", "").toString(),
                                       c.getProperty ("input", juce::var()),
                                       static_cast<bool> (c.getProperty ("is_error", false)),
                                       c.getProperty ("content", "").toString() });
        }

        auto record = scoreRecord (job.item, job.material, eq.bands, eq.dynamics);
        auto* o = record.getDynamicObject();
        o->setProperty ("ok", true);
        o->setProperty ("tool_calls", toolCallsToVar (calls));

        if (args.contains ("--baselines"))
            o->setProperty ("baselines", baselines (job.item, job.material, juce::jmax (1, argumentValue (args, "--draws", "20").getIntValue())));

        printJson (record);
        return 0;
    }

    //==========================================================================
    //--- serve: the plugin's tools over MCP ---------------------------------------
    /*
        JSON-RPC 2.0, one message per line, on stdin and stdout. The CLI spawns
        one of these per run and talks to it for the length of the session, so
        the state lives here in memory and is mirrored to state.json after every
        call for the scorer to pick up once the CLI has exited.
    */
    struct Server
    {
        juce::File jobDir;
        juce::File logFile;
        MaterialEq eq;
        Item       item;

        void log (const juce::String& line)
        {
            logFile.appendText (juce::Time::getCurrentTime().toISO8601 (true) + " " + line + "\n");
        }

        void writeState()
        {
            jobDir.getChildFile ("state.json").replaceWithText (juce::JSON::toString (stateToVar (eq.bands, eq.dynamics)));
        }

        static void replyResult (const juce::var& id, const juce::var& result)
        {
            printJson (object ({ { "jsonrpc", "2.0" }, { "id", id }, { "result", result } }));
        }

        static void replyError (const juce::var& id, int code, const juce::String& text)
        {
            printJson (object ({ { "jsonrpc", "2.0" }, { "id", id },
                                 { "error", object ({ { "code", code }, { "message", text } }) } }));
        }

        bool setUp (juce::String& error)
        {
            Job job;
            job.jobDir = jobDir;

            if (! job.load())
            {
                error = job.error;
                return false;
            }

            item = job.item;
            eq   = makeEq (job.material);

            // A second turn of the same job resumes where the first left off:
            // the CLI spawns a fresh server per call, so the state it mirrored
            // to disk is the only memory between them.
            const auto stateFile = jobDir.getChildFile ("state.json");
            juce::String stateError;

            if (stateFile.existsAsFile())
            {
                if (stateFromVar (juce::JSON::parse (stateFile), eq.bands, eq.dynamics, stateError))
                    log ("resumed state from " + stateFile.getFileName());
                else
                    log ("state.json present but unreadable, starting from the preset: " + stateError);
            }

            return true;
        }

        void handle (const juce::var& message)
        {
            const auto method = message.getProperty ("method", "").toString();
            const auto id     = message.getProperty ("id", juce::var());
            const auto params = message.getProperty ("params", juce::var());

            log ("<- " + method);

            if (method == "initialize")
            {
                replyResult (id, object ({ { "protocolVersion", params.getProperty ("protocolVersion", "2025-06-18") },
                                           { "capabilities",    object ({ { "tools", object ({}) } }) },
                                           { "serverInfo",      object ({ { "name", "audio_agents" }, { "version", "0.1" } }) } }));
                return;
            }

            // Notifications carry no id and get no reply.
            if (id.isVoid())
                return;

            if (method == "ping")
            {
                replyResult (id, object ({}));
                return;
            }

            if (method == "tools/list")
            {
                juce::Array<juce::var> tools;

                const auto definitions = toolDefinitions();

                // The Messages API spells it input_schema; MCP spells it
                // inputSchema. `strict` is an API flag MCP has no use for.
                for (int i = 0; i < definitions.size(); ++i)
                    tools.add (object ({ { "name",        definitions[i].getProperty ("name", "") },
                                         { "description", definitions[i].getProperty ("description", "") },
                                         { "inputSchema", definitions[i].getProperty ("input_schema", juce::var()) } }));

                replyResult (id, object ({ { "tools", tools } }));
                return;
            }

            if (method == "tools/call")
            {
                const auto name  = params.getProperty ("name", "").toString();
                auto       input = params.getProperty ("arguments", juce::var());

                if (! input.isObject())
                    input = object ({});

                const auto result = executeTool (name, input, eq.context());

                log ("   " + name + " " + juce::JSON::toString (input, true) + (result.isError ? "  ERROR" : ""));

                jobDir.getChildFile ("calls.jsonl").appendText (juce::JSON::toString (
                    object ({ { "name", name }, { "input", input }, { "is_error", result.isError }, { "content", result.content } }), true) + "\n");

                writeState();

                juce::Array<juce::var> content;
                content.add (object ({ { "type", "text" }, { "text", result.content } }));

                replyResult (id, object ({ { "content", content }, { "isError", result.isError } }));
                return;
            }

            replyError (id, -32601, "method not found: " + method);
        }
    };

    int serve (const juce::File& jobDir)
    {
        Server server;
        server.jobDir  = jobDir;
        server.logFile = jobDir.getChildFile ("server.log");

        juce::String error;

        if (! server.setUp (error))
        {
            server.log ("setup failed: " + error);
            return 1;
        }

        // A session with no tool calls still has a state to score.
        server.writeState();
        server.log ("serving " + server.item.id);

        std::string line;

        while (std::getline (std::cin, line))
        {
            if (line.empty())
                continue;

            const auto message = juce::JSON::parse (juce::String (line));

            if (! message.isObject())
            {
                server.log ("unparseable line: " + juce::String (line).substring (0, 120));
                continue;
            }

            server.handle (message);
        }

        server.log ("stdin closed");
        return 0;
    }


    void printUsage()
    {
        std::printf ("RestoreProbe: the C++ side of the restore battery; eval/battery.py drives it\n\n"
                     "  RestoreProbe prepare <jobdir>                 print the user text, system prompt and prompt hash for job.json\n"
                     "  RestoreProbe serve <jobdir>                   the plugin's tools as an MCP server over stdio\n"
                     "  RestoreProbe score <jobdir> [--baselines] [--draws <n>]\n"
                     "                                               score state.json; with the oracle, no-move and random baselines\n\n"
                     "  job.json: {\"item\": <an entry of eval/items.json>, \"clips_dir\": <path>}\n");
    }
}

//==============================================================================
int main (int argc, char* argv[])
{
    const auto args = aa::tests::arguments (argc, argv);

    if (args.size() < 2 || args.contains ("--help") || args.contains ("-h"))
    {
        printUsage();
        return args.size() < 2 ? 2 : 0;
    }

    juce::ScopedJuceInitialiser_GUI juceInitialiser;

    const auto command = args[0];
    const auto jobDir  = juce::File::getCurrentWorkingDirectory().getChildFile (args[1]);

    if (command == "prepare") return prepare (jobDir);
    if (command == "serve")   return serve (jobDir);
    if (command == "score")   return scoreJob (jobDir, args);

    printUsage();
    return 2;
}
