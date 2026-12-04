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

Targets: `AudioAgents_All` (VST3 + Standalone), `BiquadTests`, `EqTests`, `SpectrumTests`,
`CompressorTests`, `AgentTests`, `RestoreTests`, `ChatProbe`, `CalibrationProbe`,
`ClipDescribe`, `RestoreProbe`. The VST3 auto-installs to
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
  dsp/CompressorModule        one gain law for all four dynamics quadrants: feedforward,
                              soft knee, stereo-linked, program-dependent release;
                              computeGainDb is the shared law
  dsp/CaptureBuffer           10 s of pre-EQ audio, written while signal or transport says
                              audio is flowing
  dsp/OfflineAnalysis         measures a captured window: bands avg/peak, crest, LUFS,
                              transients - everything the agent is told
  ui/Theme.h                  the palette (warm graphite and amber), the look and feel
                              every default widget inherits, and the shared
                              furniture: captions, bar sliders, parameter helpers
  ui/CurveDisplay, BandStrip     the EQ tab: draggable nodes over the spectrum
  ui/CompressorDisplay, CompressorStrip  the dynamics tab: transfer curve with a
                              draggable knee point, gain change meter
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
    Vocabulary.{h,cpp}        the word table: defaults, the user's file, the prompt table generated from it
    ApiKeyStore.{h,cpp}       per-provider keys in user app-data
Tests/                        BiquadTests, EqTests, SpectrumTests, AgentTests, CompressorTests,
                              RestoreTests, ChatProbe, CalibrationProbe, ClipDescribe,
                              RestoreProbe. Checks.h is the shared check harness and
                              FakeEq.h the shared three-seam fake - both were copied
                              per file before
```

## Things that will bite you

**Each shape, colour and JSON helper has exactly one definition.** `dsp/Biquad.h` owns the
band-type names and whether a shape has a gain or a Q; `ui/Theme.h` owns the palette and the
caption / bar-slider / parameter helpers; `agent/Message.h` owns `newObject`, the content
block codec and the HTTP error ladder that both wires run; `Parameters.h` owns the band
parameter cache and the type clamp. Adding a shape, a colour or a band field should be one
edit. Before writing a small helper, check whether one of those four already has it.

**The palette is warm on purpose, and a widget with no colour of its own is not.** The
plugin is brown-black chrome, cream numbers and an amber curve - a decision, taken because
the blue-grey it used to be is what every dark interface defaults to and it made this one
look like all the others. Do not reintroduce a cool grey or a blue accent.

The trap is that JUCE fills in any colour nobody set from `LookAndFeel_V4`'s own scheme,
which is exactly that blue-grey: after the palette was swapped, the panels were warm and the
header buttons were still blue. `theme::Look` sets the scheme for the whole window and the
editor installs it, so a button, combo box, popup menu or scrollbar that is never given a
colour still comes out warm. Anything that sets its own colours overrides it as before.
Every colour in the plugin lives in `ui/Theme.h`, chat and settings panels included - there
are no `0xff......` literals anywhere else in `Source/`, and a new one is how the palette
starts drifting back apart.

**A bar slider has to look like one, and must not move on a click.** `theme::Look` draws
them rather than LookAndFeel_V4, which fills a bar from its left edge straight onto whatever
is behind it - no track, and no outline once `textBoxOutlineColourId` is transparent - so
against a strip only a shade darker it read as a text field, and the user found out it was a
slider by clicking it and watching the value jump. There is now a recessed track, a fill
that carries against the strip, and an outline; a parameter whose range crosses zero fills
from the centre, because a bar half full of amber should not describe a band at 0 dB.
`styleBarSlider` also turns off `snapsToMousePosition`, which is on by JUCE's default:
pointing at a value must never change it, and with double-click-to-default on top of it every
second quick click landed somewhere different again.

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

**A dynamics move hands back its own output measurement.** `executeAdjustDynamics` appends a
fresh `output` analysis to its result rather than waiting to be asked, and the tool
description says so. Two reasons. The cheap one is rounds: set-then-check used two API round
trips where the second carried no new instruction, and rounds are budgeted. The one that
matters is that a check the model has to remember to make is a check it sometimes skips, and
then a threshold set above everything that played gets reported as a job done. Only while
the processor is on — switched off, the output *is* the pre-dynamics audio, and a
"what it did" table there would describe nothing. The label comes from `measurementLabel`
like every other, so this cannot drift from what `get_analysis` calls the same point.

**One gain law, four quadrants.** `acts_on` plus a ratio that may fall either side of 1:1
turns the same processor into a compressor, an expander, a gate, an upward compressor or an
upward expander - there is no mode switch and no second module. Three things follow that
are easy to get wrong. Everything inside `computeGainDb` is written in terms of *distance*
into the processed region, positive inside it whichever side of the threshold that is, so
one knee serves all four. **The attack is not "away from unity"**: on the quiet side the
gain moving *up* is the attack in both readings that matter - a gate opening, an upward
compressor lifting - and getting it wrong swaps the two time controls against every other
gate in the world. And the program-dependent release scales its reference with `rangeDb`
rather than a fixed 6 dB, because a gate routinely moves thirty or sixty and a fixed
reference would pin it at "working flat out" forever.

**Boost is capped at 24 dB, separately from `range_db`.** 60 dB is the range default and
means "no limit", which is right for anything pulling gain down. Pointed upward the same
number is a monitor hazard: an upward expander at 1:10 has a slope of +9 dB per dB, so a
signal 10 dB over its threshold asks for +90 before makeup and trim.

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

**A band that is switched off still has to be told when to rebuild.** `process()` skips a
silent band's smoothers, so a band retuned more than a ramp ago has already settled and
comes back with `isSmoothing()` false. `setBand` therefore sets `needsCoefficientUpdate`
alongside `needsFilterReset` on the disabled -> enabled edge; without it the band faded back
in wearing the curve it had when it was switched off, silently and permanently, while
`CurveDisplay` drew the new one. `EqTests` is that regression, and exists because `EqModule`
had no test target at all.

**The agent's ten octave bands are measured from FFT bins, not folded from the display
bands.** A display band below about 150 Hz is narrower than a bin is wide, so several hold
no bin, sit at the floor, and drag the octave average down - at 96 kHz the 63 Hz octave read
`-100` for every possible input. `OfflineAnalysis` sums bin power inside each octave's own
edges instead, and buys the resolution to do it: the FFT order scales with the sample rate
so a bin is never wider than 12 Hz. The display's own 2048-point map is unchanged; it
redraws sixty times a second and only has to draw a curve.

**A lock-free reader cannot ask for the whole ring.** The oldest sample it copies is the
next one the writer overwrites, so `CaptureBuffer` allocates half a second more than it ever
hands out. Single-threaded tests all passed while the feature was completely broken on a
real machine; `SpectrumTests` now runs a writer thread against a reader.

**A tool round that ends without a `tool_result` bricks the conversation.** Both wires
reject a transcript whose last assistant turn has a `tool_use` nobody answered, and
`getStateInformation` saves that shape, so a reopened project stays broken and Clear is the
only way out. `ChatAgent::closeUnansweredToolCalls` answers them before the round cap stops
the loop. Any new early return that happens *after* the assistant turn is pushed has to do
the same.

**Running out of tool rounds is not an error, and must not be reported as one.** The cap
used to `fail` the turn, which was the wrong ending: `executeTool` applies each move as it
goes, so by the time the cap is reached the curve has already moved and the user was shown
an error over it - the plugin did the work and then refused to say what it was. Nothing has
gone wrong at that point; the model is iterating, which is what it was asked to do, and has
simply run out of budget for it. `ChatAgent::requestWrapUp` therefore closes the outstanding
`tool_use` blocks with an instruction to answer, sets `wrappingUp`, and re-sends **with the
tools omitted** so there is nothing left to do but write the reply. Both wires drop the
field when it is not an array. It costs one cache write, since tools are the first block of
the cached prefix. A tool call arriving anyway means the provider ignored the omission, and
that is the only case that still fails.

`maximumToolRounds` is therefore how much searching gets paid for, not a correctness bound.
It is 8, and a turn only spends what it asks for, so headroom costs nothing while a shortage
costs a half-finished move.

The catch is that the wrap-up ends a capped turn with a *fluent reply*, which reads exactly
like a turn that finished on its own. So `ChatAgent` exposes `getToolRoundsUsed()` and
`wasStoppedAtRoundCap()`, and `CalibrationProbe` prints both per run and totals the
run-outs — otherwise a cap set too low is invisible, and the only symptom is a model that
quietly stops halfway.

**A measurement names the point in the chain it was taken at, and nothing writes that
label by hand.** There are three points - `input`, `preDynamics`, `output` - and all of
them are derived from the same ten seconds of pre-EQ audio by running the EQ curve and then
the dynamics processor over it offline. Calling a pre-dynamics table the output would be a
lie the model cannot detect: it would set a threshold, read back an unchanged table and
conclude the move did nothing. `measurementLabel` in `Analysis.cpp` is the only place a
point is turned into words, so the tool schema, the tool result and the per-turn context
cannot drift apart; it also drops the mention of dynamics while the processor is off, when
the output and the pre-dynamics point are the same audio.

**Keys never enter `getStateInformation`.** Plugin state goes into the DAW project file and
project files get mailed to collaborators. Keys live in
`%APPDATA%\audio_agents\audio_agents.settings`, one property per provider. Two processes
each hold their own in-memory copy, so **last save wins** — do not change keys in the plugin
and elsewhere at the same time.

**The word table is a file, and every word in it is a rule.** `audio_agents.vocabulary.json`
sits next to the settings file and is written as a template the first time the plugin
runs. `Vocabulary.cpp` holds the defaults; the prompt's WHAT THE WORDS MEAN table is
generated from the entries marked `core`, and `lookup_vocabulary` answers from all of
them, so the prompt and the file cannot say different things. The model applies an entry
literally ("boxy" at 500 Hz to 1 kHz on a bass as well as a vocal), which is why the
defaults stop at the eight words with a measured (SAFE: warm, bright) or textbook meaning.
Do not grow the table to look thorough; a word with no source is a guess the model will
follow. A malformed file keeps the defaults and logs why; it never throws, because hosts
instantiate plugins while scanning.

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

Step 6 is calibration, and the measurable two thirds of it now has an answer. `CalibrationProbe --runs 5`
scores 34/35, and the EQ vocabulary is dead steady: "cut the mud" lands on -3.0 dB at 300 Hz
on five runs out of five, "bring 3k down a bit" on -2.0 dB at 3500 Hz on five out of five -
inside the vocabulary table's 1.5-to-2.5 dB reading of "a bit". Whether those moves *sound*
right is the third that still needs a mixer.

**The loudness range is the test for evening out, and for nothing else.** Compressing a
percussive part hard *raises* it, because lifting the floor between the hits makes the quiet
moments louder relative to nothing - every `squash` run measures +0.2 to +0.5 LU. A prompt
rule that said "a range that has not come down means it did not work" therefore sent one run
chasing an impossible number for nine rounds until the cap stopped it. The rule is now
explicitly scoped to evening-out requests, and says outright that density and punch requests
should expect the range to rise.

**PSR rises under extreme compression, which is arithmetically right and a poor "did I
squash it" signal.** A fast limiter still passes the first millisecond of a transient, so it
takes far more off the average than off the peak, and peak-minus-loudness grows: one run at
10:1 above a -42 dB threshold read PSR +13.1. So the published "5 or 6 and below is squashed"
threshold does not transfer to heavily limited transient material. Judge those moves by gain
reduction and window coverage instead.

Stage 4 (the compressor) is through steps 1 to 6 of seven - see `STAGE4.md` - and the
compressor grew past what that plan describes: it is now a general **dynamics processor**.
`acts_on` says which side of the threshold is worked on and the ratio is allowed below 1:1,
so the same module is a compressor, an expander, a gate, an upward compressor or an upward
expander, and `range_db` is what makes a usable gate out of an expander. Ten parameters sit
in the tree. The tab, the strip, the tool, the system prompt and the tests all say
"dynamics" rather than "compressor"; `CompressorModule` keeps its filename.

The agent also has **`reset_settings`** - scope `all`, `eq` or `dynamics` - because "start
over" was otherwise eight tool calls or a walk down the undo stack. It is driven off each
parameter's own default rather than a second table of starting values, and it takes an undo
snapshot and an A/B hold like any other move.

`EqAccess` has been split into `EqAccess` (bands), `DynamicsAccess` (the compressor) and
`PluginAccess` (undo, A/B, bypass, reset, measurement), bundled as a `ToolContext` that
`executeTool` and `turnContext` take. `ApvtsEqAccess` implements all three and hands one
out through `toolContext()`; `Tests/FakeEq.h` is the one fake that does the same.

The furniture the second module needed is now shared rather than copied: `ui/Theme.h` holds
the palette and the caption / bar-slider / parameter helpers the four UI files each had
their own copy of, `ui/ValueSlider` is the bar slider that resets on double-click and types
on right-click, `Tests/Checks.h` is the one check harness and `Tests/FakeEq.h` the one
three-seam fake that `AgentTests` and `ChatProbe` share.

`dsp/CompressorModule` is feedforward with a soft knee, stereo-linked, and its release
stretches with how hard it has been working. `computeGainDb` is the one static gain law,
shared by the tests, the transfer curve and the offline pass, so those cannot drift apart.
Every parameter sits in the tree, so automation, session state, undo and A/B all came along
free.

Step 4, the view, is in: tabs in the header switch the left-hand panel between the EQ and
the compressor, and both modules get the same rectangle so nothing moves when you switch.
`ui/CompressorDisplay` draws a square transfer curve with a draggable knee point - sideways
is the threshold, downwards is the ratio - over a shaded knee and a dashed unity line, with
a gain reduction meter and peak hold beside it. `ui/CompressorStrip` matches `BandStrip`'s
shape. The curve is drawn from `CompressorModule::computeGainDb`, the same static gain
law the DSP applies, so the picture cannot drift from the audio.

**The tab is a view, not a mode.** If the agent moves the module you are not looking at,
its tab lights up; looking at it clears the light. Which module moved is read off the
transcript - the `tool_use` block already carries `adjust_eq` or `adjust_dynamics` - rather
than inferred by diffing the parameter tree, because a diff cannot tell the agent apart from
host automation or a hand edit made while the model was thinking, and lit the wrong tab for
both.

Step 6, dynamics telemetry, is in. `get_analysis` takes three points rather than two -
`input`, `pre_dynamics`, `output` - and the per-turn context now carries the **output**,
the whole chain, rather than a pre-dynamics table the model could not see its own
compression in.

**The dynamics telemetry says what the signal became, not how hard the processor pushed.**
An output measurement carries PSR, loudness and loudness range measured *either side* of
the dynamics pass, plus the deepest gain change and how much of the window the processor
was working over. Gain reduction on its own describes the processor and never whether the
result got more even, which is the question compression exists to answer - and on
percussive material a correct setting shows a tiny one, because catching the peak tips is
exactly what "punchier" asks for. The working-percentage is what still catches a threshold
set above everything that played.

The descriptors are the standard ones (`dsp::LoudnessDescriptors`) rather than invented, so
they carry published thresholds the model can reason against instead of bare decibels: PSR
above about 8 dB is intact, 5 or 6 and below is squashed; LRA is EBU R128's gated 10th-to-
95th percentile spread. A range is **withheld below six short-term blocks** - about eight
seconds - because percentiles over fewer describe the sample rather than the material, and
a number the model cannot trust is worse than a gap. Before and after are both reported or
neither, since a range that exists on one side only would read as the processor having
removed it.

`measureLoudness` is the one place any of this is computed. `analyseWindow` takes its
integrated loudness from that call rather than K-weighting the window again, because two
code paths for one number is two numbers that can drift - and it filtered the whole window
twice to get them.

The pass runs the real `CompressorModule` over the captured audio in five-millisecond
blocks - the module's meter is per block, so the block length is the resolution of the
statistics - with the settings applied *before* `prepare`, for the parameter-glide reason
above.

**Crest, PLR and PSR are one scale, and the scale is not the textbook one.** All three come
from `measureLoudness`, off the same max-across-channels peak and the same unit-weight
channel sum; crest differs from PLR only in not being K-weighted. BS.1770's channel sum
adds 3 dB to the level of a correlated pair while the sample peak stays put, so **a sine
reads 0 dB of crest here, not 3.01** - and `SpectrumTests` asserts exactly that so nobody
"corrects" it back.

That is deliberate, and it fixed a real defect. Crest used to be measured off the mono
mixdown `(L+R)/2` while PLR and PSR were measured off the two-channel sum: two numbers on
two scales, printed in one table, about 3 dB apart on correlated material and *further*
apart on decorrelated material, since averaging two channels drops the RMS more than it
drops the peak. The prompt tells the model a high crest means room to compress and hands it
PSR with published thresholds, so it was being invited to reason across scales that did not
line up. They now agree within about 2 dB on every `CalibrationProbe` material, the
remainder being that PSR uses the loudest three seconds where crest uses the whole window.

The consequence to remember: **crest here is comparative, not checkable against published
figures.** PSR is the one carrying thresholds. The `hearing:` line's thresholds in
`Analysis.cpp` came down from 10 and 6 to 7 and 3 when this changed, for the same 3 dB
reason - if the crest convention ever moves again, those move with it.

**Auto-gain is measured, not estimated.** `applyAutoGain` sets the trim to the loudness
difference between the input and the output of the chain, both K-weighted, over the newest
three seconds. The old version averaged the EQ curve's magnitude over a log grid, treating
30 Hz as seriously as 3 kHz on material that may have nothing at 30 Hz - and it could say
nothing at all about a compressor, whose effect on loudness depends entirely on what is
playing. It is still absolute, because the offline chain does not include the trim itself,
so applying it twice lands in the same place. The curve-mean estimate survives as the
fallback for when nothing has been captured. **A dynamics move now calls it**, which it
deliberately did not before: makeup gain otherwise wins every A/B by being louder.

**Chips switch tabs.** Clicking one brings up the module that move touched. Which module
that is comes from the `tool_use` half of the same call, matched by id the way the chip's
rationale already was - the transcript already carries the tool name and already saves it,
so this cost no field on `ContentBlock` and no state-format change, which is what it was
previously assumed to need. A chip that belongs to neither module - a bypass, or a reset
that cleared both - is not clickable rather than picking one arbitrarily.

**Stage 4 step 7 and stage 3 step 6 - calibration - are done as far as tests can take
them.** `CalibrationProbe --runs 5` scores 34/35 across seven cases. The EQ vocabulary is
steady to the decibel on repeated runs; the dynamics vocabulary lands in the right quadrant
every time with a threshold spread of a few dB. What is *not* answered is whether the moves
sound right, which needs a mixer and is the third of the job no probe can do.

**Still open, in priority order:**

- **`range_db` is not landing on gates.** One `gate` run pulled -49.7 dB and swallowed the
  tails. The prompt advises `range 20` for a gate so reverb and room survive; the model
  ignores it. Measurable today, no new DSP.
- **PSR is misleading on heavily limited material** - see the note above. The model is
  handed a number whose published thresholds do not hold in the region it is being used in.
  Either scope it in the prompt or tell the model when not to trust it.
- **Masking.** The plugin hears one channel, so it cannot see the problem a mixer actually
  solves. iZotope's Masking Meter is the only shipping psychoacoustic model
  (loudness-loss, AES 141 paper 9646); Trackspacer is 32-band spectral subtraction off a
  sidechain. Either needs the other signal: a host sidechain bus for one masker, or
  cross-instance communication for a whole mix. VST3 sanctions neither between instances -
  `IConnectionPoint` is processor-to-controller within one instance only.
- **The vocabulary table is intuition.** QMUL's SAFE project published 1679 EQ transforms
  from 263 engineers, with *warm / bass / boom / box* clustering as a boost near 500 Hz
  plus HF rolloff. The probe puts "mud" at 300 Hz. Worth reconciling, though the dataset
  host is currently dead and only the plugin source survives on GitHub.
- pluginval, and host verification of automation, session reload and bus negotiation -
  deferred deliberately since stage 1.
