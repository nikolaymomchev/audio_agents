# audio_agents

A JUCE audio plugin (VST3 + Standalone): a parametric EQ you can talk to. The user says
"a bit more room at the top" and the EQ moves. Windows/MSVC is the working platform.

Read `DESIGN.md` for the product shape, `STAGE1.md` / `STAGE2.md` / `STAGE3.md` / `STAGE4.md` for the
staged plan, and `EQ_FILTER_RESEARCH.md` for the filter maths.

## Build and test

```
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug --target AudioAgents_All
ctest --test-dir build -C Debug
```

Targets: `AudioAgents_All` (VST3 + Standalone), `BiquadTests`, `SpectrumTests`, `CompressorTests`,
`AgentTests`, `ChatProbe`. The VST3 auto-installs to
`%LOCALAPPDATA%\Programs\Common\VST3` on build — the JUCE default is `Program Files` and
needs elevation, so `CMakeLists.txt` overrides it.

**Debug builds are fine.** Do not suggest Release, do not caveat that Debug is slow, do not
rebuild in another configuration unless asked. It is a handful of biquads on two channels;
the difference is a fraction of one core. This has been raised and settled.

### ChatProbe — a chat turn without a DAW

`build/ChatProbe_artefacts/Debug/ChatProbe.exe` runs the whole agent loop against an
in-memory fake EQ. Real prompt, real tools, real HTTP, real parsing — only the parameter
tree is fake. It is the fastest way to test anything agent-related.

```
ChatProbe --list-providers
ChatProbe --dry-run --prompt "a bit more air"          # no key, no network; prints the bytes
ChatProbe --provider ollama --prompt "cut the mud"     # free, local
ChatProbe --provider anthropic --prompt "..." --track "male vocal"
```

`--dry-run` is the quickest way to see exactly what a provider is sent.

## Layout

```
Source/
  PluginProcessor/Editor      the shell; owns apvts, ApvtsEqAccess and ChatAgent
  ApvtsEqAccess.{h,cpp}       implements all three agent access seams over the tree
  Parameters.cpp              APVTS layout: 8 bands x (enabled,type,freq,gain,q), 8 comp
                              params, trim, bypass
  dsp/Biquad.h                hand-written matched-magnitude biquads (not juce::dsp::IIR)
  dsp/EqModule, SpectrumAnalyser  the display.s live meter, drained by the processors timer
  dsp/CompressorModule        feedforward, soft knee, stereo-linked, program-dependent
                              release; computeReductionDb is the shared gain law
  dsp/CaptureBuffer           10 s of pre-EQ audio, written while signal or transport says
                              audio is flowing
  dsp/OfflineAnalysis         measures a captured window: bands avg/peak, crest, LUFS,
                              transients - everything the agent is told
  ui/CurveDisplay, BandStrip     the EQ tab: draggable nodes over the spectrum
  ui/CompressorDisplay, CompressorStrip  the compressor tab: transfer curve with a
                              draggable knee point, gain reduction meter
  ui/ChatPanel, SettingsPanel
  agent/
    Message.{h,cpp}           provider-neutral transcript types + state JSON
    Analysis.{h,cpp}          the snapshot the model is told about: 10 bands + crest,
                              loudness, transients, and the table they are sent as
    Provider.{h,cpp}          provider registry, defaults, LlmRequest
    AnthropicWire.{h,cpp}     Anthropic /v1/messages format
    OpenAiWire.{h,cpp}        OpenAI /v1/chat/completions format
    LlmClient.{h,cpp}         one thread, retries, dispatches to a wire by provider
    ChatAgent.{h,cpp}         the loop: send -> tool_use -> execute -> tool_result -> repeat
    Tools.{h,cpp}             tool schemas, validation, executors; the EqAccess /
                              DynamicsAccess / PluginAccess seams and ToolContext
    BandAllocator.{h,cpp}     region -> band slot; folds repeats into one band
    SystemPrompt.{h,cpp}      fixed prompt + volatile per-turn context
    ApiKeyStore.{h,cpp}       per-provider keys in user app-data
Tests/                        BiquadTests, SpectrumTests, AgentTests, CompressorTests, ChatProbe
```

## Things that will bite you

**String literals must stay ASCII.** `juce::String(const char*)` constructs via
`CharPointer_ASCII`, which maps each byte to a codepoint — so any non-ASCII character in a
literal is double-UTF-8-encoded. This silently corrupted every prompt the project sent
until it was caught by looking at the bytes. Use `-`, `...`, `|`, `->` rather than typographic
characters, or `juce::String::fromUTF8`. Comments are fine.

**`fallbacks` is Opus-5-family only.** Sending it to Sonnet 5 is a hard 400. Gated in
`AnthropicWire.cpp` by model, not by provider. Same for its beta header.

**Gains are additive**, so a partially-failed `adjust_eq` must NOT come back as
`is_error` — a model that retries the whole call would apply the successful moves twice.
`Tools.cpp` reports which moves failed and tells the model not to resend the rest.

**`adjust_dynamics` is the opposite: absolute.** Each value replaces what was there and
anything omitted is left alone, because ratios do not stack and there is no sum of two
attack times. The failure rule inverts with it — setting a threshold twice lands in the
same place, so a rejected dynamics call *can* safely be an error. Both tool descriptions
say which behaviour is theirs; if one is ever reworded, reword the other.

**A dynamics move enables the compressor.** It ships disabled, so setting a threshold on a
switched-off compressor would change nothing, report success and leave the model believing
it worked — the same silent no-op a zero-gain EQ move would be. Sending `enabled: false`
explicitly still switches it off.

**Parameters glide for 50 ms**, which will break any DSP step-response test written the
obvious way: `prepare()` seeds the smoothers at their targets, `setSettings()` ramps to
them. A test that prepares first and sets after is measuring the parameter ramp and the
envelope together. `CompressorTests` sets settings *before* prepare for exactly this reason.

**Never gate capture on the transport alone.** `processBlock` keeps being called with the
transport stopped in most hosts (Cubase suspends only after 12 s; Logic stops entirely), and
hosts report a parked transport in plenty of situations where audio really is flowing -
monitored input, previewed clip, audition paths. JUCE's own standalone player installs a
playhead that never sets `isPlaying` at all. The gate in `processBlock` is therefore signal
above -60 dBFS with a one second hold-off **or** `getIsPlaying()`. This was found the hard
way: the plugin sat deaf while the user was listening to their track.

**A lock-free reader cannot ask for the whole ring.** The oldest sample it copies is the
next one the writer overwrites, so `CaptureBuffer` allocates half a second more than it ever
hands out. Single-threaded tests all passed while the feature was completely broken on a
real machine; `SpectrumTests` now runs a writer thread against a reader.

**Keys never enter `getStateInformation`.** Plugin state goes into the DAW project file and
project files get mailed to collaborators. Keys live in
`%APPDATA%\audio_agents\audio_agents.settings`, one property per provider. Two processes
each hold their own in-memory copy, so **last save wins** — do not change keys in the plugin
and elsewhere at the same time.

**The shelf node sits at the full gain, off the curve.** This is intentional and has been
decided: the node's height is the shelf's plateau level. Moving it to gain/2 would put it
on the curve but gear shelf drags 2:1 against bells and waste half the vertical travel. The
user asked for this to be dropped — do not raise it again.

## Conventions and preferences

- **Keep replies short.** The user reads in a small pane; long answers scroll off the top
  unread. Lead with the answer.
- **Default model is `claude-sonnet-5`**, set in `Provider.cpp` and `ChatAgent.h`. Do not
  switch it to Opus. The user pays for their own inference and iterates on cheap models.
- **Bring your own key**, always. No bundled key, no hosted proxy.
- **Do what was asked.** Installing a built artifact means copying it, not rebuilding it.
- **Confirm a bug is a bug** before fixing it, especially for UI behaviour — say what the
  code does and why, recommend, then wait.
- Code style: JUCE house style, `//====` section rules, comments explain *why*.

## State of play

Stage 1 (the EQ) is complete; all suites pass. It has not been through pluginval, and
automation recording / session reload / bus negotiation are unverified in a host — the user
deferred that deliberately.

Stage 2 (chat + tools) is all but done. Working end to end: a live turn against Sonnet 5
makes a correctly sized move, the chip and rationale render in the transcript, prompt
caching is confirmed live (~2.4k cached tokens per turn).

Step 10, state, is done: `getStateInformation` writes the agent's half - transcript, chips,
track description, provider, model and usage - as JSON in an `AGENT` child of the parameter
tree, so a reloaded project reopens the conversation. Still no key in there, deliberately.
Undo snapshots are dropped on load, since they describe whatever session was open before.

A/B is in: `Hold` in the header anchors the current curve as the "before", the agent anchors
one itself before every move it makes, and `A/B` swaps the live tree with the held one - a
swap rather than a restore, so flipping is lossless and either side can be kept. The button
reads A or B to say which side is playing, and is disabled until something is held.

**Per-chip revert beyond the most recent move is not happening.** Only the newest chip can
be reverted, because undo is a LIFO stack of whole-tree snapshots. The user was told what
it would take and said to move on - do not raise it again.

Stage 3 (analysis) is through step 5 of six, and now works off a **capture buffer** rather
than a meter: ten seconds of pre-EQ audio, stereo, written whenever audio is actually
flowing. Everything the agent is told is measured from that window on demand
(`dsp/OfflineAnalysis`), so the plugin can be asked about a part that stopped playing a
minute ago. What is leaving the plugin is derived by running the current curve over the same
audio, which is why there is no second live analyser and why "did that move help?" is
answerable without replaying anything.

Each band carries an average and a peak across the window; the measurement carries its own
age, and the chat panel shows a `hearing:` line so the user can see what the agent can see.
The line describes only what the numbers support - bandwidth, tilt, level, texture - and
never guesses at instruments.

Capture is gated on signal above -60 dBFS with a one second hold-off **or** the transport
rolling. Neither test alone is enough: hosts report a parked transport while audio really is
flowing (monitored input, previewed clip, audition paths, and JUCE's own standalone player,
which never sets `isPlaying` at all), and a level gate on its own would miss a fade-in too
quiet to trip the threshold.

Step 6 is calibration, which needs ears rather than tests: does the model reach for the
spectrum when it should, and does "the mud" line up with what the table calls 250 Hz? Run
live turns through ChatProbe.

Stage 4 (the compressor) is through steps 1 to 5 of seven - see `STAGE4.md`. The
compressor exists, is in the chain, has a view, and the agent can drive it; all four suites
pass.

`EqAccess` has been split into `EqAccess` (bands), `DynamicsAccess` (the compressor) and
`PluginAccess` (undo, A/B, bypass, measurement), bundled as a `ToolContext` that
`executeTool` and `turnContext` take. `ApvtsEqAccess` implements all three and hands one
out through `toolContext()`; the two test fakes do the same.

`dsp/CompressorModule` is feedforward with a soft knee, stereo-linked, and its release
stretches with how hard it has been working. `computeReductionDb` is a static gain law
shared by the tests, and later by the transfer curve and the offline pass, so those cannot
drift apart. Eight parameters sit in the tree, so automation, session state, undo and A/B
all came along free.

Step 4, the view, is in: tabs in the header switch the left-hand panel between the EQ and
the compressor, and both modules get the same rectangle so nothing moves when you switch.
`ui/CompressorDisplay` draws a square transfer curve with a draggable knee point - sideways
is the threshold, downwards is the ratio - over a shaded knee and a dashed unity line, with
a gain reduction meter and peak hold beside it. `ui/CompressorStrip` matches `BandStrip`'s
shape. The curve is drawn from `CompressorModule::computeReductionDb`, the same static gain
law the DSP applies, so the picture cannot drift from the audio.

**The tab is a view, not a mode.** If the agent moves the module you are not looking at,
its tab lights up; looking at it clears the light. The editor works this out by comparing
snapshots of the bands and the dynamics state on the agent's change broadcast, which is why
a move made by hand on the visible tab never raises an alert.

**Still to do in stage 4:** chips do not name the module they moved, so clicking one cannot
switch tabs - that needs a field on `ContentBlock` and a state-format change, and was left
out deliberately. Then step 6 (gain reduction in the analysis, and the measurement-based
auto-gain that makeup gain now makes necessary) and step 7 (calibration).

The `applyAutoGain` comment about weighting by what is playing is still outstanding, and a
dynamics move deliberately does not call it - see the comment in `executeAdjustDynamics`.
