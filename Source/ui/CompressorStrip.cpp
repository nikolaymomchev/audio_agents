#include "CompressorStrip.h"

namespace
{
    const juce::Colour panelColour   { 0xff14171c };
    const juce::Colour captionColour { 0xff6e7787 };
    const juce::Colour valueColour   { 0xff9fb3c8 };
    const juce::Colour barColour     { 0xff273040 };

    void styleCaption (juce::Label& label, const juce::String& text)
    {
        label.setText (text, juce::dontSendNotification);
        label.setColour (juce::Label::textColourId, captionColour);
        label.setJustificationType (juce::Justification::centredLeft);
        label.setFont (juce::Font (juce::FontOptions (10.5f)));
    }
}

//==============================================================================
CompressorStrip::CompressorStrip (juce::AudioProcessorValueTreeState& stateToUse)
    : apvts (stateToUse)
{
    titleLabel.setText ("Compressor", juce::dontSendNotification);
    titleLabel.setColour (juce::Label::textColourId, valueColour);
    titleLabel.setFont (juce::Font (juce::FontOptions (12.0f)));
    titleLabel.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (titleLabel);

    enableButton.setColour (juce::ToggleButton::textColourId, captionColour);
    enableButton.setColour (juce::ToggleButton::tickDisabledColourId, captionColour);
    addAndMakeVisible (enableButton);

    for (auto* slider : { &thresholdSlider, &ratioSlider, &attackSlider, &releaseSlider,
                          &kneeSlider, &makeupSlider, &sidechainSlider })
    {
        slider->setSliderStyle (juce::Slider::LinearBar);
        slider->setColour (juce::Slider::trackColourId, barColour);
        slider->setColour (juce::Slider::textBoxTextColourId, valueColour);
        slider->setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        addAndMakeVisible (*slider);
    }

    styleCaption (thresholdCaption, "Threshold");
    styleCaption (ratioCaption,     "Ratio");
    styleCaption (attackCaption,    "Attack");
    styleCaption (releaseCaption,   "Release");
    styleCaption (kneeCaption,      "Knee");
    styleCaption (makeupCaption,    "Makeup");
    styleCaption (sidechainCaption, "Sidechain HP");

    for (auto* caption : { &thresholdCaption, &ratioCaption, &attackCaption, &releaseCaption,
                           &kneeCaption, &makeupCaption, &sidechainCaption })
        addAndMakeVisible (*caption);

    enableAttachment    = std::make_unique<ButtonAttachment> (apvts, aa::params::compEnabledId,     enableButton);
    thresholdAttachment = std::make_unique<SliderAttachment> (apvts, aa::params::compThresholdId,   thresholdSlider);
    ratioAttachment     = std::make_unique<SliderAttachment> (apvts, aa::params::compRatioId,       ratioSlider);
    attackAttachment    = std::make_unique<SliderAttachment> (apvts, aa::params::compAttackId,      attackSlider);
    releaseAttachment   = std::make_unique<SliderAttachment> (apvts, aa::params::compReleaseId,     releaseSlider);
    kneeAttachment      = std::make_unique<SliderAttachment> (apvts, aa::params::compKneeId,        kneeSlider);
    makeupAttachment    = std::make_unique<SliderAttachment> (apvts, aa::params::compMakeupId,      makeupSlider);
    sidechainAttachment = std::make_unique<SliderAttachment> (apvts, aa::params::compSidechainHpId, sidechainSlider);
}

//==============================================================================
void CompressorStrip::paint (juce::Graphics& g)
{
    g.fillAll (panelColour);
}

void CompressorStrip::resized()
{
    auto area = getLocalBounds().reduced (8, 6);

    auto captionRow = area.removeFromTop (13);
    auto controlRow = area;

    // Caption above, control below, in matching columns - the same shape as
    // BandStrip, so switching tabs does not move the eye.
    auto layoutColumn = [&] (juce::Label& caption, juce::Component& control, int width, int gap)
    {
        caption.setBounds (captionRow.removeFromLeft (width));
        control.setBounds (controlRow.removeFromLeft (width).reduced (0, 1));

        captionRow.removeFromLeft (gap);
        controlRow.removeFromLeft (gap);
    };

    titleLabel  .setBounds (captionRow.removeFromLeft (86));
    enableButton.setBounds (controlRow.removeFromLeft (86));

    captionRow.removeFromLeft (10);
    controlRow.removeFromLeft (10);

    /*
        Threshold and ratio get the widest columns because they are the two the
        user reaches for, and the two the agent talks about. The sidechain
        high-pass is last because it is the one nobody touches most days.
    */
    layoutColumn (thresholdCaption, thresholdSlider, 120, 8);
    layoutColumn (ratioCaption,     ratioSlider,     100, 8);
    layoutColumn (attackCaption,    attackSlider,     96, 8);
    layoutColumn (releaseCaption,   releaseSlider,    96, 8);
    layoutColumn (kneeCaption,      kneeSlider,       84, 8);
    layoutColumn (makeupCaption,    makeupSlider,     92, 8);
    layoutColumn (sidechainCaption, sidechainSlider, 104, 0);
}
