#include "Parameters.h"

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
