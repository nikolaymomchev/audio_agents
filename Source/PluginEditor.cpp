#include "PluginEditor.h"

namespace
{
    const juce::Colour chromeColour { 0xff14171c };
    const juce::Colour labelColour  { 0xff6e7787 };

    /** Width the chat takes from the curve when it is open. */
    constexpr int chatWidth    = 320;
    constexpr int minimumWidth = 720;
}

//==============================================================================
AudioAgentsEditor::AudioAgentsEditor (AudioAgentsProcessor& processorToUse)
    : juce::AudioProcessorEditor (&processorToUse),
      audioProcessor (processorToUse),
      curveDisplay (processorToUse.apvts, processorToUse, processorToUse.getAnalyser()),
      bandStrip (processorToUse.apvts),
      chatPanel (processorToUse.getAgent(), processorToUse.getEqAccess()),
      settingsPanel (processorToUse.getAgent())
{
    addAndMakeVisible (curveDisplay);
    addAndMakeVisible (bandStrip);
    addAndMakeVisible (chatPanel);

    // Added last so it draws over the chat, and hidden until asked for.
    addChildComponent (settingsPanel);

    chatPanel.onSettingsRequested = [this]
    {
        settingsPanel.refreshFromAgent();
        settingsPanel.setVisible (true);
        resized();
    };

    settingsPanel.onClose = [this]
    {
        settingsPanel.setVisible (false);
        chatPanel.refresh();
    };

    chatToggle.setClickingTogglesState (true);
    chatToggle.setToggleState (true, juce::dontSendNotification);
    chatToggle.onClick = [this] { setChatVisible (chatToggle.getToggleState()); };
    addAndMakeVisible (chatToggle);

    curveDisplay.onBandSelected = [this] (int band) { bandStrip.setBand (band); };
    bandStrip.setBand (curveDisplay.getSelectedBand());

    holdButton.onClick = [this]
    {
        audioProcessor.getEqAccess().holdComparisonState();
        refreshComparisonButtons();
    };
    addAndMakeVisible (holdButton);

    abButton.onClick = [this]
    {
        audioProcessor.getEqAccess().toggleComparison();
        refreshComparisonButtons();
    };
    addAndMakeVisible (abButton);

    audioProcessor.getAgent().addChangeListener (this);
    refreshComparisonButtons();

    bypassButton.setColour (juce::ToggleButton::textColourId, labelColour);
    bypassButton.setColour (juce::ToggleButton::tickDisabledColourId, labelColour);
    addAndMakeVisible (bypassButton);

    outputTrimSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    outputTrimSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 56, 20);
    outputTrimSlider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    addAndMakeVisible (outputTrimSlider);

    outputTrimLabel.setText ("Out", juce::dontSendNotification);
    outputTrimLabel.setColour (juce::Label::textColourId, labelColour);
    outputTrimLabel.setJustificationType (juce::Justification::centredRight);
    addAndMakeVisible (outputTrimLabel);

    bypassAttachment     = std::make_unique<ButtonAttachment> (audioProcessor.apvts,
                                                               aa::params::bypassId,
                                                               bypassButton);
    outputTrimAttachment = std::make_unique<SliderAttachment> (audioProcessor.apvts,
                                                               aa::params::outputTrimId,
                                                               outputTrimSlider);

    setResizable (true, true);
    setResizeLimits (720, 400, 2200, 1200);
    setSize (1240, 560);
}

AudioAgentsEditor::~AudioAgentsEditor()
{
    audioProcessor.getAgent().removeChangeListener (this);
}

//==============================================================================
void AudioAgentsEditor::changeListenerCallback (juce::ChangeBroadcaster*)
{
    refreshComparisonButtons();
}

void AudioAgentsEditor::refreshComparisonButtons()
{
    const auto& eqAccess = audioProcessor.getEqAccess();
    const auto  held     = eqAccess.hasComparisonState();

    abButton.setEnabled (held);

    /*
        The label says which side is playing rather than what the click does: on a
        hardware A/B you read the letter to know where you are, and "A" with nothing
        held would promise a comparison that does not exist.
    */
    abButton.setButtonText (! held ? "A/B"
                                   : (eqAccess.isShowingHeldState() ? "A" : "B"));
}

//==============================================================================
void AudioAgentsEditor::setChatVisible (bool shouldBeVisible)
{
    if (chatVisible == shouldBeVisible)
        return;

    chatVisible = shouldBeVisible;

    chatPanel.setVisible (chatVisible);

    if (! chatVisible)
        settingsPanel.setVisible (false);

    // Give the width back to the curve when the chat closes, and take it again
    // when it opens, rather than leaving a gap where the panel was.
    setSize (chatVisible ? getWidth() + chatWidth
                         : juce::jmax (minimumWidth, getWidth() - chatWidth),
             getHeight());

    resized();
}

//==============================================================================
void AudioAgentsEditor::paint (juce::Graphics& g)
{
    g.fillAll (chromeColour);
}

void AudioAgentsEditor::resized()
{
    auto area = getLocalBounds();
    auto top  = area.removeFromTop (32);

    bypassButton    .setBounds (top.removeFromRight (86).reduced (6, 5));
    outputTrimSlider.setBounds (top.removeFromRight (170).reduced (2, 5));
    outputTrimLabel .setBounds (top.removeFromRight (34).reduced (0, 5));
    chatToggle      .setBounds (top.removeFromRight (70).reduced (6, 5));
    abButton        .setBounds (top.removeFromRight (52).reduced (6, 5));
    holdButton      .setBounds (top.removeFromRight (58).reduced (6, 5));

    if (chatVisible)
    {
        auto chatArea = area.removeFromRight (chatWidth);
        chatPanel.setBounds (chatArea);

        // The settings overlay sits on the chat rather than over the curve, so the
        // curve stays visible while a provider is being set up.
        settingsPanel.setBounds (chatArea.reduced (4));
    }

    bandStrip   .setBounds (area.removeFromBottom (58));
    curveDisplay.setBounds (area);
}
