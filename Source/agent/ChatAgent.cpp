#include "ChatAgent.h"

namespace aa::agent
{

namespace
{
    /*
        Per-million-token rates. The user pays for their own inference, so the
        running total is a feature rather than a footnote — but it is an estimate:
        the authority is the Anthropic console, and these numbers go stale the day
        pricing changes.

        Cache reads are 0.1x the input rate and cache writes 1.25x, which is the
        five-minute TTL we get by not asking for the one-hour one.
    */
    struct Pricing
    {
        double inputPerMTok  = 5.0;
        double outputPerMTok = 25.0;

        /** False when we are guessing rather than quoting. */
        bool   known         = true;
    };

    constexpr double cacheReadMultiplier  = 0.1;
    constexpr double cacheWriteMultiplier = 1.25;

    Pricing pricingFor (Provider provider, const juce::String& model, bool fastMode)
    {
        /*
            Rates are only carried for providers whose published prices we actually
            know. Everywhere else the honest answer is "we are not going to pretend":
            the token counts are still exact, and the UI can say the cost is not
            estimated rather than showing a confident wrong number that the user
            might budget against.

            Ollama is the one provider where zero is a fact rather than an absence —
            the inference runs on the user's own machine.
        */
        if (provider == Provider::ollama)
            return { 0.0, 0.0, true };

        if (provider != Provider::anthropic)
            return { 0.0, 0.0, false };

        // Fast mode is the same model at premium rates, so it is a property of the
        // request rather than of the model id.
        if (model == "claude-opus-5")
            return fastMode ? Pricing { 10.0, 50.0 } : Pricing { 5.0, 25.0 };

        if (model == "claude-sonnet-5")  return { 3.0,  15.0 };
        if (model == "claude-haiku-4-5") return { 1.0,   5.0 };

        // Unknown Anthropic model: assume Opus 5 rates rather than report zero, so
        // an unfamiliar id shows a plausible cost instead of a free lunch.
        return {};
    }

    bool isToolResultTurn (const Turn& turn)
    {
        for (const auto& block : turn.content)
            if (block.type == ContentBlock::Type::toolResult)
                return true;

        return false;
    }
}

//==============================================================================
ChatAgent::ChatAgent (ToolContext toolContext)
    : tools (toolContext)
{
}

ChatAgent::~ChatAgent()
{
    // Drop any turn in flight before our members start being destroyed: the
    // callback below captures this.
    client.cancel();
}

//==============================================================================
void ChatAgent::send (const juce::String& userText)
{
    const auto trimmed = userText.trim();

    if (trimmed.isEmpty() || status == Status::waiting)
        return;

    errorMessage.clear();
    toolRounds = 0;
    wrappingUp = false;

    transcript.push_back (Turn::userText (trimmed));

    status = Status::waiting;
    sendChangeMessage();

    runTurn();
}

void ChatAgent::cancel()
{
    client.cancel();

    if (status == Status::waiting)
    {
        status = Status::idle;
        sendChangeMessage();
    }
}

void ChatAgent::clearTranscript()
{
    cancel();

    transcript.clear();
    toolRounds = 0;
    wrappingUp = false;
    errorMessage.clear();
    status = Status::idle;

    sendChangeMessage();
}

void ChatAgent::setTrackDescription (const juce::String& text)
{
    trackDescription = text;
}

void ChatAgent::setProvider (Provider newProvider)
{
    if (newProvider == provider)
        return;

    // A turn in flight belongs to the old provider; letting it land after the
    // switch would bill and attribute it to the new one.
    cancel();

    provider = newProvider;

    /*
        Model and endpoint reset to the new provider's defaults. Carrying them over
        cannot work - "claude-opus-5" means nothing to Ollama - and silently keeping
        a stale value produces a 404 that reads like a bug rather than a setting.
    */
    const auto& info = providerInfo (provider);

    model   = info.defaultModel;
    baseUrl = {};

    sendChangeMessage();
}

void ChatAgent::setBaseUrl (const juce::String& url)
{
    baseUrl = url.trim();
}

void ChatAgent::setModel (const juce::String& modelId)
{
    if (modelId.isNotEmpty())
        model = modelId;
}

void ChatAgent::setTransport (Transport newTransport)
{
    transport = std::move (newTransport);
}

//==============================================================================
void ChatAgent::runTurn()
{
    const auto& info = providerInfo (provider);

    if (! keyStore.isUsable (provider))
    {
        const auto where = ApiKeyStore::consoleUrl (provider);

        fail (juce::String ("No API key set for ") + info.displayName + ". Add one in settings"
                  + (where.isNotEmpty() ? " - get a key at " + where : juce::String())
                  + ".");
        return;
    }

    LlmRequest request;
    request.provider     = provider;
    request.baseUrl      = baseUrl;
    request.apiKey       = keyStore.get (provider);
    request.model        = model;
    request.systemPrompt = systemPrompt();
    request.transcript   = buildMessages();

    /*
        Left empty on the wrap-up request, and both wires omit the field rather
        than sending an empty array. It costs one cache write - tools are the first
        block of the cached prefix - which is the price of one request per capped
        turn, and cheaper than the round it replaces.
    */
    if (! wrappingUp)
        request.tools = toolDefinitions();

    // Fast mode is an Anthropic feature; sending it elsewhere is meaningless at
    // best and a 400 at worst.
    request.fastMode     = fastMode && info.supportsAnthropicExtras;

    status = Status::waiting;

    // Safe to capture this: the client is our own member, and our destructor
    // cancels it before anything can come back.
    auto onReply = [this] (Response response)
    {
        handleResponse (std::move (response));
    };

    // A scripted transport may answer synchronously, so nothing below this call
    // may assume the turn is still in flight when it returns.
    const auto accepted = transport ? transport (std::move (request), std::move (onReply))
                                    : client.send (std::move (request), std::move (onReply));

    if (! accepted)
        fail ("A request is already in flight.");
}

Transcript ChatAgent::buildMessages() const
{
    auto forRequest = transcript;

    /*
        The volatile context — the current curve, what the user says is on the
        track — is injected into the last plain-text user turn rather than stored
        in the transcript. Storing it would freeze stale settings into the history
        and put them on screen; injecting it means the model always sees the curve
        as it is now, including moves the user made with the mouse between turns.

        Nothing below the system block is cached, so rewriting a message costs no
        cache hits.

        Mid-tool-round the last user turn holds tool results, and those already say
        what changed, so it is left alone.
    */
    for (auto turn = forRequest.rbegin(); turn != forRequest.rend(); ++turn)
    {
        if (turn->role != Role::user)
            continue;

        if (! isToolResultTurn (*turn))
        {
            const auto context = turnContext (tools, trackDescription);

            if (context.isNotEmpty())
                turn->content.insert (turn->content.begin(), ContentBlock::makeText (context));
        }

        break;
    }

    return forRequest;
}

void ChatAgent::handleResponse (Response response)
{
    if (! response.ok)
    {
        fail (response.errorMessage);
        return;
    }

    accumulate (response);

    /*
        A refusal arrives as HTTP 200 with nothing usable in content. We send
        fallbacks: "default", so the server has already re-run this on a fallback
        model — reaching here means that declined too, and the honest thing is to
        say so rather than show an empty reply.
    */
    if (response.stopReason == "refusal")
    {
        fail ("The model declined to answer that.");
        return;
    }

    transcript.push_back (response.asAssistantTurn());

    if (! response.wantsToolUse())
    {
        status = Status::idle;
        sendChangeMessage();
        return;
    }

    if (wrappingUp)
    {
        /*
            The wrap-up request went out with no tools at all, so a tool_use coming
            back is the provider ignoring the omission. Nothing further to try.
        */
        closeUnansweredToolCalls (response, "Stopped: no tools are available.");
        fail ("The agent kept calling tools after they were withdrawn.");
        return;
    }

    if (++toolRounds > maximumToolRounds)
    {
        requestWrapUp (response);
        return;
    }

    /*
        Every result goes back in a single user message. Splitting them across
        several messages is accepted by the API but trains the model out of making
        parallel calls, which we want it to keep doing.

        Undo snapshotting and auto gain live inside executeTool, so a move is
        already one revertable gesture by the time we get here.
    */
    Turn results;
    results.role = Role::user;

    for (const auto& block : response.content)
    {
        if (block.type != ContentBlock::Type::toolUse)
            continue;

        const auto result = executeTool (block.toolName, block.input, tools);

        results.content.push_back (ContentBlock::makeToolResult (block.toolUseId,
                                                                 result.content,
                                                                 result.isError,
                                                                 result.chipLabel));
    }

    if (results.content.empty())
    {
        // stop_reason said tool_use but no tool_use block came with it. Replying
        // with an empty user turn would be a 400, so stop here instead.
        status = Status::idle;
        sendChangeMessage();
        return;
    }

    transcript.push_back (std::move (results));

    // Broadcast before the next request so the panel shows the move and the curve
    // redraws while the model is still writing its sentence.
    sendChangeMessage();

    runTurn();
}

void ChatAgent::accumulate (const Response& response)
{
    usage.inputTokens         += response.inputTokens;
    usage.outputTokens        += response.outputTokens;
    usage.cacheReadTokens     += response.cacheReadTokens;
    usage.cacheCreationTokens += response.cacheCreationTokens;

    // Price the turn against whichever model actually answered: an Anthropic
    // server-side fallback can change it mid-call, and billing follows the model
    // that did the work.
    const auto pricing = pricingFor (provider,
                                     response.model.isNotEmpty() ? response.model : model,
                                     fastMode);

    usage.costKnown = usage.costKnown && pricing.known;

    constexpr double perMillion = 1.0e-6;

    usage.estimatedCostUsd += perMillion
                            * (response.inputTokens         * pricing.inputPerMTok
                             + response.outputTokens        * pricing.outputPerMTok
                             + response.cacheReadTokens     * pricing.inputPerMTok * cacheReadMultiplier
                             + response.cacheCreationTokens * pricing.inputPerMTok * cacheWriteMultiplier);
}

void ChatAgent::closeUnansweredToolCalls (const Response& response, const juce::String& reason)
{
    Turn results;
    results.role = Role::user;

    for (const auto& block : response.content)
        if (block.type == ContentBlock::Type::toolUse)
            results.content.push_back (ContentBlock::makeToolResult (block.toolUseId, reason, true, {}));

    if (! results.content.empty())
        transcript.push_back (std::move (results));
}

void ChatAgent::requestWrapUp (const Response& response)
{
    /*
        The round cap used to fail the turn outright, and that was the wrong
        ending. By the time it is reached the moves have already been applied to
        the parameter tree - executeTool does that as it goes - so failing showed
        the user an error over an EQ curve that had just moved. The plugin had done
        the work and then refused to say what it was.

        Nothing has gone wrong at this point. The model is iterating, which is what
        it was asked to do; it has simply run out of budget for it. So take the
        tools away and ask for the sentence: the model can see its own tool results
        in the transcript and knows perfectly well what it did.

        The assistant turn above carries tool_use blocks, and both wires reject a
        conversation in which one is never answered - getStateInformation saves that
        shape too, so a reopened project would stay broken. Closing them is what
        makes the wrap-up request legal, and the reason doubles as the instruction.
    */
    closeUnansweredToolCalls (response,
                              "Stopped after " + juce::String (maximumToolRounds)
                                  + " rounds of tool calls. No further tool calls are possible. "
                                    "Reply to the user now, describing the moves you have already "
                                    "made and saying what you had not finished checking.");

    wrappingUp = true;

    // Show the moves before the model writes about them, the same way a normal
    // round does.
    sendChangeMessage();

    runTurn();
}

void ChatAgent::fail (const juce::String& message)
{
    errorMessage = message;
    status       = Status::failed;

    sendChangeMessage();
}

//==============================================================================
juce::var ChatAgent::toState() const
{
    juce::var state;
    auto* object = newObject (state);

    object->setProperty ("transcript",       toStateJson (transcript));
    object->setProperty ("trackDescription", trackDescription);
    object->setProperty ("provider",         providerInfo (provider).id);
    object->setProperty ("baseUrl",          baseUrl);
    object->setProperty ("model",            model);
    object->setProperty ("fastMode",         fastMode);

    // Usage rides along so the running total survives closing and reopening the
    // window, rather than resetting every time the editor is rebuilt.
    juce::var usageState;
    auto* usageObject = newObject (usageState);
    usageObject->setProperty ("inputTokens",         usage.inputTokens);
    usageObject->setProperty ("outputTokens",        usage.outputTokens);
    usageObject->setProperty ("cacheReadTokens",     usage.cacheReadTokens);
    usageObject->setProperty ("cacheCreationTokens", usage.cacheCreationTokens);
    usageObject->setProperty ("estimatedCostUsd",    usage.estimatedCostUsd);
    usageObject->setProperty ("costKnown",           usage.costKnown);
    object->setProperty ("usage", usageState);

    // No API key here, deliberately. See ApiKeyStore.h — this goes into the DAW
    // project file, and project files get sent to other people.

    return state;
}

void ChatAgent::fromState (const juce::var& state)
{
    if (! state.isObject())
        return;

    cancel();

    transcript       = transcriptFromStateJson (state["transcript"]);
    trackDescription = state["trackDescription"].toString();

    // Restored before the model, since setProvider() would otherwise overwrite it
    // with the provider default.
    const auto savedProvider = state["provider"].toString();

    if (savedProvider.isNotEmpty())
        provider = providerFromId (savedProvider);

    baseUrl = state["baseUrl"].toString().trim();

    const auto savedModel = state["model"].toString();

    if (savedModel.isNotEmpty())
        model = savedModel;

    fastMode = static_cast<bool> (state["fastMode"]);

    const auto savedUsage = state["usage"];

    if (savedUsage.isObject())
    {
        usage.inputTokens         = static_cast<int> (savedUsage["inputTokens"]);
        usage.outputTokens        = static_cast<int> (savedUsage["outputTokens"]);
        usage.cacheReadTokens     = static_cast<int> (savedUsage["cacheReadTokens"]);
        usage.cacheCreationTokens = static_cast<int> (savedUsage["cacheCreationTokens"]);
        usage.estimatedCostUsd    = static_cast<double> (savedUsage["estimatedCostUsd"]);

        // Absent in sessions saved before multi-provider, where every turn was
        // Anthropic and therefore priced.
        usage.costKnown = savedUsage.hasProperty ("costKnown")
                        ? static_cast<bool> (savedUsage["costKnown"])
                        : true;
    }

    toolRounds = 0;
    wrappingUp = false;
    status     = Status::idle;
    errorMessage.clear();

    sendChangeMessage();
}

} // namespace aa::agent
