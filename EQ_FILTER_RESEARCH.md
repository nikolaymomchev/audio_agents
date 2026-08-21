# Are RBJ biquads the right EQ engine for this plugin?

Research note for stage 1, step 2–3. Question asked: are the hand-written RBJ-cookbook
biquads in `Source/dsp/Biquad.h` the best way to build this EQ, or should we be using a
different structure or filter type?

**Short answer: keep the biquad, keep transposed direct form II, keep the eight-slot
module. Replace the *coefficient formulas* for the bell and the high shelf.** (Done — see
section 9.) RBJ's
formulas cramp badly above ~8 kHz — a Q=1 bell at 16 kHz is 0.475 octaves wide instead of
1.388, and the summed error against the filter we intended reaches 4.2 dB. A matched-
magnitude design fixes it for no CPU worth measuring and no change to the surrounding code.

Everything below was measured against the code in the repo, not taken from the literature.
The measurement programs are reproduced at the end.

---

## 1. What is actually wrong

The RBJ cookbook derives its coefficients with a bilinear transform pre-warped at `f0`
only. The corner frequency therefore lands exactly where asked — and everything either
side of it is progressively squeezed as `f0` approaches Nyquist. This is the standard
"cramping" of cookbook EQs, and it is why commercial EQs advertise analog-matched or
decramped high bands.

### Bell width collapses

Width in octaves between the half-gain points, `Q = 1`, `+6 dB`, `fs = 44.1 kHz`. The
filter we are asking for is 1.388 octaves wide at every frequency.

| `f0` | measured width | error |
|---|---|---|
| 500 Hz | 1.387 oct | −0 % |
| 1 kHz | 1.383 oct | −0 % |
| 2 kHz | 1.367 oct | −2 % |
| 4 kHz | 1.305 oct | −6 % |
| 8 kHz | 1.091 oct | −21 % |
| 10 kHz | 0.954 oct | −31 % |
| 12 kHz | 0.803 oct | −42 % |
| 14 kHz | 0.642 oct | −54 % |
| 16 kHz | 0.475 oct | −66 % |

The peak gain is always exactly right; it is the shape that is wrong. A 16 kHz bell is
nearly three times narrower than the number in the UI claims.

### The high shelf leans the wrong way

A `+6 dB` shelf at 12 kHz should lift 8 kHz by 1.03 dB and reach 4.51 dB by 16 kHz. Ours
lifts 8 kHz by 0.56 dB and overshoots to 5.54 dB at 16 kHz — a shelf noticeably steeper
and higher-placed than the one the curve display promises. Worst error against the
intended response is 1.03 dB at 12 kHz `+6`, rising to 3.63 dB at 16 kHz `+12`.

### The other band types are fine

| type | worst deviation from the intended response |
|---|---|
| low shelf, 60–250 Hz, ±12 dB | 0.000 dB |
| high pass, 20–200 Hz | 0.000 dB |
| low pass | stopband only — see below |
| bell, ≤ 2 kHz | ≤ 0.05 dB |

Cramping is a high-frequency phenomenon, so everything that lives at the bottom of the
spectrum is already exact. The low-pass deviates by up to 25 dB, but entirely *below* its
own corner-region: the digital filter has a double zero at Nyquist, so it rolls off faster
than a 12 dB/oct analog filter would. A low-pass that removes slightly more of what you
asked it to remove is not a defect worth fixing.

## 2. Why it matters more here than in an ordinary EQ

In a hand-driven EQ, cramping is a taste issue — the mixer turns the knob until it sounds
right, and the fact that "Q = 1" meant 0.48 octaves rather than 1.39 never surfaces.

This plugin makes the numbers load-bearing:

- **The agent's stated move must be the move that happens.** `DESIGN.md` §2.2 uses
  *"Air +1.5 dB shelf @ 12k"* as the worked example of a transcript chip, and §5 lets the
  model ask for a region and a shape. 12 kHz is exactly where the error is largest. The
  chip would be describing a filter we are not applying.
- **§4.4 measures the spectrum pre- and post-chain "so the agent can see what its last
  move actually did".** That feedback loop is only worth having if the move matches the
  intent. Right now a broad air lift comes back measuring as a narrow spike, and the agent
  has no way to know why.
- **Band allocation (§4.2) reasons about regions overlapping.** Two bands the allocator
  believes overlap at 10–16 kHz may not overlap at all.

The flagship use case for this product — "a bit more room at the top" — sits precisely in
the band where our filters are least like what we think they are.

## 3. Things that are *not* the fix

### A state-variable filter is not the fix

`DESIGN.md` §4.2 and `STAGE1.md` step 2 both say the SVF was rejected because it "only
implements lowpass / bandpass / highpass" and "has no peaking or shelving mode". That is
true of `juce::dsp::StateVariableTPTFilter` specifically, but not of TPT state-variable
filters in general: Andy Simper's formulation has bell, low shelf and high shelf via
output mixing coefficients, and I implemented and verified all three.

The conclusion is still right, for two better reasons:

1. **It would change nothing.** The TPT SVF uses the same bilinear pre-warp, so it produces
   a response identical to RBJ's to three decimal places — including the cramping. A 16 kHz
   bell measures 0.599 dB at 8 kHz under both. Switching topology buys us exactly nothing.
2. **It is worse under modulation, not better** — contrary to the usual folklore. Jumping a
   `Q = 10`, `+18 dB` bell from 1 kHz to 8 kHz in one step, with a 1 kHz sine passing
   through: DF2T settles with a peak of 0.183 and a worst sample step of 0.118, the SVF
   rings at 0.588 with a worst step of 0.576. The SVF holds far more energy in its
   integrator states and dumps it on the discontinuity.

Worth correcting the stated reason in both documents so it doesn't mislead us in stage 4
when the compressor needs a sidechain filter.

### Oversampling is not the fix yet

Running the EQ at 2× only recovers the 16 kHz bell from 0.475 to 1.132 octaves — still 18 %
narrow — and costs CPU plus either latency or filter quality. A matched design is better
*and* free. Oversampling remains worth revisiting later for nonlinear stages, not for this.

### Linear phase is not wanted

Minimum-phase is correct for a mixing EQ. Linear phase costs latency and pre-ringing, and
gives the agent nothing it can perceive or reason about.

## 4. The fix: matched-magnitude coefficients

Martin Vicanek's *Matched Second Order Digital Filters* (2016) and *Matched Two-Pole
Digital Shelving Filters* fit the biquad coefficients to the analog magnitude response
directly instead of bilinear-transforming the prototype. The result is a plain biquad —
same five coefficients, same `BiquadCoefficients` struct, same TDF-II processor, same
`magnitudeAt()` for the curve display. Only the factory functions change.

### The bell

Measured worst deviation from the intended response over 20 Hz – 20 kHz, `Q = 1`, `fs = 44.1 kHz`:

| `f0` | RBJ `+6` | matched `+6` | RBJ `−6` | matched `−6` |
|---|---|---|---|---|
| 1 kHz | 0.022 dB | **0.006 dB** | 0.022 dB | **0.006 dB** |
| 4 kHz | 0.346 dB | **0.100 dB** | 0.346 dB | **0.105 dB** |
| 8 kHz | 1.299 dB | **0.355 dB** | 1.299 dB | **0.422 dB** |
| 10 kHz | 1.959 dB | **0.486 dB** | 1.959 dB | **0.636 dB** |
| 12 kHz | 2.716 dB | **0.564 dB** | 2.716 dB | **0.816 dB** |
| 14 kHz | 3.540 dB | **0.539 dB** | 3.540 dB | **0.839 dB** |
| 16 kHz | 4.233 dB | **0.384 dB** | 4.233 dB | **0.596 dB** |
| 18 kHz | 3.878 dB | **0.421 dB** | 3.878 dB | **0.531 dB** |

It is better everywhere, including at 1 kHz where there is no cramping to fix.

**The one thing that will bite if missed:** the matched formula is parameterised by the
*pole* Q, not by the EQ Q we expose. For the RBJ peaking prototype the poles sit at
`Q_pole = Q · A` where `A = 10^(gainDb/40)`. Pass `Q` straight through and every Q value in
the plugin silently changes meaning — at `+18 dB` a bell comes out nearly three times too
wide. With `Q · A` the match is exact across the range:

| gain | `Q · A` | `Q · √2` | `Q` as-is | RBJ |
|---|---|---|---|---|
| `+3 dB` | 0.0030 dB | 0.2576 dB | 0.2559 dB | 0.0111 dB |
| `+6 dB` | 0.0064 dB | 0.0064 dB | 0.9881 dB | 0.0224 dB |
| `+12 dB` | 0.0160 dB | 1.7780 dB | 3.5013 dB | 0.0522 dB |
| `+18 dB` | 0.0331 dB | 4.5774 dB | 6.7420 dB | 0.1043 dB |
| `−18 dB` | 0.0335 dB | 8.7483 dB | 6.7419 dB | 0.1043 dB |

(`√2` is in the table because it *looks* right at `+6 dB` — `10^(6/40) = 1.4125` — and is
wrong at every other gain. Easy trap.)

### The high shelf

| `f0`, gain | RBJ | matched |
|---|---|---|
| 8 kHz `+6` | 0.474 dB | **0.037 dB** |
| 10 kHz `+6` | 0.731 dB | **0.071 dB** |
| 12 kHz `+6` | 1.034 dB | **0.114 dB** |
| 12 kHz `+12` | 2.196 dB | **0.241 dB** |
| 16 kHz `+12` | 3.630 dB | **0.370 dB** |

Roughly a tenfold improvement, holding to ≤ 0.40 dB all the way up to `f0 = 20 kHz`.

**Caveat:** the matched two-pole shelf has a fixed slope — no Q parameter. Its slope
happens to sit almost exactly on Q = 0.707, which is our default and the value the agent
will use for nearly everything. Options, in order of preference:

1. Use the matched shelf and drop shelf Q from the UI. Plenty of EQs don't expose it, and
   the agent has no vocabulary for it either.
2. Use the matched shelf when Q is within a hair of 0.707 and fall back to RBJ otherwise.
   Cheap, but the shape would jump as the user drags Q past the threshold.
3. Leave the shelves on RBJ for now and fix only the bell. The shelf error (≈1 dB at 12 kHz)
   is a quarter of the bell error, so this is defensible as a first step.

### Cost, safety and the one regression

- **Safety.** 35,280 bell coefficient sets swept across `fs` 44.1–192 kHz, `Q` 0.1–10, gain
  ±18 dB, `f0` 20 Hz–Nyquist: zero non-finite coefficients, zero unstable poles, gain at
  `f0` accurate to 1 × 10⁻⁵ dB. The shelf sweeps clean too.
- **Cost.** 88 ns per coefficient build versus 11 ns for RBJ. With all eight bands moving
  at once at 44.1 kHz and the current 32-sample sub-block, that is 0.097 % of one core
  against 0.012 %. Irrelevant.
- **The regression.** RBJ's bell has an exact reciprocal: a `−6 dB` cut is the perfect
  inverse of a `+6 dB` boost, to 10⁻¹³ dB. The matched bell is exact at 1 kHz but drifts to
  0.25 dB at 12 kHz. This only shows up if a boost and an equal cut are stacked on the same
  band, which the A/B and undo paths don't do — they restore parameters, not filters. Worth
  knowing before someone writes a test that assumes perfect cancellation.

## 5. Things measured that need no action

- **The 32-sample sub-block scheme is fine.** Sweeping a `Q = 8`, `+18 dB` bell from 300 Hz
  to 3 kHz in 50 ms, updating coefficients every 32 samples versus every single sample:
  peak 0.4029 vs 0.4048, worst sample step 0.0622 vs 0.0624. No clicks, no measurable
  penalty. Per-sample updating would cost 32× the coefficient builds for nothing.
- **Double-precision TDF-II state is well conditioned.** Worst case in our range is a 20 Hz
  high-pass at 192 kHz, poles at radius 0.99954 — twelve orders of magnitude above double
  epsilon. If the state were ever narrowed to `float` this margin drops to about three
  orders; it should stay `double`.
- **Q is a constant width across gain** (1.383 octaves at every gain from 1 to 18 dB), which
  is the right behaviour. But Q is not a bandwidth, and the relationship depends on the
  convention. If the agent tool schema ever exposes width, it should take octaves and let
  the engine convert — never hand the model a raw Q.
- **Changing a band's type without resetting filter state** leaves a tail: switching a
  `+18 dB Q=8` bell at 100 Hz to an 8 kHz high-pass peaks at 0.0105 afterwards versus 0.0006
  with a reset, against a 0.1 input. About 20 dB below the signal and gone in milliseconds —
  optional to fix, and `EqModule::setBand` already has the hook (`needsFilterReset`).
- **24 dB/oct slopes** (deferred in `STAGE1.md`) are confirmed trivial: cascade two sections
  at `Q = 0.54120` and `Q = 1.30656`, which measures −3.010 dB at the corner and −24.07 dB/oct
  below it. No new machinery needed.

## 6. Recommendation

1. Add matched bell coefficients to `BiquadCoefficients`, calibrated with `Q_pole = Q · A`.
   Keep the RBJ functions alongside them so `Tests/BiquadTests.cpp` can assert the new
   design agrees with the old one at low frequencies and beats it at high ones.
2. Add the matched high shelf, and decide the shelf-Q question — recommendation is option 1,
   drop shelf Q.
3. Leave low shelf, high pass, low pass and notch on RBJ. They are already exact where it
   matters.
4. Extend `BiquadTests.cpp` with the width-in-octaves check. That is the assertion that
   would have caught this: every existing test checks gain *at* the corner, and gain at the
   corner was never wrong.
5. Correct the SVF rationale in `DESIGN.md` §4.2 and `STAGE1.md` step 2.

Steps 1–3 are contained: `Biquad.h` gains two factory functions, `EqModule` and the curve
display are untouched because they only ever call `make()` and `magnitudeAt()`.

## 7. Reproducing the measurements

The probe programs live outside the repo (they were scratch work) but each compiles against
`Source/dsp/Biquad.h` alone with no JUCE dependency:

```
cl /nologo /EHsc /O2 /std:c++17 /I Source probe.cpp
```

They cover, in order: shelf and bell response versus the analog prototype at several sample
rates; bell width versus frequency and versus gain; boost/cut reciprocity; pole-radius
conditioning; the 24 dB/oct cascade; a full-parameter-range robustness sweep of the matched
design; the Q calibration comparison; TPT SVF verification; and the two modulation tests.

---

### References

- Martin Vicanek, *Matched Second Order Digital Filters* (2016) — <https://vicanek.de/articles/BiquadFits.pdf>
- Martin Vicanek, *Matched Two-Pole Digital Shelving Filters* — <https://vicanek.de/articles/2poleShelvingFits.pdf>
- Robert Bristow-Johnson, *Cookbook formulae for audio EQ biquad filter coefficients* — <https://webaudio.github.io/Audio-EQ-Cookbook/Audio-EQ-Cookbook.txt>
- Reference implementations of both Vicanek designs in the Faust libraries (`vaeffects.lib`,
  `peaking2Matched` / `highshelf2Matched`, MIT-licensed, by Dario Sanfilippo) —
  <https://faustlibraries.grame.fr/libs/vaeffects/>

---

## 8. Second pass — independent re-verification, and the questions a *visual* EQ asks

Everything in sections 1–7 was re-measured from scratch against the code currently in the
repo, with the matched designs ported verbatim from the Faust library implementations of
Vicanek's two papers rather than re-derived. **All the headline numbers reproduce**: the
promised bell width is 1.388 octaves, RBJ delivers 1.383 at 1 kHz and 0.475 at 16 kHz, the
matched bell's worst deviation at 12 kHz is 0.564 dB against RBJ's 2.716 dB, and the
`Q_pole = Q · A` calibration is confirmed as the only correct one (at 10 kHz, `Q = 2`,
`+18 dB`: 0.695 dB with `Q · A`, 4.72 dB with `Q · √2`, 7.06 dB with `Q` passed straight
through).

One caution worth adding to §4: the matched bell is not uniformly closer to the promised
*width*, only to the promised *response*. At 12 kHz the promised width is 1.388 octaves;
RBJ gives 0.803 (42 % narrow) and the matched design gives 1.582 (14 % wide). It errs on
the opposite side and by a third as much. The response error is what matters and that is
better everywhere, but "matched" does not mean "exact".

### 8.1 The display is not the thing that lies

Worth stating plainly, because it is the first thing to suspect and it is not the problem.
`CurveDisplay` computes its curve with `magnitudeAt` from the same coefficients the audio
thread runs, so the drawn curve is a faithful picture of the filter. Pushing sine tones
through a five-band cascade and comparing the measured steady-state level against the sum
of the drawn per-band curves: worst disagreement **0.0004 dB** across 30 Hz – 16 kHz.

So the user sees exactly the filter they get. What is wrong is one level up — the *labels*.
A band that says `Q = 1` draws and sounds 1.39 octaves wide at 1 kHz and 0.48 octaves wide
at 16 kHz. The display is honest about a filter that is not the one the parameter names
describe.

The node also sits exactly on the curve in both designs, which is the other thing a
draggable UI needs: worst `|gain(f0) − requested|` over the whole parameter range is
2.3 × 10⁻¹¹ dB for RBJ and 3.2 × 10⁻⁷ dB for the matched bell. High-pass and low-pass hit
−3.012 dB at their corner at every frequency tested.

### 8.2 The same preset draws a different curve at a different sample rate

This is the finding that most deserves to be in `DESIGN.md`. Cramping is a function of
`f0/fs`, so with RBJ the *identical saved session* opens as a different EQ when the sample
rate changes:

| bell 12 kHz, `Q = 1`, `+6 dB` | width, RBJ | width, matched |
|---|---|---|
| 44.1 kHz | 0.803 oct | 1.582 oct |
| 48 kHz | 0.878 oct | 1.498 oct |
| 88.2 kHz | 1.211 oct | 1.392 oct |
| 96 kHz | 1.236 oct | 1.391 oct |
| 192 kHz | 1.348 oct | 1.389 oct |

Promised: 1.388 octaves. RBJ varies by 68 % across normal session rates; the matched design
varies by 14 % and is settled by 88.2 kHz. A user who tracks at 48 k and mixes at 96 k
currently gets a visibly different curve from the same numbers, and the agent's stored move
history means something different in each session.

### 8.3 Dragging a node in the top octave

For a mouse-driven EQ the relevant question is what one pixel of travel does. Dragging a
node horizontally across a 900 px log axis, the worst change in the drawn curve between
adjacent pixels:

| band | RBJ | matched |
|---|---|---|
| `Q = 0.7`, `+6 dB` | 0.422 dB | 0.045 dB |
| `Q = 1`, `+6 dB` | 0.580 dB | 0.062 dB |
| `Q = 0.3`, `+12 dB` | 0.461 dB | 0.049 dB |
| `Q = 8`, `±18 dB` | 10.06 dB | 1.45 dB |

Both are continuous — nothing jumps — but the RBJ worst case is always reached in the top
octave, where the filter has collapsed to a fraction of its nominal width and therefore
sweeps far more violently under the cursor than the same band does at 1 kHz. With matched
coefficients a pixel of drag means the same thing everywhere on the axis. This is a feel
issue rather than a correctness one, and it is the one the user will notice without being
told to look.

Dragging a node past the top of the display is also safe in the matched design: at
`f0` = 16 k → 22 kHz on a 44.1 kHz session the bell keeps exactly its requested gain at
`f0`, stays stable, and decays sensibly rather than blowing up.

### 8.4 The shelves can keep their Q question open

§4 offered three options for the fixed-slope matched shelf. Two measurements narrow it:

- The Vicanek shelf's slope best-fits an analog shelf of **`Q = 0.715`** (worst error
  0.084 dB at that Q, over 20 Hz – 20 kHz, 12 kHz `+6 dB`). That is within 1 % of 0.707, so
  option 1 — drop shelf Q and document the slope — costs essentially nothing.
- The matched **low** shelf is also accurate (0.001 dB worst, versus RBJ's 0.000–0.066 dB),
  so all three matched types can be adopted uniformly rather than mixing designs by band.
  There is no accuracy *need* to replace the low shelf; doing it anyway is worth it only for
  the consistency of having one design.

Matched high shelf versus RBJ, `Q = 0.707`, worst error over the audio band: 0.037 vs
0.474 dB at 8 kHz, 0.114 vs 1.034 dB at 12 kHz, 0.370 vs 3.629 dB at 16 kHz `+12`.

### 8.5 Robustness, cost, and the drawing path

- **Robustness.** Roughly 40,000 matched coefficient builds per sample rate across `fs`
  44.1–192 kHz, `Q` 0.1–10, gain ±18 dB, `f0` 20 Hz–Nyquist: zero non-finite coefficients,
  zero unstable poles, zero square roots of negative numbers, and gain at `f0` accurate to
  10⁻⁶ dB. The design does not need guard rails beyond the clamps already in `Biquad.h`.
- **Audio-thread cost.** RBJ bell build 14.3 ns, matched bell 73.9 ns, matched shelf
  138.8 ns. With all eight bands rebuilding every 32 samples at 44.1 kHz — the worst case
  the smoothing scheme can produce — that is 0.016 % of a core for RBJ against 0.082 % for
  matched. Not a consideration.
- **Drawing cost.** `magnitudeDbAt` costs 75 ns, so nine curves at 900 px and 30 fps is
  1.8 % of a core on the message thread. Rewriting it in the `sin²(w/2)` form — no
  `std::complex`, no `std::polar`, agreeing with the current code to 3 × 10⁻¹⁴ dB — brings
  that to 1.14 %. Real but not worth doing on its own; worth doing if the curve ever gets
  redrawn more often or at higher resolution.

### 8.6 A correction to the stated reason for the hand-written biquad

`DESIGN.md` §4.2 and `STAGE1.md` step 2 both justify the hand-written biquad by saying
`juce::dsp::IIR` heap-allocates. That is true of `IIR::Coefficients::makePeakFilter`, which
returns a `ReferenceCountedObjectPtr` — but JUCE also ships
`IIR::ArrayCoefficients<T>::makePeakFilter`, which returns a plain `std::array<T, 6>` and
allocates nothing. The allocation argument does not by itself rule JUCE out.

The hand-written biquad is still the right call, for a reason that gets *stronger* with
this research rather than weaker: `ArrayCoefficients` implements the RBJ cookbook and
nothing else, so it has exactly the cramping documented above and no hook for replacing the
formulas. We keep our own biquad because we need coefficient designs JUCE does not offer.

(The `StateVariableTPTFilter` half of the claim is accurate as written: its
`StateVariableTPTFilterType` really is only `lowpass` / `bandpass` / `highpass`. It is the
generalisation to *all* SVFs that §3 corrects.)

### 8.7 Q is not a width, and the agent should never see it

If the tool schema ever describes width to the model, these are the numbers to convert
with — matched bell, `+6 dB`, measured between the half-gain points:

| `Q` | width |
|---|---|
| 0.3 | 3.70 oct |
| 0.5 | 2.54 oct |
| 0.707 | 1.90 oct |
| 1.0 | 1.39 oct |
| 1.4 | 1.01 oct |
| 2.0 | 0.71 oct |
| 4.0 | 0.36 oct |
| 8.0 | 0.18 oct |

With RBJ these figures are only valid below about 2 kHz. With the matched design they hold
across the whole axis, which is what makes it safe to hand the model a vocabulary of
"narrow / broad" at all.

### 8.8 Verdict, restated

A cascade of biquads remains the right engine for this EQ, and the reasons are the ones a
*visual* EQ cares about: the drawn curve is exact and free (a closed-form magnitude per
band, summed in dB), the node sits on the curve to eleven decimal places, per-band curves
and the summed curve come from the same objects the audio thread runs, and the whole thing
costs under 0.1 % of a core. No alternative structure improves any of that. What needs
replacing is the coefficient *formulas*, and only for the bell and the high shelf.

Order of work, unchanged from §6 and now with the shelf question decided: matched bell with
`Q_pole = Q · A` first (it is the biggest error and the one the agent's flagship "more air"
request lands on), matched high shelf with shelf Q dropped from the UI second, low shelf
optional, and a width-in-octaves assertion added to `BiquadTests.cpp` — that is the test
that would have caught this, since every existing test checks gain *at* the corner and gain
at the corner was never wrong.

### 8.9 Reproducing the second pass

Three probe programs, each compiling against `Source/dsp/Biquad.h` alone:

```
cl /nologo /EHsc /O2 /std:c++17 /I Source probe.cpp
```

They cover, in order: bell width versus frequency and versus sample rate; worst-case
deviation from the analog prototype for bell, high shelf and low shelf; the pole-Q
calibration comparison; a 40,000-point robustness sweep; boost/cut reciprocity;
node-on-curve accuracy; drawn-curve versus measured-audio agreement through a five-band
cascade; per-pixel drag behaviour; coefficient-build and curve-drawing cost.

A first attempt at deriving the matched coefficients here — fitting the numerator by
matching magnitude at DC, `f0` and Nyquist — is recorded as a dead end: it is singular as
`f0` approaches Nyquist (the `1/(Φ₀(1−Φ₀))` term) and produces errors above 40 dB in the top
octave. Vicanek's published fit avoids the Nyquist constraint precisely to sidestep this.
Use the published formulas; do not re-derive them.

---

## 9. What was implemented

All of §6 and §8.8, in `Source/dsp/Biquad.h`:

- **`peakMatched`** replaces the cookbook bell in `make()`, calibrated with
  `Q_pole = q · A`.
- **`lowShelfMatched` / `highShelfMatched`** replace both cookbook shelves. They take no Q
  (option 1 from §4): the design's slope is fixed, `q` is dropped at the DSP boundary, the
  numeric strip disables its Q slider and captions it "Q (fixed)" for shelf bands, and
  scrolling a shelf node on the curve is a no-op. The Q *parameter* is untouched in the
  APVTS, so saved sessions still load and a band switched back to a bell keeps its Q.
- **`peakRbj` / `lowShelfRbj` / `highShelfRbj`** are the old cookbook factories, kept and
  renamed so the tests can measure one design against the other rather than trusting either.
- High pass, low pass and notch are unchanged.
- Below 10⁻⁴ dB of gain every matched factory returns a transparent section: the fits divide
  by differences that vanish at unity gain, and a filter that quiet is neither audible nor
  visible.

Measured on the shipped header, 44.1 kHz — the design predictions hold:

| | RBJ | shipped |
|---|---|---|
| bell width at 12 kHz (`Q = 1`, promised 1.388 oct) | 0.803 oct | 1.582 oct |
| bell worst error at 12 kHz | 2.716 dB | 0.564 dB |
| bell worst error at 16 kHz | 4.233 dB | 0.384 dB |
| high shelf worst error, 12 kHz `+12` | 2.196 dB | 0.241 dB |
| bell worst error at 10 kHz, `Q = 2`, `+18` | 3.367 dB | 0.695 dB |
| 12 kHz bell width across 44.1–192 kHz | 0.803–1.348 oct | 1.582–1.389 oct |

230,400 coefficient sets across four sample rates, every band type, `Q` 0.1–10 and gain
±18 dB: zero unstable or non-finite results, and the bell still hits its requested gain at
`f0` to 6.7 × 10⁻⁶ dB, so the node still sits on the curve. A 0 dB band is transparent to
exactly 0.00 dB. Worst-case coefficient cost — all eight bands rebuilding every 32 samples
at 44.1 kHz — is 0.17 % of one core.

`Tests/BiquadTests.cpp` went from 34 checks to 116. The new ones assert bell width in
octaves against the analog prototype at six frequencies, that the matched design beats RBJ
at every frequency and gain tested, that Q stays calibrated from `+3` to `−18 dB`, that the
shelves track the promised curve and ignore Q, that 20 Hz at 192 kHz survives the fit's
`1/sin⁴(w₀/2)` term, and that nothing anywhere in the range is unstable or non-finite. The
analog prototypes are written out independently in the test file so a mistake in `Biquad.h`
cannot hide inside its own reference.

Two things changed in the tests beyond adding cases. The sine measurement now integrates in
quadrature instead of picking the sampled peak: at 12 kHz on a 48 kHz session there are
four samples per cycle and the sampled peak can sit well below the true one, which reads as
a filter error that is not there. And the shelf assertions compare whole curves rather than
spot values, because a shelf approaches its full gain asymptotically and "reaches 6 dB an
octave up" is simply not true of any shelf.

Still open from §4: the matched bell's boost/cut reciprocity is not exact (0.25 dB at
12 kHz where RBJ is 10⁻¹⁵), which matters only if something stacks a boost and an equal cut
on one band. Nothing does today — A/B and undo restore parameters, not filters — but a test
that assumes perfect cancellation would fail.
