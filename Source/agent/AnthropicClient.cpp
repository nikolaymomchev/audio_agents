#include "AnthropicClient.h"

namespace aa::agent
{

namespace
{
    constexpr const char* endpoint      = "https://api.anthropic.com/v1/messages";
    constexpr const char* apiVersion    = "2023-06-01";

    /* Opus 5 can decline a request outright: HTTP 200 with stop_reason "refusal"
       and nothing usable in content. Sending fallbacks means a decline is re-run on
       a fallback model inside the same call instead of coming back empty. "default"
       routes by category, so there is no model list to maintain. */
    constexpr const char* fallbackBeta  = "server-side-fallback-2026-07-01";
    constexpr const char* fastModeBeta  = "fast-mode-2026-02-01";

    /* A cap, not a target: our replies are a sentence and a tool call. Lowballing it
       truncates mid-thought and costs a whole retry. */
    constexpr int maxTokens = 16000;

    constexpr int connectionTimeoutMs = 60000;
    constexpr int maximumAttempts     = 3;

    juce::DynamicObject* newObject (juce::var& holder)
    {
        auto* object = new juce::DynamicObject();
        holder = juce::var (object);
        return object;
    }
}

//==============================================================================
AnthropicClient::AnthropicClient()
    : juce::Thread ("audio_agents API")
{
}

AnthropicClient::~AnthropicClient()
{
    masterReference.clear();
    stopThread (2000);
}

//==============================================================================
juce::String AnthropicClient::buildRequestBody (const Request& request)
{
    juce::var body;
    auto* object = newObject (body);

    object->setProperty ("model", request.model);
    object->setProperty ("max_tokens", maxTokens);

    /*
        The system prompt is a single block carrying the cache breakpoint. Render
        order is tools -> system -> messages, so tools and system form the stable
        prefix and everything volatile — settings, the track description, the
        conversation — lives in messages after it.

        Nothing in here may vary per turn. One timestamp in the system prompt would
        silently invalidate the cache on every request, and the only symptom would be
        the bill.
    */
    if (request.systemPrompt.isNotEmpty())
    {
        juce::var systemBlock;
        auto* systemObject = newObject (systemBlock);
        systemObject->setProperty ("type", "text");
        systemObject->setProperty ("text", request.systemPrompt);

        juce::var cacheControl;
        newObject (cacheControl)->setProperty ("type", "ephemeral");
        systemObject->setProperty ("cache_control", cacheControl);

        juce::Array<juce::var> systemBlocks;
        systemBlocks.add (systemBlock);
        object->setProperty ("system", systemBlocks);
    }

    if (request.tools.isArray())
        object->setProperty ("tools", request.tools);

    object->setProperty ("messages", request.messages);

    // effort lives inside output_config, not at the top level.
    juce::var outputConfig;
    newObject (outputConfig)->setProperty ("effort", request.effort);
    object->setProperty ("output_config", outputConfig);

    // Thinking is on by default on Opus 5 and adaptive is what we want, so the
    // parameter is deliberately absent. budget_tokens is gone and would 400.

    object->setProperty ("fallbacks", "default");

    if (request.fastMode)
        object->setProperty ("speed", "fast");

    return juce::JSON::toString (body);
}

//==============================================================================
bool AnthropicClient::send (Request request, Callback callback)
{
    if (busy.exchange (true))
        return false;

    pendingRequest  = std::move (request);
    pendingCallback = std::move (callback);

    stopThread (2000);
    startThread();

    return true;
}

void AnthropicClient::cancel()
{
    signalThreadShouldExit();
    pendingCallback = nullptr;
    stopThread (2000);
    busy = false;
}

//==============================================================================
void AnthropicClient::deliver (Response response)
{
    juce::WeakReference<AnthropicClient> weakThis (this);

    juce::MessageManager::callAsync ([weakThis, response = std::move (response)]() mutable
    {
        if (auto* client = weakThis.get())
        {
            client->busy = false;

            if (auto callback = client->pendingCallback)
            {
                client->pendingCallback = nullptr;
                callback (std::move (response));
            }
        }
    });
}

void AnthropicClient::run()
{
    const auto body = buildRequestBody (pendingRequest);

    // The key goes in a header and nowhere else. It is never logged, never put in
    // the URL, and never written into plugin state.
    juce::String headers;
    headers << "content-type: application/json\r\n"
            << "x-api-key: " << pendingRequest.apiKey << "\r\n"
            << "anthropic-version: " << apiVersion << "\r\n"
            << "anthropic-beta: " << fallbackBeta;

    if (pendingRequest.fastMode)
        headers << "," << fastModeBeta;

    Response response;

    for (int attempt = 0; attempt < maximumAttempts; ++attempt)
    {
        if (threadShouldExit())
            return;

        int statusCode = 0;

        const auto url = juce::URL (endpoint).withPOSTData (body);

        const auto options = juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inPostData)
                                 .withExtraHeaders (headers)
                                 .withConnectionTimeoutMs (connectionTimeoutMs)
                                 .withStatusCode (&statusCode)
                                 .withNumRedirectsToFollow (0);

        juce::String replyBody;

        if (auto stream = url.createInputStream (options))
            replyBody = stream->readEntireStreamAsString();

        if (threadShouldExit())
            return;

        response = parseResponse (statusCode, replyBody);

        if (response.ok || ! response.retryable || attempt == maximumAttempts - 1)
            break;

        // Back off before trying again, but stay interruptible: the user may close
        // the session while we are waiting.
        if (wait (1000 * (attempt + 1)))
            return;
    }

    deliver (std::move (response));
}

} // namespace aa::agent
