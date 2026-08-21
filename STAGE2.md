# Stage 2 — chat and tool calls (no analysis yet)

Goal: the user types "a bit more room at the top" and the EQ moves. The model sees the
current settings and the track description, **not** the spectrum — that arrives in stage 3.
Holding analysis back keeps this stage about the semantic layer: does a plain-language
request become a sensible, correctly-sized EQ move, and does the transcript make it
legible enough to trust?

Stage 1's plugin is the substrate: parameters, curve, and state already work, and agent
moves are ordinary `setValueNotifyingHost` writes on the same parameters a mouse drives.

---

## What the API actually looks like

Verified against the current API rather than recalled, because several shapes moved in
2025–26 and the design doc was written from memory:

- **Model** `claude-opus-5`. Thinking is **on by default** on this model — omitting
  `thinking` runs adaptive, which is what we want. `budget_tokens` is gone and returns a
  400.
- **Effort** is `output_config: {"effort": "low"}` — nested, not top-level. Low is right
  for a chat turn that has to feel instant; the work is small.
- **Refusal fallbacks.** Opus 5 can decline a request with HTTP 200 and
  `stop_reason: "refusal"`. We send `fallbacks: "default"` with the
  `server-side-fallback-2026-07-01` beta so a decline re-runs on a fallback model inside
  the same call, and we check `stop_reason` before reading `content`. Unlikely to fire for
  "make the vocal brighter", but the failure mode without it is a silently empty reply.
- **`max_tokens`** 16000. It is a cap, not a target — our replies are a sentence and a tool
  call — but lowballing it truncates mid-thought and costs a retry.
- **Strict tools:** `strict: true` sits on the tool definition next to `name`, *not* on
  `tool_choice`, and requires `additionalProperties: false` plus `required`.
- **Parallel tool use** is on by default: one assistant message can carry several
  `tool_use` blocks, and every result must come back in a **single** user message. Splitting
  them trains the model out of parallel calls.
- **Prompt caching** renders `tools` → `system` → `messages`. One `cache_control`
  breakpoint at the end of the system block; everything volatile (settings, track
  description) goes in `messages` after it. Verified by watching
  `usage.cache_read_input_tokens` — if it is zero across turns, something in the prefix is
  moving.

Headers: `x-api-key`, `anthropic-version: 2023-06-01`, `content-type: application/json`,
and `anthropic-beta: server-side-fallback-2026-07-01`.

No SDK — there is no official Anthropic C++ SDK. Raw HTTPS through `juce::URL` +
`WebInputStream` (WinHTTP on Windows, NSURLSession on macOS), JSON through `juce::JSON`,
which is already in the modules we link. No new dependency.

---

## Step 1 — API key store

`Source/agent/ApiKeyStore.{h,cpp}`. A `juce::PropertiesFile` under user app-data: set once,
applies to every project and every session.

**The key never enters `getStateInformation`.** Plugin state is saved into the DAW project
file and project files get mailed to collaborators. This is the whole reason the key lives
somewhere else, and it is worth a comment at both ends so nobody "helpfully" adds it to the
tree later.

**Checkpoint:** set a key, reopen the standalone, key is still there; save a session, the
project XML contains no key.

## Step 2 — Wire types and JSON

`Source/agent/Message.{h,cpp}`. The transcript as data: a vector of turns, each a role plus
content blocks (`text`, `tool_use`, `tool_result`), mirroring the wire format closely enough
that serialising is mechanical and nothing has to be reconstructed.

Keeps the full history including `tool_use` / `tool_result` blocks, because "a bit less than
that" is only answerable if the model can see what it just did.

**Checkpoint:** round-trip a transcript through JSON and back in `Tests/AgentTests.cpp`,
including a turn with two parallel tool calls.

## Step 3 — The tool surface

`Source/agent/Tools.{h,cpp}`. Schemas exactly as `DESIGN.md` §5 specifies, with `strict`,
plus the executors that apply them to the APVTS.

`adjust_eq` takes musical regions rather than raw Hz, and gains are **additive** to the
current curve. Companions: `get_current_settings`, `undo_last_move`, `set_bypass`.

Values are clamped again at the DSP boundary regardless of what the schema says. Three
layers, because the one that fails is the one we skipped.

**Checkpoint:** feed canned `tool_use` JSON through the executor with no network and assert
the parameters land where they should, including out-of-range inputs that the schema should
have caught.

## Step 4 — Band allocation

`Source/agent/BandAllocator.{h,cpp}`. The bridge between "more air" and eight band slots:
fold the move into a band already near that region, or claim a free one. Getting this wrong
looks like four overlapping bells stacked on 250 Hz.

Rules, in order: an enabled band of the same shape within about a third of an octave takes
the move additively; otherwise the nearest disabled slot is claimed; otherwise the least
useful band (smallest |gain|) is reused; if nothing is free the move is refused and the
agent is told, rather than silently landing somewhere else.

**Checkpoint:** a table-driven test in `Tests/AgentTests.cpp` — repeated air lifts must
land on one band, not four; a low cut and a high cut must not collide.

## Step 5 — HTTP client

`Source/agent/AnthropicClient.{h,cpp}`. One background `juce::Thread`, one request in
flight, results back via `MessageManager::callAsync`.

Nothing network-related in the constructor or `prepareToPlay`: hosts instantiate plugins
during scanning, and an offline bounce must not stall on a socket.

Error handling worth writing properly the first time: 401 means the key is wrong and the
user must be told exactly that; 429 and 5xx are retryable with backoff; 400 is our bug and
should surface the API's message rather than "something went wrong".

**Checkpoint:** a real request with a real key returns a real reply in the standalone. The
parsing half is unit-tested against canned responses.

## Step 6 — The agent loop

`Source/agent/ChatAgent.{h,cpp}`. About 200 lines:

```
send(messages, tools) → response contains a tool_use block
                      → execute it in C++ (move parameters)
                      → append tool_result, send again
                      → repeat until stop_reason == "end_turn"
```

Lives in the `AudioProcessor`, not the editor, so closing the window does not abandon a
turn in flight. One-shot per `DESIGN.md` §11 — the model makes its move and stops rather
than iterating, since with no analysis until stage 3 there is nothing to re-measure.

**Checkpoint:** "make it brighter" produces a move, a chip, and a sentence, with the curve
visibly changing.

## Step 7 — Prompt and magnitude calibration

`Source/agent/SystemPrompt.{h,cpp}`. The highest-leverage part of the stage: without
calibration the same phrase means 1 dB one day and 5 dB the next and the user stops
trusting the plugin.

Fixed text, so it forms a stable cacheable prefix with the tool schemas. The volatile
parts — current settings, track description — go into `messages` after the breakpoint. A
single timestamp in the system prompt would silently invalidate the cache on every turn.

**Checkpoint:** unmeasurable on paper. Ten phrasings, listened to, and the numbers adjusted.

## Step 8 — Chat panel

`Source/ui/ChatPanel.{h,cpp}` plus the collapse control. Transcript, input box, spinner
while a turn is in flight, and a revertable chip per move naming the module it touched.

**Checkpoint:** the panel collapses to leave a plain EQ, and reopening the window restores
the transcript from processor state.

## Step 9 — Undo, A/B, auto gain

Promoted out of "deliberately not in stage 1" because they are what make an agent move safe
to accept:

- Undo is a stack of whole APVTS snapshots. They are tiny, and snapshotting beats inverting
  individual moves — especially now that the matched bell's boost/cut reciprocity is not
  exact (`EQ_FILTER_RESEARCH.md` §9).
- A/B against a held "before" state.
- Auto gain compensation after every agent move: a boost always "sounds better" because it
  is louder, and without level matching the A/B is dishonest.

## Step 10 — State

Extend `get/setStateInformation` to carry the transcript, the move history and the track
description alongside the APVTS tree. Still no key.

---

## Open questions this stage answers

- Does the magnitude calibration feel right? (§11 of `DESIGN.md` — needs listening.)
- Does the allocator's "fold into a nearby band" rule match what a mixer expects?
- Is a 1–3 s non-streaming turn acceptable, or does the wait need SSE?

## Deliberately not in stage 2

- The spectrum in the request — that is stage 3, and holding it back keeps this stage
  honest about what the semantic layer alone can do.
- Streaming.
- The compressor.
