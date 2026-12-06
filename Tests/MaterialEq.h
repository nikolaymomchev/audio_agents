#pragma once

/*
    The fake the probes run a turn against: a real window of audio behind it.

    FakeEq answers the access seam with arrays; this replaces its measurement
    with the real thing, so the model is told what OfflineAnalysis makes of
    actual samples, and so a move it makes changes what it is told next. The
    chain is dsp::OfflineChain, the same code ApvtsEqAccess runs, so what the
    agent is told, what the plugin would do and what the battery scores are one
    path.
*/

#include <cmath>

#include "FakeEq.h"
#include "dsp/OfflineAnalysis.h"
#include "dsp/OfflineChain.h"
#include "OfflineSnapshot.h"

namespace aa::tests
{

using DynamicsRender = dsp::DynamicsPass;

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

    dsp::renderEq (audio, bands, sampleRate);

    if (dynamics.enabled)
    {
        const auto render = dsp::renderDynamics (audio, dynamics, sampleRate);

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

        if (! analysis.valid)
            return {};

        return snapshotFrom (analysis, &render);
    }
};

} // namespace aa::tests
