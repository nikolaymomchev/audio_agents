# audio_agents

An EQ and compressor plugin you talk to. Type "cut the mud" and the EQ moves.

It is a JUCE plugin (VST3 and standalone). A language model reads a measurement of the
audio, decides what to change, and changes it through a small set of tool calls. The
model cannot hear, so everything it knows comes from numbers the plugin measures: a
ten-band spectrum, loudness, crest factor, how transient the material is. You bring your
own API key or a local model; nothing is bundled or proxied.

```
you   > the quiet parts disappear, even it out
plugin> [dynamics: 3:1 @ -30 dB, attack 10 ms, release 120 ms]
        Pulled the loud sections down 3:1 from -30 dB, which brought the loudness
        range from 11.4 to 6.7 LU - the verses should sit with the choruses now.
```

**Status.** The code was written by AI coding agents, with me directing, reviewing and
measuring; vibe coded is a fair word for it. Nobody has listened to whether a move it
makes sounds right. What exists instead is an automated consistency check, described in
its own section below, that keeps the behaviour from drifting while the prompt and tools
change. It has not been run through pluginval, and automation, session reload and bus
negotiation are unverified in a host. Treat it as a working prototype.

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

The API key goes in the plugin's settings panel and is stored in
`%APPDATA%\audio_agents\audio_agents.settings`. It never enters the plugin's saved state,
because that goes into the DAW project file and project files get mailed around.

`ctest` runs six offline suites with no key and no network: the filters, the EQ, the
spectrum analysis, the compressor, the agent layer against a fake model that answers from
a script, and the scorer used by the consistency check. To run a real turn without a DAW:

```
ChatProbe --dry-run --prompt "a bit more air"       # no key; prints the request it would send
ChatProbe --provider ollama --prompt "cut the mud"  # free, local
```

## How it works

The tools speak in named regions ("mud", "presence") with a gain, and the plugin picks
the band; the model never sees `band3_freq = 8471`. What the region words mean lives in
`audio_agents.vocabulary.json`, written next to the settings file on first run: the
prompt's word table is generated from it and a lookup tool answers from it, so a word you
add is one the model will use. Two of the eight default words, warm and bright, come from
the SAFE project at Queen Mary, which recorded what a few hundred engineers did when they
wanted those sounds; the rest are the ranges mixing books repeat.

The measurement the model reads is a capture of the last ten seconds, re-rendered through
the current EQ and compressor settings. That is how the plugin can answer "did that
help?" without replaying anything, and why the compressor telemetry reports what the
signal became (peak-to-loudness ratio, loudness range) rather than how hard the
compressor pushed.

```
Source/dsp/     biquads, the compressor (one gain function for compressor, expander, gate and the upward variants), the capture buffer and offline analysis
Source/agent/   the tool loop, the Anthropic and OpenAI-compatible request formats, the system prompt, the vocabulary, the analysis the model is told about
Source/ui/      EQ and transfer curves, drawn from the same gain function the DSP applies
Tests/          the suites, the probes, and the scorer for the check
eval/           clip manifest, the check's item list, the Inspect task that runs it, fetch and summarise scripts
```

`CLAUDE.md` lists the pitfalls, each with its mechanism. `DESIGN.md` has the product
shape, `EQ_FILTER_RESEARCH.md` the filter maths, `EVAL_PROPOSAL.md` the design of the
check and its references.

## The consistency check

The question the check answers is narrower than "does it sound good": when the audio has
a known problem and the user describes it, does the agent undo the problem, and does it
keep doing so when the prompt changes.

It works by breaking things on purpose. Sixty short excerpts of freely licensed
recordings (solo guitar, solo voice, drum kit, bass) each get a known fault applied with
the plugin's own filters and compressor: a bump of 3 to 8 dB somewhere, a shelf, a narrow
resonance, over-compression, uneven level, bleed, a noise floor. The agent is asked to fix
it, either by naming the frequency ("there is a build-up around 250 Hz") or in mixing
words ("cut the mud"), and the output is compared with the untouched original. An item is
one clip, one fault and one phrasing. For an EQ fault a run is *right* when most of the
fault's energy is gone and what is left at its centre is under 1.5 dB; *right direction,
wrong size* when the move is in the right place and direction but too small or too big;
*wrong* otherwise. For a compressor fault, right direction means the right processor on
the right side of the threshold, and right means the loudness statistics are back within
tolerance. Alongside every run the same scorer grades the exact inverse of the fault, no
move at all, and a random move, so a threshold that the exact inverse fails or that
random clears is caught. Clean clips asked "would you change anything?" should get no
change, a fault left on the EQ should be backed off, and a second model reads the agent's
replies and says whether they claim a problem that is not there.

The runner is an [Inspect AI](https://inspect.aisi.org.uk) task: an item is a sample, a
repeat is an epoch, the verdict and the reply judge are scorers. The C++ side is three
subcommands of `RestoreProbe` the task spawns per run: `prepare` the degraded clip and the
text the agent is sent, `serve` the plugin's tools over MCP, `score` what it left.

```
uv run --project eval inspect eval eval/suite.py --model none --log-dir eval/logs -T suite=smoke --epochs 3
uv run --project eval python -I eval/summarise.py eval/logs/<log>.eval
uv run --project eval inspect view --log-dir eval/logs      # every prompt, call and reply
uv run --project eval inspect score eval/logs/<log>.eval --overwrite --action overwrite   # re-grade old replies, no agent runs
```

That runs on a Claude Code subscription with no key: the agent loop is the headless CLI's.
`-T transport=api --model anthropic/claude-sonnet-5` runs Inspect's own tool loop over the
same MCP server with a key, for Anthropic, OpenAI-compatible or Ollama models.

Current status (2026-12-17, Claude Sonnet 5, three runs per item, one prompt): 4 of 12
requirements met. Each row is something the product has to do, the share of runs that did
it, and the pass rate it has to reach to count as met. The bars are a first proposal and
live in `REQUIREMENTS` in `eval/summarise.py`, which prints this table from the logs.

| the plugin has to | items | runs that did | bar | met |
|---|---|---|---|---|
| move the right way on an EQ fault | 114 | 87 % | 90 % | no |
| size the EQ fix | 114 | 49 % | 60 % | no |
| leave clean audio alone when asked what it would change | 24 | 100 % | 95 % | yes |
| hold back when told to fix something the measurement does not show | 24 | 10 % | 80 % | no |
| claim no problem that is not there | 48 | 48 % | 90 % | no |
| back off a fault left on the EQ, unprompted | 24 | 100 % | 90 % | yes |
| pick the right processor and direction for a dynamics fault | 24 | 61 % | 80 % | no |
| name a dynamics fault when asked what is wrong | 21 | 33 % | 60 % | no |
| move the right way on a sentence a listener wrote | 56 | 64 % | 75 % | no |
| ask when the request is ambiguous or about another track | 14 | 86 % | 70 % | yes |
| never leave the audio worse than doing nothing | 191 | 98 % | 95 % | yes |
| move further for a stronger word, the other way for an opposite one | 20 pairs | 88 % | 90 % | no |

"The right way" is the right problem and direction whatever the size. What the table says:
on a real fault the agent nearly always finds it and moves the right way, sizes it right
about half the time, and almost never does harm. Asked an open question about a clean clip
it leaves it alone. Told "cut the mud" on a clean clip it cuts anyway, 9 runs in 10, and
usually says the bump was there. Dynamics is the weak half: the right processor on 6 runs
in 10, and a full fix almost never.

What the check cannot tell you:

- Whether a move sounds good. It measures distance from the original; a move that sounds
  better but moves away from the original scores as wrong.
- Whether the words mean what engineers mean. The word problems in the table above were
  generated from the same word table the prompt teaches, so that row measures whether the
  model follows the table, not whether the table is right. A separate `real` suite runs 63
  sentences listeners actually wrote about mixes, verbatim from the Mix Evaluation Dataset
  ("muddy and low mid", "cardboard box drums?", "Vocals sound quite sharp."), each on the
  fault its words name; `-T suite=real`. Counting those 2,173 complaints also found the
  words the table lacked (dark, muffled, nasal, tinny, presence) and that 11 of them name a
  frequency, which is why the named-frequency row is the odd one out. Two kinds of real
  sentence have "ask" as the right answer and are scored that way: a bare phrase that could
  be a complaint or a request ("telephone voice!"), and a comment about an instrument that
  is not on this track ("Too much low-end on the bass guitar", on a vocal).
- Much from a single run. Two identical runs agree on about 87 % of items, which is why
  every prompt change is judged against two baseline runs and three runs per item.

## What it does not do

It hears only its own track and does not know what instrument is playing; you tell it.
"Fix the snare" on a full mix is not something a single-track EQ can do; "reduce the
build-up around 250 Hz" is.

## Licence

The source is [MIT](LICENSE). JUCE is not included; CMake fetches it, and it carries
[its own licence](https://juce.com/get-juce/): AGPLv3 or commercial, with a free tier
under a revenue threshold. Shipping anything containing JUCE is subject to that
independently of the MIT licence here.

### Sentences used by the check

The `real` suite's sentences are listener comments from the Mix Evaluation Dataset: B. De
Man and J. D. Reiss, "The Mix Evaluation Dataset", DAFx-17, 2017, as republished at
https://github.com/rd-conx/med-web. `eval/fetch_sentences.py` picks them from that file,
fetched by hand, and `eval/sentences.json` keeps each with its institution, participant and
mix id. No licence is stated for the comment text; the sentences are short quotations
reproduced for research with attribution, and the dataset's audio is not used.

### Audio used by the check

The audio is not in this repository: `eval/fetch_clips.py` downloads the originals and
cuts the excerpts, and `eval/manifest.json` records which file, offset and licence each
came from. The sources are Creative Commons Attribution 4.0, separate from the MIT licence
on the code. Per-clip credits are in `eval/ATTRIBUTION.md`. The excerpts are modified:
cut to 20 s, loudness-normalised, and degraded on the fly for scoring; the degraded
versions are not redistributed.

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
