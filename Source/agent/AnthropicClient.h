#pragma once

#include <functional>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include "Message.h"

namespace aa::agent
{

/*
    One request at a time to POST https://api.anthropic.com/v1/messages, on its own
    thread, with the result delivered back on the message thread.

    There is no official Anthropic C++ SDK, so this speaks the wire format directly
    over juce::URL + WebInputStream (WinHTTP on Windows, NSURLSession on macOS —
    HTTPS is built in, no libcurl needed).

    Nothing here runs from a constructor or from prepareToPlay. Hosts instantiate
    plugins while scanning and offline bounces must not stall on a socket.
*/
class AnthropicClient final : private juce::Thread
{
public:
    struct Request
    {
        juce::String apiKey;
        juce::String model        = "claude-opus-5";
        juce::String systemPrompt;
        juce::var    tools;
        juce::var    messages;

        /** "low" keeps a chat turn quick. The work behind one EQ move is small; the
            latency the user feels is not.
        */
        juce::String effort = "low";

        /** Research preview, Opus 5 only, premium pricing. Off unless the user asks
            for it in settings.
        */
        bool fastMode = false;
    };

    using Callback = std::function<void (Response)>;

    AnthropicClient();
    ~AnthropicClient() override;

    /** True while a request is in flight. The chat is serial by nature, so a second
        send() while busy is refused rather than queued.
    */
    bool isBusy() const noexcept { return busy.load(); }

    /** Sends on a background thread; the callback runs on the message thread.
        Returns false if a request is already in flight.
    */
    bool send (Request request, Callback callback);

    /** Abandons the request in flight. The callback will not fire. */
    void cancel();

    /** Exposed for tests: the JSON body that would be posted. */
    static juce::String buildRequestBody (const Request&);

private:
    void run() override;
    void deliver (Response);

    Request  pendingRequest;
    Callback pendingCallback;

    std::atomic<bool> busy { false };

    JUCE_DECLARE_WEAK_REFERENCEABLE (AnthropicClient)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AnthropicClient)
};

} // namespace aa::agent
