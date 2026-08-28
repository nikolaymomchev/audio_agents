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
        And the double-click defaults, here rather than in the constructor: this
        strip re-points at whichever band is selected, and the bands do not share
        a default frequency - band 1 goes home to 30 Hz and band 8 to 18 kHz. Set
        once at construction they would all have reset to band 1's.

        After the attachments, so each slider is already carrying its parameter's
        range when it is told what its default is.
    */
    frequencySlider.followParameterDefault (apvts, aa::params::bandId (currentBand, "freq"));
    gainSlider     .followParameterDefault (apvts, aa::params::bandId (currentBand, "gain"));
    qSlider        .followParameterDefault (apvts, aa::params::bandId (currentBand, "q"));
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
