#pragma once

/*
    Synthesised test material, shared by CalibrationProbe and RestoreTests.

    Deterministic: the same seed every run, so a difference between two runs is
    the thing under test changing rather than the noise changing under it. The
    generators were CalibrationProbe's own until the restore battery needed the
    same clips as references; a second copy would have been a second place for
    the seed, the stereo offset or the hit envelope to drift.

    Everything is in dB FS of sample peak and takes its sample rate and length as
    arguments, because the corpus clips the battery also scores arrive at 44.1 kHz
    (and 16 kHz for the bass stems) while the probe has always run at 48.
*/

#include <cmath>

#include <juce_audio_basics/juce_audio_basics.h>

#include "dsp/Biquad.h"

namespace aa::tests::material
{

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
inline void applyShape (juce::AudioBuffer<float>& buffer, double sampleRate, dsp::BandType type,
                        float frequencyHz, float q, float gainDb)
{
    const auto coefficients = dsp::BiquadCoefficients::make (type, sampleRate, frequencyHz, q, gainDb);

    for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
    {
        dsp::Biquad filter;
        filter.setCoefficients (coefficients);

        auto* samples = buffer.getWritePointer (channel);

        for (int i = 0; i < buffer.getNumSamples(); ++i)
            samples[i] = filter.processSample (samples[i]);
    }
}

inline void normaliseToPeak (juce::AudioBuffer<float>& buffer, float peakLevelDb)
{
    buffer.applyGain (juce::Decibels::decibelsToGain (peakLevelDb)
                        / juce::jmax (1.0e-6f, buffer.getMagnitude (0, buffer.getNumSamples())));
}

inline juce::AudioBuffer<float> makeSteadyNoise (double sampleRate, double seconds, float peakLevelDb)
{
    const auto numSamples = static_cast<int> (sampleRate * seconds);

    juce::AudioBuffer<float> buffer (2, numSamples);
    Noise noise;

    for (int i = 0; i < numSamples; ++i)
    {
        const auto sample = noise.pink();

        buffer.setSample (0, i, sample);
        buffer.setSample (1, i, sample * 0.97f);   // not mono, but not wide either
    }

    normaliseToPeak (buffer, peakLevelDb);
    return buffer;
}

/** Bursts with a decay, and a floor between them: a drum-loop shape. A high
    crest factor, a countable transient rate, and - with `floorDb` up - the
    bleed a gate is asked to remove.
*/
inline juce::AudioBuffer<float> makeHits (double sampleRate, double seconds, float peakLevelDb,
                                          float floorDb, double hitsPerSecond, float decaySeconds)
{
    const auto numSamples = static_cast<int> (sampleRate * seconds);

    juce::AudioBuffer<float> buffer (2, numSamples);
    Noise noise;

    const auto period = static_cast<int> (sampleRate / hitsPerSecond);
    const auto decay  = static_cast<float> (std::exp (-1.0 / (sampleRate * decaySeconds)));
    const auto floor  = juce::Decibels::decibelsToGain (floorDb);

    auto envelope = 0.0f;

    for (int i = 0; i < numSamples; ++i)
    {
        if (i % period == 0)
            envelope = 1.0f;

        const auto sample = noise.pink() * (envelope + floor);

        buffer.setSample (0, i, sample);
        buffer.setSample (1, i, sample * 0.97f);

        envelope *= decay;
    }

    normaliseToPeak (buffer, peakLevelDb);
    return buffer;
}

/** Every other `sectionSeconds` attenuated by `stepDb`: a verse against a chorus
    rather than a fade. The only synthetic shape with a loudness range worth
    measuring - a pattern that repeats identically has none, however percussive.
*/
inline void stepSections (juce::AudioBuffer<float>& buffer, double sampleRate,
                          double sectionSeconds, float stepDb)
{
    const auto sectionLength = static_cast<int> (sampleRate * sectionSeconds);

    for (int start = 0; start < buffer.getNumSamples(); start += sectionLength)
    {
        const auto length = juce::jmin (sectionLength, buffer.getNumSamples() - start);

        if ((start / sectionLength) % 2 == 1)
            buffer.applyGain (start, length, juce::Decibels::decibelsToGain (stepDb));
    }
}

//==============================================================================
/*
    The named clean sources an item can declare as `"source": "synthetic"`.

    These are references, not defects: a defect is a Degradation applied on top.
    "pink" at -6 dB is what the mud and air cases were cut from, "hits" is the
    drum-loop shape, and they are named here so eval/items.json and the C++ agree
    on what "synthetic:hits" means.
*/
inline bool makeSynthetic (const juce::String& name, double sampleRate, double seconds,
                           juce::AudioBuffer<float>& out)
{
    if (name == "pink")        { out = makeSteadyNoise (sampleRate, seconds, -6.0f);  return true; }
    if (name == "pink_quiet")  { out = makeSteadyNoise (sampleRate, seconds, -12.0f); return true; }
    if (name == "hits")        { out = makeHits (sampleRate, seconds, -6.0f, -60.0f, 2.0, 0.12f); return true; }
    if (name == "hits_bled")   { out = makeHits (sampleRate, seconds, -6.0f, -26.0f, 2.0, 0.10f); return true; }

    return false;
}

} // namespace aa::tests::material
