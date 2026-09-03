#include "PluginEditor.h"

using namespace aa::ui;

namespace
{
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
      compressorDisplay (processorToUse.apvts, processorToUse.getCompressor()),
      compressorStrip (processorToUse.apvts),
      chatPanel (processorToUse.getAgent(), processorToUse.getEqAccess()),
      settingsPanel (processorToUse.getAgent(), processorToUse.getEqAccess())
{
    addAndMakeVisible (curveDisplay);
    addAndMakeVisible (bandStrip);

    // Added but hidden: the compressor tab is not the one that opens.
    addChildComponent (compressorDisplay);
    addChildComponent (compressorStrip);

    addAndMakeVisible (chatPanel);

    for (auto* tab : { &eqTab, &compTab })
    {
        tab->setColour (juce::TextButton::buttonColourId, theme::chrome);
        tab->setColour (juce::TextButton::buttonOnColourId, theme::control);
        tab->setColour (juce::TextButton::textColourOffId, theme::label);
        tab->setClickingTogglesState (true);
        tab->setRadioGroupId (1);
        addAndMakeVisible (*tab);
    }

    eqTab  .onClick = [this] { setModule (Module::eq); };
    compTab.onClick = [this] { setModule (Module::compressor); };

    // One look and feel for the window, so a button nobody coloured by hand is
    // warm rather than JUCE.s default blue-grey.
    setLookAndFeel (&look);

    // Added last so it draws over the chat, and hidden until asked for.
    addChildComponent (settingsPanel);

    chatPanel.onSettingsRequested = [this]
    {
        settingsPanel.refreshFromAgent();
        settingsPanel.setVisible (true);
        resized();
    };

    // Clicking a chip is the user asking to see the move it describes.
    chatPanel.onModuleRequested = [this] (bool wantsDynamics)
    {
        setModule (wantsDynamics ? Module::compressor : Module::eq);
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

    // The baseline the tab indicators work from: everything a reopened session
    // came back with counts as already seen.
    lastSeenTurnCount = static_cast<int> (audioProcessor.getAgent().getTranscript().size());

    setModule (Module::eq);

    bypassButton.setColour (juce::ToggleButton::textColourId, theme::label);
    bypassButton.setColour (juce::ToggleButton::tickDisabledColourId, theme::label);
    addAndMakeVisible (bypassButton);

    outputTrimSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    outputTrimSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 56, 20);
    outputTrimSlider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    addAndMakeVisible (outputTrimSlider);

    outputTrimLabel.setText ("Out", juce::dontSendNotification);
    outputTrimLabel.setColour (juce::Label::textColourId, theme::label);
    outputTrimLabel.setJustificationType (juce::Justification::centredRight);
    addAndMakeVisible (outputTrimLabel);

    bypassAttachment     = std::make_unique<ButtonAttachment> (audioProcessor.apvts,
                                                               aa::params::bypassId,
                                                               bypassButton);
    outputTrimAttachment = std::make_unique<SliderAttachment> (audioProcessor.apvts,
                                                               aa::params::outputTrimId,
                                                               outputTrimSlider);

    outputTrimSlider.followParameterDefault (audioProcessor.apvts, aa::params::outputTrimId);

    setResizable (true, true);
    setResizeLimits (720, 400, 2200, 1200);
    setSize (1240, 560);
}

AudioAgentsEditor::~AudioAgentsEditor()
{
    audioProcessor.getAgent().removeChangeListener (this);

    // Before the look and feel goes: children read it while they are torn down.
    setLookAndFeel (nullptr);
}

//==============================================================================
void AudioAgentsEditor::changeListenerCallback (juce::ChangeBroadcaster*)
{
    refreshComparisonButtons();
    noticeModuleActivity();
}

//==============================================================================
void AudioAgentsEditor::setModule (Module module)
{
    currentModule = module;

    // Looking at a module is what clears its alert - it has been seen.
    (currentModule == Module::eq ? eqAlert : compAlert) = false;

    const auto showingEq = currentModule == Module::eq;

    curveDisplay     .setVisible (showingEq);
    bandStrip        .setVisible (showingEq);
    compressorDisplay.setVisible (! showingEq);
    compressorStrip  .setVisible (! showingEq);

    eqTab  .setToggleState (showingEq,   juce::dontSendNotification);
    compTab.setToggleState (! showingEq, juce::dontSendNotification);

    refreshTabs();
    resized();
}

void AudioAgentsEditor::refreshTabs()
{
    /*
        An alerting tab is the brightest thing in the header, so its label has to
        be bright too - the unselected text colour is a dim grey chosen against
        the chrome, and on the alert background it reads at about 1.5:1. The word
        was hardest to read at exactly the moment it wanted reading.
    */
    const auto styleTab = [] (juce::TextButton& tab, bool alert)
    {
        tab.setColour (juce::TextButton::buttonColourId,
                       alert ? theme::tabAlert : theme::chrome);
        tab.setColour (juce::TextButton::textColourOffId,
                       alert ? juce::Colours::white.withAlpha (0.92f) : theme::label);
    };

    styleTab (eqTab,   eqAlert);
    styleTab (compTab, compAlert);
}

void AudioAgentsEditor::noticeModuleActivity()
{
    /*
        Which module moved is read off the transcript rather than inferred by
        diffing the parameter tree. The tool_use block already carries the tool
        name, and a diff cannot tell the agent apart from anything else that
        moved a parameter - host automation on the hidden module, or a hand edit
        made while the model was thinking, would both light the wrong tab.

        Only the module that is off screen can raise an alert. The one on screen
        has already shown the user what happened - the curve moved under their
        eyes - and lighting its own tab would be noise.
    */
    const auto& transcript = audioProcessor.getAgent().getTranscript();
    const auto  turnCount  = static_cast<int> (transcript.size());

    for (int index = lastSeenTurnCount; index < turnCount; ++index)
    {
        const auto& turn = transcript[static_cast<size_t> (index)];

        if (turn.role != aa::agent::Role::assistant)
            continue;

        for (const auto& block : turn.content)
        {
            if (block.type != aa::agent::ContentBlock::Type::toolUse)
                continue;

            if (block.toolName == "adjust_eq" && currentModule != Module::eq)
                eqAlert = true;

            if (block.toolName == "adjust_dynamics" && currentModule != Module::compressor)
                compAlert = true;
        }
    }

    // A cleared transcript is shorter than what we last saw, and starts again.
    lastSeenTurnCount = turnCount;

    refreshTabs();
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
    g.fillAll (theme::chrome);
}

void AudioAgentsEditor::resized()
{
    auto area = getLocalBounds();
    auto top  = area.removeFromTop (32);

    // Tabs on the left, where the panel they switch begins.
    eqTab  .setBounds (top.removeFromLeft (56).reduced (4, 4));
    compTab.setBounds (top.removeFromLeft (96).reduced (4, 4));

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

    // Both modules get the same rectangle, so switching tabs does not move
    // anything except what is drawn in it.
    const auto strip = area.removeFromBottom (58);

    bandStrip      .setBounds (strip);
    compressorStrip.setBounds (strip);

    curveDisplay     .setBounds (area);
    compressorDisplay.setBounds (area);
}
