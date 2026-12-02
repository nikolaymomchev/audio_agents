/*
    Checks that the analyser's numbers mean what they claim to.

    This matters more than it looks. In stage 3 these band levels get written
    into the agent's prompt as statements about the audio — "8 kHz is sitting
    9 dB below your 4 kHz". If the scaling is wrong, the agent reasons
    confidently from false measurements and there is nothing downstream to
    catch it.
*/

#include "Checks.h"
#include "dsp/CaptureBuffer.h"
#include "dsp/OfflineAnalysis.h"
#include "dsp/SpectrumAnalyser.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>

using namespace aa::dsp;

namespace
{
    constexpr double pi         = 3.14159265358979323846;
    constexpr double sampleRate = 48000.0;
    constexpr int    blockSize  = 512;

    /** Level of the band that actually contains a frequency.

        Not getLevelDbAt(), which interpolates between band centres: for a pure
        tone the neighbouring bands sit at the floor, so interpolation reads far
        below the real level. That smoothing is wanted for drawing and wrong for
        measurement.
    */
    float bandLevelAt (const SpectrumAnalyser& analyser, float frequency)
    {
        int   nearest  = 0;
        float bestError = 1.0e9f;

        for (int band = 0; band < SpectrumAnalyser::numBands; ++band)
        {
            const auto error = std::abs (std::log2 (SpectrumAnalyser::getBandCentreHz (band) / frequency));

            if (error < bestError)
            {
                bestError = error;
                nearest   = band;
            }
        }

        return analyser.getBandLevelsDb()[static_cast<size_t> (nearest)];
    }

    //--- Buffer builders, for the offline pass ------------------------------
    juce::AudioBuffer<float> makeSineAt (double rate, double frequency, double amplitude, double seconds)
    {
        juce::AudioBuffer<float> buffer (2, static_cast<int> (seconds * rate));

        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const auto value = static_cast<float> (amplitude
                                 * std::sin (2.0 * pi * frequency * i / rate));

            buffer.setSample (0, i, value);
            buffer.setSample (1, i, value);
        }

        return buffer;
    }

    juce::AudioBuffer<float> makeSine (double frequency, double amplitude, double seconds)
    {
        return makeSineAt (sampleRate, frequency, amplitude, seconds);
    }

    /** A hit every interval: a short decaying burst, which is what a drum looks
        like to an envelope follower.
    */
    juce::AudioBuffer<float> makeClicks (double hitsPerSecond, double seconds)
    {
        juce::AudioBuffer<float> buffer (2, static_cast<int> (seconds * sampleRate));

        const auto period = static_cast<int> (sampleRate / hitsPerSecond);

        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const auto sinceHit = static_cast<double> (i % period) / sampleRate;
            const auto envelope = std::exp (-sinceHit / 0.010);
            const auto value    = static_cast<float> (0.7 * envelope
                                    * std::sin (2.0 * pi * 200.0 * i / sampleRate));

            buffer.setSample (0, i, value);
            buffer.setSample (1, i, value);
        }

        return buffer;
    }

    /** A tone that steps between a loud half and a quiet one every `sectionSeconds`.

        The only material here with a loudness range worth measuring. A signal that
        repeats identically has none however percussive it is, because every
        three-second block is as loud as every other - which is exactly the thing
        LRA is for and crest factor cannot see.
    */
    juce::AudioBuffer<float> makeSteppedTone (double seconds, double sectionSeconds, float stepDb)
    {
        auto buffer = makeSine (1000.0, 0.5, seconds);

        const auto sectionLength = static_cast<int> (sectionSeconds * sampleRate);

        for (int start = 0; start < buffer.getNumSamples(); start += sectionLength)
            if ((start / sectionLength) % 2 == 1)
                buffer.applyGain (start, juce::jmin (sectionLength, buffer.getNumSamples() - start),
                                  juce::Decibels::decibelsToGain (-stepDb));

        return buffer;
    }

    /** The display band whose centre is closest to a frequency. */
    int nearestBand (float frequency)
    {
        int   nearest   = 0;
        float bestError = 1.0e9f;

        for (int band = 0; band < SpectrumAnalyser::numBands; ++band)
        {
            const auto error = std::abs (std::log2 (SpectrumAnalyser::getBandCentreHz (band) / frequency));

            if (error < bestError)
            {
                bestError = error;
                nearest   = band;
            }
        }

        return nearest;
    }

    /** Feed a steady sine and let the smoothing settle. */
    void feedSine (SpectrumAnalyser& analyser, double frequency, double amplitude, double seconds)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);

        const auto totalBlocks = static_cast<int> (seconds * sampleRate / blockSize);
        long long  sampleIndex = 0;

        for (int block = 0; block < totalBlocks; ++block)
        {
            for (int i = 0; i < blockSize; ++i)
            {
                const auto value = static_cast<float> (amplitude
                                     * std::sin (2.0 * pi * frequency * sampleIndex / sampleRate));

                buffer.setSample (0, i, value);
                buffer.setSample (1, i, value);

                ++sampleIndex;
            }

            analyser.pushBuffer (buffer);
            analyser.update();
        }
    }

    /** A hit every interval: a short decaying burst, which is what a drum looks
        like to an envelope follower.
    */
    void feedClicks (SpectrumAnalyser& analyser, double hitsPerSecond, double seconds)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);

        const auto totalBlocks = static_cast<int> (seconds * sampleRate / blockSize);
        const auto period      = static_cast<long long> (sampleRate / hitsPerSecond);

        long long sampleIndex = 0;

        for (int block = 0; block < totalBlocks; ++block)
        {
            for (int i = 0; i < blockSize; ++i)
            {
                const auto sinceHit = static_cast<double> (sampleIndex % period) / sampleRate;
                const auto envelope = std::exp (-sinceHit / 0.010);
                const auto value    = static_cast<float> (0.7 * envelope
                                        * std::sin (2.0 * pi * 200.0 * sampleIndex / sampleRate));

                buffer.setSample (0, i, value);
                buffer.setSample (1, i, value);

                ++sampleIndex;
            }

            analyser.pushBuffer (buffer);
            analyser.update();
        }
    }

    void feedSilence (SpectrumAnalyser& analyser, double seconds)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        buffer.clear();

        const auto totalBlocks = static_cast<int> (seconds * sampleRate / blockSize);

        for (int block = 0; block < totalBlocks; ++block)
        {
            analyser.pushBuffer (buffer);
            analyser.update();
        }
    }
}

//==============================================================================
int main()
{
    std::printf ("Spectrum analyser checks @ %.0f Hz\n", sampleRate);
    // --- The capture buffer -------------------------------------------------
    {
        /*
            The ring is the reason the plugin can be asked about a part that has
            stopped. Its failure modes are quiet ones - a window that is actually
            two takes spliced together, or ten seconds of the silence a stopped
            transport keeps delivering - so they are worth pinning down.
        */
        CaptureBuffer capture;
        capture.prepare (sampleRate, 1.0);

        juce::AudioBuffer<float> block (2, 4800);   // 100 ms
        juce::AudioBuffer<float> out;

        auto fillWith = [&block] (float value)
        {
            for (int channel = 0; channel < block.getNumChannels(); ++channel)
                juce::FloatVectorOperations::fill (block.getWritePointer (channel),
                                                   value, block.getNumSamples());
        };

        fillWith (0.5f);
        capture.write (block);

        checkEqual (capture.read (out), 0, "nothing is captured while the transport is stopped");

        capture.setCapturing (true);

        for (int i = 0; i < 5; ++i)
            capture.write (block);

        checkEqual (capture.read (out), 24000, "half a second of playback is half a second of audio");
        checkClose (out.getSample (0, 0), 0.5, 0.001, "and it is the audio that was played");

        // Overrun: the ring holds one second, so the oldest half goes.
        fillWith (0.25f);

        for (int i = 0; i < 10; ++i)
            capture.write (block);

        checkEqual (capture.read (out), 48000, "the window never grows past its length");
        checkClose (out.getSample (0, 0), 0.25, 0.001, "and holds the most recent audio, oldest first");

        // A stop and a restart is two different takes, not one longer one.
        capture.setCapturing (false);
        fillWith (0.75f);
        capture.write (block);

        checkEqual (capture.read (out), 48000, "a stopped transport cannot overwrite the take");

        capture.setCapturing (true);
        capture.write (block);

        checkEqual (capture.read (out), 4800, "starting again drops what came before the gap");
        checkClose (out.getSample (0, 0), 0.75, 0.001, "leaving only the new take");
    }

    // --- Reading while the audio thread writes ------------------------------
    {
        /*
            The bug this exists to catch: a reader that asks for the whole ring can
            never win, because the oldest sample it copies is the next one the
            writer overwrites. Single-threaded tests all passed while the plugin
            reported "nothing captured" on every machine with audio playing.
        */
        CaptureBuffer capture;
        capture.prepare (sampleRate, 1.0);
        capture.setCapturing (true);

        std::atomic<bool> running { true };

        std::thread writer ([&capture, &running]
        {
            juce::AudioBuffer<float> block (2, 512);

            for (int channel = 0; channel < block.getNumChannels(); ++channel)
                juce::FloatVectorOperations::fill (block.getWritePointer (channel), 0.5f, block.getNumSamples());

            while (running.load())
            {
                capture.write (block);
                std::this_thread::sleep_for (std::chrono::microseconds (200));
            }
        });

        // Long enough to fill the ring and start lapping it.
        std::this_thread::sleep_for (std::chrono::milliseconds (200));

        juce::AudioBuffer<float> out;
        int reads = 0;

        for (int attempt = 0; attempt < 20; ++attempt)
            if (capture.read (out) > 0)
                ++reads;

        running.store (false);
        writer.join();

        checkEqual (reads, 20, "a full ring can still be read while the audio thread writes");
    }

    // --- The offline pass: what the agent is actually told ------------------
    {
        /*
            These numbers go into the prompt as sentences about the audio, so they
            have to be true in the same way the band levels are: a sine at a known
            level reads its level, and halving it drops the reading by the 6 dB it
            actually dropped by.

            Measured over a captured window rather than off a meter - which is the
            whole point, since the meter would have decayed to nothing by the time
            anyone finished typing a question about it.
        */
        const auto tone     = makeSine (1000.0, 0.5, 4.0);
        const auto analysis = analyseWindow (tone, sampleRate);

        check (analysis.valid, "a four second window is measurable");
        checkClose (analysis.seconds, 4.0, 0.05, "and knows how long it is");

        // Dual mono at 0.5 amplitude: -9.03 dBFS per channel, and BS.1770 sums the
        // channel powers, which is 3 dB more. K-weighting is near flat at 1 kHz.
        checkClose (analysis.loudnessLufs, -6.0, 0.8, "a 1 kHz sine reads its own level in LUFS");
        /*
            Zero, not the textbook 3 dB, and deliberately: the crest is measured
            off the same max-across-channels peak and the same unit-weight channel
            sum as PLR and PSR, so that the three are on one scale. BS.1770's
            channel sum adds 3 dB to the level of a correlated pair while the peak
            stays put, which is exactly the 3 dB the textbook figure does not
            include. The number is for comparing material, not for checking
            against published values - PSR is the one carrying thresholds.
        */
        checkClose (analysis.crestDb, 0.0, 0.4, "a sine's crest sits at the channel-summed zero");
        checkClose (analysis.crestDb, analysis.plrDb, 1.0,
                    "and crest and PLR agree on a signal K-weighting barely touches");
        check (analysis.transientsPerSecond < 0.5, "a steady tone has no transients");

        const auto quieter = analyseWindow (makeSine (1000.0, 0.25, 4.0), sampleRate);

        checkClose (analysis.loudnessLufs - quieter.loudnessLufs, 6.02, 0.3,
                    "halving the amplitude drops the loudness by 6 dB");

        // The band pair: a steady tone's average and peak are the same thing.
        const auto band = nearestBand (1000.0f);

        checkClose (analysis.peakDb[band] - analysis.averageDb[band], 0.0, 1.0,
                    "a steady tone's peak and average agree");
    }

    // --- PLR, PSR and loudness range ---------------------------------------
    {
        /*
            These three are what the agent is told about dynamics, and what the
            dynamics telemetry compares before against after. They decide whether
            the model reads a compression move as having worked, so a wrong one is
            not a wrong number on a screen - it is the model concluding the
            opposite of what happened and moving again in the wrong direction.

            Every assertion here is against a signal whose answer is known from
            arithmetic rather than from a previous run of this code.
        */
        const auto tone = measureLoudness (makeSine (1000.0, 0.5, 20.0), sampleRate);

        check (tone.valid, "a twenty second window is measurable");

        /*
            Zero for a sine. BS.1770 sums the two channel powers and adds 3 dB to
            the loudness while the sample peak stays where it is, so a correlated
            pair reads 3 dB below the textbook crest. That is the standard's own
            arithmetic and every PSR meter behaves this way; it is asserted rather
            than corrected so that nobody later "fixes" it into disagreeing with
            them.
        */
        checkClose (tone.plrDb, 0.0, 0.6, "a dual-mono sine's PLR sits at zero, not at its textbook crest");
        checkClose (tone.psrDb, tone.plrDb, 0.6, "and a signal that never changes reads the same short-term");

        check (tone.hasRange, "twenty seconds is enough blocks for a range");
        check (tone.loudnessRangeLu < 0.5f, "and a level that never moves has none");

        //--- the level-blind part ---------------------------------------------
        /*
            The descriptors describe shape, not level: turning the whole window
            down moves the loudness and must leave the other three alone. This is
            what lets a before-and-after pair mean anything, since makeup gain
            changes the level of every after.
        */
        auto quieter = makeSine (1000.0, 0.5, 20.0);
        quieter.applyGain (juce::Decibels::decibelsToGain (-6.0f));

        const auto quiet = measureLoudness (quieter, sampleRate);

        checkClose (quiet.loudnessLufs - tone.loudnessLufs, -6.02, 0.3,
                    "6 dB off the window is 6 dB off the loudness");
        checkClose (quiet.psrDb, tone.psrDb, 0.2, "but the PSR is unchanged - it is a shape, not a level");

        //--- what a compressor is actually asked to change ---------------------
        /*
            Twenty seconds stepping between a loud and a quiet half 12 dB apart.
            Sorted, the eighteen short-term blocks are six quiet, six spanning the
            step and six loud, so the 10th percentile lands in the quiet group and
            the 95th in the loud one: the range is the step.
        */
        const auto stepped = measureLoudness (makeSteppedTone (20.0, 5.0, 12.0f), sampleRate);

        check (stepped.hasRange, "a window that changes level has a range");
        checkClose (stepped.loudnessRangeLu, 12.0, 2.5,
                    "and it measures the step between the loud and quiet parts");

        //--- PSR separates a transient from a drone ---------------------------
        const auto clicks = measureLoudness (makeClicks (4.0, 20.0), sampleRate);

        check (clicks.psrDb > 10.0f, "hits with decays read a wide PSR");
        check (clicks.psrDb > stepped.psrDb + 6.0f,
               "far wider than a tone, which is the distinction the number exists to make");

        //--- a range is not reported unless it means something ------------------
        /*
            Percentiles over a handful of blocks describe the sample rather than
            the material, so below six blocks the range is withheld rather than
            guessed. A number the model cannot trust is worse than a gap: it would
            reason from it exactly as confidently.
        */
        const auto brief = measureLoudness (makeSine (1000.0, 0.5, 5.0), sampleRate);

        check (brief.valid, "five seconds still measures a loudness and a PSR");
        check (! brief.hasRange, "but three blocks is not a population, so no range is claimed");

        const auto tiny = measureLoudness (makeSine (1000.0, 0.5, 2.0), sampleRate);

        check (tiny.valid && tiny.psrDb == 0.0f && ! tiny.hasRange,
               "and under one short-term block there is no short-term anything");

        juce::AudioBuffer<float> silence (2, static_cast<int> (sampleRate * 5.0));
        silence.clear();

        check (! measureLoudness (silence, sampleRate).valid,
               "silence is not a measurement here either");

        //--- one measurement, not two ------------------------------------------
        /*
            analyseWindow reports the integrated loudness from this same call
            rather than K-weighting the window a second time of its own. The two
            used to be separate code paths for one number, which is two numbers
            that can drift.
        */
        checkClose (analyseWindow (makeSine (1000.0, 0.5, 20.0), sampleRate).loudnessLufs,
                    tone.loudnessLufs, 0.001,
                    "the window analysis and the descriptors report one loudness, not two");
    }

    // --- The ten octave bands the model is actually told about --------------
    {
        /*
            This is the table the agent reasons from, and it used to be folded
            down from the 48 display bands. That could not work at the bottom: a
            display band down there is narrower than an FFT bin is wide, so
            several held no bin at all and sat at the floor, and the octave
            averaged over them read far below what was playing. At 96 kHz the
            63 Hz octave came out empty whatever was fed to it - so the checks
            below run at both rates, and the 96 kHz half is the one that mattered.

            The tolerance is wide on purpose: a Hann window spreads a tone across
            its neighbouring bins, so summing power inside the octave reads a
            decibel or two above the tone itself. What must not happen is a hole
            or a shift into the wrong octave.
        */
        for (const auto rate : { 48000.0, 96000.0 })
        {
            const auto rateName = std::to_string (static_cast<int> (rate)) + " Hz";

            for (int band = 0; band < aa::dsp::WindowAnalysis::numOctaveBands; ++band)
            {
                const auto centre = aa::dsp::WindowAnalysis::lowestOctaveHz
                                      * std::pow (2.0f, static_cast<float> (band));

                if (centre * 2.0f > rate * 0.5f)
                    continue;   // above this rate's Nyquist there is nothing to measure

                const auto analysis = analyseWindow (makeSineAt (rate, centre, 0.5, 4.0), rate);

                check (analysis.valid, "a window at " + rateName + " is measurable");

                const auto here = analysis.octaveAverageDb[static_cast<size_t> (band)];

                check (here > -12.0f && here < -2.0f,
                       "a -6 dBFS tone at " + std::to_string (static_cast<int> (centre))
                           + " Hz reads its own level in its own octave at " + rateName);

                if (band > 0)
                    check (analysis.octaveAverageDb[static_cast<size_t> (band - 1)] < here - 10.0f,
                           "and the octave below it is well down, at " + rateName);

                if (band + 1 < aa::dsp::WindowAnalysis::numOctaveBands)
                    check (analysis.octaveAverageDb[static_cast<size_t> (band + 1)] < here - 10.0f,
                           "and so is the octave above, at " + rateName);
            }
        }

        // A band reading the floor has to mean silence, not "no bin landed here".
        const auto wideband = analyseWindow (makeClicks (4.0, 4.0), sampleRate);

        for (int band = 0; band < aa::dsp::WindowAnalysis::numOctaveBands; ++band)
            check (wideband.octaveAverageDb[static_cast<size_t> (band)] > -100.0f,
                   "broadband material puts something in every octave");
    }

    // --- Silence is a fact, not a very quiet mix ---------------------------
    {
        juce::AudioBuffer<float> silence (2, static_cast<int> (sampleRate * 4.0));
        silence.clear();

        check (! analyseWindow (silence, sampleRate).valid,
               "silence is not a measurement, and says so rather than reporting a floor");

        juce::AudioBuffer<float> tooShort (2, 512);
        tooShort.clear();

        check (! analyseWindow (tooShort, sampleRate).valid,
               "and neither is a window shorter than one FFT frame");
    }

    // --- Transient density separates a loop from a pad ---------------------
    {
        const auto analysis = analyseWindow (makeClicks (4.0, 4.0), sampleRate);

        checkClose (analysis.transientsPerSecond, 4.0, 1.0,
                    "four hits a second are counted as four a second");
        // 9 rather than 12: the same 3 dB the channel sum takes off every
        // correlated signal's crest. What matters is that bursts still read far
        // wider than the steady tone above, which sits near zero.
        check (analysis.crestDb > 9.0, "and a hit-and-decay reads a wide crest");

        // Bursts are exactly the case one number per band cannot describe.
        const auto band = nearestBand (200.0f);

        check (analysis.peakDb[band] > analysis.averageDb[band] + 4.0f,
               "a band that only sounds in bursts peaks well above its average");
    }
    // --- Silence ----------------------------------------------------------
    {
        SpectrumAnalyser analyser;
        analyser.prepare (sampleRate);
        feedSilence (analyser, 1.0);

        check (! analyser.hasSignal(), "silence does not report a signal");
        check (analyser.getLevelDbAt (1000.0f) < -80.0f, "silence reads near the floor");
    }

    // --- A tone reads its actual level ------------------------------------
    {
        SpectrumAnalyser analyser;
        analyser.prepare (sampleRate);
        feedSine (analyser, 1000.0, 0.5, 2.0);

        check (analyser.hasSignal(), "a tone reports a signal");

        const auto expectedDb = 20.0 * std::log10 (0.5);   // -6.02 dBFS

        checkClose (bandLevelAt (analyser, 1000.0f), expectedDb, 1.5,
                    "1 kHz sine at -6 dBFS reads its own level");

        check (bandLevelAt (analyser, 100.0f) < expectedDb - 30.0,
               "energy does not leak two decades below the tone");
        check (bandLevelAt (analyser, 10000.0f) < expectedDb - 30.0,
               "energy does not leak a decade above the tone");

        check (analyser.getLevelDbAt (1000.0f) <= bandLevelAt (analyser, 1000.0f) + 0.01f,
               "interpolated level never exceeds the band it came from");
    }

    // --- Level scales correctly -------------------------------------------
    {
        SpectrumAnalyser loud, quiet;
        loud .prepare (sampleRate);
        quiet.prepare (sampleRate);

        feedSine (loud,  3000.0, 0.5,  2.0);
        feedSine (quiet, 3000.0, 0.05, 2.0);

        const auto loudDb  = bandLevelAt (loud,  3000.0f);
        const auto quietDb = bandLevelAt (quiet, 3000.0f);

        checkClose (loudDb,  20.0 * std::log10 (0.5),  1.5, "3 kHz sine at -6 dBFS reads its level");
        checkClose (quietDb, 20.0 * std::log10 (0.05), 1.5, "3 kHz sine at -26 dBFS reads its level");
        checkClose (loudDb - quietDb, 20.0, 1.0, "a 20 dB level drop reads as 20 dB");
    }

    // --- The tone lands in the right place --------------------------------
    {
        for (const double frequency : { 100.0, 1000.0, 5000.0 })
        {
            SpectrumAnalyser analyser;
            analyser.prepare (sampleRate);
            feedSine (analyser, frequency, 0.5, 2.0);

            // The loudest band should be the one containing the tone.
            int   loudestBand  = 0;
            float loudestLevel = -1000.0f;

            const auto& levels = analyser.getBandLevelsDb();

            for (int band = 0; band < SpectrumAnalyser::numBands; ++band)
            {
                if (levels[static_cast<size_t> (band)] > loudestLevel)
                {
                    loudestLevel = levels[static_cast<size_t> (band)];
                    loudestBand  = band;
                }
            }

            const auto centre = SpectrumAnalyser::getBandCentreHz (loudestBand);
            const auto octaveError = std::abs (std::log2 (centre / frequency));

            check (octaveError < 0.2,
                   "a " + std::to_string ((int) frequency) + " Hz tone peaks in the right band");
        }
    }

    // --- The display's meters ----------------------------------------------
    {
        SpectrumAnalyser analyser;
        analyser.prepare (sampleRate);
        feedSine (analyser, 1000.0, 0.5, 2.0);

        // Ballistic, and only ever about the present: a sine of amplitude 0.5 sits
        // at -6 dBFS peak and 3 dB below that in RMS.
        checkClose (analyser.getPeakDb(), -6.02, 0.5, "the peak meter reads the tone's peak");
        checkClose (analyser.getPeakDb() - analyser.getRmsDb(), 3.01, 0.5,
                    "and sits 3 dB above the RMS meter, as a sine does");
    }

    return reportChecks();
}
