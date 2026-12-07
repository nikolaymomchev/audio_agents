#include "AnthropicWire.h"

namespace aa::agent
{

namespace
{
    constexpr const char* apiVersion = "2023-06-01";

    /* Opus 5 can decline a request outright: HTTP 200 with stop_reason "refusal"
       and nothing usable in content. Sending fallbacks means a decline is re-run on
       a fallback model inside the same call instead of coming back empty. "default"
       routes by category, so there is no model list to maintain. */
    constexpr const char* fallbackBeta = "server-side-fallback-2026-07-01";
    constexpr const char* fastModeBeta = "fast-mode-2026-02-01";

    /* A cap, not a target: our replies are a sentence and a tool call. Lowballing it
       truncates mid-thought and costs a whole retry. */
    constexpr int maxTokens = 16000;

    /*
        Server-side refusal fallbacks are an Opus-5-family feature, not an Anthropic
        one. Sending the parameter to Sonnet 5 is a hard 400 — "does not support the
        fallbacks parameter" — so it is gated on the model rather than on the
        provider. The same gate covers the beta header, since asking for a beta we
        are not using is pointless.
    */
    bool supportsServerSideFallbacks (const juce::String& model)
    {
        return model.startsWith ("claude-opus-5")
            || model.startsWith ("claude-fable-5")
            || model.startsWith ("claude-mythos-5");
    }
}

//==============================================================================
static juce::var toAnthropicMessages (const Turn& turn)
{
    juce::Array<juce::var> blocks;

    // The state format and this one are the same object bar the chip label, so
    // they share one codec - see toVar in Message.cpp.
    for (const auto& block : turn.content)
        blocks.add (toVar (block, false));

    juce::var turnVar;
    auto* turnObject = newObject (turnVar);
    turnObject->setProperty ("role", roleName (turn.role));
    turnObject->setProperty ("content", blocks);

    return turnVar;
}

juce::var toAnthropicMessages (const Transcript& transcript)
{
    juce::Array<juce::var> turns;

    for (const auto& turn : transcript)
        turns.add (toAnthropicMessages (turn));

    /*
        Breakpoints on the last two assistant turns, so the history is read from
        cache rather than re-sent.

        The volatile context is injected into the last user turn and gone again
        from the next request, so a breakpoint there writes a prefix no later
        request contains. The turn before it, the model's own last reply, is the
        same bytes in this request and the next: a breakpoint on it writes exactly
        the prefix the next request (and the next tool round) will ask for. The
        server looks back twenty blocks from a breakpoint for the longest cached
        prefix, and a long tool round can push the previous reply past that, so
        the turn before carries one too. With the system block that is three of
        the four allowed.

        Thinking blocks are never stored (see parseAnthropicResponse), so the
        last block is text or tool_use, both of which may carry a breakpoint.
    */
    int marked = 0;

    for (int i = turns.size() - 1; i >= 0 && marked < 2; --i)
    {
        if (transcript[(size_t) i].role != Role::assistant)
            continue;

        auto* content = turns.getReference (i).getProperty ("content", {}).getArray();

        if (content == nullptr || content->isEmpty())
            continue;

        juce::var cacheControl;
        newObject (cacheControl)->setProperty ("type", "ephemeral");
        content->getReference (content->size() - 1).getDynamicObject()->setProperty ("cache_control", cacheControl);
        ++marked;
    }

    return turns;
}

//==============================================================================
juce::String buildAnthropicBody (const LlmRequest& request)
{
    juce::var body;
    auto* object = newObject (body);

    object->setProperty ("model", request.model);
    object->setProperty ("max_tokens", maxTokens);

    /*
        The system prompt is a single block carrying a cache breakpoint. Render
        order is tools -> system -> messages, so tools and system form the stable
        cacheable prefix; the history after it is cached by the breakpoints
        toAnthropicMessages puts on the last assistant turns.

        Nothing in here may vary per turn. One timestamp in the system prompt would
        silently invalidate the cache on every request, and the only symptom would
        be the bill.
    */
    if (request.systemPrompt.isNotEmpty())
    {
        juce::var systemBlock;
        auto* systemObject = newObject (systemBlock);
        systemObject->setProperty ("type", "text");
        systemObject->setProperty ("text", request.systemPrompt);

        juce::var cacheControl;
        newObject (cacheControl)->setProperty ("type", "ephemeral");
        systemObject->setProperty ("cache_control", cacheControl);

        juce::Array<juce::var> systemBlocks;
        systemBlocks.add (systemBlock);
        object->setProperty ("system", systemBlocks);
    }

    if (request.tools.isArray())
    {
        object->setProperty ("tools", request.tools);

        // The wrap-up: the tools stay in the cached prefix, the model may not
        // call them.
        if (request.noToolCalls)
        {
            juce::var choice;
            newObject (choice)->setProperty ("type", "none");
            object->setProperty ("tool_choice", choice);
        }
    }

    object->setProperty ("messages", toAnthropicMessages (request.transcript));

    // Low effort: the moves are small decisions over a short table, and the
    // turn's latency is what the user waits on. Inside output_config, not at the
    // top level.
    juce::var outputConfig;
    newObject (outputConfig)->setProperty ("effort", "low");
    object->setProperty ("output_config", outputConfig);

    // Thinking is on by default on Opus 5 and adaptive is what we want, so the
    // parameter is deliberately absent. budget_tokens is gone and would 400.

    if (supportsServerSideFallbacks (request.model))
        object->setProperty ("fallbacks", "default");

    if (request.fastMode)
        object->setProperty ("speed", "fast");

    return juce::JSON::toString (body);
}

juce::String anthropicHeaders (const LlmRequest& request)
{
    // The key goes in a header and nowhere else. It is never logged, never put in
    // the URL, and never written into plugin state.
    juce::StringArray betas;

    if (supportsServerSideFallbacks (request.model))
        betas.add (fallbackBeta);

    if (request.fastMode)
        betas.add (fastModeBeta);

    juce::String headers;
    headers << "content-type: application/json\r\n"
            << "x-api-key: " << request.apiKey << "\r\n"
            << "anthropic-version: " << apiVersion;

    if (! betas.isEmpty())
        headers << "\r\nanthropic-beta: " << betas.joinIntoString (",");

    return headers;
}

//==============================================================================
Response parseAnthropicResponse (int httpStatus, const juce::String& body)
{
    Response response;

    const auto parsed = juce::JSON::parse (body);

    // The API returns its own error object with a usable message; prefer it to
    // anything we could invent from the status code alone.
    const auto apiMessage = parsed.getProperty ("error", {}).getProperty ("message", {}).toString();

    const HttpErrorText errorText
    {
        "Could not reach api.anthropic.com. Check your internet connection.",
        "That API key does not have permission to use the Messages API.",
        {}
    };

    if (applyHttpError (response, httpStatus, apiMessage, errorText))
        return response;

    if (! parsed.isObject())
    {
        response.errorMessage = "The API returned a response that could not be parsed.";
        return response;
    }

    response.stopReason = parsed.getProperty ("stop_reason", "").toString();
    response.model      = parsed.getProperty ("model", "").toString();

    const auto usage = parsed.getProperty ("usage", {});
    response.inputTokens         = static_cast<int> (usage.getProperty ("input_tokens", 0));
    response.outputTokens        = static_cast<int> (usage.getProperty ("output_tokens", 0));
    response.cacheReadTokens     = static_cast<int> (usage.getProperty ("cache_read_input_tokens", 0));
    response.cacheCreationTokens = static_cast<int> (usage.getProperty ("cache_creation_input_tokens", 0));

    if (const auto* blocks = parsed.getProperty ("content", {}).getArray())
    {
        for (const auto& blockVar : *blocks)
        {
            const auto type = blockVar.getProperty ("type", "").toString();

            if (type == "text")
                response.content.push_back (ContentBlock::makeText (blockVar.getProperty ("text", "").toString()));
            else if (type == "tool_use")
                response.content.push_back (ContentBlock::makeToolUse (blockVar.getProperty ("id", "").toString(),
                                                                       blockVar.getProperty ("name", "").toString(),
                                                                       blockVar.getProperty ("input", {})));

            // Thinking blocks are deliberately ignored rather than stored: display
            // defaults to omitted on this model, so there is nothing to show, and
            // echoing them back matters only when continuing on the same model
            // mid-thought, which a one-shot turn never does.
        }
    }

    // A refusal is HTTP 200 with an empty-ish content list, so stop_reason has to be
    // checked before the content is trusted.
    if (response.stopReason == "refusal")
    {
        response.errorMessage = "The model declined that request.";
        return response;
    }

    response.ok = true;

    return response;
}

} // namespace aa::agent
