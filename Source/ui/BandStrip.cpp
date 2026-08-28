#include "BandStrip.h"

using namespace aa::ui;

//==============================================================================
BandStrip::BandStrip (juce::AudioProcessorValueTreeState& stateToUse)
    : apvts (stateToUse)
{
    theme::styleTitle (titleLabel);
    addAndMakeVisible (titleLabel);

    enableButton.setColour (juce::ToggleButton::textColourId, theme::label);
    enableButton.setColour (juce::ToggleButton::tickDisabledColourId, theme::label);
    addAndMakeVisible (enableButton);

    // Item ids must be index + 1: that is the mapping ComboBoxAttachment assumes.
    const auto typeNames = aa::params::bandTypeNames();

    for (int i = 0; i < typeNames.size(); ++i)
        typeBox.addItem (typeNames[i], i + 1);

    typeBox.setColour (juce::ComboBox::backgroundColourId, theme::control);
    typeBox.setColour (juce::ComboBox::textColourId, theme::value);
    typeBox.setColour (juce::ComboBox::outlineColourId, juce::Colours::transparentBlack);
    addAndMakeVisible (typeBox);

    // Fires for host automation and for the agent's writes too, because the
    // attachment sets the box with a notification.
    typeBox.onChange = [this] { updateQAvailability(); };

    for (auto* slider : { &frequencySlider, &gainSlider, &qSlider })
    {
        theme::styleBarSlider (*slider);
        addAndMakeVisible (*slider);
    }

    theme::styleCaption (typeCaption,      "Type");
    theme::styleCaption (frequencyCaption, "Frequency");
    theme::styleCaption (gainCaption,      "Gain");
    theme::styleCaption (qCaption,         "Q");

    for (auto* caption : { &typeCaption, &frequencyCaption, &gainCaption, &qCaption })
        addAndMakeVisible (*caption);

    setBand (-1);
}

//==============================================================================
void BandStrip::setBand (int bandIndex)
{
    currentBand = bandIndex;

    rebuildAttachments();

    const bool hasBand = currentBand >= 0;

    titleLabel.setText (hasBand ? "Band " + juce::String (currentBand + 1)
                                : "No band selected",
                        juce::dontSendNotification);

    enableButton   .setEnabled (hasBand);
    typeBox        .setEnabled (hasBand);
    frequencySlider.setEnabled (hasBand);
    gainSlider     .setEnabled (hasBand);

    updateQAvailability();

    repaint();
}

void BandStrip::updateQAvailability()
{
    // The matched shelf design has a fixed slope (it measures as Q = 0.715), so
    // a shelf's Q parameter does nothing. Leave the parameter in the tree — a
    // band switched back to a bell needs its Q — but stop the UI implying that
    // dragging it will be heard.
    const auto type = static_cast<aa::dsp::BandType> (juce::jmax (0, typeBox.getSelectedItemIndex()));

    const bool typeUsesQ = type != aa::dsp::BandType::lowShelf
                        && type != aa::dsp::BandType::highShelf;

    qSlider.setEnabled (currentBand >= 0 && typeUsesQ);
    qCaption.setText (typeUsesQ ? "Q" : "Q (fixed)", juce::dontSendNotification);
}

void BandStrip::rebuildAttachments()
{
    // Drop the old bindings before making new ones: an attachment writes to its
    // component on construction, and two live attachments on one component would
    // fight over it.
    enableAttachment   .reset();
    typeAttachment     .reset();
    frequencyAttachment.reset();
    gainAttachment     .reset();
    qAttachment        .reset();

    if (currentBand < 0)
        return;

    enableAttachment    = std::make_unique<ButtonAttachment>   (apvts, aa::params::bandId (currentBand, "enabled"), enableButton);
    typeAttachment      = std::make_unique<ComboBoxAttachment> (apvts, aa::params::bandId (currentBand, "type"),    typeBox);
    frequencyAttachment = std::make_unique<SliderAttachment>   (apvts, aa::params::bandId (currentBand, "freq"),    frequencySlider);
    gainAttachment      = std::make_unique<SliderAttachment>   (apvts, aa::params::bandId (currentBand, "gain"),    gainSlider);
    qAttachment         = std::make_unique<SliderAttachment>   (apvts, aa::params::bandId (currentBand, "q"),       qSlider);

    /*
        Gain alone gets a double-click default, and it gets one because 0 dB is a
        number the user can recognise: it takes this band out of the curve without
        taking the band away.

        Frequency and Q deliberately do not. The eight bands are allocation slots
        rather than a knob EQ's fixed bands - the layout's 30 Hz, 100, 250, 800 and
        so on exist so a freshly claimed slot starts somewhere sensible, and by the
        time the user is looking at a band it is wherever they or the agent put it.
        Resetting to a frequency they have never seen is not a reset, it is a jump.
        The reset that does mean something on a band is removing it, and
        double-clicking its node on the curve already does that.

        After the attachment, so the slider is already carrying the parameter's
        range when it is told what its default is.
    */
    gainSlider.followParameterDefault (apvts, aa::params::bandId (currentBand, "gain"));
}

//==============================================================================
void BandStrip::paint (juce::Graphics& g)
{
    g.fillAll (theme::chrome);
}

void BandStrip::resized()
{
    auto area = getLocalBounds().reduced (8, 6);

    auto captionRow = area.removeFromTop (13);
    auto controlRow = area;

    // Caption above, control below, in matching columns.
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

    layoutColumn (typeCaption,      typeBox,         110, 10);
    layoutColumn (frequencyCaption, frequencySlider, 130, 10);
    layoutColumn (gainCaption,      gainSlider,      110, 10);
    layoutColumn (qCaption,         qSlider,         100, 10);
}
