#include "PluginEditor.h"

namespace
{
    const juce::Colour chromeColour { 0xff14171c };
    const juce::Colour labelColour  { 0xff6e7787 };
}

//==============================================================================
AudioAgentsEditor::AudioAgentsEditor (AudioAgentsProcessor& processorToUse)
    : juce::AudioProcessorEditor (&processorToUse),
      audioProcessor (processorToUse),
      curveDisplay (processorToUse.apvts, processorToUse, processorToUse.getAnalyser()),
      bandStrip (processorToUse.apvts)
{
    addAndMakeVisible (curveDisplay);
    addAndMakeVisible (bandStrip);

    curveDisplay.onBandSelected = [this] (int band) { bandStrip.setBand (band); };
    bandStrip.setBand (curveDisplay.getSelectedBand());

    bypassButton.setColour (juce::ToggleButton::textColourId, labelColour);
    bypassButton.setColour (juce::ToggleButton::tickDisabledColourId, labelColour);
    addAndMakeVisible (bypassButton);

    outputTrimSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    outputTrimSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 56, 20);
    outputTrimSlider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    addAndMakeVisible (outputTrimSlider);

    outputTrimLabel.setText ("Out", juce::dontSendNotification);
    outputTrimLabel.setColour (juce::Label::textColourId, labelColour);
    outputTrimLabel.setJustificationType (juce::Justification::centredRight);
    addAndMakeVisible (outputTrimLabel);

    bypassAttachment     = std::make_unique<ButtonAttachment> (audioProcessor.apvts,
                                                               aa::params::bypassId,
                                                               bypassButton);
    outputTrimAttachment = std::make_unique<SliderAttachment> (audioProcessor.apvts,
                                                               aa::params::outputTrimId,
                                                               outputTrimSlider);

    setResizable (true, true);
    setResizeLimits (720, 400, 1800, 1000);
    setSize (920, 520);
}

//==============================================================================
void AudioAgentsEditor::paint (juce::Graphics& g)
{
    g.fillAll (chromeColour);
}

void AudioAgentsEditor::resized()
{
    auto area = getLocalBounds();
    auto top  = area.removeFromTop (32);

    bypassButton    .setBounds (top.removeFromRight (86).reduced (6, 5));
    outputTrimSlider.setBounds (top.removeFromRight (170).reduced (2, 5));
    outputTrimLabel .setBounds (top.removeFromRight (34).reduced (0, 5));

    bandStrip   .setBounds (area.removeFromBottom (58));
    curveDisplay.setBounds (area);
}
