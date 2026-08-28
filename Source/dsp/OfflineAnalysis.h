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

    /** The ten octave bands the agent is actually told about, 31 Hz to 16 kHz.

        Measured straight from the FFT bins rather than folded down from the
        48 display bands above. Folding cannot work at the bottom: a display band
        down there is narrower than a bin is wide, so several of them contain no
        bin at all and sit at the floor, and an octave averaged over them reads
        far below what is playing - at 96 kHz the 63 Hz octave came out empty for
        every possible input. Summing bin power inside the octave's own edges has
        no such holes and is the energy in the octave, which is what the number
        claims to be.
    */
    static constexpr int   numOctaveBands = 10;
    static constexpr float lowestOctaveHz = 31.25f;   // mirrors AnalysisSnapshot::bandCentreHz

    std::array<float, numOctaveBands> octaveAverageDb {};
    std::array<float, numOctaveBands> octavePeakDb    {};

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
