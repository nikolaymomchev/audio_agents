#pragma once

#include <juce_events/juce_events.h>

#include "ApiKeyStore.h"
#include "LlmClient.h"
#include "Message.h"
#include "Provider.h"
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

    explicit ChatAgent (ToolContext);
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

    /** True when the current provider can actually be called: a key is set, or it
        needs none. A local Ollama is usable with nothing configured.
    */
    bool isReady() const { return keyStore.isUsable (provider); }

    /** Switching provider resets the model and endpoint to that provider's
        defaults, since a model name from one is meaningless to another.
    */
    void     setProvider (Provider);
    Provider getProvider() const noexcept { return provider; }

    /** Empty means the provider's default endpoint. Mainly for `custom`, and for
        pointing Ollama somewhere other than localhost.
    */
    void         setBaseUrl (const juce::String&);
    juce::String getBaseUrl() const { return baseUrl; }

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

        /** False once a turn has run on a provider whose rates we do not carry, at
            which point the total above is an undercount and the UI should say so
            rather than presenting a confident wrong number. Local models are not
            unknown — they are free, and counted as such.
        */
        bool costKnown = true;
    };

    Usage getUsage() const noexcept { return usage; }

    //--- state ----------------------------------------------------------------
    juce::var toState() const;
    void      fromState (const juce::var&);

private:
    void runTurn();
    void handleResponse (Response);

    /** The transcript as it should go out this turn: our stored history plus the
        volatile context injected. Still provider-neutral — the wire modules decide
        how it is spelled.
    */
    Transcript buildMessages() const;
    void accumulate (const Response&);
    void fail (const juce::String& message);

    /** Appends a tool_result for every tool_use in `response` that we are not
        going to run, so the transcript never ends on an unanswered call.
    */
    void closeUnansweredToolCalls (const Response& response, const juce::String& reason);

    /** Enough rounds for "look at the settings, make a move, say something", and
        not enough to spin.
    */
    static constexpr int maximumToolRounds = 4;

    ToolContext tools;
    ApiKeyStore keyStore;
    LlmClient   client;

    Transcript   transcript;
    Status       status = Status::idle;
    juce::String errorMessage;
    juce::String trackDescription;

    Provider     provider = Provider::anthropic;
    juce::String baseUrl;
    juce::String model    = "claude-sonnet-5";

    /** Anthropic-only, and ignored by every other provider. */
    bool         fastMode = false;

    int   toolRounds = 0;
    Usage usage;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ChatAgent)
};

} // namespace aa::agent
