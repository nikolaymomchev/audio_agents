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
