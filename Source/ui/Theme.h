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
/*
    Warm graphite and amber, on purpose.

    The plugin used to be the blue-grey every dark interface defaults to. It was
    not chosen so much as arrived at, and it made the thing look like every other
    dark plugin. This palette is a decision: brown-black panels, cream numbers, and
    an amber curve that is the brightest thing on the screen, the way the meter is
    the brightest thing on a piece of outboard.

    Two rules hold the rest together. Nothing is neutral grey - every dark tone
    carries the same trace of brown, so the window reads as one surface rather than
    a stack of panels. And saturation is spent on what moves: the curve, the two
    meter directions and an alerting tab are the only saturated things here, so
    colour anywhere means something is happening.
*/
inline const juce::Colour chrome      { 0xff17140f };   // header and strip backgrounds
inline const juce::Colour panel       { 0xff1e1a15 };   // the plot behind a curve
inline const juce::Colour control     { 0xff3a2f22 };   // slider track, selected tab
inline const juce::Colour label       { 0xff8a7c6a };   // captions and dim text
inline const juce::Colour value       { 0xffe8d9c0 };   // a number the user reads
inline const juce::Colour grid        { 0xff2c2620 };
inline const juce::Colour gridStrong  { 0xff3e362c };
inline const juce::Colour curve       { 0xffe0a34a };   // the summed EQ curve, the transfer curve
inline const juce::Colour band        { 0xffa8722f };   // one band's contribution, the knee
inline const juce::Colour spectrum    { 0xff9a8a76 };
inline const juce::Colour meter       { 0xffd2603f };   // gain being taken away
inline const juce::Colour boost       { 0xff9fb06a };   // gain being added
inline const juce::Colour unity       { 0xff55483a };
inline const juce::Colour tabAlert    { 0xff6b4a22 };

// A bar slider: the recessed groove it runs in, and the part of it that is filled.
// The fill has to carry against the strip behind it or the control does not read as
// a control - see drawLinearSlider below.
inline const juce::Colour barTrack    { 0xff100e0a };
inline const juce::Colour barFill     { 0xff7d5527 };

/*
    The chat's own surfaces. They sit a shade darker than the plugin's chrome
    rather than lighter, so the conversation reads as a well the panels sit on top
    of - and they live here rather than in ChatPanel.cpp because a palette split
    across two files drifts the first time one of them is edited.
*/
inline const juce::Colour chatBackground { 0xff120f0b };
inline const juce::Colour field          { 0xff241f18 };   // text entry, key field
inline const juce::Colour divider        { 0xff2a231a };
inline const juce::Colour chip           { 0xff2b241b };   // a move in the transcript
inline const juce::Colour chipText       { 0xffd6c7ae };
inline const juce::Colour body           { 0xffddd0bb };   // what the assistant said
inline const juce::Colour link           { 0xffd9a55e };
inline const juce::Colour error          { 0xffd2735f };   // the one red, and it is warm too

//--- Look and feel ------------------------------------------------------------
/*
    Everything the palette cannot reach by hand.

    Buttons, combo boxes, popup menus, scrollbars and text editors that nobody
    gave an explicit colour to fall back on LookAndFeel_V4's own scheme, which is
    the same cool blue-grey this palette exists to get away from - so the header
    buttons stayed blue while the panels behind them turned warm. One look and
    feel on the editor covers every child at once, and anything that does set its
    own colours still wins.
*/
class Look final : public juce::LookAndFeel_V4
{
public:
    Look()
        : juce::LookAndFeel_V4 ({ chrome,               // window background
                                  panel,                // widget background
                                  field,                // menu background
                                  gridStrong,           // outline
                                  value,                // default text
                                  control,              // default fill: a button face
                                  juce::Colour { 0xfff4e9d8 },   // highlighted text
                                  band,                 // highlighted fill: a selection
                                  value })              // menu text
    {
        // The few that the scheme has no slot for, and that are visible enough to
        // give the blue away on their own.
        setColour (juce::ScrollBar::thumbColourId, control);
        setColour (juce::Slider::thumbColourId, curve);
        setColour (juce::Slider::rotarySliderFillColourId, curve);
        setColour (juce::TextButton::textColourOffId, label);
        setColour (juce::TextEditor::highlightColourId, band.withAlpha (0.4f));
        setColour (juce::CaretComponent::caretColourId, curve);
    }

    /*
        A bar slider, drawn so that it looks like one.

        LookAndFeel_V4 draws a bar as a single filled rectangle from the left edge
        to the value, straight onto whatever is behind it, with no track and - with
        the text box outline set transparent to keep the number clean - no outline
        either. Against a strip background only a shade darker than the fill, that
        is a centred number on a dark rectangle: it reads as a text field, and the
        user finds out it is a slider by clicking it and watching the value jump.

        So: a recessed track that says how far the control goes, a fill that says
        where in that it sits, and an outline to bound it.

        A parameter whose range crosses zero fills from the centre outwards
        instead. A gain of 0 dB is the middle of its range, and a bar half full of
        amber says "half on" about a band that is doing nothing at all.
    */
    void drawLinearSlider (juce::Graphics& g, int x, int y, int width, int height,
                           float sliderPos, float minSliderPos, float maxSliderPos,
                           juce::Slider::SliderStyle style, juce::Slider& slider) override
    {
        if (! slider.isBar() || ! slider.isHorizontal())
        {
            juce::LookAndFeel_V4::drawLinearSlider (g, x, y, width, height, sliderPos,
                                                    minSliderPos, maxSliderPos, style, slider);
            return;
        }

        const juce::Rectangle<float> area ((float) x, (float) y, (float) width, (float) height);

        g.setColour (barTrack);
        g.fillRoundedRectangle (area, 2.0f);

        const auto bipolar = slider.getMinimum() < 0.0 && slider.getMaximum() > 0.0;
        const auto origin  = bipolar ? (float) x + (float) width
                                                     * (float) slider.valueToProportionOfLength (0.0)
                                     : (float) x;

        const auto left  = juce::jmin (origin, sliderPos);
        const auto right = juce::jmax (origin, sliderPos);

        // Never nothing: a control sitting exactly at its origin still has to look
        // like a control rather than an empty box.
        g.setColour (slider.findColour (juce::Slider::trackColourId));
        g.fillRoundedRectangle (area.withX (left).withWidth (juce::jmax (2.0f, right - left)), 2.0f);

        g.setColour (gridStrong);
        g.drawRoundedRectangle (area.reduced (0.5f), 2.0f, 1.0f);
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Look)
};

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
    slider.setColour (juce::Slider::trackColourId, barFill);

    /*
        A click does nothing; the value only moves when the pointer does. JUCE's
        default is the opposite - a bar snaps to wherever it was clicked - which
        means pointing at a number changes it, and combined with double-click to
        default every second quick click lands somewhere different again. Reading a
        setting should not be able to alter it.
    */
    slider.setSliderSnapsToMousePosition (false);
    slider.setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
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
    // Named for what it is rather than "value": theme::value is a colour in this
    // same namespace, and shadowing it warns nine times over in a Release build.
    if (auto* parameter = apvts.getRawParameterValue (id))
        return parameter->load();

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
