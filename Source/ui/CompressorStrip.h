#pragma once

#include <memory>
#include <juce_audio_processors/juce_audio_processors.h>

#include "../Parameters.h"

//==============================================================================
/*
    Numeric controls for the compressor, laid out to match BandStrip so the two
    tabs feel like one plugin rather than two.

    Unlike BandStrip these bindings never move - there is one compressor, not
    eight interchangeable slots - so the attachments are built once and left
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
    juce::ToggleButton enableButton { "On" };

    juce::Slider thresholdSlider, ratioSlider, attackSlider,
                 releaseSlider, kneeSlider, makeupSlider, sidechainSlider;

    juce::Label thresholdCaption, ratioCaption, attackCaption,
                releaseCaption, kneeCaption, makeupCaption, sidechainCaption;

    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;
    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;

    std::unique_ptr<ButtonAttachment> enableAttachment;
    std::unique_ptr<SliderAttachment> thresholdAttachment, ratioAttachment, attackAttachment,
                                      releaseAttachment, kneeAttachment, makeupAttachment,
                                      sidechainAttachment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CompressorStrip)
};
