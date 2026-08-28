#pragma once

#include <memory>
#include <juce_audio_processors/juce_audio_processors.h>

#include "Theme.h"
#include "../Parameters.h"
#include "ValueSlider.h"

//==============================================================================
/*
    Numeric controls for the dynamics processor, laid out to match BandStrip so
    the two tabs feel like one plugin rather than two.

    Unlike BandStrip these bindings never move - there is one dynamics processor,
    not eight interchangeable slots - so the attachments are built once and left
    alone.
*/
class CompressorStrip final : public juce::Component
{
public:
    explicit CompressorStrip (juce::AudioProcessorValueTreeState& stateToUse);

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    juce::AudioProcessorValueTreeState& apvts;

    juce::Label        titleLabel;
    juce::ComboBox     actsOnBox;
    juce::ToggleButton enableButton { "On" };

    ValueSlider  thresholdSlider, ratioSlider, attackSlider,
                 releaseSlider, kneeSlider, makeupSlider, rangeSlider, sidechainSlider;

    juce::Label actsOnCaption, thresholdCaption, ratioCaption, attackCaption,
                releaseCaption, kneeCaption, makeupCaption, rangeCaption, sidechainCaption;

    using ButtonAttachment   = juce::AudioProcessorValueTreeState::ButtonAttachment;
    using ComboBoxAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    using SliderAttachment   = juce::AudioProcessorValueTreeState::SliderAttachment;

    std::unique_ptr<ButtonAttachment>   enableAttachment;
    std::unique_ptr<ComboBoxAttachment> actsOnAttachment;
    std::unique_ptr<SliderAttachment>   thresholdAttachment, ratioAttachment, attackAttachment,
                                        releaseAttachment, kneeAttachment, makeupAttachment,
                                        rangeAttachment, sidechainAttachment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CompressorStrip)
};
