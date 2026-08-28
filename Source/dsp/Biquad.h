#pragma once

#include <algorithm>
#include <cstring>
#include <cmath>
#include <complex>
#include <utility>

/*
    Hand-written biquad coefficients: matched-magnitude designs for the bell and
    the shelves, RBJ cookbook for everything else.

    Deliberately not juce::dsp::IIR. The reason is not allocation —
    juce::dsp::IIR::ArrayCoefficients::makePeakFilter returns a plain
    std::array<T, 6> and allocates nothing, so it would be safe on the audio
    thread. The reason is that ArrayCoefficients implements the RBJ cookbook and
    only the RBJ cookbook, with no hook for replacing the formulas — and the
    formulas are exactly what we need to replace.

    The cookbook pre-warps the bilinear transform at f0 only, so the corner lands
    where asked but the shape either side of it is squeezed as f0 approaches
    Nyquist. At 44.1 kHz a "Q = 1" bell is 1.383 octaves wide at 1 kHz and 0.475
    octaves wide at 16 kHz, and the same saved session opens as a different EQ at
    a different sample rate. That is tolerable in a hand-driven EQ; it is not
    tolerable here, where a chat agent states the move it is making in words and
    then reads the result back off a spectrum (see EQ_FILTER_RESEARCH.md).

    Martin Vicanek's matched designs fit the coefficients to the analog magnitude
    response directly rather than transforming the prototype. The result is still
    an ordinary biquad — same five coefficients, same processor, same
    magnitudeAt() for the curve display — and it holds the promised response to
    ~0.5 dB where the cookbook drifts by 2.7 dB.

    juce::dsp::StateVariableTPTFilter is separately unusable: its type enum really
    is only lowpass / bandpass / highpass, so it cannot build a parametric EQ.
    (State-variable filters in general *can* do bells and shelves; they would also
    cramp identically, so they solve nothing here.)

    Everything here is plain C++ with no JUCE dependency, so it can be unit-tested
    on its own.

    Reference: Martin Vicanek, "Matched Second Order Digital Filters" (2016) and
    "Matched Two-Pole Digital Shelving Filters". The RBJ factories are kept
    alongside the matched ones so the tests can compare the two directly.
*/

namespace aa::dsp
{

enum class BandType
{
    bell = 0,
    lowShelf,
    highShelf,
    highPass,
    lowPass,
    notch,
    numTypes
};

//==============================================================================
/*
    What each shape is called, and which of the three controls it answers to.

    These live next to the enum because everything that touches a band type needs
    two or three of them: the tool schema needs the underscored name, the chip
    text and the probe need the spoken one, the allocator and both displays need
    to know whether a shape has a gain or a Q at all. Written out separately in
    each place, adding a shape meant six edits and any one of them could be
    forgotten silently.

    No JUCE here on purpose - the agent layer includes this header and sees only
    juce_core, and BandAllocator is built into targets that link no audio module.
*/

/** As the tool schema writes it: "low_shelf". */
constexpr const char* bandTypeSchemaName (BandType type) noexcept
{
    switch (type)
    {
        case BandType::bell:      return "bell";
        case BandType::lowShelf:  return "low_shelf";
        case BandType::highShelf: return "high_shelf";
        case BandType::highPass:  return "high_pass";
        case BandType::lowPass:   return "low_pass";
        case BandType::notch:     return "notch";
        case BandType::numTypes:
        default:                  return "bell";
    }
}

/** As a person says it: "low shelf". */
constexpr const char* bandTypeName (BandType type) noexcept
{
    switch (type)
    {
        case BandType::bell:      return "bell";
        case BandType::lowShelf:  return "low shelf";
        case BandType::highShelf: return "high shelf";
        case BandType::highPass:  return "high pass";
        case BandType::lowPass:   return "low pass";
        case BandType::notch:     return "notch";
        case BandType::numTypes:
        default:                  return "bell";
    }
}

/** The inverse of bandTypeSchemaName. False leaves `type` untouched. */
inline bool bandTypeFromSchemaName (const char* name, BandType& type) noexcept
{
    if (name == nullptr)
        return false;

    for (int i = 0; i < static_cast<int> (BandType::numTypes); ++i)
    {
        const auto candidate = static_cast<BandType> (i);

        if (std::strcmp (name, bandTypeSchemaName (candidate)) == 0)
        {
            type = candidate;
            return true;
        }
    }

    return false;
}

/** Cuts and notches have no gain: setting one would report success and do
    nothing, which is the silent no-op the tool layer exists to prevent.
*/
constexpr bool bandTypeUsesGain (BandType type) noexcept
{
    return type == BandType::bell
        || type == BandType::lowShelf
        || type == BandType::highShelf;
}

/** Shelves have a fixed slope in the matched design, so Q is meaningless for
    them - see the derivations below. Saying so stops the model from trying to
    narrow a shelf and being confused when nothing moves.
*/
constexpr bool bandTypeUsesQ (BandType type) noexcept
{
    return type != BandType::lowShelf && type != BandType::highShelf;
}

//==============================================================================
/** Normalised biquad coefficients (a0 has been divided out). */
struct BiquadCoefficients
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0;
    double a1 = 0.0, a2 = 0.0;

    //==========================================================================
    static BiquadCoefficients make (BandType type,
                                    double sampleRate,
                                    double frequencyHz,
                                    double q,
                                    double gainDb)
    {
        switch (type)
        {
            case BandType::bell:      return peakMatched      (sampleRate, frequencyHz, q, gainDb);
            case BandType::lowShelf:  return lowShelfMatched  (sampleRate, frequencyHz, gainDb);
            case BandType::highShelf: return highShelfMatched (sampleRate, frequencyHz, gainDb);
            case BandType::highPass:  return highPass         (sampleRate, frequencyHz, q);
            case BandType::lowPass:   return lowPass          (sampleRate, frequencyHz, q);
            case BandType::notch:     return notch            (sampleRate, frequencyHz, q);
            default:                  break;
        }

        return {};
    }

    //==========================================================================
    // Matched-magnitude designs. These are what make() uses.
    //==========================================================================

    /** Vicanek's matched peaking filter.

        Note that it is parameterised by the *pole* Q, which for the RBJ peaking
        prototype is q * A, not q — pass q straight through and every Q value in
        the plugin silently changes meaning (at +18 dB the bell comes out nearly
        three times too wide).
    */
    static BiquadCoefficients peakMatched (double sampleRate, double f0, double q, double gainDb)
    {
        if (std::abs (gainDb) < minimumGainDb)
            return {};

        const auto A = dbToA (gainDb);

        const auto w0    = omega (sampleRate, f0);
        const auto poles = matchedPoles (w0, clampQ (q) * A);
        const auto a1    = poles.first;
        const auto a2    = poles.second;

        // Squared magnitude in the sin^2(w/2) basis: |H|^2 = (B0 phi0 + B1 phi1 + B2 phi2)
        // over the same combination of A0, A1, A2.
        const auto sinHalf = std::sin (0.5 * w0);
        const auto phi1    = sinHalf * sinHalf;
        const auto phi0    = 1.0 - phi1;
        const auto phi2    = 4.0 * phi0 * phi1;

        const auto A0 = (1.0 + a1 + a2) * (1.0 + a1 + a2);
        const auto A1 = (1.0 - a1 + a2) * (1.0 - a1 + a2);
        const auto A2 = -4.0 * a2;

        const auto gainSquared = A * A * A * A;    // A*A is the peak gain; this is its square

        const auto B0 = A0;
        const auto R1 = (A0 * phi0 + A1 * phi1 + A2 * phi2) * gainSquared;
        const auto R2 = (-A0 + A1 + 4.0 * (phi0 - phi1) * A2) * gainSquared;
        const auto B2 = (R1 - R2 * phi1 - B0) / (4.0 * phi1 * phi1);
        const auto B1 = R2 + B0 + 4.0 * (phi1 - phi0) * B2;

        const auto rootB0 = std::sqrt (std::max (0.0, B0));
        const auto rootB1 = std::sqrt (std::max (0.0, B1));
        const auto w      = 0.5 * (rootB0 + rootB1);
        const auto b0     = 0.5 * (w + std::sqrt (std::max (0.0, w * w + B2)));

        if (! (b0 > 1.0e-12))
            return {};

        return { b0, 0.5 * (rootB0 - rootB1), -B2 / (4.0 * b0), a1, a2 };
    }

    /** Vicanek's matched two-pole shelf.

        No Q: the design has a fixed slope, which measures as an analog shelf of
        Q = 0.715 — within 1 % of the 0.707 that was our default and the only
        value the agent has any vocabulary for. The Q parameter still exists in
        the tree (a band switched back to a bell needs it), but shelves ignore it
        and the UI disables the control.
    */
    static BiquadCoefficients lowShelfMatched (double sampleRate, double f0, double gainDb)
    {
        if (std::abs (gainDb) < minimumGainDb)
            return {};

        const auto gain = std::pow (10.0, gainDb / 20.0);
        auto       c    = matchedShelf (normalisedFrequency (sampleRate, f0), 1.0 / gain, gain);

        // The core builds the shelf upside down; scaling by the DC gain rights it.
        c.b0 *= gain;
        c.b1 *= gain;
        c.b2 *= gain;

        return c;
    }

    static BiquadCoefficients highShelfMatched (double sampleRate, double f0, double gainDb)
    {
        if (std::abs (gainDb) < minimumGainDb)
            return {};

        const auto gain = std::pow (10.0, gainDb / 20.0);

        return matchedShelf (normalisedFrequency (sampleRate, f0), gain, 1.0 / gain);
    }

    //==========================================================================
    // RBJ cookbook. Kept so the tests can measure the matched designs against
    // them, and because the pass filters and the notch have no cramping problem
    // worth solving.
    //==========================================================================

    static BiquadCoefficients peakRbj (double sampleRate, double f0, double q, double gainDb)
    {
        const auto w0    = omega (sampleRate, f0);
        const auto cosw0 = std::cos (w0);
        const auto alpha = std::sin (w0) / (2.0 * clampQ (q));
        const auto A     = dbToA (gainDb);

        return normalise (1.0 + alpha * A,
                          -2.0 * cosw0,
                          1.0 - alpha * A,
                          1.0 + alpha / A,
                          -2.0 * cosw0,
                          1.0 - alpha / A);
    }

    static BiquadCoefficients lowShelfRbj (double sampleRate, double f0, double q, double gainDb)
    {
        const auto w0     = omega (sampleRate, f0);
        const auto cosw0  = std::cos (w0);
        const auto alpha  = std::sin (w0) / (2.0 * clampQ (q));
        const auto A      = dbToA (gainDb);
        const auto twoSqA = 2.0 * std::sqrt (A) * alpha;

        return normalise (      A * ((A + 1.0) - (A - 1.0) * cosw0 + twoSqA),
                          2.0 * A * ((A - 1.0) - (A + 1.0) * cosw0),
                                A * ((A + 1.0) - (A - 1.0) * cosw0 - twoSqA),
                                    (A + 1.0) + (A - 1.0) * cosw0 + twoSqA,
                          -2.0 *    ((A - 1.0) + (A + 1.0) * cosw0),
                                    (A + 1.0) + (A - 1.0) * cosw0 - twoSqA);
    }

    static BiquadCoefficients highShelfRbj (double sampleRate, double f0, double q, double gainDb)
    {
        const auto w0     = omega (sampleRate, f0);
        const auto cosw0  = std::cos (w0);
        const auto alpha  = std::sin (w0) / (2.0 * clampQ (q));
        const auto A      = dbToA (gainDb);
        const auto twoSqA = 2.0 * std::sqrt (A) * alpha;

        return normalise (       A * ((A + 1.0) + (A - 1.0) * cosw0 + twoSqA),
                          -2.0 * A * ((A - 1.0) + (A + 1.0) * cosw0),
                                 A * ((A + 1.0) + (A - 1.0) * cosw0 - twoSqA),
                                     (A + 1.0) - (A - 1.0) * cosw0 + twoSqA,
                           2.0 *     ((A - 1.0) - (A + 1.0) * cosw0),
                                     (A + 1.0) - (A - 1.0) * cosw0 - twoSqA);
    }

    static BiquadCoefficients highPass (double sampleRate, double f0, double q)
    {
        const auto w0    = omega (sampleRate, f0);
        const auto cosw0 = std::cos (w0);
        const auto alpha = std::sin (w0) / (2.0 * clampQ (q));

        return normalise ( (1.0 + cosw0) * 0.5,
                          -(1.0 + cosw0),
                           (1.0 + cosw0) * 0.5,
                           1.0 + alpha,
                          -2.0 * cosw0,
                           1.0 - alpha);
    }

    static BiquadCoefficients lowPass (double sampleRate, double f0, double q)
    {
        const auto w0    = omega (sampleRate, f0);
        const auto cosw0 = std::cos (w0);
        const auto alpha = std::sin (w0) / (2.0 * clampQ (q));

        return normalise ((1.0 - cosw0) * 0.5,
                           1.0 - cosw0,
                          (1.0 - cosw0) * 0.5,
                           1.0 + alpha,
                          -2.0 * cosw0,
                           1.0 - alpha);
    }

    static BiquadCoefficients notch (double sampleRate, double f0, double q)
    {
        const auto w0    = omega (sampleRate, f0);
        const auto cosw0 = std::cos (w0);
        const auto alpha = std::sin (w0) / (2.0 * clampQ (q));

        return normalise (1.0,
                          -2.0 * cosw0,
                          1.0,
                          1.0 + alpha,
                          -2.0 * cosw0,
                          1.0 - alpha);
    }

    //==========================================================================
    /** Magnitude of this section at a given frequency, as a linear gain factor. */
    double magnitudeAt (double frequencyHz, double sampleRate) const
    {
        const auto w = omega (sampleRate, frequencyHz);
        const std::complex<double> z = std::polar (1.0, -w);   // e^(-jw)
        const auto zz = z * z;

        const auto numerator   = b0 + b1 * z + b2 * zz;
        const auto denominator = 1.0 + a1 * z + a2 * zz;

        const auto denomAbs = std::abs (denominator);

        return denomAbs > 1.0e-12 ? std::abs (numerator) / denomAbs : 0.0;
    }

    /** Magnitude of this section at a given frequency, in decibels. */
    double magnitudeDbAt (double frequencyHz, double sampleRate) const
    {
        const auto mag = magnitudeAt (frequencyHz, sampleRate);

        return 20.0 * std::log10 (std::max (mag, 1.0e-9));
    }

private:
    static constexpr double pi = 3.14159265358979323846;

    /** Below this the matched formulas are ill-conditioned (they divide by
        differences that vanish at unity gain) and the filter is inaudible and
        invisible anyway, so return a transparent section instead.
    */
    static constexpr double minimumGainDb = 1.0e-4;

    static double omega (double sampleRate, double frequencyHz)
    {
        // Keep strictly below Nyquist: the cookbook formulas degenerate at w0 = pi.
        const auto nyquist = sampleRate * 0.5;
        const auto f       = std::clamp (frequencyHz, 1.0, nyquist * 0.999);

        return 2.0 * pi * f / sampleRate;
    }

    /** Frequency as a fraction of Nyquist, which is how the shelf fit is posed. */
    static double normalisedFrequency (double sampleRate, double frequencyHz)
    {
        return omega (sampleRate, frequencyHz) / pi;
    }

    static double clampQ (double q)       { return std::max (q, 0.025); }
    static double dbToA  (double gainDb)  { return std::pow (10.0, gainDb / 40.0); }

    /** Pole pair placed by mapping the analog poles through z = e^(sT), which is
        exact for the pole positions and is what stops the shape cramping. Returns
        (a1, a2).
    */
    static std::pair<double, double> matchedPoles (double w0, double qPole)
    {
        const auto zeta  = 1.0 / (2.0 * std::max (qPole, 0.025));
        const auto decay = std::exp (-zeta * w0);

        const auto a1 = zeta <= 1.0
                      ? -2.0 * decay * std::cos  (std::sqrt (std::max (0.0, 1.0 - zeta * zeta)) * w0)
                      : -2.0 * decay * std::cosh (std::sqrt (std::max (0.0, zeta * zeta - 1.0)) * w0);

        return { a1, decay * decay };
    }

    /** Vicanek's matched two-pole shelf, fitted at three frequencies (Nyquist and
        the two empirically chosen probe points f1 and f2). Builds a shelf that
        goes from gain 1 at DC to `gain` at Nyquist; the low shelf is this filter
        inverted and rescaled.
    */
    static BiquadCoefficients matchedShelf (double f, double gain, double gainInverse)
    {
        const auto f4 = f * f * f * f;

        const auto nyquistGain = (f4 + gain) / (f4 + gainInverse);

        const auto f1   = f / std::sqrt (0.160 + 1.543 * f * f);
        const auto f1p4 = f1 * f1 * f1 * f1;
        const auto h1   = (f4 + f1p4 * gain) / (f4 + f1p4 * gainInverse);
        const auto phi1 = std::sin (0.5 * pi * f1) * std::sin (0.5 * pi * f1);

        const auto f2   = f / std::sqrt (0.947 + 3.806 * f * f);
        const auto f2p4 = f2 * f2 * f2 * f2;
        const auto h2   = (f4 + f2p4 * gain) / (f4 + f2p4 * gainInverse);
        const auto phi2 = std::sin (0.5 * pi * f2) * std::sin (0.5 * pi * f2);

        const auto d1  = (h1 - 1.0) * (1.0 - phi1);
        const auto c11 = -phi1 * d1;
        const auto c12 = phi1 * phi1 * (nyquistGain - h1);

        const auto d2  = (h2 - 1.0) * (1.0 - phi2);
        const auto c21 = -phi2 * d2;
        const auto c22 = phi2 * phi2 * (nyquistGain - h2);

        const auto determinant = c11 * c22 - c12 * c21;

        if (std::abs (determinant) < 1.0e-30 || std::abs (c12) < 1.0e-30)
            return {};

        const auto alpha = (c22 * d1 - c12 * d2) / determinant;

        const auto denominatorTerm = (d1 - c11 * alpha) / c12;
        const auto numeratorTerm   = nyquistGain * denominatorTerm;

        if (denominatorTerm < 0.0 || numeratorTerm < 0.0)
            return {};

        const auto denominatorQuad = 0.25 * (alpha - denominatorTerm);
        const auto numeratorQuad   = 0.25 * (alpha - numeratorTerm);

        const auto v = 0.5 * (1.0 + std::sqrt (denominatorTerm));
        const auto w = 0.5 * (1.0 + std::sqrt (numeratorTerm));

        const auto a0 = 0.5 * (v + std::sqrt (std::max (0.0, v * v + denominatorQuad)));

        if (! (a0 > 1.0e-12))
            return {};

        const auto a0Inverse = 1.0 / a0;

        const auto b0 = 0.5 * (w + std::sqrt (std::max (0.0, w * w + numeratorQuad))) * a0Inverse;

        if (! (std::abs (b0) > 1.0e-12))
            return {};

        return { b0,
                 (1.0 - w) * a0Inverse,
                 -0.25 * numeratorQuad / b0 * a0Inverse * a0Inverse,
                 (1.0 - v) * a0Inverse,
                 -0.25 * denominatorQuad * a0Inverse * a0Inverse };
    }

    static BiquadCoefficients normalise (double b0_, double b1_, double b2_,
                                         double a0_, double a1_, double a2_)
    {
        if (std::abs (a0_) < 1.0e-12)
            return {};

        const auto inv = 1.0 / a0_;

        return { b0_ * inv, b1_ * inv, b2_ * inv, a1_ * inv, a2_ * inv };
    }
};

//==============================================================================
/** One biquad section for one channel. Transposed Direct Form II: two state
    variables, no allocation, no branching in the sample loop.
*/
class Biquad
{
public:
    void setCoefficients (const BiquadCoefficients& newCoefficients) noexcept
    {
        coefficients = newCoefficients;
    }

    const BiquadCoefficients& getCoefficients() const noexcept { return coefficients; }

    void reset() noexcept { s1 = 0.0; s2 = 0.0; }

    inline float processSample (float input) noexcept
    {
        const double x = static_cast<double> (input);

        const double y = coefficients.b0 * x + s1;

        s1 = coefficients.b1 * x - coefficients.a1 * y + s2;
        s2 = coefficients.b2 * x - coefficients.a2 * y;

        return static_cast<float> (y);
    }

private:
    BiquadCoefficients coefficients;
    double s1 = 0.0, s2 = 0.0;
};

} // namespace aa::dsp
