#pragma once

#include <juce_data_structures/juce_data_structures.h>

namespace aa::agent
{

/*
    The user's Anthropic API key, stored once per machine rather than per project.

    Bring your own key: nothing is embedded in the binary and there is no hosted
    proxy, no account and no subscription. The user pays for their own inference.

    The key lives in a properties file under the user's app-data directory and is
    deliberately NOT part of the plugin's session state. getStateInformation output
    is written into the DAW project file, and project files get shared with
    collaborators — a key in there would leak the first time someone sent a session
    to a mix engineer. If you are ever tempted to "helpfully" round-trip the key
    through the APVTS so it follows the project, don't.
*/
class ApiKeyStore
{
public:
    ApiKeyStore();

    /** Empty if the user has not set one yet. */
    juce::String get() const;

    /** Pass an empty string to forget the key. */
    void set (const juce::String& key);

    bool hasKey() const { return get().isNotEmpty(); }

    /** Anthropic keys look like "sk-ant-...". This is a typo guard for the settings
        field, not validation — only the API can say whether a key works.
    */
    static bool looksLikeAKey (const juce::String& key);

    /** Where the user can get one, shown when there is no key. */
    static const char* consoleUrl() { return "https://console.anthropic.com/settings/keys"; }

private:
    juce::PropertiesFile& properties();

    juce::ApplicationProperties applicationProperties;
};

} // namespace aa::agent
