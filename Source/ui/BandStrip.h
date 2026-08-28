#pragma once

#include <memory>
#include <juce_audio_processors/juce_audio_processors.h>

#include "Theme.h"
#include "../Parameters.h"
#include "ValueSlider.h"
#include "../dsp/Biquad.h"

//==============================================================================
/*
    Numeric controls for whichever band is selected on the curve. Drag the node
    for feel, type a number here for precision.

    Attachments are bound to a specific parameter id, so switching bands rebuilds
    them rather than trying to re-point them.
*/
class BandStrip final : public juce::Component
{
public:
    explicit BandStrip (juce::AudioProcessorValueTreeState& stateToUse);

    /** Point the strip at a band, or -1 for none. */
    void setBand (int bandIndex);

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void rebuildAttachments();
    void updateQAvailability();

    juce::AudioProcessorValueTreeState& apvts;

    int currentBand = -1;

    juce::Label        titleLabel;
    juce::ToggleButton enableButton { "On" };
    juce::ComboBox     typeBox;
    ValueSlider        frequencySlider, gainSlider, qSlider;
    juce::Label        typeCaption, frequencyCaption, gainCaption, qCaption;

    using ButtonAttachment   = juce::AudioProcessorValueTreeState::ButtonAttachment;
    using ComboBoxAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    using SliderAttachment   = juce::AudioProcessorValueTreeState::SliderAttachment;

    std::unique_ptr<ButtonAttachment>   enableAttachment;
    std::unique_ptr<ComboBoxAttachment> typeAttachment;
    std::unique_ptr<SliderAttachment>   frequencyAttachment, gainAttachment, qAttachment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BandStrip)
};
