#include "ApvtsEqAccess.h"

#include "dsp/Biquad.h"

namespace aa
{

namespace
{
    float readParameter (const juce::AudioProcessorValueTreeState& apvts, const juce::String& id)
    {
        if (auto* value = apvts.getRawParameterValue (id))
            return value->load();

        jassertfalse;   // a parameter id that does not exist is a programming error
        return 0.0f;
    }
}

//==============================================================================
ApvtsEqAccess::ApvtsEqAccess (juce::AudioProcessorValueTreeState& state,
                              const dsp::CaptureBuffer& captureToUse)
    : apvts (state),
      capture (captureToUse)
{
}

//==============================================================================
agent::AnalysisSnapshot ApvtsEqAccess::measureAnalysis (bool preChain) const
{
    return measure (preChain, 0);
}

agent::AnalysisSnapshot ApvtsEqAccess::measurePreview() const
{
    /*
        The UI's copy of the question, asked several times a minute rather than
        once a turn. A ten second window costs a quarter of a second to measure in
        a Debug build, which is far too much to spend on a status line - and the
        line only reports level, bandwidth and texture, which the last few seconds
        answer just as well.
    */
    constexpr double previewSeconds = 3.0;

    return measure (true, static_cast<int> (capture.getSampleRate() * previewSeconds));
}

float ApvtsEqAccess::getCapturedSeconds() const noexcept
{
    const auto rate = capture.getSampleRate();

    return rate > 0.0 ? static_cast<float> (capture.getNumSamplesHeld() / rate) : 0.0f;
}

agent::AnalysisSnapshot ApvtsEqAccess::measure (bool preChain, int maxSamples) const
{
    agent::AnalysisSnapshot snapshot;

    const auto sampleRate = capture.getSampleRate();
    const auto held       = capture.read (capturedAudio, maxSamples);

    // Nothing has played yet. Saying so is the whole point: a floor of -100 dB in
    // ten bands reads to a model like a very dark mix.
    if (held <= 0)
        return snapshot;

    const auto* toAnalyse = &capturedAudio;

    const auto bands = readBands();

    auto curveIsFlat = true;

    for (const auto& band : bands)
        curveIsFlat = curveIsFlat && ! band.enabled;

    // A flat curve leaves the audio exactly as it arrived, so filtering it would
    // be several million multiply-adds to arrive back where we started.
    if (! preChain && ! curveIsFlat)
    {
        /*
            The buffer holds what arrived, so "what is leaving" is derived rather
            than stored: run the current curve over the captured audio. That is
            what makes "did that move help?" answerable without the user playing
            the part again - and a stored post-EQ copy would be stale the moment
            the curve changed.
        */
        filteredAudio.makeCopyOf (capturedAudio, true);

        offlineEq.prepare (sampleRate, filteredAudio.getNumChannels());
        offlineEq.reset();

        for (int band = 0; band < dsp::EqModule::numBands; ++band)
        {
            const auto& state = bands[static_cast<size_t> (band)];

            dsp::BandSettings settings;
            settings.enabled     = state.enabled;
            settings.type        = state.type;
            settings.frequencyHz = state.frequencyHz;
            settings.gainDb      = state.gainDb;
            settings.q           = state.q;

            offlineEq.setBand (band, settings);
        }

        offlineEq.process (filteredAudio);

        toAnalyse = &filteredAudio;
    }

    const auto analysis = dsp::analyseWindow (*toAnalyse, sampleRate);

    if (! analysis.valid)
        return snapshot;

    snapshot.hasAudio            = true;
    snapshot.isLive              = capture.isCapturing();
    snapshot.capturedSeconds     = analysis.seconds;
    snapshot.secondsSinceCapture = snapshot.isLive ? 0.0f : capture.getSecondsSinceLastWrite();

    snapshot.averageDb = agent::foldToReportBands (analysis.averageDb.data(),
                                                   dsp::WindowAnalysis::numBands,
                                                   dsp::SpectrumAnalyser::minFrequency,
                                                   dsp::SpectrumAnalyser::maxFrequency);
    snapshot.peakDb    = agent::foldToReportBands (analysis.peakDb.data(),
                                                   dsp::WindowAnalysis::numBands,
                                                   dsp::SpectrumAnalyser::minFrequency,
                                                   dsp::SpectrumAnalyser::maxFrequency);

    snapshot.crestDb             = analysis.crestDb;
    snapshot.loudnessLufs        = analysis.loudnessLufs;
    snapshot.transientsPerSecond = analysis.transientsPerSecond;

    return snapshot;
}

//==============================================================================
agent::BandStates ApvtsEqAccess::readBands() const
{
    agent::BandStates bands;

    for (int band = 0; band < dsp::EqModule::numBands; ++band)
    {
        auto& state = bands[static_cast<size_t> (band)];

        state.enabled     = readParameter (apvts, params::bandId (band, "enabled")) > 0.5f;
        state.frequencyHz = readParameter (apvts, params::bandId (band, "freq"));
        state.gainDb      = readParameter (apvts, params::bandId (band, "gain"));
        state.q           = readParameter (apvts, params::bandId (band, "q"));

        state.type = static_cast<dsp::BandType> (
                         juce::jlimit (0,
                                       static_cast<int> (dsp::BandType::numTypes) - 1,
                                       juce::roundToInt (readParameter (apvts, params::bandId (band, "type")))));
    }

    return bands;
}

void ApvtsEqAccess::writeBand (int index, const agent::BandState& state)
{
    if (! juce::isPositiveAndBelow (index, dsp::EqModule::numBands))
    {
        jassertfalse;
        return;
    }

    /*
        Written through setValueNotifyingHost inside change gestures, exactly as a
        mouse drag is, so the host records one clean automation event per parameter
        rather than a value that appears from nowhere.
    */
    setParameter (params::bandId (index, "type"),    static_cast<float> (state.type));
    setParameter (params::bandId (index, "freq"),    state.frequencyHz);
    setParameter (params::bandId (index, "gain"),    state.gainDb);
    setParameter (params::bandId (index, "q"),       state.q);

    // Enabled last: the band appears once it is already shaped, rather than
    // switching on at its old settings and jumping to the new ones.
    setParameter (params::bandId (index, "enabled"), state.enabled ? 1.0f : 0.0f);
}

//==============================================================================
agent::DynamicsState ApvtsEqAccess::readDynamics() const
{
    agent::DynamicsState state;

    state.enabled       = readParameter (apvts, params::compEnabledId) > 0.5f;
    state.thresholdDb   = readParameter (apvts, params::compThresholdId);
    state.ratio         = readParameter (apvts, params::compRatioId);
    state.attackMs      = readParameter (apvts, params::compAttackId);
    state.releaseMs     = readParameter (apvts, params::compReleaseId);
    state.kneeDb        = readParameter (apvts, params::compKneeId);
    state.makeupDb      = readParameter (apvts, params::compMakeupId);
    state.sidechainHpHz = readParameter (apvts, params::compSidechainHpId);

    return state;
}

void ApvtsEqAccess::writeDynamics (const agent::DynamicsState& state)
{
    setParameter (params::compThresholdId,   state.thresholdDb);
    setParameter (params::compRatioId,       state.ratio);
    setParameter (params::compAttackId,      state.attackMs);
    setParameter (params::compReleaseId,     state.releaseMs);
    setParameter (params::compKneeId,        state.kneeDb);
    setParameter (params::compMakeupId,      state.makeupDb);
    setParameter (params::compSidechainHpId, state.sidechainHpHz);

    // Enabled last, for the same reason a band is: the compressor comes on
    // already set the way it was asked for, rather than switching on at its old
    // settings and audibly moving to the new ones.
    setParameter (params::compEnabledId, state.enabled ? 1.0f : 0.0f);
}

//==============================================================================
void ApvtsEqAccess::setParameter (const juce::String& id, float value)
{
    auto* parameter = apvts.getParameter (id);

    if (parameter == nullptr)
    {
        jassertfalse;
        return;
    }

    // The range clamps whatever the model asked for. This is the third of the
    // three layers named in STAGE2.md, and the one that cannot be talked out of it.
    parameter->beginChangeGesture();
    parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
    parameter->endChangeGesture();
}

//==============================================================================
bool ApvtsEqAccess::isBypassed() const
{
    return readParameter (apvts, params::bypassId) > 0.5f;
}

void ApvtsEqAccess::setBypassed (bool shouldBeBypassed)
{
    setParameter (params::bypassId, shouldBeBypassed ? 1.0f : 0.0f);
}

//==============================================================================
void ApvtsEqAccess::snapshotForUndo()
{
    undoStack.push_back (apvts.copyState());

    if (undoStack.size() > maximumUndoDepth)
        undoStack.erase (undoStack.begin());
}

bool ApvtsEqAccess::undoLastMove()
{
    if (undoStack.empty())
        return false;

    apvts.replaceState (undoStack.back());
    undoStack.pop_back();

    return true;
}

void ApvtsEqAccess::clearUndoHistory()
{
    undoStack.clear();
}

//==============================================================================
void ApvtsEqAccess::holdComparisonState()
{
    heldState = apvts.copyState();

    // Holding always anchors "before" to what is playing now, so the button is
    // back to comparing forwards even if the user was left listening to the old
    // side of a previous comparison.
    showingHeldState = false;
}

bool ApvtsEqAccess::toggleComparison()
{
    if (! heldState.isValid())
        return false;

    auto current = apvts.copyState();

    apvts.replaceState (heldState);
    heldState = current;

    showingHeldState = ! showingHeldState;

    return showingHeldState;
}

void ApvtsEqAccess::clearComparisonState()
{
    heldState = {};
    showingHeldState = false;
}

//==============================================================================
void ApvtsEqAccess::applyAutoGain()
{
    /*
        A boost always "sounds better" simply because it is louder, so without
        level matching the A/B is dishonest and every agent move wins by default.

        The trim is set to the negative of the curve's mean level rather than
        nudged by the size of the last move. That makes it absolute: applying it
        twice lands in the same place, and a move followed by an undo does not
        leave the trim quietly offset.

        Mean over a log-spaced grid is a first approximation and treats 30 Hz as
        seriously as 3 kHz. It is not loudness, and once the analyser's band
        energies are in hand (stage 3) this should weight by what is actually
        playing rather than by nothing at all.
    */
    constexpr int   points       = 64;
    constexpr float lowestHz     = 20.0f;
    constexpr float highestHz    = 20000.0f;
    constexpr double sampleRate  = 48000.0;   // the curve is sample-rate independent by design

    const auto bands = readBands();

    double total = 0.0;

    for (int point = 0; point < points; ++point)
    {
        const auto proportion = static_cast<float> (point) / static_cast<float> (points - 1);
        const auto frequency  = lowestHz * std::pow (highestHz / lowestHz, proportion);

        double decibels = 0.0;

        for (const auto& band : bands)
        {
            if (! band.enabled)
                continue;

            const auto coefficients = dsp::BiquadCoefficients::make (band.type,
                                                                     sampleRate,
                                                                     band.frequencyHz,
                                                                     band.q,
                                                                     band.gainDb);

            decibels += coefficients.magnitudeDbAt (frequency, sampleRate);
        }

        total += decibels;
    }

    const auto meanDb = static_cast<float> (total / points);

    // The parameter's own range does the clamping, so a wild curve cannot drive the
    // trim somewhere the user cannot see or reverse.
    setParameter (params::outputTrimId, -meanDb);
}

} // namespace aa
