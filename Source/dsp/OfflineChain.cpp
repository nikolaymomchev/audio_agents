#include "OfflineChain.h"

#include <cmath>

namespace aa::dsp
{

void renderEq (juce::AudioBuffer<float>& audio, const std::array<BandSettings, EqModule::numBands>& bands, double sampleRate)
{
    EqModule eq;
    eq.prepare (sampleRate, audio.getNumChannels());

    for (int band = 0; band < EqModule::numBands; ++band)
        eq.setBand (band, bands[static_cast<size_t> (band)]);

    eq.reset();
    eq.process (audio);
}

DynamicsPass renderDynamics (juce::AudioBuffer<float>& audio, const CompressorSettings& settings,
                             double sampleRate, bool measure)
{
    /*
        The same module the audio thread runs, over the same audio, so what the
        model is told about the compression is what the compression did - not a
        second implementation of the gain law that could disagree with it.

        Settings before prepare, deliberately: prepare() seeds the smoothers at
        their targets and setSettings() ramps to them, so preparing first would
        measure a twentieth of a second of parameter glide as though it were the
        processor warming up. That trap is documented in CLAUDE.md.
    */
    DynamicsPass pass;

    // Measured before a sample is touched: this is the half of the answer the
    // gain trace cannot give.
    if (measure)
        pass.before = measureLoudness (audio, sampleRate);

    CompressorModule compressor;
    compressor.setSettings (settings);
    compressor.prepare (sampleRate, audio.getNumChannels());
    compressor.reset();

    /*
        Processed in short blocks because the meter is per block: the module
        reports the largest gain change it applied since it was last asked, so
        the block length is the resolution of these statistics. Five milliseconds
        is short enough that one transient is its own block, and cheap enough that
        a ten second window is two thousand calls.
    */
    const auto blockLength = juce::jmax (1, static_cast<int> (sampleRate * 0.005));

    auto working = 0;

    for (int start = 0; start < audio.getNumSamples(); start += blockLength)
    {
        const auto length = juce::jmin (blockLength, audio.getNumSamples() - start);

        juce::AudioBuffer<float> block (audio.getArrayOfWritePointers(), audio.getNumChannels(), start, length);
        compressor.process (block);

        const auto change = compressor.getGainChangeDb();

        ++pass.blocks;

        // Half a decibel is about where a gain change stops being arithmetic and
        // starts being audible, and it keeps the envelope's tail out of the count.
        if (std::abs (change) > 0.5f)
            ++working;

        if (std::abs (change) > std::abs (pass.deepestGainChangeDb))
            pass.deepestGainChangeDb = change;
    }

    // And after, over the same samples the compressor has just rewritten in place.
    if (measure)
        pass.after = measureLoudness (audio, sampleRate);

    pass.workingPercent = pass.blocks > 0 ? 100.0f * static_cast<float> (working) / static_cast<float> (pass.blocks)
                                          : 0.0f;

    return pass;
}

} // namespace aa::dsp
