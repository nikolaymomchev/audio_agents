#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "dsp/Biquad.h"
#include "dsp/CompressorModule.h"
#include "dsp/EqModule.h"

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
/** Reads a raw parameter value. An id that does not exist is a programming
    error, not a runtime condition, so it asserts rather than returning quietly.
*/
inline float readParameter (const juce::AudioProcessorValueTreeState& apvts, const juce::String& id)
{
    if (auto* value = apvts.getRawParameterValue (id))
        return value->load();

    jassertfalse;
    return 0.0f;
}

/** Writes through the parameter object rather than the tree, so the host sees a
    normal parameter change and automation records it. The range clamps whatever
    is asked for: the last of the three layers (prompt, tool, parameter) and the
    one that cannot be talked out of it.
*/
inline void setParameter (juce::AudioProcessorValueTreeState& apvts, const juce::String& id, float newValue)
{
    if (auto* parameter = apvts.getParameter (id))
        parameter->setValueNotifyingHost (parameter->convertTo0to1 (newValue));
    else
        jassertfalse;
}

inline void beginGesture (juce::AudioProcessorValueTreeState& apvts, const juce::String& id)
{
    if (auto* parameter = apvts.getParameter (id))
        parameter->beginChangeGesture();
}

inline void endGesture (juce::AudioProcessorValueTreeState& apvts, const juce::String& id)
{
    if (auto* parameter = apvts.getParameter (id))
        parameter->endChangeGesture();
}

/** One parameter set as a complete gesture, which is what an agent move is. */
inline void setParameterAsGesture (juce::AudioProcessorValueTreeState& apvts, const juce::String& id, float newValue)
{
    beginGesture (apvts, id);
    setParameter (apvts, id, newValue);
    endGesture (apvts, id);
}

//==============================================================================
/** The five raw pointers that make up one band, looked up once.

    The processor and the curve display both read every band on every block or
    every repaint, which is what these are for - getRawParameterValue does a
    string lookup, and neither of those places can afford one per field. They
    each declared their own identical struct and their own identical loop; a
    sixth band field meant remembering both.
*/
inline dsp::BandType bandTypeFromValue (float raw);

struct BandParameterCache
{
    std::atomic<float>* enabled   = nullptr;
    std::atomic<float>* type      = nullptr;
    std::atomic<float>* frequency = nullptr;
    std::atomic<float>* gain      = nullptr;
    std::atomic<float>* q         = nullptr;

    /** The band as settings, which is what every reader was assembling by hand. */
    dsp::BandSettings read() const
    {
        dsp::BandSettings settings;
        settings.enabled     = enabled->load() > 0.5f;
        settings.type        = bandTypeFromValue (type->load());
        settings.frequencyHz = frequency->load();
        settings.gainDb      = gain->load();
        settings.q           = q->load();
        return settings;
    }

    void cache (juce::AudioProcessorValueTreeState& apvts, int bandIndex)
    {
        enabled   = apvts.getRawParameterValue (bandId (bandIndex, "enabled"));
        type      = apvts.getRawParameterValue (bandId (bandIndex, "type"));
        frequency = apvts.getRawParameterValue (bandId (bandIndex, "freq"));
        gain      = apvts.getRawParameterValue (bandId (bandIndex, "gain"));
        q         = apvts.getRawParameterValue (bandId (bandIndex, "q"));
    }
};

/** The ten raw pointers of the dynamics processor, looked up once, for the
    same reason as the bands.
*/
struct CompressorParameterCache
{
    std::atomic<float>* enabled     = nullptr;
    std::atomic<float>* threshold   = nullptr;
    std::atomic<float>* ratio       = nullptr;
    std::atomic<float>* attack      = nullptr;
    std::atomic<float>* release     = nullptr;
    std::atomic<float>* knee        = nullptr;
    std::atomic<float>* makeup      = nullptr;
    std::atomic<float>* sidechainHp = nullptr;
    std::atomic<float>* actsOn      = nullptr;
    std::atomic<float>* range       = nullptr;

    dsp::CompressorSettings read() const
    {
        dsp::CompressorSettings settings;
        settings.enabled       = enabled->load() > 0.5f;
        settings.thresholdDb   = threshold->load();
        settings.ratio         = ratio->load();
        settings.attackMs      = attack->load();
        settings.releaseMs     = release->load();
        settings.kneeDb        = knee->load();
        settings.makeupDb      = makeup->load();
        settings.sidechainHpHz = sidechainHp->load();
        settings.rangeDb       = range->load();

        // A choice parameter reads back as its index.
        settings.actsOn        = actsOn->load() > 0.5f ? dsp::DynamicsTarget::quiet
                                                       : dsp::DynamicsTarget::loud;
        return settings;
    }

    void cache (juce::AudioProcessorValueTreeState& apvts)
    {
        enabled     = apvts.getRawParameterValue (compEnabledId);
        threshold   = apvts.getRawParameterValue (compThresholdId);
        ratio       = apvts.getRawParameterValue (compRatioId);
        attack      = apvts.getRawParameterValue (compAttackId);
        release     = apvts.getRawParameterValue (compReleaseId);
        knee        = apvts.getRawParameterValue (compKneeId);
        makeup      = apvts.getRawParameterValue (compMakeupId);
        sidechainHp = apvts.getRawParameterValue (compSidechainHpId);
        actsOn      = apvts.getRawParameterValue (compActsOnId);
        range       = apvts.getRawParameterValue (compRangeId);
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
