#include "BandAllocator.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace aa::agent
{

namespace
{
    std::string formatHz (float hz)
    {
        char buffer[32];

        if (hz >= 1000.0f)
            std::snprintf (buffer, sizeof (buffer), "%.1f kHz", hz / 1000.0f);
        else
            std::snprintf (buffer, sizeof (buffer), "%.0f Hz", hz);

        return buffer;
    }

    std::string formatDb (float db)
    {
        char buffer[32];
        std::snprintf (buffer, sizeof (buffer), "%+.1f dB", db);
        return buffer;
    }

    const char* shapeName (dsp::BandType type)
    {
        switch (type)
        {
            case dsp::BandType::bell:      return "bell";
            case dsp::BandType::lowShelf:  return "low shelf";
            case dsp::BandType::highShelf: return "high shelf";
            case dsp::BandType::highPass:  return "high pass";
            case dsp::BandType::lowPass:   return "low pass";
            case dsp::BandType::notch:     return "notch";
            default:                       return "band";
        }
    }

    bool shapeUsesGain (dsp::BandType type)
    {
        return type == dsp::BandType::bell
            || type == dsp::BandType::lowShelf
            || type == dsp::BandType::highShelf;
    }
}

//==============================================================================
const std::array<float, dsp::EqModule::numBands>& BandAllocator::defaultFrequencies()
{
    // Mirrors EqModule::defaultLayout(). Kept as plain floats so this file stays
    // free of JUCE and of the parameter tree.
    static const std::array<float, dsp::EqModule::numBands> frequencies
    {
        30.0f, 100.0f, 250.0f, 800.0f, 2500.0f, 6000.0f, 10000.0f, 18000.0f
    };

    return frequencies;
}

float BandAllocator::octaveDistance (float a, float b)
{
    if (a <= 0.0f || b <= 0.0f)
        return 1.0e9f;

    return std::abs (std::log2 (a / b));
}

bool BandAllocator::shapesMatch (dsp::BandType a, dsp::BandType b)
{
    return a == b;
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

        if (! band.enabled || ! shapesMatch (band.type, request.shape))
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
    // 2. Claim the free slot whose home frequency is nearest, measured in octaves
    //    so "nearest" means nearest by ear rather than by hertz.
    int   bestFree         = -1;
    float bestFreeDistance = 1.0e9f;

    for (int i = 0; i < dsp::EqModule::numBands; ++i)
    {
        if (bands[static_cast<size_t> (i)].enabled)
            continue;

        const auto distance = octaveDistance (defaultFrequencies()[static_cast<size_t> (i)],
                                              request.frequencyHz);

        if (distance < bestFreeDistance)
        {
            bestFreeDistance = distance;
            bestFree         = i;
        }
    }

    if (bestFree >= 0)
    {
        allocation.outcome = Allocation::Outcome::claimed;
        allocation.band    = bestFree;

        allocation.result.enabled     = true;
        allocation.result.type        = request.shape;
        allocation.result.frequencyHz = request.frequencyHz;
        allocation.result.gainDb      = shapeUsesGain (request.shape) ? requested : 0.0f;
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

        if (! shapeUsesGain (band.type))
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
        allocation.result.gainDb      = shapeUsesGain (request.shape) ? requested : 0.0f;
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
std::string BandAllocator::describe (const Allocation& allocation)
{
    if (allocation.isRefusal())
        return "No band available: all eight are in use and none is spare. "
               "Undo a previous move or ask the user which band to replace.";

    const auto& band  = allocation.result;
    const auto  label = std::string (shapeName (band.type)) + " at " + formatHz (band.frequencyHz);

    std::string text;

    switch (allocation.outcome)
    {
        case Allocation::Outcome::folded:
            text = "Folded into band " + std::to_string (allocation.band + 1)
                 + ", which was already working that region: " + label
                 + " now at " + formatDb (band.gainDb) + ".";
            break;

        case Allocation::Outcome::claimed:
            text = "Band " + std::to_string (allocation.band + 1) + ": " + label
                 + " " + formatDb (band.gainDb) + ".";
            break;

        case Allocation::Outcome::reused:
            text = "Reused band " + std::to_string (allocation.band + 1)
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
