# Stage 4 — the compressor, and what a second module costs

Stage 1 built an EQ, stages 2 and 3 built an agent that can hear and move it. All three
were written as if there were only one effect, because there was. This stage adds the
compressor, and most of the work is not the compressor.

The DSP is a known quantity — a feedforward detector is a well-documented afternoon. What
is not known is whether the agent layer survives a second module: the tool surface, the
access interface, the analysis snapshot and the auto-gain were all shaped by an EQ, and
each one has to be told that a plugin can contain something else. Doing that badly now
means doing it again at stage 5.

The good news is that everything that goes through the parameter tree comes along for
free. Undo is a whole-tree snapshot, A/B is a whole-tree swap, session state is the tree
plus an `AGENT` child, and automation is `setValueNotifyingHost`. None of those need to
know a compressor exists. That is the dividend from stage 1's decision that an agent move
is an ordinary parameter write, and it is why this stage is smaller than it looks.

---

## The decisions this stage forces

### One tool per module, not a generic parameter setter

`adjust_dynamics` alongside `adjust_eq`, as `DESIGN.md` §5 already assumed. The tempting
alternative — a single `set_parameter(name, value)` — is a worse interface for exactly the
reason §5 gives for not exposing `band3_freq`: the tool schema is where the product's
knowledge lives. The enum of regions, the additive-gain warning, the note that shelves
ignore Q — none of that has anywhere to go in a generic setter, and a strict schema over
`{name, value}` validates nothing worth validating.

Two tools cost about four hundred tokens of cached prefix. That is a one-off per cache
write, not per turn.

### `adjust_dynamics` is absolute where `adjust_eq` is additive

This is the trap in the stage, and it needs saying in both tool descriptions rather than
one.

EQ gains are additive because bells stack: "a bit more" in a region that already has a band
should grow that band, and `BandAllocator` folds the repeat. Dynamics parameters do not
stack. "A bit more compression" means a lower threshold, not a ratio two higher than
whatever it was, and there is no sensible sum of two attack times. So `adjust_dynamics`
sets values, and only the ones it names.

The failure semantics invert with it. A partially-failed `adjust_eq` must not report
`is_error`, because a retry would apply the successful moves twice — that is already in
`CLAUDE.md` under things that will bite you. A partially-failed `adjust_dynamics` **can**
safely report an error, because setting a threshold twice lands in the same place. Where
the EQ needs the model talked out of retrying, the compressor can simply let it.

### A second concrete module, not a polymorphic chain

`DESIGN.md` §4.1 promised an `EffectModule` interface with the processor owning a vector of
them, so that the second effect would be "a new file rather than a refactor". Stage 1 did
not build it: `PluginProcessor` owns an `EqModule` directly, with a cached array of atomic
parameter pointers beside it.

Keep it that way, deliberately, and record the departure. Two modules in a fixed order do
not need dynamic dispatch. The virtual call per block is free, but the abstraction would
have to generalise the parameter caching — which is the part that actually differs between
modules — and it would buy nothing until there is a third effect or a reorderable chain. A
second member and a second cached parameter struct is honest about what exists. Revisit
when stage 5 names a third effect; that is the point at which the vector pays for itself.

### The access interface splits three ways

`agent::EqAccess` currently carries three unrelated things: EQ band access, plugin-wide
services (undo, A/B, bypass, auto-gain), and measurement. Adding compressor methods to it
produces an interface named after one of the four things it does.

Split it into `EqAccess` (bands), `DynamicsAccess` (compressor settings) and `PluginAccess`
(undo, hold, bypass, auto-gain, measure), and give `executeTool` a small `ToolContext` of
references rather than a single one. `ApvtsEqAccess` implements all three — it is still one
object bridging one parameter tree — so this is a signature change, not a rewrite. It is
step 1 because it is the only piece that gets harder the longer the stage runs.

### Gain reduction is measured offline, like everything else

The compressor's question is not "what does it sound like" but "how hard is it working",
and the answer is a number the model needs: average and maximum gain reduction across the
window, and how much of it was spent above the threshold.

Stage 3's architecture gives this away almost for nothing. The agent is already told about
the post-EQ signal by running the current curve over the captured window rather than by
watching a second live meter. Run the compressor over that same window and the gain
reduction it *would* apply is measurable **before the settings are committed** — so "would
4:1 be too much here?" is answerable without touching the audio the user is listening to,
and "did that help?" compares two offline passes over identical audio rather than two
different performances.

Crest factor before and after is the honest summary of what a compressor did, and both
numbers already exist in `WindowAnalysis`.

---

## Step 1 — Split the access interface

`EqAccess` → `EqAccess` + `DynamicsAccess` + `PluginAccess`, with `ToolContext` bundling
them for `executeTool`. `ApvtsEqAccess` implements all three and keeps its name until there
is a reason to change it. No behaviour changes.

**Checkpoint:** `AgentTests` and `ChatProbe` pass untouched apart from the fake's
declaration.

## Step 2 — The compressor DSP

`dsp/CompressorModule.{h,cpp}`. Log-domain feedforward detector, soft knee,
program-dependent release, sidechain high-pass, makeup gain. Sub-block coefficient updates
and the no-allocation contract, exactly as `EqModule` does it. It exposes the gain
reduction it applied, so the meter and the analysis can both read it.

**Lookahead is out of this stage.** It requires `setLatencySamples` and correct host delay
compensation, and stage 1's host behaviour is still unverified — adding a latency report to
a plugin nobody has run through pluginval is how a silent phase problem ends up blamed on
the compressor.

**Checkpoint:** `CompressorTests` — a -20 dBFS sine into 4:1 at a -30 dB threshold lands
where the gain law says it does; the knee is continuous across the threshold; a step
response matches the attack and release constants within tolerance; the sidechain high-pass
changes detection and not the audio path.

## Step 3 — Parameters and the chain

Eight new parameters in the APVTS layout, a second cached parameter struct, and the
compressor after the EQ in `processBlock` with its own bypass. The capture buffer stays
where it is — pre-everything — because it is the plugin's memory of what arrived.

**Checkpoint:** the compressor is automatable from the host's generic UI and survives a
session reload, both of which come from the tree rather than from new code.

## Step 4 — The view

Tabs per `DESIGN.md` §2.2: a transfer curve and a gain reduction meter, one module on
screen at a time. **The tab is a view, not a mode** — an agent move on the compressor
lights the tab while the EQ is showing, and the transcript chip names the module it
touched. Chips grow a module field, which the `AGENT` state child then carries.

**Checkpoint:** a move made from the chat panel is visible on whichever tab is not open.

## Step 5 — `adjust_dynamics`

The tool, its schema, and the dynamics half of `describeCurrentSettings`. Absolute values,
only the named ones, and both tool descriptions rewritten to say which of the two
behaviours applies to them.

`maximumToolRounds` is 4, chosen for "look at the settings, make a move, say something".
Compression invites "set it, measure, back off", which is a round longer. Check whether 4
still fits rather than assuming it does.

**Checkpoint:** `ChatProbe --dry-run` shows both tools and both settings blocks; a live
turn on "squash the drums a bit" moves the compressor and not the EQ.

## Step 6 — Dynamics telemetry

`AnalysisSnapshot` grows average and maximum gain reduction, time above threshold, and the
post-chain crest factor. `OfflineAnalysis` learns to run the compressor over the window the
way `ApvtsEqAccess` already runs the curve, and `get_analysis` learns a `where` of
`"pre_dynamics"` so the model can ask what the compressor is being handed.

Also here, because it stops being optional the moment there is makeup gain in the chain:
**`applyAutoGain` should weight by what is playing.** It currently averages the curve over a
log grid and treats 30 Hz as seriously as 3 kHz, with a comment saying to fix it once stage
3's band energies exist. They exist. Makeup gain makes an unlevelled A/B not merely
flattering but useless, and the offline pass can now measure the actual loudness difference
instead of estimating one.

**Checkpoint:** a turn that compresses reports how much it is reducing, and the A/B lands
within a decibel of level-matched by measurement.

## Step 7 — Calibration

The dynamics vocabulary is the analogue of `DESIGN.md` §6's magnitude table, and the
highest-leverage prompt work in the stage: "punchy", "glue", "tighter", "squash it",
"controlled", "breathing" have to land on threshold, ratio, attack and release
consistently, or the same phrase gives 2 dB of reduction one day and 12 the next.

Do this in the same session as stage 3's step 6, which is still outstanding. Both need ears
rather than tests, both iterate fastest through ChatProbe, and both write their answers into
`DESIGN.md` §11.

---

## Open questions this stage answers

- Does the model reach for the right module unprompted, or does it EQ everything because
  that is what it has been doing for two stages?
- Is one request that moves both modules better than two turns, or does a combined move
  become impossible to A/B?
- Does offline "what would this do" change how the model works — proposing settings it has
  measured rather than settings it believes?

## Deliberately not in stage 4

- Lookahead, and the latency reporting it drags in.
- Reordering the chain, or per-module wet/dry.
- Multiband anything.
- A polymorphic module chain — see above; it is a stage 5 decision.
- Streaming, still.
