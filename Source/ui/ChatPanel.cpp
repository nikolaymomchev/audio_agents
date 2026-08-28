#include "ChatPanel.h"

#include "../dsp/CaptureBuffer.h"

using namespace aa::ui;

#include <map>

using namespace aa::agent;

namespace
{
    const juce::Colour panelColour  { 0xff11141a };
    const juce::Colour fieldColour  { 0xff1b1f27 };
    const juce::Colour errorColour  { 0xffd2735f };

    const juce::Colour chipColour     { 0xff222a36 };
    const juce::Colour chipTextColour { 0xffb9c4d4 };
    const juce::Colour bodyColour     { 0xffc6cedb };

    constexpr int contentMargin = 10;
    constexpr int chipHeight    = 26;
    constexpr int entrySpacing  = 8;

    juce::String withThousands (int value)
    {
        auto digits = juce::String (value);
        auto result = juce::String();

        for (int i = 0; i < digits.length(); ++i)
        {
            if (i > 0 && (digits.length() - i) % 3 == 0)
                result << ",";

            result << digits[i];
        }

        return result;
    }
}

//==============================================================================
/*
    The transcript. Text paragraphs are painted; chips are real child components,
    because each carries a revert button.

    Only the most recent chip can be reverted. Undo is a stack of whole-tree
    snapshots, so taking back an older move would mean discarding everything after
    it — the button on older chips is disabled rather than quietly doing something
    else than it says.
*/
class TranscriptContent final : public juce::Component
{
public:
    std::function<void()> onRevert;

    /** A chip was clicked: bring the module it moved to the front. */
    std::function<void (bool wantsDynamics)> onModuleRequested;

    void rebuild (const aa::agent::Transcript& transcript, bool canRevert, int width)
    {
        entries.clear();
        revertButtons.clear();

        /*
            A chip is the result half of a tool call; the rationale and the name of
            the tool live on the tool_use half. Both are collected by id first and
            looked up when the matching result comes past.

            The tool name is what lets a chip know which module it moved, and it
            costs nothing to keep: it is already in the transcript and already
            saved with the session, so no new field and no state-format change.
        */
        struct Call
        {
            juce::String rationale;
            juce::String tool;
            juce::String scope;
        };

        std::map<juce::String, Call> calls;

        for (const auto& turn : transcript)
            for (const auto& block : turn.content)
                if (block.type == ContentBlock::Type::toolUse)
                    calls[block.toolUseId] = { block.input.getProperty ("rationale", "").toString(),
                                               block.toolName,
                                               block.input.getProperty ("scope", "").toString() };

        for (const auto& turn : transcript)
        {
            for (const auto& block : turn.content)
            {
                if (block.type == ContentBlock::Type::text)
                {
                    if (block.text.isNotEmpty())
                        entries.push_back ({ Entry::Kind::text, turn.role, block.text, false, {} });
                }
                else if (block.type == ContentBlock::Type::toolResult)
                {
                    if (block.chipLabel.isNotEmpty())
                    {
                        const auto call = calls.count (block.toolUseId) > 0 ? calls[block.toolUseId]
                                                                           : Call {};

                        Entry entry { Entry::Kind::chip, turn.role, block.chipLabel, false, call.rationale };

                        // A reset that cleared both modules belongs to neither, so it
                        // stays unclickable rather than picking one arbitrarily.
                        entry.module = call.tool == "adjust_eq"                             ? Entry::Module::eq
                                     : call.tool == "adjust_dynamics"                       ? Entry::Module::dynamics
                                     : call.tool == "reset_settings" && call.scope == "eq"  ? Entry::Module::eq
                                     : call.tool == "reset_settings" && call.scope == "dynamics"
                                                                                            ? Entry::Module::dynamics
                                                                                            : Entry::Module::none;

                        entries.push_back (entry);
                    }
                    else if (block.isError)
                    {
                        // A refusal is worth showing: it is why nothing moved.
                        entries.push_back ({ Entry::Kind::text, turn.role, block.text, true, {} });
                    }
                }
            }
        }

        layOut (width, canRevert);
    }

    /** Clicking a chip shows the module it moved.

        The transcript is where the user reads what happened, so it is where they
        reach when they want to look at it - and a chat panel wide enough to hold
        chips is usually next to the module they are not currently on.
    */
    void mouseDown (const juce::MouseEvent& event) override
    {
        if (const auto* entry = chipAt (event.getPosition()))
            if (entry->module != Entry::Module::none && onModuleRequested != nullptr)
                onModuleRequested (entry->module == Entry::Module::dynamics);
    }

    juce::MouseCursor getMouseCursor() override
    {
        const auto* entry = chipAt (getMouseXYRelative());

        return entry != nullptr && entry->module != Entry::Module::none
                 ? juce::MouseCursor::PointingHandCursor
                 : juce::MouseCursor::NormalCursor;
    }

    void paint (juce::Graphics& g) override
    {
        g.setFont (juce::FontOptions (14.0f));

        for (const auto& entry : entries)
        {
            if (entry.kind == Entry::Kind::chip)
            {
                g.setColour (chipColour);
                g.fillRoundedRectangle (entry.bounds.toFloat(), 5.0f);

                g.setColour (chipTextColour);
                g.setFont (juce::FontOptions (13.0f));
                g.drawText (entry.text,
                            entry.bounds.reduced (10, 0).withTrimmedRight (64),
                            juce::Justification::centredLeft, true);

                if (entry.detail.isNotEmpty())
                {
                    g.setColour (theme::label);
                    g.setFont (juce::FontOptions (12.0f));
                    g.drawFittedText (entry.detail, entry.detailBounds,
                                      juce::Justification::topLeft, 3);
                }

                g.setFont (juce::FontOptions (14.0f));
                continue;
            }

            g.setColour (entry.isError ? errorColour
                                       : (entry.role == Role::user ? theme::label : bodyColour));
            g.drawFittedText (entry.text, entry.bounds, juce::Justification::topLeft, 100);
        }
    }

private:
    struct Entry
    {
        enum class Kind { text, chip };

        /** Which module this chip moved, and so which tab clicking it should
            bring up. `none` for a chip that belongs to neither - a bypass, or a
            reset that cleared both.
        */
        enum class Module { none, eq, dynamics };

        Kind             kind = Kind::text;
        Role             role = Role::user;
        juce::String     text;
        bool             isError = false;
        juce::String     detail;
        Module           module  = Module::none;

        juce::Rectangle<int> bounds;
        juce::Rectangle<int> detailBounds;
    };

    /** The chip under a point, or nullptr. The revert button is a child component
        and eats its own clicks, so the whole chip rectangle can be the target.
    */
    const Entry* chipAt (juce::Point<int> position) const
    {
        for (const auto& entry : entries)
            if (entry.kind == Entry::Kind::chip && entry.bounds.contains (position))
                return &entry;

        return nullptr;
    }

    int measure (const juce::String& text, int width, float fontSize, int maximumLines) const
    {
        juce::AttributedString attributed;
        attributed.append (text, juce::FontOptions (fontSize));

        juce::TextLayout layout;
        layout.createLayout (attributed, (float) width, (float) (maximumLines * 40));

        return juce::jmax (18, (int) std::ceil (layout.getHeight()));
    }

    void layOut (int width, bool canRevert)
    {
        const auto textWidth = juce::jmax (80, width - 2 * contentMargin);

        int y          = contentMargin;
        int lastChip   = -1;

        for (int i = 0; i < (int) entries.size(); ++i)
            if (entries[(size_t) i].kind == Entry::Kind::chip)
                lastChip = i;

        for (int i = 0; i < (int) entries.size(); ++i)
        {
            auto& entry = entries[(size_t) i];

            if (entry.kind == Entry::Kind::chip)
            {
                entry.bounds = { contentMargin, y, textWidth, chipHeight };

                auto* button = revertButtons.add (new juce::TextButton ("undo"));
                addAndMakeVisible (button);
                button->setBounds (entry.bounds.getRight() - 58, y + 3, 52, chipHeight - 6);
                button->onClick = [this] { if (onRevert != nullptr) onRevert(); };

                // Only the newest move is on top of the undo stack.
                button->setEnabled (canRevert && i == lastChip);
                button->setTooltip (i == lastChip
                                        ? "Take this move back"
                                        : "Only the most recent move can be taken back");

                y += chipHeight + 2;

                if (entry.detail.isNotEmpty())
                {
                    const auto height = measure (entry.detail, textWidth - 12, 12.0f, 4);
                    entry.detailBounds = { contentMargin + 12, y, textWidth - 12, height };
                    y += height;
                }

                y += entrySpacing;
                continue;
            }

            const auto height = measure (entry.text, textWidth, 14.0f, 100);
            entry.bounds = { contentMargin, y, textWidth, height };
            y += height + entrySpacing;
        }

        setSize (width, juce::jmax (y + contentMargin, 10));
    }

    std::vector<Entry>                entries;
    juce::OwnedArray<juce::TextButton> revertButtons;
};

//==============================================================================
ChatPanel::ChatPanel (ChatAgent& agentToUse, aa::ApvtsEqAccess& eqAccessToUse)
    : agent (agentToUse),
      eqAccess (eqAccessToUse)
{
    titleLabel.setText ("Chat", juce::dontSendNotification);
    titleLabel.setColour (juce::Label::textColourId, theme::label);
    addAndMakeVisible (titleLabel);

    settingsButton.onClick = [this] { if (onSettingsRequested != nullptr) onSettingsRequested(); };
    addAndMakeVisible (settingsButton);

    undoButton.onClick = [this]
    {
        eqAccess.undoLastMove();
        refresh();
    };
    addAndMakeVisible (undoButton);

    clearButton.onClick = [this] { agent.clearTranscript(); };
    addAndMakeVisible (clearButton);

    transcriptContent = std::make_unique<TranscriptContent>();
    transcriptContent->onRevert = [this]
    {
        eqAccess.undoLastMove();
        refresh();
    };

    transcriptContent->onModuleRequested = [this] (bool wantsDynamics)
    {
        if (onModuleRequested != nullptr)
            onModuleRequested (wantsDynamics);
    };

    transcriptViewport.setViewedComponent (transcriptContent.get(), false);
    transcriptViewport.setScrollBarsShown (true, false);
    addAndMakeVisible (transcriptViewport);

    inputBox.setMultiLine (false);
    inputBox.setReturnKeyStartsNewLine (false);
    inputBox.setTextToShowWhenEmpty ("Ask for a change...", theme::label);
    inputBox.setColour (juce::TextEditor::backgroundColourId, fieldColour);
    inputBox.setColour (juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    inputBox.onReturnKey = [this] { sendCurrentInput(); };
    addAndMakeVisible (inputBox);

    sendButton.onClick = [this] { sendCurrentInput(); };
    addAndMakeVisible (sendButton);

    statusLabel.setColour (juce::Label::textColourId, theme::label);
    statusLabel.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (statusLabel);

    usageLabel.setColour (juce::Label::textColourId, theme::label);
    usageLabel.setJustificationType (juce::Justification::centredRight);
    addAndMakeVisible (usageLabel);

    hearingLabel.setColour (juce::Label::textColourId, theme::label);
    hearingLabel.setJustificationType (juce::Justification::centredLeft);
    hearingLabel.setFont (juce::FontOptions (12.0f));
    addAndMakeVisible (hearingLabel);

    // Slow, and always running: the capture line has to keep telling the truth
    // while the transport rolls, not only while a turn is in flight.
    startTimer (1000);

    agent.addChangeListener (this);
    refresh();
}

ChatPanel::~ChatPanel()
{
    agent.removeChangeListener (this);
}

//==============================================================================
void ChatPanel::changeListenerCallback (juce::ChangeBroadcaster*)
{
    refresh();
}

void ChatPanel::timerCallback()
{
    refreshHearingLine();

    if (agent.getStatus() != ChatAgent::Status::waiting)
        return;

    spinnerFrame = (spinnerFrame + 1) % 4;

    statusLabel.setText ("Thinking" + juce::String::repeatedString (".", spinnerFrame),
                         juce::dontSendNotification);
}

void ChatPanel::refreshHearingLine()
{
    /*
        Measured here rather than only at send time so the line is live: the user
        can watch it fill while the transport rolls, and watch it go stale after
        they stop.

        The description is only re-measured while audio is actually being captured.
        Once the transport stops the audio cannot change, so re-analysing it every
        second would burn a Debug build's message thread to print the same sentence
        with a bigger number on the front.
    */
    const auto capturing = eqAccess.isCapturing();

    if (capturing || ! lastHeard.hasAudio)
        lastHeard = eqAccess.measurePreview();

    if (! lastHeard.hasAudio)
    {
        /*
            Which of the three ways this can be empty matters. "Play the track" is
            useless advice to someone who is already playing it into a plugin that
            is not receiving anything, or whose host says the transport is parked.
        */
        constexpr auto silenceThreshold = aa::dsp::CaptureBuffer::silenceThreshold;

        const auto arriving = eqAccess.getInputMagnitude() > silenceThreshold;

        hearingLabel.setText (arriving ? "hearing: listening..."
                                       : "hearing: nothing - no audio is reaching this plugin",
                              juce::dontSendNotification);
        return;
    }

    const auto held = juce::String (juce::roundToInt (eqAccess.getCapturedSeconds()));

    const auto when = capturing
                        ? juce::String ("live")
                        : juce::String (juce::roundToInt (eqAccess.getSecondsSinceCapture())) + " s ago";

    hearingLabel.setText ("hearing: " + held + " s, " + when + " - "
                              + aa::agent::describeCharacter (lastHeard),
                          juce::dontSendNotification);
}

//==============================================================================
void ChatPanel::sendCurrentInput()
{
    const auto text = inputBox.getText().trim();

    if (text.isEmpty())
        return;

    // Cleared optimistically: the turn is already in the transcript by the time
    // the next repaint happens, so leaving it in the box would read as unsent.
    inputBox.clear();
    agent.send (text);
}

void ChatPanel::refresh()
{
    const auto status  = agent.getStatus();
    const auto waiting = status == ChatAgent::Status::waiting;

    const auto wasAtBottom = transcriptViewport.getViewPositionY() + transcriptViewport.getViewHeight()
                                 >= transcriptContent->getHeight() - 8;

    transcriptContent->rebuild (agent.getTranscript(),
                                eqAccess.canUndo(),
                                juce::jmax (80, transcriptViewport.getMaximumVisibleWidth()));

    // Follow the conversation only if the user was already at the bottom; yanking
    // the view down while they are reading back is worse than a stale scroll.
    if (wasAtBottom)
        transcriptViewport.setViewPositionProportionately (0.0, 1.0);

    inputBox.setEnabled (! waiting);
    sendButton.setEnabled (! waiting);
    clearButton.setEnabled (! waiting);
    undoButton.setEnabled (eqAccess.canUndo() && ! waiting);

    if (waiting)
    {
        spinnerFrame = 0;

        statusLabel.setColour (juce::Label::textColourId, theme::label);
        statusLabel.setText ("Thinking", juce::dontSendNotification);
    }
    else
    {
        if (status == ChatAgent::Status::failed)
        {
            statusLabel.setColour (juce::Label::textColourId, errorColour);
            statusLabel.setText (agent.lastError(), juce::dontSendNotification);
        }
        else
        {
            statusLabel.setColour (juce::Label::textColourId, theme::label);

            // The commonest first-run state, and worth naming rather than letting
            // the user find out by typing something and getting an error.
            statusLabel.setText (agent.isReady()
                                     ? juce::String (aa::agent::providerInfo (agent.getProvider()).displayName)
                                           + " | " + agent.getModel()
                                     : "No API key set - open Settings",
                                 juce::dontSendNotification);
        }
    }

    usageLabel.setText (renderUsage(), juce::dontSendNotification);
}


juce::String ChatPanel::renderUsage() const
{
    const auto usage = agent.getUsage();

    if (usage.inputTokens == 0 && usage.outputTokens == 0)
        return {};

    juce::String text;
    text << withThousands (usage.inputTokens) << " in | "
         << withThousands (usage.outputTokens) << " out";

    if (usage.cacheReadTokens > 0)
        text << " | " << withThousands (usage.cacheReadTokens) << " cached";

    /*
        Only claimed where the rates are actually known. Saying "$0.00" for a
        provider we do not carry prices for would be a number the user might
        reasonably budget against, and it would be wrong.
    */
    if (usage.costKnown)
        text << " | ~$" << juce::String (usage.estimatedCostUsd, 4);
    else
        text << " | cost not estimated";

    return text;
}

//==============================================================================
void ChatPanel::paint (juce::Graphics& g)
{
    g.fillAll (panelColour);

    // Viewport draws nothing of its own, and its content is only as tall as the
    // conversation, so the transcript well is painted here.
    g.setColour (fieldColour);
    g.fillRect (transcriptViewport.getBounds());

    g.setColour (juce::Colour { 0xff232833 });
    g.drawVerticalLine (0, 0.0f, (float) getHeight());
}

void ChatPanel::resized()
{
    auto area = getLocalBounds().reduced (8);

    auto header = area.removeFromTop (24);
    titleLabel    .setBounds (header.removeFromLeft (48));
    settingsButton.setBounds (header.removeFromRight (74));
    undoButton    .setBounds (header.removeFromRight (84).reduced (3, 0));
    clearButton   .setBounds (header.removeFromRight (56).reduced (3, 0));

    area.removeFromTop (6);

    auto footer = area.removeFromBottom (18);
    usageLabel .setBounds (footer);

    auto statusRow = area.removeFromBottom (18);
    statusLabel.setBounds (statusRow);

    // Directly above the input box, where it is read on the way to typing.
    hearingLabel.setBounds (area.removeFromBottom (16));

    auto inputRow = area.removeFromBottom (28);
    sendButton.setBounds (inputRow.removeFromRight (62));
    inputBox  .setBounds (inputRow.withTrimmedRight (6));

    area.removeFromBottom (6);
    transcriptViewport.setBounds (area);

    if (transcriptContent != nullptr)
        transcriptContent->rebuild (agent.getTranscript(), eqAccess.canUndo(),
                                    juce::jmax (80, transcriptViewport.getMaximumVisibleWidth()));
}
