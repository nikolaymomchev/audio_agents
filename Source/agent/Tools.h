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
/** The dynamics processor's settings, as the agent layer sees them.

    Its own type rather than dsp::CompressorSettings, for the same reason
    agent::BandState is not dsp::BandSettings: everything above the bridge is
    written against these structs and knows nothing about the DSP or the parameter
    tree, which is what lets the whole tool surface be tested against a fake.
*/
struct DynamicsState
{
    bool  enabled       = false;
    float thresholdDb   = -18.0f;
    float ratio         = 4.0f;
    float attackMs      = 10.0f;
    float releaseMs     = 100.0f;
    float kneeDb        = 6.0f;
    float makeupDb      = 0.0f;
    float sidechainHpHz = 0.0f;     ///< 0 means off

    /** True when the processor works on everything *below* the threshold - an
        expander or a gate - rather than above it. With a ratio that may sit
        either side of 1:1 these two fields decide which of the four dynamics
        processors this is.
    */
    bool  actsOnQuiet   = false;

    /** The furthest the gain is ever moved, in dB. 60 is the maximum and is
        effectively no limit; it is what stops an expander being a gate.
    */
    float rangeDb       = 60.0f;
};

//==============================================================================
/*
    What the plugin lets the agent do, split by what it is doing it to.

    Until stage 4 this was one interface called EqAccess, because there was one
    module. A second module makes the seam obvious: reading bands, reading the
    compressor and holding an undo snapshot are three different jobs that happen
    to be implemented by the same object, and an interface that carries all three
    is named after whichever one came first.

    Everything above this line - the tools, the allocator, the loop - is written
    against these. Everything below is JUCE parameters.
*/

/** The eight band slots. */
class EqAccess
{
public:
    virtual ~EqAccess() = default;

    virtual BandStates readBands() const = 0;
    virtual void       writeBand (int index, const BandState&) = 0;
};

//==============================================================================
/** The compressor. */
class DynamicsAccess
{
public:
    virtual ~DynamicsAccess() = default;

    virtual DynamicsState readDynamics() const = 0;
    virtual void          writeDynamics (const DynamicsState&) = 0;
};

//==============================================================================
/** Everything that belongs to the plugin rather than to one module: the history,
    the A/B, the master bypass, and the ears.
*/
class PluginAccess
{
public:
    virtual ~PluginAccess() = default;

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
/** The three of them together, which is what a tool call is executed against.

    Passed by value: it is three references, and one object implements all three
    on the plugin side.
*/
struct ToolContext
{
    EqAccess&       eq;
    DynamicsAccess& dynamics;
    PluginAccess&   plugin;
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
ToolResult executeTool (const juce::String& name, const juce::var& input, const ToolContext&);

/** The current state of both modules in words, which is also what
    `get_current_settings` returns and what gets injected into the first user
    message of every turn.
*/
juce::String describeCurrentSettings (const ToolContext&);

} // namespace aa::agent
