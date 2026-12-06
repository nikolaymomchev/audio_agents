#pragma once

/*
    What the three probes share: the argument parser, the unbuffered stdout and
    the pump that waits for a ChatAgent turn. ChatProbe, CalibrationProbe and
    RestoreProbe each carried their own copy of all three, the way Checks.h and
    FakeEq.h were once copied, and for the same reason it is one header now: a
    change to how a probe waits or prints happens once.
*/

#include <chrono>
#include <cstdio>

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include "agent/ApiKeyStore.h"
#include "agent/ChatAgent.h"
#include "agent/Provider.h"

namespace aa::tests
{

/** The value after `name`, or the fallback. */
inline juce::String argumentValue (const juce::StringArray& args, const juce::String& name,
                                   const juce::String& fallback = {})
{
    const auto index = args.indexOf (name);

    if (index >= 0 && index + 1 < args.size())
        return args[index + 1];

    return fallback;
}

/** argv as a StringArray, without the program name. */
inline juce::StringArray arguments (int argc, char* argv[])
{
    juce::StringArray args;

    for (int i = 1; i < argc; ++i)
        args.add (juce::String::fromUTF8 (argv[i]));

    return args;
}

/** `--key <key>` saves a key for the provider to the shared store, which the
    plugin then also uses. Says so when it did.
*/
inline void saveKeyIfGiven (const juce::StringArray& args, agent::Provider provider)
{
    const auto index = args.indexOf ("--key");

    if (index >= 0 && index + 1 < args.size())
    {
        agent::ApiKeyStore store;
        store.set (provider, args[index + 1]);
        std::printf ("Saved a key for %s to the shared key store.\n\n", agent::providerInfo (provider).displayName);
    }
}

/** The one line a probe prints when it cannot run: no key for the provider. */
inline juce::String noKeyMessage (agent::Provider provider)
{
    return juce::String ("No key for ") + agent::providerInfo (provider).displayName
         + ". Pass --key, or set one in the plugin's settings.";
}

/** Every value of a repeatable flag, in order. */
inline juce::StringArray argumentValues (const juce::StringArray& args, const juce::String& name)
{
    juce::StringArray values;

    for (int i = 0; i + 1 < args.size(); ++i)
        if (args[i] == name)
            values.add (args[i + 1]);

    return values;
}

/** Unbuffered, because a probe's output is watched while it runs.

    printf to a terminal is line-buffered and to a pipe or a file is
    block-buffered, so redirecting a run - which is the normal way to keep one,
    since it costs money and takes minutes - hid every line until the buffer
    filled or the program exited. A probe that prints nothing for ten minutes
    cannot be told from a hung one, and the run-by-run trace exists precisely so
    a long run can be read as it goes.

    _IONBF rather than _IOLBF, for two MSVC reasons. _IOLBF is accepted and then
    treated as full buffering, so it would not have line-buffered anything; and
    _IOLBF requires 2 <= size <= INT_MAX, so passing 0 trips the
    invalid-parameter handler - which in a Debug build is a modal assertion
    dialog that blocks the run until somebody clicks it. _IONBF is defined to
    ignore both the buffer and the size. A few dozen lines of output cannot care
    about the syscalls.
*/
inline void unbufferStdout()
{
    setvbuf (stdout, nullptr, _IONBF, 0);
}

/** Pumps the message thread until the agent's turn has ended, since the client
    answers on that thread and there is no host here to run it. False when the
    deadline passed first, in which case the turn has been cancelled.
*/
inline bool pumpUntilDone (agent::ChatAgent& agent, int timeoutSeconds)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (juce::jmax (5, timeoutSeconds));

    while (agent.getStatus() == agent::ChatAgent::Status::waiting)
    {
        if (std::chrono::steady_clock::now() > deadline)
        {
            agent.cancel();
            return false;
        }

        juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
    }

    return true;
}

} // namespace aa::tests
