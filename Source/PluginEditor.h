#pragma once

#include <memory>
#include <juce_audio_processors/juce_audio_processors.h>

#include "PluginProcessor.h"
#include "ui/BandStrip.h"
#include "ui/ChatPanel.h"
#include "ui/CurveDisplay.h"
#include "ui/SettingsPanel.h"

//==============================================================================
class AudioAgentsEditor final : public juce::AudioProcessorEditor,
                                private juce::ChangeListener
{
public:
    explicit AudioAgentsEditor (AudioAgentsProcessor&);
    ~AudioAgentsEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    AudioAgentsProcessor& audioProcessor;

    void setChatVisible (bool shouldBeVisible);

    /** The agent holds the A/B reference itself when it moves something, so the
        buttons follow the agent's changes as well as the user's clicks.
    */
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void refreshComparisonButtons();

    CurveDisplay  curveDisplay;
    BandStrip     bandStrip;
    ChatPanel     chatPanel;
    SettingsPanel settingsPanel;

    /** Collapsing the chat leaves a plain EQ, which is the whole point of stage 1
        still being a plugin someone would use on its own.
    */
    juce::TextButton   chatToggle { "Chat" };
    bool               chatVisible = true;

    /** Hold anchors the "before" curve; A/B flips between it and the current one.
        Bypass answers a different question - EQ against no EQ - so both belong in
        the header rather than one standing in for the other.
    */
    juce::TextButton   holdButton { "Hold" };
    juce::TextButton   abButton   { "A/B" };

    juce::ToggleButton bypassButton { "Bypass" };
    juce::Slider       outputTrimSlider;
    juce::Label        outputTrimLabel;

    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;
    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;

    std::unique_ptr<ButtonAttachment> bypassAttachment;
    std::unique_ptr<SliderAttachment> outputTrimAttachment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioAgentsEditor)
};
