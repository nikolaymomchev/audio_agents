#pragma once

#include <vector>
#include <juce_audio_processors/juce_audio_processors.h>

#include "Parameters.h"
#include "agent/Tools.h"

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
    explicit ApvtsEqAccess (juce::AudioProcessorValueTreeState&);

    //--- agent::EqAccess ------------------------------------------------------
    agent::BandStates readBands() const override;
    void              writeBand (int index, const agent::BandState&) override;

    bool isBypassed() const override;
    void setBypassed (bool) override;

    void snapshotForUndo() override;
    bool undoLastMove() override;
    void applyAutoGain() override;

    //--- for the UI -----------------------------------------------------------
    bool canUndo() const noexcept { return ! undoStack.empty(); }

    /** Drops the undo history — on session load, where the snapshots describe a
        session that is no longer open.
    */
    void clearUndoHistory();

private:
    void setParameter (const juce::String& id, float value);

    /** Deep enough for a long conversation, bounded so a very long one does not
        grow without limit. Snapshots are a few hundred bytes each.
    */
    static constexpr size_t maximumUndoDepth = 64;

    juce::AudioProcessorValueTreeState& apvts;

    /** Whole-tree snapshots rather than inverted moves. The matched bell's
        boost/cut reciprocity is not exact, so inverting a move does not reliably
        undo it — see EQ_FILTER_RESEARCH.md section 9.
    */
    std::vector<juce::ValueTree> undoStack;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ApvtsEqAccess)
};

} // namespace aa
