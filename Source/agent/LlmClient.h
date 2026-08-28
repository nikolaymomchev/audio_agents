#pragma once

#include <functional>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include "Message.h"
#include "Provider.h"

namespace aa::agent
{

/*
    One request at a time to whichever provider the user has chosen, on its own
    thread, with the result delivered back on the message thread.

    The transport is the same everywhere — POST some JSON, read some JSON, retry
    the retryable failures — so it lives here once. Only the body, the headers and
    the parsing differ per provider, and those are dispatched to the wire modules
    by `LlmRequest::provider`.

    There is no official Anthropic C++ SDK and no OpenAI one either, so this speaks
    both wire formats directly over juce::URL + WebInputStream (WinHTTP on Windows,
    NSURLSession on macOS — HTTPS is built in, no libcurl needed).

    Nothing here runs from a constructor or from prepareToPlay. Hosts instantiate
    plugins while scanning and offline bounces must not stall on a socket.
*/
class LlmClient final : private juce::Thread
{
public:
    using Callback = std::function<void (Response)>;

    LlmClient();
    ~LlmClient() override;

    /** Sends on a background thread; the callback runs on the message thread.
        Returns false if a request is already in flight.
    */
    bool send (LlmRequest request, Callback callback);

    /** Abandons the request in flight. The callback will not fire. */
    void cancel();

    //--- exposed for tests ----------------------------------------------------
    /** The JSON body that would be posted, in the provider's own format. */
    static juce::String buildRequestBody (const LlmRequest&);

    /** The headers that would be sent. */
    static juce::String buildHeaders (const LlmRequest&);

    /** Parse a reply in the provider's own format. */
    static Response parseResponse (Provider, int httpStatus, const juce::String& body);

private:
    void run() override;
    void deliver (Response);

    LlmRequest pendingRequest;
    Callback   pendingCallback;

    std::atomic<bool> busy { false };

    /* Which request a delivery belongs to. deliver() posts to the message thread
       and reads pendingCallback when the post *runs*, not when it was made, so a
       cancel() and a fresh send() in between would hand the old reply - tool calls
       and all - to the new conversation. The callback carries the generation it
       was installed for and is dropped if it no longer matches. */
    std::atomic<juce::uint64> generation { 0 };

    JUCE_DECLARE_WEAK_REFERENCEABLE (LlmClient)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LlmClient)
};

} // namespace aa::agent
