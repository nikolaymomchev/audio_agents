#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace aa::params
{

/** Bumped only if a parameter's meaning changes in a way old sessions must not
    silently inherit. See juce::ParameterID version hints.
*/
inline constexpr int versionHint = 1;

inline constexpr const char* outputTrimId = "outputTrim";
inline constexpr const char* bypassId     = "bypass";

/** Display names for BandType, in enum order. */
juce::StringArray bandTypeNames();

/** Parameter id for one band, e.g. bandId (2, "freq") -> "band2_freq". */
juce::String bandId (int bandIndex, juce::StringRef suffix);

juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

} // namespace aa::params
