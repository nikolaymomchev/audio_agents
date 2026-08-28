#include "CompressorStrip.h"

using namespace aa::ui;

//==============================================================================
CompressorStrip::CompressorStrip (juce::AudioProcessorValueTreeState& stateToUse)
    : apvts (stateToUse)
{
    titleLabel.setText ("Dynamics", juce::dontSendNotification);
    theme::styleTitle (titleLabel);
    addAndMakeVisible (titleLabel);

    enableButton.setColour (juce::ToggleButton::textColourId, theme::label);
    enableButton.setColour (juce::ToggleButton::tickDisabledColourId, theme::label);
    addAndMakeVisible (enableButton);

    // Item ids must be index + 1: that is the mapping ComboBoxAttachment assumes.
    const auto targetNames = aa::params::dynamicsTargetNames();

    for (int i = 0; i < targetNames.size(); ++i)
        actsOnBox.addItem (targetNames[i], i + 1);

    actsOnBox.setColour (juce::ComboBox::backgroundColourId, theme::control);
    actsOnBox.setColour (juce::ComboBox::textColourId, theme::value);
    actsOnBox.setColour (juce::ComboBox::outlineColourId, juce::Colours::transparentBlack);
    addAndMakeVisible (actsOnBox);

    for (auto* slider : { &thresholdSlider, &ratioSlider, &attackSlider, &releaseSlider,
                          &kneeSlider, &makeupSlider, &rangeSlider, &sidechainSlider })
    {
        theme::styleBarSlider (*slider);
        addAndMakeVisible (*slider);
    }

    theme::styleCaption (actsOnCaption,    "Acts on");
    theme::styleCaption (thresholdCaption, "Threshold");
    theme::styleCaption (ratioCaption,     "Ratio");
    theme::styleCaption (attackCaption,    "Attack");
    theme::styleCaption (releaseCaption,   "Release");
    theme::styleCaption (kneeCaption,      "Knee");
    theme::styleCaption (makeupCaption,    "Makeup");
    theme::styleCaption (rangeCaption,     "Range");
    theme::styleCaption (sidechainCaption, "Sidechain HP");

    for (auto* caption : { &actsOnCaption, &thresholdCaption, &ratioCaption, &attackCaption,
                           &releaseCaption, &kneeCaption, &makeupCaption, &rangeCaption,
                           &sidechainCaption })
        addAndMakeVisible (*caption);

    enableAttachment    = std::make_unique<ButtonAttachment> (apvts, aa::params::compEnabledId,     enableButton);
    thresholdAttachment = std::make_unique<SliderAttachment> (apvts, aa::params::compThresholdId,   thresholdSlider);
    ratioAttachment     = std::make_unique<SliderAttachment> (apvts, aa::params::compRatioId,       ratioSlider);
    attackAttachment    = std::make_unique<SliderAttachment> (apvts, aa::params::compAttackId,      attackSlider);
    releaseAttachment   = std::make_unique<SliderAttachment> (apvts, aa::params::compReleaseId,     releaseSlider);
    kneeAttachment      = std::make_unique<SliderAttachment> (apvts, aa::params::compKneeId,        kneeSlider);
    makeupAttachment    = std::make_unique<SliderAttachment> (apvts, aa::params::compMakeupId,      makeupSlider);
    rangeAttachment     = std::make_unique<SliderAttachment> (apvts, aa::params::compRangeId,       rangeSlider);
    sidechainAttachment = std::make_unique<SliderAttachment> (apvts, aa::params::compSidechainHpId, sidechainSlider);
    actsOnAttachment    = std::make_unique<ComboBoxAttachment> (apvts, aa::params::compActsOnId,    actsOnBox);

    // After the attachments, so each slider is already carrying its parameter's
    // range when it is told what its default is.
    thresholdSlider.followParameterDefault (apvts, aa::params::compThresholdId);
    ratioSlider    .followParameterDefault (apvts, aa::params::compRatioId);
    attackSlider   .followParameterDefault (apvts, aa::params::compAttackId);
    releaseSlider  .followParameterDefault (apvts, aa::params::compReleaseId);
    kneeSlider     .followParameterDefault (apvts, aa::params::compKneeId);
    makeupSlider   .followParameterDefault (apvts, aa::params::compMakeupId);
    rangeSlider    .followParameterDefault (apvts, aa::params::compRangeId);
    sidechainSlider.followParameterDefault (apvts, aa::params::compSidechainHpId);
}

//==============================================================================
void CompressorStrip::paint (juce::Graphics& g)
{
    g.fillAll (theme::chrome);
}

void CompressorStrip::resized()
{
    auto area = getLocalBounds().reduced (8, 6);

    auto captionRow = area.removeFromTop (13);
    auto controlRow = area;

    /*
        Threshold and ratio get the widest columns because they are the two the
        user reaches for, and the two the agent talks about. The sidechain
        high-pass is last because it is the one nobody touches most days.

        The widths are preferences rather than demands. Laid out as fixed pixels
        they add up to more than the strip gets on a narrowed window, and
        removeFromLeft on an exhausted rectangle returns nothing - so the last
        controls were being laid out at zero width, with no scroll and no sign
        anything was missing. A parameter the agent can set has to stay on screen
        for the user to see and undo, so everything shrinks together instead.
    */
    struct Column { juce::Label& caption; juce::Component& control; int width; };

    const Column columns[] =
    {
        { actsOnCaption,    actsOnBox,        76 },
        { thresholdCaption, thresholdSlider, 116 },
        { ratioCaption,     ratioSlider,     100 },
        { attackCaption,    attackSlider,     96 },
        { releaseCaption,   releaseSlider,    96 },
        { kneeCaption,      kneeSlider,       84 },
        { makeupCaption,    makeupSlider,     92 },
        { rangeCaption,     rangeSlider,      84 },
        { sidechainCaption, sidechainSlider, 104 }
    };

    constexpr int titleWidth = 86;
    constexpr int titleGap   = 10;
    constexpr int gap        = 8;

    const auto numColumns = static_cast<int> (std::size (columns));

    int preferred = 0;

    for (const auto& column : columns)
        preferred += column.width;

    const auto fixed     = titleWidth + titleGap + gap * (numColumns - 1);
    const auto available = juce::jmax (1, controlRow.getWidth() - fixed);
    const auto scale     = juce::jmin (1.0, static_cast<double> (available) / preferred);

    titleLabel  .setBounds (captionRow.removeFromLeft (titleWidth));
    enableButton.setBounds (controlRow.removeFromLeft (titleWidth));

    captionRow.removeFromLeft (titleGap);
    controlRow.removeFromLeft (titleGap);

    for (int index = 0; index < numColumns; ++index)
    {
        const auto& column = columns[index];
        const auto  width  = juce::jmax (28, juce::roundToInt (column.width * scale));

        column.caption.setBounds (captionRow.removeFromLeft (width));
        column.control.setBounds (controlRow.removeFromLeft (width).reduced (0, 1));

        if (index + 1 < numColumns)
        {
            captionRow.removeFromLeft (gap);
            controlRow.removeFromLeft (gap);
        }
    }
}
