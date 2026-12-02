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

    /** How the level moves over time, which is the half of the picture a spectrum
        cannot show. See LoudnessDescriptors below.
    */
    float plrDb           = 0.0f;
    float psrDb           = 0.0f;
    float loudnessRangeLu = 0.0f;
    bool  hasLoudnessRange = false;
};

//==============================================================================
/*
    The standard descriptors of how a level moves over time, which is what a
    dynamics processor changes and what a gain-reduction reading cannot say.

    A gain reduction figure describes the processor: how far it pushed, and for
    how long. It says nothing about what the signal became, which is the only
    thing anyone actually wants to know - and it is a famously misleading
    instrument even for someone who can hear the result, because it reads on peaks
    while the ear judges the average.

    These describe the signal instead, and they are standard rather than invented,
    so they carry published thresholds a model can reason against rather than raw
    decibels with no scale:

      PLR   peak to integrated loudness, over the whole window. The macro
            dynamics: how far the loudest moment sits above the average level.

      PSR   peak to short-term loudness, measured over the loudest three seconds.
            The modern crest factor. Above about 8 dB is healthy; below 5 or 6 the
            transients have gone and the material is squashed.

      LRA   EBU R128's loudness range: the spread between the 10th and 95th
            percentile of short-term loudness, gated. This is the one that answers
            "did it get more even", which is what compression is for.
*/
struct LoudnessDescriptors
{
    float peakDbFs      = -100.0f;
    float loudnessLufs  = -70.0f;
    float plrDb         = 0.0f;
    float psrDb         = 0.0f;

    /** Peak to RMS, on the same footing as the three above: the same
        max-across-channels peak and the same unit-weight channel sum, differing
        from PLR only in that it is not K-weighted.

        It used to be measured off a mono mixdown while PLR and PSR were measured
        off the two-channel sum, which made them two numbers on two scales that
        looked comparable and were not - about 3 dB apart on correlated material
        and further apart on decorrelated material, since averaging two channels
        drops the RMS more than it drops the peak. The model was told a crest and
        a PSR in one table and invited to reason across both.

        The cost of agreement is that a sine no longer reads the textbook 3 dB -
        the channel sum puts it at 0 - so this is a comparative number, not one
        to check against published figures. PSR is the one carrying thresholds.
    */
    float crestDb       = 0.0f;

    /** Percentiles need a population. EBU had to publish a supplement for short
        programmes for exactly this reason, so a range measured over a handful of
        blocks is not reported at all rather than reported badly.
    */
    float loudnessRangeLu = 0.0f;
    bool  hasRange        = false;

    bool valid = false;
};

/** Measures the descriptors above over a window. No FFT: this is loudness and
    level statistics only, so it is cheap enough to run twice - once either side
    of the dynamics processor - to say what the processing did.
*/
LoudnessDescriptors measureLoudness (const juce::AudioBuffer<float>&, double sampleRate);

/** Analyses a captured window. `buffer` is expected to hold one or two channels
    of the audio as it played.
*/
WindowAnalysis analyseWindow (const juce::AudioBuffer<float>& buffer, double sampleRate);

} // namespace aa::dsp
