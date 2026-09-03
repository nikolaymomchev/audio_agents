#pragma once

#include <functional>
#include <juce_gui_basics/juce_gui_basics.h>

#include "Theme.h"
#include "ValueSlider.h"
#include "../ApvtsEqAccess.h"
#include "../agent/ChatAgent.h"

//==============================================================================
/*
    Provider, key, model, endpoint.

    Shown as an overlay child of the editor rather than a modal dialog window:
    plugin windows already live inside a host's own window management, and adding
    a native modal on top of that is a reliable way to find out which DAWs handle
    it badly.

    The API key is written straight to the key store, which keeps it in user
    app-data and out of the session. It is never put in the parameter tree, never
    logged, and the field masks it — see ApiKeyStore.h for why that matters.
*/
class SettingsPanel final : public juce::Component
{
public:
    SettingsPanel (aa::agent::ChatAgent&, aa::ApvtsEqAccess&);

    void paint (juce::Graphics&) override;
    void resized() override;

    /** Reads the agent's current settings onto the controls. */
    void refreshFromAgent();

    std::function<void()> onClose;

private:
    void providerChanged();
    void applyProviderAffordances();
    void commitTextFields();

    aa::agent::ChatAgent& agent;
    aa::ApvtsEqAccess&    eqAccess;

    juce::Label      titleLabel;
    juce::TextButton closeButton { "Done" };

    juce::Label    providerCaption, modelCaption, baseUrlCaption, keyCaption, descriptionCaption;
    juce::ComboBox providerBox;
    juce::TextEditor modelField, baseUrlField, keyField, descriptionField;

    juce::ToggleButton fastModeButton { "Fast mode (Anthropic only, premium rates)" };

    /** How much of the captured audio a measurement covers. Here rather than in
        the parameter tree because it is not a mix setting - automating how much
        the model listens to would be meaningless - but it still belongs to the
        session, so it is saved with the rest of the agent's half.
    */
    juce::Label  windowCaption;
    ValueSlider  windowSlider;

    juce::HyperlinkButton getKeyLink;
    juce::Label           hintLabel;

    /** Which provider the fields on screen were filled from.

        Committing has to be keyed to this rather than to whatever the agent's
        provider happens to be at the moment the commit runs. If the two drift —
        the combo changes before a pending edit is flushed — the key typed for one
        provider would be written into another's slot, and the next request would
        post that key to a different company's endpoint.
    */
    aa::agent::Provider fieldsLoadedFor = aa::agent::Provider::anthropic;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SettingsPanel)
};
