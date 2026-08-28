#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

//==============================================================================
/*
    A slider that goes back to its parameter's default when you double-click it.

    JUCE's LinearBar style lays an editable Label over the whole bar and opens it
    on a *single* click, which is where this plugin's type-a-number came from -
    and it means the first click of a double-click opens a text editor and the
    second one lands inside it. The two gestures cannot share the left button, so
    typing moves to the right-click menu and the double-click is free to reset.

    The default comes from the attached parameter rather than a number passed in
    here, so it cannot drift from the APVTS layout.
*/
class ValueSlider final : public juce::Slider
{
public:
    ValueSlider();

    /** Reads the parameter's default and wires it to the double-click. Call after
        the SliderAttachment exists, so the slider's range is already the
        parameter's range.
    */
    void followParameterDefault (juce::AudioProcessorValueTreeState&, const juce::String& parameterId);

private:
    void mouseDown (const juce::MouseEvent&) override;

    void beginTextEntry();
    juce::Label* findTextBox() const;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ValueSlider)
};
