/*
    EqModule: the part of the EQ that is not the filter maths.

    BiquadTests already proves the coefficients. What is untested until here is
    everything the module does around them - the sub-block scheme, the mix ramp
    that fades a band in and out, the skip that keeps a silent band's smoothers in
    step with the transport, and the decision about when coefficients have to be
    rebuilt. That last one is why this file exists: a band retuned while it was
    switched off used to come back wearing the curve it had before, silently and
    permanently, because the smoothers had settled while it was silent and nothing
    else asked for a rebuild.
*/

#include "Checks.h"
#include "dsp/EqModule.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr double pi         = 3.14159265358979323846;

    /** Runs a sine through the module and returns its gain in dB, measured in
        quadrature so the phase the filter adds does not matter.
    */
    float measuredGainDb (aa::dsp::EqModule& eq, double frequency, double seconds = 0.5)
    {
        const auto numSamples = static_cast<int> (seconds * sampleRate);

        juce::AudioBuffer<float> buffer (2, numSamples);

        for (int i = 0; i < numSamples; ++i)
        {
            const auto value = static_cast<float> (std::sin (2.0 * pi * frequency * i / sampleRate));

            buffer.setSample (0, i, value);
            buffer.setSample (1, i, value);
        }

        eq.process (buffer);

        // Measure over the last quarter only: the first part is the ramp.
        const auto start = numSamples * 3 / 4;

        double real = 0.0;
        double imag = 0.0;

        for (int i = start; i < numSamples; ++i)
        {
            const auto phase = 2.0 * pi * frequency * i / sampleRate;
            const auto value = static_cast<double> (buffer.getSample (0, i));

            real += value * std::cos (phase);
            imag += value * std::sin (phase);
        }

        const auto count     = static_cast<double> (numSamples - start);
        const auto magnitude = 2.0 * std::sqrt (real * real + imag * imag) / count;

        return static_cast<float> (20.0 * std::log10 (std::max (magnitude, 1.0e-9)));
    }

    aa::dsp::BandSettings bell (float frequencyHz, float gainDb, bool enabled = true)
    {
        aa::dsp::BandSettings settings;

        settings.enabled     = enabled;
        settings.type        = aa::dsp::BandType::bell;
        settings.frequencyHz = frequencyHz;
        settings.gainDb      = gainDb;
        settings.q           = 1.0f;

        return settings;
    }
}

int main()
{
    std::printf ("EQ module checks @ %.0f Hz\n", sampleRate);

    // --- A band retuned while it was off comes back retuned -----------------
    {
        /*
            The regression. Disable a band, move it somewhere else, wait longer
            than the 50 ms parameter ramp, then switch it back on. process()
            skips the smoothers while a band is silent, so by the time it is
            audible again isSmoothing() is false - and if nothing marks the
            coefficients dirty on the way back in, the old curve is what plays.
        */
        aa::dsp::EqModule eq;
        eq.prepare (sampleRate, 2);

        eq.setBand (3, bell (250.0f, -12.0f));

        check (measuredGainDb (eq, 250.0) < -10.0f, "an enabled band does what it says");

        eq.setBand (3, bell (250.0f, -12.0f, false));

        // Well past the ramp, with the band silent throughout.
        measuredGainDb (eq, 1000.0, 0.5);

        eq.setBand (3, bell (3000.0f, 12.0f, false));

        measuredGainDb (eq, 1000.0, 0.5);

        eq.setBand (3, bell (3000.0f, 12.0f, true));

        check (measuredGainDb (eq, 3000.0) > 10.0f,
               "and comes back on the curve it was retuned to, not the one it had");
        check (std::abs (measuredGainDb (eq, 250.0)) < 1.0f,
               "with nothing left where it used to be");
    }

    // --- A disabled band is flat, an enabled one is not ---------------------
    {
        aa::dsp::EqModule eq;
        eq.prepare (sampleRate, 2);

        eq.setBand (0, bell (1000.0f, 12.0f, false));

        check (std::abs (measuredGainDb (eq, 1000.0)) < 0.5f, "a disabled band passes audio through");

        eq.setBand (0, bell (1000.0f, 12.0f, true));

        check (measuredGainDb (eq, 1000.0) > 10.0f, "and enabling it fades the band in");

        eq.setBand (0, bell (1000.0f, 12.0f, false));

        check (std::abs (measuredGainDb (eq, 1000.0)) < 0.5f, "and disabling it fades it back out");
    }

    // --- A type change rebuilds the coefficients ----------------------------
    {
        aa::dsp::EqModule eq;
        eq.prepare (sampleRate, 2);

        auto settings = bell (1000.0f, 12.0f);
        eq.setBand (1, settings);

        check (measuredGainDb (eq, 1000.0) > 10.0f, "a bell lifts its centre");

        settings.type = aa::dsp::BandType::highShelf;
        settings.frequencyHz = 8000.0f;
        eq.setBand (1, settings);

        check (std::abs (measuredGainDb (eq, 1000.0)) < 3.0f,
               "and swapping the shape for a shelf well above it leaves that frequency alone");
    }

    // --- Mono, and a channel count that changes -----------------------------
    {
        aa::dsp::EqModule eq;
        eq.prepare (sampleRate, 1);

        eq.setBand (0, bell (1000.0f, -12.0f));

        juce::AudioBuffer<float> mono (1, static_cast<int> (sampleRate * 0.5));

        for (int i = 0; i < mono.getNumSamples(); ++i)
            mono.setSample (0, i, static_cast<float> (std::sin (2.0 * pi * 1000.0 * i / sampleRate)));

        eq.process (mono);

        // The last quarter only: the first 50 ms is the ramp arriving at the cut.
        const auto tail = mono.getNumSamples() * 3 / 4;

        check (mono.getMagnitude (tail, mono.getNumSamples() - tail) < 0.5f,
               "a one channel buffer is processed rather than ignored or overrun");
    }

    return reportChecks();
}
