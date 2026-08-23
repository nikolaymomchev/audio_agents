#pragma once

#include <array>
#include <juce_core/juce_core.h>

namespace aa::agent
{

/*
    What the plugin tells the model about the sound.

    Provider-neutral, and deliberately not the analyser's own type: the display
    works in forty-eight bands because it is drawing a curve, and the model works
    in ten because it is being asked whether there is too much at 250 Hz. Folding
    happens here, on numbers, so it can be tested without an audio device.

    Nothing in this file knows what a request looks like. Turning a snapshot into
    prompt text is the last function in it; turning that text into a message is
    SystemPrompt's job.
*/
struct AnalysisSnapshot
{
    /** Octave bands from 31 Hz to 16 kHz - the resolution the tools can act on.
        More numbers would cost tokens to say the same thing less clearly.
    */
    static constexpr int numBands = 10;

    std::array<float, numBands> bandLevelsDb {};

    float crestDb             = 0.0f;
    float shortTermLufs       = -70.0f;
    float transientsPerSecond = 0.0f;

    /** False when the host is not passing audio. Everything above is meaningless
        then, and the model has to be told that rather than shown a floor.
    */
    bool hasSignal = false;

    /** Centre of a report band: 31, 63, 125 ... 16k. */
    static float bandCentreHz (int index);

    /** How the band is written in the table: "31Hz", "63", "1k", "16k". */
    static juce::String bandLabel (int index);
};

//==============================================================================
/** Folds a geometrically spaced set of display bands into the ten report bands.

    `levelsDb` is the analyser's own array, `count` long, spanning `lowestHz` to
    `highestHz` with centres at the midpoint of each geometric step - the layout
    `dsp::SpectrumAnalyser::getBandCentreHz` produces. Levels are averaged as
    power rather than as decibels, so a band that straddles a peak and a null
    reports what it holds instead of the average of two logarithms.
*/
std::array<float, AnalysisSnapshot::numBands> foldToReportBands (const float* levelsDb,
                                                                 int   count,
                                                                 float lowestHz,
                                                                 float highestHz);

/** The table that goes in the request, roughly a hundred tokens:

    ```
    Spectrum (dB FS, 3 s avg, post-EQ): 31Hz -34 | 63 -28 | ... | 16k -38
    Crest 12.4 dB | Short-term -14.2 LUFS | Transients 4.2/s
    ```

    When nothing is playing it says so in one line instead, because a model shown
    a floor of -100 dB will describe a silent track as a dark mix.
*/
juce::String describeAnalysis (const AnalysisSnapshot&, const juce::String& whereLabel);

} // namespace aa::agent
