#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "dsp/Biquad.h"

namespace aa::params
{

/** Bumped only if a parameter's meaning changes in a way old sessions must not
    silently inherit. See juce::ParameterID version hints.
*/
inline constexpr int versionHint = 1;

inline constexpr const char* outputTrimId = "outputTrim";
inline constexpr const char* bypassId     = "bypass";

/** The compressor. Its own prefix rather than a second band-style family: there
    is one of it, and the ids read better in a host's automation list this way.
*/
inline constexpr const char* compEnabledId      = "compEnabled";
inline constexpr const char* compThresholdId    = "compThreshold";
inline constexpr const char* compRatioId        = "compRatio";
inline constexpr const char* compAttackId       = "compAttack";
inline constexpr const char* compReleaseId      = "compRelease";
inline constexpr const char* compKneeId         = "compKnee";
inline constexpr const char* compMakeupId       = "compMakeup";
inline constexpr const char* compSidechainHpId  = "compSidechainHp";

// Added when the compressor became a general dynamics processor: which side of
// the threshold it works on, and how far it is ever allowed to move the gain.
inline constexpr const char* compActsOnId       = "compActsOn";
inline constexpr const char* compRangeId        = "compRange";

/** Display names for BandType, in enum order. */
juce::StringArray bandTypeNames();

/** Display names for DynamicsTarget, in enum order. */
juce::StringArray dynamicsTargetNames();

/** Parameter id for one band, e.g. bandId (2, "freq") -> "band2_freq". */
juce::String bandId (int bandIndex, juce::StringRef suffix);

//==============================================================================
/** The five raw pointers that make up one band, looked up once.

    The processor and the curve display both read every band on every block or
    every repaint, which is what these are for - getRawParameterValue does a
    string lookup, and neither of those places can afford one per field. They
    each declared their own identical struct and their own identical loop; a
    sixth band field meant remembering both.
*/
struct BandParameterCache
{
    std::atomic<float>* enabled   = nullptr;
    std::atomic<float>* type      = nullptr;
    std::atomic<float>* frequency = nullptr;
    std::atomic<float>* gain      = nullptr;
    std::atomic<float>* q         = nullptr;

    void cache (juce::AudioProcessorValueTreeState& apvts, int bandIndex)
    {
        enabled   = apvts.getRawParameterValue (bandId (bandIndex, "enabled"));
        type      = apvts.getRawParameterValue (bandId (bandIndex, "type"));
        frequency = apvts.getRawParameterValue (bandId (bandIndex, "freq"));
        gain      = apvts.getRawParameterValue (bandId (bandIndex, "gain"));
        q         = apvts.getRawParameterValue (bandId (bandIndex, "q"));
    }
};

/** The suffixes a band is made of, for whoever has to walk all five. */
inline constexpr const char* bandSuffixes[] = { "enabled", "type", "freq", "gain", "q" };

/** A raw `type` parameter value as a BandType.

    The parameter is a float like everything else in the tree, and an out-of-range
    value would index past the end of the shape table, so the clamp is part of the
    conversion rather than something each caller remembers.
*/
inline dsp::BandType bandTypeFromValue (float raw)
{
    return static_cast<dsp::BandType> (
               juce::jlimit (0, static_cast<int> (dsp::BandType::numTypes) - 1,
                             juce::roundToInt (raw)));
}

juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

} // namespace aa::params
