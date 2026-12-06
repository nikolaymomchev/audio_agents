#include "Parameters.h"

#include "Format.h"

#include "dsp/CompressorModule.h"
#include "dsp/EqModule.h"

namespace aa::params
{

juce::StringArray bandTypeNames()
{
    // Order must match aa::dsp::BandType.
    return { "Bell", "Low Shelf", "High Shelf", "High Pass", "Low Pass", "Notch" };
}

juce::StringArray dynamicsTargetNames()
{
    // Order must match aa::dsp::DynamicsTarget.
    return { "Loud", "Quiet" };
}

juce::String bandId (int bandIndex, juce::StringRef suffix)
{
    return "band" + juce::String (bandIndex) + "_" + suffix;
}

namespace
{
    juce::String frequencyToString (float valueHz, int)
    {
        if (valueHz >= 1000.0f)
            return juce::String (valueHz / 1000.0f, valueHz >= 10000.0f ? 1 : 2) + " kHz";

        return juce::String (valueHz, valueHz < 100.0f ? 1 : 0) + " Hz";
    }

    float stringToFrequency (const juce::String& text)
    {
        const auto value = text.retainCharacters ("0123456789.").getFloatValue();

        return text.containsIgnoreCase ("k") ? value * 1000.0f : value;
    }

    juce::NormalisableRange<float> frequencyRange()
    {
        juce::NormalisableRange<float> range { 20.0f, 20000.0f };
        range.setSkewForCentre (1000.0f);

        return range;
    }

    juce::NormalisableRange<float> qRange()
    {
        juce::NormalisableRange<float> range { 0.1f, 10.0f };
        range.setSkewForCentre (1.0f);

        return range;
    }

    //--- the dynamics processor -----------------------------------------------
    juce::String ratioToString (float value, int)
    {
        return formatRatio (value);
    }

    juce::String sidechainToString (float valueHz, int)
    {
        return valueHz < 20.0f ? juce::String ("Off")
                               : juce::String (juce::roundToInt (valueHz)) + " Hz";
    }

    juce::NormalisableRange<float> ratioRange()
    {
        /*
            Below 1:1 the processor works upward, so the range has to reach down
            as well as up and 1:1 - the setting that does nothing - has to be easy
            to land on. Skewed to put it just under halfway, which leaves the
            useful compression range of 1.5:1 to 6:1 spread over the upper half
            rather than squeezed against the 20:1 end.
        */
        juce::NormalisableRange<float> range { aa::dsp::dynamicsLimits::ratio[0], aa::dsp::dynamicsLimits::ratio[1] };
        range.setSkewForCentre (1.5f);

        return range;
    }

    /** Attack and release both want a logarithmic feel: the difference between
        1 ms and 5 ms matters as much as the one between 100 ms and 500 ms.
    */
    juce::NormalisableRange<float> timeRange (float lowest, float highest, float centre)
    {
        juce::NormalisableRange<float> range { lowest, highest, 0.1f };
        range.setSkewForCentre (centre);

        return range;
    }
}

juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    const auto defaults = aa::dsp::EqModule::defaultLayout();

    for (int band = 0; band < aa::dsp::EqModule::numBands; ++band)
    {
        const auto& preset      = defaults[static_cast<size_t> (band)];
        const auto  displayName = "Band " + juce::String (band + 1) + " ";

        layout.add (std::make_unique<juce::AudioParameterBool> (
            juce::ParameterID { bandId (band, "enabled"), versionHint },
            displayName + "On",
            preset.enabled));

        layout.add (std::make_unique<juce::AudioParameterChoice> (
            juce::ParameterID { bandId (band, "type"), versionHint },
            displayName + "Type",
            bandTypeNames(),
            static_cast<int> (preset.type)));

        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { bandId (band, "freq"), versionHint },
            displayName + "Freq",
            frequencyRange(),
            preset.frequencyHz,
            juce::AudioParameterFloatAttributes()
                .withLabel ("Hz")
                .withStringFromValueFunction (frequencyToString)
                .withValueFromStringFunction (stringToFrequency)));

        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { bandId (band, "gain"), versionHint },
            displayName + "Gain",
            juce::NormalisableRange<float> { -18.0f, 18.0f, 0.1f },
            preset.gainDb,
            juce::AudioParameterFloatAttributes().withLabel ("dB")));

        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { bandId (band, "q"), versionHint },
            displayName + "Q",
            qRange(),
            preset.q));
    }

    //--- the compressor -------------------------------------------------------
    {
        const auto compDefaults = aa::dsp::CompressorSettings();

        layout.add (std::make_unique<juce::AudioParameterBool> (
            juce::ParameterID { compEnabledId, versionHint },
            "Comp On",
            compDefaults.enabled));

        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { compThresholdId, versionHint },
            "Comp Threshold",
            juce::NormalisableRange<float> { aa::dsp::dynamicsLimits::thresholdDb[0], aa::dsp::dynamicsLimits::thresholdDb[1], 0.1f },
            compDefaults.thresholdDb,
            juce::AudioParameterFloatAttributes().withLabel ("dB")));

        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { compRatioId, versionHint },
            "Comp Ratio",
            ratioRange(),
            compDefaults.ratio,
            juce::AudioParameterFloatAttributes()
                .withStringFromValueFunction (ratioToString)));

        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { compAttackId, versionHint },
            "Comp Attack",
            timeRange (aa::dsp::dynamicsLimits::attackMs[0], aa::dsp::dynamicsLimits::attackMs[1], 10.0f),
            compDefaults.attackMs,
            juce::AudioParameterFloatAttributes().withLabel ("ms")));

        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { compReleaseId, versionHint },
            "Comp Release",
            timeRange (aa::dsp::dynamicsLimits::releaseMs[0], aa::dsp::dynamicsLimits::releaseMs[1], 150.0f),
            compDefaults.releaseMs,
            juce::AudioParameterFloatAttributes().withLabel ("ms")));

        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { compKneeId, versionHint },
            "Comp Knee",
            juce::NormalisableRange<float> { aa::dsp::dynamicsLimits::kneeDb[0], aa::dsp::dynamicsLimits::kneeDb[1], 0.1f },
            compDefaults.kneeDb,
            juce::AudioParameterFloatAttributes().withLabel ("dB")));

        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { compMakeupId, versionHint },
            "Comp Makeup",
            juce::NormalisableRange<float> { aa::dsp::dynamicsLimits::makeupDb[0], aa::dsp::dynamicsLimits::makeupDb[1], 0.1f },
            compDefaults.makeupDb,
            juce::AudioParameterFloatAttributes().withLabel ("dB")));

        // Zero is off rather than 20 Hz, so the parameter's bottom end is a state
        // and not a very low filter the user has to recognise as inaudible.
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { compSidechainHpId, versionHint },
            "Comp Sidechain HP",
            juce::NormalisableRange<float> { 0.0f, aa::dsp::dynamicsLimits::sidechainHpHz[1], 1.0f },
            compDefaults.sidechainHpHz,
            juce::AudioParameterFloatAttributes()
                .withLabel ("Hz")
                .withStringFromValueFunction (sidechainToString)));

        // Which side of the threshold is processed. A choice rather than a float
        // because it is a state and not a quantity, and hosts draw it as a switch.
        layout.add (std::make_unique<juce::AudioParameterChoice> (
            juce::ParameterID { compActsOnId, versionHint },
            "Dyn Acts On",
            dynamicsTargetNames(),
            static_cast<int> (compDefaults.actsOn)));

        // 60 dB is the top of the range and means "no limit" for any compression
        // setting; it matters on the quiet side, where it is what separates an
        // expander from a gate that swallows every tail.
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { compRangeId, versionHint },
            "Dyn Range",
            juce::NormalisableRange<float> { aa::dsp::dynamicsLimits::rangeDb[0], aa::dsp::dynamicsLimits::rangeDb[1], 0.1f },
            compDefaults.rangeDb,
            juce::AudioParameterFloatAttributes().withLabel ("dB")));
    }

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { outputTrimId, versionHint },
        "Output Trim",
        juce::NormalisableRange<float> { -24.0f, 24.0f, 0.1f },
        0.0f,
        juce::AudioParameterFloatAttributes().withLabel ("dB")));

    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { bypassId, versionHint },
        "Bypass",
        false));

    return layout;
}

} // namespace aa::params
