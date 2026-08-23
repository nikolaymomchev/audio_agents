#pragma once

#include <array>
#include <atomic>
#include <vector>

#include <juce_dsp/juce_dsp.h>

#include "Biquad.h"

namespace aa::dsp
{

//==============================================================================
/*
    Turns the signal into numbers.

    Right now those numbers are drawn behind the EQ curve. In stage 3 the same
    numbers get serialised into the agent's prompt — this class is the whole of
    the plugin's "hearing", so it is built to be described as well as displayed.

    Threading: pushBuffer() is called from the audio thread and only writes into
    a lock-free FIFO. All the arithmetic — windowing, FFT, band folding — happens
    in update() on the message thread. If no editor is open, nobody drains the
    FIFO and writes are simply dropped, which is the correct behaviour.
*/
class SpectrumAnalyser
{
public:
    static constexpr int fftOrder        = 11;             // 2048 points
    static constexpr int fftSize         = 1 << fftOrder;
    static constexpr int hopSize         = fftSize / 2;    // 50 % overlap
    static constexpr int numBands        = 48;

    static constexpr float minFrequency  = 20.0f;
    static constexpr float maxFrequency  = 20000.0f;
    static constexpr float floorDb       = -100.0f;

    SpectrumAnalyser();

    void prepare (double sampleRate);
    void reset();

    /** Audio thread. Sums to mono and hands the samples to the FIFO. */
    void pushBuffer (const juce::AudioBuffer<float>& buffer) noexcept;

    /** Message thread. Returns true if at least one new frame was analysed.

        Called by the processor's timer rather than by whoever happens to be
        drawing: the agent asks for these numbers whether or not a window is open,
        so keeping them fresh cannot be a side effect of the display.
    */
    bool update();

    /** Frames analysed since construction. A reader that repaints on new audio
        watches this rather than calling update() itself.
    */
    int getFrameCount() const noexcept { return framesAnalysed; }

    const std::array<float, numBands>& getBandLevelsDb() const noexcept { return bandLevelsDb; }

    /** Centre frequency of a display band, geometrically spaced. */
    static float getBandCentreHz (int index) noexcept;

    /** Level in dB at an arbitrary frequency, interpolated between band centres. */
    float getLevelDbAt (float frequencyHz) const noexcept;

    /** Ballistic meters, for drawing: fast attack, slow release. */
    float getRmsDb()  const noexcept { return smoothedRmsDb; }
    float getPeakDb() const noexcept { return smoothedPeakDb; }

    /** Peak-to-RMS over the same 3 s window the loudness uses, unweighted.

        Not the difference of the two meters above: those are ballistic, so on
        sparse material they both decay between hits and the difference says more
        about the release time than about the audio. A crest factor that goes into
        the prompt has to be a measurement of a window, not of a moment.

        Zero when nothing is playing.
    */
    float getCrestDb() const noexcept { return windowedCrestDb; }

    /** Short-term loudness over the last ~3 s, K-weighted per BS.1770-4.

        Measured on the mono average of the channels rather than on the standard's
        channel-weighted sum, which reads the same for centred material and up to
        3 dB low for wide stereo. Named LUFS anyway because the weighting and the
        window are the standard's — the user can compare it to their meter and be
        within a dB on the material this plugin is pointed at.

        Returns silenceLufs when nothing is playing.
    */
    float getShortTermLufs() const noexcept { return shortTermLufs; }

    /** Rough transient density: how often a fast envelope jumps clear of a slow
        one, per second, over the same 3 s window. It separates a vocal from a
        drum loop, which is all it is claimed to do.
    */
    float getTransientsPerSecond() const noexcept { return transientsPerSecond; }

    /** Below the standard's absolute gate, which is as close to "nothing" as a
        loudness meter gets.
    */
    static constexpr float silenceLufs = -70.0f;

    /** False when the host is not passing audio — the plugin is deaf, and the
        UI (and later the agent) must say so rather than invent an answer.
    */
    bool hasSignal() const noexcept { return smoothedRmsDb > -80.0f; }

private:
    void analyseFrame();
    void rebuildBandMap();

    /** Runs on the hop of new samples only, so nothing is counted twice by the
        overlapping FFT windows.
    */
    void measureLoudnessAndTransients (const float* samples, int numSamples);

    /** 100 ms blocks, thirty of them: the standard's short-term window, and fine
        enough that the number moves while someone is listening.
    */
    static constexpr int loudnessBlocks    = 30;
    static constexpr double loudnessBlockSeconds = 0.1;

    juce::dsp::FFT                      fft { fftOrder };
    juce::dsp::WindowingFunction<float> window { fftSize, juce::dsp::WindowingFunction<float>::hann };

    juce::AbstractFifo  fifo { 1 << 14 };
    std::vector<float>  fifoBuffer;
    std::vector<float>  frame;        // rolling fftSize window of input
    std::vector<float>  fftData;      // 2 * fftSize, as performFrequencyOnly... requires
    std::vector<int>    binToBand;    // fftSize/2 + 1 entries, -1 when out of range

    std::array<float, numBands> bandLevelsDb;

    double sampleRate     = 44100.0;
    float  smoothedRmsDb  = floorDb;
    float  smoothedPeakDb = floorDb;
    int    framesAnalysed = 0;

    /** The K-weighting pair: a high shelf at 1.7 kHz for the head, a high-pass at
        38 Hz for the fact that nobody hears infrasound as loudness.
    */
    Biquad kWeightingShelf, kWeightingHighPass;

    std::array<double, loudnessBlocks> blockMeanSquares {};   // K-weighted, for loudness
    std::array<double, loudnessBlocks> blockRawMeanSquares {};// unweighted, for crest
    std::array<float,  loudnessBlocks> blockPeaks       {};
    std::array<int,    loudnessBlocks> blockTransients  {};

    int    blockLength       = 4410;
    int    blockIndex        = 0;
    int    samplesInBlock    = 0;
    int    blocksFilled      = 0;
    double blockSumOfSquares    = 0.0;
    double blockRawSumOfSquares = 0.0;
    float  blockPeak            = 0.0f;
    int    transientsInBlock    = 0;

    /** Two envelopes on the same signal: the fast one follows hits, the slow one
        follows the level they stand out from.
    */
    float fastEnvelope     = 0.0f;
    float slowEnvelope     = 0.0f;
    bool  aboveTransient   = false;

    float shortTermLufs       = silenceLufs;
    float transientsPerSecond = 0.0f;
    float windowedCrestDb     = 0.0f;

    std::atomic<bool> needsReset { false };
};

} // namespace aa::dsp
