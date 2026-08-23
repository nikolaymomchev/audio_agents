#pragma once

#include <memory>
#include <juce_audio_processors/juce_audio_processors.h>

#include "PluginProcessor.h"
#include "ui/BandStrip.h"
#include "ui/ChatPanel.h"
#include "ui/CurveDisplay.h"
#include "ui/SettingsPanel.h"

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

    void setChatVisible (bool shouldBeVisible);

    CurveDisplay  curveDisplay;
    BandStrip     bandStrip;
    ChatPanel     chatPanel;
    SettingsPanel settingsPanel;

    /** Collapsing the chat leaves a plain EQ, which is the whole point of stage 1
        still being a plugin someone would use on its own.
    */
    juce::TextButton   chatToggle { "Chat" };
    bool               chatVisible = true;

    juce::ToggleButton bypassButton { "Bypass" };
    juce::Slider       outputTrimSlider;
    juce::Label        outputTrimLabel;

    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;
    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;

    std::unique_ptr<ButtonAttachment> bypassAttachment;
    std::unique_ptr<SliderAttachment> outputTrimAttachment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioAgentsEditor)
};
