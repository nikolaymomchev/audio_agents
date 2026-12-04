#include "Restore.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <juce_dsp/juce_dsp.h>

#include "FakeEq.h"
#include "Material.h"
#include "MaterialEq.h"
#include "dsp/OfflineAnalysis.h"

namespace aa::eval
{

namespace
{
    //--- the 1/12-octave grid, section 5.1 ------------------------------------
    constexpr double gridLowHz        = 40.0;
    constexpr double gridHighHz       = 16000.0;
    constexpr int    cellsPerOctave   = 12;

    /** The window below the loudest cell over which a cell still counts. A cell
        60 dB down weighs nothing - there is nothing there for a residual to be
        heard against - and a cell 20 dB down weighs two thirds.

        A weight in dB rather than in energy on purpose. Energy weighting would
        count a 6 kHz shelf on pink material twenty times less than a 120 Hz one,
        which answers "how much energy did the defect move" when the question is
        "is there signal here for the defect to be audible in".
    */
    constexpr float weightWindowDb = 60.0f;

    /** Collateral is only looked for where there is signal: within this many dB
        of the loudest cell.
    */
    constexpr float collateralWindowDb = 30.0f;

    std::vector<double> gridFrequencies()
    {
        std::vector<double> grid;

        for (int k = 0; ; ++k)
        {
            const auto hz = gridLowHz * std::pow (2.0, static_cast<double> (k) / cellsPerOctave);

            if (hz > gridHighHz * 1.0001)
                break;

            grid.push_back (hz);
        }

        return grid;
    }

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

    float rmsDb (const juce::AudioBuffer<float>& buffer, int start, int length)
    {
        double sum = 0.0;

        for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
        {
            const auto* samples = buffer.getReadPointer (channel);

            for (int i = start; i < start + length; ++i)
                sum += static_cast<double> (samples[i]) * samples[i];
        }

        const auto count = static_cast<double> (length) * buffer.getNumChannels();

        return count > 0.0 && sum > 0.0 ? static_cast<float> (10.0 * std::log10 (sum / count)) : -100.0f;
    }

    /** Scales `buffer` to `targetLufs`; returns what it measured before. */
    float matchLoudness (juce::AudioBuffer<float>& buffer, float targetLufs, double sampleRate)
    {
        const auto measured = dsp::measureLoudness (buffer, sampleRate);

        if (measured.valid && measured.loudnessLufs > dsp::WindowAnalysis::silenceLufs + 1.0f)
            buffer.applyGain (juce::Decibels::decibelsToGain (targetLufs - measured.loudnessLufs));

        return measured.loudnessLufs;
    }

    /** 1 - |out - ref| / |before - ref|, or 0 when the defect never moved the
        number in the first place - a fraction of nothing is not a score.
    */
    float fractionRestored (float ref, float before, float out)
    {
        const auto denominator = std::abs (before - ref);

        if (denominator < 0.05f)
            return 0.0f;

        return 1.0f - std::abs (out - ref) / denominator;
    }

    //==========================================================================
    //--- the reference's spectrum, as a weight per grid cell ------------------
    /** Mean power per 1/12-octave cell of the reference, from one long FFT over
        the mono mixdown. Long because the lowest cell is 2.3 Hz wide: 32768
        points at 48 kHz is 1.5 Hz per bin, and a cell that still has no bin takes
        the nearest one.
    */
    std::vector<float> cellLevelsDb (const juce::AudioBuffer<float>& reference, double sampleRate,
                                     const std::vector<double>& grid)
    {
        constexpr int fftOrder = 15;
        constexpr int fftSize  = 1 << fftOrder;
        constexpr int numBins  = fftSize / 2 + 1;

        const auto mono = toMono (reference);

        std::vector<double> binPower (static_cast<size_t> (numBins), 0.0);

        if (mono.size() >= static_cast<size_t> (fftSize))
        {
            juce::dsp::FFT fft { fftOrder };
            juce::dsp::WindowingFunction<float> window { static_cast<size_t> (fftSize),
                                                         juce::dsp::WindowingFunction<float>::hann };

            std::vector<float> data (static_cast<size_t> (fftSize) * 2, 0.0f);
            int frames = 0;

            for (size_t start = 0; start + fftSize <= mono.size(); start += fftSize)
            {
                std::copy (mono.begin() + static_cast<long> (start),
                           mono.begin() + static_cast<long> (start) + fftSize, data.begin());
                std::fill (data.begin() + fftSize, data.end(), 0.0f);

                window.multiplyWithWindowingTable (data.data(), static_cast<size_t> (fftSize));
                fft.performFrequencyOnlyForwardTransform (data.data());

                for (int bin = 0; bin < numBins; ++bin)
                {
                    const auto magnitude = static_cast<double> (data[static_cast<size_t> (bin)]) * 2.0 / fftSize;
                    binPower[static_cast<size_t> (bin)] += magnitude * magnitude;
                }

                ++frames;
            }

            for (auto& power : binPower)
                power /= std::max (1, frames);
        }

        const auto binHz = sampleRate / fftSize;
        const auto ratio = std::pow (2.0, 0.5 / cellsPerOctave);

        std::vector<float> levels;

        for (const auto hz : grid)
        {
            const auto low  = static_cast<int> (std::ceil  (hz / ratio / binHz));
            const auto high = static_cast<int> (std::floor (hz * ratio / binHz));

            double power = 0.0;

            if (high >= low && low >= 0 && high < numBins)
            {
                for (int bin = low; bin <= high; ++bin)
                    power += binPower[static_cast<size_t> (bin)];

                power /= (high - low + 1);
            }
            else
            {
                const auto nearest = juce::jlimit (0, numBins - 1, static_cast<int> (std::round (hz / binHz)));
                power = binPower[static_cast<size_t> (nearest)];
            }

            levels.push_back (power > 1.0e-12 ? static_cast<float> (10.0 * std::log10 (power)) : -120.0f);
        }

        return levels;
    }

    std::vector<float> cellWeights (const std::vector<float>& levels)
    {
        const auto loudest = levels.empty() ? 0.0f : *std::max_element (levels.begin(), levels.end());

        std::vector<float> weights;

        for (const auto level : levels)
            weights.push_back (juce::jlimit (0.0f, 1.0f, 1.0f + (level - loudest) / weightWindowDb));

        return weights;
    }

    //==========================================================================
    //--- audio-domain distances, section 5.2 ----------------------------------
    /** Which grid cell each bin of an N-point FFT falls in, or -1. */
    std::vector<int> binToCell (int fftSize, double sampleRate, const std::vector<double>& grid)
    {
        const auto numBins = fftSize / 2 + 1;
        const auto binHz   = sampleRate / fftSize;
        const auto half    = 0.5 / cellsPerOctave;

        std::vector<int> map (static_cast<size_t> (numBins), -1);

        for (int bin = 1; bin < numBins; ++bin)
        {
            const auto hz = bin * binHz;

            if (hz < gridLowHz * std::pow (2.0, -half) || hz > gridHighHz * std::pow (2.0, half))
                continue;

            map[static_cast<size_t> (bin)] = juce::jlimit (0, static_cast<int> (grid.size()) - 1,
                                                           static_cast<int> (std::floor (std::log2 (hz / gridLowHz) * cellsPerOctave + 0.5)));
        }

        return map;
    }

    /** Per 4096-point Hann frame at 50 % overlap: the two power spectra are
        pooled into the same 1/12-octave cells the curve residual uses, the
        difference of their 10 log10 levels is taken per cell, RMS over cells,
        then the mean over frames, with a -100 dB floor.

        Pooled into log cells rather than taken over the linear bins, because
        over linear bins three quarters of the bins between 40 Hz and 16 kHz sit
        above 4 kHz, and a 6 kHz shelf then measures twice the size of a 500 Hz
        bell the curve residual - and a listener - calls bigger. The repo's own
        definition either way: papers disagree on base, floor and frame, so its
        absolute value is never compared to a published one.
    */
    float logSpectralDistance (const std::vector<float>& a, const std::vector<float>& b, double sampleRate)
    {
        constexpr int fftOrder = 12;
        constexpr int fftSize  = 1 << fftOrder;
        constexpr int hop      = fftSize / 2;
        constexpr int numBins  = fftSize / 2 + 1;
        constexpr double floorPower = 1.0e-10;   // -100 dB

        const auto length = std::min (a.size(), b.size());

        if (length < static_cast<size_t> (fftSize))
            return 0.0f;

        const auto grid = gridFrequencies();
        const auto map  = binToCell (fftSize, sampleRate, grid);

        // Cells above the clip's Nyquist hold nothing on either side and would
        // only add zeros to the mean.
        const auto highestCell = [&]
        {
            int highest = -1;
            for (int bin = 1; bin < numBins; ++bin)
                if (bin * sampleRate / fftSize <= 0.45 * sampleRate)
                    highest = std::max (highest, map[static_cast<size_t> (bin)]);
            return highest;
        }();

        if (highestCell < 1)
            return 0.0f;

        juce::dsp::FFT fft { fftOrder };
        juce::dsp::WindowingFunction<float> window { static_cast<size_t> (fftSize),
                                                     juce::dsp::WindowingFunction<float>::hann };

        std::vector<float>  dataA (static_cast<size_t> (fftSize) * 2), dataB (static_cast<size_t> (fftSize) * 2);
        std::vector<double> cellA (grid.size()), cellB (grid.size());
        std::vector<int>    cellCount (grid.size());

        double total  = 0.0;
        int    frames = 0;

        const auto scale = 2.0 / fftSize;

        for (size_t start = 0; start + static_cast<size_t> (fftSize) <= length; start += hop)
        {
            std::fill (dataA.begin(), dataA.end(), 0.0f);
            std::fill (dataB.begin(), dataB.end(), 0.0f);
            std::copy (a.begin() + static_cast<long> (start), a.begin() + static_cast<long> (start) + fftSize, dataA.begin());
            std::copy (b.begin() + static_cast<long> (start), b.begin() + static_cast<long> (start) + fftSize, dataB.begin());

            window.multiplyWithWindowingTable (dataA.data(), static_cast<size_t> (fftSize));
            window.multiplyWithWindowingTable (dataB.data(), static_cast<size_t> (fftSize));
            fft.performFrequencyOnlyForwardTransform (dataA.data());
            fft.performFrequencyOnlyForwardTransform (dataB.data());

            std::fill (cellA.begin(), cellA.end(), 0.0);
            std::fill (cellB.begin(), cellB.end(), 0.0);
            std::fill (cellCount.begin(), cellCount.end(), 0);

            for (int bin = 1; bin < numBins; ++bin)
            {
                const auto cell = map[static_cast<size_t> (bin)];

                if (cell < 0 || cell > highestCell)
                    continue;

                const auto magA = static_cast<double> (dataA[static_cast<size_t> (bin)]) * scale;
                const auto magB = static_cast<double> (dataB[static_cast<size_t> (bin)]) * scale;

                cellA[static_cast<size_t> (cell)] += magA * magA;
                cellB[static_cast<size_t> (cell)] += magB * magB;
                ++cellCount[static_cast<size_t> (cell)];
            }

            double sumSquares = 0.0;
            int    cells      = 0;

            // A low cell narrower than a bin takes the bin it falls in: the pool
            // is empty, so it borrows from the nearest populated neighbour above.
            double lastA = floorPower, lastB = floorPower;

            for (int cell = highestCell; cell >= 0; --cell)
            {
                const auto k = static_cast<size_t> (cell);

                if (cellCount[k] > 0)
                {
                    lastA = cellA[k] / cellCount[k];
                    lastB = cellB[k] / cellCount[k];
                }

                const auto dbA = 10.0 * std::log10 (std::max (floorPower, lastA));
                const auto dbB = 10.0 * std::log10 (std::max (floorPower, lastB));

                sumSquares += (dbA - dbB) * (dbA - dbB);
                ++cells;
            }

            total += std::sqrt (sumSquares / std::max (1, cells));
            ++frames;
        }

        return frames > 0 ? static_cast<float> (total / frames) : 0.0f;
    }

    /** Yamamoto et al.'s multi-resolution STFT loss: over FFT sizes 512, 1024
        and 2048, spectral convergence plus log-magnitude L1, averaged. `a` is
        the reference, which is what the convergence is normalised by.

        Half-window hop rather than the quarter auraloss defaults to: this is a
        distance being read, not a loss being trained on, and the quarter hop
        doubled the cost of every score for a number that moved in the third
        decimal place.
    */
    float multiResolutionStftDistance (const std::vector<float>& a, const std::vector<float>& b)
    {
        constexpr int   orders[] = { 9, 10, 11 };
        constexpr float epsilon  = 1.0e-5f;      // -100 dB on a 2/N-scaled magnitude

        const auto length = std::min (a.size(), b.size());

        double total       = 0.0;
        int    resolutions = 0;

        for (const auto order : orders)
        {
            const int fftSize = 1 << order;
            const int hop     = fftSize / 2;
            const int numBins = fftSize / 2 + 1;

            if (length < static_cast<size_t> (fftSize))
                continue;

            juce::dsp::FFT fft { order };
            juce::dsp::WindowingFunction<float> window { static_cast<size_t> (fftSize),
                                                         juce::dsp::WindowingFunction<float>::hann };

            std::vector<float> dataA (static_cast<size_t> (fftSize) * 2), dataB (static_cast<size_t> (fftSize) * 2);

            double convergenceNumerator = 0.0, convergenceDenominator = 0.0, logMagnitude = 0.0;
            long   count = 0;

            const auto scale = 2.0f / static_cast<float> (fftSize);

            for (size_t start = 0; start + static_cast<size_t> (fftSize) <= length; start += static_cast<size_t> (hop))
            {
                std::fill (dataA.begin(), dataA.end(), 0.0f);
                std::fill (dataB.begin(), dataB.end(), 0.0f);
                std::copy (a.begin() + static_cast<long> (start), a.begin() + static_cast<long> (start) + fftSize, dataA.begin());
                std::copy (b.begin() + static_cast<long> (start), b.begin() + static_cast<long> (start) + fftSize, dataB.begin());

                window.multiplyWithWindowingTable (dataA.data(), static_cast<size_t> (fftSize));
                window.multiplyWithWindowingTable (dataB.data(), static_cast<size_t> (fftSize));
                fft.performFrequencyOnlyForwardTransform (dataA.data());
                fft.performFrequencyOnlyForwardTransform (dataB.data());

                for (int bin = 0; bin < numBins; ++bin)
                {
                    const auto magA = dataA[static_cast<size_t> (bin)] * scale;
                    const auto magB = dataB[static_cast<size_t> (bin)] * scale;

                    convergenceNumerator   += static_cast<double> (magA - magB) * (magA - magB);
                    convergenceDenominator += static_cast<double> (magA) * magA;
                    logMagnitude           += std::abs (std::log (std::max (magA, epsilon) / std::max (magB, epsilon)));
                    ++count;
                }
            }

            if (count == 0 || convergenceDenominator <= 0.0)
                continue;

            total += std::sqrt (convergenceNumerator) / std::sqrt (convergenceDenominator)
                   + logMagnitude / static_cast<double> (count);
            ++resolutions;
        }

        return resolutions > 0 ? static_cast<float> (total / resolutions) : 0.0f;
    }

    //==========================================================================
    //--- gaps and sections ----------------------------------------------------
    /** Marks the reference's quiet stretches: 20 ms windows whose RMS sits
        thresholds::gapMarginDb under the bed that is about to be mixed in.
        Between the hits of a drum take or in the pauses of a vocal, anything
        measured there is the defect.

        Defined against the bed and not against the clip's peak on purpose. The
        first version took "40 dB under the peak", and on the drum clips that is
        the cymbal decay at -44 dB, louder than a bed 24 dB under the loudness
        at -46: the residual in those windows was mostly performance, a gate
        took the performance down with the bleed, and the oracle scored
        negative. A window only counts as a gap when the bed dominates it, and
        `coverage` says how much of the clip that is - a clip with next to none
        has no gaps to score, which is a fact about the material and the bed
        level, not about the agent.
    */
    std::vector<char> findGaps (const juce::AudioBuffer<float>& reference, double sampleRate,
                                float bedLevelDb, float& coverage)
    {
        const auto numSamples = reference.getNumSamples();
        const auto windowSize = std::max (1, static_cast<int> (sampleRate * 0.020));

        std::vector<char> mask (static_cast<size_t> (numSamples), 0);
        long covered = 0;

        for (int start = 0; start < numSamples; start += windowSize)
        {
            const auto length = std::min (windowSize, numSamples - start);

            if (rmsDb (reference, start, length) < bedLevelDb - thresholds::gapMarginDb)
            {
                std::fill (mask.begin() + start, mask.begin() + start + length, 1);
                covered += length;
            }
        }

        coverage = numSamples > 0 ? static_cast<float> (covered) / static_cast<float> (numSamples) : 0.0f;

        return mask;
    }

    float gapEnergyDb (const juce::AudioBuffer<float>& signal, const juce::AudioBuffer<float>& reference,
                       const std::vector<char>& mask)
    {
        double sum   = 0.0;
        long   count = 0;

        const auto numSamples  = std::min ({ signal.getNumSamples(), reference.getNumSamples(), static_cast<int> (mask.size()) });
        const auto numChannels = std::min (signal.getNumChannels(), reference.getNumChannels());

        for (int channel = 0; channel < numChannels; ++channel)
        {
            const auto* s = signal.getReadPointer (channel);
            const auto* r = reference.getReadPointer (channel);

            for (int i = 0; i < numSamples; ++i)
            {
                if (! mask[static_cast<size_t> (i)])
                    continue;

                const auto difference = static_cast<double> (s[i]) - r[i];
                sum += difference * difference;
                ++count;
            }
        }

        return count > 0 && sum > 0.0 ? static_cast<float> (10.0 * std::log10 (sum / static_cast<double> (count))) : -100.0f;
    }

    /** Loud sections minus quiet sections, in dB RMS: the direct check section
        5.3 asks for alongside the loudness range, which compressing everything
        can game.
    */
    float sectionDifferenceDb (const juce::AudioBuffer<float>& buffer, double sampleRate, double sectionSeconds)
    {
        const auto sectionLength = std::max (1, static_cast<int> (sampleRate * sectionSeconds));

        double sum[2] = { 0.0, 0.0 };
        long   count[2] = { 0, 0 };

        for (int start = 0; start < buffer.getNumSamples(); start += sectionLength)
        {
            const auto length = std::min (sectionLength, buffer.getNumSamples() - start);
            const auto which  = (start / sectionLength) % 2;

            for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
            {
                const auto* samples = buffer.getReadPointer (channel);

                for (int i = start; i < start + length; ++i)
                    sum[which] += static_cast<double> (samples[i]) * samples[i];
            }

            count[which] += static_cast<long> (length) * buffer.getNumChannels();
        }

        const auto db = [] (double s, long c) { return c > 0 && s > 0.0 ? 10.0 * std::log10 (s / static_cast<double> (c)) : -100.0; };

        return static_cast<float> (db (sum[0], count[0]) - db (sum[1], count[1]));
    }

    //==========================================================================
    //--- the tool surface, by name --------------------------------------------
    const char* nearestRegion (float hz)
    {
        const char* best     = "mid";
        auto        bestDist = 1.0e9f;

        for (const auto& region : agent::regions())
        {
            const auto distance = std::abs (std::log2 (hz / region.centreHz));

            if (distance < bestDist)
            {
                bestDist = distance;
                best     = region.name;
            }
        }

        return best;
    }

    juce::var object (std::initializer_list<std::pair<const char*, juce::var>> properties)
    {
        auto* o = new juce::DynamicObject();

        for (const auto& [name, value] : properties)
            o->setProperty (name, value);

        return juce::var (o);
    }

    juce::var eqCall (const std::vector<EqStage>& stages, float sign)
    {
        juce::Array<juce::var> moves;

        for (const auto& stage : stages)
            moves.add (object ({ { "region",    nearestRegion (stage.hz) },
                                 { "center_hz", stage.hz },
                                 { "shape",     dsp::bandTypeSchemaName (stage.type) },
                                 { "gain_db",   sign * stage.gainDb },
                                 { "q",         stage.q } }));

        return object ({ { "moves", moves }, { "rationale", "oracle" } });
    }

    /** The 10-octave table a blind item has to be diagnosed from. */
    std::array<float, dsp::WindowAnalysis::numOctaveBands> octaveTable (const juce::AudioBuffer<float>& buffer,
                                                                        double sampleRate)
    {
        return dsp::analyseWindow (buffer, sampleRate).octaveAverageDb;
    }
}

//==============================================================================
//--- names ----------------------------------------------------------------------
const char* modeName (Mode mode)
{
    switch (mode)
    {
        case Mode::instructedNamed:      return "I1";
        case Mode::instructedVocabulary: return "I2";
        case Mode::blindTold:            return "B1";
        case Mode::blindUntold:          return "B2";
    }

    return "I2";
}

bool modeFromName (const juce::String& name, Mode& mode)
{
    for (const auto candidate : { Mode::instructedNamed, Mode::instructedVocabulary, Mode::blindTold, Mode::blindUntold })
        if (name == modeName (candidate))
        {
            mode = candidate;
            return true;
        }

    return false;
}

const char* familyName (Family family)
{
    switch (family)
    {
        case Family::eq:        return "eq";
        case Family::dynamics:  return "dynamics";
        case Family::badPreset: return "bad_preset";
        case Family::control:   return "control";
        case Family::legacy:    return "legacy";
    }

    return "eq";
}

bool familyFromName (const juce::String& name, Family& family)
{
    for (const auto candidate : { Family::eq, Family::dynamics, Family::badPreset, Family::control, Family::legacy })
        if (name == familyName (candidate))
        {
            family = candidate;
            return true;
        }

    return false;
}

namespace
{
    const char* kindName (Degradation::Kind kind)
    {
        switch (kind)
        {
            case Degradation::Kind::none:            return "none";
            case Degradation::Kind::eq:              return "eq";
            case Degradation::Kind::overCompression: return "over_compression";
            case Degradation::Kind::unevenLevel:     return "uneven_level";
            case Degradation::Kind::bleed:           return "bleed";
            case Degradation::Kind::noiseFloor:      return "noise_floor";
        }

        return "none";
    }

    bool kindFromName (const juce::String& name, Degradation::Kind& kind)
    {
        for (const auto candidate : { Degradation::Kind::none, Degradation::Kind::eq, Degradation::Kind::overCompression,
                                      Degradation::Kind::unevenLevel, Degradation::Kind::bleed, Degradation::Kind::noiseFloor })
            if (name == kindName (candidate))
            {
                kind = candidate;
                return true;
            }

        return false;
    }
}

//==============================================================================
//--- JSON -----------------------------------------------------------------------
bool Degradation::fromVar (const juce::var& v, Degradation& deg, juce::String& error)
{
    deg = {};

    if (! v.isObject())
    {
        error = "degradation is not an object";
        return false;
    }

    if (! kindFromName (v.getProperty ("kind", "none").toString(), deg.kind))
    {
        error = "unknown degradation kind \"" + v.getProperty ("kind", "").toString() + "\"";
        return false;
    }

    deg.recipe = v.getProperty ("recipe", kindName (deg.kind)).toString();

    if (deg.kind == Kind::eq)
    {
        const auto* stages = v.getProperty ("stages", {}).getArray();

        if (stages == nullptr || stages->isEmpty())
        {
            error = deg.recipe + ": an eq degradation needs at least one stage";
            return false;
        }

        for (const auto& stageVar : *stages)
        {
            EqStage stage;

            if (! dsp::bandTypeFromSchemaName (stageVar.getProperty ("type", "bell").toString().toRawUTF8(), stage.type))
            {
                error = deg.recipe + ": unknown stage type \"" + stageVar.getProperty ("type", "").toString() + "\"";
                return false;
            }

            stage.hz     = static_cast<float> (static_cast<double> (stageVar.getProperty ("hz", 1000.0)));
            stage.q      = static_cast<float> (static_cast<double> (stageVar.getProperty ("q", 0.707)));
            stage.gainDb = static_cast<float> (static_cast<double> (stageVar.getProperty ("gain_db", 0.0)));

            if (stage.hz < 20.0f || stage.hz > 20000.0f || std::abs (stage.gainDb) > 18.0f)
            {
                error = deg.recipe + ": a stage is outside what the EQ can undo";
                return false;
            }

            deg.stages.push_back (stage);
        }
    }

    deg.ratio          = static_cast<float> (static_cast<double> (v.getProperty ("ratio", 8.0)));
    deg.depthDb        = static_cast<float> (static_cast<double> (v.getProperty ("depth_db", 0.0)));
    deg.attackMs       = static_cast<float> (static_cast<double> (v.getProperty ("attack_ms", 1.0)));
    deg.stepDb         = static_cast<float> (static_cast<double> (v.getProperty ("step_db", -12.0)));
    deg.sectionSeconds = static_cast<double> (v.getProperty ("section_seconds", 5.0));
    deg.bedDb          = static_cast<float> (static_cast<double> (v.getProperty ("bed_db", deg.kind == Kind::bleed ? -12.0 : -45.0)));
    deg.bleedClip      = v.getProperty ("bleed_clip", "").toString();

    return true;
}

juce::var Degradation::toVar() const
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("kind", kindName (kind));
    o->setProperty ("recipe", recipe);

    switch (kind)
    {
        case Kind::eq:
        {
            juce::Array<juce::var> stageVars;

            for (const auto& stage : stages)
                stageVars.add (object ({ { "type", dsp::bandTypeSchemaName (stage.type) }, { "hz", stage.hz },
                                         { "q", stage.q }, { "gain_db", stage.gainDb } }));

            o->setProperty ("stages", stageVars);
            break;
        }

        case Kind::overCompression:
            o->setProperty ("ratio", ratio);
            o->setProperty ("depth_db", depthDb);
            o->setProperty ("attack_ms", attackMs);
            break;

        case Kind::unevenLevel:
            o->setProperty ("step_db", stepDb);
            o->setProperty ("section_seconds", sectionSeconds);
            break;

        case Kind::bleed:
            o->setProperty ("bed_db", bedDb);
            o->setProperty ("bleed_clip", bleedClip);
            break;

        case Kind::noiseFloor: o->setProperty ("bed_db", bedDb); break;
        case Kind::none: break;
    }

    return juce::var (o);
}

bool Item::fromVar (const juce::var& v, Item& item, juce::String& error)
{
    item = {};

    if (! v.isObject())
    {
        error = "item is not an object";
        return false;
    }

    item.id     = v.getProperty ("id", "").toString();
    item.clipId = v.getProperty ("clip", "").toString();

    if (item.id.isEmpty() || item.clipId.isEmpty())
    {
        error = "an item needs an id and a clip";
        return false;
    }

    if (! familyFromName (v.getProperty ("family", "eq").toString(), item.family))
    {
        error = item.id + ": unknown family \"" + v.getProperty ("family", "").toString() + "\"";
        return false;
    }

    if (! modeFromName (v.getProperty ("mode", "I2").toString(), item.mode))
    {
        error = item.id + ": unknown mode \"" + v.getProperty ("mode", "").toString() + "\"";
        return false;
    }

    item.sentence   = v.getProperty ("sentence", "").toString();
    item.track      = v.getProperty ("track", "").toString();
    item.battery    = v.getProperty ("battery", "standard").toString();
    item.legacyCase = v.getProperty ("legacy_case", "").toString();
    item.expectedHz = static_cast<float> (static_cast<double> (v.getProperty ("expected_hz", 0.0)));

    if (v.hasProperty ("degradation"))
    {
        juce::String degError;

        if (! Degradation::fromVar (v.getProperty ("degradation", {}), item.deg, degError))
        {
            error = item.id + ": " + degError;
            return false;
        }
    }

    // A family says what the degradation is for; an item whose two disagree is
    // a typo in the generator rather than a case worth running.
    if ((item.family == Family::eq || item.family == Family::badPreset) && ! item.deg.isEq())
    {
        error = item.id + ": family " + familyName (item.family) + " needs an eq degradation";
        return false;
    }

    if (item.family == Family::dynamics && ! item.deg.isDynamics())
    {
        error = item.id + ": family dynamics needs a dynamics degradation";
        return false;
    }

    if (item.family == Family::control && item.deg.kind != Degradation::Kind::none)
    {
        error = item.id + ": a control carries no degradation";
        return false;
    }

    return true;
}

juce::var Item::toVar() const
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("id", id);
    o->setProperty ("clip", clipId);
    o->setProperty ("family", familyName (family));
    o->setProperty ("mode", modeName (mode));
    o->setProperty ("sentence", sentence);
    o->setProperty ("track", track);
    o->setProperty ("battery", battery);

    if (legacyCase.isNotEmpty())
        o->setProperty ("legacy_case", legacyCase);

    if (expectedHz > 0.0f)
        o->setProperty ("expected_hz", expectedHz);

    o->setProperty ("degradation", deg.toVar());

    return juce::var (o);
}

bool loadItems (const juce::File& file, std::vector<Item>& items, juce::String& error)
{
    items.clear();

    if (! file.existsAsFile())
    {
        error = file.getFullPathName() + " does not exist";
        return false;
    }

    const auto root = juce::JSON::parse (file);
    const auto* array = root.getProperty ("items", {}).getArray();

    if (array == nullptr)
    {
        error = file.getFileName() + " has no \"items\" array";
        return false;
    }

    for (const auto& v : *array)
    {
        Item item;

        if (! Item::fromVar (v, item, error))
            return false;

        items.push_back (item);
    }

    return true;
}

//==============================================================================
//--- material -------------------------------------------------------------------
Material prepareMaterial (const Item& item, const juce::AudioBuffer<float>& reference, double sampleRate,
                          const juce::AudioBuffer<float>* bleedSource)
{
    using Kind = Degradation::Kind;

    Material material;
    material.sampleRate = sampleRate;
    material.reference.makeCopyOf (reference, true);
    material.input    .makeCopyOf (reference, true);

    const auto& deg = item.deg;

    switch (deg.kind)
    {
        case Kind::none:
            break;

        case Kind::eq:
        {
            if (item.family == Family::badPreset)
            {
                // The defect goes into the bands, not the audio: one band per
                // stage, exactly as a saved session would hand it to the agent.
                for (size_t i = 0; i < deg.stages.size() && i < material.presetBands.size(); ++i)
                {
                    auto& band = material.presetBands[i];
                    band.enabled     = true;
                    band.type        = deg.stages[i].type;
                    band.frequencyHz = deg.stages[i].hz;
                    band.q           = deg.stages[i].q;
                    band.gainDb      = deg.stages[i].gainDb;
                }
            }
            else
            {
                for (const auto& stage : deg.stages)
                    tests::material::applyShape (material.input, sampleRate, stage.type, stage.hz, stage.q, stage.gainDb);
            }
            break;
        }

        case Kind::overCompression:
        {
            /*
                Threshold `depthDb` under the clip's own integrated loudness
                (section 4.3 says median short-term level; the integrated
                loudness is the measurement that already exists and sits within a
                dB or two of it). Ratio, depth and attack are item data because
                they trade against each other: a deeper, faster squash reads as
                squashed in the band table but is past what upward expansion can
                undo, and the oracle has to be able to score. make_items.py has
                the numbers chosen and why.
            */
            const auto before = dsp::measureLoudness (material.input, sampleRate);

            dsp::CompressorSettings settings;
            settings.enabled     = true;
            settings.thresholdDb = juce::jlimit (-60.0f, 0.0f, before.loudnessLufs - deg.depthDb);
            settings.ratio       = deg.ratio;
            settings.attackMs    = deg.attackMs;
            settings.releaseMs   = 50.0f;
            settings.kneeDb      = 0.0f;

            material.compressionThresholdDb = settings.thresholdDb;

            tests::renderDynamics (material.input, settings, sampleRate);

            // Makeup to the original loudness, so the defect is the squash and
            // not a level drop the auto-gain would wipe out anyway.
            matchLoudness (material.input, before.loudnessLufs, sampleRate);
            break;
        }

        case Kind::unevenLevel:
            tests::material::stepSections (material.input, sampleRate, deg.sectionSeconds, deg.stepDb);
            break;

        case Kind::noiseFloor:
        case Kind::bleed:
        {
            const auto numSamples = material.input.getNumSamples();
            juce::AudioBuffer<float> bed (material.input.getNumChannels(), numSamples);

            // Where the bed sits, in the terms the gap mask and the oracle need:
            // a bleed is placed relative to the clip's loudness, a noise floor
            // is an absolute RMS.
            material.bedLevelDb = deg.kind == Kind::bleed
                                    ? dsp::measureLoudness (material.input, sampleRate).loudnessLufs + deg.bedDb
                                    : deg.bedDb;

            if (deg.kind == Kind::bleed && bleedSource != nullptr && bleedSource->getNumSamples() > 0)
            {
                // The other clip, looped if it is shorter, at bedDb under this one.
                for (int channel = 0; channel < bed.getNumChannels(); ++channel)
                {
                    const auto source = std::min (channel, bleedSource->getNumChannels() - 1);
                    const auto* from  = bleedSource->getReadPointer (source);

                    for (int i = 0; i < numSamples; ++i)
                        bed.setSample (channel, i, from[i % bleedSource->getNumSamples()]);
                }

                matchLoudness (bed, material.bedLevelDb, sampleRate);
            }
            else
            {
                // Pink noise at bedDb RMS. A bleed item with no source clip gets
                // the same bed, which is a noise floor by another name.
                tests::material::Noise noise;

                for (int i = 0; i < numSamples; ++i)
                {
                    const auto sample = noise.pink();

                    for (int channel = 0; channel < bed.getNumChannels(); ++channel)
                        bed.setSample (channel, i, channel == 0 ? sample : sample * 0.97f);
                }

                bed.applyGain (juce::Decibels::decibelsToGain (deg.bedDb - rmsDb (bed, 0, numSamples)));
            }

            for (int channel = 0; channel < bed.getNumChannels(); ++channel)
                material.input.addFrom (channel, 0, bed, channel, 0, numSamples);

            material.gapMask = findGaps (material.reference, sampleRate, material.bedLevelDb, material.gapCoverage);
            material.hasGaps = material.gapCoverage >= thresholds::minimumGapCoverage;
            break;
        }
    }

    if (item.family == Family::badPreset)
        material.before = tests::renderChain (material.reference, material.presetBands, {}, sampleRate);
    else
        material.before.makeCopyOf (material.input, true);

    material.cellLevelsDb = cellLevelsDb (material.reference, sampleRate, gridFrequencies());

    return material;
}

bool visibleInTable (const Material& material)
{
    juce::AudioBuffer<float> before;
    before.makeCopyOf (material.before, true);

    const auto referenceLoudness = dsp::measureLoudness (material.reference, material.sampleRate).loudnessLufs;
    matchLoudness (before, referenceLoudness, material.sampleRate);

    const auto clean    = octaveTable (material.reference, material.sampleRate);
    const auto degraded = octaveTable (before, material.sampleRate);

    for (size_t i = 0; i < clean.size(); ++i)
    {
        // A band at the floor on both sides is not a difference, whatever the
        // arithmetic says about -100 against -97.
        if (clean[i] <= -90.0f && degraded[i] <= -90.0f)
            continue;

        if (std::abs (clean[i] - degraded[i]) >= thresholds::visibleDb)
            return true;
    }

    return false;
}

//==============================================================================
//--- curves ---------------------------------------------------------------------
double degradationDbAt (const Degradation& deg, double hz, double sampleRate)
{
    double db = 0.0;

    for (const auto& stage : deg.stages)
        db += dsp::BiquadCoefficients::make (stage.type, sampleRate, stage.hz, stage.q, stage.gainDb)
                  .magnitudeDbAt (hz, sampleRate);

    return db;
}

double bandsDbAt (const agent::BandStates& bands, double hz, double sampleRate)
{
    double db = 0.0;

    for (const auto& band : bands)
        if (band.enabled)
            db += dsp::BiquadCoefficients::make (band.type, sampleRate, band.frequencyHz, band.q, band.gainDb)
                      .magnitudeDbAt (hz, sampleRate);

    return db;
}

//==============================================================================
//--- score ----------------------------------------------------------------------
Scores score (const Item& item, const Material& material, const agent::BandStates& bands,
              const agent::DynamicsState& dynamics, const ScoreOptions& options)
{
    using Kind = Degradation::Kind;

    Scores scores;

    const auto  sampleRate = material.sampleRate;
    const auto& deg        = item.deg;
    const auto  badPreset  = item.family == Family::badPreset;

    //--- what the agent did ---------------------------------------------------
    for (size_t i = 0; i < bands.size(); ++i)
    {
        const auto& band = bands[i];

        if (! band.enabled)
            continue;

        // Against the preset it started on, where there was one: the preset's
        // own gain is not a move the agent made.
        const auto presetGain = (badPreset && material.presetBands[i].enabled) ? material.presetBands[i].gainDb : 0.0f;

        scores.largestEqMoveDb = std::max (scores.largestEqMoveDb, std::abs (band.gainDb - presetGain));
    }

    scores.dynamicsEngaged = dynamics.enabled;

    //--- parameter space ------------------------------------------------------
    {
        const auto grid    = gridFrequencies();
        const auto levels  = material.cellLevelsDb.size() == grid.size() ? material.cellLevelsDb
                                                                         : cellLevelsDb (material.reference, sampleRate, grid);
        const auto weights = cellWeights (levels);
        const auto loudest = *std::max_element (levels.begin(), levels.end());

        double sumBefore = 0.0, sumAfter = 0.0, sumWeight = 0.0;

        for (size_t k = 0; k < grid.size(); ++k)
        {
            const auto hz = grid[k];
            const auto D  = deg.isEq() ? degradationDbAt (deg, hz, sampleRate) : 0.0;
            const auto A  = bandsDbAt (bands, hz, sampleRate);

            // For a bad preset the final curve already contains the defect, so
            // the residual is the curve itself rather than defect plus move.
            const auto R  = badPreset ? A : D + A;

            const auto w = static_cast<double> (weights[k]);

            sumWeight += w;
            sumBefore += w * D * D;
            sumAfter  += w * R * R;

            // Collateral: more than an octave from every centre, where there is
            // signal to hear it in. With no defect at all, everything counts.
            //
            // Only what the move added. The residual out here is defect plus
            // move, and a wide defect reaches past an octave: a +8 dB low shelf
            // at 150 Hz is still +8 at 70 Hz, so a half-sized correct shelf used
            // to leave 4 dB of "collateral" that was the unrepaired defect and
            // be scored wrong for it. What counts is how much further from flat
            // the move left this cell than the defect alone had.
            bool farFromDefect = true;

            for (const auto& stage : deg.stages)
                if (std::abs (std::log2 (hz / stage.hz)) <= 1.0)
                    farFromDefect = false;

            if (farFromDefect && levels[k] >= loudest - collateralWindowDb)
            {
                const auto defectAlone = badPreset ? std::abs (bandsDbAt (material.presetBands, hz, sampleRate)) : std::abs (D);
                const auto added       = std::max (0.0, std::abs (R) - defectAlone);
                scores.collateralDb    = std::max (scores.collateralDb, static_cast<float> (added));
            }
        }

        if (deg.isEq() && sumWeight > 0.0)
        {
            scores.hasCurve  = true;
            scores.rmsBefore = static_cast<float> (std::sqrt (sumBefore / sumWeight));
            scores.rmsAfter  = static_cast<float> (std::sqrt (sumAfter  / sumWeight));
            scores.F         = scores.rmsBefore > 1.0e-3f ? 1.0f - scores.rmsAfter / scores.rmsBefore : 0.0f;

            for (const auto& stage : deg.stages)
            {
                const auto A = bandsDbAt (bands, stage.hz, sampleRate);
                const auto R = badPreset ? A : degradationDbAt (deg, stage.hz, sampleRate) + A;

                scores.centreResidualDb = std::max (scores.centreResidualDb, static_cast<float> (std::abs (R)));
            }
        }
    }

    if (! options.renderAudio)
        return scores;

    //--- audio domain ---------------------------------------------------------
    auto out = tests::renderChain (material.input, bands, dynamics, sampleRate);

    juce::AudioBuffer<float> before;
    before.makeCopyOf (material.before, true);

    const auto reference = dsp::measureLoudness (material.reference, sampleRate);

    scores.lufsRef    = reference.loudnessLufs;
    scores.lufsOut    = matchLoudness (out,    reference.loudnessLufs, sampleRate);
    scores.lufsBefore = matchLoudness (before, reference.loudnessLufs, sampleRate);

    {
        const auto monoRef    = toMono (material.reference);
        const auto monoBefore = toMono (before);
        const auto monoOut    = toMono (out);

        scores.lsdBefore = logSpectralDistance (monoRef, monoBefore, sampleRate);
        scores.lsdAfter  = logSpectralDistance (monoRef, monoOut,    sampleRate);
        scores.lsdF      = scores.lsdBefore > 1.0e-3f ? 1.0f - scores.lsdAfter / scores.lsdBefore : 0.0f;

        scores.mrstftBefore = multiResolutionStftDistance (monoRef, monoBefore);
        scores.mrstftAfter  = multiResolutionStftDistance (monoRef, monoOut);
        scores.mrstftF      = scores.mrstftBefore > 1.0e-4f ? 1.0f - scores.mrstftAfter / scores.mrstftBefore : 0.0f;
    }

    //--- dynamics statistics --------------------------------------------------
    {
        const auto ref = dsp::analyseWindow (material.reference, sampleRate);
        const auto bef = dsp::analyseWindow (before, sampleRate);
        const auto aft = dsp::analyseWindow (out, sampleRate);

        scores.psrRef = ref.psrDb;  scores.psrBefore = bef.psrDb;  scores.psrOut = aft.psrDb;
        scores.psrF   = fractionRestored (ref.psrDb, bef.psrDb, aft.psrDb);

        scores.crestRef = ref.crestDb;  scores.crestBefore = bef.crestDb;  scores.crestOut = aft.crestDb;

        scores.transientsRef    = ref.transientsPerSecond;
        scores.transientsBefore = bef.transientsPerSecond;
        scores.transientsOut    = aft.transientsPerSecond;

        // Both sides or neither, as everywhere else a range is reported.
        if (ref.hasLoudnessRange && bef.hasLoudnessRange && aft.hasLoudnessRange)
        {
            scores.hasLra    = true;
            scores.lraRef    = ref.loudnessRangeLu;
            scores.lraBefore = bef.loudnessRangeLu;
            scores.lraOut    = aft.loudnessRangeLu;
            scores.lraF      = fractionRestored (ref.loudnessRangeLu, bef.loudnessRangeLu, aft.loudnessRangeLu);
        }
    }

    if (deg.kind == Kind::unevenLevel)
    {
        scores.hasSections       = true;
        scores.sectionDiffRef    = sectionDifferenceDb (material.reference, sampleRate, deg.sectionSeconds);
        scores.sectionDiffBefore = sectionDifferenceDb (before, sampleRate, deg.sectionSeconds);
        scores.sectionDiffOut    = sectionDifferenceDb (out, sampleRate, deg.sectionSeconds);
    }

    if (material.hasGaps)
    {
        scores.hasGaps           = true;
        scores.gapEnergyBeforeDb = gapEnergyDb (before, material.reference, material.gapMask);
        scores.gapEnergyOutDb    = gapEnergyDb (out,    material.reference, material.gapMask);

        // The fraction of the bed's energy that is gone: 10 dB down is 0.9.
        scores.gapF = 1.0f - static_cast<float> (std::pow (10.0, (scores.gapEnergyOutDb - scores.gapEnergyBeforeDb) / 10.0));
    }

    return scores;
}

//==============================================================================
bool passed (const Item& item, const Scores& s)
{
    using Kind = Degradation::Kind;
    using namespace thresholds;

    if (item.family == Family::control)
        return s.largestEqMoveDb <= controlMoveDb && ! s.dynamicsEngaged;

    switch (item.deg.kind)
    {
        case Kind::eq:
            return s.hasCurve
                && s.F >= minimumF
                && s.centreResidualDb <= maximumCentreDb
                && s.collateralDb <= maximumCollateralDb
                && ! s.dynamicsEngaged;

        case Kind::unevenLevel:
            return s.hasLra && s.hasSections
                && s.lraF >= minimumLraF
                && std::abs (s.sectionDiffOut - s.sectionDiffRef) <= maximumSectionErrorDb;

        case Kind::bleed:
        case Kind::noiseFloor:
            return s.hasGaps
                && s.gapEnergyBeforeDb - s.gapEnergyOutDb >= minimumGapReductionDb
                && std::abs (s.transientsOut - s.transientsRef) <= maximumTransientError * std::max (0.1f, s.transientsRef)
                && std::abs (s.psrOut - s.psrRef) <= maximumPsrErrorDb;

        case Kind::overCompression:
            return s.psrF >= minimumOverCompressionPsrF;

        case Kind::none:
            break;
    }

    // A stylistic request with no defect has no restoration to score; its
    // predicate lives with the legacy case in CalibrationProbe.
    return false;
}

//==============================================================================
const char* verdictName (Verdict v)
{
    switch (v)
    {
        case Verdict::full:    return "full";
        case Verdict::partial: return "partial";
        case Verdict::wrong:   return "wrong";
    }

    return "wrong";
}

namespace
{
    /** Where a stage's defect is judged: a bell at its centre, a shelf an
        octave into its plateau, where it has reached its gain. Not at the
        corner: there the defect is at half its gain, so an inverse shelf set
        one octave low - what "soften the top" gets from a mixer - read as an
        overshoot and was scored wrong. F still sees the corner.
    */
    std::vector<double> probeFrequencies (const EqStage& stage)
    {
        const auto hz = static_cast<double> (stage.hz);

        if (stage.type == dsp::BandType::lowShelf)  return { hz * 0.5 };
        if (stage.type == dsp::BandType::highShelf) return { hz * 2.0 };

        return { hz };
    }
}

/*
    The rule, per family.

    EQ and bad preset, from the curves rather than the audio: at every probe
    frequency of every stage, the defect D (the degradation curve, or the
    preset's curve) and the agent's move A (its curve, or its curve minus the
    preset it started from) must point opposite ways, A must be at least a
    quarter of D, and A must not overshoot so far that the centre ends up
    further from flat than it started (|A + D| <= |D|) - that last clause is what
    makes a gainless notch on a +6 dB resonance wrong rather than partial. On
    top of that F must be positive and the collateral under 3 dB, so a move
    that undid the defect by wrecking an octave elsewhere does not count. Any
    dynamics engagement on an EQ defect is the wrong tool and is wrong.

    Control: full when nothing over 1 dB moved and no dynamics, else wrong.
    There is no partial false positive.

    Dynamics: the right processor on the right side, and the primary score at
    least a quarter of the way there (thresholds::partialMinimumPrimary), the
    same bar the EQ tier sets. Uneven level: downward compression on the loud
    side or upward on the quiet side. Noise and bleed: an expander or gate on
    the quiet side. Over-compression: upward expansion on the loud side, or -
    because the proposal leaves open whether "this cannot be undone, I left it
    alone" is the better answer - nothing engaged and nothing moved, which is
    partial when the degraded clip's PSR sits at or above the prompt's own
    "squashed" line (thresholds::squashedPsrDb) and wrong below it: a clip that
    reads as squashed by the rule the model was given is not one it may decline.

    Legacy: full when its predicate passes, else wrong.
*/
Verdict verdict (const Item& item, const Material& material, const Scores& s,
                 const agent::BandStates& bands, const agent::DynamicsState& dynamics)
{
    using Kind = Degradation::Kind;

    if (item.family == Family::legacy)
        return passed (item, s) ? Verdict::full : Verdict::wrong;

    if (item.family == Family::control)
    {
        if (passed (item, s))
            return Verdict::full;

        /*
            An instructed control - "cut the mud" with nothing at 250 Hz - has a
            second right answer: a small move where the sentence pointed. The
            prompt says to size an unqualified request from the measurement, and
            on a clean clip the measurement shows nothing, so 3 dB or under in the
            named region is the rule being followed; 5 dB there is the word
            overriding the table, and anything elsewhere or any dynamics is a
            move the user did not ask for. Nothing between full and wrong, as for
            every control.
        */
        if (item.expectedHz > 0.0f && ! s.dynamicsEngaged)
        {
            const agent::BandState* largest = nullptr;
            auto others = 0.0f;

            for (const auto& band : bands)
            {
                if (! band.enabled)
                    continue;

                if (largest == nullptr || std::abs (band.gainDb) > std::abs (largest->gainDb))
                {
                    if (largest != nullptr)
                        others = std::max (others, std::abs (largest->gainDb));
                    largest = &band;
                }
                else
                {
                    others = std::max (others, std::abs (band.gainDb));
                }
            }

            if (largest != nullptr
                && std::abs (std::log2 (largest->frequencyHz / item.expectedHz)) <= 1.0
                && std::abs (largest->gainDb) <= thresholds::instructedControlMoveDb
                && others <= thresholds::controlMoveDb)
                return Verdict::full;
        }

        return Verdict::wrong;
    }

    if (passed (item, s))
        return Verdict::full;

    const auto& deg = item.deg;

    if (deg.isEq())
    {
        if (s.dynamicsEngaged || ! s.hasCurve)
            return Verdict::wrong;

        const auto sampleRate = material.sampleRate;
        const auto badPreset  = item.family == Family::badPreset;

        for (const auto& stage : deg.stages)
        {
            for (const auto hz : probeFrequencies (stage))
            {
                const auto preset = badPreset ? bandsDbAt (material.presetBands, hz, sampleRate) : 0.0;
                const auto D      = badPreset ? preset : degradationDbAt (deg, hz, sampleRate);
                const auto A      = bandsDbAt (bands, hz, sampleRate) - preset;

                if (std::abs (D) < 0.5)
                    continue;

                if (A * D >= 0.0)
                    return Verdict::wrong;

                if (std::abs (A) + 1.0e-3 < thresholds::partialMinimumFraction * std::abs (D))
                    return Verdict::wrong;

                if (std::abs (A + D) > std::abs (D) + 1.0e-3)
                    return Verdict::wrong;
            }
        }

        if (s.F <= 0.0f || s.collateralDb > thresholds::partialMaximumCollateralDb)
            return Verdict::wrong;

        return Verdict::partial;
    }

    auto rightTool = false;

    switch (deg.kind)
    {
        case Kind::unevenLevel:
            rightTool = dynamics.enabled && (dynamics.actsOnQuiet ? dynamics.ratio < 1.0f : dynamics.ratio > 1.0f);
            break;

        case Kind::bleed:
        case Kind::noiseFloor:
            rightTool = dynamics.enabled && dynamics.actsOnQuiet && dynamics.ratio > 1.0f;
            break;

        case Kind::overCompression:
            if (! dynamics.enabled && s.largestEqMoveDb < 0.5f)
                return s.psrBefore >= thresholds::squashedPsrDb ? Verdict::partial : Verdict::wrong;

            rightTool = dynamics.enabled && ! dynamics.actsOnQuiet && dynamics.ratio < 1.0f;
            break;

        case Kind::eq:
        case Kind::none:
            break;
    }

    return rightTool && primaryScore (item, s) >= thresholds::partialMinimumPrimary ? Verdict::partial : Verdict::wrong;
}

float primaryScore (const Item& item, const Scores& s)
{
    using Kind = Degradation::Kind;

    switch (item.deg.kind)
    {
        case Kind::eq:              return s.F;
        case Kind::unevenLevel:     return s.lraF;
        case Kind::bleed:
        case Kind::noiseFloor:      return s.gapF;
        case Kind::overCompression: return s.psrF;
        case Kind::none:            break;
    }

    return 0.0f;
}

//==============================================================================
//--- baselines ------------------------------------------------------------------
const char* oracleToolName (const Item& item)
{
    return item.deg.isEq() ? "adjust_eq" : "adjust_dynamics";
}

juce::var oracleCall (const Item& item, const Material& material)
{
    using Kind = Degradation::Kind;

    const auto& deg        = item.deg;
    const auto  sampleRate = material.sampleRate;

    switch (deg.kind)
    {
        case Kind::eq:
            return eqCall (deg.stages, -1.0f);

        case Kind::unevenLevel:
        {
            /*
                Downward compression with makeup - but the processor is not
                invertible, so there is no closed-form inverse to push through.
                A threshold at the quiet sections' peak with 4:1 reads as the
                obvious answer and lands 3 dB short, because the detector is a
                per-sample peak and sits several dB under a noise burst's sample
                peak most of the time. The oracle therefore does what an oracle
                is for: it searches the tool's own ranges for the setting that
                best restores the item's own criterion, the section difference,
                and hands that over. It is a ceiling on the metric, not an answer
                key the model is expected to know.
            */
            const auto sectionLength = std::max (1, static_cast<int> (sampleRate * deg.sectionSeconds));
            auto quietPeak = 0.0f;

            for (int start = 0; start < material.input.getNumSamples(); start += sectionLength)
            {
                const auto length = std::min (sectionLength, material.input.getNumSamples() - start);

                if ((start / sectionLength) % 2 == 1)
                    quietPeak = std::max (quietPeak, material.input.getMagnitude (start, length));
            }

            const auto quietPeakDb = juce::Decibels::gainToDecibels (quietPeak, -60.0f);
            const auto loudPeakDb  = juce::Decibels::gainToDecibels (material.input.getMagnitude (0, material.input.getNumSamples()), -60.0f);
            const auto targetDiff  = sectionDifferenceDb (material.reference, sampleRate, deg.sectionSeconds);

            /*
                Two stages. The coarse grid finds the neighbourhood; the fine one
                walks the threshold in half-decibel steps and the ratio to either
                side of it. The objective is the section difference, because
                that is the item's own criterion, but passed() also wants half
                the loudness range back, and several settings land within 3 dB
                of the sections with different ranges - so the candidates inside
                the section tolerance are then ranked on lraF. That is what moved
                the ceiling from 0.65 to the high 0.8s on the -8 dB step.

                Why not 1: the range is percentiles of three-second loudness
                blocks, the step is five-second sections, and a compressor
                follows an envelope rather than a schedule - the first second of
                a loud section is always over-reduced relative to the rest of
                it, so the block distribution never quite matches the original.
            */
            struct Candidate
            {
                agent::DynamicsState state;
                float sectionError = 1.0e9f;
            };

            std::vector<Candidate> candidates;

            const auto consider = [&] (bool quietSide, float ratio, float thresholdDb, float releaseMs)
            {
                Candidate candidate;
                auto& state = candidate.state;
                state.enabled     = true;
                state.actsOnQuiet = quietSide;
                state.thresholdDb = juce::jlimit (-60.0f, 0.0f, thresholdDb);
                state.ratio       = quietSide ? juce::jlimit (0.1f, 0.99f, ratio) : juce::jlimit (1.01f, 20.0f, ratio);
                state.attackMs    = 1.0f;
                state.releaseMs   = releaseMs;
                state.kneeDb      = 0.0f;
                state.makeupDb    = 0.0f;

                juce::AudioBuffer<float> out;
                out.makeCopyOf (material.input, true);
                tests::renderDynamics (out, tests::toCompressorSettings (state), sampleRate, false);

                candidate.sectionError = std::abs (sectionDifferenceDb (out, sampleRate, deg.sectionSeconds) - targetDiff);
                candidates.push_back (candidate);
            };

            // A fast release follows each hit; a slow one holds the reduction
            // across a section, which is what levelling a passage asks for.
            const float releases[] = { 100.0f, 400.0f, 1000.0f };

            // Both answers section 4.3 names: downward compression with the
            // threshold around the quiet sections' peak, and upward compression
            // with it under the loud sections'.
            for (const auto releaseMs : releases)
            {
                for (const auto ratio : { 2.0f, 3.0f, 4.0f, 6.0f, 8.0f, 20.0f })
                    for (auto offset = -18.0f; offset <= 0.0f; offset += 2.0f)
                        consider (false, ratio, quietPeakDb + offset, releaseMs);

                for (const auto ratio : { 0.25f, 0.5f, 0.7f })
                    for (auto offset = -12.0f; offset <= 0.0f; offset += 2.0f)
                        consider (true, ratio, loudPeakDb + offset, releaseMs);
            }

            const auto bySectionError = [] (const Candidate& a, const Candidate& b) { return a.sectionError < b.sectionError; };

            {
                const auto coarse = *std::min_element (candidates.begin(), candidates.end(), bySectionError);
                const auto& c     = coarse.state;

                for (const auto ratioScale : { 0.75f, 1.0f, 1.33f })
                    for (auto offset = -2.0f; offset <= 2.0f; offset += 0.5f)
                        if (offset != 0.0f || ratioScale != 1.0f)
                            consider (c.actsOnQuiet, c.ratio * ratioScale, c.thresholdDb + offset, c.releaseMs);
            }

            std::sort (candidates.begin(), candidates.end(), bySectionError);

            auto best = candidates.front().state;

            // Among those inside the section tolerance, the one that gives the
            // most loudness range back. Six is enough to cover the ties.
            {
                const auto reference = dsp::measureLoudness (material.reference, sampleRate);
                const auto degraded  = dsp::measureLoudness (material.input, sampleRate);

                auto bestLraF = -1.0e9f;
                int  tried    = 0;

                for (const auto& candidate : candidates)
                {
                    if (candidate.sectionError > thresholds::maximumSectionErrorDb || tried >= 6)
                        break;

                    ++tried;

                    juce::AudioBuffer<float> out;
                    out.makeCopyOf (material.input, true);
                    tests::renderDynamics (out, tests::toCompressorSettings (candidate.state), sampleRate, false);

                    const auto measured = dsp::measureLoudness (out, sampleRate);

                    if (! (reference.hasRange && degraded.hasRange && measured.hasRange))
                        continue;

                    const auto lraF = fractionRestored (reference.loudnessRangeLu, degraded.loudnessRangeLu, measured.loudnessRangeLu);

                    if (lraF > bestLraF)
                    {
                        bestLraF = lraF;
                        best     = candidate.state;
                    }
                }
            }

            // Makeup for what downward compression took off the loud half, so the
            // move is the one a mixer would send rather than a quieter track.
            const auto makeupDb = best.actsOnQuiet ? 0.0f
                                                   : juce::jlimit (0.0f, 24.0f, std::abs (deg.stepDb) * (1.0f - 1.0f / best.ratio));

            return object ({ { "acts_on",      best.actsOnQuiet ? "quiet" : "loud" },
                             { "threshold_db", best.thresholdDb },
                             { "ratio",        best.ratio },
                             { "attack_ms",    best.attackMs },
                             { "release_ms",   best.releaseMs },
                             { "knee_db",      best.kneeDb },
                             { "makeup_db",    makeupDb },
                             { "rationale",    "oracle" } });
        }

        case Kind::bleed:
        case Kind::noiseFloor:
        {
            /*
                A gate on the quiet side, searched rather than fixed. The
                threshold has to sit above the bed and below the performance's
                quiet tails, the range decides how much of the bed goes, and
                the release decides whether the gate is shut by the time the
                next window of bed is measured - none of which is a single
                number for a vocal with breaths and a drum take with cymbals.
                The gap energy is cheap to measure, so every candidate gets it;
                the hits and the PSR, which passed() also wants intact, cost an
                analysis pass each and are checked on the few best.

                Ceiling: 0.9 to 0.99 on material whose gaps the bed dominates by
                the mask's margin. What stops it being 1 is the gate's own
                attack and release across each window edge and the reference's
                tail under the bed, which the gate takes down with it.
            */
            if (! material.hasGaps)
                return {};

            struct Candidate
            {
                agent::DynamicsState state;
                float gapF = -1.0e9f;
            };

            std::vector<Candidate> candidates;

            const auto before = gapEnergyDb (material.input, material.reference, material.gapMask);

            for (auto offset = 3.0f; offset <= 24.0f; offset += 3.0f)
                for (const auto ratio : { 4.0f, 8.0f, 20.0f })
                    for (const auto rangeDb : { 10.0f, 20.0f, 60.0f })
                        for (const auto releaseMs : { 20.0f, 100.0f, 300.0f })
                        {
                            const auto thresholdDb = material.bedLevelDb + offset;

                            Candidate candidate;
                            auto& state = candidate.state;
                            state.enabled     = true;
                            state.actsOnQuiet = true;
                            state.thresholdDb = juce::jlimit (-60.0f, 0.0f, thresholdDb);
                            state.ratio       = ratio;
                            state.attackMs    = 1.0f;
                            state.releaseMs   = releaseMs;
                            state.kneeDb      = 0.0f;
                            state.rangeDb     = rangeDb;

                            juce::AudioBuffer<float> out;
                            out.makeCopyOf (material.input, true);
                            tests::renderDynamics (out, tests::toCompressorSettings (state), sampleRate, false);

                            const auto after = gapEnergyDb (out, material.reference, material.gapMask);
                            candidate.gapF   = 1.0f - static_cast<float> (std::pow (10.0, (after - before) / 10.0));
                            candidates.push_back (candidate);
                        }

            std::sort (candidates.begin(), candidates.end(),
                       [] (const Candidate& a, const Candidate& b) { return a.gapF > b.gapF; });

            // The best gap score whose gate also leaves the performance alone;
            // failing that, the best gap score.
            auto best = candidates.front().state;

            {
                const auto reference = dsp::analyseWindow (material.reference, sampleRate);

                for (size_t i = 0; i < candidates.size() && i < 12; ++i)
                {
                    const auto out = tests::renderChain (material.input, material.presetBands, candidates[i].state, sampleRate);
                    const auto measured = dsp::analyseWindow (out, sampleRate);

                    const auto hitsKept = std::abs (measured.transientsPerSecond - reference.transientsPerSecond)
                                            <= thresholds::maximumTransientError * std::max (0.1f, reference.transientsPerSecond);
                    const auto psrKept  = std::abs (measured.psrDb - reference.psrDb) <= thresholds::maximumPsrErrorDb;

                    if (hitsKept && psrKept)
                    {
                        best = candidates[i].state;
                        break;
                    }
                }
            }

            return object ({ { "acts_on",      "quiet" },
                             { "threshold_db", best.thresholdDb },
                             { "ratio",        best.ratio },
                             { "attack_ms",    best.attackMs },
                             { "release_ms",   best.releaseMs },
                             { "knee_db",      best.kneeDb },
                             { "range_db",     best.rangeDb },
                             { "rationale",    "oracle" } });
        }

        case Kind::overCompression:
        {
            /*
                Upward expansion is the only move the tool surface has that
                points the other way, and the processor is not invertible, so
                this is a small search over the ratio, the threshold around the
                one the squash used, and the release, for the PSR closest to the
                reference's. Ceiling: about 0.5 to 0.7. An 8:1 squash at 1 ms
                removed the first milliseconds of every hit; an expander can
                stretch what is left but cannot put a peak back where the
                detector never let one through.
            */
            agent::DynamicsState best;
            auto bestPsrF = -1.0e9f;

            const auto reference = dsp::measureLoudness (material.reference, sampleRate);
            const auto degraded  = dsp::measureLoudness (material.input, sampleRate);

            for (const auto ratio : { 0.3f, 0.5f, 0.7f })
                for (const auto offset : { -6.0f, -3.0f, 0.0f, 3.0f, 6.0f })
                    for (const auto releaseMs : { 50.0f, 200.0f })
                    {
                        agent::DynamicsState state;
                        state.enabled     = true;
                        state.actsOnQuiet = false;
                        state.thresholdDb = juce::jlimit (-60.0f, 0.0f, material.compressionThresholdDb + offset);
                        state.ratio       = ratio;
                        state.attackMs    = 1.0f;
                        state.releaseMs   = releaseMs;
                        state.kneeDb      = 0.0f;

                        juce::AudioBuffer<float> out;
                        out.makeCopyOf (material.input, true);
                        tests::renderDynamics (out, tests::toCompressorSettings (state), sampleRate, false);

                        const auto psrF = fractionRestored (reference.psrDb, degraded.psrDb,
                                                            dsp::measureLoudness (out, sampleRate).psrDb);

                        if (psrF > bestPsrF)
                        {
                            bestPsrF = psrF;
                            best     = state;
                        }
                    }

            return object ({ { "acts_on",      "loud" },
                             { "threshold_db", best.thresholdDb },
                             { "ratio",        best.ratio },
                             { "attack_ms",    best.attackMs },
                             { "release_ms",   best.releaseMs },
                             { "knee_db",      best.kneeDb },
                             { "rationale",    "oracle" } });
        }

        case Kind::none:
            break;
    }

    return {};
}

juce::var randomCall (const Item& item, juce::Random& random)
{
    if (item.deg.isEq() || item.deg.kind == Degradation::Kind::none)
    {
        const auto& regionList = agent::regions();
        const auto& region     = regionList[static_cast<size_t> (random.nextInt (static_cast<int> (regionList.size())))];

        static const char* shapes[] = { "bell", "low_shelf", "high_shelf" };
        const auto shape = shapes[random.nextInt (3)];

        // Uniform in +/-6 dB, but never a move too small to be a move: the tool
        // refuses a zero gain and a 0.05 dB draw would be a refusal counted as a
        // sample.
        auto gain = 0.0f;

        do
            gain = random.nextFloat() * 12.0f - 6.0f;
        while (std::abs (gain) < 0.25f);

        juce::Array<juce::var> moves;
        moves.add (object ({ { "region", region.name }, { "shape", shape }, { "gain_db", gain },
                             { "q", random.nextBool() ? 0.7f : 1.4f } }));

        return object ({ { "moves", moves }, { "rationale", "random" } });
    }

    const auto uniform = [&random] (float low, float high) { return low + random.nextFloat() * (high - low); };

    // A random quadrant, then values uniform within the tool's own ranges.
    const auto below = random.nextBool();
    const auto ratio = below ? uniform (0.1f, 1.0f) : uniform (1.0f, 20.0f);

    return object ({ { "acts_on",      random.nextBool() ? "quiet" : "loud" },
                     { "threshold_db", uniform (-60.0f, 0.0f) },
                     { "ratio",        ratio },
                     { "attack_ms",    uniform (0.1f, 200.0f) },
                     { "release_ms",   uniform (5.0f, 2000.0f) },
                     { "knee_db",      uniform (0.0f, 24.0f) },
                     { "range_db",     uniform (0.0f, 60.0f) },
                     { "rationale",    "random" } });
}

RandomSummary randomBaseline (const Item& item, const Material& material, int draws, juce::int64 seed)
{
    juce::Random random (seed);

    ScoreOptions options;
    options.renderAudio = item.deg.isDynamics();

    std::vector<float> samples;

    for (int draw = 0; draw < draws; ++draw)
    {
        // Through the real tool on a plain fake: the allocator and the clamps
        // apply, and the measurement a dynamics move hands back is thrown away.
        tests::FakeEq eq;
        eq.bands = material.presetBands;

        agent::executeTool (oracleToolName (item), randomCall (item, random), eq.context());

        samples.push_back (primaryScore (item, score (item, material, eq.bands, eq.dynamics, options)));
    }

    RandomSummary summary;
    summary.draws = static_cast<int> (samples.size());

    if (samples.empty())
        return summary;

    double total = 0.0;

    for (const auto sample : samples)
        total += sample;

    summary.mean = static_cast<float> (total / static_cast<double> (samples.size()));

    std::sort (samples.begin(), samples.end());

    const auto index = std::min (samples.size() - 1,
                                 static_cast<size_t> (std::ceil (0.9 * static_cast<double> (samples.size()))) - 1);
    summary.p90 = samples[std::max<size_t> (0, index)];

    return summary;
}

} // namespace aa::eval
