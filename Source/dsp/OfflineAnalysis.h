#pragma once

#include <array>

#include <juce_audio_basics/juce_audio_basics.h>

#include "SpectrumAnalyser.h"

namespace aa::dsp
{

/*
    Measures a window of captured audio in one pass.

    The streaming analyser next door exists to draw a curve: it is ballistic, it
    only knows the present, and it forgets a stopped transport in a fifth of a
    second. Everything the agent is told comes from here instead, over a window of
    audio that is held rather than watched - which is what makes it possible to
    answer "what does this sound like" about a part that finished playing a minute
    ago, and to answer it again through a different EQ curve without replaying a
    note.

    Message thread. A ten second window is a few million multiply-adds, which is
    nothing once per turn and far too much per audio block.
*/
struct WindowAnalysis
{
    static constexpr int numBands = SpectrumAnalyser::numBands;

    /** Per band, across the window: the average level and the loudest single
        frame. The pair is what says "the low end swings" without sending four
        separate tables to say it.
    */
    std::array<float, numBands> averageDb {};
    std::array<float, numBands> peakDb    {};

    /** Peak-to-RMS over the whole window, unweighted. */
    float crestDb = 0.0f;

    /** K-weighted per BS.1770-4, channel powers summed as the standard says, over
        the whole window rather than a 3 s sub-window - so it is the loudness of
        the take, ungated.
    */
    float loudnessLufs = -70.0f;

    /** Fast-envelope crossings per second: dense on a drum loop, near zero on a
        sustained pad. A description of texture, not of instrument.
    */
    float transientsPerSecond = 0.0f;

    float seconds = 0.0f;

    /** False when there was nothing to measure - no audio, or a window so short
        that a single FFT frame does not fit.
    */
    bool valid = false;

    /** Below the standard's absolute gate: as close to "nothing" as a loudness
        meter gets.
    */
    static constexpr float silenceLufs = -70.0f;
};

/** Analyses a captured window. `buffer` is expected to hold one or two channels
    of the audio as it played.
*/
WindowAnalysis analyseWindow (const juce::AudioBuffer<float>& buffer, double sampleRate);

} // namespace aa::dsp
