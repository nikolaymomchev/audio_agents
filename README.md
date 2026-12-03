# audio_agents

A parametric EQ and dynamics processor you talk to. You type *"cut the mud"* and the EQ
moves.

A JUCE audio plugin (VST3 + Standalone) where a language model drives real DSP through
tool calls. The model cannot hear — so the plugin measures the audio, describes it in
numbers, and the model reasons from that. Bring your own API key; nothing is bundled and
nothing is proxied.

```
you   > the quiet parts disappear, even it out
plugin> [dynamics: 3:1 @ -30 dB, 10/120 ms]
        Pulled the loud sections down 3:1 from -30 dB, which brought the loudness
        range from 11.4 to 6.7 LU - the verses should sit with the choruses now.
```

## Why this repo might interest you

Not because it talks to an LLM — several things do that now. Because **the vocabulary is
measured rather than asserted.**

"Cut the mud" is only useful if it means the same thing twice. `CalibrationProbe` runs the
whole agent loop against synthesised material with a known defect and scores the result, so
claims about consistency are numbers instead of impressions:

| request | material | result | over 5 runs |
|---|---|---|---|
| "cut the mud" | acoustic guitar, +8 dB at 250 Hz | −3.0 dB @ 300 Hz | 5/5 identical |
| "bring 3k down a bit" | drum bus | −2.0 dB @ 3500 Hz | 5/5 identical |
| "it needs more air" | female vocal | +2.0 to +2.5 dB @ 13 kHz | 5/5 pass |
| "really squash it" | drum loop | 8–10:1, −12 to −17 dB measured | 5/5 pass |
| "get rid of the bleed between the hits" | snare | gate/expander on the quiet side | 5/5 pass |

Last full battery: **34/35**, about $0.80 of inference. The probe reports the *measured*
effect on the audio, not what the model claimed it did.

This has already caught things that reasoning alone did not. The prompt recommended an
upward compressor for "a performance that disappears in the verses" — nearly the words the
test uses — but never said where to put the threshold. Upward compression only lifts what
is *below* the threshold, so set at the quiet passage's own peaks it lifts the room noise
and the gaps while the performance stays put: 100% of the window worked, +15 dB applied,
and the loudness range moving 0.6 LU. One line of prompt guidance took that case from
3/5 to 5/5.

## Build

Windows/MSVC is the developed platform; macOS builds too. JUCE 8.0.4 is pinned and fetched by CMake.

```
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug --target AudioAgents_All
ctest --test-dir build -C Debug
```

The VST3 installs to `%LOCALAPPDATA%\Programs\Common\VST3` rather than the JUCE default
under `Program Files`, which needs elevation.

macOS builds unchanged with the Command Line Tools:

```
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8
ctest --test-dir build
```

The VST3 goes to `~/Library/Audio/Plug-Ins/VST3`, the standalone to
`build/AudioAgents_artefacts/Release/Standalone/`. Pass `-DAUDIO_AGENTS_VST3_COPY_DIR=...`
if your DAW scans somewhere else.

Suites: `BiquadTests`, `EqTests`, `SpectrumTests`, `CompressorTests`, `AgentTests` — all
offline, no key, no network, registered with ctest.

### Running a turn without a DAW

`ChatProbe` runs the whole agent loop — real prompt, real tools, real HTTP, real parsing —
against an in-memory fake parameter tree. It is the fastest way to test anything
agent-related.

```
ChatProbe --dry-run --prompt "a bit more air"       # no key, no network; prints the bytes
ChatProbe --provider ollama --prompt "cut the mud"  # free, local
CalibrationProbe --runs 5                           # the scored battery above
CalibrationProbe --case even --runs 5                # one case
```

`ChatProbe` and `CalibrationProbe` are not in ctest: they cost inference.

## How it works

The model never sees a raw parameter. `band3_freq = 8471` is a bad interface; musical
regions are a good one.

```
Source/
  dsp/        hand-written matched-magnitude biquads; one gain law serving compressor,
              expander, gate and both upward variants; a 10 s pre-EQ capture buffer
  agent/      the tool loop, two provider wires (Anthropic + OpenAI-compatible),
              the system prompt, and the analysis the model is told about
  ui/         EQ curve and dynamics transfer curve, both drawn from the same static
              gain law the DSP applies, so the picture cannot drift from the audio
Tests/        five offline suites, plus the two probes
```

Three design decisions worth naming:

**Everything the model is told is measured from a capture buffer, not a meter.** Ten
seconds of pre-EQ audio, written whenever audio is actually flowing. The current EQ curve
and dynamics settings are run over that same audio offline, which is why the plugin can
answer "did that help?" without replaying anything, and why it can be asked about a part
that stopped playing a minute ago.

**The dynamics telemetry reports what the signal became, not how hard the processor
pushed.** Gain reduction describes the processor; it never says whether the result got more
even, which is the question compression exists to answer. So an output measurement carries
PSR, loudness and EBU R128 loudness range from either side of the processing. On percussive
material a *correct* setting shows a tiny gain reduction — catching the peak tips is
exactly what "punchier" asks for.

**Running out of tool rounds is not an error.** Moves are applied as they go, so by the
time a round cap is reached the curve has already moved; failing the turn showed the user
an error over work the plugin had just done. The cap instead withdraws the tools and asks
for the reply.

`CLAUDE.md` carries the full list of things that bite, each with the mechanism and why the
obvious fix is wrong. `DESIGN.md` has the product shape and the tool schemas;
`EQ_FILTER_RESEARCH.md` the filter maths.

## What it does not do

- **It hears only its own track.** Masking between two sources is the problem a mixer
  actually solves, and a single-channel measurement cannot see it. Nothing here
  approximates it.
- **It does not know what instrument it is listening to** and does not guess. The
  `hearing:` line describes bandwidth, tilt, level and texture only.
- **"Fix the snare" on a full mix is not satisfiable.** "Reduce the buildup around
  250 Hz" is.
- Whether the moves *sound* right is unverified by anything here. The probe measures
  direction, magnitude and repeatability; it does not have ears.
- Not run through pluginval. Automation recording, session reload and bus negotiation are
  unverified in a host.

## Related work

[LLM2Fx](https://arxiv.org/abs/2505.20770) (Sony AI + KAIST, WASPAA 2025) is the closest
published evaluation: word → EQ parameters, scored against human settings in an
audio-embedding space, with a random floor and a human ceiling. Its stated limits are a
single effect, one instrument sample, no chains and no dynamics processing. This repo sits
one step past that in four directions it names — measurement in the loop, multi-turn tool
calling, dynamics as well as EQ, and self-consistency across repeated identical prompts —
which is the gap it is aimed at.

The [SAFE project](https://www.open-access.bcu.ac.uk/4105/) (QMUL) collected 1679 EQ
transforms from 263 engineers and found *warm / bass / boom / box* clustering as a boost
near 500 Hz with high-frequency rolloff. The vocabulary table here is intuition by
comparison, and reconciling the two is open work.

## Licence

The source in this repository is [MIT](LICENSE).

That covers this code only. JUCE is **not** included here — CMake fetches it at configure
time — and it carries [its own licence](https://juce.com/get-juce/): AGPLv3 or commercial,
with a free Starter tier that permits closed-source distribution under a revenue
threshold. Building or shipping anything containing JUCE is subject to whichever of those
you accept, independently of the MIT licence on this code.

Keys are stored in `%APPDATA%\audio_agents\audio_agents.settings` and deliberately never
enter the plugin's saved state, because plugin state goes into the DAW project file and
project files get mailed to collaborators.
