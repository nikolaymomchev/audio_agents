#pragma once

#include <juce_core/juce_core.h>

#include "Analysis.h"
#include "BandAllocator.h"

namespace aa::agent
{

/*
    The tool surface the model sees.

    The model never touches raw parameters. "band3_freq = 8471" is a bad interface
    for a language model and a worse one for a user reading a transcript; musical
    regions are a good one. Region to band is resolved by BandAllocator.
*/

/** A named frequency region, in ascending order. */
struct Region
{
    const char* name;
    float       centreHz;
};

/** The regions the tool schema accepts. */
const std::vector<Region>& regions();

/** Centre frequency for a region name, or 0 if it isn't one. */
float regionCentreHz (const juce::String& name);

/** Shape name from the schema to a filter type. Returns false if unrecognised. */
bool shapeFromName (const juce::String& name, dsp::BandType& type);

//==============================================================================
/** What the plugin lets the agent do. Kept behind an interface so the tools can be
    tested against a fake without an AudioProcessor or a parameter tree.
*/
class EqAccess
{
public:
    virtual ~EqAccess() = default;

    virtual BandStates readBands() const = 0;
    virtual void       writeBand (int index, const BandState&) = 0;

    virtual bool isBypassed() const = 0;
    virtual void setBypassed (bool) = 0;

    /** Called once before a set of moves, so undo restores the whole gesture rather
        than peeling it off one band at a time.
    */
    virtual void snapshotForUndo() = 0;

    /** False if there is nothing to undo. */
    virtual bool undoLastMove() = 0;

    /** Called alongside the undo snapshot: anchors the A/B reference to the curve
        as it stood before this call, so the user can flip between what they asked
        for and what they had. Undo throws the move away; A/B keeps both.
    */
    virtual void holdComparisonState() = 0;

    /** Level-matches after a move: a boost always "sounds better" simply because it
        is louder, and without this the A/B is dishonest.
    */
    virtual void applyAutoGain() = 0;

    /** The meters as they read now. `preChain` asks for the signal arriving at the
        plugin rather than the one leaving it, which is how the agent sees what its
        own move did rather than only what the mix looks like.
    */
    virtual AnalysisSnapshot measureAnalysis (bool preChain) const = 0;
};

//==============================================================================
struct ToolResult
{
    juce::String content;                ///< what the model reads back
    bool         isError = false;
    juce::String chipLabel;              ///< short transcript chip, empty if the tool changed nothing
    bool         changedParameters = false;
};

/** The `tools` array for the request. Stable across turns so it can sit in the
    cached prefix — nothing in here may depend on the current state.
*/
juce::var toolDefinitions();

/** Run one tool call. Never throws; failures come back as isError results so the
    model can adapt rather than being left waiting.
*/
ToolResult executeTool (const juce::String& name, const juce::var& input, EqAccess&);

/** The current curve in words, which is also what `get_current_settings` returns
    and what gets injected into the first user message of every turn.
*/
juce::String describeCurrentSettings (const EqAccess&);

} // namespace aa::agent
