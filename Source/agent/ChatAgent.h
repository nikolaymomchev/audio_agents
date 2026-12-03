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

    It iterates. That was an open question while there was nothing to measure;
    stage 3 settled it, and a dynamics move in particular is worth a
    set-then-look-at-what-it-did pass in a way an EQ move is not. What bounds it is
    a budget rather than a promise to converge - see maximumToolRounds.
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

    //--- how hard the last turn worked ----------------------------------------
    /** Rounds of tool calls the last turn used. One round is one request, however
        many tools it called in parallel.
    */
    int getToolRoundsUsed() const noexcept { return toolRounds; }

    /** True when the last turn ran out of rounds and was made to answer rather
        than finishing on its own.

        Worth surfacing rather than keeping private: the wrap-up ends the turn with
        a fluent reply, which reads exactly like a turn that finished. Without this
        flag the only symptom of a cap that is set too low is a model that quietly
        stops half way, and nothing to count.
    */
    bool wasStoppedAtRoundCap() const noexcept { return wrappingUp; }

    //--- state ----------------------------------------------------------------
    juce::var toState() const;
    void      fromState (const juce::var&);

    //--- exposed for tests ----------------------------------------------------
    /** Where a built request goes. Left unset it is the HTTP client; a test
        installs a scripted one so the loop - send, tool_use, execute,
        tool_result, repeat - can be driven offline, which it otherwise cannot be
        at all: the client is hard-wired to a socket and ChatProbe costs inference.

        The contract is LlmClient::send's: return false if a request is already
        in flight, otherwise call the callback exactly once with the reply. The
        callback may run before send returns, which is what lets a test drive a
        whole turn without pumping the message thread.
    */
    using Transport = std::function<bool (LlmRequest, LlmClient::Callback)>;
    void setTransport (Transport);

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

    /** Enough rounds for "look at the settings, make a move, measure it, adjust,
        say something", and not enough to spin.

        Four was chosen for the EQ, where a move either lands or does not. A
        dynamics move invites one more pass - set it, measure what it did, back
        off - and STAGE4 asked for the number to be checked rather than assumed.
        It was checked: at four, "really squash it" ran out of rounds on two runs
        in three, in the middle of a perfectly sensible set-measure-adjust
        sequence. Six left room for that, and eight is deliberate headroom on top -
        the cost of a round the model does not need is nothing, since it only
        spends what it asks for, while the cost of one it does need is a
        half-finished move.

        A dynamics move now hands back its own output measurement (see
        executeAdjustDynamics), so the set-then-check pattern that was eating this
        budget costs one round rather than two. Eight is therefore roomier than the
        number alone suggests.

        Reaching the cap is no longer an error. It is not a fault to run out of
        budget for iterating, and the moves made along the way are already in the
        parameter tree, so the turn ends with one more request that has no tools
        attached - see requestWrapUp. The number only decides how much searching is
        paid for before the model is made to answer.
    */
    static constexpr int maximumToolRounds = 8;

    /** Sends the transcript back with no tools attached, so the model has nothing
        left to do but write the reply. Used when the round cap is reached.
    */
    void requestWrapUp (const Response& response);

    ToolContext tools;
    ApiKeyStore keyStore;
    LlmClient   client;
    Transport   transport;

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

    /** True for the one request that follows the round cap. It suppresses the
        tool definitions, and it is how a second cap hit is told from the first.
    */
    bool  wrappingUp = false;

    Usage usage;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ChatAgent)
};

} // namespace aa::agent
