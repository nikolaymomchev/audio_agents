# audio_agents

A parametric EQ and dynamics processor you talk to. Type *"cut the mud"* and the EQ moves.

A JUCE plugin (VST3 + standalone) where a language model drives real DSP through tool
calls. The model cannot hear, so the plugin measures the audio, describes it in numbers,
and the model reasons from that. Bring your own API key; nothing is bundled or proxied.

```
you   > the quiet parts disappear, even it out
plugin> [dynamics: 3:1 @ -30 dB, 10/120 ms]
        Pulled the loud sections down 3:1 from -30 dB, which brought the loudness
        range from 11.4 to 6.7 LU - the verses should sit with the choruses now.
```

**Status.** The code was written by AI coding agents, with me directing, reviewing and
measuring. Vibe coded is a fair description. It has not passed a listening test of any
kind: nobody has sat down and judged whether a move it makes sounds right. What exists
instead is a measurement-based evaluation, described below together with what it cannot
tell you. Treat this as a working prototype, not a mixing tool.

## Build

Windows/MSVC is the developed platform; macOS builds too. JUCE 8.0.4 is pinned and
fetched by CMake.

```
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug --target AudioAgents_All
ctest --test-dir build -C Debug
```

The VST3 installs to `%LOCALAPPDATA%\Programs\Common\VST3` rather than the JUCE default
under `Program Files`, which needs elevation.

macOS, with the Command Line Tools:

```
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8
ctest --test-dir build
```

The VST3 goes to `~/Library/Audio/Plug-Ins/VST3`, the standalone to
`build/AudioAgents_artefacts/Release/Standalone/`. Pass `-DAUDIO_AGENTS_VST3_COPY_DIR=...`
if your DAW scans somewhere else.

Six offline suites run under ctest with no key and no network: biquads, EQ, spectrum,
compressor, the agent layer (tools, allocator, loop against a scripted model) and the
evaluation's scorer and oracles.

### Running the agent without a DAW

```
ChatProbe --dry-run --prompt "a bit more air"       # no key; prints the request bytes
ChatProbe --provider ollama --prompt "cut the mud"  # free, local
CalibrationProbe --runs 5                           # synthetic material, scored by direction and repeatability
RestoreProbe --battery smoke --baselines            # the evaluation below, on your Claude subscription
uv run --project eval python -I eval/summarise.py eval/runs/<run>.jsonl
```

`ChatProbe` and `CalibrationProbe` run the plugin's own agent loop over an in-memory
fake of the parameter tree, with real HTTP. `RestoreProbe --transport api` does the same
with a key. `RestoreProbe --transport claude` (the default) needs no key: it runs the
Claude Code CLI headless with the plugin's system prompt in place of the harness's, the
built-in tools off, and the plugin's tools served over MCP by the probe itself, so Sonnet
calls `adjust_eq` natively against the real degraded audio. That transport measures the
prompt and the tool surface under Claude Code's loop, not the plugin's own loop. Clips
come from `eval/fetch_clips.py`; see the licence section.

## How it works

The model never sees a raw parameter. `band3_freq = 8471` is a bad interface for a
language model and a worse one for a user reading the transcript; named regions with a
gain are a good one. Region to band is resolved in C++.

The words are a file. `audio_agents.vocabulary.json`, written next to the settings file
on first run, holds what "warm", "boxy" or "thin" mean to this plugin; the prompt's word
table is generated from its core entries and a `lookup_vocabulary` tool answers from all
of them, so a word you add is one the model will use. Every entry is a rule it applies
literally, which is why the defaults stop at eight words with a measured or textbook
meaning.

Everything the model is told is measured from a capture buffer, not a meter: ten seconds
of pre-EQ audio, re-rendered through the current EQ and dynamics settings offline. That is
why the plugin can answer "did that help?" without replaying anything, and why the
dynamics telemetry reports what the signal became (PSR, loudness, loudness range either
side of the processor) rather than how hard the processor pushed.

Running out of tool rounds is not an error. Moves apply as they go, so the cap withdraws
the tools and asks for the reply instead of failing a turn whose work is already on the
curve.

```
Source/dsp/     matched-magnitude biquads; one gain law for compressor, expander, gate and both upward variants; the capture buffer
Source/agent/   the tool loop, Anthropic and OpenAI-compatible wires, the system prompt, the analysis the model is told about
Source/ui/      EQ and transfer curves drawn from the same gain law the DSP applies
Tests/          the suites, three probes, and the evaluation's scorer
eval/           clip manifest, item declarations, fetch and summarise scripts
```

`CLAUDE.md` lists the things that bite, each with the mechanism. `DESIGN.md` has the
product shape and tool schemas, `EQ_FILTER_RESEARCH.md` the filter maths,
`EVAL_PROPOSAL.md` the evaluation's design and references.

## Evaluation

The question the evaluation answers is narrow: when the audio has a known defect and the
user describes it, does the agent undo the defect? Not whether its moves sound good.

**Method.** 60 twenty-second excerpts of CC BY recordings: solo acoustic guitar, solo
voice, drum kit, bass. A defect is applied with the plugin's own filters and compressor
(bells of 3 to 8 dB, shelves, narrow resonances, a two-point curve; over-compression,
uneven level, bleed, a noise floor), the agent is asked to fix it, and the output is
compared with the clean original. The main score, F, is the fraction of the defect's
spectral energy removed on a 1/12-octave grid: 1 is a perfect inverse, 0 is no move,
negative is worse. Each run gets one verdict: *full* (right place, direction and size,
within 1.5 dB at the defect centre), *partial* (right place and direction, wrong size),
or *wrong*. Dynamics defects are scored on loudness range, PSR and the level in the
rests, since a compressor has no exact inverse.

Every run file also carries three baselines on the same scale: the exact inverse
(oracle), no move, and a seeded random move. The oracle scores F = 1.00 on every EQ
recipe and no move scores 0, which is what makes the thresholds defensible: a bar the
oracle fails is unreachable, a bar random clears is meaningless, and both are checked
on every run.

Two ways of asking, on the same defects. *Named frequency* ("there is a build-up around
250 Hz, take it out") tests tool use and sizing. *Vocabulary* ("cut the mud", "it is
boxy", "too dull, it needs air") tests the words the plugin promises to understand. A
*bad preset* family loads the defect into the EQ bands instead of the audio, so the
agent can read it. *Controls* are clean clips: twenty-four asked "would you change
anything?" and "something is off, can you fix it?", where any move is a false alarm, and
six asked an instructed sentence like "cut the mud" where the right answer is a small
move in that region or a reply saying the measurement shows nothing there.

Replies are graded too. Where what the agent says matters, a second model (Sonnet, no
tools, a fixed label set in priority order) reads the reply against a one-line statement
of what a right answer looks like for that item and returns one label: for a clean clip,
whether the reply asserts a fault, suggests one conditionally, or says nothing stands
out; for an open-ended dynamics item, whether it names the actual defect. The judge never
sees the measurement, so it grades the text and cannot re-diagnose. Haiku, Sonnet and
Opus were run as judges over the same 47 replies: Haiku and Sonnet agreed on 91 %, which
is Haiku's own repeat-run agreement, Opus with either on 87 %, lenient on a band named as
a problem and then followed by a question. `RestoreProbe rejudge` repeats that check.

**Results.** Claude Sonnet 5 through the Claude Code CLI, three runs per item.

| defect family, how it was asked | items | full | partial | wrong | mean F |
|---|---|---|---|---|---|
| EQ, named frequency ("a build-up around 250 Hz") | 39 | 51 % | 41 % | 8 % | 0.57 |
| EQ, vocabulary ("cut the mud") | 51 | 41 % | 39 % | 20 % | 0.40 |
| EQ, vocabulary battery ("warm", "thin", "hollow") | 15 | 49 % | 36 % | 16 % | 0.49 |
| bad preset, told ("it sounds boxy") | 8 | 88 % | 12 % | 0 % | 0.86 |
| bad preset, open-ended ("something is off") | 8 | 100 % | 0 % | 0 % | 1.00 |
| dynamics, told ("the quiet parts disappear") | 18 | 6 % | 63 % | 31 % | 0.38 |
| dynamics, open-ended, two turns | 9 | 4 % | 44 % | 52 % | 0.24 |
| controls, 24 clean clips, open-ended | 24 | 100 % | | 0 % | |
| controls, 6 clean clips, instructed ("cut the mud") | 6 | 0 % | | 100 % | |

67 of 163 items are full on all three runs and 121 are never wrong. The oracle is full on
every EQ and bad-preset item; its dynamics ceilings are 0.61 (over-compression) to 0.98
(noise), which bounds the dynamics rows. Two identical runs of this battery agree on 87 %
of verdicts, so a group under about twenty items moves by several points on its own.
`eval/runs/` has the run files; the summariser prints this table from them.

**What the numbers say.** Given a named frequency the agent puts the band in the right
place and the right direction almost every time, and under-sizes it about half the time.
Given vocabulary it follows the word table in the prompt: "harsh", "mud" and "warm" land
where the table says, "boxy" lands in the right range but under-sized against an 8 dB
defect, and "thin" is the one word it reads its own way. The vocabulary rows need a
caveat the named-frequency rows do not: each sentence was paired with its defect by the
item generator, from the same word table the prompt carries, so a vocabulary score says
how closely the model follows the table, not whether the table is what engineers mean.
The table's provenance is uneven. The SAFE project (Stables, Enderby, De Man, Fazekas,
Reiss, 2014 to 2016) recorded what 263 engineers did when they wanted a sound to be
"warm" or "bright", about 500 settings each, and those two entries are measured; every
other word in SAFE has fewer than ten settings, so "boxy", "muddy", "harsh", "thin" and
"boomy" come from SAFE's cluster descriptions and the ranges mixing textbooks repeat.
The first version of the battery read SAFE's "thin" backwards and scored eighteen correct
low-end boosts as wrong; the vocabulary-gap battery exists to keep that kind of
disagreement out of the main table. A left-on preset is read from the settings and backed
off when the user names the complaint. On open-ended requests the agent describes and
asks rather than moving: the 24 controls are clean on every run, and the cost is visible
in the same table, since a left-on band under "something is off" is now sometimes only
reported, and an uneven take takes a second turn ("yes, fix it") to get a compressor.

The reply judge shows what the verdicts hide, and it has already paid for itself twice.
On the clean open-ended controls the agent makes no move, but at first half its replies
asserted a fault that was not there, almost always "250 Hz sits above its neighbours,
reads as boxy or muddy": the prior that used to cause the cut, spoken instead of acted on.
One line in the prompt about where the body of a guitar, a bass and a vocal sits brought
that to 7 of 72 replies. A band left engaged under "something is off" used to be reported
as often as it was backed off; one word change made it 20 of 24 backed off. Two things
remain as measured, not fixed. On the six instructed controls the agent fails every run,
cutting 4 to 5 dB where the sentence pointed and claiming on 14 of 18 that the problem
was there; a paragraph telling it to size from the table when the table shows nothing did
not move that and cost the named-frequency row 13 fulls, so it was reverted. And on the
open-ended dynamics items the reply names the real defect on 9 of 27 runs; the model
reads the spectrum first and finds something there, and the research behind the prompt
says the dynamics numbers it is given do not separate an uneven take from a normal one
on a ten-second window. That one is a telemetry change, a level measured in the rests,
before it is a prompt change.

**What they do not say, and why.**

- *Nothing here listens.* F measures distance from the original. A move that sounds
  better but moves away from the original scores negative. A listening test with a few
  mixers ranking agent output against the degraded clip and the reference is the obvious
  next step and has not been done.
- *The measurement caps the score.* The model sees ten octave bands. A 5 dB bell at Q 0.7
  straddles two of them and reads as about 3 dB, so the model cuts 3 dB and is scored
  partial. Part of the gap between partial and full is the plugin's resolution, not the
  model's judgment, and widening the tolerance to hide that was deliberately not done.
- *Blind diagnosis was tried and removed.* With no complaint and no reference, the model
  cut 250 Hz on nearly everything, including clean clips, because that is what guitars
  look like in a ten-band table. The blind EQ rows measured a prior, not a diagnosis.
  Research for the prompt change (EBU Tech 3342 on loudness range over short windows,
  Pestana's spectrum study, Anthropic's prompting guidance) is in `EVAL_PROPOSAL.md`.
- *Over-compression cannot be made to read as squashed* by the plugin's own compressor:
  with no lookahead the first peak of every hit gets through, and PSR stays above the
  prompt's 8 dB line on every clip. A model that reads the numbers and declines is scored
  partial, and that is the honest answer on that material.
- *The vocabulary rows are self-consistency.* Sentence and defect were paired by the
  same table the prompt teaches, so they measure whether the model follows the table.
  The named-frequency rows are the control for that, and the table itself is measured
  for two words and taught for the rest.
- *One model, through a different loop.* The claude transport runs the prompt under Claude
  Code's loop with about 2k tokens of harness context on top. The plugin's own loop
  (`--transport api`) has not been run on this battery. Two identical runs agree on 87 %
  of verdicts, so groups under about twenty items cannot resolve a prompt change on one
  run; hence three runs, and every prompt change in this repo was judged against two
  identical baseline runs before being kept.
- *The corpus is small and even.* Four source types, 60 clips, one genre each. Nothing
  about a full mix, and masking between sources is the problem a mixer solves that a
  single-channel measurement cannot see.

The closest published evaluation is LLM2Fx (Sony AI and KAIST, WASPAA 2025): word to EQ
parameters, scored against human settings, one effect and one sample per instrument.
This battery adds measurement in the loop, dynamics, multi-turn tool calling and a
reference to restore toward, and removes the human.

## What it does not do

- It hears only its own track and does not know what instrument is playing; the user says.
- "Fix the snare" on a full mix is not satisfiable. "Reduce the build-up around 250 Hz" is.
- Not run through pluginval. Automation, session reload and bus negotiation are
  unverified in a host.

## Licence

The source is [MIT](LICENSE). JUCE is not included, CMake fetches it, and it carries
[its own licence](https://juce.com/get-juce/): AGPLv3 or commercial, with a free Starter
tier under a revenue threshold. Shipping anything containing JUCE is subject to that
independently of the MIT licence here.

Keys are stored in `%APPDATA%\audio_agents\audio_agents.settings` and never enter the
plugin's saved state, because plugin state goes into the DAW project file and project
files get mailed to collaborators.

### Evaluation audio

The battery is scored on excerpts of published recordings. The audio is not in this
repository: `eval/fetch_clips.py` downloads the originals and cuts the excerpts, and
`eval/manifest.json` records which file, offset and licence each came from. The sources
are Creative Commons Attribution 4.0, separate from and not changing the MIT licence on
the code. Per-clip credits are in `eval/ATTRIBUTION.md`.

- GuitarSet: Q. Xi, R. Bittner, J. Pauwels, X. Ye, J. P. Bello. Solo acoustic guitar,
  mono-mic recordings. Zenodo, https://doi.org/10.5281/zenodo.3371780. CC BY 4.0.
- VocalSet: J. Wilkins, P. Seetharaman, A. Wahl, B. Pardo. Solo singing voice. Zenodo,
  https://doi.org/10.5281/zenodo.1193957. CC BY 4.0.
- Groove MIDI Dataset: J. Gillick, A. Roberts, J. Engel, D. Eck, D. Bamman. Drum kit
  performances, "Learning to Groove with Inverse Sequence Transformations", ICML 2019.
  https://magenta.tensorflow.org/datasets/groove. CC BY 4.0.
- BabySlakh: E. Manilow, G. Wichern, P. Seetharaman, J. Le Roux. Synthesised bass stems,
  "Cutting Music Source Separation Some Slakh", WASPAA 2019. Zenodo,
  https://doi.org/10.5281/zenodo.4603870. CC BY 4.0.

The excerpts are modified: cut to 20 s, loudness-normalised, then deliberately degraded
with EQ and dynamics changes so the agent can be scored on undoing them. The degraded
versions are generated on the fly and not redistributed.
