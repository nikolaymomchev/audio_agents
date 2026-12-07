#pragma once

#include <vector>
#include <juce_core/juce_core.h>

#include "Message.h"

namespace aa::agent
{

/*
    Which service a request goes to.

    There are only two wire formats behind these. Anthropic has its own; everyone
    else here speaks OpenAI's /v1/chat/completions, which has become the de facto
    second standard — DeepSeek, Alibaba's DashScope and Ollama all expose it
    deliberately so that OpenAI clients work unchanged. So "provider" is mostly a
    set of defaults (endpoint, model, whether a key is needed) sitting on top of
    one of two serialisers.

    `custom` exists so an OpenAI-compatible endpoint we have never heard of —
    OpenRouter, Groq, LM Studio, a local vLLM — works by typing a URL rather than
    by shipping a new build.
*/
enum class Provider
{
    anthropic,
    openAi,
    deepSeek,
    qwen,
    ollama,
    custom
};

enum class Wire
{
    anthropic,
    openAiCompatible
};

struct ProviderInfo
{
    Provider     provider = Provider::anthropic;
    Wire         wire     = Wire::anthropic;

    const char*  id;              ///< stable, saved in plugin state
    const char*  displayName;
    const char*  defaultBaseUrl;

    /** A starting point, not a recommendation. Model names churn faster than we
        ship, so this is editable in settings and the request uses whatever is set.
    */
    const char*  defaultModel;

    /** Anthropic keys start "sk-ant-", most others "sk-". Only a typo guard for the
        settings field — empty means do not guess.
    */
    const char*  keyPrefix;

    /** Where the user can get a key. Empty for providers that need none. */
    const char*  consoleUrl;

    /** Ollama on localhost needs no key. A custom endpoint might or might not, so
        it does not demand one either.
    */
    bool         requiresKey = true;

    /** Prompt caching, effort and server-side fallbacks are Anthropic features. The
        OpenAI-compatible wire silently ignores them, so we do not send them.
    */
    bool         supportsAnthropicExtras = false;
};

const std::vector<ProviderInfo>& allProviders();

const ProviderInfo& providerInfo (Provider);

/** Round-trips through plugin state. Unknown ids fall back to Anthropic. */
Provider providerFromId (const juce::String& id);

//==============================================================================
/** One request, before any provider has had a say in how it is spelled. */
struct LlmRequest
{
    Provider     provider = Provider::anthropic;

    /** Resolved endpoint. Empty means use the provider's default. */
    juce::String baseUrl;

    juce::String apiKey;
    juce::String model;
    juce::String systemPrompt;

    /** The canonical tool array, in Anthropic's shape. The OpenAI wire rewrites it
        rather than us maintaining two copies of every schema.
    */
    juce::var    tools;

    /** Send the tools but forbid calling them: tool_choice none on both wires.
        The wrap-up request. Dropping the tools instead would change the first
        block of the cached prefix and miss the whole cache for one sentence.
    */
    bool         noToolCalls = false;

    Transcript   transcript;

    /** Anthropic only; ignored elsewhere. */
    bool         fastMode = false;
};

/** The endpoint this request will actually be posted to. */
juce::String resolveEndpoint (const LlmRequest&);

} // namespace aa::agent
