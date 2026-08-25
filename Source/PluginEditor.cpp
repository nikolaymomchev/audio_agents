#include "PluginEditor.h"

namespace
{
    const juce::Colour chromeColour { 0xff14171c };
    const juce::Colour labelColour  { 0xff6e7787 };

    /** The tab of the module that is showing, and of one that has been touched
        while it was not.
    */
    const juce::Colour tabColour      { 0xff273040 };
    const juce::Colour tabAlertColour { 0xff3f5d76 };

    /** Width the chat takes from the curve when it is open. */
    constexpr int chatWidth    = 320;
    constexpr int minimumWidth = 720;

    bool sameDynamics (const aa::agent::DynamicsState& a, const aa::agent::DynamicsState& b)
    {
        return a.enabled == b.enabled
            && juce::approximatelyEqual (a.thresholdDb,   b.thresholdDb)
            && juce::approximatelyEqual (a.ratio,         b.ratio)
            && juce::approximatelyEqual (a.attackMs,      b.attackMs)
            && juce::approximatelyEqual (a.releaseMs,     b.releaseMs)
            && juce::approximatelyEqual (a.kneeDb,        b.kneeDb)
            && juce::approximatelyEqual (a.makeupDb,      b.makeupDb)
            && juce::approximatelyEqual (a.sidechainHpHz, b.sidechainHpHz);
    }

    bool sameBands (const aa::agent::BandStates& a, const aa::agent::BandStates& b)
    {
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i].enabled != b[i].enabled
                || a[i].type != b[i].type
                || ! juce::approximatelyEqual (a[i].frequencyHz, b[i].frequencyHz)
                || ! juce::approximatelyEqual (a[i].gainDb,      b[i].gainDb)
                || ! juce::approximatelyEqual (a[i].q,           b[i].q))
                return false;

        return true;
    }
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
      settingsPanel (processorToUse.getAgent())
{
    addAndMakeVisible (curveDisplay);
    addAndMakeVisible (bandStrip);

    // Added but hidden: the compressor tab is not the one that opens.
    addChildComponent (compressorDisplay);
    addChildComponent (compressorStrip);

    addAndMakeVisible (chatPanel);

    for (auto* tab : { &eqTab, &compTab })
    {
        tab->setColour (juce::TextButton::buttonColourId, chromeColour);
        tab->setColour (juce::TextButton::buttonOnColourId, tabColour);
        tab->setColour (juce::TextButton::textColourOffId, labelColour);
        tab->setClickingTogglesState (true);
        tab->setRadioGroupId (1);
        addAndMakeVisible (*tab);
    }

    eqTab  .onClick = [this] { setModule (Module::eq); };
    compTab.onClick = [this] { setModule (Module::compressor); };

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

    // The baseline the tab indicators compare against: whatever the session was
    // reopened with counts as already seen.
    lastSeenBands    = audioProcessor.getEqAccess().readBands();
    lastSeenDynamics = audioProcessor.getEqAccess().readDynamics();

    setModule (Module::eq);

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
    eqTab  .setColour (juce::TextButton::buttonColourId,
                       eqAlert ? tabAlertColour : chromeColour);
    compTab.setColour (juce::TextButton::buttonColourId,
                       compAlert ? tabAlertColour : chromeColour);
}

void AudioAgentsEditor::noticeModuleActivity()
{
    const auto& eqAccess = audioProcessor.getEqAccess();

    const auto bands    = eqAccess.readBands();
    const auto dynamics = eqAccess.readDynamics();

    /*
        Only the module that is off screen can raise an alert. The one on screen
        has already shown the user what happened - the curve moved under their
        eyes - and lighting its own tab would be noise.
    */
    if (! sameBands (bands, lastSeenBands) && currentModule != Module::eq)
        eqAlert = true;

    if (! sameDynamics (dynamics, lastSeenDynamics) && currentModule != Module::compressor)
        compAlert = true;

    lastSeenBands    = bands;
    lastSeenDynamics = dynamics;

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
    g.fillAll (chromeColour);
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
