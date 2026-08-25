/*
    A chat turn without a DAW.

    Everything the plugin does on a turn except touch real audio: the system
    prompt, the tool schemas, the wire format, the HTTP, the response parsing, the
    band allocator and the tool executors all run for real. Only the EQ is fake —
    an in-memory array of bands instead of a parameter tree.

    That makes it the cheapest way to answer the two questions that matter before
    any of this is worth loading into a host: does the provider actually answer,
    and does the model's move look like what a mixer would have done.

        ChatProbe --dry-run --prompt "a bit more air"
        ChatProbe --provider ollama --prompt "cut the mud"
        ChatProbe --provider anthropic --prompt "make the vocal brighter" --track "male vocal"

    --dry-run needs no key and no network: it prints the exact bytes that would be
    posted, which is also the fastest way to see how a provider's request differs.
*/

#include <chrono>
#include <cstdio>

#include <juce_events/juce_events.h>

#include "agent/ChatAgent.h"
#include "agent/LlmClient.h"
#include "agent/Provider.h"

using namespace aa;
using namespace aa::agent;

namespace
{
    //==========================================================================
    /** The plugin, in memory. Same three interfaces the parameter tree implements. */
    struct FakeEq final : EqAccess,
                          DynamicsAccess,
                          PluginAccess
    {
        ToolContext context() noexcept { return { *this, *this, *this }; }

        DynamicsState dynamics {};

        DynamicsState readDynamics() const override                   { return dynamics; }
        void          writeDynamics (const DynamicsState& d) override { dynamics = d; }

        BandStates              bands {};
        bool                    bypassed = false;
        std::vector<BandStates> undoStack;
        int                     autoGainCalls = 0;
        BandStates              held {};
        int                     holdCalls     = 0;

        BandStates readBands() const override                     { return bands; }
        void       writeBand (int i, const BandState& s) override  { bands[(size_t) i] = s; }

        bool isBypassed() const override    { return bypassed; }
        void setBypassed (bool b) override  { bypassed = b; }

        void snapshotForUndo() override     { undoStack.push_back (bands); }

        bool undoLastMove() override
        {
            if (undoStack.empty())
                return false;

            bands = undoStack.back();
            undoStack.pop_back();
            return true;
        }

        void holdComparisonState() override { held = bands; ++holdCalls; }

        void applyAutoGain() override { ++autoGainCalls; }

        /** Stands in for the capture buffer: real prompt, real tools, fake ears. */
        bool  audioCaptured = true;
        float postLevelDb   = -20.0f;
        float preLevelDb    = -14.0f;

        AnalysisSnapshot measureAnalysis (bool preChain) const override
        {
            AnalysisSnapshot snapshot;
            snapshot.hasAudio = audioCaptured;

            if (! audioCaptured)
                return snapshot;

            snapshot.averageDb.fill (preChain ? preLevelDb : postLevelDb);
            snapshot.peakDb  .fill ((preChain ? preLevelDb : postLevelDb) + 6.0f);
            snapshot.capturedSeconds     = 10.0f;
            snapshot.isLive              = true;
            snapshot.crestDb             = 12.0f;
            snapshot.loudnessLufs        = -14.0f;
            snapshot.transientsPerSecond = 4.0f;

            return snapshot;
        }
    };

    //==========================================================================
    const char* shapeName (dsp::BandType type)
    {
        switch (type)
        {
            case dsp::BandType::bell:      return "bell";
            case dsp::BandType::lowShelf:  return "low shelf";
            case dsp::BandType::highShelf: return "high shelf";
            case dsp::BandType::highPass:  return "high pass";
            case dsp::BandType::lowPass:   return "low pass";
            case dsp::BandType::notch:     return "notch";
            default:                       return "?";
        }
    }

    void printBands (const BandStates& bands)
    {
        bool any = false;

        for (size_t i = 0; i < bands.size(); ++i)
        {
            const auto& band = bands[i];

            if (! band.enabled)
                continue;

            any = true;
            std::printf ("    band %d  %-11s %8.0f Hz  %+6.2f dB  Q %.2f\n",
                         (int) i + 1, shapeName (band.type), band.frequencyHz, band.gainDb, band.q);
        }

        if (! any)
            std::printf ("    (flat — no bands active)\n");
    }

    void printTranscript (const Transcript& transcript)
    {
        for (const auto& turn : transcript)
        {
            for (const auto& block : turn.content)
            {
                switch (block.type)
                {
                    case ContentBlock::Type::text:
                        if (block.text.isNotEmpty())
                            std::printf ("  %s %s\n",
                                         turn.role == Role::user ? "you >" : "     ",
                                         block.text.replace ("\n", "\n        ").toRawUTF8());
                        break;

                    case ContentBlock::Type::toolUse:
                        std::printf ("     → %s %s\n",
                                     block.toolName.toRawUTF8(),
                                     juce::JSON::toString (block.input, true).toRawUTF8());
                        break;

                    case ContentBlock::Type::toolResult:
                        std::printf ("     %s %s\n",
                                     block.isError ? "!" : " ",
                                     block.text.replace ("\n", "\n         ").toRawUTF8());
                        break;
                }
            }
        }
    }

    //==========================================================================
    juce::String argumentValue (const juce::StringArray& args, const juce::String& name,
                                const juce::String& fallback = {})
    {
        const auto index = args.indexOf (name);

        if (index >= 0 && index + 1 < args.size())
            return args[index + 1];

        return fallback;
    }

    void printUsage()
    {
        std::printf (
            "ChatProbe — one chat turn against a fake EQ.\n\n"
            "  --prompt <text>     what to ask (required unless --list-providers)\n"
            "  --provider <id>     anthropic | openai | deepseek | qwen | ollama | custom\n"
            "  --model <id>        overrides the provider default\n"
            "  --base-url <url>    overrides the provider default endpoint\n"
            "  --track <text>      what is on the track\n"
            "  --key <key>         save a key for this provider, then use it\n"
            "  --dry-run           print the request body and exit; no key, no network\n"
            "  --timeout <sec>     how long to wait for a reply (default 120)\n"
            "  --list-providers    show providers and their defaults\n\n"
            "The key store is shared with the plugin, so a key set in the plugin's\n"
            "settings is picked up here, and --key writes to that same store.\n");
    }
}

//==============================================================================
int main (int argc, char* argv[])
{
    juce::ScopedJuceInitialiser_GUI juceInitialiser;

    juce::StringArray args;

    for (int i = 1; i < argc; ++i)
        args.add (juce::String::fromUTF8 (argv[i]));

    if (args.isEmpty() || args.contains ("--help") || args.contains ("-h"))
    {
        printUsage();
        return 0;
    }

    if (args.contains ("--list-providers"))
    {
        std::printf ("%-10s %-24s %-22s %s\n", "id", "name", "default model", "key");

        for (const auto& info : allProviders())
            std::printf ("%-10s %-24s %-22s %s\n",
                         info.id, info.displayName,
                         juce::String (info.defaultModel).isEmpty() ? "-" : info.defaultModel,
                         info.requiresKey ? "required" : "not needed");

        return 0;
    }

    const auto prompt = argumentValue (args, "--prompt");

    if (prompt.isEmpty())
    {
        std::printf ("Nothing to ask. Pass --prompt \"...\".\n\n");
        printUsage();
        return 1;
    }

    const auto dryRun   = args.contains ("--dry-run");
    const auto provider = providerFromId (argumentValue (args, "--provider", "anthropic"));
    const auto track    = argumentValue (args, "--track");

    FakeEq    eq;
    ChatAgent agent (eq.context());

    agent.setProvider (provider);
    agent.setTrackDescription (track);

    if (const auto model = argumentValue (args, "--model"); model.isNotEmpty())
        agent.setModel (model);

    if (const auto baseUrl = argumentValue (args, "--base-url"); baseUrl.isNotEmpty())
        agent.setBaseUrl (baseUrl);

    if (const auto key = argumentValue (args, "--key"); key.isNotEmpty())
    {
        agent.keys().set (provider, key);
        std::printf ("Saved a key for %s to the shared key store.\n\n",
                     providerInfo (provider).displayName);
    }

    LlmRequest endpointProbe;
    endpointProbe.provider = provider;
    endpointProbe.baseUrl  = agent.getBaseUrl();

    std::printf ("provider  %s\n", providerInfo (provider).displayName);
    std::printf ("model     %s\n", agent.getModel().toRawUTF8());
    std::printf ("endpoint  %s\n\n", resolveEndpoint (endpointProbe).toRawUTF8());

    //--- dry run: show the bytes, send nothing --------------------------------
    if (dryRun)
    {
        LlmRequest request;
        request.provider     = provider;
        request.baseUrl      = agent.getBaseUrl();
        // Redacted, but only present if a key actually would be — otherwise the dry
        // run would show an Authorization header that a real request never sends.
        request.apiKey       = agent.keys().get (provider).isNotEmpty()
                             ? juce::String ("REDACTED") : juce::String();
        request.model        = agent.getModel();
        request.systemPrompt = systemPrompt();
        request.tools        = toolDefinitions();
        request.fastMode     = agent.getFastMode() && providerInfo (provider).supportsAnthropicExtras;

        auto turn = Turn::userText (prompt);
        turn.content.insert (turn.content.begin(),
                             ContentBlock::makeText (turnContext (eq.context(), track)));
        request.transcript = { turn };

        const auto body = LlmClient::buildRequestBody (request);

        std::printf ("--- headers ---\n%s\n\n", LlmClient::buildHeaders (request).toRawUTF8());
        std::printf ("--- body (%d bytes) ---\n%s\n", body.length(), body.toRawUTF8());
        return 0;
    }

    //--- a real turn ----------------------------------------------------------
    if (! agent.isReady())
    {
        std::printf ("No key for %s. Pass --key, or set one in the plugin's settings.\n",
                     providerInfo (provider).displayName);
        return 1;
    }

    std::printf ("before\n");
    printBands (eq.bands);
    std::printf ("\nasking: %s\n\n", prompt.toRawUTF8());

    agent.send (prompt);

    /*
        The client answers on the message thread, so the loop has to be pumped by
        hand here — in the plugin the host does this for us.
    */
    const auto timeoutSeconds = argumentValue (args, "--timeout", "120").getIntValue();
    const auto deadline       = std::chrono::steady_clock::now()
                              + std::chrono::seconds (juce::jmax (5, timeoutSeconds));

    while (agent.getStatus() == ChatAgent::Status::waiting)
    {
        if (std::chrono::steady_clock::now() > deadline)
        {
            std::printf ("Timed out waiting for a reply.\n");
            agent.cancel();
            return 1;
        }

        juce::MessageManager::getInstance()->runDispatchLoopUntil (100);
    }

    std::printf ("transcript\n");
    printTranscript (agent.getTranscript());

    std::printf ("\nafter\n");
    printBands (eq.bands);

    const auto usage = agent.getUsage();
    std::printf ("\nusage     %d in, %d out", usage.inputTokens, usage.outputTokens);

    if (usage.cacheReadTokens > 0)
        std::printf (", %d cached", usage.cacheReadTokens);

    if (usage.costKnown)
        std::printf ("  ~$%.4f\n", usage.estimatedCostUsd);
    else
        std::printf ("  (cost not estimated for this provider)\n");

    std::printf ("auto gain applied %d time(s), %d undo snapshot(s)\n",
                 eq.autoGainCalls, (int) eq.undoStack.size());

    if (agent.getStatus() == ChatAgent::Status::failed)
    {
        std::printf ("\nFAILED: %s\n", agent.lastError().toRawUTF8());
        return 1;
    }

    return 0;
}
