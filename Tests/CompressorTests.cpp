/*
    Checks that the compressor does what its settings say it does.

    The gain law is the part the agent reasons about out loud: it will tell a user
    that 4:1 above -20 dB means a peak at -10 turns into -17.5, and the plugin has
    to make that true. The time constants matter for a different reason - attack
    and release are the two parameters users are worst at judging by ear, so if
    "10 ms" is not 10 ms there is nothing anywhere to catch it.
*/

#include "dsp/CompressorModule.h"

#include <cmath>
#include <cstdio>
#include <string>

using namespace aa::dsp;

namespace
{
    constexpr double pi         = 3.14159265358979323846;
    constexpr double sampleRate = 48000.0;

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

    CompressorSettings makeSettings()
    {
        CompressorSettings settings;
        settings.enabled     = true;
        settings.thresholdDb = -20.0f;
        settings.ratio       = 4.0f;
        settings.attackMs    = 10.0f;
        settings.releaseMs   = 100.0f;
        settings.kneeDb      = 0.0f;
        settings.makeupDb    = 0.0f;

        return settings;
    }

    /** A constant level, for measuring the envelope.

        A sine is the wrong signal for an attack test: the detector is a peak
        detector, so on a tone it tracks a rectified sine and the envelope ripples
        at twice the frequency. A step to a constant level is the only input whose
        step response is the one the time constant describes.
    */
    juce::AudioBuffer<float> makeConstant (double levelDb, double seconds)
    {
        const auto amplitude = static_cast<float> (std::pow (10.0, levelDb / 20.0));

        juce::AudioBuffer<float> buffer (2, static_cast<int> (seconds * sampleRate));

        for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
            for (int i = 0; i < buffer.getNumSamples(); ++i)
                buffer.setSample (channel, i, amplitude);

        return buffer;
    }

    /** A steady sine at a given level, long enough for the envelope to settle.

        1 kHz by default: a cycle is well under the shortest attack time used
        here, so the envelope settles rather than following the waveform.
    */
    juce::AudioBuffer<float> makeSine (double levelDb, double seconds, double frequency = 1000.0)
    {
        const auto amplitude = std::pow (10.0, levelDb / 20.0);

        juce::AudioBuffer<float> buffer (2, static_cast<int> (seconds * sampleRate));

        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const auto value = static_cast<float> (amplitude
                                 * std::sin (2.0 * pi * frequency * i / sampleRate));

            buffer.setSample (0, i, value);
            buffer.setSample (1, i, value);
        }

        return buffer;
    }

    /** Peak level of the last fraction of a buffer, which is where the envelope
        has settled and the transient at the start no longer counts.
    */
    double settledPeakDb (const juce::AudioBuffer<float>& buffer, double fraction = 0.2)
    {
        const auto start = static_cast<int> (buffer.getNumSamples() * (1.0 - fraction));

        auto peak = 0.0f;

        for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
            for (int i = start; i < buffer.getNumSamples(); ++i)
                peak = std::max (peak, std::abs (buffer.getSample (channel, i)));

        return 20.0 * std::log10 (std::max (static_cast<double> (peak), 1.0e-9));
    }

    /** Feeds a constant level for a while, a millisecond at a time, and answers
        what the envelope had reached by the end.

        A fresh buffer every millisecond, because process() works in place: reusing
        one buffer would feed the compressor its own output and measure a signal
        getting quieter rather than an envelope settling.

        A millisecond at a time because the meter reports the deepest reduction in
        the block it was given. Over a short enough block that is the value at the
        end of it, which is what a time constant is about.
    */
    double envelopeAfter (CompressorModule& compressor, double levelDb, double milliseconds)
    {
        for (int i = 0; i < static_cast<int> (milliseconds); ++i)
        {
            auto block = makeConstant (levelDb, 0.001);
            compressor.process (block);
        }

        return compressor.getGainReductionDb();
    }

    /** Runs a buffer through a freshly prepared compressor. */
    void processWith (CompressorModule& compressor,
                      const CompressorSettings& settings,
                      juce::AudioBuffer<float>& buffer)
    {
        compressor.prepare (sampleRate, buffer.getNumChannels());
        compressor.setSettings (settings);

        // Block by block, the way a host would, so a bug that only shows up at a
        // sub-block boundary has somewhere to show up.
        constexpr int blockSize = 512;

        for (int start = 0; start < buffer.getNumSamples(); start += blockSize)
        {
            const auto length = std::min (blockSize, buffer.getNumSamples() - start);

            juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(),
                                            buffer.getNumChannels(),
                                            start,
                                            length);

            compressor.process (block);
        }
    }
}

//==============================================================================
int main()
{
    std::printf ("Compressor checks @ %.0f Hz\n", sampleRate);

    //--- The static gain law -------------------------------------------------
    {
        auto settings = makeSettings();

        check (CompressorModule::computeReductionDb (-30.0f, settings) == 0.0f,
               "nothing below the threshold is touched");

        check (CompressorModule::computeReductionDb (-20.0f, settings) == 0.0f,
               "and nothing exactly at it");

        // 10 dB over at 4:1 leaves 2.5 dB over: a reduction of 7.5 dB.
        checkClose (CompressorModule::computeReductionDb (-10.0f, settings), -7.5, 0.001,
                    "4:1, 10 dB over the threshold, reduces by 7.5 dB");

        // 20 dB over leaves 5 dB over.
        checkClose (CompressorModule::computeReductionDb (0.0f, settings), -15.0, 0.001,
                    "and 20 dB over reduces by 15 dB");

        settings.ratio = 1.0f;
        check (CompressorModule::computeReductionDb (0.0f, settings) == 0.0f,
               "1:1 is a compressor that does nothing");
    }

    //--- The knee ------------------------------------------------------------
    {
        auto settings   = makeSettings();
        settings.kneeDb = 12.0f;

        check (CompressorModule::computeReductionDb (-27.0f, settings) == 0.0f,
               "a 12 dB knee starts 6 dB below the threshold");

        check (CompressorModule::computeReductionDb (-23.0f, settings) < 0.0f,
               "and is already working 3 dB below it, where a hard knee would not be");

        // At the top of the knee the soft and hard curves have to meet, or the
        // knee is audible as a step rather than as a curve.
        auto hard   = makeSettings();
        hard.kneeDb = 0.0f;

        checkClose (CompressorModule::computeReductionDb (-14.0f, settings),
                    CompressorModule::computeReductionDb (-14.0f, hard), 0.001,
                    "the knee rejoins the hard curve at its top");

        // At the threshold the quadratic has covered (W/2)^2 / 2W = W/8 of the
        // overshoot, so a 12 dB knee is already reducing by 1.5 x the slope.
        checkClose (CompressorModule::computeReductionDb (-20.0f, settings), -1.125, 0.01,
                    "and is working at the threshold itself, where a hard knee is not");
    }

    //--- The gain law, through the audio path --------------------------------
    {
        CompressorModule compressor;

        auto settings = makeSettings();
        auto buffer   = makeSine (-10.0, 1.0);

        processWith (compressor, settings, buffer);

        /*
            A sine at -10 dBFS peak, 10 dB over a -20 dB threshold at 4:1, settles
            at -17.5 dBFS.

            Within a decibel rather than exactly, and that is the compressor being
            right rather than the test being lax: a peak detector on a continuous
            tone releases a little between one peak and the next, so the envelope
            rides slightly above the static gain law. Every peak-detecting
            compressor does this, and the alternative - an RMS detector - would
            read a tone 3 dB lower and miss transients entirely.
        */
        checkClose (settledPeakDb (buffer), -17.5, 1.0,
                    "a -10 dBFS tone comes out at -17.5 dBFS");

        checkClose (compressor.getGainReductionDb(), -7.5, 1.0,
                    "and the meter says it is reducing by 7.5 dB");
    }

    //--- Makeup gain ---------------------------------------------------------
    {
        CompressorModule compressor;

        auto settings     = makeSettings();
        settings.makeupDb = 6.0f;

        auto buffer = makeSine (-10.0, 1.0);
        processWith (compressor, settings, buffer);

        checkClose (settledPeakDb (buffer), -11.5, 1.0,
                    "6 dB of makeup lands 6 dB above the compressed level");
    }

    //--- Disabled is silent, not merely quiet --------------------------------
    {
        CompressorModule compressor;

        auto settings    = makeSettings();
        settings.enabled = false;

        auto buffer = makeSine (-10.0, 1.0);
        processWith (compressor, settings, buffer);

        checkClose (settledPeakDb (buffer), -10.0, 0.01,
                    "a disabled compressor passes audio through untouched");

        check (compressor.getGainReductionDb() == 0.0f,
               "and reports no reduction rather than the last one it applied");
    }

    //--- Attack --------------------------------------------------------------
    {
        /*
            A one-pole envelope covers 1 - 1/e of the distance in one time
            constant, which is 63%. With a 10 ms attack and a target of 7.5 dB the
            reduction 10 ms after the level jumps should be about 4.7 dB.

            Measured on the meter rather than on the audio, because the audio at
            any instant is somewhere on a sine and says nothing about the envelope.
        */
        CompressorModule compressor;

        auto settings = makeSettings();
        settings.attackMs = 10.0f;

        /*
            Settings first, then prepare, which is deliberate and the opposite of
            what a host does.

            The threshold is a smoothed parameter with a 50 ms glide, so setting it
            on a running compressor ramps there rather than jumping - correct in a
            plugin, and fatal to a step response test, which would then be
            measuring the parameter ramp and the envelope at the same time.
            prepare() seeds the smoothers at their targets, which is the clean step
            this test needs.
        */
        compressor.setSettings (settings);
        compressor.prepare (sampleRate, 2);

        checkClose (envelopeAfter (compressor, -10.0, 10), -7.5 * 0.63, 0.6,
                    "10 ms into a 10 ms attack, the envelope is 63% of the way down");

        checkClose (envelopeAfter (compressor, -10.0, 40), -7.5, 0.3,
                    "and settles at the full reduction");
    }

    //--- Release, and its program dependence ---------------------------------
    {
        auto settings      = makeSettings();
        settings.releaseMs = 100.0f;

        /*
            Two runs that differ only in how long the compressor was working
            before the level dropped. A release that is not program-dependent
            would let go at the same rate in both; this one holds on longer after
            it has been working for a while, which is what stops a fast setting
            from breathing on sustained material.
        */
        const auto reductionAfterRelease = [&settings] (double millisecondsOfWork)
        {
            CompressorModule compressor;

            // Settings before prepare, so the threshold does not glide into place
            // while the envelope is being measured - see the attack test.
            compressor.setSettings (settings);
            compressor.prepare (sampleRate, 2);

            envelopeAfter (compressor, -10.0, millisecondsOfWork);

            // Well under the threshold, so the target is no reduction at all and
            // what is left is the release on its own.
            return envelopeAfter (compressor, -40.0, 50);
        };

        const auto afterBrief     = reductionAfterRelease (50);
        const auto afterSustained = reductionAfterRelease (2000);

        check (afterSustained < afterBrief,
               "a long stretch of work releases more slowly than a brief one");

        check (afterBrief > -7.0f,
               "and a brief one has clearly started letting go");
    }

    //--- The sidechain high-pass ---------------------------------------------
    {
        /*
            The filter belongs to the detector and nothing else. A 40 Hz tone with
            a 200 Hz sidechain high-pass should come out untouched - and the same
            tone with the filter off should be compressed, or the test would pass
            for the wrong reason.
        */
        CompressorModule filtered;
        auto withFilter = makeSettings();
        withFilter.sidechainHpHz = 200.0f;

        auto buffer = makeSine (-10.0, 1.0, 40.0);
        processWith (filtered, withFilter, buffer);

        checkClose (settledPeakDb (buffer), -10.0, 0.5,
                    "a 40 Hz tone passes a 200 Hz sidechain high-pass uncompressed");

        CompressorModule unfiltered;
        auto without = makeSettings();

        auto same = makeSine (-10.0, 1.0, 40.0);
        processWith (unfiltered, without, same);

        // Not an exact figure: at 40 Hz a cycle is longer than the attack time, so
        // the envelope follows the waveform and the settled peak is approximate.
        // The point is that it is plainly compressed, not that it lands on 17.5.
        check (settledPeakDb (same) < -14.0,
               "and the same tone is compressed with the filter off");
    }

    //--- Stereo linking ------------------------------------------------------
    {
        /*
            One gain for both channels, computed from the louder. Compressing each
            channel on its own pulls the image toward the quieter side, which on a
            stereo track is a defect that shows up as the mix wandering.
        */
        CompressorModule compressor;

        juce::AudioBuffer<float> buffer (2, static_cast<int> (sampleRate));

        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const auto value = static_cast<float> (std::sin (2.0 * pi * 1000.0 * i / sampleRate));

            buffer.setSample (0, i, value * 0.316f);    // -10 dBFS
            buffer.setSample (1, i, value * 0.0316f);   // -30 dBFS, well under the threshold
        }

        processWith (compressor, makeSettings(), buffer);

        auto loudPeak  = 0.0f;
        auto quietPeak = 0.0f;

        for (int i = buffer.getNumSamples() / 2; i < buffer.getNumSamples(); ++i)
        {
            loudPeak  = std::max (loudPeak,  std::abs (buffer.getSample (0, i)));
            quietPeak = std::max (quietPeak, std::abs (buffer.getSample (1, i)));
        }

        const auto ratioDb = 20.0 * std::log10 (loudPeak / quietPeak);

        checkClose (ratioDb, 20.0, 0.5,
                    "both channels take the same gain, so the balance is unchanged");
    }

    std::printf ("\n%d checks, %d failed\n", checksRun, checksFailed);

    return checksFailed == 0 ? 0 : 1;
}
