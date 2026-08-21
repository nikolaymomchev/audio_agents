#pragma once

#include <array>
#include <atomic>
#include <vector>

#include <juce_dsp/juce_dsp.h>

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

    /** Message thread. Returns true if at least one new frame was analysed. */
    bool update();

    const std::array<float, numBands>& getBandLevelsDb() const noexcept { return bandLevelsDb; }

    /** Centre frequency of a display band, geometrically spaced. */
    static float getBandCentreHz (int index) noexcept;

    /** Level in dB at an arbitrary frequency, interpolated between band centres. */
    float getLevelDbAt (float frequencyHz) const noexcept;

    float getRmsDb()   const noexcept { return smoothedRmsDb; }
    float getPeakDb()  const noexcept { return smoothedPeakDb; }
    float getCrestDb() const noexcept { return smoothedPeakDb - smoothedRmsDb; }

    /** False when the host is not passing audio — the plugin is deaf, and the
        UI (and later the agent) must say so rather than invent an answer.
    */
    bool hasSignal() const noexcept { return smoothedRmsDb > -80.0f; }

private:
    void analyseFrame();
    void rebuildBandMap();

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

    std::atomic<bool> needsReset { false };
};

} // namespace aa::dsp
