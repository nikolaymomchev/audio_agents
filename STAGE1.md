# Stage 1 — the EQ plugin (no chat)

Goal: a VST3 that loads in a DAW, equalises audio correctly, shows a draggable curve over
a live spectrum, automates from the host, and saves with the session. **No chat, no
network, no API key.** If stage 1 is not a plugin someone would use on its own merits,
nothing built on top of it will be either.

## Prerequisites (one-time, needs admin)

```
winget install Kitware.CMake
winget install Microsoft.VisualStudio.2022.BuildTools --override "--wait --quiet --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
```

JUCE is pulled automatically by CMake `FetchContent` — no manual download.

Build:

```
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug
```

Note on licensing: JUCE is GPL or commercial. The splash screen is left enabled, which is
what the GPL terms require.

---

## Step 1 — Project skeleton  ✅

`CMakeLists.txt` with `juce_add_plugin`, formats **VST3 + Standalone**. The Standalone
target matters: it lets us run and hear the plugin without opening a DAW, which shortens
every iteration in steps 2–6.

Files: `.gitignore`, `CMakeLists.txt`.

**Checkpoint:** `cmake -B build` configures and JUCE downloads.

## Step 2 — Biquad core  ✅

`Source/dsp/Biquad.h` — a hand-written biquad: **matched-magnitude coefficients** for the
bell and the shelves, RBJ cookbook for the pass filters and the notch. Deliberately *not*
`juce::dsp::IIR`.

The reason is not allocation. `IIR::Coefficients::makePeakFilter` does return a
reference-counted `Ptr` and heap-allocates, but `IIR::ArrayCoefficients::makePeakFilter`
returns a plain `std::array<T, 6>` and allocates nothing, so JUCE could have been used on
the audio thread. The reason is that `ArrayCoefficients` implements the RBJ cookbook and
only the RBJ cookbook, with no hook for replacing the formulas — and the formulas are what
needed replacing. (`juce::dsp::StateVariableTPTFilter`, which `DESIGN.md` originally named,
is separately unusable: lowpass / bandpass / highpass only, so it cannot build a parametric
EQ at all.)

Why the formulas needed replacing: the cookbook pre-warps its bilinear transform at `f0`
only, so the shape either side of the corner is squeezed as `f0` approaches Nyquist. A
`Q = 1` bell is 1.383 octaves wide at 1 kHz and 0.475 octaves at 16 kHz, and the same saved
session opens as a different EQ at a different sample rate. Vicanek's matched designs hold
the promised response to ~0.5 dB where the cookbook drifts by 2.7 dB, for 0.17 % of a core
in the worst case. `EQ_FILTER_RESEARCH.md` has the full measurements; the short version is
that the top octave is exactly where the agent's flagship "a bit more room at the top"
lands.

Two things worth knowing about the matched designs. The bell is parameterised by the
**pole** Q, which is `q * A` and not `q` — pass `q` straight through and every Q in the
plugin silently changes meaning. And the shelf has a **fixed slope**, measuring as an
analog shelf of Q = 0.715, so shelves ignore Q; the parameter stays in the tree for bands
that switch back to bells, and the UI disables the control.

Contents: `BandType` enum (bell, low shelf, high shelf, high pass, low pass, notch),
a `BiquadCoefficients` POD with matched and RBJ factories per type — the RBJ ones are kept
so the tests can measure one design against the other — `magnitudeAt()` for drawing the
curve, and a TDF-II `Biquad` processor holding only two doubles of state.

Pure C++ with no JUCE dependency, so it can be unit-tested standalone later.

**Checkpoint:** automated in `Tests/BiquadTests.cpp` — 116 checks covering every filter
type's gain at its corner, asymptotic behaviour, pole stability and finiteness across the
whole parameter range at four sample rates, and an end-to-end check that pushes a sine
through `processSample` and measures the result by quadrature. That last one matters: the
curve display is drawn from the same formulas that generate the coefficients, so a sign
error would make the display and the audio wrong *in agreement*.

The assertion that earns its keep is **bell width in octaves**. Every original check looked
at gain *at* the corner, and gain at the corner is the one thing the cookbook always gets
right — the cramping hid behind 34 passing tests until the shape was measured.

Run with `ctest --test-dir build -C Debug` or the executables directly.

## Step 3 — EQ module  ✅

`Source/dsp/EqModule.{h,cpp}` — 8 identical band slots, each with its own type. Default
layout: high-pass (off), low shelf, 4 bells, high shelf, low-pass (off); every slot is
type-changeable, which keeps the band allocator in stage 2 trivial.

Parameter smoothing is multiplicative for frequency (so sweeps sound linear in pitch) and
linear for gain and Q. Coefficients are recomputed once per 32-sample sub-block, and only
for bands that are actually moving — so a static EQ costs nothing and an agent move glides
instead of stepping.

Implements the `EffectModule` shape from `DESIGN.md` §4.1 so the compressor drops in
beside it later without a refactor.

**Checkpoint:** silence in, silence out; a flat EQ is bit-transparent.

## Step 4 — Parameters and processor  ✅

`Source/Parameters.{h,cpp}` — the APVTS layout. Per band: enabled, type, frequency
(20 Hz–20 kHz, skewed so 1 kHz sits mid-travel), gain (±18 dB), Q (0.1–10). Plus global
output trim and bypass. 42 parameters total.

`Source/PluginProcessor.{h,cpp}` — owns the APVTS and the module chain, reads raw atomic
parameter pointers per block (no lookups on the audio thread), handles mono and stereo,
and serialises the APVTS tree in `get/setStateInformation`.

`createEditor()` returns a `GenericAudioProcessorEditor` for now — the host's own slider
UI. That makes the plugin fully testable before any custom drawing exists.

**Checkpoint:** loads in a DAW and in the Standalone app, sliders audibly change the
sound, automation records, settings survive a session reload.

---

## Step 5 — Curve display  ✅

`Source/ui/CurveDisplay.{h,cpp}`. Log frequency axis 20 Hz–20 kHz, linear dB axis ±18,
grid at decade and 1-2-5 intervals. Per-band curves drawn faint, summed response bold.

Magnitude is computed in the editor directly from APVTS values via
`BiquadCoefficients::magnitudeAt` — the editor never touches audio-thread state, so no
locking and no shared mutable state.

Repaint driven by a 30 Hz timer plus an APVTS listener, so host automation moves the curve
too.

**Checkpoint:** the drawn curve matches what the generic sliders are doing.

## Step 6 — Curve interaction  ✅

Node hit-testing, then: drag for frequency + gain, scroll for Q, double-click to
enable/disable, right-click for a type menu. Scrolling a shelf node does nothing: the
matched shelf has a fixed slope, so writing its Q would move a parameter that changes
neither the sound nor the curve. Dragging writes through
`setValueNotifyingHost` inside `beginChangeGesture` / `endChangeGesture` so the host
records a clean automation pass rather than a jitter of individual writes.

Node colour by band type; the selected node is highlighted.

**Checkpoint:** dragging a node in the plugin window writes automation the DAW records.

Double-clicking empty space creates a band there (nearest free slot, chosen by octave
distance from its default frequency); double-clicking a node removes it.

## Step 7 — Numeric strip  ✅

A row under the curve for the selected band: enable toggle, type combo, and freq / gain / Q
sliders with typed text entry, wired with `SliderAttachment` / `ComboBoxAttachment` /
`ButtonAttachment`. The Q slider disables itself and its caption reads "Q (fixed)" when the
selected band is a shelf, which follows the type through host automation as well as through
the combo box. Drag for feel, type for precision. In stage 2 this is also where the
agent's moves are read off numerically.

**Checkpoint:** typing `12000` into the frequency field moves the node.

## Step 8 — Spectrum analyser  ✅

`processBlock` copies samples into a `juce::AbstractFifo`; a message-thread timer drains
it, runs a 2048-point FFT (Hann, 50 % overlap), folds bins into log-spaced bands, and
smooths with an exponential moving average plus peak hold. Drawn behind the curve.

This is the step that pays twice: the same band energies become the analysis table the
agent reads in stage 3. Build the extraction so it can be serialised as well as drawn.

**Checkpoint:** automated in `Tests/SpectrumTests.cpp` — 14 checks that a tone reads its
own level in dBFS, lands in the right band, scales linearly, and that silence reads the
floor rather than a plausible-looking spectrum.

Worth the effort: these caught a **6 dB scaling error**. `juce::dsp::WindowingFunction`
normalises by default, so the Hann window's 0.5 coherent gain is already cancelled and my
compensation double-counted it. Every level would have been 6 dB high — invisible on a
display, and a silent lie in every number the agent reads in stage 3.

Band folding takes the **peak bin per band**, not mean power: averaging dilutes a tone
across the many bins in its band that contain nothing. `getLevelDbAt()` interpolates
between band centres for a smooth drawn curve, which is deliberately *not* how levels
should be measured — read `getBandLevelsDb()` for that.

## Step 9 — Output trim, bypass, polish  ✅

Global output trim, true bypass with a smoothed crossfade so toggling doesn't click,
window resizing with a sensible minimum, and default state that is genuinely flat and
inaudible on load.

**Checkpoint:** bypass toggling is silent; the plugin does nothing at all until touched.

Bypass crossfades over 20 ms against a preallocated dry copy rather than hard-cutting.
When it settles fully into bypass the whole chain is skipped, so a bypassed plugin costs
nothing.

---

## Remaining before stage 1 is closed

All nine steps are built and both test suites pass, but **nothing has been verified in a
DAW**, and the standalone cannot substitute for it:

- Automation recording from node drags.
- Session save and reload.
- Host bypass, odd buffer sizes, mono vs stereo bus negotiation.
- Whether it actually sounds right — the tests prove the maths, not the taste.

---

## Deliberately not in stage 1

- Auto gain compensation — belongs with agent moves, stage 2.
- A/B snapshots and undo — same.
- Anything network, chat, or key related.
- 24 dB/oct high-pass and low-pass slopes. Every band is one biquad in stage 1; steeper
  slopes mean cascading two, which is a small change once the rest is stable.
