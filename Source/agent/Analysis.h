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

    Every band carries two levels - the average across the captured window and the
    loudest single frame in it. One number cannot tell a steady pad from a bass
    line that only lands on beats, and four separate tables cost four times the
    tokens to say what a pair of numbers says.

    Nothing in this file knows what a request looks like.
*/
struct AnalysisSnapshot
{
    /** Octave bands from 31 Hz to 16 kHz - the resolution the tools can act on.
        More numbers would cost tokens to say the same thing less clearly.
    */
    static constexpr int numBands = 10;

    std::array<float, numBands> averageDb {};
    std::array<float, numBands> peakDb    {};

    float crestDb             = 0.0f;
    float loudnessLufs        = -70.0f;
    float transientsPerSecond = 0.0f;

    /** How the level moves over time, at whichever point this was measured.

        A spectrum says what frequencies are there; these say whether the level
        sits still or swings, which is the question a dynamics processor answers
        and the one a band table cannot. They are the standard descriptors rather
        than invented ones, so they carry published thresholds - PSR above about 8
        is healthy, below 5 or 6 is squashed - instead of being decibels with no
        scale attached. See dsp::LoudnessDescriptors.
    */
    float plrDb            = 0.0f;
    float psrDb            = 0.0f;
    float loudnessRangeLu  = 0.0f;
    bool  hasLoudnessRange = false;

    /** What the dynamics processor did to this window, measured either side of
        it. Only an output measurement carries it, and only while the processor is
        switched on.

        Before and after rather than a gain reduction figure, because gain
        reduction describes the processor and not the signal: it says how hard the
        thing pushed, never whether the result got more even. That is the question
        compression exists to answer, and `rangeBefore` against `rangeAfter` is the
        number that answers it.

        The gain change is kept as one supporting number - the deepest it went, and
        how much of the window it was working over - because "it never engaged" and
        "it engaged constantly" are worth telling apart and the before/after pair
        alone cannot.
    */
    struct DynamicsEffect
    {
        bool  measured = false;

        float psrBefore = 0.0f, psrAfter = 0.0f;
        float loudnessBefore = 0.0f, loudnessAfter = 0.0f;

        float rangeBefore = 0.0f, rangeAfter = 0.0f;
        bool  hasRange    = false;

        float deepestGainChangeDb = 0.0f;
        float workingPercent      = 0.0f;
    };

    DynamicsEffect dynamics;

    /** How much audio the measurement covers, and how long ago it stopped. While
        the transport is rolling the age is zero and `isLive` is true.
    */
    float capturedSeconds     = 0.0f;
    float secondsSinceCapture = 0.0f;
    bool  isLive              = false;

    /** False when nothing has been captured - no transport has rolled since the
        plugin was loaded. Everything above is meaningless then, and the model has
        to be told that rather than shown a floor.
    */
    bool hasAudio = false;

    /** Centre of a report band: 31, 63, 125 ... 16k. */
    static float bandCentreHz (int index);

    /** How the band is written in the table: "31Hz", "63", "1k", "16k". */
    static juce::String bandLabel (int index);
};

//==============================================================================
/** Where in the chain a measurement is taken.

    The chain is EQ then dynamics, so these are the only three places worth
    asking about, and naming them is what stops the model reading a post-EQ table
    as the result of a compressor move. `output` is the whole chain: it is what
    the user is listening to, bar the output trim.
*/
enum class MeasurePoint
{
    input = 0,      ///< as it arrived, before this plugin touched it
    preDynamics,    ///< through the EQ curve, which is what the dynamics is handed
    output          ///< through both - what the user hears
};

/** How a measurement point is written for the model, in one place so the tool
    description, the per-turn context and the table header cannot disagree.

    `dynamicsEnabled` matters: with the processor switched off the output and the
    pre-dynamics point are the same audio, and saying "post-dynamics" about a
    module that is doing nothing invites the model to read a difference that is
    not there.
*/
juce::String measurementLabel (MeasurePoint, bool dynamicsEnabled);

/** The table that goes in the request, roughly a hundred and fifty tokens:

    ```
    Analysis (post-EQ, 10 s captured 4 s ago)
    Spectrum dB FS, avg/peak: 31Hz -34/-28 | 63 -28/-22 | ... | 16k -38/-33
    Crest 12.4 dB | Loudness -14.2 LUFS | Transients 4.2/s
    ```

    When nothing has been captured it says so in one line instead, because a model
    shown a floor of -100 dB will describe a silent track as a dark mix.
*/
juce::String describeAnalysis (const AnalysisSnapshot&, const juce::String& whereLabel);

/** One line for the plugin's own UI, so the user can see what the agent can see.

    Strictly what the numbers support - bandwidth, tilt, level, texture - and
    never what is playing. The measurements cannot tell a guitar from a synth, and
    a line that guessed would be wrong often enough to destroy trust in the rest
    of it.
*/
juce::String describeCharacter (const AnalysisSnapshot&);

} // namespace aa::agent
