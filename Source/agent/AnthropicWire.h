#pragma once

#include "Message.h"
#include "Provider.h"

namespace aa::agent
{

/*
    Anthropic's /v1/messages wire format: how a transcript is spelled on the way
    out, and how a reply is read on the way back.

    Kept apart from Message.h so that the transcript types stay provider-neutral —
    the same Turn goes to Anthropic or to an OpenAI-compatible endpoint, and only
    these functions know the difference.
*/

/** One turn as the `messages` array wants it. */
juce::var toAnthropicMessages (const Turn&);

/** The whole transcript as the `messages` array. */
juce::var toAnthropicMessages (const Transcript&);

/** The full POST body. */
juce::String buildAnthropicBody (const LlmRequest&);

/** Request headers, CRLF-separated, as juce::URL wants them. */
juce::String anthropicHeaders (const LlmRequest&);

/** Parse a reply. `httpStatus` of 0 means the request never completed. */
Response parseAnthropicResponse (int httpStatus, const juce::String& body);

} // namespace aa::agent
