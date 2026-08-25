#include "CompressorModule.h"

#include <algorithm>
#include <cmath>

namespace aa::dsp
{

namespace
{
    /** One-pole coefficient for a time constant in seconds. A zero or negative
        time means "instant", which is what an attack of 0 ms should do.
    */
    float onePoleCoefficient (float seconds, double sampleRate)
    {
        if (seconds <= 0.0f || sampleRate <= 0.0)
            return 1.0f;

        return 1.0f - std::exp (-1.0f / (seconds * static_cast<float> (sampleRate)));
    }

    /** How far the release stretches when the compressor has been working hard,
        and the depth of reduction that counts as "hard".

        Three times slower at 6 dB of sustained reduction is in the region of what
        an opto or a bus compressor does, and it is the difference between a
        release that breathes on a sustained note and one that does not. The two
        numbers are a starting point to be adjusted by ear.
    */
    constexpr float programDependence = 2.0f;
    constexpr float sustainReferenceDb = 6.0f;

    /** The slow average tracks over about half a second: long enough that a snare
        hit does not count as sustained, short enough to follow a phrase.
    */
    constexpr float sustainSeconds = 0.5f;
}

//==============================================================================
float CompressorModule::computeReductionDb (float inputDb, const CompressorSettings& settings)
{
    const auto ratio = std::max (settings.ratio, 1.0f);

    // A ratio of exactly 1:1 is a compressor that does nothing, and the slope
    // term below is zero there anyway - but taking the early exit keeps a knee
    // of zero from reaching the division.
    if (ratio <= 1.0f)
        return 0.0f;

    const auto slope     = 1.0f / ratio - 1.0f;      // negative: this is a reduction
    const auto knee      = std::max (settings.kneeDb, 0.0f);
    const auto overshoot = inputDb - settings.thresholdDb;

    if (knee <= 0.0f)
        return overshoot > 0.0f ? slope * overshoot : 0.0f;

    // Below the knee entirely.
    if (2.0f * overshoot < -knee)
        return 0.0f;

    // Inside it: a quadratic that leaves the curve continuous in value and in
    // slope at both ends, which is what stops a soft knee from being audible as a
    // corner rather than a curve.
    if (2.0f * std::abs (overshoot) <= knee)
    {
        const auto x = overshoot + knee * 0.5f;
        return slope * x * x / (2.0f * knee);
    }

    return slope * overshoot;
}

//==============================================================================
void CompressorModule::prepare (double newSampleRate, int numChannels)
{
    sampleRate     = newSampleRate > 0.0 ? newSampleRate : 44100.0;
    activeChannels = std::clamp (numChannels, 1, maxChannels);

    constexpr double parameterRampSeconds = 0.05;   // agent and hand moves glide
    constexpr double mixRampSeconds       = 0.02;   // enable/disable stays click-free

    thresholdDb.reset (sampleRate, parameterRampSeconds);
    makeupGain .reset (sampleRate, parameterRampSeconds);
    mix        .reset (sampleRate, mixRampSeconds);

    thresholdDb.setCurrentAndTargetValue (target.thresholdDb);
    makeupGain .setCurrentAndTargetValue (juce::Decibels::decibelsToGain (target.makeupDb));
    mix        .setCurrentAndTargetValue (target.enabled ? 1.0f : 0.0f);

    needsSidechainUpdate = true;

    updateDerivedValues();
    reset();
}

void CompressorModule::reset()
{
    currentReductionDb = 0.0f;
    sustainDb          = 0.0f;

    lastReductionDb.store (0.0f, std::memory_order_relaxed);

    for (auto& filter : sidechainFilters)
        filter.reset();
}

void CompressorModule::setSettings (const CompressorSettings& settings)
{
    if (! juce::approximatelyEqual (settings.sidechainHpHz, target.sidechainHpHz))
        needsSidechainUpdate = true;

    // Coming back from disabled, start from an open gain rather than from
    // whatever reduction was in flight when it was switched off.
    if (! target.enabled && settings.enabled)
    {
        currentReductionDb = 0.0f;
        sustainDb          = 0.0f;
    }

    target = settings;

    thresholdDb.setTargetValue (settings.thresholdDb);
    makeupGain .setTargetValue (juce::Decibels::decibelsToGain (settings.makeupDb));
    mix        .setTargetValue (settings.enabled ? 1.0f : 0.0f);

    updateDerivedValues();
}

void CompressorModule::updateDerivedValues()
{
    attackCoefficient  = onePoleCoefficient (target.attackMs  * 0.001f, sampleRate);
    sustainCoefficient = onePoleCoefficient (sustainSeconds,            sampleRate);

    /*
        The release stretches with how hard the compressor has been working. The
        scale is recomputed here rather than per sample: sustainDb moves over half
        a second, so a sub-block of 32 samples cannot have taken it anywhere
        interesting.
    */
    const auto sustained    = std::clamp (sustainDb / sustainReferenceDb, 0.0f, 1.0f);
    const auto releaseScale = 1.0f + programDependence * sustained;

    releaseCoefficient = onePoleCoefficient (target.releaseMs * 0.001f * releaseScale, sampleRate);

    if (needsSidechainUpdate)
    {
        // Below 20 Hz there is nothing to remove that the detector cares about, so
        // the filter is skipped entirely rather than run at unity.
        sidechainActive      = target.sidechainHpHz >= 20.0f;
        sidechainFrequencyHz = target.sidechainHpHz;

        if (sidechainActive)
        {
            const auto coefficients = BiquadCoefficients::make (BandType::highPass,
                                                                sampleRate,
                                                                sidechainFrequencyHz,
                                                                0.707,
                                                                0.0);

            for (auto& filter : sidechainFilters)
                filter.setCoefficients (coefficients);
        }

        needsSidechainUpdate = false;
    }
}

//==============================================================================
void CompressorModule::process (juce::AudioBuffer<float>& buffer)
{
    const int numSamples  = buffer.getNumSamples();
    const int numChannels = std::min (buffer.getNumChannels(), activeChannels);

    if (numSamples <= 0 || numChannels <= 0)
        return;

    const bool silent = mix.getCurrentValue() <= 0.0f && ! mix.isSmoothing();

    if (silent)
    {
        // Disabled and settled. The ramps still advance so they do not lag once
        // the module comes back, and the meter reads open rather than holding the
        // last reduction from before it was switched off.
        thresholdDb.skip (numSamples);
        makeupGain .skip (numSamples);
        mix        .skip (numSamples);

        currentReductionDb = 0.0f;
        sustainDb          = 0.0f;

        lastReductionDb.store (0.0f, std::memory_order_relaxed);
        return;
    }

    auto deepestReduction = 0.0f;

    for (int start = 0; start < numSamples; start += subBlockSize)
    {
        const int blockLength = std::min (subBlockSize, numSamples - start);

        // The release coefficient depends on sustainDb, which the previous
        // sub-block moved, so the derived values are refreshed as we go.
        updateDerivedValues();

        auto settings = target;
        settings.thresholdDb = thresholdDb.skip (blockLength);

        const auto makeup = makeupGain.skip (blockLength);

        // One reduction is applied to every channel, so the dry/wet ramp is walked
        // once per sample here and the shared one is advanced at the end.
        auto mixRamp = mix;

        for (int i = 0; i < blockLength; ++i)
        {
            const auto index = start + i;

            //--- detector: the louder channel, high-passed if asked ------------
            auto detector = 0.0f;

            for (int channel = 0; channel < numChannels; ++channel)
            {
                auto sample = buffer.getReadPointer (channel)[index];

                if (sidechainActive)
                    sample = sidechainFilters[static_cast<size_t> (channel)].processSample (sample);

                detector = std::max (detector, std::abs (sample));
            }

            const auto detectorDb = std::max (juce::Decibels::gainToDecibels (detector, detectorFloorDb),
                                              detectorFloorDb);

            //--- gain computer and envelope -----------------------------------
            const auto targetReduction = computeReductionDb (detectorDb, settings);

            // Going down is the attack, coming back up is the release. Comparing
            // the targets rather than the levels is what makes this correct when
            // the threshold itself is moving.
            const auto coefficient = targetReduction < currentReductionDb ? attackCoefficient
                                                                          : releaseCoefficient;

            currentReductionDb += (targetReduction - currentReductionDb) * coefficient;

            sustainDb += (-currentReductionDb - sustainDb) * sustainCoefficient;

            deepestReduction = std::min (deepestReduction, currentReductionDb);

            const auto compressed = juce::Decibels::decibelsToGain (currentReductionDb) * makeup;
            const auto wetAmount  = mixRamp.getNextValue();

            //--- apply, stereo-linked -----------------------------------------
            for (int channel = 0; channel < numChannels; ++channel)
            {
                auto* samples = buffer.getWritePointer (channel);

                const auto dry = samples[index];
                const auto wet = dry * compressed;

                samples[index] = dry + wetAmount * (wet - dry);
            }
        }

        mix.skip (blockLength);
    }

    lastReductionDb.store (deepestReduction, std::memory_order_relaxed);
}

} // namespace aa::dsp
