#include "ApvtsEqAccess.h"

#include "OfflineSnapshot.h"
#include "dsp/Biquad.h"
#include "dsp/OfflineChain.h"

namespace aa
{

//==============================================================================
ApvtsEqAccess::ApvtsEqAccess (juce::AudioProcessorValueTreeState& state,
                              const dsp::CaptureBuffer& captureToUse)
    : apvts (state),
      capture (captureToUse)
{
}

//==============================================================================
void ApvtsEqAccess::setAnalysisSeconds (double seconds)
{
    // The ring is the ceiling: asking for more than is kept would quietly measure
    // whatever happened to be there, which is not the same window twice.
    analysisSeconds = juce::jlimit (1.0, dsp::CaptureBuffer::maximumSeconds, seconds);
}

agent::AnalysisSnapshot ApvtsEqAccess::measureAnalysis (agent::MeasurePoint point) const
{
    return measure (point, static_cast<int> (capture.getSampleRate() * analysisSeconds));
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

    return measure (agent::MeasurePoint::input,
                    static_cast<int> (capture.getSampleRate() * previewSeconds));
}

float ApvtsEqAccess::getCapturedSeconds() const noexcept
{
    const auto rate = capture.getSampleRate();

    return rate > 0.0 ? static_cast<float> (capture.getNumSamplesHeld() / rate) : 0.0f;
}

//==============================================================================
agent::AnalysisSnapshot ApvtsEqAccess::measure (agent::MeasurePoint point, int maxSamples) const
{
    const auto sampleRate = capture.getSampleRate();
    const auto held       = capture.read (capturedAudio, maxSamples);

    // Nothing has played yet. Saying so is the whole point: a floor of -100 dB in
    // ten bands reads to a model like a very dark mix.
    if (held <= 0)
        return {};

    const auto* toAnalyse = &capturedAudio;

    const auto bands    = readBands();
    const auto dynamics = readDynamics();

    auto curveIsFlat = true;

    for (const auto& band : bands)
        curveIsFlat = curveIsFlat && ! band.enabled;

    const auto wantsEq       = point != agent::MeasurePoint::input && ! curveIsFlat;
    const auto wantsDynamics = point == agent::MeasurePoint::output && dynamics.enabled;

    dsp::DynamicsPass dynamicsPass;

    // A flat curve and a switched-off processor leave the audio exactly as it
    // arrived, so running the chain would be several million multiply-adds to
    // arrive back where we started.
    if (wantsEq || wantsDynamics)
    {
        /*
            The buffer holds what arrived, so "what is leaving" is derived rather
            than stored: run the chain as it stands over the captured audio. That
            is what makes "did that move help?" answerable without the user playing
            the part again - and a stored post-chain copy would be stale the moment
            a setting moved.
        */
        filteredAudio.makeCopyOf (capturedAudio, true);

        if (wantsEq)
            dsp::renderEq (filteredAudio, bands, sampleRate);

        if (wantsDynamics)
            dynamicsPass = dsp::renderDynamics (filteredAudio, dynamics, sampleRate);

        toAnalyse = &filteredAudio;
    }

    const auto analysis = dsp::analyseWindow (*toAnalyse, sampleRate);

    if (! analysis.valid)
        return {};

    auto snapshot = snapshotFrom (analysis, wantsDynamics ? &dynamicsPass : nullptr);

    snapshot.isLive              = capture.isCapturing();
    snapshot.secondsSinceCapture = snapshot.isLive ? 0.0f : capture.getSecondsSinceLastWrite();

    return snapshot;
}

//==============================================================================
agent::BandStates ApvtsEqAccess::readBands() const
{
    agent::BandStates bands;

    for (int band = 0; band < dsp::EqModule::numBands; ++band)
    {
        auto& state = bands[static_cast<size_t> (band)];

        state.enabled     = params::readParameter (apvts, params::bandId (band, "enabled")) > 0.5f;
        state.frequencyHz = params::readParameter (apvts, params::bandId (band, "freq"));
        state.gainDb      = params::readParameter (apvts, params::bandId (band, "gain"));
        state.q           = params::readParameter (apvts, params::bandId (band, "q"));

        state.type = params::bandTypeFromValue (params::readParameter (apvts, params::bandId (band, "type")));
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

    state.enabled       = params::readParameter (apvts, params::compEnabledId) > 0.5f;
    state.thresholdDb   = params::readParameter (apvts, params::compThresholdId);
    state.ratio         = params::readParameter (apvts, params::compRatioId);
    state.attackMs      = params::readParameter (apvts, params::compAttackId);
    state.releaseMs     = params::readParameter (apvts, params::compReleaseId);
    state.kneeDb        = params::readParameter (apvts, params::compKneeId);
    state.makeupDb      = params::readParameter (apvts, params::compMakeupId);
    state.sidechainHpHz = params::readParameter (apvts, params::compSidechainHpId);
    state.rangeDb       = params::readParameter (apvts, params::compRangeId);
    state.actsOn = (params::readParameter (apvts, params::compActsOnId) > 0.5f) ? dsp::DynamicsTarget::quiet : dsp::DynamicsTarget::loud;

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
    setParameter (params::compRangeId,       state.rangeDb);
    setParameter (params::compActsOnId,      state.actsOn == dsp::DynamicsTarget::quiet ? 1.0f : 0.0f);

    // Enabled last, for the same reason a band is: the compressor comes on
    // already set the way it was asked for, rather than switching on at its old
    // settings and audibly moving to the new ones.
    setParameter (params::compEnabledId, state.enabled ? 1.0f : 0.0f);
}

//==============================================================================
void ApvtsEqAccess::setParameter (const juce::String& id, float value)
{
    params::setParameterAsGesture (apvts, id, value);
}

//==============================================================================
bool ApvtsEqAccess::isBypassed() const
{
    return params::readParameter (apvts, params::bypassId) > 0.5f;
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
void ApvtsEqAccess::resetToDefaults (agent::PluginAccess::ResetScope scope)
{
    using Scope = agent::PluginAccess::ResetScope;

    /*
        Every parameter carries the default the layout gave it, so a reset is a
        walk over the tree rather than a second copy of the starting values that
        would have to be kept in step with Parameters.cpp by hand.

        Written through the same gesture-wrapped path as any other move, so a host
        records it as automation and the enabled flags land last - a band that is
        being switched off is shaped first, exactly as writeBand does it.
    */
    const auto inScope = [scope] (const juce::String& id)
    {
        if (scope == Scope::eq)       return id.startsWith ("band");
        if (scope == Scope::dynamics) return id.startsWith ("comp");

        return true;
    };

    juce::StringArray enabledFlags;

    for (auto* parameter : apvts.processor.getParameters())
    {
        auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (parameter);

        if (ranged == nullptr || ! inScope (ranged->paramID))
            continue;

        if (ranged->paramID.endsWith ("enabled") || ranged->paramID == params::compEnabledId)
        {
            enabledFlags.add (ranged->paramID);
            continue;
        }

        setParameter (ranged->paramID, ranged->convertFrom0to1 (ranged->getDefaultValue()));
    }

    for (const auto& id : enabledFlags)
        if (auto* parameter = apvts.getParameter (id))
            setParameter (id, parameter->convertFrom0to1 (parameter->getDefaultValue()));
}

//==============================================================================
void ApvtsEqAccess::applyAutoGain()
{
    /*
        A boost always "sounds better" simply because it is louder, so without
        level matching the A/B is dishonest and every agent move wins by default.

        The trim is absolute either way: it is set to the whole chain's loudness
        change rather than nudged by the size of the last move, so applying it
        twice lands in the same place and a move followed by an undo does not
        leave the trim quietly offset. The offline chain does not include the trim
        itself, which is what makes that true.
    */
    const auto measured = measuredLoudnessChangeDb();

    // The parameter's own range does the clamping, so a wild curve cannot drive the
    // trim somewhere the user cannot see or reverse.
    setParameter (params::outputTrimId, -measured);
}

float ApvtsEqAccess::measuredLoudnessChangeDb() const
{
    /*
        Measured rather than estimated, which is what step 6 bought. The old
        estimate averaged the curve's magnitude over a log-spaced grid and so
        treated 30 Hz as seriously as 3 kHz on material that may have nothing at
        30 Hz at all - and it could say nothing whatever about a compressor, whose
        whole effect on loudness is a function of what is playing.

        Two K-weighted loudness measurements of the same audio, one at each end of
        the chain, answer both questions with one number.

        Three seconds of it rather than the whole ten: this runs after every move
        the agent makes and the user's window is waiting on it, and loudness over
        the newest three seconds says the same thing about level as loudness over
        ten. The measurement the model is given is still the full window.
    */
    constexpr double autoGainSeconds = 3.0;

    const auto sampleRate = capture.getSampleRate();
    const auto window     = static_cast<int> (sampleRate * autoGainSeconds);
    const auto held       = capture.read (capturedAudio, window);

    // Loudness alone, not the whole analysis: the FFT and the transient count
    // would be computed twice to read one number out of each.
    if (held >= dsp::SpectrumAnalyser::fftSize)
    {
        const auto input = dsp::measureLoudness (capturedAudio, sampleRate);

        filteredAudio.makeCopyOf (capturedAudio, true);
        dsp::renderEq (filteredAudio, readBands(), sampleRate);

        if (const auto dynamics = readDynamics(); dynamics.enabled)
            dsp::renderDynamics (filteredAudio, dynamics, sampleRate, false);

        return dsp::measureLoudness (filteredAudio, sampleRate).loudnessLufs - input.loudnessLufs;
    }

    /*
        Nothing has played, so fall back to the curve itself: the mean of its
        magnitude over a log-spaced grid. It is not loudness and it knows nothing
        about the dynamics processor, but a first-run boost with no audio in the
        buffer should still not win its A/B by being louder.
    */
    constexpr int    points     = 64;
    constexpr float  lowestHz   = 20.0f;
    constexpr float  highestHz  = 20000.0f;
    constexpr double curveSampleRate = 48000.0;   // the curve is sample-rate independent by design

    const auto bands = readBands();

    double total = 0.0;

    for (int point = 0; point < points; ++point)
    {
        const auto proportion = static_cast<float> (point) / static_cast<float> (points - 1);
        const auto frequency  = lowestHz * std::pow (highestHz / lowestHz, proportion);

        total += dsp::curveDbAt (bands, frequency, curveSampleRate);
    }

    return static_cast<float> (total / points);
}

} // namespace aa
