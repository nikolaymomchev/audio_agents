#include "ApiKeyStore.h"

namespace aa::agent
{

namespace
{
    constexpr const char* keyPropertyName = "anthropicApiKey";
}

ApiKeyStore::ApiKeyStore()
{
    juce::PropertiesFile::Options options;
    options.applicationName     = "audio_agents";
    options.filenameSuffix      = ".settings";
    options.osxLibrarySubFolder = "Application Support";
    options.folderName          = "audio_agents";

    applicationProperties.setStorageParameters (options);
}

juce::PropertiesFile& ApiKeyStore::properties()
{
    return *applicationProperties.getUserSettings();
}

juce::String ApiKeyStore::get() const
{
    // getUserSettings() is non-const only because it creates the file on demand.
    return const_cast<ApiKeyStore*> (this)->properties().getValue (keyPropertyName).trim();
}

void ApiKeyStore::set (const juce::String& key)
{
    auto& file = properties();

    if (key.trim().isEmpty())
        file.removeValue (keyPropertyName);
    else
        file.setValue (keyPropertyName, key.trim());

    file.saveIfNeeded();
}

bool ApiKeyStore::looksLikeAKey (const juce::String& key)
{
    const auto trimmed = key.trim();

    return trimmed.startsWith ("sk-ant-") && trimmed.length() > 20;
}

} // namespace aa::agent
