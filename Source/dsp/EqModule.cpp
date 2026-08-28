#include "EqModule.h"

#include <algorithm>

namespace aa::dsp
{

EqModule::EqModule()
{
    const auto layout = defaultLayout();

    for (int i = 0; i < numBands; ++i)
        bands[static_cast<size_t> (i)].target = layout[static_cast<size_t> (i)];
}

std::array<BandSettings, EqModule::numBands> EqModule::defaultLayout()
{
    std::array<BandSettings, numBands> layout {};

    layout[0] = { false, BandType::highPass,     30.0f,  0.0f, 0.707f };
    layout[1] = { false, BandType::lowShelf,    100.0f,  0.0f, 0.707f };
    layout[2] = { false, BandType::bell,        250.0f,  0.0f, 1.0f   };
    layout[3] = { false, BandType::bell,        800.0f,  0.0f, 1.0f   };
    layout[4] = { false, BandType::bell,       2500.0f,  0.0f, 1.0f   };
    layout[5] = { false, BandType::bell,       6000.0f,  0.0f, 1.0f   };
    layout[6] = { false, BandType::highShelf, 10000.0f,  0.0f, 0.707f };
    layout[7] = { false, BandType::lowPass,   18000.0f,  0.0f, 0.707f };

    return layout;
}

void EqModule::prepare (double newSampleRate, int numChannels)
{
    sampleRate     = newSampleRate > 0.0 ? newSampleRate : 44100.0;
    activeChannels = std::clamp (numChannels, 1, maxChannels);

    constexpr double parameterRampSeconds = 0.05;   // agent and hand moves glide
    constexpr double mixRampSeconds       = 0.02;   // enable/disable stays click-free

    for (auto& band : bands)
    {
        band.frequency.reset (sampleRate, parameterRampSeconds);
        band.gainDb   .reset (sampleRate, parameterRampSeconds);
        band.q        .reset (sampleRate, parameterRampSeconds);
        band.mix      .reset (sampleRate, mixRampSeconds);

        band.frequency.setCurrentAndTargetValue (std::max (band.target.frequencyHz, 10.0f));
        band.gainDb   .setCurrentAndTargetValue (band.target.gainDb);
        band.q        .setCurrentAndTargetValue (std::max (band.target.q, 0.05f));
        band.mix      .setCurrentAndTargetValue (band.target.enabled ? 1.0f : 0.0f);

        band.needsCoefficientUpdate = true;
        band.needsFilterReset       = true;

        for (auto& filter : band.filters)
            filter.reset();
    }
}

void EqModule::reset()
{
    for (auto& band : bands)
    {
        for (auto& filter : band.filters)
            filter.reset();

        band.needsFilterReset = true;
    }
}

void EqModule::setBand (int index, const BandSettings& settings)
{
    if (index < 0 || index >= numBands)
        return;

    auto& band = bands[static_cast<size_t> (index)];

    // A type change swaps the transfer function outright, so the coefficients
    // must be rebuilt even if nothing else moved.
    if (band.target.type != settings.type)
        band.needsCoefficientUpdate = true;

    // Coming back from silent, start from a clean filter state rather than
    // whatever was left in the delay line. The coefficients have to be rebuilt
    // with it: process() skips the smoothers while a band is silent, so a band
    // retuned longer than a ramp ago has already settled and comes back with
    // isSmoothing() false. Without this it fades in still wearing the curve it
    // had when it was switched off.
    if (! band.target.enabled && settings.enabled)
    {
        band.needsFilterReset       = true;
        band.needsCoefficientUpdate = true;
    }

    band.target = settings;

    band.frequency.setTargetValue (std::clamp (settings.frequencyHz, 10.0f, 22000.0f));
    band.gainDb   .setTargetValue (settings.gainDb);
    band.q        .setTargetValue (std::max (settings.q, 0.05f));
    band.mix      .setTargetValue (settings.enabled ? 1.0f : 0.0f);
}

void EqModule::process (juce::AudioBuffer<float>& buffer)
{
    const int numSamples  = buffer.getNumSamples();
    const int numChannels = std::min (buffer.getNumChannels(), activeChannels);

    if (numSamples <= 0 || numChannels <= 0)
        return;

    for (int start = 0; start < numSamples; start += subBlockSize)
    {
        const int blockLength = std::min (subBlockSize, numSamples - start);

        for (auto& band : bands)
        {
            const bool silent = band.mix.getCurrentValue() <= 0.0f && ! band.mix.isSmoothing();

            if (silent)
            {
                // Nothing to do, but the ramps still have to advance in step
                // with the transport or they will lag once the band comes back.
                band.frequency.skip (blockLength);
                band.gainDb   .skip (blockLength);
                band.q        .skip (blockLength);
                band.mix      .skip (blockLength);
                continue;
            }

            if (band.needsFilterReset)
            {
                for (auto& filter : band.filters)
                    filter.reset();

                band.needsFilterReset = false;
            }

            const bool moving = band.frequency.isSmoothing()
                             || band.gainDb   .isSmoothing()
                             || band.q        .isSmoothing();

            const auto frequency = band.frequency.skip (blockLength);
            const auto gainDb    = band.gainDb   .skip (blockLength);
            const auto q         = band.q        .skip (blockLength);

            if (moving || band.needsCoefficientUpdate)
            {
                const auto coefficients = BiquadCoefficients::make (band.target.type,
                                                                    sampleRate,
                                                                    frequency,
                                                                    q,
                                                                    gainDb);

                for (auto& filter : band.filters)
                    filter.setCoefficients (coefficients);

                band.needsCoefficientUpdate = false;
            }

            for (int channel = 0; channel < numChannels; ++channel)
            {
                auto* samples = buffer.getWritePointer (channel, start);

                // Every channel walks the same dry/wet ramp, so take a copy and
                // advance the shared one once afterwards.
                auto mixRamp = band.mix;

                for (int i = 0; i < blockLength; ++i)
                {
                    const auto dry = samples[i];
                    const auto wet = band.filters[static_cast<size_t> (channel)].processSample (dry);

                    samples[i] = dry + mixRamp.getNextValue() * (wet - dry);
                }
            }

            band.mix.skip (blockLength);
        }
    }
}

} // namespace aa::dsp
