#include "SpectrumAnalyser.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace aa::dsp
{

namespace
{
    // Fast attack, slow release: how a spectrum analyser is expected to behave.
    constexpr float attackCoefficient  = 0.55f;
    constexpr float releaseCoefficient = 0.12f;

    float smoothTowards (float current, float target)
    {
        const auto coefficient = target > current ? attackCoefficient : releaseCoefficient;

        return current + coefficient * (target - current);
    }

    float toDecibels (float linear, float floorDb)
    {
        return linear > 1.0e-9f ? std::max (floorDb, 20.0f * std::log10 (linear)) : floorDb;
    }
}

//==============================================================================
SpectrumAnalyser::SpectrumAnalyser()
{
    bandLevelsDb.fill (floorDb);
}

float SpectrumAnalyser::getBandCentreHz (int index) noexcept
{
    const auto proportion = (static_cast<float> (index) + 0.5f) / static_cast<float> (numBands);

    return minFrequency * std::pow (maxFrequency / minFrequency, proportion);
}

void SpectrumAnalyser::prepare (double newSampleRate)
{
    sampleRate = newSampleRate > 0.0 ? newSampleRate : 44100.0;

    fifoBuffer.assign (static_cast<size_t> (fifo.getTotalSize()), 0.0f);
    frame     .assign (static_cast<size_t> (fftSize), 0.0f);
    fftData   .assign (static_cast<size_t> (fftSize) * 2, 0.0f);

    rebuildBandMap();
    reset();
}

void SpectrumAnalyser::reset()
{
    std::fill (frame.begin(), frame.end(), 0.0f);
    bandLevelsDb.fill (floorDb);

    smoothedRmsDb  = floorDb;
    smoothedPeakDb = floorDb;

    fifo.reset();
}

void SpectrumAnalyser::rebuildBandMap()
{
    const auto numBins = fftSize / 2 + 1;

    binToBand.assign (static_cast<size_t> (numBins), -1);

    const auto logMin = std::log (minFrequency);
    const auto logMax = std::log (maxFrequency);

    for (int bin = 1; bin < numBins; ++bin)
    {
        const auto frequency = static_cast<float> (bin * sampleRate / fftSize);

        if (frequency < minFrequency || frequency > maxFrequency)
            continue;

        const auto proportion = (std::log (frequency) - logMin) / (logMax - logMin);
        const auto band       = static_cast<int> (proportion * numBands);

        binToBand[static_cast<size_t> (bin)] = juce::jlimit (0, numBands - 1, band);
    }
}

//==============================================================================
void SpectrumAnalyser::pushBuffer (const juce::AudioBuffer<float>& buffer) noexcept
{
    const auto numSamples  = buffer.getNumSamples();
    const auto numChannels = buffer.getNumChannels();

    if (numSamples <= 0 || numChannels <= 0 || fifoBuffer.empty())
        return;

    int start1, size1, start2, size2;
    fifo.prepareToWrite (numSamples, start1, size1, start2, size2);

    const auto scale = 1.0f / static_cast<float> (numChannels);

    auto writeRegion = [&] (int destination, int length, int sourceOffset)
    {
        for (int i = 0; i < length; ++i)
        {
            float sum = 0.0f;

            for (int channel = 0; channel < numChannels; ++channel)
                sum += buffer.getReadPointer (channel)[sourceOffset + i];

            fifoBuffer[static_cast<size_t> (destination + i)] = sum * scale;
        }
    };

    writeRegion (start1, size1, 0);
    writeRegion (start2, size2, size1);

    fifo.finishedWrite (size1 + size2);
}

//==============================================================================
bool SpectrumAnalyser::update()
{
    if (fifoBuffer.empty())
        return false;

    bool analysed = false;

    // Cap the work per call: after the editor has been closed for a while the
    // FIFO may be full, and we would rather drop history than stall the UI.
    for (int iteration = 0; iteration < 8 && fifo.getNumReady() >= hopSize; ++iteration)
    {
        std::memmove (frame.data(),
                      frame.data() + hopSize,
                      static_cast<size_t> (fftSize - hopSize) * sizeof (float));

        int start1, size1, start2, size2;
        fifo.prepareToRead (hopSize, start1, size1, start2, size2);

        auto* tail = frame.data() + (fftSize - hopSize);

        std::copy (fifoBuffer.begin() + start1, fifoBuffer.begin() + start1 + size1, tail);

        if (size2 > 0)
            std::copy (fifoBuffer.begin() + start2, fifoBuffer.begin() + start2 + size2, tail + size1);

        fifo.finishedRead (size1 + size2);

        analyseFrame();
        analysed = true;
    }

    return analysed;
}

void SpectrumAnalyser::analyseFrame()
{
    ++framesAnalysed;

    // Level statistics come from the raw frame, before windowing.
    double sumOfSquares = 0.0;
    float  peak         = 0.0f;

    for (const auto sample : frame)
    {
        sumOfSquares += static_cast<double> (sample) * sample;
        peak = std::max (peak, std::abs (sample));
    }

    const auto rms = static_cast<float> (std::sqrt (sumOfSquares / fftSize));

    smoothedRmsDb  = smoothTowards (smoothedRmsDb,  toDecibels (rms,  floorDb));
    smoothedPeakDb = smoothTowards (smoothedPeakDb, toDecibels (peak, floorDb));

    std::copy (frame.begin(), frame.end(), fftData.begin());
    std::fill (fftData.begin() + fftSize, fftData.end(), 0.0f);

    window.multiplyWithWindowingTable (fftData.data(), static_cast<size_t> (fftSize));
    fft.performFrequencyOnlyForwardTransform (fftData.data());

    // Peak bin per band rather than mean power. Averaging across a band dilutes
    // a tone across the many bins that contain nothing, so a 1 kHz sine would
    // read far below its real level — and the whole point of this class is that
    // the numbers can be trusted well enough to describe in words.
    std::array<float, numBands> peakMagnitude {};

    const auto numBins = fftSize / 2 + 1;

    for (int bin = 1; bin < numBins; ++bin)
    {
        const auto band = binToBand[static_cast<size_t> (bin)];

        if (band < 0)
            continue;

        peakMagnitude[static_cast<size_t> (band)] =
            std::max (peakMagnitude[static_cast<size_t> (band)], fftData[static_cast<size_t> (bin)]);
    }

    // juce::dsp::WindowingFunction normalises by default: the Hann window is
    // scaled so its mean is 1, which already cancels its 0.5 coherent gain. The
    // transform itself is unnormalised and two-sided, so a sine of amplitude A
    // peaks at A * fftSize / 2. Verified in Tests/SpectrumTests.cpp — getting
    // this wrong is a silent 6 dB lie in everything the agent later reads.
    constexpr float magnitudeScale = 2.0f;

    for (int band = 0; band < numBands; ++band)
    {
        const auto magnitude = peakMagnitude[static_cast<size_t> (band)]
                                 * magnitudeScale / static_cast<float> (fftSize);

        bandLevelsDb[static_cast<size_t> (band)] =
            smoothTowards (bandLevelsDb[static_cast<size_t> (band)], toDecibels (magnitude, floorDb));
    }
}

//==============================================================================
float SpectrumAnalyser::getLevelDbAt (float frequencyHz) const noexcept
{
    const auto clamped    = juce::jlimit (minFrequency, maxFrequency, frequencyHz);
    const auto proportion = std::log (clamped / minFrequency) / std::log (maxFrequency / minFrequency);
    const auto position   = proportion * numBands - 0.5f;

    const auto lower = static_cast<int> (std::floor (position));
    const auto blend = position - static_cast<float> (lower);

    const auto levelAt = [this] (int index) -> float
    {
        return bandLevelsDb[static_cast<size_t> (juce::jlimit (0, numBands - 1, index))];
    };

    return levelAt (lower) + blend * (levelAt (lower + 1) - levelAt (lower));
}

} // namespace aa::dsp
