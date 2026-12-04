#include "ApiKeyStore.h"

namespace aa::agent
{

namespace
{
    /* One property per provider. The original single "anthropicApiKey" name is
       still read below so an existing install does not lose its key. */
    juce::String keyPropertyName (Provider provider)
    {
        return juce::String ("apiKey_") + providerInfo (provider).id;
    }

    constexpr const char* legacyAnthropicKeyName = "anthropicApiKey";
}

juce::PropertiesFile::Options ApiKeyStore::storageOptions()
{
    juce::PropertiesFile::Options options;
    options.applicationName     = "audio_agents";
    options.filenameSuffix      = ".settings";
    options.osxLibrarySubFolder = "Application Support";
    options.folderName          = "audio_agents";

    return options;
}

ApiKeyStore::ApiKeyStore()
{
    applicationProperties.setStorageParameters (storageOptions());
}

juce::PropertiesFile& ApiKeyStore::properties()
{
    return *applicationProperties.getUserSettings();
}

juce::String ApiKeyStore::get (Provider provider) const
{
    // getUserSettings() is non-const only because it creates the file on demand.
    auto& file = const_cast<ApiKeyStore*> (this)->properties();

    const auto stored = file.getValue (keyPropertyName (provider)).trim();

    if (stored.isNotEmpty())
        return stored;

    // Fall back to the pre-multi-provider property so upgrading does not silently
    // log the user out of the provider they already set up.
    if (provider == Provider::anthropic)
        return file.getValue (legacyAnthropicKeyName).trim();

    return {};
}

void ApiKeyStore::set (Provider provider, const juce::String& key)
{
    auto& file = properties();
    const auto name = keyPropertyName (provider);

    if (key.trim().isEmpty())
    {
        file.removeValue (name);

        if (provider == Provider::anthropic)
            file.removeValue (legacyAnthropicKeyName);
    }
    else
    {
        file.setValue (name, key.trim());
    }

    file.saveIfNeeded();
}

bool ApiKeyStore::looksLikeAKey (Provider provider, const juce::String& key)
{
    const auto trimmed = key.trim();
    const auto prefix  = juce::String (providerInfo (provider).keyPrefix);

    // No known prefix means we have nothing to check against, so anything
    // non-empty passes rather than blocking a provider we do not recognise.
    if (prefix.isEmpty())
        return trimmed.isNotEmpty();

    return trimmed.startsWith (prefix) && trimmed.length() > prefix.length() + 10;
}

juce::String ApiKeyStore::consoleUrl (Provider provider)
{
    switch (provider)
    {
        case Provider::anthropic: return "https://console.anthropic.com/settings/keys";
        case Provider::openAi:    return "https://platform.openai.com/api-keys";
        case Provider::deepSeek:  return "https://platform.deepseek.com/api_keys";
        case Provider::qwen:      return "https://dashscope.console.aliyun.com/apiKey";
        case Provider::ollama:    return {};
        case Provider::custom:    return {};
    }

    return {};
}

} // namespace aa::agent
