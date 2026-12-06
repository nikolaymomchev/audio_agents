#include "BandAllocator.h"

#include "../Format.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace aa::agent
{

//==============================================================================
int BandAllocator::nearestFreeBand (const BandStates& bands, float frequencyHz)
{
    const auto defaults = dsp::EqModule::defaultLayout();

    int   best         = -1;
    float bestDistance = 1.0e9f;

    for (int i = 0; i < dsp::EqModule::numBands; ++i)
    {
        if (bands[static_cast<size_t> (i)].enabled)
            continue;

        const auto distance = octaveDistance (defaults[static_cast<size_t> (i)].frequencyHz, frequencyHz);

        if (distance < bestDistance)
        {
            bestDistance = distance;
            best         = i;
        }
    }

    return best;
}

float BandAllocator::octaveDistance (float a, float b)
{
    if (a <= 0.0f || b <= 0.0f)
        return 1.0e9f;

    return std::abs (std::log2 (a / b));
}

//==============================================================================
Allocation BandAllocator::allocate (const BandStates& bands, const MoveRequest& request)
{
    Allocation allocation;

    const auto requested = std::clamp (request.gainDb, -maximumMoveDb, maximumMoveDb);
    allocation.wasClamped    = std::abs (requested - request.gainDb) > 1.0e-4f;
    allocation.clampedFromDb = request.gainDb;

    //--------------------------------------------------------------------------
    // 1. Fold into a band already working this region with the same shape.
    //
    // This is the rule that stops a conversation from stacking. "A bit more air",
    // then "a touch more" should be one shelf that grew, not two shelves — and
    // because gains are additive, folding is also what makes "a bit less than
    // that" mean something.
    int   bestFold         = -1;
    float bestFoldDistance = foldWithinOctaves;

    for (int i = 0; i < dsp::EqModule::numBands; ++i)
    {
        const auto& band = bands[static_cast<size_t> (i)];

        if (! band.enabled || band.type != request.shape)
            continue;

        const auto distance = octaveDistance (band.frequencyHz, request.frequencyHz);

        if (distance <= bestFoldDistance)
        {
            bestFoldDistance = distance;
            bestFold         = i;
        }
    }

    if (bestFold >= 0)
    {
        allocation.outcome = Allocation::Outcome::folded;
        allocation.band    = bestFold;
        allocation.result  = bands[static_cast<size_t> (bestFold)];

        // Additive: the band keeps its frequency and Q and just changes size. Moving
        // its frequency to meet the request would drag a band the user may have
        // placed by hand.
        allocation.result.gainDb = std::clamp (allocation.result.gainDb + requested, -18.0f, 18.0f);

        return allocation;
    }

    //--------------------------------------------------------------------------
    // 2. Claim the free slot whose home frequency is nearest.
    const auto bestFree = nearestFreeBand (bands, request.frequencyHz);

    if (bestFree >= 0)
    {
        allocation.outcome = Allocation::Outcome::claimed;
        allocation.band    = bestFree;

        allocation.result.enabled     = true;
        allocation.result.type        = request.shape;
        allocation.result.frequencyHz = request.frequencyHz;
        allocation.result.gainDb      = dsp::bandTypeUsesGain (request.shape) ? requested : 0.0f;
        allocation.result.q           = request.q;

        return allocation;
    }

    //--------------------------------------------------------------------------
    // 3. Everything is in use. Take over the quietest band, but only if it is quiet
    //    enough to be doing nothing audible.
    int   spare      = -1;
    float spareGain  = spareBandGainDb;

    for (int i = 0; i < dsp::EqModule::numBands; ++i)
    {
        const auto& band = bands[static_cast<size_t> (i)];

        if (! dsp::bandTypeUsesGain (band.type))
            continue;   // a high-pass carries no gain, so "quiet" says nothing about it

        const auto magnitude = std::abs (band.gainDb);

        if (magnitude < spareGain)
        {
            spareGain = magnitude;
            spare     = i;
        }
    }

    if (spare >= 0)
    {
        allocation.outcome = Allocation::Outcome::reused;
        allocation.band    = spare;

        allocation.result.enabled     = true;
        allocation.result.type        = request.shape;
        allocation.result.frequencyHz = request.frequencyHz;
        allocation.result.gainDb      = dsp::bandTypeUsesGain (request.shape) ? requested : 0.0f;
        allocation.result.q           = request.q;

        return allocation;
    }

    //--------------------------------------------------------------------------
    // 4. Refuse, and say so. Landing the move on some arbitrary band would be worse
    //    than admitting the EQ is full: the agent can then tell the user, or undo
    //    something first.
    return allocation;
}

//==============================================================================
juce::String BandAllocator::describe (const Allocation& allocation)
{
    if (allocation.isRefusal())
        return "No band available: all eight are in use and none is spare. "
               "Undo a previous move or ask the user which band to replace.";

    const auto& band  = allocation.result;
    const auto  label = juce::String (dsp::bandTypeName (band.type)) + " at " + formatHz (band.frequencyHz);

    juce::String text;

    switch (allocation.outcome)
    {
        case Allocation::Outcome::folded:
            text = "Folded into band " + juce::String (allocation.band + 1)
                 + ", which was already working that region: " + label
                 + " now at " + formatDb (band.gainDb) + ".";
            break;

        case Allocation::Outcome::claimed:
            text = "Band " + juce::String (allocation.band + 1) + ": " + label
                 + " " + formatDb (band.gainDb) + ".";
            break;

        case Allocation::Outcome::reused:
            text = "Reused band " + juce::String (allocation.band + 1)
                 + ", which was doing nothing: " + label + " " + formatDb (band.gainDb) + ".";
            break;

        default:
            break;
    }

    if (allocation.wasClamped)
        text += " (Asked for " + formatDb (allocation.clampedFromDb)
              + "; clamped to the " + formatDb (maximumMoveDb) + " per-move limit.)";

    return text;
}

} // namespace aa::agent
