#pragma once

#include <memory>
#include <juce_audio_processors/juce_audio_processors.h>

#include "PluginProcessor.h"
#include "ui/BandStrip.h"
#include "ui/CurveDisplay.h"

//==============================================================================
class AudioAgentsEditor final : public juce::AudioProcessorEditor
{
public:
    explicit AudioAgentsEditor (AudioAgentsProcessor&);
    ~AudioAgentsEditor() override = default;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    AudioAgentsProcessor& audioProcessor;

    CurveDisplay curveDisplay;
    BandStrip    bandStrip;

    juce::ToggleButton bypassButton { "Bypass" };
    juce::Slider       outputTrimSlider;
    juce::Label        outputTrimLabel;

    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;
    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;

    std::unique_ptr<ButtonAttachment> bypassAttachment;
    std::unique_ptr<SliderAttachment> outputTrimAttachment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioAgentsEditor)
};
