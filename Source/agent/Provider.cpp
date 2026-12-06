#include "Provider.h"

namespace aa::agent
{

const std::vector<ProviderInfo>& allProviders()
{
    /*
        Endpoints and model names are starting points. Both are editable in
        settings, because a hardcoded model id is the thing most likely to be wrong
        by the time anyone runs this.
    */
    static const std::vector<ProviderInfo> providers
    {
        { Provider::anthropic, Wire::anthropic,
          "anthropic", "Anthropic",
          "https://api.anthropic.com/v1/messages",
          "claude-sonnet-5", "sk-ant-", "https://console.anthropic.com/settings/keys", true, true },

        { Provider::openAi, Wire::openAiCompatible,
          "openai", "OpenAI",
          "https://api.openai.com/v1/chat/completions",
          "gpt-4o-mini", "sk-", "https://platform.openai.com/api-keys", true, false },

        { Provider::deepSeek, Wire::openAiCompatible,
          "deepseek", "DeepSeek",
          "https://api.deepseek.com/v1/chat/completions",
          "deepseek-chat", "sk-", "https://platform.deepseek.com/api_keys", true, false },

        { Provider::qwen, Wire::openAiCompatible,
          "qwen", "Qwen (DashScope)",
          "https://dashscope-intl.aliyuncs.com/compatible-mode/v1/chat/completions",
          "qwen-plus", "sk-", "https://dashscope.console.aliyun.com/apiKey", true, false },

        // Local, so no key and no cost. Whether a given local model can hold up its
        // end of a tool call is a different question, and a real one.
        { Provider::ollama, Wire::openAiCompatible,
          "ollama", "Ollama (local)",
          "http://localhost:11434/v1/chat/completions",
          "qwen2.5:7b", "", "", false, false },

        { Provider::custom, Wire::openAiCompatible,
          "custom", "Custom (OpenAI-compatible)",
          "",
          "", "", "", false, false }
    };

    return providers;
}

const ProviderInfo& providerInfo (Provider provider)
{
    for (const auto& info : allProviders())
        if (info.provider == provider)
            return info;

    return allProviders().front();
}

Provider providerFromId (const juce::String& id)
{
    for (const auto& info : allProviders())
        if (id == info.id)
            return info.provider;

    return Provider::anthropic;
}

juce::String resolveEndpoint (const LlmRequest& request)
{
    if (request.baseUrl.isNotEmpty())
        return request.baseUrl;

    return providerInfo (request.provider).defaultBaseUrl;
}

} // namespace aa::agent
