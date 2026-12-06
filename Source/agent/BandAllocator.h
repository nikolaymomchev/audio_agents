#pragma once

#include <array>
#include <juce_core/juce_core.h>

#include "../dsp/Biquad.h"
#include "../dsp/EqModule.h"

namespace aa::agent
{

/*
    The bridge between "a bit more room at the top" and eight band slots.

    The agent asks for a move in a frequency region; something has to decide which
    slot carries it. Done naively — always claim the next free band — a
    conversation that adjusts the top end three times leaves three overlapping
    shelves and a curve nobody can read. So a move first looks for a band already
    doing that job and folds into it, and only claims a new slot when there isn't
    one.

    Deliberately free of JUCE and of the parameter tree so it can be tested as a
    table of cases.
*/

/** The agent's view of a band is the DSP's: the same fields, the same
    defaults, and nothing the parameter tree would add.
*/
using BandState = dsp::BandSettings;

using BandStates = std::array<BandState, dsp::EqModule::numBands>;

/** What the agent asked for, already resolved from a region to a frequency. */
struct MoveRequest
{
    float         frequencyHz = 1000.0f;
    dsp::BandType shape       = dsp::BandType::bell;
    float         gainDb      = 0.0f;
    float         q           = dsp::defaultQ;
};

struct Allocation
{
    enum class Outcome
    {
        folded,     ///< added to a band already working that region
        claimed,    ///< took a free slot
        reused,     ///< took over a band that was doing nearly nothing
        refused     ///< every band is busy and none can be spared
    };

    Outcome   outcome = Outcome::refused;
    int       band    = -1;
    BandState result{};             ///< what the band should become
    float     clampedFromDb = 0.0f; ///< the gain asked for, if clamping changed it
    bool      wasClamped    = false;

    bool isRefusal() const { return outcome == Outcome::refused; }
};

//==============================================================================
class BandAllocator
{
public:
    /** Two bands closer than this in log frequency are doing the same job, so a
        second move in that region should join the first rather than stack on it.
        A third of an octave is about the point where two bells stop reading as one
        gesture on the curve.
    */
    static constexpr float foldWithinOctaves = 0.34f;

    /** A band quieter than this is not really doing anything, so it can be taken
        over rather than refusing the move.
    */
    static constexpr float spareBandGainDb = 1.0f;

    /** The agent's own ceiling, tighter than the ±18 dB a user can dial by hand.
        Clamped here as well as in the tool schema and again at the DSP boundary:
        three layers, because the one that fails is the one we skipped.
    */
    static constexpr float maximumMoveDb = 12.0f;

    /** Decide where a move should land. Never writes anything. */
    static Allocation allocate (const BandStates& bands, const MoveRequest& request);

    /** The free slot whose home frequency (EqModule::defaultLayout) is nearest,
        measured in octaves so "nearest" means nearest by ear rather than by
        hertz. -1 when every slot is taken. Step 2 of allocate, on its own because
        the curve display claims a slot for a double-click by the same rule.
    */
    static int nearestFreeBand (const BandStates& bands, float frequencyHz);

    /** Human-readable summary of an allocation, for the tool result the model
        reads back and for the transcript chip the user sees.
    */
    static juce::String describe (const Allocation&);

private:
    static float octaveDistance (float a, float b);
};

} // namespace aa::agent
