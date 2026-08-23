#pragma once

#include "Message.h"
#include "Provider.h"

namespace aa::agent
{

/*
    OpenAI's /v1/chat/completions format — the one DeepSeek, Alibaba's DashScope,
    Ollama, OpenRouter, Groq, vLLM and LM Studio all speak. One serialiser reaches
    every one of them; only the endpoint, key and model differ.

    Four differences from Anthropic's format matter here, and each is handled below:

      - tool results are their own `role: "tool"` messages, one per result, rather
        than several blocks inside one user message;
      - a tool call's arguments arrive as a JSON *string* that has to be parsed
        again rather than as an object;
      - the reply is wrapped in choices[0].message, and the stop reason is called
        finish_reason with different values;
      - prompt_tokens already includes cached tokens, where Anthropic reports them
        separately. Normalised here so cost accounting stays comparable.
*/

/** The transcript as the `messages` array, with the system prompt as message 0. */
juce::var toOpenAiMessages (const Transcript&, const juce::String& systemPrompt);

/** Rewrites the canonical Anthropic-shaped tool array into OpenAI's function
    wrapper, so schemas are defined once in Tools.cpp and never duplicated.
*/
juce::var toOpenAiTools (const juce::var& anthropicTools);

/** The full POST body. */
juce::String buildOpenAiBody (const LlmRequest&);

/** Request headers, CRLF-separated. Authorization is omitted when there is no key,
    which is how a local Ollama wants it.
*/
juce::String openAiHeaders (const LlmRequest&);

/** Parse a reply. `httpStatus` of 0 means the request never completed. */
Response parseOpenAiResponse (int httpStatus, const juce::String& body);

} // namespace aa::agent
