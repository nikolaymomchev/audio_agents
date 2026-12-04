#pragma once

/*
    The fake the probes run a turn against: a real window of audio behind it.

    FakeEq answers the three seams with arrays; this replaces its measurement
    with the real thing, so the model is told what OfflineAnalysis makes of
    actual samples, and so a move it makes changes what it is told next. The
    chain here is the same one ApvtsEqAccess runs offline - EQ then dynamics -
    for the same reason: a measurement that could not see the model's own move
    makes the second round of a turn meaningless.

    renderChain is split out because the restore battery scores the same chain
    the model was told about: "what the agent is told" and "what is scored" have
    to be one code path, or a pass can be a disagreement between two renderers.
*/

#include <cmath>

#include "FakeEq.h"
#include "dsp/CompressorModule.h"
#include "dsp/EqModule.h"
#include "dsp/OfflineAnalysis.h"

namespace aa::tests
{

/** The agent's EQ state as EqModule settings. */
inline dsp::BandSettings toBandSettings (const agent::BandState& state)
{
    dsp::BandSettings settings;
    settings.enabled     = state.enabled;
    settings.type        = state.type;
    settings.frequencyHz = state.frequencyHz;
    settings.gainDb      = state.gainDb;
    settings.q           = state.q;

    return settings;
}

/** The agent's dynamics state as CompressorModule settings. */
inline dsp::CompressorSettings toCompressorSettings (const agent::DynamicsState& dynamics)
{
    dsp::CompressorSettings settings;
    settings.enabled       = dynamics.enabled;
    settings.thresholdDb   = dynamics.thresholdDb;
    settings.ratio         = dynamics.ratio;
    settings.attackMs      = dynamics.attackMs;
    settings.releaseMs     = dynamics.releaseMs;
    settings.kneeDb        = dynamics.kneeDb;
    settings.makeupDb      = dynamics.makeupDb;
    settings.sidechainHpHz = dynamics.sidechainHpHz;
    settings.rangeDb       = dynamics.rangeDb;
    settings.actsOn        = dynamics.actsOnQuiet ? dsp::DynamicsTarget::quiet
                                                  : dsp::DynamicsTarget::loud;

    return settings;
}

/** Runs the EQ curve over a buffer in place, from reset: a static curve, no
    parameter glide, which is what an offline pass over a held window means.
*/
inline void renderEq (juce::AudioBuffer<float>& audio, const agent::BandStates& bands, double sampleRate)
{
    dsp::EqModule eq;
    eq.prepare (sampleRate, audio.getNumChannels());

    for (int band = 0; band < dsp::EqModule::numBands; ++band)
        eq.setBand (band, toBandSettings (bands[static_cast<size_t> (band)]));

    eq.reset();
    eq.process (audio);
}

/** What the dynamics pass did to the window, measured either side of it. */
struct DynamicsRender
{
    dsp::LoudnessDescriptors before, after;
    float deepestGainChangeDb = 0.0f;
    float workingPercent      = 0.0f;
    int   blocks              = 0;
};

/** Runs the dynamics processor over a buffer in place, in five-millisecond
    blocks - the module's meter is per block, so the block length is the
    resolution of the statistics. Settings go in before prepare, as everywhere
    else: preparing first would measure the parameter ramp along with the
    envelope.
*/
inline DynamicsRender renderDynamics (juce::AudioBuffer<float>& audio, const dsp::CompressorSettings& settings,
                                      double sampleRate, bool measure = true)
{
    DynamicsRender render;

    // `measure` off skips the two loudness passes either side, for a caller that
    // only wants the audio - the oracle's search renders dozens of candidates.
    if (measure)
        render.before = dsp::measureLoudness (audio, sampleRate);

    dsp::CompressorModule compressor;
    compressor.setSettings (settings);
    compressor.prepare (sampleRate, audio.getNumChannels());
    compressor.reset();

    const auto blockLength = juce::jmax (1, static_cast<int> (sampleRate * 0.005));

    auto working = 0;

    for (int start = 0; start < audio.getNumSamples(); start += blockLength)
    {
        const auto length = juce::jmin (blockLength, audio.getNumSamples() - start);

        juce::AudioBuffer<float> block (audio.getArrayOfWritePointers(), audio.getNumChannels(), start, length);
        compressor.process (block);

        const auto change = compressor.getGainChangeDb();

        ++render.blocks;

        if (std::abs (change) > 0.5f)
            ++working;

        if (std::abs (change) > std::abs (render.deepestGainChangeDb))
            render.deepestGainChangeDb = change;
    }

    if (measure)
        render.after = dsp::measureLoudness (audio, sampleRate);

    render.workingPercent = render.blocks > 0 ? 100.0f * static_cast<float> (working) / static_cast<float> (render.blocks)
                                              : 0.0f;

    return render;
}

/** The whole chain the agent's state describes - EQ, then dynamics if it is
    switched on - over a copy of `material`. The output trim is not included,
    which is why auto-gain can be absolute.
*/
inline juce::AudioBuffer<float> renderChain (const juce::AudioBuffer<float>& material,
                                             const agent::BandStates& bands,
                                             const agent::DynamicsState& dynamics,
                                             double sampleRate,
                                             DynamicsRender* dynamicsRender = nullptr)
{
    juce::AudioBuffer<float> audio;
    audio.makeCopyOf (material, true);

    renderEq (audio, bands, sampleRate);

    if (dynamics.enabled)
    {
        const auto render = renderDynamics (audio, toCompressorSettings (dynamics), sampleRate);

        if (dynamicsRender != nullptr)
            *dynamicsRender = render;
    }

    return audio;
}

//==============================================================================
struct MaterialEq final : FakeEq
{
    juce::AudioBuffer<float> material;
    double                   sampleRate = 48000.0;

    agent::AnalysisSnapshot measureAnalysis (agent::MeasurePoint point) const override
    {
        using agent::MeasurePoint;

        juce::AudioBuffer<float> audio;
        DynamicsRender           render;

        if (point == MeasurePoint::input)
        {
            audio.makeCopyOf (material, true);
        }
        else
        {
            auto chainDynamics = dynamics;
            chainDynamics.enabled = dynamics.enabled && point == MeasurePoint::output;

            audio = renderChain (material, bands, chainDynamics, sampleRate, &render);
        }

        const auto analysis = dsp::analyseWindow (audio, sampleRate);

        agent::AnalysisSnapshot snapshot;

        if (! analysis.valid)
            return snapshot;

        snapshot.hasAudio            = true;
        snapshot.isLive              = true;
        snapshot.capturedSeconds     = analysis.seconds;
        snapshot.secondsSinceCapture = 0.0f;
        snapshot.averageDb           = analysis.octaveAverageDb;
        snapshot.peakDb              = analysis.octavePeakDb;
        snapshot.crestDb             = analysis.crestDb;
        snapshot.loudnessLufs        = analysis.loudnessLufs;
        snapshot.transientsPerSecond = analysis.transientsPerSecond;

        snapshot.plrDb            = analysis.plrDb;
        snapshot.psrDb            = analysis.psrDb;
        snapshot.loudnessRangeLu  = analysis.loudnessRangeLu;
        snapshot.hasLoudnessRange = analysis.hasLoudnessRange;

        if (render.blocks > 0)
        {
            snapshot.dynamics.measured            = true;
            snapshot.dynamics.psrBefore           = render.before.psrDb;
            snapshot.dynamics.psrAfter            = render.after.psrDb;
            snapshot.dynamics.loudnessBefore      = render.before.loudnessLufs;
            snapshot.dynamics.loudnessAfter       = render.after.loudnessLufs;
            snapshot.dynamics.deepestGainChangeDb = render.deepestGainChangeDb;
            snapshot.dynamics.workingPercent      = render.workingPercent;

            if (render.before.hasRange && render.after.hasRange)
            {
                snapshot.dynamics.hasRange    = true;
                snapshot.dynamics.rangeBefore = render.before.loudnessRangeLu;
                snapshot.dynamics.rangeAfter  = render.after.loudnessRangeLu;
            }
        }

        return snapshot;
    }
};

} // namespace aa::tests
