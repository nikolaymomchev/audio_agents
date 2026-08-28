#pragma once

#include <memory>
#include <juce_audio_processors/juce_audio_processors.h>

#include "PluginProcessor.h"
#include "ui/BandStrip.h"
#include "ui/ChatPanel.h"
#include "ui/CompressorDisplay.h"
#include "ui/CompressorStrip.h"
#include "ui/CurveDisplay.h"
#include "ui/SettingsPanel.h"
#include "ui/Theme.h"
#include "ui/ValueSlider.h"

//==============================================================================
class AudioAgentsEditor final : public juce::AudioProcessorEditor,
                                private juce::ChangeListener
{
public:
    explicit AudioAgentsEditor (AudioAgentsProcessor&);
    ~AudioAgentsEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    /** Declared first so it is destroyed last: every child below points at it, and
        JUCE asserts if a look and feel outlives nothing but its users.
    */
    aa::ui::theme::Look look;

    AudioAgentsProcessor& audioProcessor;

    void setChatVisible (bool shouldBeVisible);

    //==========================================================================
    /** Which module has the left-hand panel. An EQ curve wants width, a
        compressor wants a square; both at once reads as neither.
    */
    enum class Module { eq, compressor };

    void setModule (Module);
    void refreshTabs();

    /** Lights the tab of a module that moved while it was off screen.

        The tab is a view, not a mode: the agent can touch either module whatever
        is showing, so the user has to be able to see that something happened
        somewhere they are not looking.
    */
    void noticeModuleActivity();

    Module currentModule = Module::eq;
    bool   eqAlert       = false;
    bool   compAlert     = false;

    /** How much of the transcript the tab indicators have already accounted for.
        Turns beyond this are new, and their tool_use blocks say which module
        they moved.
    */
    int lastSeenTurnCount = 0;

    /** The agent holds the A/B reference itself when it moves something, so the
        buttons follow the agent's changes as well as the user's clicks.
    */
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void refreshComparisonButtons();

    CurveDisplay      curveDisplay;
    BandStrip         bandStrip;
    CompressorDisplay compressorDisplay;
    CompressorStrip   compressorStrip;
    ChatPanel         chatPanel;
    SettingsPanel     settingsPanel;

    /** Nothing shows a setTooltip without one of these in the hierarchy. The
        transcript's undo buttons carry the only explanation of why an older
        chip cannot be taken back, and without this it never appeared.
    */
    juce::TooltipWindow tooltipWindow { this };

    juce::TextButton eqTab   { "EQ" };
    juce::TextButton compTab { "Dynamics" };

    /** Collapsing the chat leaves a plain EQ, which is the whole point of stage 1
        still being a plugin someone would use on its own.
    */
    juce::TextButton   chatToggle { "Chat" };
    bool               chatVisible = true;

    /** Hold anchors the "before" curve; A/B flips between it and the current one.
        Bypass answers a different question - EQ against no EQ - so both belong in
        the header rather than one standing in for the other.
    */
    juce::TextButton   holdButton { "Hold" };
    juce::TextButton   abButton   { "A/B" };

    juce::ToggleButton bypassButton { "Bypass" };
    ValueSlider        outputTrimSlider;
    juce::Label        outputTrimLabel;

    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;
    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;

    std::unique_ptr<ButtonAttachment> bypassAttachment;
    std::unique_ptr<SliderAttachment> outputTrimAttachment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioAgentsEditor)
};
