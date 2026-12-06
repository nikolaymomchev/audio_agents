#include "Message.h"

namespace aa::agent
{

//==============================================================================
ContentBlock ContentBlock::makeText (const juce::String& text)
{
    ContentBlock block;
    block.type = Type::text;
    block.text = text;
    return block;
}

ContentBlock ContentBlock::makeToolUse (const juce::String& id, const juce::String& name, const juce::var& input)
{
    ContentBlock block;
    block.type      = Type::toolUse;
    block.toolUseId = id;
    block.toolName  = name;
    block.input     = input;
    return block;
}

ContentBlock ContentBlock::makeToolResult (const juce::String& toolUseId, const juce::String& result,
                                           bool isError, const juce::String& chipLabel)
{
    ContentBlock block;
    block.type      = Type::toolResult;
    block.toolUseId = toolUseId;
    block.text      = result;
    block.isError   = isError;
    block.chipLabel = chipLabel;
    return block;
}

Turn Turn::userText (const juce::String& text)
{
    Turn turn;
    turn.role = Role::user;
    turn.content.push_back (ContentBlock::makeText (text));
    return turn;
}

bool Turn::hasToolResult() const
{
    for (const auto& block : content)
        if (block.type == ContentBlock::Type::toolResult)
            return true;

    return false;
}

bool Turn::hasToolUse() const
{
    for (const auto& block : content)
        if (block.type == ContentBlock::Type::toolUse)
            return true;

    return false;
}

//==============================================================================
juce::var toVar (const ContentBlock& block, bool includeChipLabel)
{
    juce::var blockVar;
    auto* object = newObject (blockVar);

    switch (block.type)
    {
        case ContentBlock::Type::text:
            object->setProperty ("type", "text");
            object->setProperty ("text", block.text);
            break;

        case ContentBlock::Type::toolUse:
            object->setProperty ("type", "tool_use");
            object->setProperty ("id", block.toolUseId);
            object->setProperty ("name", block.toolName);
            object->setProperty ("input", block.input);
            break;

        case ContentBlock::Type::toolResult:
            object->setProperty ("type", "tool_result");
            object->setProperty ("tool_use_id", block.toolUseId);
            object->setProperty ("content", block.text);

            // Only set is_error when it is true: a failed tool must still come
            // back as a tool_result rather than being dropped, or the model is
            // left waiting for an answer that never arrives.
            if (block.isError)
                object->setProperty ("is_error", true);

            if (includeChipLabel && block.chipLabel.isNotEmpty())
                object->setProperty ("chip", block.chipLabel);
            break;
    }

    return blockVar;
}

ContentBlock blockFromVar (const juce::var& blockVar)
{
    const auto type = blockVar.getProperty ("type", "").toString();

    if (type == "tool_use")
        return ContentBlock::makeToolUse (blockVar.getProperty ("id", "").toString(),
                                          blockVar.getProperty ("name", "").toString(),
                                          blockVar.getProperty ("input", {}));

    if (type == "tool_result")
        return ContentBlock::makeToolResult (blockVar.getProperty ("tool_use_id", "").toString(),
                                             blockVar.getProperty ("content", "").toString(),
                                             static_cast<bool> (blockVar.getProperty ("is_error", false)),
                                             blockVar.getProperty ("chip", "").toString());

    return ContentBlock::makeText (blockVar.getProperty ("text", "").toString());
}

//==============================================================================
juce::var toStateJson (const Transcript& transcript)
{
    /*
        Written out longhand rather than borrowing a provider's request format.
        It happens to look like Anthropic's, which is where the shape came from,
        but a saved session has to survive the user switching providers — and
        tying persistence to one wire format means the day that format changes,
        every project file that ever saved a transcript changes meaning with it.
    */
    juce::Array<juce::var> turns;

    for (const auto& turn : transcript)
    {
        juce::Array<juce::var> blocks;

        for (const auto& block : turn.content)
            blocks.add (toVar (block, true));

        juce::var turnVar;
        auto* turnObject = newObject (turnVar);
        turnObject->setProperty ("role", roleName (turn.role));
        turnObject->setProperty ("content", blocks);

        turns.add (turnVar);
    }

    return turns;
}

Transcript transcriptFromStateJson (const juce::var& state)
{
    Transcript transcript;

    if (const auto* turns = state.getArray())
    {
        for (const auto& turnVar : *turns)
        {
            Turn turn;
            turn.role = roleFromName (turnVar.getProperty ("role", "user").toString());

            if (const auto* blocks = turnVar.getProperty ("content", {}).getArray())
            {
                for (const auto& blockVar : *blocks)
                    turn.content.push_back (blockFromVar (blockVar));
            }

            if (! turn.content.empty())
                transcript.push_back (std::move (turn));
        }
    }

    return transcript;
}

//==============================================================================
Turn Response::asAssistantTurn() const
{
    Turn turn;
    turn.role    = Role::assistant;
    turn.content = content;
    return turn;
}

bool applyHttpError (Response& response, int httpStatus,
                     const juce::String& apiMessage, const HttpErrorText& text)
{
    if (httpStatus == 0)
    {
        response.errorMessage = text.unreachable;
        response.retryable    = true;
        return true;
    }

    if (httpStatus == 200)
        return false;

    // Worth retrying only when the failure is about timing or the server, never
    // when it is about the key or the request.
    response.retryable = httpStatus == 429 || httpStatus >= 500;

    if (httpStatus == 401)
        response.errorMessage = "That API key was rejected. Check it in settings.";
    else if (httpStatus == 403)
        response.errorMessage = text.forbidden;
    else if (httpStatus == 404 && text.notFound.isNotEmpty())
        response.errorMessage = apiMessage.isNotEmpty() ? apiMessage : text.notFound;
    else if (httpStatus == 429)
        response.errorMessage = "Rate limited by the API - try again in a moment.";
    else if (apiMessage.isNotEmpty())
        response.errorMessage = apiMessage;
    else
        response.errorMessage = "The API returned HTTP " + juce::String (httpStatus) + ".";

    return true;
}

juce::String joinTextBlocks (const std::vector<ContentBlock>& blocks)
{
    juce::StringArray parts;

    for (const auto& block : blocks)
        if (block.type == ContentBlock::Type::text && block.text.isNotEmpty())
            parts.add (block.text);

    return parts.joinIntoString ("\n\n");
}

} // namespace aa::agent
