# audio_agents — Design

A single audio plugin (VST3) containing a **chat panel** and an **effect rack** (EQ and
compressor). The user loads it on any track, describes what they want in plain language —
"a bit more room at the top", "tighten this up" — and the chat agent adjusts the effect
parameters to match.

Status: the product shape and the reasons for it. What the code does today is in CLAUDE.md; the tool schemas are in `Source/agent/Tools.cpp`.

---

## 1. What the plugin can and cannot perceive

This section is first because every other decision follows from it.

**The model cannot hear audio.** The Claude API accepts text, images and PDFs — there is
no audio input. All "listening" is our own C++ measuring the signal and describing it in
words. If we don't measure something, the model has no concept of it.

**The plugin only receives audio while the host is playing it.** `processBlock` is called
with real samples only when the transport is rolling and signal is passing through. There
is no ambient listening and no access to the underlying audio file.

**The plugin hears only its own track**, at its own point in the insert chain. It cannot
see other tracks or the mix bus.

**The plugin hears in small chunks** (typically 128–1024 samples), streaming past in real
time. Any picture of the material must be accumulated over seconds of playback.

**An EQ cannot isolate a sound source.** On a full mix, "fix the snare" is not
satisfiable; "reduce the buildup around 250 Hz" is. The agent must be candid about this.

Consequences:

- Listening is an **explicit act**. The agent asks the user to play the passage in
  question, captures it, then responds. This is stated plainly in the UI rather than
  hidden.
- The agent **asks what it is listening to** on first use ("what's on this track?") and
  keeps the answer in plugin state. "More air" means something different on a kick than
  on a lead vocal. If the user doesn't know or doesn't answer, the agent proceeds from
  the measured spectrum alone and says so.

## 2. Product shape and UI flow

### 2.1 Both effects, always loaded

The signal chain always contains **EQ → compressor**, each independently bypassable. A
bypassed module costs nothing, and the agent always holds tools for both.

Making the user choose the effect before describing the problem is backwards. The premise
of the product is that they say what they want and the agent works out how. "Make the
vocal sit better" is an EQ move *and* a compressor move; "punchier" is usually a slower
attack plus a presence bump. Restricting the agent to one module forces a worse answer to
a request it understood perfectly, and requires the user to already know which tool solves
their problem — precisely the knowledge they came here without.

### 2.2 One module on screen at a time

An EQ curve wants horizontal space; a compressor wants a transfer curve and a gain
reduction meter. Both at once in the left panel is cramped and neither reads well. Tabs
resolve it:

```
┌──────────────────────────────────────────────┬─────────────────────┐
│  ┌─────┐ ┌────────────┐              ⚙       │  audio_agents    ⌄  │
│  │ EQ ●│ │ Compressor │                      │─────────────────────│
│  └─────┘ └────────────┘                      │                     │
│                                              │  What's on this     │
│      ╭──╮                                    │  track?             │
│   ───╯  ╰────────╮      ╭───────             │                     │
│                  ╰──────╯                    │  > lead vocal       │
│                                              │                     │
│   31  125  500   2k   8k                     │  Got it. Play a few │
│                                              │  bars and I'll      │
│  ┌────────────────────────────────────────┐  │  listen.            │
│  │ ▁▃▅▇▆▄▂▁  live spectrum · hearing audio │  │                     │
│  └────────────────────────────────────────┘  │  > bit more room    │
│                                              │    at the top       │
│   [ A/B ]  [ undo ]  [ bypass ]              │                     │
│                                              │  ┌───────────────┐  │
│                                              │  │ Air +1.5 dB   │  │
│                                              │  │ shelf @ 12k ↺ │  │
│                                              │  └───────────────┘  │
│                                              │  Gentle shelf — the │
│                                              │  8–16k band was     │
│                                              │  sitting ~9 dB      │
│                                              │  below your 4k.     │
│                                              │─────────────────────│
│                                              │  > _                │
└──────────────────────────────────────────────┴─────────────────────┘
```

Chat panel about 320 px, collapsible via the `⌄` so the plugin can be a plain EQ when the user
doesn't want to talk. Window resizable.

**The tab is a view, not a mode.** If the agent touches the compressor while the EQ is on
screen, the Compressor tab lights up and the transcript chip names the module it moved;
clicking the chip switches tabs. The user never grants the agent access to anything.

### 2.3 First run

1. Plugin loads flat, doing nothing at all.
2. No API key → the chat says so, links to `console.anthropic.com`, and offers an inline
   field.
3. Key set → the agent asks what's on the track. Skippable.
4. "Play a few bars and I'll listen."

### 2.4 Steady state

Audio streams through and the plugin keeps a rolling ~10 s analysis buffer. A live
spectrum strip under the curve shows it is actually hearing something — that readout is
what makes the perception legible rather than magical.

When the user sends a message, the analysis snapshot **at that instant** goes with it. If
the buffer is silent, the agent is told so and asks for playback rather than inventing an
answer.

**Moves apply immediately.** No propose-and-approve step: that adds a click to every turn,
and audio people want to hear the change, not read about it. Revert on the chip plus a
global A/B and undo cover the risk.

**Manual edits stay live and visible to the agent.** This must feel like a normal plugin
that happens to have a chat, not a chatbot with knobs bolted on. A user who nudges the
3 kHz bell by hand and then says "like that, but less" should get a sensible answer.

## 3. Architecture

```
  ┌─ Audio thread ──────────┐   ┌─ Message thread ─────────┐   ┌─ Network thread ─┐
  │ processBlock            │   │ chat UI, module views    │   │ HTTPS to         │
  │  · module chain         │──▶│ parameter writes         │◀─▶│ api.anthropic    │
  │  · capture into FIFO    │   │ FFT + feature extraction │   │ .com/v1/messages │
  └─────────────────────────┘   └──────────────────────────┘   └──────────────────┘
```

Hard rules:

- The audio thread never allocates, locks, logs, or blocks. It runs the module chain and
  copies samples into a `juce::AbstractFifo`. Nothing else.
- The FFT and feature extraction run on a timer on the message thread, reading the FIFO —
  the standard JUCE spectrum-analyser pattern.
- Network work happens on its own `juce::Thread`; results return via
  `MessageManager::callAsync`. Nothing network-related happens in the constructor or in
  `prepareToPlay` (hosts instantiate plugins during scanning, and offline bounces must
  not stall).
- The editor is destroyed whenever the window closes. Everything that matters —
  transcript, captured analysis, track description — lives in the `AudioProcessor`.

## 4. Components

### 4.1 Plugin shell

JUCE 8 + CMake, `juce_add_plugin`, VST3 on Windows first. AU needs a Mac; CLAP is a later
one-liner via `clap-juce-extensions`. Mono and stereo channel configurations both
supported, since the plugin is meant to go anywhere.

**Two concrete modules in a fixed order, not a polymorphic chain.** The processor owns
an `EqModule` and a `CompressorModule` directly, each with its own cached parameter
struct. An `EffectModule` interface with a vector of modules was planned and deliberately
not built: two modules in a fixed order need no dynamic dispatch, and the part that
differs between modules is the parameter caching, which the abstraction would have had
to generalise for nothing. A third effect or a reorderable chain is the point at which it
pays for itself.

Parameters live in an `AudioProcessorValueTreeState`. Agent moves are
`setValueNotifyingHost()` on the message thread — this is what makes the DAW record
automation, drive the generic UI, and persist with the session. There is deliberately no
private side-channel for "agent" changes; the host parameter system is the API.

`getStateInformation` / `setStateInformation` serialize the APVTS tree, the chat
transcript, the move history, and the track description. **The API key is never included**
— see §7.

### 4.2 Module: EQ (stage 1)

**Interaction model: draggable nodes over a live spectrum** — the modern standard, and the
right choice here for three reasons. It is the interaction every mixer already knows, so
there is nothing to learn. It shows the agent's moves as motion on the same object the
user manipulates by hand, which is far stronger feedback than a number ticking up on a
knob. And the spectrum behind the curve is drawn from the FFT data the perception layer
already computes — the AI feature and the UI feature share their entire implementation.

Freehand curve drawing is explicitly rejected: fitting an arbitrary hand-drawn line to a
small set of biquads is an ill-posed optimization, gives unpredictable results, and muddies
the additive per-region model the agent reasons with.

Knobs are not dropped, though — a numeric strip for the selected band sits under the
curve, so exact values can be typed. Drag for feel, type for precision, and the same strip
is where the agent's moves are shown numerically.

**Bands:** eight slots, each of any type - bell, low shelf, high shelf, high-pass,
low-pass, notch - laid out by default as high-pass, low shelf, four bells, high shelf,
low-pass. Per band: enabled, frequency (20 Hz–20 kHz, log), gain (±18 dB), Q (0.1–10),
type. Q applies to bells, pass filters and notches; shelves have a fixed slope.

**Interaction details:** drag a node for frequency + gain; scroll on a node for Q (a
no-op on shelves);
double-click to enable/disable; right-click to change type. Log frequency axis, linear dB
axis, faint per-band curves plus a bold summed curve.

**DSP:** a chain of hand-written biquads (`Source/dsp/Biquad.h`) using **matched-magnitude
coefficients** for the bell and the shelves and the RBJ cookbook for the pass filters and
the notch.

Not `juce::dsp::IIR`, and the reason is not allocation: `IIR::Coefficients::make*` does
return a reference-counted `Ptr`, but `IIR::ArrayCoefficients::make*` returns a plain
`std::array<T, 6>` and would be safe on the audio thread. The reason is that
`ArrayCoefficients` implements the RBJ cookbook and nothing else, with no hook for
replacing the formulas — and replacing the formulas is the point. Not
`juce::dsp::StateVariableTPTFilter` either: it offers only lowpass / bandpass / highpass,
so it cannot build a parametric EQ. (SVFs *in general* can do bells and shelves; they cramp
identically, so they would fix nothing.) Our own biquad is ~300 lines, allocation-free, and
testable without JUCE.

The cookbook's bilinear transform is pre-warped at `f0` only, so the corner lands where
asked but the shape either side of it is squeezed as `f0` nears Nyquist: a `Q = 1` bell is
1.383 octaves wide at 1 kHz and **0.475 octaves at 16 kHz**, and the same saved session
opens as a different EQ at a different sample rate. A mixer turning a knob never notices;
this plugin cannot afford it, because the agent states its move in words ("air +1.5 dB
shelf at 12 kHz") and then reads the result back off a spectrum. Martin Vicanek's matched
designs hold the promised response to ~0.5 dB where the cookbook drifts by 2.7 dB, for
0.17 % of a core in the worst case. Full measurements in `EQ_FILTER_RESEARCH.md`.

One consequence for the UI: the matched shelf has a **fixed slope** (it measures as an
analog shelf of Q = 0.715), so shelves have no Q. The parameter stays in the tree — a band
switched back to a bell needs it — but the control is disabled for shelf bands and the
agent is never given shelf Q as a concept.

Parameters smooth over ~50 ms (multiplicatively for frequency, so sweeps sound linear in
pitch), with coefficients recomputed once per 32-sample sub-block and only for bands
actually in motion. A per-band dry/wet ramp keeps enable/disable click-free.

**Band allocation** is the bridge between the semantic layer and the DSP, and needs real
logic: the agent asks for a move in a *region*, and the engine must either fold it into an
existing band already near that region or claim a free one. Getting this wrong shows up as
the agent stacking four overlapping bells on the same frequency.

**Auto gain compensation** after every move. A boost always "sounds better" simply because
it is louder; without level matching, the A/B is dishonest and the product generates false
positives.

### 4.3 Module: dynamics

One processor that is a compressor, an expander, a gate, an upward compressor or an upward
expander depending on which side of the threshold it acts on and whether the ratio is above
or below 1:1. Threshold, ratio, attack, release, knee, makeup, sidechain high-pass, acts-on,
range and enabled; no lookahead. Log-domain feedforward detector with a program-dependent
release. View: transfer curve with a draggable knee point, plus a gain reduction meter.

The compressor is arguably a *better* fit for this product than the EQ: its parameter
interactions are unintuitive to users but very well described in text, which is exactly
the kind of knowledge the model has and the user does not.

### 4.4 Analysis ("what we tell the model about the sound")

The plugin keeps the last ten seconds of pre-EQ audio in a capture buffer, written
whenever audio is actually flowing. Everything the model is told is measured from that
window on demand: ten octave bands from 31 Hz to 16 kHz, each with an average and a peak
across the window, plus crest factor, loudness, PSR, loudness range and a transient
density. The current EQ curve and dynamics settings are run over the same audio offline,
so a measurement can be taken at the input, before the dynamics processor or at the
output, and "did that move help?" is answerable without replaying anything.

Serialized into the request as one table, roughly 100 tokens:

```
Analysis (output, post-EQ, 20 s, playing now)
Spectrum dB FS, avg/peak: 31Hz -49/-42 | 63 -41/-27 | 125 -20/-5 | 250 -13/1 | ...
Crest 22.1 dB | Loudness -21.2 LUFS | PSR 15.9 dB | Transients 3.2/s | Range 4.0 LU
```

Tried and removed, December 2026: a "Bump" line giving each band's height above a
baseline, so the model would not have to derive a fault's size from the row (the
real-sentence suite showed it deriving about half). Against the line through the bands
two octaves away it reported a vocal's body as a 20 dB bump and the model cut it; against
a quadratic fitted to the whole row the 5 dB bells of the suite read anywhere from -2 to
+12. At octave resolution, with no reference, a bump cannot be told from the instrument,
and a number the model trusts and that is wrong is worse than the row alone. The size has
to come from finer resolution or from a reference, not from a formula on ten bands.

The on-screen spectrum is a separate streaming analyser with the same scaling, so a level
drawn and a level reported mean the same thing.

### 4.5 The agent

No SDK - **there is no official Anthropic C++ SDK**. The plugin posts to the Messages
API, or to an OpenAI-compatible endpoint, over `juce::URL` + `WebInputStream` (HTTPS is
built in: WinHTTP on Windows, NSURLSession on macOS), with `juce::JSON`. Providers:
Anthropic, OpenAI, DeepSeek, Qwen, a local Ollama and a custom endpoint; the default model
is `claude-sonnet-5` at low effort, and both are user settings because the user pays for
inference.

The "agent" is a loop we own (`agent/ChatAgent`):

```
send(messages, tools) -> response contains a tool_use block
                      -> execute it in C++ (move parameters)
                      -> append tool_result, send again
                      -> repeat until stop_reason is not "tool_use"
```

It iterates, with a budget of eight rounds. Running out is not an error: the moves are
already applied by then, so the loop forbids tool calls on one last request and asks for the reply.

**Streaming:** not in v1. A non-streaming request with a spinner is acceptable at 1-3 s.

## 5. Tool interface

The model never sees raw parameters. `band3_freq = 8471` is a bad interface; musical
regions are a good one. Region → band is resolved by the allocator in §4.2.

The schemas are in `Source/agent/Tools.cpp` (`toolDefinitions()`), with the ranges in
the descriptions because strict schemas do not accept `minimum` / `maximum`.

`strict: true` (requiring `additionalProperties: false` and `required`) guarantees the
input validates exactly — worth it when the JSON drives filter coefficients.

Companion tools: `get_analysis`, `get_current_settings`, `undo_last_move`, `set_bypass`,
`reset_settings` (scope `all`, `eq` or `dynamics`, driven off each parameter's own default
rather than a second table of starting values), `lookup_vocabulary` (what a timbre word
means in this plugin's user-editable vocabulary, `audio_agents.vocabulary.json`; the
prompt's word table is generated from the same entries), and `adjust_dynamics` for the
dynamics processor — which is absolute where `adjust_eq` is additive, because ratios do
not stack.

Values are **clamped again at the DSP boundary**, regardless of schema. Three layers
(schema range, strict validation, hard clamp), because the one that fails will be the one
we skipped. Note the agent's per-move ceiling is deliberately tighter than the UI's ±18 dB
band range — the user may go further by hand than the agent will on its own.

## 6. Prompt design

**Magnitude calibration** is the highest-leverage part of the whole project. Without it,
the same phrase yields 1 dB one day and 5 dB the next and the user stops trusting it:

```
subtle / a touch / slightly     → 0.5–1.5 dB
a bit / some / a little more    → 1.5–2.5 dB
noticeably / clearly            → 2.5–4 dB
a lot / way more                → 4–6 dB
Default Q 0.7 for tonal shaping, 1.4 corrective, 3+ only for a named problem
frequency. Prefer cuts to boosts. Never exceed 6 dB on words alone, 8 dB when
the measurement shows the problem is that big.
```

The prompt itself is `Source/agent/SystemPrompt.cpp`; the word table it carries is
generated from `audio_agents.vocabulary.json`.

**Prompt caching.** Request render order is `tools` → `system` → `messages`. The tool
schemas and system prompt are fixed, so they form a stable cacheable prefix — put a
`cache_control: {"type": "ephemeral"}` breakpoint at the end of the system block. The
analysis snapshot, current settings, and track description are volatile and must go in
`messages`, *after* the breakpoint. A single timestamp in the system prompt silently
invalidates the cache on every turn. Verify with `usage.cache_read_input_tokens`.

The history is cached too, by breakpoints on the last two assistant turns rather than on
the last user turn: the injected context makes the last user turn different in every
request, while the model's previous reply is the same bytes in this request, the next
tool round and the next turn. Each request therefore pays full price only for what was
added since the previous reply. The default cache entry lives five minutes between
requests, so a long pause between messages is one full write.

**Transcript.** Keep the full history including `tool_use` / `tool_result` blocks —
"a bit less than that" is only answerable if the model can see what it just did.

## 7. API key handling

**Bring your own key.** The user supplies their own key for whichever provider they pick;
the plugin calls the provider directly with it. No key is embedded in the binary, and there
is no hosted proxy, no accounts, and no subscription infrastructure. Where the key is
stored, and why it never enters session state, is in CLAUDE.md. Because the user pays for
inference, the plugin shows token usage and a running cost estimate.

## 8. Trust surface

- Every move renders in the transcript as a revertable chip: `Air +1.5 dB shelf @ 12 kHz`,
  naming the module it touched.
- Undo is a stack of whole APVTS snapshots. They are tiny, and snapshotting is far more
  robust than inverting individual moves.
- A/B against a held "before" state; momentary bypass.
- **Draw the curve.** Non-negotiable — people trust what they can see, and the curve is
  how the user learns what the agent means by "mud".

## 9. Non-goals

- Source separation. The plugin cannot isolate the snare from a mix.
- Real-time parameter riding. A chat turn takes 1–3 s; this is not an automation tool.
- Analyzing a whole song or reading audio files. Only streaming audio, only this track.
- Freehand curve drawing.

## 10. Open questions

- **One-shot or iterating?** *Answered: iterating, with a budget.* A dynamics move is
  worth a set → measure → back off pass in a way an EQ move is not, and the telemetry
  exists precisely so the model can check itself. The cost is bounded rather than trusted:
  `ChatAgent::maximumToolRounds` pays for eight rounds of searching, and running out ends the
  turn by forbidding tool calls and asking for the reply — not by failing it, since the
  moves are already applied by then. So the loop converges because it is made to stop, not
  because it was going to.
- **Does the calibration actually feel right?** Unanswerable on paper. The restore suite
  (EVAL_PROPOSAL.md, results in README.md) measures direction, size and repeatability; it
  does not listen, and nothing here has.
