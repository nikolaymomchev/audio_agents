/*
    Standalone checks for the biquad math. No JUCE, no audio device — this is
    the step-2 checkpoint from STAGE1.md made executable.

    The point is to catch a transcription error in the coefficient formulas. The curve
    display is drawn from the *same* coefficients that generate the audio, so a
    sign error would make the display and the sound wrong in agreement and look
    entirely plausible. These tests check the coefficients against values known
    independently of the formulas.
*/

#include "dsp/Biquad.h"

#include <algorithm>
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
            std::printf ("  FAIL  %s: expected %.4f, got %.4f (delta %.4f, tol %.4f)\n",
                         what.c_str(), expected, actual, std::abs (actual - expected), tolerance);
        }
    }

    double db (const BiquadCoefficients& c, double frequency)
    {
        return c.magnitudeDbAt (frequency, sampleRate);
    }

    /** Jury stability criterion for a second-order section: both poles inside
        the unit circle.
    */
    bool isStable (const BiquadCoefficients& c)
    {
        return std::abs (c.a2) < 1.0 && std::abs (c.a1) < 1.0 + c.a2;
    }

    /** The response the parameter labels promise: the analog peaking prototype
        H(s) = (s^2 + (A/Q)s + 1) / (s^2 + (1/(A Q))s + 1), evaluated at s = j f/f0.

        This is the reference the matched design exists to hit. It is written out
        here rather than derived from any of the coefficient formulas, so a
        mistake in Biquad.h cannot hide inside it.
    */
    double analogBellDb (double frequency, double f0, double q, double gainDb)
    {
        const auto A = std::pow (10.0, gainDb / 40.0);
        const auto x = frequency / f0;
        const auto u = 1.0 - x * x;

        return 10.0 * std::log10 ((u * u + (A * x / q) * (A * x / q))
                                / (u * u + (x / (A * q)) * (x / (A * q))));
    }

    /** Width of a bell between its half-gain points, in octaves. This is the
        measurement that catches cramping: every check that looks at gain *at* the
        centre passes on a cookbook filter, because gain at the centre is the one
        thing the cookbook always gets right.
    */
    double widthOctaves (const BiquadCoefficients& c, double f0, double gainDb, double rate = sampleRate)
    {
        const auto half = gainDb * 0.5;

        auto insideHalfGain = [&] (double f)
        {
            return gainDb > 0.0 ? c.magnitudeDbAt (f, rate) > half
                                : c.magnitudeDbAt (f, rate) < half;
        };

        auto edge = [&] (double inside, double outside)
        {
            for (int i = 0; i < 120; ++i)
            {
                const auto mid = std::sqrt (inside * outside);

                if (insideHalfGain (mid)) inside = mid;
                else                      outside = mid;
            }

            return std::sqrt (inside * outside);
        };

        return std::log2 (edge (f0, std::min (f0 * 128.0, rate * 0.49999)) / edge (f0, f0 / 128.0));
    }

    bool isFinite (const BiquadCoefficients& c)
    {
        return std::isfinite (c.b0) && std::isfinite (c.b1) && std::isfinite (c.b2)
            && std::isfinite (c.a1) && std::isfinite (c.a2);
    }

    /** The analog shelves the labels promise, same role as analogBellDb. */
    double analogHighShelfDb (double frequency, double f0, double q, double gainDb)
    {
        const auto A = std::pow (10.0, gainDb / 40.0);
        const auto x = frequency / f0;

        return 10.0 * std::log10 (A * A * ((1.0 - A * x * x) * (1.0 - A * x * x) + A * x * x / (q * q))
                                / ((A - x * x) * (A - x * x) + A * x * x / (q * q)));
    }

    double analogLowShelfDb (double frequency, double f0, double q, double gainDb)
    {
        const auto A = std::pow (10.0, gainDb / 40.0);
        const auto x = frequency / f0;

        return 10.0 * std::log10 (A * A * ((A - x * x) * (A - x * x) + A * x * x / (q * q))
                                / ((1.0 - A * x * x) * (1.0 - A * x * x) + A * x * x / (q * q)));
    }

    /** Worst deviation from a promised response across the audio band. */
    double worstErrorDb (const BiquadCoefficients& c,
                         double (*promised)(double, double, double, double),
                         double f0, double q, double gainDb)
    {
        double worst = 0.0;

        for (int i = 0; i <= 400; ++i)
        {
            const auto f = 20.0 * std::pow (1000.0, i / 400.0);

            if (f >= sampleRate * 0.5)
                break;

            worst = std::max (worst, std::abs (c.magnitudeDbAt (f, sampleRate)
                                             - promised (f, f0, q, gainDb)));
        }

        return worst;
    }

    /** Steady-state amplitude of a sine pushed through the filter — verifies
        that processSample actually realises the coefficients, rather than the
        magnitude formula agreeing with itself.

        Measured by quadrature rather than by peak-picking: near Nyquist there are
        only a handful of samples per cycle and the sampled peak can sit well
        below the true one, which reads as a filter error that isn't there.
    */
    double measuredGainAt (const BiquadCoefficients& coefficients, double frequency)
    {
        Biquad filter;
        filter.setCoefficients (coefficients);

        const int totalSamples  = 48000;
        const int settleSamples = 9600;      // leaves 38400 = whole cycles for our test tones

        double sine = 0.0, cosine = 0.0;

        for (int i = 0; i < totalSamples; ++i)
        {
            const auto phase  = 2.0 * pi * frequency * i / sampleRate;
            const auto output = filter.processSample ((float) std::sin (phase));

            if (i >= settleSamples)
            {
                sine   += output * std::sin (phase);
                cosine += output * std::cos (phase);
            }
        }

        const auto measured = totalSamples - settleSamples;

        return 2.0 * std::sqrt (sine * sine + cosine * cosine) / measured;
    }
}

//==============================================================================
int main()
{
    std::printf ("Biquad checks @ %.0f Hz\n", sampleRate);

    // --- Bell -------------------------------------------------------------
    {
        const auto boost = BiquadCoefficients::peakRbj (sampleRate, 1000.0, 1.0, 6.0);

        checkClose (db (boost, 1000.0),  6.0, 0.01, "bell +6 dB at centre");
        checkClose (db (boost,   20.0),  0.0, 0.10, "bell +6 dB is flat far below centre");
        checkClose (db (boost, 20000.0), 0.0, 0.20, "bell +6 dB is flat far above centre");
        check (isStable (boost), "bell +6 dB is stable");

        const auto cut = BiquadCoefficients::peakRbj (sampleRate, 1000.0, 1.0, -6.0);
        checkClose (db (cut, 1000.0), -6.0, 0.01, "bell -6 dB at centre");
        check (isStable (cut), "bell -6 dB is stable");

        const auto flat = BiquadCoefficients::peakRbj (sampleRate, 1000.0, 1.0, 0.0);
        checkClose (db (flat,  100.0), 0.0, 1.0e-6, "0 dB bell is transparent at 100 Hz");
        checkClose (db (flat, 1000.0), 0.0, 1.0e-6, "0 dB bell is transparent at centre");
        checkClose (db (flat, 9000.0), 0.0, 1.0e-6, "0 dB bell is transparent at 9 kHz");
    }

    // --- Shelves ----------------------------------------------------------
    {
        const auto low = BiquadCoefficients::lowShelfRbj (sampleRate, 1000.0, 0.707, 6.0);

        checkClose (db (low,    20.0),  6.0, 0.15, "low shelf +6 dB reaches its gain at 20 Hz");
        checkClose (db (low, 20000.0),  0.0, 0.15, "low shelf +6 dB is flat at 20 kHz");
        checkClose (db (low,  1000.0),  3.0, 0.10, "low shelf is at half gain at its corner");
        check (isStable (low), "low shelf is stable");

        const auto high = BiquadCoefficients::highShelfRbj (sampleRate, 1000.0, 0.707, 6.0);

        checkClose (db (high, 20000.0), 6.0, 0.15, "high shelf +6 dB reaches its gain at 20 kHz");
        checkClose (db (high,    20.0), 0.0, 0.15, "high shelf +6 dB is flat at 20 Hz");
        checkClose (db (high,  1000.0), 3.0, 0.10, "high shelf is at half gain at its corner");
        check (isStable (high), "high shelf is stable");
    }

    // --- Pass filters -----------------------------------------------------
    {
        const auto highPass = BiquadCoefficients::highPass (sampleRate, 1000.0, 0.7071067811865476);

        checkClose (db (highPass, 1000.0), -3.0103, 0.02, "Butterworth high-pass is -3 dB at cutoff");
        check (db (highPass, 20.0)  < -50.0, "high-pass rejects 20 Hz");
        checkClose (db (highPass, 20000.0), 0.0, 0.10, "high-pass passes 20 kHz");
        check (isStable (highPass), "high-pass is stable");

        const auto lowPass = BiquadCoefficients::lowPass (sampleRate, 1000.0, 0.7071067811865476);

        checkClose (db (lowPass, 1000.0), -3.0103, 0.02, "Butterworth low-pass is -3 dB at cutoff");
        checkClose (db (lowPass, 20.0), 0.0, 0.10, "low-pass passes 20 Hz");
        check (db (lowPass, 20000.0) < -50.0, "low-pass rejects 20 kHz");
        check (isStable (lowPass), "low-pass is stable");
    }

    // --- Notch ------------------------------------------------------------
    {
        const auto notch = BiquadCoefficients::notch (sampleRate, 1000.0, 4.0);

        check (db (notch, 1000.0) < -60.0, "notch rejects its centre frequency");
        checkClose (db (notch,  100.0), 0.0, 0.20, "notch is flat below");
        checkClose (db (notch, 10000.0), 0.0, 0.20, "notch is flat above");
        check (isStable (notch), "notch is stable");
    }

    // --- Processing matches the coefficients -------------------------------
    {
        const auto boost = BiquadCoefficients::peakRbj (sampleRate, 1000.0, 1.0, 6.0);
        checkClose (measuredGainAt (boost, 1000.0), std::pow (10.0, 6.0 / 20.0), 0.005,
                    "processed sine is boosted 6 dB at the bell centre");

        const auto cut = BiquadCoefficients::peakRbj (sampleRate, 1000.0, 1.0, -6.0);
        checkClose (measuredGainAt (cut, 1000.0), std::pow (10.0, -6.0 / 20.0), 0.005,
                    "processed sine is cut 6 dB at the bell centre");

        const auto flat = BiquadCoefficients::peakRbj (sampleRate, 3000.0, 1.0, 0.0);
        checkClose (measuredGainAt (flat, 1000.0), 1.0, 0.001,
                    "0 dB bell passes a sine unchanged");

        const auto highPass = BiquadCoefficients::highPass (sampleRate, 1000.0, 0.7071067811865476);
        checkClose (measuredGainAt (highPass, 1000.0), std::pow (10.0, -3.0103 / 20.0), 0.005,
                    "processed sine is -3 dB at the high-pass cutoff");

        // The matched designs are the ones that actually ship, so measure them
        // through the sample loop too, high up where they differ most from RBJ.
        const auto matched = BiquadCoefficients::peakMatched (sampleRate, 12000.0, 1.0, 6.0);
        checkClose (measuredGainAt (matched, 12000.0), std::pow (10.0, 6.0 / 20.0), 0.005,
                    "processed sine is boosted 6 dB at the matched bell centre");

        const auto shelf = BiquadCoefficients::highShelfMatched (sampleRate, 8000.0, 6.0);
        checkClose (measuredGainAt (shelf, 8000.0), std::pow (10.0, 3.0 / 20.0), 0.01,
                    "processed sine is at half gain at the matched shelf corner");
    }

    // --- Matched bell: the shape, not just the peak ------------------------
    {
        // The promised width for Q = 1 is the same at every frequency. This is
        // the assertion that would have caught the cramping: RBJ measures 1.383
        // octaves at 1 kHz but only 0.53 octaves at 16 kHz.
        const auto promised = 1.388;

        for (double f0 : { 250.0, 1000.0, 4000.0, 8000.0, 12000.0, 16000.0 })
        {
            const auto matched = BiquadCoefficients::peakMatched (sampleRate, f0, 1.0, 6.0);

            checkClose (widthOctaves (matched, f0, 6.0), promised, 0.25,
                        "matched bell at " + std::to_string ((int) f0) + " Hz is ~1.39 octaves wide");
            checkClose (db (matched, f0), 6.0, 0.001,
                        "matched bell at " + std::to_string ((int) f0) + " Hz hits its gain at the centre");
            check (isStable (matched) && isFinite (matched),
                   "matched bell at " + std::to_string ((int) f0) + " Hz is stable and finite");
        }

        check (widthOctaves (BiquadCoefficients::peakRbj (sampleRate, 16000.0, 1.0, 6.0), 16000.0, 6.0) < 0.8,
               "the RBJ bell really does cramp at 16 kHz (guards the test above against being vacuous)");

        // Better than the cookbook where it matters, no worse where it doesn't.
        for (double f0 : { 1000.0, 8000.0, 12000.0, 16000.0 })
            for (double gain : { 6.0, -6.0 })
                check (worstErrorDb (BiquadCoefficients::peakMatched (sampleRate, f0, 1.0, gain), analogBellDb, f0, 1.0, gain)
                     < worstErrorDb (BiquadCoefficients::peakRbj (sampleRate, f0, 1.0, gain), analogBellDb, f0, 1.0, gain),
                       "matched bell beats RBJ at " + std::to_string ((int) f0) + " Hz, "
                           + std::to_string ((int) gain) + " dB");

        checkClose (worstErrorDb (BiquadCoefficients::peakMatched (sampleRate, 12000.0, 1.0, 6.0), analogBellDb, 12000.0, 1.0, 6.0),
                    0.0, 1.0, "matched bell at 12 kHz stays within 1 dB of the promised response");

        // Q means what it says, which only holds if the pole Q is q * A.
        for (double gain : { 3.0, 12.0, 18.0, -18.0 })
            checkClose (worstErrorDb (BiquadCoefficients::peakMatched (sampleRate, 4000.0, 2.0, gain), analogBellDb, 4000.0, 2.0, gain),
                        0.0, 0.5,
                        "matched bell Q is calibrated at " + std::to_string ((int) gain) + " dB");

        const auto flat = BiquadCoefficients::peakMatched (sampleRate, 1000.0, 1.0, 0.0);
        checkClose (db (flat,  100.0), 0.0, 1.0e-9, "0 dB matched bell is transparent at 100 Hz");
        checkClose (db (flat, 1000.0), 0.0, 1.0e-9, "0 dB matched bell is transparent at centre");

        // The fit divides by sin^2(w0/2)^2, so the bottom of the range at a high
        // sample rate is where it would lose precision if it were going to.
        const auto lowAndFast = BiquadCoefficients::peakMatched (192000.0, 20.0, 4.0, 12.0);
        checkClose (lowAndFast.magnitudeDbAt (20.0, 192000.0), 12.0, 0.001,
                    "matched bell survives 20 Hz at 192 kHz");
        check (isStable (lowAndFast) && isFinite (lowAndFast), "20 Hz bell at 192 kHz is stable and finite");
    }

    // --- Matched shelves ---------------------------------------------------
    {
        const auto low = BiquadCoefficients::lowShelfMatched (sampleRate, 1000.0, 6.0);

        checkClose (db (low,    20.0),  6.0, 0.05, "matched low shelf reaches its gain at 20 Hz");
        checkClose (db (low, 20000.0),  0.0, 0.10, "matched low shelf is flat at 20 kHz");
        checkClose (db (low,  1000.0),  3.0, 0.10, "matched low shelf is at half gain at its corner");
        check (isStable (low) && isFinite (low), "matched low shelf is stable");

        const auto high = BiquadCoefficients::highShelfMatched (sampleRate, 12000.0, 6.0);

        checkClose (db (high,    20.0), 0.0, 0.05, "matched high shelf is flat at 20 Hz");
        checkClose (db (high, 12000.0), 3.0, 0.10, "matched high shelf is at half gain at its corner");
        check (isStable (high) && isFinite (high), "matched high shelf is stable");

        // A shelf only approaches its full gain asymptotically, so what matters
        // is the whole curve, not any one point on it. The matched shelf has a
        // fixed slope that measures as an analog Q of about 0.715.
        for (double f0 : { 4000.0, 8000.0, 12000.0, 16000.0 })
            for (double gain : { 6.0, 12.0, -12.0 })
            {
                const auto matchedShelf = BiquadCoefficients::highShelfMatched (sampleRate, f0, gain);
                const auto rbjShelf     = BiquadCoefficients::highShelfRbj (sampleRate, f0, 0.707, gain);

                const auto label = std::to_string ((int) f0) + " Hz, " + std::to_string ((int) gain) + " dB";

                checkClose (worstErrorDb (matchedShelf, analogHighShelfDb, f0, 0.715, gain), 0.0, 0.30,
                            "matched high shelf tracks the promised curve at " + label);
                check (worstErrorDb (matchedShelf, analogHighShelfDb, f0, 0.707, gain)
                     < worstErrorDb (rbjShelf,     analogHighShelfDb, f0, 0.707, gain),
                       "matched high shelf beats RBJ at " + label);
            }

        // Guards the comparison above against being vacuous.
        check (worstErrorDb (BiquadCoefficients::highShelfRbj (sampleRate, 12000.0, 0.707, 12.0),
                             analogHighShelfDb, 12000.0, 0.707, 12.0) > 1.5,
               "the RBJ high shelf really is off by more than 1.5 dB at 12 kHz");

        for (double f0 : { 60.0, 250.0, 1000.0 })
            checkClose (worstErrorDb (BiquadCoefficients::lowShelfMatched (sampleRate, f0, 12.0),
                                      analogLowShelfDb, f0, 0.715, 12.0), 0.0, 0.30,
                        "matched low shelf tracks the promised curve at " + std::to_string ((int) f0) + " Hz");

        // Shelves ignore Q entirely, at every gain and corner.
        for (double f0 : { 80.0, 1000.0, 12000.0 })
            for (double gain : { 6.0, -12.0 })
            {
                const auto a = BiquadCoefficients::make (BandType::highShelf, sampleRate, f0, 0.2, gain);
                const auto b = BiquadCoefficients::make (BandType::highShelf, sampleRate, f0, 8.0, gain);

                check (a.b0 == b.b0 && a.b1 == b.b1 && a.b2 == b.b2 && a.a1 == b.a1 && a.a2 == b.a2,
                       "high shelf ignores Q at " + std::to_string ((int) f0) + " Hz");
            }

        const auto flatShelf = BiquadCoefficients::lowShelfMatched (sampleRate, 1000.0, 0.0);
        checkClose (db (flatShelf, 100.0), 0.0, 1.0e-9, "0 dB matched shelf is transparent");
    }

    // --- Sweeps stay stable across the whole range -------------------------
    {
        bool allStable = true;
        bool allFinite = true;

        for (double rate : { 44100.0, 48000.0, 96000.0, 192000.0 })
            for (double frequency = 20.0; frequency < rate * 0.4999; frequency *= 1.06)
                for (double q : { 0.1, 0.707, 1.4, 4.0, 10.0 })
                    for (double gain : { -18.0, -6.0, 0.0, 6.0, 18.0 })
                        for (int type = 0; type < static_cast<int> (BandType::numTypes); ++type)
                        {
                            const auto c = BiquadCoefficients::make (static_cast<BandType> (type),
                                                                     rate, frequency, q, gain);
                            allStable = allStable && isStable (c);
                            allFinite = allFinite && isFinite (c);
                        }

        check (allStable, "every filter type is stable across the full range at every sample rate");
        check (allFinite, "no filter produces a non-finite coefficient");
    }

    // --- Legacy sweep at one sample rate -----------------------------------
    {
        bool allStable = true;

        for (double frequency = 20.0; frequency < 23000.0; frequency *= 1.1)
            for (double q : { 0.1, 0.707, 1.0, 4.0, 10.0 })
                for (double gain : { -18.0, -6.0, 0.0, 6.0, 18.0 })
                    for (int type = 0; type < static_cast<int> (BandType::numTypes); ++type)
                        allStable = allStable
                                 && isStable (BiquadCoefficients::make (static_cast<BandType> (type),
                                                                        sampleRate, frequency, q, gain));

        check (allStable, "every filter type is stable across the full parameter range");
    }

    std::printf ("\n%d checks, %d failed\n", checksRun, checksFailed);

    return checksFailed == 0 ? 0 : 1;
}
