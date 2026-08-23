/*
    Checks that the analyser's numbers mean what they claim to.

    This matters more than it looks. In stage 3 these band levels get written
    into the agent's prompt as statements about the audio — "8 kHz is sitting
    9 dB below your 4 kHz". If the scaling is wrong, the agent reasons
    confidently from false measurements and there is nothing downstream to
    catch it.
*/

#include "dsp/SpectrumAnalyser.h"

#include <cmath>
#include <cstdio>
#include <string>

using namespace aa::dsp;

namespace
{
    constexpr double pi         = 3.14159265358979323846;
    constexpr double sampleRate = 48000.0;
    constexpr int    blockSize  = 512;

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

    void checkClose (double actual, double expected, double tolerance, const std::string& what)
    {
        ++checksRun;

        if (std::abs (actual - expected) > tolerance)
        {
            ++checksFailed;
            std::printf ("  FAIL  %s: expected %.2f, got %.2f (delta %.2f, tol %.2f)\n",
                         what.c_str(), expected, actual, std::abs (actual - expected), tolerance);
        }
    }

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
    // --- Loudness, crest and transients ------------------------------------
    {
        /*
            These three numbers go into the prompt as sentences about the audio,
            so they have to be true in the same way the band levels are: a sine at
            a known level reads its level, and halving it drops the reading by the
            6 dB it actually dropped by.
        */
        SpectrumAnalyser analyser;
        analyser.prepare (sampleRate);
        feedSine (analyser, 1000.0, 0.5, 4.0);

        // 0.5 amplitude is -9.03 dBFS RMS, and K-weighting is near flat at 1 kHz.
        checkClose (analyser.getShortTermLufs(), -9.03, 0.6, "a 1 kHz sine reads its own level in LUFS");
        checkClose (analyser.getCrestDb(), 3.01, 0.4, "and a sine's crest factor is 3 dB");
        check (analyser.getTransientsPerSecond() < 0.5, "a steady tone has no transients");

        SpectrumAnalyser quieter;
        quieter.prepare (sampleRate);
        feedSine (quieter, 1000.0, 0.25, 4.0);

        checkClose (analyser.getShortTermLufs() - quieter.getShortTermLufs(), 6.02, 0.3,
                    "halving the amplitude drops the loudness by 6 dB");
    }

    // --- Silence is a fact, not a very quiet mix ---------------------------
    {
        SpectrumAnalyser analyser;
        analyser.prepare (sampleRate);
        feedSilence (analyser, 4.0);

        checkClose (analyser.getShortTermLufs(), SpectrumAnalyser::silenceLufs, 0.01,
                    "silence reads the loudness floor rather than a number");
        check (analyser.getTransientsPerSecond() < 0.01, "and has nothing to count");
    }

    // --- Transient density separates a loop from a pad ---------------------
    {
        SpectrumAnalyser analyser;
        analyser.prepare (sampleRate);
        feedClicks (analyser, 4.0, 4.0);

        checkClose (analyser.getTransientsPerSecond(), 4.0, 1.0,
                    "four hits a second are counted as four a second");
        // Sparse hits in a quiet gap: a real crest factor, not the difference of
        // two meters that have both decayed since the last one.
        check (analyser.getCrestDb() > 12.0, "and a hit-and-decay reads a wide crest");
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

    // --- Crest factor ------------------------------------------------------
    {
        SpectrumAnalyser analyser;
        analyser.prepare (sampleRate);
        feedSine (analyser, 1000.0, 0.5, 2.0);

        // A sine's peak sits 3.01 dB above its RMS, by definition.
        checkClose (analyser.getCrestDb(), 3.01, 0.5, "a sine has a 3 dB crest factor");
    }

    std::printf ("\n%d checks, %d failed\n", checksRun, checksFailed);

    return checksFailed == 0 ? 0 : 1;
}
