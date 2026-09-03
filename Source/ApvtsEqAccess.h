#pragma once

#include <vector>
#include <juce_audio_processors/juce_audio_processors.h>

#include "Parameters.h"
#include "agent/Tools.h"
#include "dsp/CaptureBuffer.h"
#include "dsp/CompressorModule.h"
#include "dsp/EqModule.h"
#include "dsp/OfflineAnalysis.h"

namespace aa
{

/*
    The bridge between the agent's view of the EQ and the parameter tree.

    Everything above this line — the tools, the allocator, the loop — is written
    against agent::EqAccess and knows nothing about JUCE parameters. Everything
    below it is ordinary automation. That is the point: an agent move is the same
    kind of event as a mouse drag, so the host records it, the curve redraws from
    it, and undo works on it, without any of those three needing to know an agent
    exists.

    Message thread only. The agent runs its loop there and parameter writes belong
    there; nothing here is safe to call from processBlock.
*/
class ApvtsEqAccess final : public agent::EqAccess,
                            public agent::DynamicsAccess,
                            public agent::PluginAccess
{
public:
    /** The capture buffer is the plugin.s memory of what played: measuring reads
        it rather than watching a meter, so the agent can be asked about a part
        that has already stopped.
    */
    ApvtsEqAccess (juce::AudioProcessorValueTreeState&, const dsp::CaptureBuffer&);

    /** The three interfaces bundled for the tools and the agent loop. One object
        implements all of them, so this is a convenience rather than a wiring
        decision - but the tools only ever see the three seams, not this class.
    */
    agent::ToolContext toolContext() noexcept { return { *this, *this, *this }; }

    //--- agent::EqAccess ------------------------------------------------------
    agent::BandStates readBands() const override;
    void              writeBand (int index, const agent::BandState&) override;

    //--- agent::DynamicsAccess ------------------------------------------------
    agent::DynamicsState readDynamics() const override;
    void                 writeDynamics (const agent::DynamicsState&) override;

    //--- agent::PluginAccess --------------------------------------------------
    bool isBypassed() const override;
    void setBypassed (bool) override;

    void snapshotForUndo() override;
    bool undoLastMove() override;
    void holdComparisonState() override;
    void applyAutoGain() override;
    void resetToDefaults (agent::PluginAccess::ResetScope) override;
    agent::AnalysisSnapshot measureAnalysis (agent::MeasurePoint) const override;

    bool  isCapturing() const noexcept        { return capture.isCapturing(); }
    float getInputMagnitude() const noexcept  { return capture.getLastInputMagnitude(); }
    float getCapturedSeconds() const noexcept;
    float getSecondsSinceCapture() const noexcept { return capture.getSecondsSinceLastWrite(); }

    /** A cheaper look at the same thing for the UI: the newest few seconds,
        pre-EQ. The status line needs level and texture, not a full pass over ten
        seconds of audio several times a minute.
    */
    agent::AnalysisSnapshot measurePreview() const;

    /** How many seconds of the captured audio the model is told about.

        A read length rather than an allocation: the ring always holds
        CaptureBuffer::maximumSeconds, and this decides how much of it a
        measurement covers. Short is a snapshot of what is playing right now; long
        is what the statistics that describe a moving level actually need, at the
        cost of averaging over more of the arrangement.
    */
    void   setAnalysisSeconds (double seconds);
    double getAnalysisSeconds() const noexcept { return analysisSeconds; }

    //--- for the UI -----------------------------------------------------------
    bool canUndo() const noexcept { return ! undoStack.empty(); }

    /** Drops the undo history — on session load, where the snapshots describe a
        session that is no longer open.
    */
    void clearUndoHistory();

    //--- A/B ------------------------------------------------------------------
    /** Swaps the live curve with the held one, and answers whether the held curve
        is now the one being heard.

        A swap rather than a restore: whatever is showing goes into the slot the
        held state came out of, so flipping back and forth is lossless and edits
        made on either side survive. That is how an A/B on a hardware EQ behaves,
        and it is what makes "leave it on whichever sounds better" true.
    */
    bool toggleComparison();

    bool hasComparisonState() const noexcept  { return heldState.isValid(); }

    /** True when the held ("before") curve is the one currently in the tree, which
        is the difference between the button reading A and reading B.
    */
    bool isShowingHeldState() const noexcept  { return showingHeldState; }

    /** Drops the held curve — on session load, for the same reason the undo history
        goes: it describes a session that is no longer open.
    */
    void clearComparisonState();

private:
    void setParameter (const juce::String& id, float value);

    agent::AnalysisSnapshot measure (agent::MeasurePoint, int maxSamples) const;

    /** Runs the dynamics processor over `filteredAudio` in place and reports what
        it did. Called only for an output measurement, and only while the
        processor is enabled.
    */
    struct DynamicsPass
    {
        float averageGainChangeDb = 0.0f;
        float largestGainChangeDb = 0.0f;
        float workingPercent      = 0.0f;
    };

    DynamicsPass runOfflineDynamics (double sampleRate) const;

    /** How much louder the chain as it stands makes the captured audio, measured
        rather than estimated. What applyAutoGain takes back out.
    */
    float measuredLoudnessChangeDb() const;

    /** Deep enough for a long conversation, bounded so a very long one does not
        grow without limit. Snapshots are a few hundred bytes each.
    */
    static constexpr size_t maximumUndoDepth = 64;

    juce::AudioProcessorValueTreeState& apvts;
    const dsp::CaptureBuffer&           capture;

    /** Scratch for the offline pass: the captured audio, and a copy of it run
        through the current curve. Members rather than locals because a measurement
        happens once per turn and there is no reason to allocate megabytes each time.
    */
    mutable juce::AudioBuffer<float> capturedAudio;
    mutable juce::AudioBuffer<float> filteredAudio;
    mutable dsp::EqModule            offlineEq;
    mutable dsp::CompressorModule    offlineDynamics;

    double analysisSeconds = dsp::CaptureBuffer::defaultSeconds;

    /** Whole-tree snapshots rather than inverted moves. The matched bell's
        boost/cut reciprocity is not exact, so inverting a move does not reliably
        undo it — see EQ_FILTER_RESEARCH.md section 9.
    */
    std::vector<juce::ValueTree> undoStack;

    /** The other side of the A/B: invalid until something holds one. Kept out of
        the undo stack because it is not a step in a history — it is one anchor the
        user keeps coming back to, however many moves happen after it.
    */
    juce::ValueTree heldState;
    bool            showingHeldState = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ApvtsEqAccess)
};

} // namespace aa
