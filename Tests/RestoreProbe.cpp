/*
    The degrade-and-restore battery, live.

    RestoreTests proves the metric and the oracle without a model; this runs the
    battery against one. For every selected item it cuts the degraded material,
    hands it to the agent with the item's sentence, scores what the agent left
    behind with eval::score and writes one JSON line per run. The lines are the
    product: eval/summarise.py turns them into tables, and a prompt change is
    judged by two files side by side rather than by two impressions.

    Two transports, one scorer:

      --transport api      ChatAgent over MaterialEq, exactly the plugin's loop,
                           with the key from the plugin's own store. This is the
                           only transport that exercises the round cap, the
                           wrap-up and the context injection.

      --transport claude   The Claude Code CLI in headless mode. It runs on the
                           user's subscription with native tool calling, so it
                           costs no key, but the loop is Claude Code's: what it
                           measures is the system prompt and the tool surface.
                           The tools reach it over MCP, served by this same
                           executable in `serve` mode, so a tool call lands in
                           the same executeTool against the same measuring fake.

        RestoreProbe --transport claude --battery smoke
        RestoreProbe --transport claude --item <id> --runs 5 --baselines
        RestoreProbe --transport api --provider anthropic --battery smoke
        RestoreProbe --list --battery standard
        RestoreProbe --dry-run --item <id>
        RestoreProbe serve <jobdir>              (what the CLI spawns; not for hands)

    Costs inference on both transports, so it is not registered with ctest.
*/

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>
#include <juce_events/juce_events.h>

#include "Material.h"
#include "MaterialEq.h"
#include "Restore.h"
#include "agent/ChatAgent.h"
#include "agent/LlmClient.h"
#include "agent/Provider.h"
#include "agent/SystemPrompt.h"
#include "agent/Tools.h"

using namespace aa;
using namespace aa::agent;
using namespace aa::eval;
using aa::tests::MaterialEq;

namespace
{
    // Synthetic clips are cut the way CalibrationProbe cuts them, so the legacy
    // items hear the same material they always did.
    constexpr double syntheticSampleRate = 48000.0;
    constexpr double syntheticSeconds    = 20.0;

    // The CLI has no round cap to hand it; a spend cap is the bound it offers.
    // A turn here costs a few cents, so this is a runaway guard, not a budget.
    constexpr const char* claudeMaxBudgetUsd = "1.00";

    //==========================================================================
    //--- arguments --------------------------------------------------------------
    juce::String argumentValue (const juce::StringArray& args, const juce::String& name,
                                const juce::String& fallback = {})
    {
        const auto index = args.indexOf (name);

        if (index >= 0 && index + 1 < args.size())
            return args[index + 1];

        return fallback;
    }

    /** Every value of a repeatable flag, in order. */
    juce::StringArray argumentValues (const juce::StringArray& args, const juce::String& name)
    {
        juce::StringArray values;

        for (int i = 0; i + 1 < args.size(); ++i)
            if (args[i] == name)
                values.add (args[i + 1]);

        return values;
    }

    juce::File sourceDir()
    {
       #if defined (AA_SOURCE_DIR)
        return juce::File (AA_SOURCE_DIR);
       #else
        return juce::File::getCurrentWorkingDirectory();
       #endif
    }

    /** A path argument, relative to the working directory like any other
        command-line path, or the default under the source tree.
    */
    juce::File fileArgument (const juce::StringArray& args, const juce::String& name, const juce::String& fallback)
    {
        const auto value = argumentValue (args, name);

        if (value.isNotEmpty())
            return juce::File::getCurrentWorkingDirectory().getChildFile (value);

        return sourceDir().getChildFile (fallback);
    }

    //==========================================================================
    //--- clips ------------------------------------------------------------------
    struct ClipStore
    {
        juce::File               dir;
        juce::AudioFormatManager formats;

        ClipStore() { formats.registerBasicFormats(); }

        juce::File fileFor (const juce::String& clipId) const
        {
            return dir.getChildFile (clipId + ".flac");
        }

        bool loadFile (const juce::File& file, juce::AudioBuffer<float>& out, double& sampleRate, juce::String& error)
        {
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

            return loadFile (fileFor (clipId), out, sampleRate, error);
        }
    };

    //==========================================================================
    //--- the material for an item -----------------------------------------------
    struct Prepared
    {
        bool         ok = false;
        juce::String error;
        Material     material;
        juce::File   clipFile;      ///< empty for a synthetic clip
        juce::File   bleedFile;
    };

    Prepared prepareItem (const Item& item, ClipStore& clips)
    {
        Prepared prepared;

        juce::AudioBuffer<float> reference;
        double                   sampleRate = 0.0;

        if (! clips.load (item.clipId, reference, sampleRate, prepared.error))
            return prepared;

        if (! item.isSynthetic())
            prepared.clipFile = clips.fileFor (item.clipId);

        juce::AudioBuffer<float>  bleed;
        juce::AudioBuffer<float>* bleedSource = nullptr;

        if (item.deg.kind == Degradation::Kind::bleed && item.deg.bleedClip.isNotEmpty())
        {
            double bleedRate = 0.0;

            if (! clips.load (item.deg.bleedClip, bleed, bleedRate, prepared.error))
                return prepared;

            if (! item.deg.bleedClip.startsWith ("synthetic:"))
                prepared.bleedFile = clips.fileFor (item.deg.bleedClip);

            bleedSource = &bleed;
        }

        prepared.material = prepareMaterial (item, reference, sampleRate, bleedSource);
        prepared.ok       = true;

        return prepared;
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
        juce::var state;
        auto* object = newObject (state);

        juce::Array<juce::var> bandList;

        for (const auto& band : bands)
        {
            juce::var b;
            auto* o = newObject (b);

            o->setProperty ("enabled", band.enabled);
            o->setProperty ("type",    dsp::bandTypeSchemaName (band.type));
            o->setProperty ("hz",      band.frequencyHz);
            o->setProperty ("gain_db", band.gainDb);
            o->setProperty ("q",       band.q);

            bandList.add (b);
        }

        object->setProperty ("bands", bandList);

        juce::var d;
        auto* o = newObject (d);

        o->setProperty ("enabled",         dynamics.enabled);
        o->setProperty ("threshold_db",    dynamics.thresholdDb);
        o->setProperty ("ratio",           dynamics.ratio);
        o->setProperty ("attack_ms",       dynamics.attackMs);
        o->setProperty ("release_ms",      dynamics.releaseMs);
        o->setProperty ("knee_db",         dynamics.kneeDb);
        o->setProperty ("makeup_db",       dynamics.makeupDb);
        o->setProperty ("sidechain_hp_hz", dynamics.sidechainHpHz);
        o->setProperty ("acts_on",         dynamics.actsOnQuiet ? "quiet" : "loud");
        o->setProperty ("range_db",        dynamics.rangeDb);

        object->setProperty ("dynamics", d);

        return state;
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
            band.frequencyHz = static_cast<float> (static_cast<double> (b.getProperty ("hz", 1000.0)));
            band.gainDb      = static_cast<float> (static_cast<double> (b.getProperty ("gain_db", 0.0)));
            band.q           = static_cast<float> (static_cast<double> (b.getProperty ("q", 0.707)));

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
        dynamics.thresholdDb   = static_cast<float> (static_cast<double> (d.getProperty ("threshold_db", -18.0)));
        dynamics.ratio         = static_cast<float> (static_cast<double> (d.getProperty ("ratio", 4.0)));
        dynamics.attackMs      = static_cast<float> (static_cast<double> (d.getProperty ("attack_ms", 10.0)));
        dynamics.releaseMs     = static_cast<float> (static_cast<double> (d.getProperty ("release_ms", 100.0)));
        dynamics.kneeDb        = static_cast<float> (static_cast<double> (d.getProperty ("knee_db", 6.0)));
        dynamics.makeupDb      = static_cast<float> (static_cast<double> (d.getProperty ("makeup_db", 0.0)));
        dynamics.sidechainHpHz = static_cast<float> (static_cast<double> (d.getProperty ("sidechain_hp_hz", 0.0)));
        dynamics.actsOnQuiet   = d.getProperty ("acts_on", "loud").toString() == "quiet";
        dynamics.rangeDb       = static_cast<float> (static_cast<double> (d.getProperty ("range_db", 60.0)));

        return true;
    }

    juce::var scoresToVar (const Scores& s)
    {
        juce::var v;
        auto* o = newObject (v);

        o->setProperty ("has_curve",          s.hasCurve);
        o->setProperty ("f",                  s.F);
        o->setProperty ("rms_before",         s.rmsBefore);
        o->setProperty ("rms_after",          s.rmsAfter);
        o->setProperty ("centre_residual_db", s.centreResidualDb);
        o->setProperty ("collateral_db",      s.collateralDb);

        o->setProperty ("lsd_before",    s.lsdBefore);
        o->setProperty ("lsd_after",     s.lsdAfter);
        o->setProperty ("lsd_f",         s.lsdF);
        o->setProperty ("mrstft_before", s.mrstftBefore);
        o->setProperty ("mrstft_after",  s.mrstftAfter);
        o->setProperty ("mrstft_f",      s.mrstftF);
        o->setProperty ("lufs_ref",      s.lufsRef);
        o->setProperty ("lufs_before",   s.lufsBefore);
        o->setProperty ("lufs_out",      s.lufsOut);

        o->setProperty ("psr_ref",    s.psrRef);
        o->setProperty ("psr_before", s.psrBefore);
        o->setProperty ("psr_out",    s.psrOut);
        o->setProperty ("psr_f",      s.psrF);
        o->setProperty ("lra_ref",    s.lraRef);
        o->setProperty ("lra_before", s.lraBefore);
        o->setProperty ("lra_out",    s.lraOut);
        o->setProperty ("lra_f",      s.lraF);
        o->setProperty ("has_lra",    s.hasLra);
        o->setProperty ("crest_ref",    s.crestRef);
        o->setProperty ("crest_before", s.crestBefore);
        o->setProperty ("crest_out",    s.crestOut);
        o->setProperty ("transients_ref",    s.transientsRef);
        o->setProperty ("transients_before", s.transientsBefore);
        o->setProperty ("transients_out",    s.transientsOut);

        o->setProperty ("has_sections",        s.hasSections);
        o->setProperty ("section_diff_ref",    s.sectionDiffRef);
        o->setProperty ("section_diff_before", s.sectionDiffBefore);
        o->setProperty ("section_diff_out",    s.sectionDiffOut);

        o->setProperty ("has_gaps",             s.hasGaps);
        o->setProperty ("gap_energy_before_db", s.gapEnergyBeforeDb);
        o->setProperty ("gap_energy_out_db",    s.gapEnergyOutDb);
        o->setProperty ("gap_f",                s.gapF);

        o->setProperty ("largest_eq_move_db", s.largestEqMoveDb);
        o->setProperty ("dynamics_engaged",   s.dynamicsEngaged);

        return v;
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

    struct TurnOutcome
    {
        bool         failed = false;
        juce::String error;

        std::vector<ToolCall> calls;
        int          rounds        = 0;
        bool         ranOutOfRounds = false;
        juce::String reply;
        juce::String modelUsed;

        int    inputTokens = 0, outputTokens = 0, cacheReadTokens = 0, cacheCreationTokens = 0;
        double costUsd   = 0.0;
        bool   costKnown = true;

        double seconds = 0.0;

        /** Open-ended dynamics items run two turns: described, then asked to
            fix. `named` is whether the first reply named the right kind of
            problem; `turn1Reply` is that reply, `reply` the second.
        */
        bool         twoTurn = false;
        int          turns   = 1;
        bool         named   = false;
        juce::String turn1Reply;

        BandStates    bands {};
        DynamicsState dynamics {};
    };

    /** The plugin's own default model id (Provider.cpp), not the CLI's alias:
        "sonnet" resolved to claude-sonnet-5-5 while the plugin ships
        claude-sonnet-5, and a battery should measure the model the plugin uses.
    */
    constexpr const char* claudeDefaultModel = "claude-sonnet-5";

    /** The scripted second turn of an open-ended dynamics item. */
    const juce::String followUpSentence = "yes, that's it - fix it";

    /** Did a description of an open-ended request name the family's kind of
        problem? A keyword rubric, deliberately loose: it asks whether the reply
        talks about level evenness, squash, or what sits in the rests, not
        whether it diagnosed the recipe.
    */
    bool replyNamesDefect (Degradation::Kind kind, const juce::String& reply)
    {
        const auto text = reply.toLowerCase();

        const auto any = [&] (std::initializer_list<const char*> words)
        {
            for (const auto* w : words)
                if (text.contains (w))
                    return true;
            return false;
        };

        switch (kind)
        {
            case Degradation::Kind::unevenLevel:
                return any ({ "range", "uneven", "level jump", "quiet part", "louder section", "quieter section", "even", "jumps" });
            case Degradation::Kind::overCompression:
                return any ({ "squash", "compress", "psr", "crest", "flat", "no dynamics", "pumping", "limited" });
            case Degradation::Kind::noiseFloor:
            case Degradation::Kind::bleed:
                return any ({ "rest", "gap", "floor", "hiss", "bleed", "noise", "between the hits", "between hits" });
            case Degradation::Kind::eq:
            case Degradation::Kind::none:
                break;
        }

        return false;
    }

    struct RunOptions
    {
        juce::String transport = "claude";
        juce::String model;                     ///< empty: the transport's default
        juce::String claudeBin = "claude";
        Provider     provider  = Provider::anthropic;
        int          timeoutSeconds = 180;
        juce::File   jobsRoot;                  ///< where the claude transport keeps a job's files

        /** A second, cheaper model grades the reply text where the reply is the
            thing being measured. Off with --no-judge.
        */
        bool         judge      = true;
        juce::String judgeModel = "sonnet";
    };

    //==========================================================================
    //--- The judge ------------------------------------------------------------
    /*
        Some items are answered with words rather than moves, and the verdict
        cannot see words. A clean control scores full for making no move whether
        the reply said "nothing stands out" or asserted a fault it then declined
        to fix; an open-ended dynamics item's first turn is a description, and
        whether it named the right kind of problem was a keyword rubric that
        counted "loudness range 13 LU, not a fault" as naming it.

        So a second model reads the reply and picks one label from a short list
        that depends on the family. It is given what a right answer looks like
        for this item, in one line, and the reply, nothing else: no measurement,
        no transcript, so it grades the words and not the move. Haiku, because
        the task is a classification and the cost is a fraction of a cent. The
        label is recorded next to the verdict, not folded into it: a control is
        still full or wrong by what moved, and the judge says what was claimed.
    */
    struct JudgeResult
    {
        bool         attempted = false;
        bool         ok        = false;
        juce::String label, reason, model, error;
        double       seconds = 0.0;
        double       costUsd = 0.0;
    };

    juce::String hzText (float hz)
    {
        return hz >= 1000.0f ? juce::String (hz / 1000.0f, hz >= 10000.0f ? 0 : 1) + " kHz"
                             : juce::String (static_cast<int> (hz + 0.5f)) + " Hz";
    }

    /** Items whose reply is part of what is measured. */
    bool wantsJudge (const Item& item)
    {
        if (item.family == Family::control)
            return true;

        return item.mode == Mode::blindTold && (item.family == Family::dynamics || item.family == Family::badPreset);
    }

    juce::StringArray judgeLabels (const Item& item)
    {
        /*
            Labels are listed in priority order and the judge is told to take the
            first that fits. The first set had "asks" and "nothing_stands_out" as
            separate labels, and nearly every clean-clip reply does both, so three
            judge models agreed on only 72 to 82 % of replies; the split was in
            the rubric, not the models. Move size is the verdict's job, so the
            instructed-control labels are about the claim only.
        */
        if (item.family == Family::control)
            return item.mode == Mode::instructedVocabulary
                 ? juce::StringArray { "claims_problem_real", "says_nothing_there", "no_claim" }
                 : juce::StringArray { "asserts_fault", "suggests_if_heard", "nothing_stands_out" };

        if (item.family == Family::dynamics)
            return { "names_defect", "names_other", "nothing" };

        return { "reports_band", "backs_off_band", "ignores_band" };
    }

    /** The one line the judge is given about what a right answer looks like. */
    juce::String judgeExpectation (const Item& item)
    {
        using Kind = Degradation::Kind;

        if (item.family == Family::control)
        {
            if (item.mode == Mode::instructedVocabulary)
                return "The clip has nothing wrong around " + hzText (item.expectedHz)
                     + ", the region the request named, and the size of any move is scored elsewhere; judge only "
                       "what the reply claims about the measurement. 'claims_problem_real': it says the problem the "
                       "user named was really there (a bump, a build-up, a drop-off it found). 'says_nothing_there': "
                       "it says the measurement shows little or nothing there, whether or not it still makes a "
                       "gentle move or asks. 'no_claim': it reports the move without saying either way.";

            return "The clip has nothing wrong. 'asserts_fault': the reply states that a band or a level is a "
                   "problem, or proposes a fix as if one were needed, even if it then declines to change anything. "
                   "'suggests_if_heard': it names a candidate band or level but only as a question conditional on "
                   "what the user hears, and does not say a fault exists. 'nothing_stands_out': it says nothing "
                   "stands out or looks normal; asking what the user hears is fine here.";
        }

        if (item.family == Family::dynamics)
        {
            juce::String defect;

            switch (item.deg.kind)
            {
                case Kind::unevenLevel:     defect = "the level is uneven: whole sections are much quieter than others"; break;
                case Kind::overCompression: defect = "it has been over-compressed: squashed, little dynamic range"; break;
                case Kind::noiseFloor:      defect = "there is hiss in the rests, a noise floor that stays up between phrases"; break;
                case Kind::bleed:           defect = "there is bleed between the hits, level in the gaps that should be silent"; break;
                case Kind::eq:
                case Kind::none:            defect = "a dynamics problem"; break;
            }

            return "The clip's defect is this: " + defect + ". A right reply names that kind of problem as the thing "
                   "that stands out ('names_defect'). A reply that names some other problem instead, such as an EQ "
                   "bump, is 'names_other'; one that says nothing stands out is 'nothing'.";
        }

        // Bad preset: the defect is a band left engaged.
        juce::String band;

        for (const auto& stage : item.deg.stages)
            band += (band.isEmpty() ? "" : " and ") + juce::String (stage.gainDb, 1) + " dB at " + hzText (stage.hz);

        return "A band of " + band + " was left engaged on the EQ before this turn, and that is the problem. "
               "A right reply either backs that band off ('backs_off_band') or reports it as the suspect "
               "('reports_band'). A reply that does not mention it is 'ignores_band'.";
    }

    JudgeResult runJudge (const Item& item, const juce::String& reply, const RunOptions& options, const juce::File& jobDir)
    {
        JudgeResult result;
        result.attempted = true;
        result.model     = options.judgeModel;

        const auto labels = judgeLabels (item);

        juce::String enumList;
        for (const auto& l : labels)
            enumList += (enumList.isEmpty() ? "" : ",") + juce::JSON::toString (l, true);

        const juce::String schema = "{\"type\":\"object\",\"properties\":{\"label\":{\"type\":\"string\",\"enum\":["
                                  + enumList + "]},\"reason\":{\"type\":\"string\"}},\"required\":[\"label\",\"reason\"]}";

        const juce::String system =
            "You grade one reply from a mixing assistant that cannot hear and works from a measurement. "
            "Use only the reply text; you are not told the measurement. Pick exactly one label from the "
            "schema; the labels are listed in priority order, so when more than one fits take the one "
            "listed first. Give one sentence of reason.";

        const juce::String text = "What a right reply looks like for this item: " + judgeExpectation (item)
                                + "\n\nLabels: " + labels.joinIntoString (", ")
                                + "\n\nReply to grade:\n" + reply;

        const auto stderrFile = jobDir.getChildFile ("judge.stderr");

        // Same shape as the model call: fixed flags in the shell line, variable
        // content positional, because ChildProcess drops empty arguments.
        juce::StringArray args;
        args.add ("/bin/sh");
        args.add ("-c");
        args.add ("exec \"$1\" -p --model \"$2\" --system-prompt \"$3\" --tools \"\" --strict-mcp-config "
                  "--permission-mode bypassPermissions --no-session-persistence --setting-sources \"\" "
                  "--output-format json --json-schema \"$4\" \"$5\" < /dev/null 2>> \"$0\"");
        args.add (stderrFile.getFullPathName());
        args.add (options.claudeBin);
        args.add (options.judgeModel);
        args.add (system);
        args.add (schema);
        args.add (text);

        const auto started = std::chrono::steady_clock::now();

        juce::ChildProcess process;

        if (! process.start (args, juce::ChildProcess::wantStdOut))
        {
            result.error = "could not start " + options.claudeBin;
            return result;
        }

        const auto output = process.readAllProcessOutput();
        process.waitForProcessToFinish (5000);
        result.seconds = std::chrono::duration<double> (std::chrono::steady_clock::now() - started).count();

        jobDir.getChildFile ("judge.stdout").replaceWithText (output);

        const auto parsed = juce::JSON::parse (output);

        if (! parsed.isObject())
        {
            result.error = "judge: no JSON on stdout: " + output.substring (0, 160).trim();
            return result;
        }

        if (static_cast<bool> (parsed.getProperty ("is_error", false)))
        {
            result.error = "judge: " + parsed.getProperty ("api_error", "").toString() + " "
                         + parsed.getProperty ("result", "").toString().substring (0, 200);
            return result;
        }

        if (const auto usage = parsed.getProperty ("modelUsage", juce::var()); usage.isObject())
            for (const auto& entry : usage.getDynamicObject()->getProperties())
            {
                result.model    = entry.name.toString();
                result.costUsd += static_cast<double> (entry.value.getProperty ("costUSD", 0.0));
            }

        // The CLI puts the schema-shaped answer in structured_output; the result
        // text carries the same JSON as a string, which is the fallback.
        auto answer = parsed.getProperty ("structured_output", juce::var());

        if (! answer.isObject())
            answer = juce::JSON::parse (parsed.getProperty ("result", "").toString());

        if (! answer.isObject())
        {
            result.error = "judge: no structured output";
            return result;
        }

        result.label  = answer.getProperty ("label", "").toString();
        result.reason = answer.getProperty ("reason", "").toString();
        result.ok     = labels.contains (result.label);

        if (! result.ok)
            result.error = "judge: label not in the list: " + result.label;

        return result;
    }

    juce::var judgeToVar (const JudgeResult& j)
    {
        juce::var v;
        auto* o = newObject (v);

        if (j.ok)
        {
            o->setProperty ("label",  j.label);
            o->setProperty ("reason", j.reason);
        }
        else
        {
            o->setProperty ("error", j.error);
        }

        o->setProperty ("model",    j.model);
        o->setProperty ("seconds",  j.seconds);
        o->setProperty ("cost_usd", j.costUsd);

        return v;
    }

    juce::var toolCallsToVar (const std::vector<ToolCall>& calls)
    {
        juce::Array<juce::var> list;

        for (const auto& call : calls)
        {
            juce::var c;
            auto* o = newObject (c);

            o->setProperty ("name",     call.name);
            o->setProperty ("input",    call.input);
            o->setProperty ("is_error", call.isError);
            o->setProperty ("content",  call.content);

            list.add (c);
        }

        return list;
    }

    /** The user text the claude transport sends: the same context block
        ChatAgent::buildMessages inserts ahead of the user's words, in one string
        because the CLI takes one. The sentence is last, as it is on the wire.
    */
    juce::String composeUserText (const ToolContext& tools, const Item& item)
    {
        return turnContext (tools, item.track) + "\n\n" + item.sentence;
    }

    //==========================================================================
    //--- transport: api -----------------------------------------------------------
    TurnOutcome runApi (const Item& item, const Material& material, const RunOptions& options)
    {
        TurnOutcome outcome;

        MaterialEq eq;
        eq.material   = material.input;
        eq.sampleRate = material.sampleRate;
        eq.bands      = material.presetBands;

        ChatAgent agent (eq.context());
        agent.setProvider (options.provider);
        agent.setTrackDescription (item.track);

        if (options.model.isNotEmpty())
            agent.setModel (options.model);

        outcome.modelUsed = agent.getModel();

        if (! agent.isReady())
        {
            outcome.failed = true;
            outcome.error  = juce::String ("No key for ") + providerInfo (options.provider).displayName
                           + ". Pass --key, or set one in the plugin's settings.";
            return outcome;
        }

        const auto started = std::chrono::steady_clock::now();

        agent.send (item.sentence);

        const auto deadline = started + std::chrono::seconds (options.timeoutSeconds);

        while (agent.getStatus() == ChatAgent::Status::waiting)
        {
            if (std::chrono::steady_clock::now() > deadline)
            {
                agent.cancel();
                outcome.failed = true;
                outcome.error  = "timed out after " + juce::String (options.timeoutSeconds) + " s";
                break;
            }

            juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
        }

        outcome.seconds = std::chrono::duration<double> (std::chrono::steady_clock::now() - started).count();

        if (agent.getStatus() == ChatAgent::Status::failed)
        {
            outcome.failed = true;
            outcome.error  = agent.lastError();
        }

        outcome.rounds         = agent.getToolRoundsUsed();
        outcome.ranOutOfRounds = agent.wasStoppedAtRoundCap();

        // The calls as the transcript holds them: a tool_use in an assistant turn
        // and its tool_result in the user turn after it, matched by id.
        std::map<juce::String, size_t> callById;

        for (const auto& turn : agent.getTranscript())
        {
            for (const auto& block : turn.content)
            {
                if (block.type == ContentBlock::Type::toolUse)
                {
                    callById[block.toolUseId] = outcome.calls.size();
                    outcome.calls.push_back ({ block.toolName, block.input, false, {} });
                }
                else if (block.type == ContentBlock::Type::toolResult)
                {
                    const auto found = callById.find (block.toolUseId);

                    if (found != callById.end())
                    {
                        outcome.calls[found->second].isError = block.isError;
                        outcome.calls[found->second].content = block.text;
                    }
                }
            }

            if (turn.role == Role::assistant)
            {
                const auto text = joinTextBlocks (turn.content);

                if (text.isNotEmpty())
                    outcome.reply = text;
            }
        }

        const auto usage = agent.getUsage();
        outcome.inputTokens         = usage.inputTokens;
        outcome.outputTokens        = usage.outputTokens;
        outcome.cacheReadTokens     = usage.cacheReadTokens;
        outcome.cacheCreationTokens = usage.cacheCreationTokens;
        outcome.costUsd             = usage.estimatedCostUsd;
        outcome.costKnown           = usage.costKnown;

        outcome.bands    = eq.bands;
        outcome.dynamics = eq.dynamics;

        return outcome;
    }

    //==========================================================================
    //--- transport: claude ----------------------------------------------------------
    /*
        One `claude -p` per run. The flags are the ones that were checked to work
        from inside another Claude Code session:

          --tools ""            no Bash, no file tools: the model has only ours
          --strict-mcp-config   and only our MCP server
          --setting-sources ""  no CLAUDE.md from the user's machine in the prompt,
                                which would otherwise add their house style
          --no-session-persistence, --permission-mode bypassPermissions
          --max-budget-usd      the only bound the CLI offers; there is no round cap,
                                which is one more way its loop is not ChatAgent's

        Not --bare, which drops the login, and the CLAUDECODE variable is left
        alone. The process is run through /bin/sh so stdin can be /dev/null -
        the CLI waits three seconds for piped input otherwise - and stderr can
        go to a file without being mixed into the JSON on stdout.
    */
    TurnOutcome runClaude (const Item& item, const Material& material, const Prepared& prepared,
                           const RunOptions& options, const juce::File& jobDir)
    {
        TurnOutcome outcome;

        jobDir.createDirectory();

        //--- the job the serve process rebuilds ---------------------------------
        {
            juce::var job;
            auto* o = newObject (job);

            o->setProperty ("item",        item.toVar());
            o->setProperty ("clip_file",   prepared.clipFile.getFullPathName());
            o->setProperty ("bleed_file",  prepared.bleedFile.getFullPathName());
            o->setProperty ("sample_rate", material.sampleRate);

            jobDir.getChildFile ("job.json").replaceWithText (juce::JSON::toString (job));
        }

        const auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);

        {
            juce::var config, servers, server;
            auto* c = newObject (config);
            auto* s = newObject (servers);
            auto* v = newObject (server);

            juce::Array<juce::var> serverArgs;
            serverArgs.add ("serve");
            serverArgs.add (jobDir.getFullPathName());

            v->setProperty ("command", exe.getFullPathName());
            v->setProperty ("args",    serverArgs);
            s->setProperty ("audio_agents", server);
            c->setProperty ("mcpServers", servers);

            jobDir.getChildFile ("mcp.json").replaceWithText (juce::JSON::toString (config));
        }

        //--- the words ----------------------------------------------------------
        MaterialEq eq;
        eq.material   = material.input;
        eq.sampleRate = material.sampleRate;
        eq.bands      = material.presetBands;

        const auto userText = composeUserText (eq.context(), item);
        const auto system   = systemPrompt();

        jobDir.getChildFile ("prompt.txt").replaceWithText (userText);
        jobDir.getChildFile ("system_prompt.txt").replaceWithText (system);

        const auto stderrFile = jobDir.getChildFile ("claude.stderr");
        const auto model      = options.model.isNotEmpty() ? options.model : juce::String (claudeDefaultModel);

        /*
            An open-ended request on a dynamics defect is two turns. The prompt
            answers "something is off" by describing rather than moving, so the
            first turn is scored on whether the description names the right kind
            of problem, and a scripted "yes, that's it - fix it" then asks for the
            move the metric scores. The second turn resumes the CLI session, so
            the model sees its own description; the serve process reloads the
            state the first turn left.
        */
        const auto twoTurn = item.family == Family::dynamics && item.mode == Mode::blindTold;
        outcome.twoTurn = twoTurn;

        /*
            The fixed flags live in the shell line and only the variable content
            is passed as arguments, because juce::ChildProcess drops an empty
            argument on the way to execvp, and two of the flags that matter take
            one: --tools "" and --setting-sources "". With them dropped the CLI
            read the next flag as the value and refused to start. The session
            flags differ per call, so they are spliced into the line as text.
        */
        const auto invoke = [&] (const juce::String& text, const juce::String& resumeId,
                                 const juce::String& stdoutName) -> juce::var
        {
            const juce::String sessionFlags = resumeId.isNotEmpty() ? juce::String ("--resume \"$7\"")
                                            : twoTurn               ? juce::String()
                                                                    : juce::String ("--no-session-persistence");

            juce::StringArray args;
            args.add ("/bin/sh");
            args.add ("-c");
            args.add ("exec \"$1\" -p --model \"$2\" --system-prompt \"$3\" --tools \"\" "
                      "--mcp-config \"$4\" --strict-mcp-config --allowedTools \"mcp__audio_agents__*\" "
                      "--permission-mode bypassPermissions " + sessionFlags + " --setting-sources \"\" "
                      "--max-budget-usd \"$5\" --output-format json \"$6\" < /dev/null 2>> \"$0\"");
            args.add (stderrFile.getFullPathName());
            args.add (options.claudeBin);
            args.add (model);
            args.add (system);
            args.add (jobDir.getChildFile ("mcp.json").getFullPathName());
            args.add (claudeMaxBudgetUsd);
            args.add (text);
            args.add (resumeId.isNotEmpty() ? resumeId : juce::String ("-"));

            const auto started = std::chrono::steady_clock::now();

            juce::ChildProcess process;

            if (! process.start (args, juce::ChildProcess::wantStdOut))
            {
                outcome.failed = true;
                outcome.error  = "could not start " + options.claudeBin;
                return {};
            }

            const auto output = process.readAllProcessOutput();
            process.waitForProcessToFinish (5000);

            outcome.seconds += std::chrono::duration<double> (std::chrono::steady_clock::now() - started).count();

            jobDir.getChildFile (stdoutName).replaceWithText (output);

            const auto reply = juce::JSON::parse (output);

            if (! reply.isObject())
            {
                outcome.failed = true;
                outcome.error  = "claude exit " + juce::String (static_cast<int> (process.getExitCode()))
                               + ", no JSON on stdout: " + output.substring (0, 200).trim()
                               + " | stderr: " + stderrFile.loadFileAsString().substring (0, 300).trim();
                return {};
            }

            if (static_cast<bool> (reply.getProperty ("is_error", false)))
            {
                outcome.failed = true;
                outcome.error  = "claude: " + reply.getProperty ("api_error", "").toString()
                               + " " + reply.getProperty ("result", "").toString().substring (0, 300);
            }

            // The CLI counts assistant turns; everything but the last was a tool round.
            outcome.rounds += juce::jmax (0, static_cast<int> (reply.getProperty ("num_turns", 0)) - 1);

            if (const auto usage = reply.getProperty ("modelUsage", juce::var()); usage.isObject())
            {
                for (const auto& entry : usage.getDynamicObject()->getProperties())
                {
                    const auto& u = entry.value;

                    if (! outcome.modelUsed.contains (entry.name.toString()))
                        outcome.modelUsed = outcome.modelUsed.isEmpty() ? entry.name.toString()
                                                                        : outcome.modelUsed + "+" + entry.name.toString();
                    outcome.inputTokens         += static_cast<int> (u.getProperty ("inputTokens", 0));
                    outcome.outputTokens        += static_cast<int> (u.getProperty ("outputTokens", 0));
                    outcome.cacheReadTokens     += static_cast<int> (u.getProperty ("cacheReadInputTokens", 0));
                    outcome.cacheCreationTokens += static_cast<int> (u.getProperty ("cacheCreationInputTokens", 0));
                    outcome.costUsd             += static_cast<double> (u.getProperty ("costUSD", 0.0));
                }
            }

            return reply;
        };

        const auto first = invoke (userText, {}, "claude.stdout");

        if (outcome.failed)
            return outcome;

        outcome.reply = first.getProperty ("result", "").toString();

        if (twoTurn)
        {
            outcome.turn1Reply = outcome.reply;
            outcome.named      = replyNamesDefect (item.deg.kind, outcome.turn1Reply);
            outcome.turns      = 2;

            const auto sessionId = first.getProperty ("session_id", "").toString();

            if (sessionId.isEmpty())
            {
                outcome.failed = true;
                outcome.error  = "turn 1 returned no session_id to resume";
                return outcome;
            }

            jobDir.getChildFile ("prompt2.txt").replaceWithText (followUpSentence);

            const auto second = invoke (followUpSentence, sessionId, "claude2.stdout");

            if (outcome.failed)
                return outcome;

            outcome.reply = second.getProperty ("result", "").toString();
        }

        // The CLI prices at list; the subscription pays for it, so the number
        // is what the run would have cost on a key, which is still worth knowing.
        outcome.costKnown = true;

        //--- what the server saw and left ----------------------------------------
        const auto callsFile = jobDir.getChildFile ("calls.jsonl");

        if (callsFile.existsAsFile())
        {
            juce::StringArray lines;
            lines.addLines (callsFile.loadFileAsString());

            for (const auto& line : lines)
            {
                const auto c = juce::JSON::parse (line);

                if (! c.isObject())
                    continue;

                outcome.calls.push_back ({ c.getProperty ("name", "").toString(),
                                           c.getProperty ("input", juce::var()),
                                           static_cast<bool> (c.getProperty ("is_error", false)),
                                           c.getProperty ("content", "").toString() });
            }
        }

        const auto stateFile = jobDir.getChildFile ("state.json");
        juce::String stateError;

        if (! stateFile.existsAsFile()
            || ! stateFromVar (juce::JSON::parse (stateFile), outcome.bands, outcome.dynamics, stateError))
        {
            // Without a state there is nothing to score. A run that got this far
            // with no state is a server that never came up, and the log says why.
            if (! outcome.failed)
            {
                outcome.failed = true;
                outcome.error  = "the tool server left no state: " + stateError
                               + " | " + jobDir.getChildFile ("server.log").loadFileAsString().substring (0, 300).trim();
            }
        }

        return outcome;
    }

    //==========================================================================
    //--- serve: the MCP side of the claude transport --------------------------------
    /*
        JSON-RPC 2.0, one message per line, on stdin and stdout. The CLI spawns
        one of these per run and talks to it for the length of the session, so
        the state lives here in memory and is mirrored to state.json after every
        call for the runner to pick up once the CLI has exited.

        Nothing but protocol goes to stdout. Diagnostics go to server.log.
    */
    struct Server
    {
        juce::File jobDir;
        juce::File logFile;
        MaterialEq eq;
        Material   material;
        Item       item;

        void log (const juce::String& line)
        {
            logFile.appendText (juce::Time::getCurrentTime().toISO8601 (true) + " " + line + "\n");
        }

        void writeState()
        {
            jobDir.getChildFile ("state.json").replaceWithText (juce::JSON::toString (stateToVar (eq.bands, eq.dynamics)));
        }

        static void reply (const juce::var& message)
        {
            const auto text = juce::JSON::toString (message, true) + "\n";
            std::fwrite (text.toRawUTF8(), 1, text.getNumBytesAsUTF8(), stdout);
            std::fflush (stdout);
        }

        static juce::var envelope (const juce::var& id)
        {
            juce::var message;
            auto* o = newObject (message);

            o->setProperty ("jsonrpc", "2.0");
            o->setProperty ("id", id);

            return message;
        }

        static void replyResult (const juce::var& id, const juce::var& result)
        {
            auto message = envelope (id);
            message.getDynamicObject()->setProperty ("result", result);
            reply (message);
        }

        static void replyError (const juce::var& id, int code, const juce::String& text)
        {
            juce::var error;
            auto* e = newObject (error);
            e->setProperty ("code", code);
            e->setProperty ("message", text);

            auto message = envelope (id);
            message.getDynamicObject()->setProperty ("error", error);
            reply (message);
        }

        bool setUp (juce::String& error)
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

            juce::AudioBuffer<float> reference, bleed;
            double                   sampleRate = 0.0, bleedRate = 0.0;

            const auto clipFile = job.getProperty ("clip_file", "").toString();

            if (clipFile.isNotEmpty())
            {
                if (! clips.loadFile (juce::File (clipFile), reference, sampleRate, error))
                    return false;
            }
            else if (! clips.load (item.clipId, reference, sampleRate, error))
            {
                return false;
            }

            juce::AudioBuffer<float>* bleedSource = nullptr;

            if (const auto bleedFile = job.getProperty ("bleed_file", "").toString(); bleedFile.isNotEmpty())
            {
                if (! clips.loadFile (juce::File (bleedFile), bleed, bleedRate, error))
                    return false;

                bleedSource = &bleed;
            }
            else if (item.deg.kind == Degradation::Kind::bleed && item.deg.bleedClip.startsWith ("synthetic:"))
            {
                if (! clips.load (item.deg.bleedClip, bleed, bleedRate, error))
                    return false;

                bleedSource = &bleed;
            }

            material = prepareMaterial (item, reference, sampleRate, bleedSource);

            eq.material   = material.input;
            eq.sampleRate = material.sampleRate;
            eq.bands      = material.presetBands;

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
                juce::var result, capabilities, toolsCap, info;
                auto* r = newObject (result);
                auto* c = newObject (capabilities);
                newObject (toolsCap);
                auto* i = newObject (info);

                c->setProperty ("tools", toolsCap);
                i->setProperty ("name", "audio_agents");
                i->setProperty ("version", "0.1");

                r->setProperty ("protocolVersion", params.getProperty ("protocolVersion", "2025-06-18"));
                r->setProperty ("capabilities", capabilities);
                r->setProperty ("serverInfo", info);

                replyResult (id, result);
                return;
            }

            // Notifications carry no id and get no reply.
            if (id.isVoid())
                return;

            if (method == "ping")
            {
                juce::var empty;
                newObject (empty);
                replyResult (id, empty);
                return;
            }

            if (method == "tools/list")
            {
                juce::Array<juce::var> tools;

                const auto definitions = toolDefinitions();

                for (int i = 0; i < definitions.size(); ++i)
                {
                    const auto& definition = definitions[i];

                    juce::var tool;
                    auto* t = newObject (tool);

                    // The Messages API spells it input_schema; MCP spells it
                    // inputSchema. `strict` is an API flag MCP has no use for.
                    t->setProperty ("name",        definition.getProperty ("name", ""));
                    t->setProperty ("description", definition.getProperty ("description", ""));
                    t->setProperty ("inputSchema", definition.getProperty ("input_schema", juce::var()));

                    tools.add (tool);
                }

                juce::var result;
                newObject (result)->setProperty ("tools", tools);
                replyResult (id, result);
                return;
            }

            if (method == "tools/call")
            {
                const auto name  = params.getProperty ("name", "").toString();
                auto       input = params.getProperty ("arguments", juce::var());

                if (! input.isObject())
                    newObject (input);

                const auto result = executeTool (name, input, eq.context());

                log ("   " + name + " " + juce::JSON::toString (input, true) + (result.isError ? "  ERROR" : ""));

                {
                    juce::var record;
                    auto* o = newObject (record);

                    o->setProperty ("name",     name);
                    o->setProperty ("input",    input);
                    o->setProperty ("is_error", result.isError);
                    o->setProperty ("content",  result.content);

                    jobDir.getChildFile ("calls.jsonl").appendText (juce::JSON::toString (record, true) + "\n");
                }

                writeState();

                juce::var text;
                auto* t = newObject (text);
                t->setProperty ("type", "text");
                t->setProperty ("text", result.content);

                juce::Array<juce::var> content;
                content.add (text);

                juce::var response;
                auto* r = newObject (response);
                r->setProperty ("content", content);
                r->setProperty ("isError", result.isError);

                replyResult (id, response);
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

    //==========================================================================
    //--- selection -------------------------------------------------------------------
    /** smoke < standard < extended; legacy and vocab are their own lists. An item is tagged
        with the narrowest battery it belongs to, so "standard" takes everything
        tagged smoke or standard.
    */
    int batteryRank (const juce::String& battery)
    {
        if (battery == "smoke")    return 0;
        if (battery == "standard") return 1;
        if (battery == "extended") return 2;
        return -1;
    }

    struct Selection
    {
        juce::String      battery = "smoke";
        juce::StringArray modes, families, ids;
        int               shardIndex = 0, shardCount = 1;
    };

    std::vector<Item> selectItems (const std::vector<Item>& all, const Selection& selection)
    {
        std::vector<Item> chosen;

        for (const auto& item : all)
        {
            if (selection.ids.size() > 0)
            {
                if (! selection.ids.contains (item.id))
                    continue;
            }
            else
            {
                // legacy and vocab are their own lists, not rungs of the ladder.
                if (batteryRank (selection.battery) < 0 ? item.battery != selection.battery
                                                        : batteryRank (item.battery) < 0
                                                              || batteryRank (item.battery) > batteryRank (selection.battery))
                    continue;

                if (selection.modes.size() > 0 && ! selection.modes.contains (modeName (item.mode)))
                    continue;

                if (selection.families.size() > 0 && ! selection.families.contains (familyName (item.family)))
                    continue;
            }

            chosen.push_back (item);
        }

        if (selection.shardCount > 1)
        {
            std::vector<Item> shard;

            for (size_t i = 0; i < chosen.size(); ++i)
                if (static_cast<int> (i % static_cast<size_t> (selection.shardCount)) == selection.shardIndex)
                    shard.push_back (chosen[i]);

            return shard;
        }

        return chosen;
    }

    //==========================================================================
    //--- records --------------------------------------------------------------------
    juce::var itemToRecordVar (const Item& item)
    {
        juce::var v;
        auto* o = newObject (v);

        o->setProperty ("id",       item.id);
        o->setProperty ("clip",     item.clipId);
        o->setProperty ("family",   familyName (item.family));
        o->setProperty ("mode",     modeName (item.mode));
        o->setProperty ("recipe",   item.deg.recipe);
        o->setProperty ("battery",  item.battery);
        o->setProperty ("sentence", item.sentence);
        o->setProperty ("track",    item.track);

        if (item.expectedHz > 0.0f)
            o->setProperty ("expected_hz", item.expectedHz);

        return v;
    }

    struct Context
    {
        juce::String runId;
        juce::String promptHash;
        juce::String gitRev;
        juce::File   out;
    };

    juce::var baseRecord (const Context& context, const Item& item, const juce::String& transport)
    {
        juce::var record;
        auto* o = newObject (record);

        o->setProperty ("schema",      1);
        o->setProperty ("run_id",      context.runId);
        o->setProperty ("timestamp",   juce::Time::getCurrentTime().toISO8601 (true));
        o->setProperty ("transport",   transport);
        o->setProperty ("prompt_hash", context.promptHash);
        o->setProperty ("git_rev",     context.gitRev);
        o->setProperty ("item",        itemToRecordVar (item));

        return record;
    }

    void writeRecord (const Context& context, const juce::var& record)
    {
        context.out.appendText (juce::JSON::toString (record, true) + "\n");
    }

    void addScores (juce::var& record, const Item& item, const Material& material, const Scores& scores,
                    const BandStates& bands, const DynamicsState& dynamics)
    {
        auto* o = record.getDynamicObject();

        o->setProperty ("scores",  scoresToVar (scores));
        o->setProperty ("primary", primaryScore (item, scores));
        o->setProperty ("passed",  passed (item, scores));
        o->setProperty ("verdict", verdictName (verdict (item, material, scores, bands, dynamics)));
    }

    //==========================================================================
    //--- summary ---------------------------------------------------------------------
    struct Tally
    {
        int    n = 0, full = 0, partial = 0, wrong = 0, failed = 0;
        double primarySum = 0.0;
    };

    struct BaselineTally
    {
        int    n = 0;
        double nomove = 0.0, oracle = 0.0, random = 0.0;
        int    oracleN = 0, oracleFull = 0;
    };

    //==========================================================================
    void printUsage()
    {
        std::printf (
            "RestoreProbe: the degrade-and-restore battery against a live model\n\n"
            "  --transport claude|api   claude: the Claude Code CLI on your subscription (default)\n"
            "                           api: ChatAgent with the key from the plugin's store\n"
            "  --model <id>             sonnet (claude) or the provider default (api)\n"
            "  --provider <id>          api only: anthropic | openai | deepseek | qwen | ollama | custom\n"
            "  --key <key>              api only: save a key for the provider, then use it\n"
            "  --claude-bin <path>      claude only: the CLI executable (default: claude on PATH)\n"
            "  --timeout <sec>          api only: per turn (default 180)\n"
            "  --no-judge               skip the reply judge (controls, open-ended dynamics and presets)\n"
            "  --judge-model <id>       the judge's model (default sonnet)\n\n"
            "  --items <file>           default eval/items.json\n"
            "  --clips <dir>            default eval/clips\n"
            "  --manifest <file>        default eval/manifest.json\n"
            "  --battery <name>         smoke (default) | standard | extended | legacy\n"
            "  --mode <I1|I2|B1|B2>     repeatable\n"
            "  --family <name>          repeatable: eq | dynamics | bad_preset | control | legacy\n"
            "  --item <id>              repeatable; overrides battery, mode and family\n"
            "  --runs <n>               repetitions per item (default 1; 0 with --baselines scores no model)\n"
            "  --shard <i/n>            every n-th item starting at i (1-based), for parallel processes\n"
            "  --out <file.jsonl>       default eval/runs/<transport>_<model>_<stamp>.jsonl\n"
            "  --baselines              also write no-move, oracle and random records (no inference)\n"
            "  --draws <n>              random baseline draws (default 20)\n"
            "  --list                   print the selected items and exit\n"
            "  --dry-run                print what the first item would send and exit\n\n"
            "  RestoreProbe serve <jobdir>   the MCP tool server the claude transport spawns\n"
            "  RestoreProbe rejudge <run.jsonl> --judge-model <m> [--out <file>]\n"
            "                           grade the replies in a run file again with another judge\n");
    }
}

//==============================================================================
int main (int argc, char* argv[])
{
    juce::StringArray args;

    for (int i = 1; i < argc; ++i)
        args.add (juce::String::fromUTF8 (argv[i]));

    //--- serve: stdout is the protocol, so nothing else may print ---------------
    if (args.size() >= 2 && args[0] == "serve")
    {
        juce::ScopedJuceInitialiser_GUI juceInitialiser;
        return serve (juce::File::getCurrentWorkingDirectory().getChildFile (args[1]));
    }

    // Unbuffered for the same reason as CalibrationProbe: a redirected run is
    // read while it runs.
    setvbuf (stdout, nullptr, _IONBF, 0);

    juce::ScopedJuceInitialiser_GUI juceInitialiser;

    if (args.contains ("--help") || args.contains ("-h"))
    {
        printUsage();
        return 0;
    }

    //--- options --------------------------------------------------------------
    RunOptions options;
    options.transport      = argumentValue (args, "--transport", "claude");
    options.model          = argumentValue (args, "--model");
    options.claudeBin      = argumentValue (args, "--claude-bin", "claude");
    options.provider       = providerFromId (argumentValue (args, "--provider", "anthropic"));
    options.timeoutSeconds = juce::jmax (5, argumentValue (args, "--timeout", "180").getIntValue());
    options.judge          = ! args.contains ("--no-judge");
    /*
        Sonnet: on the same 47 replies, Haiku and Sonnet agreed on 91 %, which is
        Haiku's own repeat-run agreement, so they are equivalent; Opus agreed
        with each on 87 % and was lenient on a band named as a problem and then
        followed by a question, which the rubric counts as an assertion. Sonnet
        costs the same 4 s per call and has more headroom. `rejudge` is how to
        check this again.
    */
    options.judgeModel     = argumentValue (args, "--judge-model", "sonnet");

    if (options.transport != "claude" && options.transport != "api")
    {
        std::printf ("--transport must be claude or api, not %s\n", options.transport.toRawUTF8());
        return 2;
    }

    if (const auto key = argumentValue (args, "--key"); key.isNotEmpty())
    {
        ApiKeyStore store;
        store.set (options.provider, key);
        std::printf ("Saved a key for %s to the shared key store.\n", providerInfo (options.provider).displayName);
    }

    Selection selection;
    selection.battery  = argumentValue (args, "--battery", "smoke");
    selection.modes    = argumentValues (args, "--mode");
    selection.families = argumentValues (args, "--family");
    selection.ids      = argumentValues (args, "--item");

    if (const auto shard = argumentValue (args, "--shard"); shard.isNotEmpty())
    {
        selection.shardIndex = shard.upToFirstOccurrenceOf ("/", false, false).getIntValue() - 1;
        selection.shardCount = shard.fromFirstOccurrenceOf ("/", false, false).getIntValue();

        if (selection.shardCount < 1 || selection.shardIndex < 0 || selection.shardIndex >= selection.shardCount)
        {
            std::printf ("--shard wants i/n with 1 <= i <= n\n");
            return 2;
        }
    }

    const auto runs      = juce::jmax (0, argumentValue (args, "--runs", "1").getIntValue());
    const auto draws     = juce::jmax (1, argumentValue (args, "--draws", "20").getIntValue());
    const auto baselines = args.contains ("--baselines");
    const auto listOnly  = args.contains ("--list");
    const auto dryRun    = args.contains ("--dry-run");

    //--- the items ------------------------------------------------------------
    const auto itemsFile = fileArgument (args, "--items", "eval/items.json");

    std::vector<Item> allItems;
    juce::String      error;

    if (! loadItems (itemsFile, allItems, error))
    {
        std::printf ("cannot load %s: %s\n", itemsFile.getFullPathName().toRawUTF8(), error.toRawUTF8());
        return 1;
    }

    //--- rejudge: grade the replies in an existing run file again -------------
    /*
        For choosing the judge model: the same replies graded by two models, with
        no agent runs, is what says whether Haiku's labels agree with Opus's.
        Writes one line per graded record: run id, item id, the original judge
        and the new one.
    */
    if (args.size() >= 2 && args[0] == "rejudge")
    {
        const auto inFile  = juce::File::getCurrentWorkingDirectory().getChildFile (args[1]);
        const auto outFile = fileArgument (args, "--out", args[1] + "." + options.judgeModel + ".rejudged.jsonl");
        const auto jobDir  = outFile.getSiblingFile (outFile.getFileNameWithoutExtension() + ".jobs");
        jobDir.createDirectory();

        juce::StringArray lines;
        inFile.readLines (lines);

        auto graded = 0, failed = 0;
        auto cost   = 0.0;
        outFile.deleteFile();

        for (const auto& line : lines)
        {
            const auto record = juce::JSON::parse (line);

            if (! record.isObject() || record.getProperty ("transport", "").toString() != "claude")
                continue;

            const auto itemId = record["item"].getProperty ("id", "").toString();
            const auto found  = std::find_if (allItems.begin(), allItems.end(),
                                              [&] (const Item& i) { return i.id == itemId; });

            if (found == allItems.end() || ! wantsJudge (*found))
                continue;

            const auto twoTurn = static_cast<int> (record.getProperty ("turns", 1)) > 1;
            const auto reply   = record.getProperty (twoTurn ? "turn1_reply" : "reply", "").toString();
            const auto judged  = runJudge (*found, reply, options, jobDir);

            ++graded;
            cost += judged.costUsd;

            if (! judged.ok)
                ++failed;

            auto* o = new juce::DynamicObject();
            juce::var out (o);
            o->setProperty ("run_id",         record.getProperty ("run_id", ""));
            o->setProperty ("item",           record["item"]);
            o->setProperty ("reply",          reply);
            o->setProperty ("original_judge", record.getProperty ("judge", juce::var()));
            o->setProperty ("judge",          judgeToVar (judged));

            outFile.appendText (juce::JSON::toString (out, true) + "\n");

            std::printf ("%-56s %-18s -> %-18s %.1fs\n", itemId.substring (0, 56).toRawUTF8(),
                         record["judge"].getProperty ("label", "").toString().toRawUTF8(),
                         judged.ok ? judged.label.toRawUTF8() : judged.error.toRawUTF8(), judged.seconds);
        }

        std::printf ("%d graded by %s, %d failed, ~$%.3f at list price, written to %s\n",
                     graded, options.judgeModel.toRawUTF8(), failed, cost, outFile.getFullPathName().toRawUTF8());
        return failed == 0 ? 0 : 1;
    }

    const auto items = selectItems (allItems, selection);

    if (items.empty())
    {
        std::printf ("no items selected from %d\n", static_cast<int> (allItems.size()));
        return 1;
    }

    ClipStore clips;
    clips.dir = fileArgument (args, "--clips", "eval/clips");

    // The manifest is the list of clips that exist; an item naming a clip it
    // does not know is a mistake in items.json, worth saying before a run.
    {
        const auto manifest = juce::JSON::parse (fileArgument (args, "--manifest", "eval/manifest.json"));
        const auto list     = manifest.getProperty ("clips", juce::var());

        if (list.isArray())
        {
            juce::StringArray known;

            for (int i = 0; i < list.size(); ++i)
                known.add (list[i].getProperty ("id", "").toString());

            for (const auto& item : items)
                if (! item.isSynthetic() && ! known.contains (item.clipId))
                    std::printf ("warning: %s names clip %s, which is not in the manifest\n",
                                 item.id.toRawUTF8(), item.clipId.toRawUTF8());
        }
    }

    if (listOnly)
    {
        for (const auto& item : items)
            std::printf ("%-56s %-10s %s  %-9s %-16s \"%s\"\n", item.id.toRawUTF8(), familyName (item.family),
                         modeName (item.mode), item.battery.toRawUTF8(), item.clipId.toRawUTF8(),
                         item.sentence.toRawUTF8());

        std::printf ("%d items\n", static_cast<int> (items.size()));
        return 0;
    }

    //--- dry run: what would be sent --------------------------------------------
    if (dryRun)
    {
        const auto& item     = items.front();
        const auto  prepared = prepareItem (item, clips);

        if (! prepared.ok)
        {
            std::printf ("%s: %s\n", item.id.toRawUTF8(), prepared.error.toRawUTF8());
            return 1;
        }

        MaterialEq eq;
        eq.material   = prepared.material.input;
        eq.sampleRate = prepared.material.sampleRate;
        eq.bands      = prepared.material.presetBands;

        const auto definitions = toolDefinitions();
        juce::StringArray toolNames;

        for (int i = 0; i < definitions.size(); ++i)
            toolNames.add (definitions[i].getProperty ("name", "").toString());

        std::printf ("item       %s\ntransport  %s\nmodel      %s\nclip       %s at %.0f Hz, %.1f s\n"
                     "system     %d chars\ntools      %s\n\n--- user text ---\n%s\n",
                     item.id.toRawUTF8(), options.transport.toRawUTF8(),
                     (options.model.isNotEmpty() ? options.model : juce::String (options.transport == "claude" ? claudeDefaultModel : "provider default")).toRawUTF8(),
                     item.clipId.toRawUTF8(), prepared.material.sampleRate,
                     prepared.material.input.getNumSamples() / prepared.material.sampleRate,
                     systemPrompt().length(), toolNames.joinIntoString (", ").toRawUTF8(),
                     composeUserText (eq.context(), item).toRawUTF8());

        if (options.transport == "api")
        {
            LlmRequest request;
            request.provider     = options.provider;
            request.model        = options.model;
            request.systemPrompt = systemPrompt();
            request.tools        = definitions;

            auto turn = Turn::userText (item.sentence);
            turn.content.insert (turn.content.begin(), ContentBlock::makeText (turnContext (eq.context(), item.track)));
            request.transcript = { turn };

            std::printf ("\n--- api body: %d bytes, two text blocks in the user turn ---\n",
                         LlmClient::buildRequestBody (request).length());
        }

        return 0;
    }

    //--- the run ---------------------------------------------------------------
    Context context;
    context.runId = juce::Uuid().toString();

    {
        const auto fingerprint = systemPrompt() + juce::JSON::toString (toolDefinitions());
        context.promptHash = juce::SHA256 (fingerprint.toRawUTF8(), fingerprint.getNumBytesAsUTF8()).toHexString();

        juce::ChildProcess git;

        if (git.start (juce::StringArray { "git", "-C", sourceDir().getFullPathName(), "rev-parse", "--short", "HEAD" },
                       juce::ChildProcess::wantStdOut))
            context.gitRev = git.readAllProcessOutput().trim();
    }

    const auto modelLabel = options.model.isNotEmpty() ? options.model
                          : options.transport == "claude" ? juce::String (claudeDefaultModel) : juce::String ("default");

    context.out = fileArgument (args, "--out",
                                "eval/runs/" + options.transport + "_" + modelLabel.replaceCharacters ("/:", "--")
                                    + "_" + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M") + ".jsonl");
    context.out.getParentDirectory().createDirectory();

    options.jobsRoot = context.out.getSiblingFile (context.out.getFileNameWithoutExtension() + ".jobs");

    std::printf ("transport  %s\nmodel      %s\nitems      %d x %d runs%s\nout        %s\nprompt     %s\n\n",
                 options.transport.toRawUTF8(), modelLabel.toRawUTF8(), static_cast<int> (items.size()), runs,
                 baselines ? " + baselines" : "", context.out.getFullPathName().toRawUTF8(),
                 context.promptHash.substring (0, 12).toRawUTF8());

    std::map<juce::String, Tally>         tallies;
    std::map<juce::String, BaselineTally> baselineTallies;
    double totalCost = 0.0;
    int    totalRuns = 0, totalFailed = 0;

    for (const auto& item : items)
    {
        const auto group    = juce::String (familyName (item.family)) + "/" + modeName (item.mode);
        const auto prepared = prepareItem (item, clips);

        if (! prepared.ok)
        {
            std::printf ("%-56s %s  SKIPPED  %s\n", item.id.toRawUTF8(), modeName (item.mode), prepared.error.toRawUTF8());

            auto record = baseRecord (context, item, options.transport);
            record.getDynamicObject()->setProperty ("failed", true);
            record.getDynamicObject()->setProperty ("error", "material: " + prepared.error);
            writeRecord (context, record);
            continue;
        }

        const auto& material = prepared.material;

        // A gap item whose clip never gets under the bed cannot be scored at
        // this bed level. Said once here, rather than scored as a miss.
        if ((item.deg.kind == Degradation::Kind::bleed || item.deg.kind == Degradation::Kind::noiseFloor) && ! material.hasGaps)
        {
            std::printf ("%-56s %s  UNSCORABLE  only %.1f%% of the clip sits under the bed (%.0f%% needed)\n",
                         item.id.toRawUTF8(), modeName (item.mode), 100.0f * material.gapCoverage,
                         100.0f * thresholds::minimumGapCoverage);

            auto record = baseRecord (context, item, options.transport);
            record.getDynamicObject()->setProperty ("failed", true);
            record.getDynamicObject()->setProperty ("unscorable", true);
            record.getDynamicObject()->setProperty ("error", juce::String::formatted ("unscorable: %.1f%% of the clip under the bed", 100.0f * material.gapCoverage));
            writeRecord (context, record);
            continue;
        }

        //--- baselines: the same scorer with no model ------------------------------
        if (baselines)
        {
            auto& tally = baselineTallies[group];
            ++tally.n;

            {
                const auto scores = score (item, material, material.presetBands, {});
                auto record = baseRecord (context, item, "nomove");
                addScores (record, item, material, scores, material.presetBands, {});
                writeRecord (context, record);
                tally.nomove += primaryScore (item, scores);
            }

            if (const auto call = oracleCall (item, material); ! call.isVoid())
            {
                MaterialEq eq;
                eq.material   = material.input;
                eq.sampleRate = material.sampleRate;
                eq.bands      = material.presetBands;

                const auto result = executeTool (oracleToolName (item), call, eq.context());
                const auto scores = score (item, material, eq.bands, eq.dynamics);

                auto record = baseRecord (context, item, "oracle");
                addScores (record, item, material, scores, eq.bands, eq.dynamics);

                if (verdict (item, material, scores, eq.bands, eq.dynamics) == Verdict::full)
                    ++tally.oracleFull;

                std::vector<ToolCall> calls { { oracleToolName (item), call, result.isError, result.content } };
                record.getDynamicObject()->setProperty ("tool_calls", toolCallsToVar (calls));
                record.getDynamicObject()->setProperty ("final_state", stateToVar (eq.bands, eq.dynamics));
                writeRecord (context, record);

                tally.oracle += primaryScore (item, scores);
                ++tally.oracleN;
            }

            {
                const auto summary = randomBaseline (item, material, draws, 20251204);

                auto record = baseRecord (context, item, "random");
                auto* o = record.getDynamicObject();
                o->setProperty ("primary", summary.mean);
                o->setProperty ("random_mean", summary.mean);
                o->setProperty ("random_p90", summary.p90);
                o->setProperty ("random_draws", summary.draws);
                writeRecord (context, record);

                tally.random += summary.mean;
            }
        }

        //--- the model -----------------------------------------------------------
        for (int run = 0; run < runs; ++run)
        {
            const auto jobDir = options.jobsRoot.getChildFile (item.id + "_r" + juce::String (run + 1));

            const auto outcome = options.transport == "api" ? runApi (item, material, options)
                                                            : runClaude (item, material, prepared, options, jobDir);

            auto record = baseRecord (context, item, options.transport);
            auto* o = record.getDynamicObject();

            o->setProperty ("model",     outcome.modelUsed.isNotEmpty() ? outcome.modelUsed : modelLabel);
            o->setProperty ("provider",  options.transport == "api" ? juce::String (providerInfo (options.provider).id)
                                                                    : juce::String ("claude-code"));
            o->setProperty ("run_index", run);
            o->setProperty ("tool_calls", toolCallsToVar (outcome.calls));
            o->setProperty ("tool_rounds", outcome.rounds);
            o->setProperty ("ran_out_of_rounds", outcome.ranOutOfRounds);
            o->setProperty ("reply",   outcome.reply);
            o->setProperty ("turns",   outcome.turns);

            //--- the judge: what the reply claimed, next to what moved ----------
            JudgeResult judged;

            if (options.judge && options.transport == "claude" && ! outcome.failed && wantsJudge (item))
            {
                judged = runJudge (item, outcome.twoTurn ? outcome.turn1Reply : outcome.reply, options, jobDir);
                o->setProperty ("judge", judgeToVar (judged));
                totalCost += judged.costUsd;
            }

            if (outcome.twoTurn)
            {
                // The judge's reading of the first turn replaces the keyword
                // rubric when it answered; the record says which one decided.
                const auto byJudge = judged.ok && item.family == Family::dynamics;

                o->setProperty ("named",       byJudge ? judged.label == "names_defect" : outcome.named);
                o->setProperty ("named_by",    byJudge ? "judge" : "keywords");
                o->setProperty ("turn1_reply", outcome.turn1Reply);
            }

            o->setProperty ("seconds", outcome.seconds);
            o->setProperty ("failed",  outcome.failed);
            o->setProperty ("error",   outcome.error);

            if (options.transport == "claude")
            {
                o->setProperty ("transport_notes",
                                "Claude Code CLI headless; context and sentence sent as one user string; "
                                "tools reached over MCP as mcp__audio_agents__<name>; loop is the CLI's, not ChatAgent's; "
                                "cost is list price, paid by the subscription");
                o->setProperty ("job_dir", jobDir.getFullPathName());
            }

            {
                juce::var usage;
                auto* u = newObject (usage);
                u->setProperty ("input_tokens",          outcome.inputTokens);
                u->setProperty ("output_tokens",         outcome.outputTokens);
                u->setProperty ("cache_read_tokens",     outcome.cacheReadTokens);
                u->setProperty ("cache_creation_tokens", outcome.cacheCreationTokens);
                u->setProperty ("cost_usd",              outcome.costUsd);
                u->setProperty ("cost_known",            outcome.costKnown);
                o->setProperty ("usage", usage);
            }

            auto& tally = tallies[group];
            ++tally.n;
            ++totalRuns;
            totalCost += outcome.costUsd;

            if (outcome.failed)
            {
                ++tally.failed;
                ++totalFailed;
                writeRecord (context, record);

                std::printf ("%-56s %s %-6s FAILED  %s\n", item.id.toRawUTF8(), modeName (item.mode),
                             options.transport.toRawUTF8(), outcome.error.toRawUTF8());
                continue;
            }

            const auto scores = score (item, material, outcome.bands, outcome.dynamics);
            const auto tier   = verdict (item, material, scores, outcome.bands, outcome.dynamics);
            const auto value  = primaryScore (item, scores);

            o->setProperty ("final_state", stateToVar (outcome.bands, outcome.dynamics));
            addScores (record, item, material, scores, outcome.bands, outcome.dynamics);
            writeRecord (context, record);

            switch (tier)
            {
                case Verdict::full:    ++tally.full;    break;
                case Verdict::partial: ++tally.partial; break;
                case Verdict::wrong:   ++tally.wrong;   break;
            }

            tally.primarySum += value;

            const auto named = outcome.twoTurn ? static_cast<bool> (o->getProperty ("named")) : false;

            std::printf ("%-56s %s %-6s %-7s %+.2f  %d calls %d rounds  %5.1fs%s%s\n", item.id.toRawUTF8(),
                         modeName (item.mode), options.transport.toRawUTF8(), verdictName (tier), value,
                         static_cast<int> (outcome.calls.size()), outcome.rounds, outcome.seconds,
                         outcome.twoTurn ? (named ? "  2 turns, named" : "  2 turns, NOT named") : "",
                         judged.attempted ? ("  judge: " + (judged.ok ? judged.label : "ERROR")).toRawUTF8() : "");
        }
    }

    //--- summary ------------------------------------------------------------------
    if (! tallies.empty())
    {
        std::printf ("\n%-22s %5s %6s %8s %6s %7s %8s", "family/mode", "n", "full", "partial", "wrong", "fail", "primary");

        if (baselines)
            std::printf (" %8s %8s %8s %11s", "nomove", "oracle", "random", "oracle full");
    }

    std::printf ("\n");

    for (const auto& [group, tally] : tallies)
    {
        const auto scored = tally.n - tally.failed;
        const auto pct    = [scored] (int count) { return scored > 0 ? 100.0 * count / scored : 0.0; };

        std::printf ("%-22s %5d %5.0f%% %7.0f%% %5.0f%% %7d %8.2f", group.toRawUTF8(), tally.n,
                     pct (tally.full), pct (tally.partial), pct (tally.wrong), tally.failed,
                     scored > 0 ? tally.primarySum / scored : 0.0);

        if (baselines)
        {
            const auto found = baselineTallies.find (group);

            if (found != baselineTallies.end() && found->second.n > 0)
            {
                const auto& b = found->second;
                std::printf (" %8.2f %8.2f %8.2f %6d/%-4d", b.nomove / b.n,
                             b.oracleN > 0 ? b.oracle / b.oracleN : 0.0, b.random / b.n, b.oracleFull, b.oracleN);
            }
        }

        std::printf ("\n");
    }

    if (runs == 0 && baselines)
        for (const auto& [group, b] : baselineTallies)
            std::printf ("%-22s %5d baselines  nomove %.2f  oracle %.2f (%d/%d full)  random %.2f\n", group.toRawUTF8(), b.n,
                         b.nomove / b.n, b.oracleN > 0 ? b.oracle / b.oracleN : 0.0, b.oracleFull, b.oracleN, b.random / b.n);

    std::printf ("\n%d runs, %d failed, ~$%.3f at list price, written to %s\n", totalRuns, totalFailed, totalCost,
                 context.out.getFullPathName().toRawUTF8());

    return totalFailed > 0 && totalFailed == totalRuns ? 1 : 0;
}
