#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

/*
    The plugin's palette, and the two or three pieces of furniture that every
    panel builds out of it.

    Six files defined 0xff6e7787 under four different local names, and the two
    strips carried byte-identical copies of the caption styling, the slider
    styling and the column layout. One colour is easier to change in one place
    than in six, and a caption that looks the same on both tabs should be the same
    line of code.
*/

namespace aa::ui::theme
{

//--- Palette ------------------------------------------------------------------
inline const juce::Colour chrome      { 0xff14171c };   // header and strip backgrounds
inline const juce::Colour panel       { 0xff1b1e24 };   // the plot behind a curve
inline const juce::Colour control     { 0xff273040 };   // slider track, selected tab
inline const juce::Colour label       { 0xff6e7787 };   // captions and dim text
inline const juce::Colour value       { 0xff9fb3c8 };   // a number the user reads
inline const juce::Colour grid        { 0xff2b303a };
inline const juce::Colour gridStrong  { 0xff3a414e };
inline const juce::Colour curve       { 0xff7fd1ff };   // the summed EQ curve, the transfer curve
inline const juce::Colour band        { 0xff5a86a8 };   // one band's contribution, the knee
inline const juce::Colour spectrum    { 0xff8fa3b8 };
inline const juce::Colour meter       { 0xffe08a5a };   // gain being taken away
inline const juce::Colour boost       { 0xff7fd1a8 };   // gain being added
inline const juce::Colour unity       { 0xff4a5364 };
inline const juce::Colour tabAlert    { 0xff3f5d76 };

//--- Furniture ----------------------------------------------------------------
/** The small grey caption that sits above a control. */
inline void styleCaption (juce::Label& target, const juce::String& text)
{
    target.setText (text, juce::dontSendNotification);
    target.setColour (juce::Label::textColourId, label);
    target.setJustificationType (juce::Justification::centredLeft);
    target.setFont (juce::Font (juce::FontOptions (10.5f)));
}

/** A LinearBar slider, which is what every value in a strip is. */
inline void styleBarSlider (juce::Slider& slider)
{
    slider.setSliderStyle (juce::Slider::LinearBar);
    slider.setColour (juce::Slider::trackColourId, control);
    slider.setColour (juce::Slider::textBoxTextColourId, value);
    slider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
}

/** The strip title at the left-hand end. */
inline void styleTitle (juce::Label& target)
{
    target.setColour (juce::Label::textColourId, value);
    target.setFont (juce::Font (juce::FontOptions (12.0f)));
    target.setJustificationType (juce::Justification::centredLeft);
}

//--- Parameters ---------------------------------------------------------------
/** Reads a raw parameter value. An id that does not exist is a programming
    error, not a runtime condition, so it asserts rather than returning quietly.
*/
inline float readParameter (juce::AudioProcessorValueTreeState& apvts, const juce::String& id)
{
    if (auto* value = apvts.getRawParameterValue (id))
        return value->load();

    jassertfalse;
    return 0.0f;
}

/** Writes through the parameter object rather than the tree, so the host sees a
    normal parameter change and automation records it.
*/
inline void setParameter (juce::AudioProcessorValueTreeState& apvts,
                          const juce::String& id, float newValue)
{
    if (auto* parameter = apvts.getParameter (id))
        parameter->setValueNotifyingHost (parameter->convertTo0to1 (newValue));
}

inline void beginGesture (juce::AudioProcessorValueTreeState& apvts, const juce::String& id)
{
    if (auto* parameter = apvts.getParameter (id))
        parameter->beginChangeGesture();
}

inline void endGesture (juce::AudioProcessorValueTreeState& apvts, const juce::String& id)
{
    if (auto* parameter = apvts.getParameter (id))
        parameter->endChangeGesture();
}

} // namespace aa::ui::theme
