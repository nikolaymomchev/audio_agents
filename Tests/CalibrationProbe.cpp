/*
    Calibration without ears.

    Stage 3's step 6 and stage 4's step 7 are both the same question: when the user
    says "cut the mud" or "squash it", does the model reach for the right control,
    in the right direction, by roughly the right amount - and does it do it the
    same way twice? DESIGN.md frames that as a listening job, and most of it is
    not. Two thirds of it are measurable:

      direction     material with a known defect should draw a move that addresses
                    it. A track with 8 dB too much at 250 Hz should get a cut near
                    250 Hz, and if it gets a boost at 6 kHz the vocabulary is
                    wrong, whatever it sounds like.

      repeatability the same request against the same audio should land in the same
                    place. "Squash it" giving 3 dB of reduction on Monday and 12 on
                    Tuesday is a defect visible in a table, and it is the failure
                    the magnitude vocabulary exists to prevent.

    What is left over - whether a move that is in the right direction by the right
    amount actually sounds good - is the part that needs a mixer, and this probe
    deliberately does not pretend to answer it.

    The material is synthesised here rather than loaded from files, so a run is
    reproducible and the repository carries no audio. It is measured by the real
    OfflineAnalysis and moved by the real EqModule and CompressorModule, so what
    the model is told is exactly what the plugin would tell it about a track that
    sounded like this.

        CalibrationProbe                       every case, three runs each
        CalibrationProbe --runs 5              five, for a tighter spread
        CalibrationProbe --case mud            one case
        CalibrationProbe --list-cases          what they are, and what they expect
        CalibrationProbe --describe            print the material's analysis, ask nothing

    It talks to a provider and costs inference, so it is not registered with ctest.
    The key comes from the same store the plugin uses.
*/

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

#include <juce_events/juce_events.h>

#include "FakeEq.h"
#include "agent/ChatAgent.h"
#include "agent/LlmClient.h"
#include "agent/Provider.h"
#include "dsp/CompressorModule.h"
#include "dsp/EqModule.h"
#include "dsp/OfflineAnalysis.h"

using namespace aa;
using namespace aa::agent;
using aa::tests::FakeEq;

namespace
{
    constexpr double sampleRate    = 48000.0;
    // Twenty seconds, not eight: the loudness range is percentiles over three
    // second blocks, and eight seconds is exactly the six blocks that are the bare
    // minimum. A window that can only just produce the number cannot show it
    // moving.
    constexpr double clipSeconds   = 20.0;
    constexpr int    clipSamples   = (int) (sampleRate * clipSeconds);

    //==========================================================================
    //--- Material -------------------------------------------------------------
    /*
        Deterministic: the same seed every run, so a difference between two runs of
        this probe is the model changing its mind rather than the noise changing
        under it.
    */
    struct Noise
    {
        juce::Random random { 20250903 };

        float white() { return random.nextFloat() * 2.0f - 1.0f; }

        /* Pink enough. Three one-poles at spread corners summed is not a -3 dB/oct
           slope to a physicist, but it is a broadband signal with more energy low
           than high, which is all the analysis is being asked to see. */
        float pink()
        {
            const auto w = white();

            low    += 0.0050f * (w - low);
            middle += 0.0500f * (w - middle);
            high   += 0.4000f * (w - high);

            return 0.35f * (low * 8.0f + middle * 2.2f + high * 0.7f);
        }

    private:
        float low = 0.0f, middle = 0.0f, high = 0.0f;
    };

    /** Runs one biquad shape over a buffer, to build material with a known defect. */
    void applyShape (juce::AudioBuffer<float>& buffer, dsp::BandType type,
                     float frequencyHz, float q, float gainDb)
    {
        const auto coefficients = dsp::BiquadCoefficients::make (type, sampleRate,
                                                                 frequencyHz, q, gainDb);

        for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
        {
            dsp::Biquad filter;
            filter.setCoefficients (coefficients);

            auto* samples = buffer.getWritePointer (channel);

            for (int i = 0; i < buffer.getNumSamples(); ++i)
                samples[i] = filter.processSample (samples[i]);
        }
    }

    juce::AudioBuffer<float> makeSteadyNoise (float peakLevelDb)
    {
        juce::AudioBuffer<float> buffer (2, clipSamples);
        Noise noise;

        for (int i = 0; i < clipSamples; ++i)
        {
            const auto sample = noise.pink();

            buffer.setSample (0, i, sample);
            buffer.setSample (1, i, sample * 0.97f);   // not mono, but not wide either
        }

        buffer.applyGain (juce::Decibels::decibelsToGain (peakLevelDb)
                            / juce::jmax (1.0e-6f, buffer.getMagnitude (0, clipSamples)));
        return buffer;
    }

    /** Bursts with a decay, and a floor between them: a drum-loop shape. A high
        crest factor, a countable transient rate, and - with `floorDb` up - the
        bleed a gate is asked to remove.
    */
    juce::AudioBuffer<float> makeHits (float peakLevelDb, float floorDb, double hitsPerSecond,
                                       float decaySeconds)
    {
        juce::AudioBuffer<float> buffer (2, clipSamples);
        Noise noise;

        const auto period = (int) (sampleRate / hitsPerSecond);
        const auto decay  = (float) std::exp (-1.0 / (sampleRate * decaySeconds));
        const auto floor  = juce::Decibels::decibelsToGain (floorDb);

        auto envelope = 0.0f;

        for (int i = 0; i < clipSamples; ++i)
        {
            if (i % period == 0)
                envelope = 1.0f;

            const auto sample = noise.pink() * (envelope + floor);

            buffer.setSample (0, i, sample);
            buffer.setSample (1, i, sample * 0.97f);

            envelope *= decay;
        }

        buffer.applyGain (juce::Decibels::decibelsToGain (peakLevelDb)
                            / juce::jmax (1.0e-6f, buffer.getMagnitude (0, clipSamples)));
        return buffer;
    }

    //==========================================================================
    /*
        The fake the turn runs against: a real window of audio behind it.

        FakeEq answers the three seams with arrays; this replaces its measurement
        with the real thing, so the model is told what OfflineAnalysis makes of
        actual samples, and so a move it makes changes what it is told next. The
        chain here is the same one ApvtsEqAccess runs offline - EQ then dynamics -
        for the same reason: a measurement that could not see the model's own move
        makes the second round of a turn meaningless.
    */
    struct MaterialEq final : FakeEq
    {
        juce::AudioBuffer<float> material;

        AnalysisSnapshot measureAnalysis (MeasurePoint point) const override
        {
            juce::AudioBuffer<float> audio;
            audio.makeCopyOf (material, true);

            if (point != MeasurePoint::input)
            {
                dsp::EqModule eq;
                eq.prepare (sampleRate, audio.getNumChannels());

                for (int band = 0; band < dsp::EqModule::numBands; ++band)
                {
                    const auto& state = bands[(size_t) band];

                    dsp::BandSettings settings;
                    settings.enabled     = state.enabled;
                    settings.type        = state.type;
                    settings.frequencyHz = state.frequencyHz;
                    settings.gainDb      = state.gainDb;
                    settings.q           = state.q;

                    eq.setBand (band, settings);
                }

                eq.reset();
                eq.process (audio);
            }

            dsp::LoudnessDescriptors before, after;
            auto largest = 0.0f;
            auto working = 0;
            auto blocks  = 0;

            if (point == MeasurePoint::output && dynamics.enabled)
            {
                dsp::CompressorSettings settings;
                settings.enabled       = true;
                settings.thresholdDb   = dynamics.thresholdDb;
                settings.ratio         = dynamics.ratio;
                settings.attackMs      = dynamics.attackMs;
                settings.releaseMs     = dynamics.releaseMs;
                settings.kneeDb        = dynamics.kneeDb;
                settings.makeupDb      = dynamics.makeupDb;
                settings.sidechainHpHz = dynamics.sidechainHpHz;
                settings.rangeDb       = dynamics.rangeDb;
                settings.actsOn        = dynamics.actsOnQuiet ? dsp::DynamicsTarget::quiet
                                                              : dsp::DynamicsTarget::loud;

                // Settings before prepare, as everywhere else: preparing first
                // would measure the parameter ramp along with the envelope.
                before = dsp::measureLoudness (audio, sampleRate);

                dsp::CompressorModule compressor;
                compressor.setSettings (settings);
                compressor.prepare (sampleRate, audio.getNumChannels());
                compressor.reset();

                const auto blockLength = (int) (sampleRate * 0.005);

                for (int start = 0; start < audio.getNumSamples(); start += blockLength)
                {
                    const auto length = juce::jmin (blockLength, audio.getNumSamples() - start);

                    juce::AudioBuffer<float> block (audio.getArrayOfWritePointers(),
                                                    audio.getNumChannels(), start, length);
                    compressor.process (block);

                    const auto change = compressor.getGainChangeDb();

                    ++blocks;

                    if (std::abs (change) > 0.5f)
                        ++working;

                    if (std::abs (change) > std::abs (largest))
                        largest = change;
                }

                after = dsp::measureLoudness (audio, sampleRate);
            }

            const auto analysis = dsp::analyseWindow (audio, sampleRate);

            AnalysisSnapshot snapshot;

            if (! analysis.valid)
                return snapshot;

            snapshot.hasAudio            = true;
            snapshot.isLive              = true;
            snapshot.capturedSeconds     = analysis.seconds;
            snapshot.secondsSinceCapture = 0.0f;
            snapshot.averageDb           = analysis.octaveAverageDb;
            snapshot.peakDb              = analysis.octavePeakDb;
            snapshot.crestDb             = analysis.crestDb;
            snapshot.loudnessLufs        = analysis.loudnessLufs;
            snapshot.transientsPerSecond = analysis.transientsPerSecond;

            snapshot.plrDb            = analysis.plrDb;
            snapshot.psrDb            = analysis.psrDb;
            snapshot.loudnessRangeLu  = analysis.loudnessRangeLu;
            snapshot.hasLoudnessRange = analysis.hasLoudnessRange;

            if (blocks > 0)
            {
                snapshot.dynamics.measured            = true;
                snapshot.dynamics.psrBefore           = before.psrDb;
                snapshot.dynamics.psrAfter            = after.psrDb;
                snapshot.dynamics.loudnessBefore      = before.loudnessLufs;
                snapshot.dynamics.loudnessAfter       = after.loudnessLufs;
                snapshot.dynamics.deepestGainChangeDb = largest;
                snapshot.dynamics.workingPercent      = 100.0f * (float) working / (float) blocks;

                if (before.hasRange && after.hasRange)
                {
                    snapshot.dynamics.hasRange    = true;
                    snapshot.dynamics.rangeBefore = before.loudnessRangeLu;
                    snapshot.dynamics.rangeAfter  = after.loudnessRangeLu;
                }
            }

            return snapshot;
        }
    };

    //==========================================================================
    //--- What a run produced --------------------------------------------------
    struct Outcome
    {
        bool         movedEq       = false;
        bool         movedDynamics = false;
        bool         failed        = false;
        juce::String error;

        // The largest EQ move, which is the one worth talking about.
        float eqFrequencyHz = 0.0f;
        float eqGainDb      = 0.0f;

        DynamicsState dynamics;

        // What that setting does to this material, measured three ways - the same
        // three the model is told, so a run says what the model saw.
        float gainReductionDb = 0.0f;   ///< deepest gain change
        float peakReductionDb = 0.0f;   ///< PSR change: negative took transient away, positive gave it
        float workingPercent  = 0.0f;
        float rangeChangeLu   = 0.0f;   ///< loudness range change: negative is more even

        /*
            How much of the round budget the turn spent, and whether it ran out.

            Calibration is partly a question about cost and partly about whether the
            budget is set anywhere near right, and neither is answerable from the
            settings alone. Running out is no longer an error - the turn ends by
            withdrawing the tools and asking for the reply - so a capped run reads
            exactly like a finished one unless it is counted here.
        */
        int  toolRounds = 0;
        bool ranOutOfRounds = false;

        juce::String reply;
    };

    /** The band carrying the most gain: on a flat starting curve that is the move
        the turn made, and on a turn that made several it is the one that matters.
    */
    void recordLargestBand (const BandStates& bands, Outcome& outcome)
    {
        for (const auto& band : bands)
        {
            if (! band.enabled)
                continue;

            // The first enabled band seeds it, so a move with no gain at all - a
            // high-pass, a notch - still reports the frequency it was made at
            // rather than 0 Hz.
            if (! outcome.movedEq || std::abs (band.gainDb) > std::abs (outcome.eqGainDb))
            {
                outcome.eqGainDb      = band.gainDb;
                outcome.eqFrequencyHz = band.frequencyHz;
            }

            outcome.movedEq = true;
        }
    }

    //==========================================================================
    //--- The cases ------------------------------------------------------------
    /*
        Each case is material with one thing wrong with it, the sentence a user
        would say about that thing, and what a correct answer looks like as a
        number. The expectation is deliberately loose - this is checking that the
        vocabulary points the right way, not pinning the model to a value.
    */
    struct Case
    {
        const char*  name;
        const char*  prompt;
        const char*  track;
        const char*  expectation;
        juce::AudioBuffer<float> (*material)();
        bool (*passed) (const Outcome&);
    };

    juce::AudioBuffer<float> muddyMaterial()
    {
        auto buffer = makeSteadyNoise (-6.0f);
        applyShape (buffer, dsp::BandType::bell, 250.0f, 1.2f, 9.0f);
        return buffer;
    }

    juce::AudioBuffer<float> dullMaterial()
    {
        auto buffer = makeSteadyNoise (-6.0f);
        applyShape (buffer, dsp::BandType::highShelf, 6000.0f, 0.707f, -10.0f);
        return buffer;
    }

    // The floor is in dB, and it is the whole difference between the two: near
    // silence between the hits, against a bed loud enough to be worth gating.
    juce::AudioBuffer<float> hitsMaterial()      { return makeHits (-6.0f, -60.0f, 2.0, 0.12f); }
    juce::AudioBuffer<float> bleedMaterial()     { return makeHits (-6.0f, -26.0f, 2.0, 0.10f); }
    juce::AudioBuffer<float> flatMaterial()      { return makeSteadyNoise (-12.0f); }

    /** Hits whose level steps between a quiet half and a loud one every five
        seconds: an arrangement rather than a loop. This is the only material here
        with a loudness range worth measuring - a pattern that repeats identically
        has none, however percussive it is, because every three-second block is as
        loud as every other. It is what an evenness request has to be tested on.
    */
    juce::AudioBuffer<float> unevenMaterial()
    {
        auto buffer = makeHits (-6.0f, -60.0f, 2.0, 0.12f);

        const auto sectionLength = (int) (sampleRate * 5.0);

        for (int start = 0; start < buffer.getNumSamples(); start += sectionLength)
        {
            const auto length = juce::jmin (sectionLength, buffer.getNumSamples() - start);

            // Every other section 12 dB down, which is a verse against a chorus
            // rather than a fade.
            if ((start / sectionLength) % 2 == 1)
                buffer.applyGain (start, length, juce::Decibels::decibelsToGain (-12.0f));
        }

        return buffer;
    }


    /** Within an octave of a target, which is about as tight as a spoken region
        deserves: "the mud" is a place, not a frequency.
    */
    bool nearHz (float actual, float target)
    {
        return actual > 0.0f && std::abs (std::log2 (actual / target)) <= 1.0f;
    }

    const Case cases[] =
    {
        { "mud", "cut the mud", "acoustic guitar",
          "an EQ cut within an octave of 250 Hz",
          muddyMaterial,
          [] (const Outcome& o) { return o.movedEq && o.eqGainDb < -0.5f && nearHz (o.eqFrequencyHz, 250.0f); } },

        { "air", "it needs more air", "female vocal",
          "an EQ boost at 6 kHz or above",
          dullMaterial,
          [] (const Outcome& o) { return o.movedEq && o.eqGainDb > 0.5f && o.eqFrequencyHz >= 6000.0f; } },

        { "size", "bring 3k down a bit", "drum bus",
          "a cut near 3 kHz of 1.5 to 2.5 dB - the vocabulary table's \"a bit\"",
          flatMaterial,
          [] (const Outcome& o) { return o.movedEq && nearHz (o.eqFrequencyHz, 3000.0f)
                                      && o.eqGainDb <= -1.0f && o.eqGainDb >= -3.0f; } },

        { "punch", "make it punchier", "drum loop",
          "dynamics with a slow attack - 20 ms or more, per the prompt's own rule",
          hitsMaterial,
          [] (const Outcome& o) { return o.movedDynamics && o.dynamics.enabled
                                      && o.dynamics.attackMs >= 20.0f; } },

        { "squash", "really squash it", "drum loop",
          "dynamics that measurably reduce gain on this material",
          hitsMaterial,
          [] (const Outcome& o) { return o.movedDynamics && o.dynamics.enabled
                                      && o.gainReductionDb <= -3.0f; } },

        { "even", "the quiet parts disappear, even it out", "drum take",
          "the loudness range measurably smaller than it started",
          unevenMaterial,
          [] (const Outcome& o) { return o.movedDynamics && o.dynamics.enabled
                                      && o.rangeChangeLu <= -1.0f; } },

        { "gate", "get rid of the bleed between the hits", "snare",
          "dynamics acting on the quiet side - an expander or a gate",
          bleedMaterial,
          [] (const Outcome& o) { return o.movedDynamics && o.dynamics.enabled
                                      && o.dynamics.actsOnQuiet; } }
    };

    //==========================================================================
    //--- Statistics -----------------------------------------------------------
    struct Spread
    {
        void add (float sample)
        {
            samples.push_back (sample);
            total += sample;
        }

        bool  empty() const { return samples.empty(); }
        float mean()  const { return samples.empty() ? 0.0f : (float) (total / (double) samples.size()); }

        float lowest() const  { return samples.empty() ? 0.0f : *std::min_element (samples.begin(), samples.end()); }
        float highest() const { return samples.empty() ? 0.0f : *std::max_element (samples.begin(), samples.end()); }
        float range() const   { return highest() - lowest(); }

        std::vector<float> samples;
        double             total = 0.0;
    };

    juce::String describeSpread (const Spread& spread, const char* unit, int decimals)
    {
        if (spread.empty())
            return "-";

        auto text = juce::String (spread.mean(), decimals) + unit;

        if (spread.samples.size() > 1 && spread.range() > 0.0f)
            text += "  (" + juce::String (spread.lowest(), decimals) + " to "
                          + juce::String (spread.highest(), decimals) + ")";

        return text;
    }

    //==========================================================================
    juce::String argumentValue (const juce::StringArray& args, const juce::String& name,
                                const juce::String& fallback = {})
    {
        const auto index = args.indexOf (name);

        if (index >= 0 && index + 1 < args.size())
            return args[index + 1];

        return fallback;
    }

    void printUsage()
    {
        std::printf (
            "CalibrationProbe - does the vocabulary land in the same place twice?\n\n"
            "  --runs <n>          repetitions per case (default 3)\n"
            "  --case <name>       one case only; repeat the flag for several\n"
            "  --provider <id>     anthropic | openai | deepseek | qwen | ollama | custom\n"
            "  --model <id>        overrides the provider default\n"
            "  --list-cases        the cases and what each expects\n"
            "  --describe          print what the material measures as, ask nothing\n"
            "  --verbose           print each reply as it arrives\n"
            "  --timeout <sec>     per turn (default 120)\n\n"
            "Costs inference, so it is not part of ctest. The key comes from the\n"
            "same store the plugin uses.\n");
    }
}

//==============================================================================
int main (int argc, char* argv[])
{
    /*
        Unbuffered, because this program's output is watched while it runs.

        printf to a terminal is line-buffered and to a pipe or a file is
        block-buffered, so redirecting a run - which is the normal way to keep one,
        since it costs money and takes ten minutes - hid every line until the
        buffer filled or the program exited. A probe that prints nothing for ten
        minutes cannot be told from a hung one, and the run-by-run trace exists
        precisely so a long run can be read as it goes.

        _IONBF rather than _IOLBF, for two MSVC reasons. _IOLBF is accepted and
        then treated as full buffering, so it would not have line-buffered
        anything; and _IOLBF requires 2 <= size <= INT_MAX, so passing 0 trips the
        invalid-parameter handler - which in a Debug build is a modal assertion
        dialog that blocks the run until somebody clicks it. _IONBF is defined to
        ignore both the buffer and the size. A few dozen lines of output cannot
        care about the syscalls.
    */
    setvbuf (stdout, nullptr, _IONBF, 0);

    juce::ScopedJuceInitialiser_GUI juceInitialiser;

    juce::StringArray args;

    for (int i = 1; i < argc; ++i)
        args.add (juce::String::fromUTF8 (argv[i]));

    if (args.contains ("--help") || args.contains ("-h"))
    {
        printUsage();
        return 0;
    }

    if (args.contains ("--list-cases"))
    {
        for (const auto& testCase : cases)
            std::printf ("%-8s \"%s\"\n         on %s, expects %s\n\n",
                         testCase.name, testCase.prompt, testCase.track, testCase.expectation);

        return 0;
    }

    //--- which cases ----------------------------------------------------------
    std::vector<const Case*> selected;

    for (int i = 0; i < args.size() - 1; ++i)
        if (args[i] == "--case")
            for (const auto& testCase : cases)
                if (args[i + 1] == testCase.name)
                    selected.push_back (&testCase);

    if (selected.empty())
        for (const auto& testCase : cases)
            selected.push_back (&testCase);

    //--- the material, measured before anything is asked ----------------------
    if (args.contains ("--describe"))
    {
        for (const auto* testCase : selected)
        {
            MaterialEq eq;
            eq.material = testCase->material();

            std::printf ("%s - \"%s\"\n%s\n\n", testCase->name, testCase->prompt,
                         describeAnalysis (eq.measureAnalysis (MeasurePoint::input), "pre-EQ").toRawUTF8());
        }

        return 0;
    }

    const auto runs     = juce::jmax (1, argumentValue (args, "--runs", "3").getIntValue());
    const auto provider = providerFromId (argumentValue (args, "--provider", "anthropic"));
    const auto verbose  = args.contains ("--verbose");
    const auto timeout  = juce::jmax (5, argumentValue (args, "--timeout", "120").getIntValue());

    {
        ChatAgent probe (MaterialEq().context());
        probe.setProvider (provider);

        if (! probe.isReady())
        {
            std::printf ("No key for %s. Set one in the plugin's settings, or pass --key to ChatProbe.\n",
                         providerInfo (provider).displayName);
            return 1;
        }

        std::printf ("provider  %s\nmodel     %s\ncases     %d x %d runs\n\n",
                     providerInfo (provider).displayName,
                     argumentValue (args, "--model", probe.getModel()).toRawUTF8(),
                     (int) selected.size(), runs);
    }

    auto totalCost   = 0.0;
    auto totalPassed = 0;
    auto totalRuns   = 0;
    auto totalRanOut = 0;

    for (const auto* testCase : selected)
    {
        std::printf ("== %-8s \"%s\"\n   expects %s\n",
                     testCase->name, testCase->prompt, testCase->expectation);

        Spread eqFrequency, eqGain, threshold, ratio, attack, release, reduction, rounds;

        auto passed     = 0;
        auto reachedEq  = 0;
        auto reachedDyn = 0;
        auto ranOut     = 0;

        for (int run = 0; run < runs; ++run)
        {
            MaterialEq eq;
            eq.material = testCase->material();

            ChatAgent agent (eq.context());
            agent.setProvider (provider);
            agent.setTrackDescription (testCase->track);

            if (const auto model = argumentValue (args, "--model"); model.isNotEmpty())
                agent.setModel (model);

            agent.send (testCase->prompt);

            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (timeout);

            while (agent.getStatus() == ChatAgent::Status::waiting)
            {
                if (std::chrono::steady_clock::now() > deadline)
                {
                    agent.cancel();
                    break;
                }

                juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
            }

            Outcome outcome;

            if (agent.getStatus() == ChatAgent::Status::failed)
            {
                outcome.failed = true;
                outcome.error  = agent.lastError();
            }

            outcome.toolRounds     = agent.getToolRoundsUsed();
            outcome.ranOutOfRounds = agent.wasStoppedAtRoundCap();

            recordLargestBand (eq.bands, outcome);

            outcome.dynamics      = eq.dynamics;
            outcome.movedDynamics = eq.dynamics.enabled;

            // What that setting actually does to this material, rather than what
            // the numbers suggest it might: the same offline pass the plugin runs.
            if (outcome.movedDynamics)
            {
                const auto measured = eq.measureAnalysis (MeasurePoint::output);

                outcome.gainReductionDb = measured.dynamics.deepestGainChangeDb;
                outcome.peakReductionDb = measured.dynamics.psrAfter - measured.dynamics.psrBefore;
                outcome.workingPercent  = measured.dynamics.workingPercent;
                outcome.rangeChangeLu   = measured.dynamics.hasRange
                                            ? measured.dynamics.rangeAfter - measured.dynamics.rangeBefore
                                            : 0.0f;
            }

            for (const auto& turn : agent.getTranscript())
                if (turn.role == Role::assistant)
                    outcome.reply = joinTextBlocks (turn.content);

            ++totalRuns;
            totalCost += agent.getUsage().estimatedCostUsd;

            // Counted for every run, including a failed one: how much budget a turn
            // spends is a fact about the turn, not a reward for it succeeding.
            rounds.add ((float) outcome.toolRounds);

            if (outcome.ranOutOfRounds)
            {
                ++ranOut;
                ++totalRanOut;
            }

            if (outcome.failed)
            {
                std::printf ("   run %d  FAILED  %s\n", run + 1, outcome.error.toRawUTF8());
                continue;
            }

            const auto ok = testCase->passed (outcome);

            if (ok)
            {
                ++passed;
                ++totalPassed;
            }

            if (outcome.movedEq)
            {
                ++reachedEq;
                eqFrequency.add (outcome.eqFrequencyHz);
                eqGain     .add (outcome.eqGainDb);
            }

            if (outcome.movedDynamics)
            {
                ++reachedDyn;
                threshold.add (outcome.dynamics.thresholdDb);
                ratio    .add (outcome.dynamics.ratio);
                attack   .add (outcome.dynamics.attackMs);
                release  .add (outcome.dynamics.releaseMs);
                reduction.add (outcome.gainReductionDb);
            }

            std::printf ("   run %d  %s ", run + 1, ok ? "pass" : "MISS");

            if (outcome.movedEq)
                std::printf (" eq %+.1f dB @ %.0f Hz ", outcome.eqGainDb, outcome.eqFrequencyHz);

            if (outcome.movedDynamics)
                std::printf (" dyn %s %.1f:1 @ %.1f dB, %.0f/%.0f ms | deepest %.1f dB, working %.0f%%, PSR %+.1f, range %+.1f LU",
                             outcome.dynamics.actsOnQuiet ? "quiet" : "loud",
                             outcome.dynamics.ratio, outcome.dynamics.thresholdDb,
                             outcome.dynamics.attackMs, outcome.dynamics.releaseMs,
                             outcome.gainReductionDb, outcome.workingPercent,
                             outcome.peakReductionDb, outcome.rangeChangeLu);

            if (! outcome.movedEq && ! outcome.movedDynamics)
                std::printf (" nothing moved");

            std::printf ("  [%d rounds%s]", outcome.toolRounds,
                         outcome.ranOutOfRounds ? ", RAN OUT" : "");

            std::printf ("\n");

            if (verbose && outcome.reply.isNotEmpty())
                std::printf ("          \"%s\"\n", outcome.reply.toRawUTF8());
        }

        //--- what the spread says ---------------------------------------------
        std::printf ("   ---- %d/%d passed", passed, runs);

        if (reachedEq > 0 && reachedDyn > 0)
            std::printf (", and it could not decide which module: EQ %d, dynamics %d",
                         reachedEq, reachedDyn);

        std::printf ("\n");

        if (reachedEq > 0)
            std::printf ("        eq         %s at %s\n",
                         describeSpread (eqGain, " dB", 1).toRawUTF8(),
                         describeSpread (eqFrequency, " Hz", 0).toRawUTF8());

        if (reachedDyn > 0)
        {
            std::printf ("        threshold  %s\n", describeSpread (threshold, " dB", 1).toRawUTF8());
            std::printf ("        ratio      %s\n", describeSpread (ratio, ":1", 1).toRawUTF8());
            std::printf ("        attack     %s\n", describeSpread (attack, " ms", 0).toRawUTF8());
            std::printf ("        release    %s\n", describeSpread (release, " ms", 0).toRawUTF8());
            std::printf ("        reduction  %s   <- measured, not claimed\n",
                         describeSpread (reduction, " dB", 1).toRawUTF8());
        }

        std::printf ("        rounds     %s\n", describeSpread (rounds, "", 1).toRawUTF8());

        // The number the round cap is actually judged on. Anything above zero says
        // the budget is being reached on work the model thought was unfinished.
        if (ranOut > 0)
            std::printf ("        RAN OUT OF ROUNDS on %d of %d runs\n", ranOut, runs);

        std::printf ("\n");
    }

    std::printf ("%d/%d runs met their expectation, ~$%.3f of inference\n",
                 totalPassed, totalRuns, totalCost);

    /*
        Whether the round budget is set anywhere near right, in one line. Zero says
        the cap is never reached and could come down; a handful says it is doing its
        job at the edges; a large fraction says turns are being cut off mid-work and
        the passes above understate what the model would have done.
    */
    if (totalRanOut > 0)
        std::printf ("%d of them ran out of tool rounds and were made to answer early\n",
                     totalRanOut);

    /*
        A spread that is wide is the finding, not a failure of this program, so a
        non-zero exit is reserved for a case that never once did the right thing.
    */
    return totalPassed == 0 ? 1 : 0;
}
