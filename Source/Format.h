#pragma once

#include <juce_core/juce_core.h>

/*
    How a frequency, a gain and a ratio are written wherever the user or the
    model reads them: the tool replies, the allocator's description, the
    parameter strings the host shows and the displays. One spelling, so "4.0:1"
    in the chat and "4.0:1" on the curve are the same text.
*/
namespace aa
{

inline juce::String formatHz (float hz)
{
    return hz >= 1000.0f ? juce::String (hz / 1000.0f, 1) + " kHz"
                         : juce::String (juce::roundToInt (hz)) + " Hz";
}

inline juce::String formatDb (float db)
{
    return (db >= 0.0f ? "+" : "") + juce::String (db, 1) + " dB";
}

/** Below 1:1 the processor works upward, and the ratio is conventionally
    written the other way round: 0.5 is 1:2, not 0.5:1.
*/
inline juce::String formatRatio (float ratio)
{
    if (ratio < 1.0f && ratio > 0.0f)
        return "1:" + juce::String (1.0f / ratio, 1);

    return juce::String (ratio, 1) + ":1";
}

} // namespace aa
