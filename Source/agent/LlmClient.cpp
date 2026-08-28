#include "LlmClient.h"

#include "AnthropicWire.h"
#include "OpenAiWire.h"

namespace aa::agent
{

namespace
{
    constexpr int connectionTimeoutMs = 60000;
    constexpr int maximumAttempts     = 3;
}

//==============================================================================
LlmClient::LlmClient()
    : juce::Thread ("audio_agents API")
{
}

LlmClient::~LlmClient()
{
    masterReference.clear();
    stopThread (2000);
}

//==============================================================================
juce::String LlmClient::buildRequestBody (const LlmRequest& request)
{
    return providerInfo (request.provider).wire == Wire::anthropic
         ? buildAnthropicBody (request)
         : buildOpenAiBody (request);
}

juce::String LlmClient::buildHeaders (const LlmRequest& request)
{
    return providerInfo (request.provider).wire == Wire::anthropic
         ? anthropicHeaders (request)
         : openAiHeaders (request);
}

Response LlmClient::parseResponse (Provider provider, int httpStatus, const juce::String& body)
{
    return providerInfo (provider).wire == Wire::anthropic
         ? parseAnthropicResponse (httpStatus, body)
         : parseOpenAiResponse (httpStatus, body);
}

//==============================================================================
bool LlmClient::send (LlmRequest request, Callback callback)
{
    if (busy.exchange (true))
        return false;

    pendingRequest  = std::move (request);
    pendingCallback = std::move (callback);

    ++generation;

    stopThread (2000);
    startThread();

    return true;
}

void LlmClient::cancel()
{
    signalThreadShouldExit();
    pendingCallback = nullptr;
    ++generation;
    stopThread (2000);
    busy = false;
}

//==============================================================================
void LlmClient::deliver (Response response)
{
    juce::WeakReference<LlmClient> weakThis (this);

    // Captured now, compared when the post runs: anything that moved the
    // conversation on in between - cancel(), a provider change, a state reload -
    // has bumped the counter, and this reply belongs to a turn nobody is waiting
    // for any more.
    const auto sentGeneration = generation.load();

    juce::MessageManager::callAsync ([weakThis, sentGeneration, response = std::move (response)]() mutable
    {
        if (auto* client = weakThis.get())
        {
            if (client->generation.load() != sentGeneration)
                return;

            client->busy = false;

            if (auto callback = client->pendingCallback)
            {
                client->pendingCallback = nullptr;
                callback (std::move (response));
            }
        }
    });
}

void LlmClient::run()
{
    const auto body     = buildRequestBody (pendingRequest);
    const auto headers  = buildHeaders (pendingRequest);
    const auto endpoint = resolveEndpoint (pendingRequest);

    Response response;

    if (endpoint.isEmpty())
    {
        response.errorMessage = "No endpoint set for this provider. Add one in settings.";
        deliver (std::move (response));
        return;
    }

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

        response = parseResponse (pendingRequest.provider, statusCode, replyBody);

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
