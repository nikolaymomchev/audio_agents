#pragma once

#include <juce_core/juce_core.h>

#include "Analysis.h"
#include "BandAllocator.h"
#include "../dsp/CompressorModule.h"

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
/** The dynamics processor's settings, as the agent layer sees them: the DSP's
    own struct. `actsOn` with a ratio either side of 1:1 decides which of the
    four dynamics processors this is, and `rangeDb` at 60 is effectively no
    limit; see CompressorSettings.
*/
using DynamicsState = dsp::CompressorSettings;

//==============================================================================
/*
    What the plugin lets the agent do.

    Everything above this line - the tools, the allocator, the loop - is written
    against this. Everything below is JUCE parameters. One interface rather than
    one per module: reading bands, reading the compressor and holding an undo
    snapshot are implemented by the same object on the plugin side and by the
    same fake in the tests, and nothing ever held one of the three without the
    others.
*/
class PluginAccess
{
public:
    virtual ~PluginAccess() = default;

    //--- the eight band slots ---------------------------------------------------
    virtual BandStates readBands() const = 0;
    virtual void       writeBand (int index, const BandState&) = 0;

    //--- the dynamics processor -------------------------------------------------
    virtual DynamicsState readDynamics() const = 0;
    virtual void          writeDynamics (const DynamicsState&) = 0;

    //--- the plugin: history, A/B, bypass and the ears -------------------------
    virtual bool isBypassed() const = 0;
    virtual void setBypassed (bool) = 0;

    /** Called once before a set of moves, so undo restores the whole gesture rather
        than peeling it off one band at a time.
    */
    virtual void snapshotForUndo() = 0;

    /** False if there is nothing to undo. */
    virtual bool undoLastMove() = 0;

    /** Called alongside the undo snapshot: anchors the A/B reference to the state
        as it stood before this call, so the user can flip between what they asked
        for and what they had. Undo throws the move away; A/B keeps both.
    */
    virtual void holdComparisonState() = 0;

    /** Level-matches after a move: a boost always "sounds better" simply because it
        is louder, and without this the A/B is dishonest.
    */
    virtual void applyAutoGain() = 0;

    /** What a reset covers. */
    enum class ResetScope
    {
        all = 0,    ///< every parameter, including the output trim and bypass
        eq,         ///< the eight band slots only
        dynamics    ///< the dynamics processor only
    };

    /** Puts the parameters in `scope` back to the defaults the layout declares.

        Driven off each parameter's own default rather than a second table of
        starting values, so it cannot drift from Parameters.cpp. Like every other
        move, the caller is expected to have taken an undo snapshot first.
    */
    virtual void resetToDefaults (ResetScope scope) = 0;

    /** The captured window, measured at one of the three points in the chain.

        Every point is derived from the same ten seconds of pre-EQ audio: the EQ
        curve and then the dynamics processor are run over it offline, so "what is
        leaving" is computed rather than stored and cannot go stale when a setting
        moves. An `output` measurement carries what the dynamics did with it.
    */
    virtual AnalysisSnapshot measureAnalysis (MeasurePoint) const = 0;
};

//==============================================================================
struct ToolResult
{
    juce::String content;                ///< what the model reads back
    bool         isError = false;
    juce::String chipLabel;              ///< short transcript chip, empty if the tool changed nothing
};

/** The `tools` array for the request. Stable across turns so it can sit in the
    cached prefix — nothing in here may depend on the current state.
*/
juce::var toolDefinitions();

/** Run one tool call. Never throws; failures come back as isError results so the
    model can adapt rather than being left waiting.
*/
ToolResult executeTool (const juce::String& name, const juce::var& input, PluginAccess&);

/** The current state of both modules in words, which is also what
    `get_current_settings` returns and what gets injected into the first user
    message of every turn.
*/
juce::String describeCurrentSettings (PluginAccess&);

} // namespace aa::agent
