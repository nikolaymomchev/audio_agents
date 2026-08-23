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

    /*
        BS.1770-4's K-weighting, as a shelf and a high-pass rather than as the
        standard's tabulated 48 kHz coefficients: the table is only correct at one
        sample rate, and a host running at 96 kHz would quietly get the wrong
        weighting. These are the frequencies and Qs the table was designed from.
    */
    constexpr double kShelfHz      = 1681.97;
    constexpr double kShelfQ       = 0.7071752;
    constexpr double kShelfGainDb  = 3.99984;
    constexpr double kHighPassHz   = 38.13;
    constexpr double kHighPassQ    = 0.5003271;

    /** The standard's offset, which puts a -23 LUFS programme at -23. */
    constexpr double loudnessOffsetDb = -0.691;

    /** A hit has to stand this far clear of the running level to count, and fall
        back this far before another one can. Without the gap a sustained note
        chatters across the threshold and reads as a drum loop.
    */
    constexpr float transientThreshold = 2.0f;    // +6 dB over the slow envelope
    constexpr float transientRelease   = 1.25f;   // +2 dB, where it re-arms

    /** Envelope time constants, in seconds: the fast one follows a hit, the slow
        one follows what the hit stands out from.
    */
    constexpr double fastEnvelopeSeconds = 0.020;
    constexpr double slowEnvelopeSeconds = 0.250;

    float envelopeCoefficient (double seconds, double sampleRate)
    {
        return static_cast<float> (std::exp (-1.0 / (std::max (1.0e-6, seconds) * sampleRate)));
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

    kWeightingShelf   .setCoefficients (BiquadCoefficients::highShelfRbj (sampleRate, kShelfHz, kShelfQ, kShelfGainDb));
    kWeightingHighPass.setCoefficients (BiquadCoefficients::highPass     (sampleRate, kHighPassHz, kHighPassQ));

    blockLength = std::max (1, static_cast<int> (std::lround (sampleRate * loudnessBlockSeconds)));

    rebuildBandMap();
    reset();
}

void SpectrumAnalyser::reset()
{
    std::fill (frame.begin(), frame.end(), 0.0f);
    bandLevelsDb.fill (floorDb);

    smoothedRmsDb  = floorDb;
    smoothedPeakDb = floorDb;

    kWeightingShelf   .reset();
    kWeightingHighPass.reset();

    blockMeanSquares   .fill (0.0);
    blockRawMeanSquares.fill (0.0);
    blockPeaks         .fill (0.0f);
    blockTransients    .fill (0);

    blockIndex           = 0;
    samplesInBlock       = 0;
    blocksFilled         = 0;
    blockSumOfSquares    = 0.0;
    blockRawSumOfSquares = 0.0;
    blockPeak            = 0.0f;
    transientsInBlock    = 0;

    fastEnvelope        = 0.0f;
    slowEnvelope        = 0.0f;
    aboveTransient      = false;
    shortTermLufs       = silenceLufs;
    transientsPerSecond = 0.0f;
    windowedCrestDb     = 0.0f;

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

        // Only the new hop: the FFT window overlaps by half, and loudness measured
        // on overlapping windows would count the same audio twice.
        measureLoudnessAndTransients (tail, size1 + size2);

        analyseFrame();
        analysed = true;
    }

    return analysed;
}

void SpectrumAnalyser::measureLoudnessAndTransients (const float* samples, int numSamples)
{
    const auto fastCoefficient = envelopeCoefficient (fastEnvelopeSeconds, sampleRate);
    const auto slowCoefficient = envelopeCoefficient (slowEnvelopeSeconds, sampleRate);

    for (int i = 0; i < numSamples; ++i)
    {
        const auto input = samples[i];

        //--- loudness ---------------------------------------------------------
        const auto weighted = kWeightingHighPass.processSample (kWeightingShelf.processSample (input));

        blockSumOfSquares += static_cast<double> (weighted) * weighted;

        //--- crest ------------------------------------------------------------
        blockRawSumOfSquares += static_cast<double> (input) * input;

        //--- transients -------------------------------------------------------
        const auto magnitude = std::abs (input);

        blockPeak = std::max (blockPeak, magnitude);

        /*
            The fast envelope has instant attack so a hit is never missed. The slow
            one deliberately does not: it is the running level a hit has to stand
            out from, and if it jumped to the hit as well the two would be equal at
            exactly the moment that matters and nothing would ever count.
        */
        fastEnvelope = std::max (magnitude, fastEnvelope * fastCoefficient);
        slowEnvelope = slowEnvelope + (1.0f - slowCoefficient) * (magnitude - slowEnvelope);

        if (! aboveTransient)
        {
            // The slow envelope is the level to beat, and a floor keeps dither and
            // room tone from registering as a snare.
            if (fastEnvelope > std::max (1.0e-4f, slowEnvelope * transientThreshold))
            {
                ++transientsInBlock;
                aboveTransient = true;
            }
        }
        else if (fastEnvelope < slowEnvelope * transientRelease)
        {
            aboveTransient = false;
        }

        if (++samplesInBlock >= blockLength)
        {
            blockMeanSquares   [static_cast<size_t> (blockIndex)] = blockSumOfSquares / blockLength;
            blockRawMeanSquares[static_cast<size_t> (blockIndex)] = blockRawSumOfSquares / blockLength;
            blockPeaks         [static_cast<size_t> (blockIndex)] = blockPeak;
            blockTransients    [static_cast<size_t> (blockIndex)] = transientsInBlock;

            blockIndex           = (blockIndex + 1) % loudnessBlocks;
            blocksFilled         = std::min (blocksFilled + 1, loudnessBlocks);
            samplesInBlock       = 0;
            blockSumOfSquares    = 0.0;
            blockRawSumOfSquares = 0.0;
            blockPeak            = 0.0f;
            transientsInBlock    = 0;

            double meanSquare    = 0.0;
            double rawMeanSquare = 0.0;
            float  peak          = 0.0f;
            int    transients    = 0;

            for (int block = 0; block < blocksFilled; ++block)
            {
                meanSquare    += blockMeanSquares   [static_cast<size_t> (block)];
                rawMeanSquare += blockRawMeanSquares[static_cast<size_t> (block)];
                peak           = std::max (peak, blockPeaks[static_cast<size_t> (block)]);
                transients    += blockTransients    [static_cast<size_t> (block)];
            }

            meanSquare    /= blocksFilled;
            rawMeanSquare /= blocksFilled;

            // Peak of the window against the RMS of the window: on a drum loop
            // that is the hit against the room it sits in, which is what the
            // number is supposed to mean.
            windowedCrestDb = rawMeanSquare > 1.0e-12 && peak > 1.0e-6f
                                ? static_cast<float> (20.0 * std::log10 (peak)
                                                        - 10.0 * std::log10 (rawMeanSquare))
                                : 0.0f;

            shortTermLufs = meanSquare > 1.0e-12
                              ? static_cast<float> (loudnessOffsetDb + 10.0 * std::log10 (meanSquare))
                              : silenceLufs;

            shortTermLufs = std::max (shortTermLufs, silenceLufs);

            transientsPerSecond = static_cast<float> (transients)
                                    / static_cast<float> (blocksFilled * loudnessBlockSeconds);
        }
    }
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
