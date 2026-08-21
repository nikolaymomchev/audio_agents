#pragma once

#include <juce_events/juce_events.h>

#include "AnthropicClient.h"
#include "ApiKeyStore.h"
#include "Message.h"
#include "SystemPrompt.h"
#include "Tools.h"

namespace aa::agent
{

/*
    The agent loop:

        send(messages, tools) -> response contains a tool_use block
                              -> execute it in C++ (move parameters)
                              -> append tool_result, send again
                              -> repeat until stop_reason is not "tool_use"

    It lives in the AudioProcessor rather than the editor, so closing the plugin
    window mid-turn does not abandon the turn or lose the transcript.

    One-shot by design: the model makes its move and stops. Adjust-then-re-measure
    would need something to measure, which is stage 3. The round cap below is a
    safety net, not a feature.
*/
class ChatAgent final : public juce::ChangeBroadcaster
{
public:
    enum class Status
    {
        idle,
        waiting,        ///< a request is in flight
        failed          ///< see lastError()
    };

    explicit ChatAgent (EqAccess&);
    ~ChatAgent() override;

    //--- the conversation -----------------------------------------------------
    void send (const juce::String& userText);
    void cancel();

    const Transcript& getTranscript() const noexcept { return transcript; }
    void clearTranscript();

    Status       getStatus()    const noexcept { return status; }
    juce::String lastError()    const          { return errorMessage; }

    /** What the user said is on this track. Kept in plugin state, not in the
        prompt's cached prefix.
    */
    juce::String getTrackDescription() const          { return trackDescription; }
    void         setTrackDescription (const juce::String& text);

    //--- settings -------------------------------------------------------------
    ApiKeyStore& keys() noexcept { return keyStore; }
    bool hasApiKey() const       { return keyStore.hasKey(); }

    void setModel (const juce::String& modelId);
    juce::String getModel() const { return model; }

    void setFastMode (bool shouldBeFast) { fastMode = shouldBeFast; }
    bool getFastMode() const             { return fastMode; }

    //--- usage ----------------------------------------------------------------
    struct Usage
    {
        int inputTokens         = 0;
        int outputTokens        = 0;
        int cacheReadTokens     = 0;
        int cacheCreationTokens = 0;

        /** Rough running total. The user pays for their own inference, so this is a
            feature rather than an optimisation footnote.
        */
        double estimatedCostUsd = 0.0;
    };

    Usage getUsage() const noexcept { return usage; }

    //--- state ----------------------------------------------------------------
    juce::var toState() const;
    void      fromState (const juce::var&);

private:
    void runTurn();
    void handleResponse (Response);
    juce::var buildMessages() const;
    void accumulate (const Response&);
    void fail (const juce::String& message);

    /** Enough rounds for "look at the settings, make a move, say something", and
        not enough to spin.
    */
    static constexpr int maximumToolRounds = 4;

    EqAccess&       eq;
    ApiKeyStore     keyStore;
    AnthropicClient client;

    Transcript   transcript;
    Status       status = Status::idle;
    juce::String errorMessage;
    juce::String trackDescription;
    juce::String model    = "claude-opus-5";
    bool         fastMode = false;

    int   toolRounds = 0;
    Usage usage;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ChatAgent)
};

} // namespace aa::agent
