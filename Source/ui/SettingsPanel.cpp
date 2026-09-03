#include "SettingsPanel.h"

using namespace aa::ui;

using namespace aa::agent;

namespace
{
    void styleCaption (juce::Label& label, const juce::String& text)
    {
        label.setText (text, juce::dontSendNotification);
        label.setColour (juce::Label::textColourId, theme::label);
        label.setJustificationType (juce::Justification::centredLeft);
    }

    void styleField (juce::TextEditor& field)
    {
        field.setColour (juce::TextEditor::backgroundColourId, theme::field);
        field.setColour (juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    }
}

//==============================================================================
SettingsPanel::SettingsPanel (ChatAgent& agentToUse, aa::ApvtsEqAccess& eqAccessToUse)
    : agent (agentToUse),
      eqAccess (eqAccessToUse)
{
    titleLabel.setText ("Settings", juce::dontSendNotification);
    titleLabel.setColour (juce::Label::textColourId, theme::label);
    addAndMakeVisible (titleLabel);

    closeButton.onClick = [this]
    {
        commitTextFields();

        if (onClose != nullptr)
            onClose();
    };
    addAndMakeVisible (closeButton);

    styleCaption (providerCaption,    "Provider");
    styleCaption (modelCaption,       "Model");
    styleCaption (baseUrlCaption,     "Endpoint");
    styleCaption (keyCaption,         "API key");
    styleCaption (descriptionCaption, "What's on this track?");

    addAndMakeVisible (providerCaption);
    addAndMakeVisible (modelCaption);
    addAndMakeVisible (baseUrlCaption);
    addAndMakeVisible (keyCaption);
    addAndMakeVisible (descriptionCaption);

    int itemId = 1;

    for (const auto& info : allProviders())
        providerBox.addItem (info.displayName, itemId++);

    providerBox.onChange = [this] { providerChanged(); };
    addAndMakeVisible (providerBox);

    styleField (modelField);
    styleField (baseUrlField);
    styleField (keyField);
    styleField (descriptionField);

    // Committed on focus loss as well as on Done, so a typed key is not silently
    // discarded by clicking somewhere else first.
    modelField  .onFocusLost = [this] { commitTextFields(); };
    baseUrlField.onFocusLost = [this] { commitTextFields(); };
    keyField    .onFocusLost = [this] { commitTextFields(); };
    descriptionField.onFocusLost = [this] { commitTextFields(); };

    keyField.setPasswordCharacter ((juce::juce_wchar) 0x2022);

    descriptionField.setMultiLine (true);
    descriptionField.setReturnKeyStartsNewLine (true);
    descriptionField.setTextToShowWhenEmpty ("e.g. close-mic'd male vocal, slightly boxy",
                                             theme::label);

    addAndMakeVisible (modelField);
    addAndMakeVisible (baseUrlField);
    addAndMakeVisible (keyField);
    addAndMakeVisible (descriptionField);

    fastModeButton.setColour (juce::ToggleButton::textColourId, theme::label);
    fastModeButton.setColour (juce::ToggleButton::tickDisabledColourId, theme::label);
    fastModeButton.onClick = [this] { agent.setFastMode (fastModeButton.getToggleState()); };
    addAndMakeVisible (fastModeButton);

    theme::styleCaption (windowCaption, "Listens to");
    addAndMakeVisible (windowCaption);

    theme::styleBarSlider (windowSlider);
    windowSlider.setRange (1.0, aa::dsp::CaptureBuffer::maximumSeconds, 1.0);
    windowSlider.setDoubleClickReturnValue (true, aa::dsp::CaptureBuffer::defaultSeconds);
    windowSlider.setTextValueSuffix (" s");
    windowSlider.onValueChange = [this] { eqAccess.setAnalysisSeconds (windowSlider.getValue()); };
    addAndMakeVisible (windowSlider);

    getKeyLink.setColour (juce::HyperlinkButton::textColourId, theme::link);
    getKeyLink.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (getKeyLink);

    hintLabel.setColour (juce::Label::textColourId, theme::label);
    hintLabel.setJustificationType (juce::Justification::topLeft);
    addAndMakeVisible (hintLabel);

    refreshFromAgent();
}

//==============================================================================
void SettingsPanel::refreshFromAgent()
{
    // Without dontSendNotification this would write the slider back through to the
    // measurement every time the panel opens, which is harmless until the value
    // came from a reloaded session and the slider has not been told about it yet.
    windowSlider.setValue (eqAccess.getAnalysisSeconds(), juce::dontSendNotification);

    const auto provider = agent.getProvider();

    int index = 0;

    for (const auto& info : allProviders())
    {
        ++index;

        if (info.provider == provider)
            providerBox.setSelectedId (index, juce::dontSendNotification);
    }

    modelField      .setText (agent.getModel(), false);
    baseUrlField    .setText (agent.getBaseUrl(), false);
    keyField        .setText (agent.keys().get (provider), false);
    descriptionField.setText (agent.getTrackDescription(), false);

    fastModeButton.setToggleState (agent.getFastMode(), juce::dontSendNotification);

    fieldsLoadedFor = provider;

    applyProviderAffordances();
}

void SettingsPanel::providerChanged()
{
    const auto selected = providerBox.getSelectedId();

    if (selected < 1 || selected > (int) allProviders().size())
        return;

    // Flush whatever is on screen against the provider it belongs to, before the
    // switch moves the target.
    commitTextFields();

    agent.setProvider (allProviders()[(size_t) (selected - 1)].provider);

    // setProvider resets model and endpoint to that provider's defaults, so the
    // fields have to be re-read rather than left showing the old provider's.
    refreshFromAgent();
}

void SettingsPanel::applyProviderAffordances()
{
    const auto  provider = agent.getProvider();
    const auto& info     = providerInfo (provider);

    const auto url = aa::agent::ApiKeyStore::consoleUrl (provider);

    getKeyLink.setVisible (url.isNotEmpty());

    if (url.isNotEmpty())
    {
        getKeyLink.setButtonText ("Get a key");
        getKeyLink.setURL (juce::URL (url));
    }

    // Fast mode is Anthropic's; showing it as available elsewhere would promise
    // something the request never sends.
    fastModeButton.setEnabled (info.supportsAnthropicExtras);

    keyField.setEnabled (info.requiresKey || provider == aa::agent::Provider::custom);

    if (! info.requiresKey)
        keyField.setTextToShowWhenEmpty ("not needed", theme::label);
    else
        keyField.setTextToShowWhenEmpty (juce::String (info.keyPrefix) + "...", theme::label);

    baseUrlField.setTextToShowWhenEmpty (info.defaultBaseUrl, theme::label);

    hintLabel.setText (provider == aa::agent::Provider::custom
                           ? "Any OpenAI-compatible endpoint: OpenRouter, Groq, LM Studio, vLLM. "
                             "Paste the full chat-completions URL."
                           : "Leave the endpoint blank to use the default. Keys are stored on this "
                             "machine only and never saved into the project.",
                       juce::dontSendNotification);
}

void SettingsPanel::commitTextFields()
{
    /*
        The key is written against the provider the fields were loaded for, never
        against whatever the agent's provider is right now. Those can differ for a
        moment while the combo box is changing, and getting it wrong would file an
        Anthropic key under DeepSeek — after which the next request would send that
        key to DeepSeek's servers. Track description is agent-wide, so it is safe
        either way; model and endpoint belong to the provider, so they go with it.
    */
    agent.setTrackDescription (descriptionField.getText());

    if (fieldsLoadedFor != agent.getProvider())
        return;

    agent.setModel (modelField.getText().trim());
    agent.setBaseUrl (baseUrlField.getText());
    agent.keys().set (fieldsLoadedFor, keyField.getText());
}

//==============================================================================
void SettingsPanel::paint (juce::Graphics& g)
{
    g.fillAll (theme::chrome);

    g.setColour (theme::divider);
    g.drawRect (getLocalBounds(), 1);
}

void SettingsPanel::resized()
{
    auto area = getLocalBounds().reduced (10);

    auto header = area.removeFromTop (24);
    titleLabel .setBounds (header.removeFromLeft (80));
    closeButton.setBounds (header.removeFromRight (64));

    area.removeFromTop (8);

    const auto row = [&area] (int height, int captionWidth, juce::Component& caption, juce::Component& field)
    {
        auto line = area.removeFromTop (height);
        caption.setBounds (line.removeFromLeft (captionWidth));
        field  .setBounds (line);
        area.removeFromTop (6);
    };

    row (24, 76, providerCaption, providerBox);
    row (24, 76, modelCaption,    modelField);
    row (24, 76, baseUrlCaption,  baseUrlField);
    row (24, 76, keyCaption,      keyField);

    getKeyLink.setBounds (area.removeFromTop (18).withTrimmedLeft (76));
    area.removeFromTop (4);

    fastModeButton.setBounds (area.removeFromTop (22).withTrimmedLeft (76));
    area.removeFromTop (8);

    row (24, 76, windowCaption, windowSlider);

    descriptionCaption.setBounds (area.removeFromTop (18));
    descriptionField  .setBounds (area.removeFromTop (56));
    area.removeFromTop (8);

    hintLabel.setBounds (area.removeFromTop (40));
}
