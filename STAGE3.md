# Stage 3 — analysis: telling the model what the sound is doing

Stage 2 proved the semantic layer alone: the model moves the EQ from words and from the
current settings, and nothing else. That is deliberately deaf. "A bit more air" is
answerable blind, "why does this sound boxy" is not.

This stage gives the agent the plugin's hearing. The analyser already exists — it draws the
spectrum behind the curve — so most of the work is measuring the few things a mixer would
actually say out loud, and spending as few tokens as possible saying them.

## What goes in the request

Roughly this, injected per turn after the cache breakpoint, alongside the current curve:

```
Spectrum (dB FS, 3 s avg, post-EQ): 31Hz -34 | 63 -28 | 125 -22 | 250 -17 | 500 -20 |
1k -22 | 2k -24 | 4k -26 | 8k -31 | 16k -38
Crest 12.4 dB | Short-term -14.2 LUFS | Transients 4.2/s
```

Ten bands, not the forty-eight the display uses. The model is being asked "is there too
much at 250" — a resolution it can act on with the tools it has, which move whole regions.
Forty-eight numbers would cost four times as many tokens to say the same thing less
clearly.

**Silence is a first-class answer.** If nothing is playing, the table is not sent and the
context says so, so the model asks for playback instead of describing a floor of -100 dB as
a dark mix. This is the single most likely way the feature embarrasses itself.

## Step 1 — Pre-chain analysis, and a drain that does not need the editor

A second `SpectrumAnalyser` fed the input before the EQ, so the agent can see what its last
move did rather than only what the mix looks like now.

The FIFO is drained today by `CurveDisplay`'s 30 Hz timer, which means the numbers only
exist while the window is open and the display is what keeps them fresh. Analysis the agent
depends on cannot be a side effect of drawing: the drain moves to a timer the processor
owns, and the display becomes a reader like everything else.

**Checkpoint:** with the editor closed and audio playing, the levels are current.

## Step 2 — The measurements

- **Crest factor** — already there (peak minus RMS), just needs reporting.
- **Short-term loudness** — K-weighted per BS.1770: the high-shelf and high-pass pair, mean
  square over a 3 s window. `dsp/Biquad.h` already has what the filters need. An unweighted
  RMS labelled LUFS would be a number the user could check against their meter and find
  wrong, which is worse than not sending it.
- **Transient density** — crossings per second of a fast envelope over a slow one. A rough
  count, described as rough: it separates a vocal from a drum loop, which is all it is for.

**Checkpoint:** a sine at -20 dBFS reads -20 LUFS-ish and near-zero transients; a drum loop
reads a high crest and several transients per second.

## Step 3 — The snapshot and its table

`agent/Analysis.{h,cpp}`: a provider-neutral `AnalysisSnapshot` (ten band levels, crest,
loudness, transient density, `hasSignal`) plus the formatter that turns it into the table
above. Provider-neutral for the same reason the transcript is — this is our data, not a
wire format.

Folding forty-eight display bands into ten report bands happens here, on numbers, so it is
testable without an audio device.

**Checkpoint:** `SpectrumTests` covers the fold and the formatter, including the silent case.

## Step 4 — Into the request

`turnContext()` grows the table. It stays after the cache breakpoint — the spectrum changes
every turn, and putting it anywhere near the cached prefix would invalidate the cache on
every request and show up only as the bill.

The snapshot is taken **at the instant the user sends**, not when the response arrives, so
the model is told about the audio the user was listening to when they complained.

**Checkpoint:** `ChatProbe --dry-run` shows the table in the bytes, and a live turn against
a real provider answers "what does this sound like" without being asked to guess.

## Step 5 — The `get_analysis` tool

One tool, one argument: `where` = `output` (default) or `input`. It re-measures now, which
is what makes "did that help?" answerable inside a single turn.

Read-only, so it produces no chip and takes no undo snapshot. The round cap in `ChatAgent`
already stops a model that wants to measure forever.

**Checkpoint:** a turn that moves something and then measures comes back with two tool calls
and one chip.

## Step 6 — Calibration

The part that needs ears rather than tests. Does the model reach for the spectrum when it
should, and leave it alone when the request is plainly semantic? Does "the mud" line up with
what the table calls 250 Hz? ChatProbe is the fastest way to iterate, and the answers belong
in `DESIGN.md` §11 alongside the magnitude calibration.

---

## Open questions this stage answers

- Is ten bands enough resolution for the model to be useful, or does it start hedging?
- Does pre/post make the agent self-correcting, or does it just double the tokens?
- Is the table better than a rendered spectrogram image? (The image is cheaper to try than
  to argue about, but it is slower and costs more tokens, so it has to earn it.)

## Deliberately not in stage 3

- Spectrogram images. Worth testing once the table's ceiling is known.
- Per-band pre/post diffs in the injected context — the model can ask with `get_analysis`.
- Streaming, still.
- The compressor: stage 4.
