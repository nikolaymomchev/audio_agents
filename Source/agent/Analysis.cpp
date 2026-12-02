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

    juce::String formatSeconds (float seconds)
    {
        if (seconds < 1.0f)
            return "under a second";

        if (seconds < 90.0f)
            return juce::String (juce::roundToInt (seconds)) + " s";

        return juce::String (juce::roundToInt (seconds / 60.0f)) + " min";
    }

    /** Mean of a range of bands, in power rather than in decibels. */
    float meanDb (const std::array<float, AnalysisSnapshot::numBands>& bands, int first, int last)
    {
        float power = 0.0f;
        int   count = 0;

        for (int band = first; band <= last && band < AnalysisSnapshot::numBands; ++band)
        {
            power += decibelsToPower (bands[static_cast<size_t> (band)]);
            ++count;
        }

        return count > 0 ? 10.0f * std::log10 (power / static_cast<float> (count)) : -100.0f;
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
juce::String measurementLabel (MeasurePoint point, bool dynamicsEnabled)
{
    switch (point)
    {
        case MeasurePoint::input:        return "pre-EQ";
        case MeasurePoint::preDynamics:  return dynamicsEnabled ? "post-EQ, pre-dynamics" : "post-EQ";
        case MeasurePoint::output:       break;
    }

    // With the dynamics off the two are the same audio, and claiming otherwise
    // would have the model looking for a difference that cannot be there.
    return dynamicsEnabled ? "output, post-EQ and post-dynamics" : "output, post-EQ";
}

//==============================================================================
juce::String describeAnalysis (const AnalysisSnapshot& snapshot, const juce::String& whereLabel)
{
    if (! snapshot.hasAudio)
        return "Analysis (" + whereLabel + "): nothing has been captured - no audio has played since "
               "this plugin was loaded. Ask the user to play the track rather than guessing at what "
               "it sounds like.";

    /*
        The age is not decoration. A measurement of a part that played two minutes
        ago may describe a different section of the song entirely, and the model
        can only allow for that if it is told.
    */
    const auto when = snapshot.isLive
                        ? formatSeconds (snapshot.capturedSeconds) + ", playing now"
                        : formatSeconds (snapshot.capturedSeconds) + " captured "
                              + formatSeconds (snapshot.secondsSinceCapture) + " ago";

    juce::StringArray bands;

    for (int band = 0; band < AnalysisSnapshot::numBands; ++band)
        bands.add (AnalysisSnapshot::bandLabel (band) + " "
                     + formatDecibels (snapshot.averageDb[static_cast<size_t> (band)]) + "/"
                     + formatDecibels (snapshot.peakDb[static_cast<size_t> (band)]));

    auto text = "Analysis (" + whereLabel + ", " + when + ")\n"
                + "Spectrum dB FS, avg/peak: " + bands.joinIntoString (" | ") + "\n"
                + "Crest " + formatOneDecimal (snapshot.crestDb) + " dB"
                + " | Loudness " + formatOneDecimal (snapshot.loudnessLufs) + " LUFS"
                + " | PSR " + formatOneDecimal (snapshot.psrDb) + " dB"
                + " | Transients " + formatOneDecimal (snapshot.transientsPerSecond) + "/s";

    // Only when the window held enough three-second blocks to mean anything.
    if (snapshot.hasLoudnessRange)
        text += " | Range " + formatOneDecimal (snapshot.loudnessRangeLu) + " LU";

    /*
        What the dynamics processor did, said as what the signal became rather than
        as how hard the processor pushed. A gain reduction figure cannot answer
        "did it get more even", and that is the whole question.
    */
    if (snapshot.dynamics.measured)
    {
        const auto& effect = snapshot.dynamics;

        text += "\nDynamics did this: PSR " + formatOneDecimal (effect.psrBefore) + " -> "
                  + formatOneDecimal (effect.psrAfter) + " dB, loudness "
                  + formatOneDecimal (effect.loudnessBefore) + " -> "
                  + formatOneDecimal (effect.loudnessAfter) + " LUFS";

        if (effect.hasRange)
            text += ", range " + formatOneDecimal (effect.rangeBefore) + " -> "
                      + formatOneDecimal (effect.rangeAfter) + " LU";

        text += ". Deepest gain change " + formatOneDecimal (effect.deepestGainChangeDb)
                  + " dB, working " + juce::String (juce::roundToInt (effect.workingPercent))
                  + "% of the window.";
    }

    return text;
}

//==============================================================================
juce::String describeCharacter (const AnalysisSnapshot& snapshot)
{
    if (! snapshot.hasAudio)
        return "nothing captured yet - play the track";

    juce::StringArray parts;

    //--- how much of the spectrum is occupied ---------------------------------
    {
        auto loudest = -200.0f;

        for (const auto level : snapshot.averageDb)
            loudest = std::max (loudest, level);

        int occupied = 0;
        int lowest   = AnalysisSnapshot::numBands;
        int highest  = 0;

        for (int band = 0; band < AnalysisSnapshot::numBands; ++band)
        {
            if (snapshot.averageDb[static_cast<size_t> (band)] < loudest - 15.0f)
                continue;

            ++occupied;
            lowest  = std::min (lowest, band);
            highest = std::max (highest, band);
        }

        if (occupied >= 8)
            parts.add ("wideband");
        else if (occupied <= 3)
            parts.add ("narrow, around " + AnalysisSnapshot::bandLabel (lowest == highest ? lowest
                                                                                          : (lowest + highest) / 2));
        else
            parts.add ("limited band, " + AnalysisSnapshot::bandLabel (lowest) + " to "
                         + AnalysisSnapshot::bandLabel (highest));

        // Tilt, from the bottom three octaves against the top three.
        const auto tilt = meanDb (snapshot.averageDb, 0, 2) - meanDb (snapshot.averageDb, 7, 9);

        if (tilt > 10.0f)
            parts.add ("low-heavy");
        else if (tilt < -10.0f)
            parts.add ("top-heavy");
    }

    //--- how loud -------------------------------------------------------------
    {
        const auto lufs = snapshot.loudnessLufs;

        const auto level = lufs > -9.0f  ? "very loud"
                         : lufs > -16.0f ? "loud"
                         : lufs > -24.0f ? "moderate"
                         : lufs > -35.0f ? "quiet"
                                         : "very quiet";

        parts.add (juce::String (level) + " (" + formatOneDecimal (lufs) + " LUFS)");
    }

    //--- what the level is doing over time ------------------------------------
    {
        /*
            Both thresholds dropped by 3 dB when the crest moved onto the same
            channel-summed footing as PLR and PSR: the number means the same thing
            about the material, it just reads about 3 dB lower on correlated
            audio. These were 10 and 6 against the old mono-mixdown crest.
        */
        if (snapshot.transientsPerSecond > 2.0f && snapshot.crestDb > 7.0f)
            parts.add ("percussive, " + formatOneDecimal (snapshot.transientsPerSecond) + " hits/s");
        else if (snapshot.crestDb < 3.0f)
            parts.add ("dense, little dynamic range");
        else if (snapshot.transientsPerSecond < 0.5f)
            parts.add ("sustained");
    }

    return parts.joinIntoString (", ");
}

} // namespace aa::agent
