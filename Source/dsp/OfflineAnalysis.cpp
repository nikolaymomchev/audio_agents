#include "OfflineAnalysis.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include <juce_dsp/juce_dsp.h>

#include "Biquad.h"

namespace aa::dsp
{

namespace
{
    /*
        BS.1770-4's K-weighting, as a shelf and a high-pass rather than as the
        standard's tabulated 48 kHz coefficients: the table is only correct at one
        sample rate, and a host running at 96 kHz would quietly get the wrong
        weighting. These are the frequencies and Qs the table was designed from.
    */
    constexpr double kShelfHz     = 1681.97;
    constexpr double kShelfQ      = 0.7071752;
    constexpr double kShelfGainDb = 3.99984;
    constexpr double kHighPassHz  = 38.13;
    constexpr double kHighPassQ   = 0.5003271;

    /** The standard's offset, which puts a -23 LUFS programme at -23. */
    constexpr double loudnessOffsetDb = -0.691;

    /** A hit has to stand this far clear of the running level to count, and fall
        back this far before another one can. Without the gap a sustained note
        chatters across the threshold and reads as a drum loop.
    */
    constexpr float transientThreshold = 2.0f;    // +6 dB over the slow envelope
    constexpr float transientRelease   = 1.25f;   // +2 dB, where it re-arms

    constexpr double fastEnvelopeSeconds = 0.020;
    constexpr double slowEnvelopeSeconds = 0.250;

    float envelopeCoefficient (double seconds, double sampleRate)
    {
        return static_cast<float> (std::exp (-1.0 / (std::max (1.0e-6, seconds) * sampleRate)));
    }

    float toDecibels (double linear, float floorDb)
    {
        return linear > 1.0e-12 ? std::max (floorDb, static_cast<float> (10.0 * std::log10 (linear)))
                                : floorDb;
    }

    /** Sums to mono the same way the display's analyser does, so the two are
        describing the same signal.
    */
    std::vector<float> toMono (const juce::AudioBuffer<float>& buffer)
    {
        const auto numSamples  = buffer.getNumSamples();
        const auto numChannels = std::max (1, buffer.getNumChannels());

        std::vector<float> mono (static_cast<size_t> (numSamples), 0.0f);

        for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
        {
            const auto* source = buffer.getReadPointer (channel);

            for (int i = 0; i < numSamples; ++i)
                mono[static_cast<size_t> (i)] += source[i];
        }

        const auto scale = 1.0f / static_cast<float> (numChannels);

        for (auto& sample : mono)
            sample *= scale;

        return mono;
    }

}

//==============================================================================
LoudnessDescriptors measureLoudness (const juce::AudioBuffer<float>& buffer, double sampleRate)
{
    juce::ScopedNoDenormals noDenormals;

    LoudnessDescriptors descriptors;

    const auto numSamples  = buffer.getNumSamples();
    const auto numChannels = std::min (2, buffer.getNumChannels());

    if (numSamples <= 0 || numChannels <= 0 || sampleRate <= 0.0)
        return descriptors;

    //--- peak -----------------------------------------------------------------
    // Sample peak, not true peak: an inter-sample estimate needs oversampling, and
    // every number here is compared against another measured the same way, so the
    // fraction of a decibel it would add cancels out.
    const auto peak = buffer.getMagnitude (0, numSamples);

    if (peak <= 1.0e-6f)
        return descriptors;

    descriptors.peakDbFs = 20.0f * std::log10 (peak);

    /*
        K-weight once, then integrate with a running sum.

        The obvious shape - a function that takes a range and filters it - is
        quadratic here, because short-term blocks are three seconds long and step
        by one, so every sample is inside three of them. Over a thirty second
        window that is five minutes of biquad per channel per measurement, and the
        measurement happens twice per turn with the user's window waiting on it.
        Filtering once into a prefix sum makes every block's loudness a subtraction.
    */
    std::vector<double> weightedPower (static_cast<size_t> (numSamples), 0.0);

    for (int channel = 0; channel < numChannels; ++channel)
    {
        Biquad shelf, highPass;

        shelf   .setCoefficients (BiquadCoefficients::highShelfRbj (sampleRate, kShelfHz, kShelfQ, kShelfGainDb));
        highPass.setCoefficients (BiquadCoefficients::highPass     (sampleRate, kHighPassHz, kHighPassQ));

        const auto* samples = buffer.getReadPointer (channel);

        // Channel powers are summed with unit weights for L and R, per BS.1770.
        for (int i = 0; i < numSamples; ++i)
        {
            const auto weighted = highPass.processSample (shelf.processSample (samples[i]));

            weightedPower[static_cast<size_t> (i)] += static_cast<double> (weighted) * weighted;
        }
    }

    std::vector<double> cumulative (static_cast<size_t> (numSamples) + 1, 0.0);

    for (int i = 0; i < numSamples; ++i)
        cumulative[static_cast<size_t> (i) + 1] = cumulative[static_cast<size_t> (i)]
                                                    + weightedPower[static_cast<size_t> (i)];

    const auto loudnessOf = [&cumulative] (int start, int length)
    {
        if (length <= 0)
            return WindowAnalysis::silenceLufs;

        const auto power = (cumulative[static_cast<size_t> (start + length)]
                              - cumulative[static_cast<size_t> (start)])
                           / static_cast<double> (length);

        return power > 1.0e-12
                 ? static_cast<float> (loudnessOffsetDb + 10.0 * std::log10 (power))
                 : WindowAnalysis::silenceLufs;
    };

    descriptors.loudnessLufs = std::max (loudnessOf (0, numSamples), WindowAnalysis::silenceLufs);
    descriptors.plrDb        = descriptors.peakDbFs - descriptors.loudnessLufs;
    descriptors.valid        = true;

    /*
        Crest, from the same peak and the same channel sum - the only difference
        from PLR above is the absence of K-weighting. Measured here rather than
        off a mono mixdown so that the two cannot sit on different scales; see
        LoudnessDescriptors.
    */
    {
        double unweightedPower = 0.0;

        for (int channel = 0; channel < numChannels; ++channel)
        {
            const auto* samples = buffer.getReadPointer (channel);

            for (int i = 0; i < numSamples; ++i)
                unweightedPower += static_cast<double> (samples[i]) * samples[i];
        }

        unweightedPower /= static_cast<double> (numSamples);

        descriptors.crestDb = unweightedPower > 1.0e-12
                                ? static_cast<float> (descriptors.peakDbFs - 10.0 * std::log10 (unweightedPower))
                                : 0.0f;
    }

    //--- short-term blocks ----------------------------------------------------
    /*
        Three seconds, stepped by one, which is what "short-term" means in R128 and
        what a PSR meter shows. The overlap is the standard's, and it is what makes
        a percentile over a short window mean anything at all.
    */
    const auto blockLength = static_cast<int> (sampleRate * 3.0);
    const auto hop         = static_cast<int> (sampleRate * 1.0);

    if (numSamples < blockLength || hop <= 0)
        return descriptors;   // too short for short-term anything

    // Peaks per hop-sized segment, so a block's peak is the largest of the three
    // segments it covers rather than another scan over the samples.
    std::vector<float> segmentPeak;

    for (int start = 0; start < numSamples; start += hop)
        segmentPeak.push_back (buffer.getMagnitude (start, std::min (hop, numSamples - start)));

    std::vector<float> blockLoudness;
    auto loudestBlock = WindowAnalysis::silenceLufs;
    auto psrAtLoudest = 0.0f;

    for (int start = 0, segment = 0; start + blockLength <= numSamples; start += hop, ++segment)
    {
        const auto loudness = loudnessOf (start, blockLength);

        blockLoudness.push_back (loudness);

        // PSR is quoted for the loudest part of a programme, because that is where
        // a limiter has done its work and where the number carries a threshold.
        if (loudness > loudestBlock)
        {
            loudestBlock = loudness;

            auto blockPeak = 0.0f;

            for (int i = segment; i < segment + 3 && i < static_cast<int> (segmentPeak.size()); ++i)
                blockPeak = std::max (blockPeak, segmentPeak[static_cast<size_t> (i)]);

            psrAtLoudest = blockPeak > 1.0e-6f ? 20.0f * std::log10 (blockPeak) - loudness
                                               : 0.0f;
        }
    }

    descriptors.psrDb = psrAtLoudest;

    //--- loudness range -------------------------------------------------------
    /*
        R128's gating, then the spread between the 10th and 95th percentile. The
        two gates are what stop a fade-out or a silent bar from reading as enormous
        dynamic range: -70 LUFS absolute, then 20 LU below whatever survives that.
    */
    std::vector<float> gated;

    for (const auto loudness : blockLoudness)
        if (loudness > -70.0f)
            gated.push_back (loudness);

    if (gated.size() >= 6)
    {
        double sum = 0.0;

        for (const auto loudness : gated)
            sum += std::pow (10.0, loudness / 10.0);

        const auto absoluteGated = 10.0 * std::log10 (sum / static_cast<double> (gated.size()));
        const auto relativeGate  = static_cast<float> (absoluteGated - 20.0);

        std::vector<float> kept;

        for (const auto loudness : gated)
            if (loudness > relativeGate)
                kept.push_back (loudness);

        /*
            Six blocks is eight seconds of audio, and it is a floor rather than a
            recommendation: percentiles over fewer than that describe the sample
            rather than the material. EBU published a supplement for short
            programmes for the same reason. Below it the range is not reported at
            all - a number the model cannot trust is worse than a gap.
        */
        if (kept.size() >= 6)
        {
            std::sort (kept.begin(), kept.end());

            const auto at = [&kept] (double proportion)
            {
                const auto index = static_cast<size_t> (proportion * static_cast<double> (kept.size() - 1) + 0.5);
                return kept[std::min (index, kept.size() - 1)];
            };

            descriptors.loudnessRangeLu = at (0.95) - at (0.10);
            descriptors.hasRange        = true;
        }
    }

    return descriptors;
}

//==============================================================================
WindowAnalysis analyseWindow (const juce::AudioBuffer<float>& buffer, double sampleRate)
{
    // The K-weighting filters and the FFT run over a decaying tail like any other
    // audio, and this is the message thread, which has no such guard of its own.
    juce::ScopedNoDenormals noDenormals;

    WindowAnalysis analysis;

    analysis.averageDb.fill (SpectrumAnalyser::floorDb);
    analysis.peakDb   .fill (SpectrumAnalyser::floorDb);

    const auto numSamples = buffer.getNumSamples();

    if (numSamples < SpectrumAnalyser::fftSize || sampleRate <= 0.0 || buffer.getNumChannels() <= 0)
        return analysis;

    analysis.seconds = static_cast<float> (numSamples / sampleRate);

    const auto mono = toMono (buffer);

    /*
        The silence gate, off the mono mixdown that the spectrum and the transient
        count use anyway. Nothing below this is worth describing, and every
        measurement past this point assumes it has passed.
    */
    {
        double sumOfSquares = 0.0;
        float  peak         = 0.0f;

        for (const auto sample : mono)
        {
            sumOfSquares += static_cast<double> (sample) * sample;
            peak = std::max (peak, std::abs (sample));
        }

        if (sumOfSquares / numSamples <= 1.0e-12 || peak <= 1.0e-6f)
            return analysis;
    }

    //--- level, crest and loudness --------------------------------------------
    /*
        One K-weighting pass, not two. The integrated loudness here and the
        descriptors the dynamics telemetry compares before against after are the
        same measurement over the same samples, so they come from the same call:
        two code paths for one number is two numbers that can disagree, and it
        filtered the whole window twice to get them.

        The descriptors ride along on every measurement, not just an output one -
        whether compression is worth reaching for at all is a question about the
        material, asked before anything is set.
    */
    if (const auto descriptors = measureLoudness (buffer, sampleRate); descriptors.valid)
    {
        analysis.loudnessLufs     = std::max (descriptors.loudnessLufs, WindowAnalysis::silenceLufs);
        analysis.crestDb          = descriptors.crestDb;
        analysis.plrDb            = descriptors.plrDb;
        analysis.psrDb            = descriptors.psrDb;
        analysis.loudnessRangeLu  = descriptors.loudnessRangeLu;
        analysis.hasLoudnessRange = descriptors.hasRange;
    }

    //--- transients -----------------------------------------------------------
    {
        const auto fastCoefficient = envelopeCoefficient (fastEnvelopeSeconds, sampleRate);
        const auto slowCoefficient = envelopeCoefficient (slowEnvelopeSeconds, sampleRate);

        float fastEnvelope   = 0.0f;
        float slowEnvelope   = 0.0f;
        bool  aboveThreshold = false;
        int   transients     = 0;

        for (const auto sample : mono)
        {
            const auto magnitude = std::abs (sample);

            // The fast envelope has instant attack so a hit is never missed. The
            // slow one deliberately does not: it is the running level a hit has to
            // stand out from, and if it jumped to the hit as well the two would be
            // equal at exactly the moment that matters.
            fastEnvelope = std::max (magnitude, fastEnvelope * fastCoefficient);
            slowEnvelope = slowEnvelope + (1.0f - slowCoefficient) * (magnitude - slowEnvelope);

            if (! aboveThreshold)
            {
                if (fastEnvelope > std::max (1.0e-4f, slowEnvelope * transientThreshold))
                {
                    ++transients;
                    aboveThreshold = true;
                }
            }
            else if (fastEnvelope < slowEnvelope * transientRelease)
            {
                aboveThreshold = false;
            }
        }

        analysis.transientsPerSecond = static_cast<float> (transients) / std::max (0.001f, analysis.seconds);
    }

    //--- spectrum -------------------------------------------------------------
    {
        // The display's 2048 points are a fixed size because it redraws sixty
        // times a second. This pass runs once a turn, so it can afford to buy
        // resolution instead: a bin has to be narrower than the lowest octave we
        // report or that octave has nothing in it to measure. 2048 points give
        // 23.4 Hz at 48 kHz and 46.9 Hz at 96 kHz - the second of which is wider
        // than the whole 31 Hz band.
        //
        // The target is a quarter of the lowest octave's width rather than merely
        // fitting inside it: an octave measured by two bins is mostly the window's
        // skirt, and a 31 Hz tone would report almost as loudly at 63 Hz.
        constexpr double widestBinHz = 12.0;

        int fftOrder = SpectrumAnalyser::fftOrder;

        while (fftOrder < 15 && sampleRate / static_cast<double> (1 << fftOrder) > widestBinHz)
            ++fftOrder;

        const int fftSize = 1 << fftOrder;
        const int numBins = fftSize / 2 + 1;

        juce::dsp::FFT fft { fftOrder };
        juce::dsp::WindowingFunction<float> window { static_cast<size_t> (fftSize),
                                                     juce::dsp::WindowingFunction<float>::hann };

        // The same geometric band edges the display uses, so a level measured
        // here and a level drawn there mean the same thing. The bins underneath
        // them are finer than the display's, which only makes the same bands
        // better resolved.
        std::vector<int> binToBand (static_cast<size_t> (numBins), -1);

        const auto logMin = std::log (SpectrumAnalyser::minFrequency);
        const auto logMax = std::log (SpectrumAnalyser::maxFrequency);

        for (int bin = 1; bin < numBins; ++bin)
        {
            const auto frequency = static_cast<float> (bin * sampleRate / fftSize);

            if (frequency < SpectrumAnalyser::minFrequency || frequency > SpectrumAnalyser::maxFrequency)
                continue;

            const auto proportion = (std::log (frequency) - logMin) / (logMax - logMin);

            binToBand[static_cast<size_t> (bin)] =
                juce::jlimit (0, WindowAnalysis::numBands - 1,
                              static_cast<int> (proportion * WindowAnalysis::numBands));
        }

        // The octave map is built from the bands' own edges - half an octave
        // either side of the centre - rather than by rounding a bin into the
        // nearest display band. A bin belongs to the octave it falls in, and an
        // octave that holds bins can never read as silence.
        std::vector<int> binToOctave (static_cast<size_t> (numBins), -1);

        for (int bin = 1; bin < numBins; ++bin)
        {
            const auto frequency = static_cast<float> (bin * sampleRate / fftSize);
            const auto octave    = std::log2 (frequency / WindowAnalysis::lowestOctaveHz);
            const auto index     = static_cast<int> (std::floor (octave + 0.5f));

            if (index >= 0 && index < WindowAnalysis::numOctaveBands)
                binToOctave[static_cast<size_t> (bin)] = index;
        }

        std::vector<float> fftData (static_cast<size_t> (fftSize) * 2, 0.0f);

        std::array<double, WindowAnalysis::numBands> bandPower {};
        std::array<float,  WindowAnalysis::numBands> bandPeak  {};

        std::array<double, WindowAnalysis::numOctaveBands> octavePower {};
        std::array<double, WindowAnalysis::numOctaveBands> octavePeak  {};

        bandPower.fill (0.0);
        bandPeak .fill (0.0f);
        octavePower.fill (0.0);
        octavePeak .fill (0.0);

        int frames = 0;

        // No overlap here, unlike the display: fifty percent overlap buys smoothness
        // frame to frame, which matters when drawing and not at all when averaging a
        // ten second window - and it doubles the cost of a pass the UI waits on.
        for (int start = 0; start + fftSize <= numSamples; start += fftSize)
        {
            std::copy (mono.begin() + start, mono.begin() + start + fftSize, fftData.begin());
            std::fill (fftData.begin() + fftSize, fftData.end(), 0.0f);

            window.multiplyWithWindowingTable (fftData.data(), static_cast<size_t> (fftSize));
            fft.performFrequencyOnlyForwardTransform (fftData.data());

            std::array<float,  WindowAnalysis::numBands>       peakMagnitude {};
            std::array<double, WindowAnalysis::numOctaveBands> framePower    {};

            for (int bin = 1; bin < numBins; ++bin)
            {
                const auto magnitude = fftData[static_cast<size_t> (bin)];

                if (const auto band = binToBand[static_cast<size_t> (bin)]; band >= 0)
                    peakMagnitude[static_cast<size_t> (band)] =
                        std::max (peakMagnitude[static_cast<size_t> (band)], magnitude);

                // The display band takes the loudest bin in it; the octave takes
                // all of them. A peak says how tall the tallest thing in the band
                // is, which is what a curve should draw, but an octave the model
                // is asked to reason about is a quantity of energy, and one bin
                // out of a hundred is not it.
                if (const auto octave = binToOctave[static_cast<size_t> (bin)]; octave >= 0)
                    framePower[static_cast<size_t> (octave)] +=
                        static_cast<double> (magnitude) * magnitude;
            }

            // The same scaling the streaming analyser uses, and for the same
            // reason: a sine of amplitude A peaks at A * fftSize / 2.
            constexpr float magnitudeScale = 2.0f;

            {
                const auto scale = static_cast<double> (magnitudeScale) / fftSize;

                for (int octave = 0; octave < WindowAnalysis::numOctaveBands; ++octave)
                {
                    const auto power = framePower[static_cast<size_t> (octave)] * scale * scale;

                    octavePower[static_cast<size_t> (octave)] += power;
                    octavePeak [static_cast<size_t> (octave)] =
                        std::max (octavePeak[static_cast<size_t> (octave)], power);
                }
            }

            for (int band = 0; band < WindowAnalysis::numBands; ++band)
            {
                const auto magnitude = peakMagnitude[static_cast<size_t> (band)]
                                         * magnitudeScale / static_cast<float> (fftSize);

                bandPower[static_cast<size_t> (band)] += static_cast<double> (magnitude) * magnitude;
                bandPeak [static_cast<size_t> (band)] = std::max (bandPeak[static_cast<size_t> (band)], magnitude);
            }

            ++frames;
        }

        if (frames == 0)
            return analysis;

        for (int band = 0; band < WindowAnalysis::numBands; ++band)
        {
            analysis.averageDb[static_cast<size_t> (band)] =
                toDecibels (bandPower[static_cast<size_t> (band)] / frames, SpectrumAnalyser::floorDb);

            analysis.peakDb[static_cast<size_t> (band)] =
                toDecibels (static_cast<double> (bandPeak[static_cast<size_t> (band)])
                                * bandPeak[static_cast<size_t> (band)],
                            SpectrumAnalyser::floorDb);
        }

        for (int octave = 0; octave < WindowAnalysis::numOctaveBands; ++octave)
        {
            analysis.octaveAverageDb[static_cast<size_t> (octave)] =
                toDecibels (octavePower[static_cast<size_t> (octave)] / frames, SpectrumAnalyser::floorDb);

            analysis.octavePeakDb[static_cast<size_t> (octave)] =
                toDecibels (octavePeak[static_cast<size_t> (octave)], SpectrumAnalyser::floorDb);
        }
    }

    analysis.valid = true;

    return analysis;
}

} // namespace aa::dsp
