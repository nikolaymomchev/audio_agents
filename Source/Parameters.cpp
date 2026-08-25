#include "Parameters.h"

#include "dsp/CompressorModule.h"
#include "dsp/EqModule.h"

namespace aa::params
{

juce::StringArray bandTypeNames()
{
    // Order must match aa::dsp::BandType.
    return { "Bell", "Low Shelf", "High Shelf", "High Pass", "Low Pass", "Notch" };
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

    //--- the compressor -------------------------------------------------------
    juce::String ratioToString (float value, int)
    {
        return juce::String (value, value < 10.0f ? 1 : 0) + ":1";
    }

    juce::String sidechainToString (float valueHz, int)
    {
        return valueHz < 20.0f ? juce::String ("Off")
                               : juce::String (juce::roundToInt (valueHz)) + " Hz";
    }

    juce::NormalisableRange<float> ratioRange()
    {
        // Skewed so the useful half of the range - 1.5:1 to 6:1 - occupies the
        // useful half of the control, rather than being squeezed into its first
        // quarter by the 20:1 top end.
        juce::NormalisableRange<float> range { 1.0f, 20.0f, 0.1f };
        range.setSkewForCentre (4.0f);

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
            juce::NormalisableRange<float> { -60.0f, 0.0f, 0.1f },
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
            timeRange (0.1f, 200.0f, 10.0f),
            compDefaults.attackMs,
            juce::AudioParameterFloatAttributes().withLabel ("ms")));

        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { compReleaseId, versionHint },
            "Comp Release",
            timeRange (5.0f, 2000.0f, 150.0f),
            compDefaults.releaseMs,
            juce::AudioParameterFloatAttributes().withLabel ("ms")));

        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { compKneeId, versionHint },
            "Comp Knee",
            juce::NormalisableRange<float> { 0.0f, 24.0f, 0.1f },
            compDefaults.kneeDb,
            juce::AudioParameterFloatAttributes().withLabel ("dB")));

        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { compMakeupId, versionHint },
            "Comp Makeup",
            juce::NormalisableRange<float> { -12.0f, 24.0f, 0.1f },
            compDefaults.makeupDb,
            juce::AudioParameterFloatAttributes().withLabel ("dB")));

        // Zero is off rather than 20 Hz, so the parameter's bottom end is a state
        // and not a very low filter the user has to recognise as inaudible.
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { compSidechainHpId, versionHint },
            "Comp Sidechain HP",
            juce::NormalisableRange<float> { 0.0f, 500.0f, 1.0f },
            compDefaults.sidechainHpHz,
            juce::AudioParameterFloatAttributes()
                .withLabel ("Hz")
                .withStringFromValueFunction (sidechainToString)));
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
