#include "OpenAiWire.h"

namespace aa::agent
{

namespace
{
    /* Same reasoning as the Anthropic side: a cap, not a target.

       Note this is `max_tokens` rather than `max_completion_tokens`. OpenAI's
       reasoning models want the latter, but every OpenAI-compatible server we
       actually target here — DeepSeek, DashScope, Ollama — accepts the former, and
       the older name is the one that works in more places. */
    constexpr int maxTokens = 16000;

    juce::DynamicObject* newObject (juce::var& holder)
    {
        auto* object = new juce::DynamicObject();
        holder = juce::var (object);
        return object;
    }

    juce::String joinedText (const Turn& turn)
    {
        juce::StringArray parts;

        for (const auto& block : turn.content)
            if (block.type == ContentBlock::Type::text && block.text.isNotEmpty())
                parts.add (block.text);

        return parts.joinIntoString ("\n\n");
    }

    void addToolCalls (juce::DynamicObject& message, const Turn& turn)
    {
        juce::Array<juce::var> calls;

        for (const auto& block : turn.content)
        {
            if (block.type != ContentBlock::Type::toolUse)
                continue;

            juce::var function;
            auto* functionObject = newObject (function);
            functionObject->setProperty ("name", block.toolName);

            // Arguments go over the wire as a string containing JSON, not as an
            // object. This asymmetry is the single easiest thing to get wrong here.
            functionObject->setProperty ("arguments", juce::JSON::toString (block.input));

            juce::var call;
            auto* callObject = newObject (call);
            callObject->setProperty ("id", block.toolUseId);
            callObject->setProperty ("type", "function");
            callObject->setProperty ("function", function);

            calls.add (call);
        }

        if (! calls.isEmpty())
            message.setProperty ("tool_calls", calls);
    }
}

//==============================================================================
juce::var toOpenAiMessages (const Transcript& transcript, const juce::String& systemPrompt)
{
    juce::Array<juce::var> messages;

    if (systemPrompt.isNotEmpty())
    {
        juce::var systemMessage;
        auto* object = newObject (systemMessage);
        object->setProperty ("role", "system");
        object->setProperty ("content", systemPrompt);
        messages.add (systemMessage);
    }

    for (const auto& turn : transcript)
    {
        /*
            Tool results are separate messages here, one per result — the opposite
            of Anthropic, where they all have to share a single user message. A turn
            carrying results is therefore expanded rather than translated.
        */
        for (const auto& block : turn.content)
        {
            if (block.type != ContentBlock::Type::toolResult)
                continue;

            juce::var toolMessage;
            auto* object = newObject (toolMessage);
            object->setProperty ("role", "tool");
            object->setProperty ("tool_call_id", block.toolUseId);

            // There is no is_error flag in this format, so a failure has to be said
            // in words or the model reads it as a successful result.
            object->setProperty ("content", block.isError ? "Error: " + block.text
                                                          : block.text);

            messages.add (toolMessage);
        }

        const auto text = joinedText (turn);
        const bool hasToolCalls = turn.hasToolUse();

        if (text.isEmpty() && ! hasToolCalls)
            continue;

        juce::var message;
        auto* object = newObject (message);
        object->setProperty ("role", turn.role == Role::user ? "user" : "assistant");
        object->setProperty ("content", text);

        if (turn.role != Role::user && hasToolCalls)
            addToolCalls (*object, turn);

        messages.add (message);
    }

    return messages;
}

juce::var toOpenAiTools (const juce::var& anthropicTools)
{
    juce::Array<juce::var> tools;

    if (const auto* source = anthropicTools.getArray())
    {
        for (const auto& toolVar : *source)
        {
            juce::var function;
            auto* functionObject = newObject (function);
            functionObject->setProperty ("name",        toolVar.getProperty ("name", ""));
            functionObject->setProperty ("description", toolVar.getProperty ("description", ""));
            functionObject->setProperty ("parameters",  toolVar.getProperty ("input_schema", {}));

            /*
                `strict` is deliberately not forwarded. OpenAI's strict mode is a
                stronger promise than Anthropic's — it additionally requires every
                property to appear in `required`, so a schema with an optional field
                is rejected outright rather than merely unvalidated. Several
                compatible servers ignore the flag entirely as well.

                Nothing is lost: executeTool validates its inputs, and the values are
                clamped again at the DSP boundary. Three layers, and this is the one
                we can least rely on.
            */

            juce::var tool;
            auto* toolObject = newObject (tool);
            toolObject->setProperty ("type", "function");
            toolObject->setProperty ("function", function);

            tools.add (tool);
        }
    }

    return tools;
}

//==============================================================================
juce::String buildOpenAiBody (const LlmRequest& request)
{
    juce::var body;
    auto* object = newObject (body);

    object->setProperty ("model", request.model);
    object->setProperty ("max_tokens", maxTokens);
    object->setProperty ("messages", toOpenAiMessages (request.transcript, request.systemPrompt));

    const auto tools = toOpenAiTools (request.tools);

    if (const auto* array = tools.getArray(); array != nullptr && ! array->isEmpty())
        object->setProperty ("tools", tools);

    // No cache_control, no output_config, no fallbacks, no speed: those are
    // Anthropic features. Caching on this wire, where it exists at all, is
    // automatic and reported after the fact.

    return juce::JSON::toString (body);
}

juce::String openAiHeaders (const LlmRequest& request)
{
    juce::String headers;
    headers << "content-type: application/json";

    // A local Ollama has no key and rejects nothing; sending an empty bearer token
    // is worse than sending no header at all.
    if (request.apiKey.isNotEmpty())
        headers << "\r\nAuthorization: Bearer " << request.apiKey;

    return headers;
}

//==============================================================================
Response parseOpenAiResponse (int httpStatus, const juce::String& body)
{
    Response response;

    const auto parsed = juce::JSON::parse (body);

    // Most servers return {"error": {"message": ...}}, but some - Ollama among
    // them - return {"error": "..."} as a bare string. Accept both.
    const auto errorVar = parsed.getProperty ("error", {});
    const auto apiMessage = errorVar.isObject() ? errorVar.getProperty ("message", {}).toString()
                                                : errorVar.toString();

    if (httpStatus == 0)
    {
        response.errorMessage = "Could not reach the API endpoint. Check the URL in settings, "
                                "your internet connection, and - for a local model - that the "
                                "server is actually running.";
        response.retryable    = true;
        return response;
    }

    if (httpStatus != 200)
    {
        response.retryable = httpStatus == 429 || httpStatus >= 500;

        if (httpStatus == 401)
            response.errorMessage = "That API key was rejected. Check it in settings.";
        else if (httpStatus == 403)
            response.errorMessage = "That API key does not have permission to use this model.";
        else if (httpStatus == 404)
            response.errorMessage = apiMessage.isNotEmpty()
                                  ? apiMessage
                                  : "The endpoint or model was not found. Check both in settings.";
        else if (httpStatus == 429)
            response.errorMessage = "Rate limited by the API - try again in a moment.";
        else if (apiMessage.isNotEmpty())
            response.errorMessage = apiMessage;
        else
            response.errorMessage = "The API returned HTTP " + juce::String (httpStatus) + ".";

        return response;
    }

    if (! parsed.isObject())
    {
        response.errorMessage = "The API returned a response that could not be parsed.";
        return response;
    }

    response.model = parsed.getProperty ("model", "").toString();

    /*
        prompt_tokens already includes anything served from cache, where Anthropic
        reports the two separately and ChatAgent prices them at different rates.
        Subtracting here keeps the accounting comparable across providers instead of
        double-charging every cached token.
    */
    const auto usage       = parsed.getProperty ("usage", {});
    const auto promptTokens = static_cast<int> (usage.getProperty ("prompt_tokens", 0));
    const auto cachedTokens = static_cast<int> (usage.getProperty ("prompt_tokens_details", {})
                                                     .getProperty ("cached_tokens", 0));

    response.cacheReadTokens = juce::jlimit (0, promptTokens, cachedTokens);
    response.inputTokens     = promptTokens - response.cacheReadTokens;
    response.outputTokens    = static_cast<int> (usage.getProperty ("completion_tokens", 0));

    const auto* choices = parsed.getProperty ("choices", {}).getArray();

    if (choices == nullptr || choices->isEmpty())
    {
        response.errorMessage = "The API returned no choices.";
        return response;
    }

    const auto choice  = choices->getFirst();
    const auto message = choice.getProperty ("message", {});

    const auto finishReason = choice.getProperty ("finish_reason", "").toString();

    // Normalise onto the vocabulary the rest of the agent already speaks.
    if (finishReason == "tool_calls")     response.stopReason = "tool_use";
    else if (finishReason == "length")    response.stopReason = "max_tokens";
    else if (finishReason == "stop")      response.stopReason = "end_turn";
    else if (finishReason == "content_filter") response.stopReason = "refusal";
    else                                  response.stopReason = finishReason;

    const auto text = message.getProperty ("content", "").toString();

    if (text.isNotEmpty())
        response.content.push_back (ContentBlock::makeText (text));

    if (const auto* calls = message.getProperty ("tool_calls", {}).getArray())
    {
        for (const auto& callVar : *calls)
        {
            const auto function = callVar.getProperty ("function", {});

            /*
                Arguments are a JSON string, so they need a second parse. A model
                that emits malformed JSON here leaves us with a void var: rather
                than dropping the call, it is passed on so executeTool can answer
                with an error the model gets a chance to correct.
            */
            const auto arguments = juce::JSON::parse (function.getProperty ("arguments", "").toString());

            response.content.push_back (ContentBlock::makeToolUse (callVar.getProperty ("id", "").toString(),
                                                                   function.getProperty ("name", "").toString(),
                                                                   arguments));
        }

        // Some servers report finish_reason "stop" even when they emitted tool
        // calls. Trust the calls over the label, or the loop ends a turn early and
        // the move never happens.
        if (! calls->isEmpty())
            response.stopReason = "tool_use";
    }

    if (response.stopReason == "refusal")
    {
        response.errorMessage = "The model declined that request.";
        return response;
    }

    response.ok = true;

    return response;
}

} // namespace aa::agent
