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
ApvtsEqAccess::DynamicsPass ApvtsEqAccess::runOfflineDynamics (double sampleRate) const
{
    /*
        The same module the audio thread runs, over the same audio, so what the
        model is told about the compression is what the compression did - not a
        second implementation of the gain law that could disagree with it.

        Settings before prepare, deliberately: prepare() seeds the smoothers at
        their targets and setSettings() ramps to them, so preparing first would
        measure a twentieth of a second of parameter glide as though it were the
        processor warming up. That trap is documented in CLAUDE.md; this is the
        second place it applies.
    */
    const auto state = readDynamics();

    dsp::CompressorSettings settings;
    settings.enabled       = true;
    settings.thresholdDb   = state.thresholdDb;
    settings.ratio         = state.ratio;
    settings.attackMs      = state.attackMs;
    settings.releaseMs     = state.releaseMs;
    settings.kneeDb        = state.kneeDb;
    settings.makeupDb      = state.makeupDb;
    settings.sidechainHpHz = state.sidechainHpHz;
    settings.rangeDb       = state.rangeDb;
    settings.actsOn        = state.actsOnQuiet ? dsp::DynamicsTarget::quiet
                                               : dsp::DynamicsTarget::loud;

    offlineDynamics.setSettings (settings);
    offlineDynamics.prepare (sampleRate, filteredAudio.getNumChannels());
    offlineDynamics.reset();

    /*
        Processed in short blocks because the meter is per block: the module
        reports the largest gain change it applied since it was last asked, so the
        block length is the resolution of these statistics. Five milliseconds is
        short enough that one transient is its own block, and cheap enough that a
        ten second window is two thousand calls.
    */
    const auto blockLength = juce::jmax (1, static_cast<int> (sampleRate * 0.005));

    // Measured before a sample is touched: this is the half of the answer the
    // gain trace cannot give.
    DynamicsPass pass;
    pass.before = dsp::measureLoudness (filteredAudio, sampleRate);

    int blocks  = 0;
    int working = 0;

    for (int start = 0; start < filteredAudio.getNumSamples(); start += blockLength)
    {
        const auto length = juce::jmin (blockLength, filteredAudio.getNumSamples() - start);

        juce::AudioBuffer<float> block (filteredAudio.getArrayOfWritePointers(),
                                        filteredAudio.getNumChannels(), start, length);

        offlineDynamics.process (block);

        const auto change = offlineDynamics.getGainChangeDb();

        ++blocks;

        // Half a decibel is about where a gain change stops being arithmetic and
        // starts being audible, and it keeps the envelope's tail out of the count.
        if (std::abs (change) > 0.5f)
            ++working;

        if (std::abs (change) > std::abs (pass.deepestGainChangeDb))
            pass.deepestGainChangeDb = change;
    }

    if (blocks > 0)
        pass.workingPercent = 100.0f * static_cast<float> (working) / static_cast<float> (blocks);

    // And after, over the same samples the compressor has just rewritten in place.
    pass.after = dsp::measureLoudness (filteredAudio, sampleRate);

    return pass;
}

agent::AnalysisSnapshot ApvtsEqAccess::measure (agent::MeasurePoint point, int maxSamples) const
{
    agent::AnalysisSnapshot snapshot;

    const auto sampleRate = capture.getSampleRate();
    const auto held       = capture.read (capturedAudio, maxSamples);

    // Nothing has played yet. Saying so is the whole point: a floor of -100 dB in
    // ten bands reads to a model like a very dark mix.
    if (held <= 0)
        return snapshot;

    const auto* toAnalyse = &capturedAudio;

    const auto bands    = readBands();
    const auto dynamics = readDynamics();

    auto curveIsFlat = true;

    for (const auto& band : bands)
        curveIsFlat = curveIsFlat && ! band.enabled;

    const auto wantsEq       = point != agent::MeasurePoint::input && ! curveIsFlat;
    const auto wantsDynamics = point == agent::MeasurePoint::output && dynamics.enabled;

    DynamicsPass dynamicsPass;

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
        {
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
        }

        if (wantsDynamics)
            dynamicsPass = runOfflineDynamics (sampleRate);

        toAnalyse = &filteredAudio;
    }

    const auto analysis = dsp::analyseWindow (*toAnalyse, sampleRate);

    if (! analysis.valid)
        return snapshot;

    snapshot.hasAudio            = true;
    snapshot.isLive              = capture.isCapturing();
    snapshot.capturedSeconds     = analysis.seconds;
    snapshot.secondsSinceCapture = snapshot.isLive ? 0.0f : capture.getSecondsSinceLastWrite();

    // Straight across: the octave bands are measured from the FFT bins in the
    // analysis itself, so there is nothing to fold here.
    static_assert (dsp::WindowAnalysis::numOctaveBands == agent::AnalysisSnapshot::numBands,
                   "the analysis and the snapshot must agree on how many bands the model is told about");

    snapshot.averageDb = analysis.octaveAverageDb;
    snapshot.peakDb    = analysis.octavePeakDb;

    snapshot.crestDb             = analysis.crestDb;
    snapshot.loudnessLufs        = analysis.loudnessLufs;
    snapshot.transientsPerSecond = analysis.transientsPerSecond;

    snapshot.plrDb            = analysis.plrDb;
    snapshot.psrDb            = analysis.psrDb;
    snapshot.loudnessRangeLu  = analysis.loudnessRangeLu;
    snapshot.hasLoudnessRange = analysis.hasLoudnessRange;

    if (wantsDynamics)
    {
        snapshot.dynamics.measured            = true;
        snapshot.dynamics.psrBefore           = dynamicsPass.before.psrDb;
        snapshot.dynamics.psrAfter            = dynamicsPass.after.psrDb;
        snapshot.dynamics.loudnessBefore      = dynamicsPass.before.loudnessLufs;
        snapshot.dynamics.loudnessAfter       = dynamicsPass.after.loudnessLufs;
        snapshot.dynamics.deepestGainChangeDb = dynamicsPass.deepestGainChangeDb;
        snapshot.dynamics.workingPercent      = dynamicsPass.workingPercent;

        // Both sides or neither: a range that exists before and not after would
        // read as the processor having removed it, when it only means the window
        // was too short to measure one of them.
        if (dynamicsPass.before.hasRange && dynamicsPass.after.hasRange)
        {
            snapshot.dynamics.hasRange    = true;
            snapshot.dynamics.rangeBefore = dynamicsPass.before.loudnessRangeLu;
            snapshot.dynamics.rangeAfter  = dynamicsPass.after.loudnessRangeLu;
        }
    }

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

        state.type = params::bandTypeFromValue (readParameter (apvts, params::bandId (band, "type")));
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
    state.rangeDb       = readParameter (apvts, params::compRangeId);
    state.actsOnQuiet   = readParameter (apvts, params::compActsOnId) > 0.5f;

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
    setParameter (params::compActsOnId,      state.actsOnQuiet ? 1.0f : 0.0f);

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

    const auto window = static_cast<int> (capture.getSampleRate() * autoGainSeconds);

    const auto input  = measure (agent::MeasurePoint::input,  window);
    const auto output = measure (agent::MeasurePoint::output, window);

    if (input.hasAudio && output.hasAudio)
        return output.loudnessLufs - input.loudnessLufs;

    /*
        Nothing has played, so fall back to the curve itself: the mean of its
        magnitude over a log-spaced grid. It is not loudness and it knows nothing
        about the dynamics processor, but a first-run boost with no audio in the
        buffer should still not win its A/B by being louder.
    */
    constexpr int    points     = 64;
    constexpr float  lowestHz   = 20.0f;
    constexpr float  highestHz  = 20000.0f;
    constexpr double sampleRate = 48000.0;   // the curve is sample-rate independent by design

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

    return static_cast<float> (total / points);
}

} // namespace aa
