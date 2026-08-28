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
float CompressorModule::computeGainDb (float inputDb, const CompressorSettings& settings)
{
    const auto ratio = std::max (settings.ratio, 0.0f);

    // A ratio of exactly 1:1 does nothing whichever side it is pointed at, and
    // the slope term below is zero there anyway - but taking the early exit keeps
    // a knee of zero from reaching the division.
    if (juce::approximatelyEqual (ratio, 1.0f) || ratio <= 0.0f)
        return 0.0f;

    const auto actsOnQuiet = settings.actsOn == DynamicsTarget::quiet;

    /*
        Everything below is written in terms of `distance`: how far into the
        processed region the input is, positive inside it and negative outside,
        whichever side of the threshold that region happens to be. That is what
        lets one knee and one slope serve all four quadrants.

        The slope is the gain applied per dB of distance. Above the threshold a
        ratio of r:1 lets 1/r of the overshoot through, so the gain slope is
        1/r - 1. Below it the convention is the other way up - an expander marked
        4:1 sends a signal 1 dB below the threshold to 4 dB below - so the output
        slope is r and the gain slope is 1 - r, in distance terms.
    */
    const auto overshoot = inputDb - settings.thresholdDb;
    const auto distance  = actsOnQuiet ? -overshoot : overshoot;
    const auto slope     = actsOnQuiet ? 1.0f - ratio : 1.0f / ratio - 1.0f;

    const auto knee  = std::max (settings.kneeDb, 0.0f);
    const auto range = std::max (settings.rangeDb, 0.0f);

    /*
        The range is symmetrical, but the two directions are not equally safe. A
        60 dB default is "no limit" for anything pulling gain down, and that is
        the right default for a compressor - but the same number pointed upward is
        a monitor hazard: an upward expander at 0.1:1 has a slope of +9 dB per dB,
        so a signal 10 dB above its threshold asks for +90, and 60 dB of boost
        before makeup and output trim is not a setting anyone reached for on
        purpose. Boost is capped separately, at the most any one move should be
        able to add.
    */
    constexpr float maximumBoostDb = 24.0f;

    const auto boostCeiling = std::min (range, maximumBoostDb);
    const auto limited      = [range, boostCeiling] (float gainDb)
                              { return std::clamp (gainDb, -range, boostCeiling); };

    if (knee <= 0.0f)
        return distance > 0.0f ? limited (slope * distance) : 0.0f;

    // Outside the knee entirely, on the untouched side.
    if (2.0f * distance < -knee)
        return 0.0f;

    // Inside it: a quadratic that leaves the curve continuous in value and in
    // slope at both ends, which is what stops a soft knee from being audible as a
    // corner rather than a curve.
    if (2.0f * std::abs (distance) <= knee)
    {
        const auto x = distance + knee * 0.5f;
        return limited (slope * x * x / (2.0f * knee));
    }

    return limited (slope * distance);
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
    currentGainDb = 0.0f;
    sustainDb     = 0.0f;

    lastGainChangeDb.store (0.0f, std::memory_order_relaxed);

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
        currentGainDb = 0.0f;
        sustainDb     = 0.0f;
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
    /*
        The reference is what "working hard" means for the law in force, not a
        fixed 6 dB. Six is right for a compressor, which lives in single figures
        of reduction - but a gate or a downward expander routinely moves thirty
        or sixty, so a fixed reference pins the ratio at 1 forever and the release
        stops being program-dependent at all: every gate would close at three
        times its stated release, always. Scaling with the range the law can
        actually reach keeps the same shape for each quadrant.
    */
    const auto compressing  = target.actsOn == DynamicsTarget::loud && target.ratio >= 1.0f;
    const auto referenceDb  = compressing ? sustainReferenceDb
                                          : juce::jmax (sustainReferenceDb, target.rangeDb * 0.25f);

    const auto sustained    = std::clamp (sustainDb / referenceDb, 0.0f, 1.0f);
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

        currentGainDb = 0.0f;
        sustainDb     = 0.0f;

        lastGainChangeDb.store (0.0f, std::memory_order_relaxed);
        return;
    }

    auto largestGainChange = 0.0f;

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
            const auto targetGainDb = computeGainDb (detectorDb, settings);

            /*
                Which way counts as the attack depends on which side of the
                threshold is being processed, and it is not simply "away from
                unity".

                On the loud side the attack is the processor engaging: the gain
                moving away from 0 dB, down for a compressor and up for an upward
                expander. On the quiet side the gain moving *up* is the attack in
                both readings that matter - a gate's attack is how fast it opens,
                and an upward compressor's attack is how fast it lifts a quiet
                passage. Getting this wrong makes a gate's two time controls swap
                names against every other gate in the world.

                Comparing the targets rather than the levels is what makes this
                correct when the threshold itself is moving.
            */
            const auto attacking = settings.actsOn == DynamicsTarget::quiet
                                       ? targetGainDb > currentGainDb
                                       : std::abs (targetGainDb) > std::abs (currentGainDb);

            const auto coefficient = attacking ? attackCoefficient : releaseCoefficient;

            currentGainDb += (targetGainDb - currentGainDb) * coefficient;

            sustainDb += (std::abs (currentGainDb) - sustainDb) * sustainCoefficient;

            // The meter and the description want the largest move, in whichever
            // direction it went, so this cannot be a plain min().
            if (std::abs (currentGainDb) > std::abs (largestGainChange))
                largestGainChange = currentGainDb;

            const auto compressed = juce::Decibels::decibelsToGain (currentGainDb) * makeup;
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

    lastGainChangeDb.store (largestGainChange, std::memory_order_relaxed);
}

} // namespace aa::dsp
