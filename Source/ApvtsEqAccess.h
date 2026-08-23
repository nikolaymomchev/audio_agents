#pragma once

#include <vector>
#include <juce_audio_processors/juce_audio_processors.h>

#include "Parameters.h"
#include "agent/Tools.h"
#include "dsp/SpectrumAnalyser.h"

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
class ApvtsEqAccess final : public agent::EqAccess
{
public:
    /** The two analysers are the plugin's ears: one on what arrives, one on what
        leaves. Both are kept fresh by the processor's timer, so measuring here is
        a read rather than a computation.
    */
    ApvtsEqAccess (juce::AudioProcessorValueTreeState&,
                   const dsp::SpectrumAnalyser& inputAnalyser,
                   const dsp::SpectrumAnalyser& outputAnalyser);

    //--- agent::EqAccess ------------------------------------------------------
    agent::BandStates readBands() const override;
    void              writeBand (int index, const agent::BandState&) override;

    bool isBypassed() const override;
    void setBypassed (bool) override;

    void snapshotForUndo() override;
    bool undoLastMove() override;
    void holdComparisonState() override;
    void applyAutoGain() override;
    agent::AnalysisSnapshot measureAnalysis (bool preChain) const override;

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

    /** Deep enough for a long conversation, bounded so a very long one does not
        grow without limit. Snapshots are a few hundred bytes each.
    */
    static constexpr size_t maximumUndoDepth = 64;

    juce::AudioProcessorValueTreeState&  apvts;
    const dsp::SpectrumAnalyser&         inputAnalyser;
    const dsp::SpectrumAnalyser&         outputAnalyser;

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
