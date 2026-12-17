# audio_agents

A JUCE audio plugin (VST3 + Standalone): an EQ and compressor you talk to. The user says
"cut the mud" and the EQ moves. A language model reads a measurement of the audio and
changes the parameters through tool calls; it cannot hear.

Read `DESIGN.md` for the product shape, `EQ_FILTER_RESEARCH.md` for the filter maths, and
`EVAL_PROPOSAL.md` for how the agent is measured. README.md carries the current numbers.
The staged plan the code grew through is in the git log.

## Build and deploy

Windows/MSVC is the developed platform; macOS builds with the Command Line Tools.

```
cmake -B build -G "Visual Studio 17 2022" -A x64        # Windows
cmake --build build --config Debug --target AudioAgents_All
ctest --test-dir build -C Debug

cmake -B build -DCMAKE_BUILD_TYPE=Release                # macOS
cmake --build build -j8
ctest --test-dir build
```

The VST3 is copied on build to `%LOCALAPPDATA%\Programs\Common\VST3` on Windows (the
JUCE default is `Program Files`, which needs elevation) and to `~/Library/Audio/Plug-Ins/VST3`
on macOS; `-DAUDIO_AGENTS_VST3_COPY_DIR=...` points it elsewhere. The standalone is at
`build/AudioAgents_artefacts/<config>/Standalone/`. Installing a built artifact means
copying it, not rebuilding it. The API key lives in the settings panel, stored in
`%APPDATA%\audio_agents\audio_agents.settings`, never in plugin state.

**Debug builds are fine.** Do not suggest Release, do not caveat that Debug is slow, do not
rebuild in another configuration unless asked. It is a handful of biquads on two channels.
This has been raised and settled.

## Test

Six offline suites under ctest, no key, no network: `BiquadTests`, `EqTests`,
`SpectrumTests`, `CompressorTests`, `AgentTests` (tools, allocator and the whole chat loop
against a scripted model through `ChatAgent::setTransport`), `RestoreTests` (the
evaluation's scorer, oracles and the committed `eval/items.json`). Run them after every
change; they take under a minute. `Tests/Checks.h` is the check harness, `Tests/FakeEq.h`
the in-memory stand-in for the parameter tree, `Tests/ProbeSupport.h` what the probes share.

Three probes cost inference and are not in ctest:

- `ChatProbe` runs one real turn: real prompt, tools, HTTP and parsing over the fake tree.
  `--dry-run` prints the exact bytes a provider would get, no key needed; `--provider
  ollama` is free and local.
- `CalibrationProbe` runs the original seven synthetic cases (direction and
  repeatability) and prints its own pass/miss.
- `RestoreProbe` is the C++ side of the evaluation (below): `prepare`, `serve`, `score`
  over a job directory. The loop that drives it is `eval/suite.py`.

## How we develop: measure, then keep or revert

Every change to the prompt, the tool descriptions or the vocabulary is judged by the
restore suite, not by reading. The loop that produced every prompt line in the repo:

1. **Know the noise.** Two identical runs of the suite agree on about 87 % of item
   verdicts and move a 150-run group by about six fulls; a group under twenty items cannot
   resolve a change on one run. Run the current prompt once (or twice when the baseline is
   stale) before changing anything. `eval/compare.py` prints the items a change fixed and
   broke with an exact McNemar p-value, which is the test of whether it beat that noise.
2. **Change one thing.** A paragraph, a tool description, a word in the vocabulary file.
   The prompt hash is recorded on every sample, so a log says which prompt made it.
3. **Run the suite.** The runner is an Inspect AI task:

   ```
   uv run --project eval inspect eval eval/suite.py --model none --log-dir eval/logs \
       -T suite=extended --epochs 3 --max-samples 8
   ```

   `--model none` because the agent is the headless `claude -p` on a Claude Code
   subscription, no key, with the probe serving the plugin's tools to it over MCP; eight
   samples run at once. About 25 minutes with the reply judge. `-T suite=smoke` is the
   quick version; `-T family=`, `-T mode=` (comma-separated) and `--sample-id a,b` narrow
   it. `-T split=dev` (60 %) and `-T split=heldout` (40 %, by a hash of recipe and clip, so a
   clip's variants stay on one side) split a suite: tune on dev, run heldout once per
   finished change, never tune against it. `--tags` and `--metadata prompt=v7` label the run; summarise and compare print the
   label. `--epochs-reducer mean,pass_k_3` adds pass^k to the log header. `-T transport=api
   --model anthropic/...` runs Inspect's own tool loop over the same server with a key.
   `inspect view --log-dir eval/logs` opens every prompt, call and reply.
4. **Compare.** `eval/summarise.py <logs>` prints the table, then the requirements (what
   the product has to do, each a pass rate against a bar; `REQUIREMENTS` in that file is the
   list, and every group behind a row is kept at twenty items or more), and `eval/compare.py <before>
   <after>` the per-item diff; a change has to move a group by more than the noise in step
   1 to count. Every log header also carries the standard error of each rate over items. Watch the groups the change was not aimed at: a sizing rule that fixed
   nothing on clean clips cost the named-frequency row 13 fulls, and was reverted.
5. **Keep or revert.** Nothing stays on the strength of reasoning alone. The README's
   table is rewritten only from a full three-run suite under one prompt hash.

The scorer is kept honest the same way: every log carries the oracle (exact inverse),
no-move and random baselines on the same scale, so a threshold the oracle fails is
unreachable and gets moved, a threshold the agent fails and the oracle clears is a
finding and stays. The baselines are computed on the first epoch (`RestoreProbe score
<jobdir> --baselines` by hand). A second model (Sonnet by default; `-T judge=haiku` for
another CLI alias, `--model-role judge=anthropic/...` for an API model, `-T judge=` for
none) reads the replies on the control, open-ended and left-on-preset items and labels
them; the labels are listed in priority order and the judge takes the first that fits,
which is what made three judge models agree. The `relation` family is five pairs of
requests, each on four clean clips (one per source), whose moves must relate without a right answer: opposite words
move the same region opposite ways, a stronger word moves it at least as far, polite filler
changes nothing, "a lot more compression" is a lower threshold or a higher ratio than "a bit
more". They carry no verdict; summarise.py checks each pair from the two final states. A rubric change is checked without agent
runs: `inspect score eval/logs/<log>.eval --overwrite --action overwrite` re-runs both scorers on the
log's replies (the job directories must still be on disk).

Logs go to `eval/logs/` and job directories to `eval/runs/<stamp>/` (both gitignored); a
job directory holds the prompt, the CLI's JSON, the tool calls and the state for one run.
The clips come from `eval/fetch_clips.py` and are never committed. `eval/make_items.py`
regenerates `eval/items.json`; `RestoreTests` checks the committed file.

## Layout

```
Source/
  PluginProcessor/Editor      the shell; owns apvts, ApvtsEqAccess and ChatAgent
  ApvtsEqAccess.{h,cpp}       implements agent::PluginAccess over the tree
  OfflineSnapshot.h           a window's analysis as the agent is told it; the bridge and the fake both fill it here
  Format.h                    how Hz, dB and a ratio are written everywhere the user or model reads them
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
  dsp/OfflineChain            the EQ-then-dynamics chain run offline over a buffer; the
                              plugin, the probes and the suite all render through it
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
    Tools.{h,cpp}             tool schemas, validation, executors; the PluginAccess
                              seam the agent layer is written against
    BandAllocator.{h,cpp}     region -> band slot; folds repeats into one band
    SystemPrompt.{h,cpp}      fixed prompt + volatile per-turn context
    Vocabulary.{h,cpp}        the word table: defaults, the user's file, the prompt table generated from it
    ApiKeyStore.{h,cpp}       per-provider keys in user app-data
Tests/                        BiquadTests, EqTests, SpectrumTests, AgentTests, CompressorTests,
                              RestoreTests, ChatProbe, CalibrationProbe, ClipDescribe,
                              RestoreProbe. Checks.h is the shared check harness and
                              FakeEq.h the shared fake - both were copied
                              per file before
eval/                         suite.py is the Inspect task (solvers, scorers, judge);
                              summarise.py and compare.py read its logs; make_items.py
                              writes items.json; fetch_clips.py cuts the corpus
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
`tool_use` blocks with an instruction to answer, sets `wrappingUp`, and re-sends **with tool
calls forbidden** (`LlmRequest::noToolCalls`, `tool_choice` none on both wires) so there is
nothing left to do but write the reply. The tools stay on the wire: they are the first block
of the cached prefix, and dropping them, as the wrap-up once did, missed the whole cache for
one sentence. A tool call arriving anyway means the provider ignored `tool_choice`, and that
is the only case that still fails.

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
defaults stop at words with a measured (SAFE: warm, bright) or textbook meaning, and why
the four added in December 2026 (dull, nasal, tinny, presence) each carry a count from the
Mix Evaluation Dataset's 2,173 listener complaints as their reason to exist. The dynamics
words (punch, squashed) are lookup-only: the table is EQ's. Do not grow the table to look
thorough; a word with no source is a guess the model will follow. A malformed file keeps the defaults and logs why; it never throws, because hosts
instantiate plugins while scanning.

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

**The tab is a view, not a mode.** If the agent moves the module you are not looking at,
its tab lights up; looking at it clears the light. Which module moved is read off the
transcript - the `tool_use` block already carries `adjust_eq` or `adjust_dynamics` - rather
than inferred by diffing the parameter tree, because a diff cannot tell the agent apart from
host automation or a hand edit made while the model was thinking, and lit the wrong tab for
both.

**The dynamics telemetry says what the signal became, not how hard the processor pushed.**
An output measurement carries PSR, loudness and loudness range measured *either side* of
the dynamics pass, plus the deepest gain change and how much of the window the processor
was working over. Gain reduction on its own describes the processor and never whether the
result got more even, which is the question compression exists to answer - and on
percussive material a correct setting shows a tiny one, because catching the peak tips is
exactly what "punchier" asks for. The working-percentage is what still catches a threshold
set above everything that played.

**Crest, PLR and PSR are one scale, and the scale is not the textbook one.** All three come
from `measureLoudness`, off the same max-across-channels peak and the same unit-weight
channel sum; crest differs from PLR only in not being K-weighted. BS.1770's channel sum
adds 3 dB to the level of a correlated pair while the sample peak stays put, so **a sine
reads 0 dB of crest here, not 3.01** - and `SpectrumTests` asserts exactly that so nobody
"corrects" it back.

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

**A loudness range is withheld below six short-term blocks** - about eight seconds -
because percentiles over fewer describe the sample rather than the material, and a number
the model cannot trust is worse than a gap. Before and after are both reported or neither.
`measureLoudness` is the one place any loudness descriptor is computed; `analyseWindow`
takes its integrated loudness from that call rather than K-weighting the window again.

**The agent's half of session state is JSON in an `AGENT` child of the parameter tree**:
transcript, chips, track description, provider, model and usage, never the key. Undo
snapshots are dropped on load, since they describe whatever session was open before.

**A/B is a swap, not a restore.** `Hold` anchors the current curve as the "before", the
agent anchors one itself before every move, and `A/B` swaps the live tree with the held
one, so flipping is lossless and either side can be kept.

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

The EQ, the chat loop, the capture-buffer analysis and the dynamics processor are in and
every suite passes. The restore suite's results, and what they do and do not establish,
are in README.md; the method is in EVAL_PROPOSAL.md. Not done, deliberately: pluginval and
host verification of automation, session reload and bus negotiation.

**Per-chip revert beyond the most recent move is not happening.** Only the newest chip can
be reverted, because undo is a LIFO stack of whole-tree snapshots. The user was told what
it would take and said to move on - do not raise it again.

**Still open, in priority order:**

- **The agent sizes from the word, not the table, when the table shows nothing.** All six
  instructed controls ("cut the mud" on a clean guitar) get a 4 to 5 dB cut and a reply
  claiming the bump was there. A prompt paragraph aimed at this did nothing for it and
  cost the named-frequency row, so it was reverted. Likely needs finer spectral
  resolution before it needs more prompt.
- **Open-ended dynamics diagnosis is a third.** With "something is off" on an uneven or
  over-compressed take the reply names the real defect on 9 of 27 runs; the model reads
  the spectrum first. The measurement it gets (PSR, range over a 10 s window) does not
  separate uneven from normal (EBU Tech 3342 says so for short windows); a level measured
  in the rests and a per-section loudness are the telemetry change before any prompt work.
- **Over-compression cannot be made to read as squashed** by the plugin's own compressor:
  no lookahead, so the first peak of every hit gets through and PSR stays above 8 dB. A
  limiter stage in the recipe would change that; declining is scored partial meanwhile.
- **`-T transport=api`**, Inspect's tool loop over the plugin's tools with a key, has
  never been run on the suite; nor has `ChatAgent`'s own loop end to end over HTTP
  except by hand through `ChatProbe`. Everything measured went through the Claude Code
  CLI's loop.
- **A listening test.** Nothing here listens; F measures distance from the original.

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
- pluginval, and host verification of automation, session reload and bus negotiation -
  deferred deliberately since stage 1.
