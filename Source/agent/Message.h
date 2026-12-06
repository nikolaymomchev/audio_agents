#pragma once

#include <vector>
#include <juce_core/juce_core.h>

namespace aa::agent
{

//==============================================================================
/** Makes a fresh JSON object and hands back the pointer to fill in.

    Five files in this layer carried their own copy of these three lines. JSON is
    what the whole layer speaks, so it belongs with the transcript types rather
    than once per file that happens to build a request.
*/
inline juce::DynamicObject* newObject (juce::var& holder)
{
    auto* object = new juce::DynamicObject();
    holder = juce::var (object);
    return object;
}

/** A JSON object from a list of pairs, for the many places that build one and
    never touch it again.
*/
inline juce::var object (std::initializer_list<std::pair<const char*, juce::var>> properties)
{
    auto* o = new juce::DynamicObject();

    for (const auto& [name, value] : properties)
        o->setProperty (name, value);

    return juce::var (o);
}

/** A number read back as float. juce::var hands numbers out as double, and
    every reader of a settings file was spelling the two casts by hand.
*/
inline float floatProperty (const juce::var& v, const char* name, float fallback)
{
    return static_cast<float> (static_cast<double> (v.getProperty (name, static_cast<double> (fallback))));
}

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

    /** tool_result only: the move in mechanical words, e.g. "mud -1.5 dB bell @ 300 Hz".
        Rendered as a revertable chip in the transcript. Empty when the call changed
        nothing, which is what keeps read-only tools from sprouting chips.
    */
    juce::String chipLabel;

    static ContentBlock makeText (const juce::String& text);
    static ContentBlock makeToolUse (const juce::String& id, const juce::String& name, const juce::var& input);
    static ContentBlock makeToolResult (const juce::String& toolUseId, const juce::String& result,
                                        bool isError = false, const juce::String& chipLabel = {});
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
/** Our own persistence format, which keeps everything the request formats do plus
    the fields we need to redraw the transcript (block types survive verbatim).

    Provider-neutral on purpose: a session saved while talking to one provider has
    to reopen while talking to another. Turning a transcript into a request is the
    job of AnthropicWire / OpenAiWire, not of this file.
*/

/** The text blocks of a turn or a reply, joined. Both wires and the transcript
    all want the same thing: everything the model said, with the tool traffic
    left out.
*/
juce::String joinTextBlocks (const std::vector<ContentBlock>&);

/** How a role is spelled on every wire we speak, and in saved state. */
inline const char* roleName (Role role) { return role == Role::user ? "user" : "assistant"; }

inline Role roleFromName (const juce::String& name)
{
    return name == "assistant" ? Role::assistant : Role::user;
}

/** One content block as JSON, and back.

    The saved-state format and the Anthropic request format are the same object
    apart from one field, so they are one function with a flag rather than two
    switches that have to be edited together. `includeChipLabel` adds `chip`,
    which is ours - the transcript has to redraw its chips after a session
    reload - and has no business going out on a wire.
*/
juce::var    toVar (const ContentBlock&, bool includeChipLabel);
ContentBlock blockFromVar (const juce::var&);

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

//==============================================================================
/** The three sentences that differ between providers when a request fails. */
struct HttpErrorText
{
    juce::String unreachable;   ///< status 0: nothing answered
    juce::String forbidden;     ///< 401 is the same everywhere; 403 is not
    juce::String notFound;      ///< empty when the provider has no useful 404
};

/** Fills a Response from a non-200 status, and says whether it did.

    Both wires carried their own copy of this ladder - the same retryable rule,
    the same 401 sentence word for word, the same fallback to the API's own
    message. Only three strings ever differed, so those are passed in and the
    rest is one function: a change to how a failure reads happens once.
*/
bool applyHttpError (Response&, int httpStatus, const juce::String& apiMessage, const HttpErrorText&);

} // namespace aa::agent
