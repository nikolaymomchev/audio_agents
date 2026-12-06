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

} // namespace aa::agent
