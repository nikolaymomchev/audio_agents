#pragma once

#include <juce_data_structures/juce_data_structures.h>

#include "Provider.h"

namespace aa::agent
{

/*
    The user's API keys, stored once per machine rather than per project — one per
    provider, so switching from a frontier model to a cheap one and back does not
    mean retyping a key each time.

    Bring your own key: nothing is embedded in the binary and there is no hosted
    proxy, no account and no subscription. The user pays for their own inference.
    (A claude.ai subscription is not API access — the API is billed separately,
    which is part of why the cheaper providers are worth having here at all.)

    Keys live in a properties file under the user's app-data directory and are
    deliberately NOT part of the plugin's session state. getStateInformation output
    is written into the DAW project file, and project files get shared with
    collaborators — a key in there would leak the first time someone sent a session
    to a mix engineer. If you are ever tempted to "helpfully" round-trip a key
    through the APVTS so it follows the project, don't.
*/
class ApiKeyStore
{
public:
    ApiKeyStore();

    /** Empty if the user has not set one for this provider yet. */
    juce::String get (Provider) const;

    /** Pass an empty string to forget the key. */
    void set (Provider, const juce::String& key);

    bool hasKey (Provider provider) const { return get (provider).isNotEmpty(); }

    /** True when this provider can be used as things stand: either a key is set, or
        it does not need one. A local Ollama needs nothing.
    */
    bool isUsable (Provider provider) const
    {
        return ! providerInfo (provider).requiresKey || hasKey (provider);
    }

    /** A typo guard for the settings field, not validation — only the provider can
        say whether a key works. Providers with no known prefix accept anything.
    */
    static bool looksLikeAKey (Provider, const juce::String& key);

    /** Where the user can get one. Empty for providers that need no key. */
    static juce::String consoleUrl (Provider);

    /** The settings file's location, so anything else that belongs next to it
        (the vocabulary) lands in the same folder without a second copy of the
        options.
    */
    static juce::PropertiesFile::Options storageOptions();

private:
    juce::PropertiesFile& properties();

    juce::ApplicationProperties applicationProperties;
};

} // namespace aa::agent
