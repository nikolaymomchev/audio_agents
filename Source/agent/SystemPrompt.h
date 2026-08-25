#pragma once

#include <juce_core/juce_core.h>

#include "Tools.h"

namespace aa::agent
{

/*
    The prompt is split in two on purpose.

    systemPrompt() is fixed text. It sits behind the cache breakpoint together with
    the tool schemas, so it is paid for once and read from cache on every later turn.
    Nothing in it may vary per turn — a single timestamp in here would silently
    invalidate the cache on every request, and the only symptom would be the bill.

    turnContext() is everything volatile: the current curve, what the user says is on
    the track. It goes into the messages array, after the breakpoint.
*/

/** Fixed, cacheable. */
juce::String systemPrompt();

/** Volatile per-turn context, prepended to the user's message. */
juce::String turnContext (const ToolContext&, const juce::String& trackDescription);

} // namespace aa::agent
