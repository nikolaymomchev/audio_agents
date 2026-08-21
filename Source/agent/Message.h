#pragma once

#include <vector>
#include <juce_core/juce_core.h>

namespace aa::agent
{

/*
    The conversation as data, shaped closely enough to the Messages API wire format
    that serialising it is mechanical.

    The whole transcript is kept, tool_use and tool_result blocks included. "A bit
    less than that" is only answerable if the model can see what it just did, so
    dropping the tool traffic to save tokens would cost the product its main trick.
*/

enum class Role
{
    user,
    assistant
};

struct ContentBlock
{
    enum class Type
    {
        text,
        toolUse,
        toolResult
    };

    Type         type = Type::text;

    juce::String text;              ///< text blocks, and the result payload of a tool_result
    juce::String toolUseId;         ///< tool_use: this call's id. tool_result: the call it answers.
    juce::String toolName;          ///< tool_use only
    juce::var    input;             ///< tool_use only: the arguments object
    bool         isError = false;   ///< tool_result only

    static ContentBlock makeText (const juce::String& text);
    static ContentBlock makeToolUse (const juce::String& id, const juce::String& name, const juce::var& input);
    static ContentBlock makeToolResult (const juce::String& toolUseId, const juce::String& result, bool isError = false);
};

struct Turn
{
    Role                      role = Role::user;
    std::vector<ContentBlock> content;

    static Turn userText (const juce::String& text);

    /** True if this turn asks for at least one tool call. */
    bool hasToolUse() const;
};

using Transcript = std::vector<Turn>;

//==============================================================================
/** One turn as the `messages` array wants it. */
juce::var toRequestJson (const Turn&);

/** The whole transcript as the `messages` array. */
juce::var toRequestJson (const Transcript&);

/** Our own persistence format, which keeps everything toRequestJson does plus the
    fields we need to redraw the transcript (block types survive verbatim).
*/
juce::var toStateJson (const Transcript&);
Transcript transcriptFromStateJson (const juce::var&);

//==============================================================================
/** A parsed /v1/messages response. */
struct Response
{
    bool         ok = false;
    juce::String errorMessage;      ///< set when ok is false; safe to show the user
    bool         retryable = false; ///< 429 / 5xx / transport failure

    juce::String stopReason;        ///< "end_turn", "tool_use", "max_tokens", "refusal", ...
    juce::String model;             ///< which model actually answered (fallbacks can change it)
    std::vector<ContentBlock> content;

    int inputTokens          = 0;
    int outputTokens         = 0;
    int cacheReadTokens      = 0;
    int cacheCreationTokens  = 0;

    /** The assistant turn to append to the transcript before answering tool calls. */
    Turn asAssistantTurn() const;

    /** Every text block joined, which is what the user reads. */
    juce::String plainText() const;

    bool wantsToolUse() const { return stopReason == "tool_use"; }
};

/** Parse a response body. `httpStatus` of 0 means the request never completed. */
Response parseResponse (int httpStatus, const juce::String& body);

} // namespace aa::agent
