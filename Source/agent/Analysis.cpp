#include "Analysis.h"

#include <cmath>

namespace aa::agent
{

namespace
{
    /** The lowest report band. Every other one is an octave above the last, which
        lands the top of the range on 16 kHz.
    */
    constexpr float lowestBandHz = 31.25f;

    float decibelsToPower (float decibels)
    {
        return std::pow (10.0f, decibels * 0.1f);
    }

    juce::String formatDecibels (float decibels)
    {
        return juce::String (juce::roundToInt (decibels));
    }

    juce::String formatOneDecimal (float value)
    {
        return juce::String (value, 1);
    }
}

//==============================================================================
float AnalysisSnapshot::bandCentreHz (int index)
{
    return lowestBandHz * std::pow (2.0f, static_cast<float> (index));
}

juce::String AnalysisSnapshot::bandLabel (int index)
{
    /*
        The nominal octave-band names, not the exact centres: rounding 62.5 gives
        "62", and every graphic EQ ever made calls that band 63. The model has read
        a great many mixing forums and none of them say 62.

        Kilohertz at the top because "8k" costs one token where "8000Hz" costs
        three, on a table that is sent every single turn.
    */
    static const char* const names[numBands] =
        { "31", "63", "125", "250", "500", "1k", "2k", "4k", "8k", "16k" };

    if (! juce::isPositiveAndBelow (index, numBands))
        return {};

    // Only the first band carries the unit. Saying it ten times tells the model
    // nothing it did not know after the first.
    return index == 0 ? juce::String (names[index]) + "Hz"
                      : juce::String (names[index]);
}

//==============================================================================
std::array<float, AnalysisSnapshot::numBands> foldToReportBands (const float* levelsDb,
                                                                int   count,
                                                                float lowestHz,
                                                                float highestHz)
{
    std::array<float, AnalysisSnapshot::numBands> folded {};
    folded.fill (-100.0f);

    if (levelsDb == nullptr || count <= 0 || ! (highestHz > lowestHz))
        return folded;

    const auto logRange = std::log (highestHz / lowestHz);

    for (int band = 0; band < AnalysisSnapshot::numBands; ++band)
    {
        const auto centre = AnalysisSnapshot::bandCentreHz (band);

        // Half an octave either side, so the ten bands tile the range without
        // gaps and without counting any display band twice.
        const auto lower = centre * 0.70710678f;
        const auto upper = centre * 1.41421356f;

        double power    = 0.0;
        int    included = 0;

        for (int index = 0; index < count; ++index)
        {
            const auto proportion   = (static_cast<float> (index) + 0.5f) / static_cast<float> (count);
            const auto displayCentre = lowestHz * std::exp (proportion * logRange);

            if (displayCentre < lower || displayCentre >= upper)
                continue;

            power += decibelsToPower (levelsDb[index]);
            ++included;
        }

        if (included > 0)
            folded[static_cast<size_t> (band)] = 10.0f * std::log10 (static_cast<float> (power / included));
    }

    return folded;
}

//==============================================================================
juce::String describeAnalysis (const AnalysisSnapshot& snapshot, const juce::String& whereLabel)
{
    if (! snapshot.hasSignal)
        return "Analysis (" + whereLabel + "): no audio is playing, so there is nothing to measure. "
               "Ask the user to play the track rather than guessing at what it sounds like.";

    juce::StringArray bands;

    for (int band = 0; band < AnalysisSnapshot::numBands; ++band)
        bands.add (AnalysisSnapshot::bandLabel (band) + " "
                     + formatDecibels (snapshot.bandLevelsDb[static_cast<size_t> (band)]));

    return "Spectrum (dB FS, 3 s avg, " + whereLabel + "): " + bands.joinIntoString (" | ") + "\n"
           + "Crest " + formatOneDecimal (snapshot.crestDb) + " dB"
           + " | Short-term " + formatOneDecimal (snapshot.shortTermLufs) + " LUFS"
           + " | Transients " + formatOneDecimal (snapshot.transientsPerSecond) + "/s";
}

} // namespace aa::agent
