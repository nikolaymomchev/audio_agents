#pragma once

#include <functional>
#include <memory>
#include <juce_gui_basics/juce_gui_basics.h>

#include "Theme.h"
#include "../ApvtsEqAccess.h"
#include "../agent/ChatAgent.h"

//==============================================================================
/*
    The conversation: transcript, an input box, and enough status to tell whether
    the thing is working.

    The panel owns no state of its own. Everything on screen is read from the
    ChatAgent, which lives in the processor — so closing the window mid-turn loses
    nothing, and reopening it redraws whatever happened while it was shut.
*/
class ChatPanel final : public juce::Component,
                        private juce::ChangeListener,
                        private juce::Timer
{
public:
    ChatPanel (aa::agent::ChatAgent&, aa::ApvtsEqAccess&);
    ~ChatPanel() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    /** Raised when the user asks for the settings panel. The editor owns that, so
        the panel only has to say that it was asked for.
    */
    std::function<void()> onSettingsRequested;

    /** Raised when the user clicks a chip in the transcript: they want to look at
        the module that move touched. The editor owns the tabs, so the panel only
        says which one was asked for.
    */
    std::function<void (bool wantsDynamics)> onModuleRequested;

    /** Pulls everything back off the agent. Called on any agent change, and by the
        editor after settings are closed.
    */
    void refresh();

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;

    void sendCurrentInput();
    juce::String renderUsage() const;
    void refreshHearingLine();

    aa::agent::ChatAgent& agent;
    aa::ApvtsEqAccess&    eqAccess;

    juce::Label      titleLabel;
    juce::TextButton settingsButton { "Settings" };
    juce::TextButton undoButton     { "Undo move" };
    juce::TextButton clearButton    { "Clear" };

    /** The transcript is a laid-out view rather than a text box, because a chip
        carries a working revert button and a TextEditor cannot host one.
    */
    juce::Viewport                        transcriptViewport;
    std::unique_ptr<class TranscriptContent> transcriptContent;

    juce::TextEditor inputBox;
    juce::TextButton sendButton { "Send" };

    juce::Label statusLabel;
    juce::Label usageLabel;

    /** What the agent can currently hear, in one line. Without it the user is
        typing into a box with no way of knowing whether the plugin is looking at
        their chorus, at four seconds of silence, or at nothing at all.
    */
    juce::Label hearingLabel;

    /** The last description measured. Kept so a stopped transport costs nothing:
        the audio cannot change, only its age.
    */
    aa::agent::AnalysisSnapshot lastHeard;

    /** Drives the "Thinking…" animation, which is the only sign a non-streaming
        turn is still alive.
    */
    int spinnerFrame = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ChatPanel)
};
