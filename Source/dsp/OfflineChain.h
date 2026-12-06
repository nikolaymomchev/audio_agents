#pragma once

/*
    The chain as the plugin runs it, over a buffer, offline: the EQ curve and
    then the dynamics processor, each from reset, so a measurement at any point
    in the chain is computed from the captured audio rather than stored.

    One implementation, used by the plugin's own measurement and by the probes
    and the restore battery. "What the agent is told", "what the plugin would do"
    and "what is scored" have to be one code path, or a pass can be a
    disagreement between two renderers.
*/

#include <array>

#include <juce_audio_basics/juce_audio_basics.h>

#include "Biquad.h"
#include "CompressorModule.h"
#include "EqModule.h"
#include "OfflineAnalysis.h"

namespace aa::dsp
{

/** Runs the EQ curve over a buffer in place, from reset: a static curve, no
    parameter glide, which is what an offline pass over a held window means.
*/
void renderEq (juce::AudioBuffer<float>&, const std::array<BandSettings, EqModule::numBands>&, double sampleRate);

/** The curve's gain at one frequency: every enabled band's magnitude summed,
    from the same coefficients the audio runs through.
*/
inline double curveDbAt (const std::array<BandSettings, EqModule::numBands>& bands, double hz, double sampleRate)
{
    double db = 0.0;

    for (const auto& band : bands)
        if (band.enabled)
            db += BiquadCoefficients::make (band.type, sampleRate, band.frequencyHz, band.q, band.gainDb)
                      .magnitudeDbAt (hz, sampleRate);

    return db;
}

/** What the dynamics pass did to the window, measured either side of it rather
    than read off its own gain trace.
*/
struct DynamicsPass
{
    LoudnessDescriptors before, after;
    float deepestGainChangeDb = 0.0f;
    float workingPercent      = 0.0f;
    int   blocks              = 0;
};

/** Runs the dynamics processor over a buffer in place, in five-millisecond
    blocks - the module's meter is per block, so the block length is the
    resolution of the statistics. `measure` off skips the two loudness passes
    either side, for a caller that only wants the audio.
*/
DynamicsPass renderDynamics (juce::AudioBuffer<float>&, const CompressorSettings&, double sampleRate, bool measure = true);

} // namespace aa::dsp
