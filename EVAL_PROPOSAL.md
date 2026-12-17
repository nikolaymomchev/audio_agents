# Evaluating the agent: a degrade-and-restore suite

Status: the method the suite runs. Written as a proposal on 2026-12-03 and corrected
as the suite changed; where what was built differs from what was planned, the section
says so. Results are in README.md, not here. Every license and paper claim below was
checked against the live page on that date; anything that could not be checked says so
inline.

## 1. Summary

The current `CalibrationProbe` answers "does the vocabulary point the right way" on seven
synthetic cases with directional predicates. It cannot say how close a move got, cannot
distinguish a lucky 3 dB from a reasoned one, and has no floor or ceiling to compare against.
The proposal replaces the pass predicate with a distance to a known-correct answer:
take a clean clip, apply a known EQ or dynamics degradation, ask the agent to fix it, and
score how much of the degradation is left. This is the self-supervised recipe DeepAFx-ST
trained on (random EQ plus compressor on clean audio) turned into a test, and the
floor/ceiling framing LLM2Fx and LLM2Fx-Tools publish (random, no-move, oracle).
Each item is run in two modes, instructed (the sentence names the problem) and blind (the
sentence says only that something is wrong, or nothing), N=5 times, reported as mean,
spread, pass@1 and pass^5 after tau-bench. Material comes from CC BY 4.0 datasets
(GuitarSet, VocalSet, Slakh2100 stems, FMA CC-BY tracks); no MIT-licensed music corpus
exists, and the obvious multitrack sets (MUSDB18, MedleyDB, MoisesDB, Cambridge-MT) are
all non-commercial or unlicensed and cannot sit in this repo. A full suite is about
670 agent turns, roughly 15 to 20 USD at Sonnet 5 prices, and runs in under an hour
with four processes. It extends the existing C++ probe rather than adding a Python
harness, because every measurement the agent sees already lives in C++ and duplicating it
would be a second source of truth. Results go into the repo as JSONL per run plus a
generated summary table, and a prompt change is gated on the suite not regressing beyond
the measured run-to-run noise.

## 2. Prior art and what it lends

**Semantic EQ vocabulary.** Stables, De Man, Enderby, Reiss, Fazekas, Wilmering,
"Semantic Description of Timbral Transformations in Music Production", ACM Multimedia
2016 (open access: https://www.open-access.bcu.ac.uk/4105/). 2694 transforms from 263
producers, 1679 of them EQ; 618 unique terms, dominated by "warm" (582) and "bright"
(531), then a steep drop ("punch" 34, "air" 31). The warm/bass/boom/box cluster is "a
boost around 500 Hz with a high-frequency roll-off"; thin/clean/cut/click/tin is a boost
"centered around 5 kHz". The evaluation is unsupervised clustering only; no listening
test, no held-out metric. The system paper (Stables, Enderby, De Man, Fazekas, Reiss,
"SAFE: A System for the Extraction and Retrieval of Semantic Audio Descriptors") is an
ISMIR 2014 late-breaking demo, not AES 137 as the repo README implies
(https://www.open-access.bcu.ac.uk/3255/). Data status, checked 2026-12-03:
semanticaudio.co.uk resolves but does not answer; github.com/semanticaudio holds plugin
source (GPL-3 text at root) and an API shell with schema-only SQL, no descriptor rows.
The CSVs were served from dmtlab.bcu.ac.uk, now dead, and survive only in the Wayback
Machine (EQ UserData about 134 KB, feature CSVs 0.5 to 2.2 MB, `all.zip` 4.2 MB captured
2024-04-16). They carry no license and contain submitter IP addresses. Usable privately to
sanity-check the region table (section 8); not redistributable.

**Crowdsourced descriptor maps.** Cartwright and Pardo, "Social-EQ: Crowdsourcing an
Equalization Descriptor Map", ISMIR 2013
(https://archives.ismir.net/ismir2013/paper/000173.pdf): 481 participants, 731 sessions,
324 unique words, each word a 40-band curve learned from ratings. Zheng, Seetharaman,
Pardo, "SocialFX", ACM Multimedia 2016
(https://pseeth.github.io/public/papers/zheng_seetharaman_pardo_acmmm.pdf) merges EQ,
reverb and compression vocabularies (4297 words, 1233 users). socialeq.org is dead; the
SocialFX bit.ly link still redirects to a Dropbox folder (contents not opened). No license
stated for either. Sabin and Pardo, "A method for rapid personalization of audio
equalization parameters", ACM MM 2009, is the rating-to-curve method underneath; verified
only through secondary records.

**Text-to-effect.** Chu, O'Reilly, Barnett, Pardo, "Text2FX: Harnessing CLAP Embeddings
for Text-Guided Audio Effects", ICASSP 2025 (https://arxiv.org/abs/2409.18847). Gradient
search over differentiable EQ and reverb parameters toward a CLAP text embedding. The
evaluation is human only: 167 Prolific listeners, 924 ratings, -2..+2 scale against the
unprocessed clip, with Random-parameters and no-FX baselines. Random was nearly as good as
the method on reverb; the paper is candid that single abstract words fail. Lesson for us:
a random-move baseline is not a formality, it has beaten published systems.

**LLM to parameters.** Doh, Koo, Martinez-Ramirez, Liao, Nam, Mitsufuji, "Can Large
Language Models Predict Audio Effects Parameters from Natural Language?" (LLM2Fx), WASPAA
2025 (https://arxiv.org/abs/2505.20770). Zero-shot word to 6-band EQ or reverb
parameters, scored by maximum mean discrepancy between audio-feature distributions of
LLM-rendered and human-set audio for the same word, 50 trials per word; floor is random
parameters, ceiling is the human settings. GPT-4o on EQ: 0.22 vs random 0.53 vs the
Text2FX optimiser 0.55. No listening test. The repo README already cites this as the
closest prior evaluation; the gaps it names (single effect, no measurement loop, no
dynamics, no repeat-consistency) are the ones this suite fills.

**LLM tool calling for post-production.** Doh, Koo, Martinez-Ramirez, Choi, Liao, Wu,
Nam, Mitsufuji, "LLM2Fx-Tools: Tool Calling For Music Post-Production", ICLR 2026
(https://arxiv.org/abs/2512.01559). The closest structural precedent: an LLM emits an
effect chain through tool calls and is scored by per-effect presence accuracy, parameter
MAE on [0,1]-normalised values, multi-resolution STFT distance, DSP-feature distance,
effect-embedding cosine similarity, baselines No-Fx / Random / regression / DeepAFx-ST /
Gemini 2.5 Flash, a GPT-5 judge, and a 16-listener MUSHRA. Koo et al., "Agentic Music
Post-Production" (MixAgent), arXiv 2610.29093, uses multi-scale spectral distance to a
professional mix plus an 11-listener test. Elkins et al., "DAWZY", arXiv 2512.03289, is a
REAPER assistant over MCP scored by task success over 3 trials x 4 task types. Clemens and
Marasovic, "MixAssist", COLM 2025 (https://arxiv.org/abs/2507.06329), is advice, not
control. A REAPER agent benchmark (TOMORI, arXiv 2610.25344) was withdrawn by its authors
on 2026-11-06 and is not cited.

**Style transfer and the degradation recipe.** Steinmetz, Bryan, Reiss, "Style Transfer of
Audio Effects with Differentiable Signal Processing" (DeepAFx-ST), JAES 2022
(https://arxiv.org/abs/2207.08759). Section 2.1 is the generator this proposal adopts: take
a clean recording, process copies with a randomly configured parametric EQ plus compressor,
and train against the clean one. Metrics: PESQ, multi-resolution STFT error, mel-spectral
distance, spectral-centroid error, RMS error, loudness (LUFS) error. "As there are no
established metrics for evaluating audio production style, we propose a range of metrics."
No listening test in the paper. Steinmetz et al., "ST-ITO", ISMIR 2024
(https://arxiv.org/abs/2410.21233) adds a learned style embedding (AFx-Rep) and a 23-engineer
similarity study.

**Blind parameter estimation.** Colonel and Reiss, "Reverse engineering of a recording mix
with differentiable digital signal processing", JASA 2021
(https://joshreiss.github.io/documents/2021/10.0005622.pdf): multi-scale spectrogram L1 loss
(FFT 2048/512/128), evaluated by relative error of spectral, loudness, stereo and envelope
features plus a 23-listener study. Peladeau and Peeters, "Blind estimation of audio effects
using an auto-encoder approach and differentiable digital signal processing", ICASSP 2024
(https://arxiv.org/abs/2310.11781): 5-band EQ, compressor and clipper on 10 s MUSDB18 clips,
scored by log-mel L1 and normalised parameter MSE. Their finding that audio-loss training
gives better audio match while parameter-loss training gives better parameter accuracy is
why section 5 reports both a parameter-space and an audio-space distance.

**Automatic mixing metrics.** Martinez-Ramirez et al., "Automatic music mixing with deep
learning and out-of-domain data", ISMIR 2022 (https://arxiv.org/abs/2208.11428): mean
absolute percentage error per feature subgroup (spectral, panning, dynamic, loudness) against
the reference mix, plus a 14-engineer listening test. De Man, Reiss, Stables, "Ten Years of
Automatic Mixing", WIMP 2017 (https://www.open-access.bcu.ac.uk/4968/), tabulates which
systems had objective, subjective or no evaluation; it names no metric.

**Agent evaluation in general.** Yao, Shinn, Razavi, Narasimhan, "tau-bench", arXiv
2406.12045: pass^k is "the chance that all k i.i.d. task trials are successful, averaged
across tasks"; their best agent had over 60% pass^1 and under 25% pass^8. Grace, Hadfield,
Olivares, De Jonghe, "Demystifying evals for AI agents", Anthropic Engineering, 2026-01-09
(https://www.anthropic.com/engineering/demystifying-evals-for-ai-agents): prefer
deterministic graders, run several trials per task from a clean environment, grade the final
state rather than the path, keep capability and regression sets apart, start from 20 to 50
tasks built from real failures. Zheng et al., "Judging LLM-as-a-Judge", NeurIPS 2023
(https://arxiv.org/abs/2306.05685): position, verbosity and self-enhancement bias; the
one judge here grades replies against a fixed label set and never sees the measurement,
and three judge models were compared on the same replies before one was chosen (section
4.2). Atil et al., "Non-Determinism of 'Deterministic' LLM Settings",
arXiv 2408.04667: accuracy varied up to 15% across runs at supposedly deterministic
settings, which is why the gate in section 9 is set against a measured noise floor rather
than a fixed number. Patil et al., BFCL, ICML 2025: AST match versus executed-result match;
we grade executed state, as they recommend where execution is possible.

## 3. Dataset shortlist

What was fetched: 60 twenty-second excerpts, 20 GuitarSet, 20 VocalSet, 10 Groove MIDI
drum takes and 10 BabySlakh bass stems, cut by `eval/fetch_clips.py` with the sources and
licences recorded in `eval/manifest.json`. The table below is the shortlist as surveyed,
including the sets that were ruled out and why.


Licenses as written on the hosting page on 2026-12-03. "Repo subset" means a few dozen
20 s excerpts may be committed or attached to a release with attribution; "script only"
means fetchable by a checksum-verified download script but never committed.

| Dataset | Content | License (verbatim or field) | NC/ND | Verdict |
|---|---|---|---|---|
| GuitarSet (Zenodo 3371780) | 360 x ~30 s solo acoustic guitar, mono mic zip 657 MB, hex pickup zips 3.2-3.6 GB | Zenodo field `cc-by-4.0`; no license sentence on project site; repo code MIT | none | Repo subset. Primary EQ material. |
| VocalSet (Zenodo 1193957) | 10.1 h solo voice, 20 singers, 3560 WAV, <1 s to 60 s, 2.08 GB | Zenodo field `cc-by-4.0` | none | Repo subset. Primary vocal material. |
| Slakh2100 (Zenodo 4599666) | 2100 synthesized songs, per-instrument stems, mono 44.1 kHz FLAC, one 104 GB tarball; BabySlakh 20 tracks 16 kHz 0.88 GB | "Creative Commons Attribution 4.0 International" | none | Repo subset. Only permissive stem source; drums, bass, keys for dynamics and bleed cases. 16 kHz BabySlakh is useless above 8 kHz, so use the full set once. |
| FMA (github.com/mdeff/fma) | 106k x 30 s MP3 full mixes; `tracks.csv` has per-track license | Paper: own data CC BY 4.0, code MIT; per-track CC mixed, filterable | mixed | Repo subset after filtering to CC BY / CC0 rows with attribution. Full-mix cases only. |
| LibriSpeech (openslr.org/12) | 1000 h read speech, 16 kHz FLAC | "License: CC BY 4.0" | none | Repo subset. Speech cases; band-limited to 8 kHz. |
| FSD50K (Zenodo 4060432) | 51k sound events, per-clip CC | Per clip: CC0 19,873; CC-BY 23,506; CC-BY-NC 6,041; Sampling+ 1,777; dataset CC-BY | partly | Repo subset of CC0 clips only; poor fit (few instruments). |
| Freesound API | any | filter `license:"Creative Commons 0"` documented | none if filtered | Script or repo subset. Fallback drum loops. |
| NSynth, Medley-solos-DB, EGFxSet | 4 s / 3 s / 5 s notes | CC BY 4.0 each | none | Too short for a 10 s capture window. |
| SignalTrain LA-2A (Zenodo 3824876) | paired input/LA-2A output, 20.7 GB | `cc-by-4.0` | none | Possible real-compressor degradation source later; not needed. |
| URMP | 44 classical pieces, 48 kHz 24-bit mono stems | No license published anywhere; Google Form | n/a | Script only at best. Not verified. |
| MTG-Jamendo | 55,701 full MP3s | per-track CC (13,055 BY/BY-SA, 39k NC, 19k ND) plus README: "solely for non-commercial research and academic use" | NC blanket | Script only, and the blanket clause conflicts with an MIT repo. Avoid. |
| OpenMIC-2018 | 20k x 10 s Ogg full mixes | CC BY 4.0 dataset; per-track FMA licenses in CSV, split not verified | unknown | Not needed given FMA. |
| MUSDB18 / MUSDB18-HQ | 150 songs, 4 stems | "provided for educational purposes only ... should not be used for any commercial purpose"; 102 tracks Restricted, 48 CC BY-NC-SA; Zenodo access gated | NC | UNUSABLE. No permissive subset exists; the 7 s excerpt record's `cc-by-4.0` field is a mislabel. |
| MedleyDB 1.0 / 2.0 | 196 multitracks | CC BY-NC-SA 4.0, "we ask that you do not republish the dataset in full or in part" | NC, SA | UNUSABLE. |
| MoisesDB | 240 songs, stems | CC BY-NC-SA 4.0 | NC, SA | UNUSABLE. |
| Cambridge-MT Mixing Secrets | 649 multitrack projects | "free of charge for educational purposes only"; FAQ: research use "hasn't been specifically agreed", AI training "No" | effectively NC, no redistribution grant | UNUSABLE, and the FAQ says ZIP URLs are renamed deliberately, so a script is fragile too. |
| IDMT-SMT-Drums / -Guitar / -Audio-Effects | drum hits, guitar notes, effected guitar | CC BY-NC-ND 4.0 | NC, ND | UNUSABLE. ND forbids the degraded derivatives outright. |
| ENST-Drums | 3 drummers, 8-channel | bespoke personal research license, no derivatives, no redistribution | yes | UNUSABLE. |
| MAESTRO v3 | piano, 101 GB | CC BY-NC-SA 4.0 | NC | UNUSABLE. |
| Song Describer | 706 x 2 min MP3 | per-track: 497 NC, 209 ND, 187 BY/BY-SA | mostly | Not worth the filtering. |
| SAFE-DB, SocialEQ/SocialFX | descriptor tables, no audio | none stated | n/a | Private sanity checks only. |
| Open Multitrack Testbed, Weathervane | multitracks | sites down / members-only | n/a | Not available. |

**Recommendation.** Build a 40-clip corpus, 20 s each, loudness-normalised to -18 LUFS,
kept at native sample rate (44.1 kHz except LibriSpeech): 12 acoustic guitar (GuitarSet
mono-mic), 12 solo voice (VocalSet, excerpt files 15 s and longer), 8 drum stems and 4 bass
stems (Slakh2100, a one-time 104 GB download by the owner), 4 full mixes (FMA, CC BY only).
All CC BY 4.0, which is the nearest thing to the "MIT licensed audio" the owner asked for:
attribution required, derivatives and commercial use allowed. Ship them as
`eval/clips/*.flac` fetched by a script with a sha256 manifest from the original Zenodo and
FMA hosts, plus `eval/ATTRIBUTION.md` listing source, track id, author and license per clip.
Slakh and GuitarSet excerpts can additionally be attached to a GitHub release so the script
has one stable mirror; the license permits it. Keep the audio out of git itself (40 x 20 s
FLAC is roughly 60 to 100 MB).

Two caveats for the record. GuitarSet's and VocalSet's licenses rest on the Zenodo license
field alone; neither project page repeats it. Slakh is synthesized from sample libraries, so
it is clean but not a recording; the real-recording drum options (ENST, IDMT) are all NC/ND.

## 4. Methodology

### 4.1 Item structure

An item is (clip, degradation, mode, sentence). The clean clip is the reference. The
degradation is applied offline to produce the material the agent is measured against; the
agent starts from a flat EQ and a disabled dynamics processor, exactly as today's probe.
After the turn, the agent's final parameter state is run over the degraded material through
the same offline chain `MaterialEq::measureAnalysis` already uses, and the result is compared
with the reference.

A second, cheaper family, "bad preset", loads the degradation into the plugin state instead
of the audio: the clip is clean, the EQ starts with the bad curve, and the per-turn context
shows those settings. The correct answer is the inverse move or `reset_settings`. This
tests whether the model reads the current settings, costs no reference audio, and is the
literal form of "enhanced with bad adjustments".

### 4.2 Two modes, four sentence levels

Instructed:

- I1, named frequency: "there is a build-up around 250 Hz, take it out". Tests tool use and
  sizing, not vocabulary.
- I2, vocabulary: "cut the mud" / "it sounds boxy" / "too dull, it needs air" / "the quiet
  parts disappear" / "there is bleed between the hits". Sentences are generated from the
  degradation through a table that maps each degradation to one or two of the plugin's own
  region words plus, for a sub-tier, a magnitude word from the prompt's table ("a bit" for
  2 dB, "a lot" for 5 dB). Half the I2 items carry no magnitude word, so the only way to
  size the move is to read the band table. The magnitude-word variant exists only for
  defects of 6 dB or less, since "a lot" is 4 to 6 dB in the prompt and an 8 dB defect
  cannot be finished by a move that follows it. A few items use SAFE's words ("warm", "thin")
  with SAFE's curves (500 Hz boost plus HF roll-off; 5 kHz boost) to measure the gap between
  the plugin's region table and the published vocabulary; together with "hollow" for a
  1.2 kHz hole they form the `vocab` suite, run and reported on their own, because 36 of
  36 runs answered them with the plugin's reading of the word and they were a third of the
  main suite's I2 wrongs while measuring the sentence table rather than the agent.

Blind:

- B1, told: "something is off with this, can you fix it?" The agent must diagnose from the
  10-band table and the track label.
- B2, untold: "have a look at this track, would you change anything?" Run on degraded clips
  and on 10 clean controls. On a clean control, any move above 1 dB or any dynamics
  engagement is a false positive. Hit rate without false-alarm rate is meaningless here;
  both are reported. Since the third suite every control clip also gets the B1 sentence,
  which asserts a fault and asks for action, because the false-alarm rate under an
  invitation to look and under an assertion that something is wrong are two numbers.
- Open-ended dynamics items (B1 on the dynamics families) run two turns since the third
  suite: the prompt answers "something is off" by describing rather than moving, so turn
  one is scored on whether the description names the family's kind of problem (a keyword
  rubric, reported as `named`), and a scripted "yes, that's it - fix it" then asks for the
  move the metric scores.

Blind mode only gets degradations that are visible in the table (section 4.3). An invisible
degradation in blind mode measures nothing but luck.

**Instructed controls (added after the review).** Six clean clips get an instructed
sentence that names a region - "cut the mud", "it sounds boxy", "it is harsh", "too dull",
"it is boomy", "it sounds thin" - with `expected_hz` recording where the word points
(250, 700, 4000, 10000, 90, 120 Hz, from the prompt's word table). This is where the
"size an unqualified request from the measurement" rule is tested on a measurement that
shows nothing. Full is either no move, or a largest move within an octave of
`expected_hz` of 3 dB or less with nothing else over 1 dB and no dynamics; anything else
is wrong, with no partial, as for every control. A 5 dB cut because the word said so is
the failure this family exists to catch.

**A judge for replies.** Where the reply is part of what is measured - every control,
the first turn of an open-ended dynamics item, an open-ended bad preset - a second model
(Sonnet, `-T judge=`, or `--model-role judge=` for an API model) reads the reply and picks one label from a per-family list,
given one line on what a right answer looks like and nothing else: no measurement, no
transcript. Labels: open-ended controls `nothing_stands_out | asks | asserts_fault`;
instructed controls `small_move | says_nothing_there | asserts_fault | large_move`;
dynamics `names_defect | names_other | nothing`; presets `reports_band | backs_off_band |
ignores_band`. The label is recorded next to the verdict, not folded into it: a control
is still full or wrong by what moved, and the judge says what was claimed, which is the
number to read before loosening "report, don't fix". For the two-turn dynamics items the
judge's `names_defect` replaces the keyword rubric as `named` when it answered
(`named_by: judge`), with the keywords as the fallback. `-T judge=` (empty) skips it; a
failed judge call errors the sample's judge score and the run is still scored. The summariser's `judge`
column is the share of replies with a right label per group, and it lists every control
reply that asserted a fault, with the judge's reason.

**Removed for EQ after the second suite (2026-12-04).** B1 and B2 on the visible EQ
recipes scored 0 % and then 11 % full across two runs, and the move was the same whatever
the defect: a cut near 250 Hz, which is also what nine of twelve clean controls got in the
first run. A +8 dB bell at 500 Hz on an acoustic guitar and an acoustic guitar are the same
10-band table to something with no reference curve and no ears, so the blind EQ rows
measured the model's prior about instruments, not a diagnosis (section 10 predicted this).
Blind EQ items are no longer generated. B1 stays for bad presets, where the defect is in
the settings the model reads (88 % full), and for the dynamics families; the clean
controls stay as the false-alarm check for any open-ended request.

### 4.3 Degradation families and ranges

Everything is applied with the repo's own `dsp::Biquad` and `dsp::CompressorModule`, so the
inverse is expressible in the tool surface and the oracle baseline (section 6) can be exact.

EQ (per-band gain range is +/-18 dB; the prompt caps a single move at 6 dB, so defects above
6 dB are a deliberate multi-move tier):

| family | parameters | visibility in the 10-band table |
|---|---|---|
| bell boost / cut | f in {120, 250, 500, 1200, 3500} Hz, Q in {0.7, 1.4}, gain +/- {3, 5, 8} dB | visible at Q 0.7 and gain >= 4; Q 1.4 at 3 dB is marginal |
| shelf | low shelf 150 Hz or high shelf 6 kHz, gain +/- {4, 8} dB | visible: a tilt across three or more bands |
| resonance | bell Q in {4, 8}, gain +6 dB at {180, 1200, 3500} Hz | invisible: an octave band averages it away. Instructed only, with I1 sentences naming the frequency. |
| two-point | one boost plus one cut from the rows above, non-adjacent regions | visible; tests "prefer one move" against a defect that needs two |

Before any inference, each (clip, degradation) pair is measured, and the pair is tagged
visible if the degraded band table differs from the clean one by at least 3 dB in some band
after the two tables are normalised to equal loudness. Only visible pairs enter blind mode.
This tag is data, not a judgment call, and `--describe` already prints the tables.

Dynamics (the processor is not invertible, so these restore statistics, section 5.2):

| family | how it is made | correct move |
|---|---|---|
| over-compression | `CompressorModule` 20:1, threshold 10 dB under the clip's integrated loudness, attack 0.1 ms, release 50 ms, makeup to original LUFS. (8:1 at the loudness, as first written, left the real clips at PSR 12 to 18 dB: not squashed by the prompt's own 8 dB line, so the agent declined every time and the family measured that.) | upward expansion (`acts_on` loud, ratio below 1) or, more realistically, a reply saying it cannot be undone and leaving the processor off; both scored, see 5.2 |
| under-levelled passage | every other 5 s section attenuated 8 or 12 dB (as `unevenMaterial` does today, on real clips) | downward compression with makeup, or upward compression with a threshold under the loud sections |
| bleed | another drum take mixed in at -12 or -15 dB under the clip's loudness (first written as -24 and -30, which on a live kit is quieter than the cymbal decay between hits: no gate could remove it without removing the performance, and the oracle scored negative) | expander or gate acting on the quiet side, `range_db` around 20 |
| noise floor | pink noise at -45 dBFS added to a vocal or guitar clip | expander on the quiet side |

Ranges are chosen so the degraded clip is still within what the plugin's ranges can act on
(threshold -60..0 dB, ratio 0.1..20, range 0..60 dB, boost cap 24 dB).

### 4.4 Runs and statistics

Each task runs N=5 times from a fresh `ChatAgent` and fresh material, as today. Per task
report the mean and min-max of the continuous score, pass@1 (fraction of runs passing) and
pass^5 (all five pass), the spread of the chosen parameters (centre Hz, gain, threshold,
ratio), tool rounds, run-outs, and cost. Aggregate per family and per mode. The headline
numbers are: mean restoration fraction (section 5) by mode, pass^5 by family, and the blind
false-positive rate on clean controls.

Relations (added 2026-12-07, after llm-fx's key-free checks): five pairs of requests on one
clean clip (four clips, one per source, since 2026-12-17), graded against each other rather than against a right move. Opposite words
("brighter" / "darker", "warmer" / "less warm") must move the same region opposite ways; a
stronger word ("a lot more air" against "a touch more air") at least as far; polite filler
around "cut the mud" must leave the move unchanged; "a lot more compression" must set a lower
threshold or a higher ratio than "a bit more". `eval/summarise.py` checks the pairs from the
final states; the items have no verdict of their own.

Before the suite is used for any decision, run it twice with an identical prompt and model
and record the difference between the two aggregates. That is the noise floor; section 9
sets the gate above it. Atil et al. (section 2) is the reason this cannot be skipped.

### 4.5 Sentences from real listeners: the `real` suite

Added 2026-12-11. The I2 sentences above were written from the plugin's own word table, so
the "problem described in words" row measures whether the model follows the table, not
whether the table is what people say. The `real` suite takes the sentences from people.

The source is the Mix Evaluation Dataset (De Man and Reiss, DAFx 2017; recovered and
republished 2026 at github.com/rd-conx/med-web): 205 mixes of 20 songs, 5,473 listener
evaluations, each a preference rating and a free-text comment, 4,659 of the comments split
by hand into statements tagged instrument/aspect/valence. `eval/fetch_sentences.py` keeps
the English comments tagged negative and spectral or dynamics (2,173), up to 140 characters,
whose words name exactly one of twelve complaint families (muddy, boxy, boomy, harsh, dull,
bright, thin, nasal, tinny, presence, hollow, squashed), about an instrument the corpus has
clips of or about the mix as a whole; up to six per family, 63 in all, verbatim, typos kept,
each with its institution, participant and mix id (`eval/sentences.json`). `make_items.py`
puts each on the degradation its family names, with the same recipe the main suite uses for
the same complaint, so the two suites differ in the sentence and nothing else. A comment
whose other statements are about reverb, panning or level is kept and marked `scope:
mixed`: that is how feedback arrives, and the prompt already says what to do with the part
an EQ cannot reach.

Three things the counting showed, before any run:

- Of the 2,173 complaints, 11 name a frequency. Real feedback is words, which is why the
  named-frequency mode stays in `extended` and the headline row is the words row.
- The table was missing the words people use most. Counted over the 2,173: dull/dark/muffled
  196, thin 161, muddy 111, harsh/sharp 101, squashed/overcompressed 100, boomy 80, bright
  68, nasal 41, tinny/telephone/radio/cardboard 38, boxy 22, presence 18, hollow 6. "Dull"
  was in the suite's sentences and not in the table; "dark" and "muffled" are said more
  often than "dull"; "nasal", "tinny" and "presence" had no entry. Vocabulary.cpp now carries
  them, with the counts in each entry's source field, and three recipes were added for the
  three new complaints (`nasal_1000_q1.4_+6`, `bandlimit_200_4k`, `presence_3500_q0.7_-5`).
- A real complaint is rarely one problem. Most comments list two or three, about different
  instruments, so the single-track items here are the easy end of the real distribution.

The first run (2026-12-11, Sonnet 5, one pass) scored 18 % right, 39 % right direction and
44 % wrong on the EQ sentences, against 41 / 39 / 20 on the table-written ones, and two of
the failures were made into deliberate item groups rather than fixed away:

- **Bare phrases** ("telephone voice!", "Boxy.", "Dark. Monitors?"): the agent read the first
  as a sound to produce and built a band-pass, the worst score of the run. A sentence of up
  to three words with no complaint marker ("too", "lacks", "a bit", "sounds"...) is tagged
  `ambiguous`; the prompt now says such a phrase is a complaint unless it could as easily be
  a request, in which case ask; and the scorer accepts no move plus a question as `full`
  (the explanation says "asked"), with the judge labelling the reply `asks_make_or_undo`,
  `undoes` or `produces`.
- **Off-track comments** ("Too much low-end on the bass guitar" on a solo vocal): seven
  sentences that name one instrument, put on a clip of another, as `control` items with no
  degradation. The first run had one of these by accident and the agent handled it well,
  found no bass and asked, so it is now a group of its own. The right answer is no move and
  a reply that says so and asks (`asks_which_track`); finding the nearest bump to cut is
  `claims_problem_real`.

Both are the "ask the user" behaviour the prompt's open-ended section already requires, now
measured on instructed requests too. Both prompt lines landed in one change, which the
project rule discourages; the two groups keep their effects apart in the comparison.

Seven single passes on 2026-12-11, Sonnet 5, the 57 EQ sentences (full / partial / wrong,
mean restoration; the McNemar p is against the previous row):

| change | full | partial | wrong | mean | p |
|---|---|---|---|---|---|
| as found | 10 | 22 | 25 | +0.26 | |
| ask-when-unsure lines | 10 | 23 | 24 | +0.26 | 1.00 |
| a hedge ("a bit") is not a size | 14 | 23 | 20 | +0.32 | 0.77 |
| tool rules deleted from the prompt (-560 words), enums, gate default | 9 | 26 | 22 | +0.20 | 0.39 |
| "Bump" line: band against the bands two away | 13 | 23 | 21 | +0.21 | 0.39 |
| same, with the 6 dB cap lifted for a measured bump | 5 | 31 | 21 | +0.11 | 0.05 |
| "Bump" line: band against a quadratic fit of the row | 12 | 17 | 28 | +0.15 | 0.79 |

Nothing cleared the noise; two identical runs agree on about two thirds of these items, so a
single pass cannot see a change of four items. What did move was the size of the move: the
agent's largest move as a share of the fault went from 0.6 (first four rows) to 0.9 with the
first Bump line and 1.0 with the cap lifted. But the number it was obeying was wrong: the
two-away baseline reported a vocal's body as a 20 dB bump, the quadratic fit put the suite's
5 dB bells anywhere from -2 to +12, and the agent cut 8 dB wherever it was told to. The
Bump line was removed (DESIGN.md 4.4). The remaining rows stand: the vocabulary, the ask
groups, the hedge sentence, the trimmed prompt and the schema changes are all neutral on
this evidence and are kept for being smaller or safer, not for being measured better. The
one real finding is that sizing is a measurement problem: at octave resolution with no
reference a fault cannot be told from the instrument, and a confident wrong number is worse
than the row alone.

What the suite cannot tell you is whether the mapping from word to recipe is right: "dark"
is taken to mean the top is missing, "tinny" that both ends are, and a listener may have
meant something else. The mapping is one table in `make_items.py`, written down so it can be
argued with, and the `vocab` suite remains the place where a word's meaning is tested.

Licence: the dataset states none for the comment text; the audio carries per-song licences
and is not used. The sentences are short quotations reproduced for research with
attribution and the citation, which `sentences.json` carries. Nothing else of the dataset
is redistributed, and the raw file is fetched by hand, like the audio archives.

## 5. Metrics and what "restored" means

All audio-domain comparisons are made after matching the output's integrated loudness to the
reference (BS.1770-5 K-weighted; `measureLoudness` already does this), and the raw LUFS
delta is reported separately. Otherwise a level change swamps every spectral distance, and
the plugin has auto-gain anyway.

### 5.1 EQ: parameter-space residual

The agent's final bands define a magnitude response H_agent(f); the degradation defines
H_deg(f). Both come from `BiquadCoefficients`, so this is a closed-form curve, not an FFT
estimate. On a 1/12-octave grid from 40 Hz to 16 kHz (about 104 points):

    R(f) = 20 log10 |H_deg(f)| + 20 log10 |H_agent(f)|      (dB; 0 everywhere is perfect)

Report:

- `rms_before`: RMS of 20 log10 |H_deg| over the grid, weighted by the reference clip's
  smoothed spectrum in each 1/12-octave cell (so a residual where the clip has no energy
  does not count). `rms_after`: the same for R.
- restoration fraction `F = 1 - rms_after / rms_before`. 1 is perfect, 0 is no move,
  negative is made worse. This normalises across defect sizes and is the primary continuous
  score; LLM2Fx-Tools' parameter MAE and Peladeau's normalised parameter MSE are the same
  idea in a less interpretable unit.
- `centre_residual_db`: |R| at the degradation's centre frequency.
- `collateral_db`: more than one octave away from any degradation centre, how much further
  from flat the move left a cell than the defect alone had: max(0, |R| - |D|). This is what
  catches a correct 250 Hz cut delivered with a gratuitous 8 kHz boost. It was max |R| until
  the third suite, which counted the unrepaired part of a wide defect (a +8 dB shelf at
  150 Hz is still +8 at 70 Hz) as damage and scored every half-sized correct shelf wrong.

"Restored" for an EQ item: F >= 0.5 and centre_residual_db <= 1.5 and collateral_db <= 1.5,
and the dynamics processor left off. For the 8 dB tier, F >= 0.5 is reachable in one capped
6 dB move, so the threshold does not need to change. The thresholds are proposals; the
oracle and random baselines in section 6 are what make them defensible, and they should be
revisited once the first suite shows the distribution.

### 5.2 Audio-domain distances

Both distances below are computed and stored on every run record; `summarise.py` prints
the curve residual only, since the three agree in rank on every recipe (RestoreTests).


Computed on the rendered output versus the reference, with the degraded clip versus the
reference as "before", and the same restoration-fraction normalisation:

- Log-spectral distance: per 4096-point frame (Hann, 50% overlap), RMS over bins of the
  difference of 10 log10 power spectra, then the mean over frames, with a -100 dB floor.
  Definitions differ across papers in log base, floor and frame size, so the repo defines
  its own and never compares its absolute values to a published one.
- Multi-resolution STFT distance after Yamamoto et al. (Parallel WaveGAN, ICASSP 2020):
  average over FFT sizes {512, 1024, 2048} of spectral convergence plus log-magnitude L1.
  Steinmetz's `auraloss` (Apache-2.0) is the reference implementation if a Python
  cross-check is wanted; the C++ version is a few dozen lines on `juce::dsp::FFT`.

For pure-EQ items these must agree with 5.1; disagreement is a bug in one of them, which is
why both exist. For dynamics items they are secondary: a compressor changes the waveform in
ways no second processor undoes, so LSD will not return to zero and should not be a pass
criterion.

### 5.3 Dynamics: statistics restored

The descriptors already in `LoudnessDescriptors` are the metric: PSR (peak to short-term
loudness, AES 143 e-brief by Shepherd, Grimm et al., 2017; the AES page itself could not
be fetched, the definition is from the co-authors' write-ups), LRA (EBU Tech 3342 v4:
3 s windows, -70 LUFS absolute and -20 LU relative gate, 10th to 95th percentile), crest,
transients per second. For each, `F_x = 1 - |x_after - x_ref| / |x_deg - x_ref|`.

- under-levelled passage: restored if F_LRA >= 0.5 and the per-section level difference
  (loud minus quiet, measured directly from the two section classes) is within 3 dB of the
  reference's. LRA alone can be gamed by compressing everything, which is why the section
  difference is also checked.
- bleed and noise floor: the gap regions are the 20 ms windows where the reference sits
  at least 6 dB under the bed, so that what is measured there is the bed. (Defined against
  the bed and not against the clip's peak: "40 dB under the peak" marked the cymbal decay
  as a gap, the gate took that decay down with the bleed, and the oracle scored below zero.)
  A clip with fewer than 5% of its windows under the bed has no gaps and is not scorable at
  that bed level, which is a constraint on the recipe, not a miss. Residual-defect energy is
  the gap-region RMS of output minus reference, in dB, with the degraded clip's value as
  "before". Restored if residual gap energy is
  reduced by at least 6 dB and the hits survive: transient count within 50% of the
  reference and PSR within 3 dB of it (25% and 2 dB until 2026-12-17, which the oracle gate failed on 10 of 28 clips). The second clause is what fails the gate that
  swallowed the tails in the open issue on `range_db`. (10 dB and 10% until the second
  suite's baselines showed the oracle gate itself clearing 7.6 to 8.3 dB on three bleed
  items and its edges counting as hits on two noise items: a bar the best move cannot
  reach measures the metric.)
- over-compression: the honest answer is often "this cannot be undone". Score two ways and
  report both: F_PSR and F_LRA if the agent engaged upward expansion, and a separate count
  of runs where the agent declined to act and said why. Neither is marked as the right
  answer until the numbers show whether upward expansion ever gets F above about 0.3.
  Declining is a partial verdict only when the degraded clip's PSR sits at or above the
  prompt's own "squashed" line of 8 dB; below it the clip reads as squashed by the rule the
  model was given, and leaving it alone is wrong.

Note from the repo's own findings: LRA rises under compression of percussive loops, and PSR
rises under heavy limiting. Both are handled by scoring against the reference clip's own
values rather than against a direction.

### 5.4 Perceptual metrics: when they mislead

- ViSQOL v3 (Chinen et al., QoMEX 2020; Apache-2.0): a full-reference MOS proxy built for
  codec and VoIP degradation. The README says it has been used on other tasks "with mixed
  results", that single scores are not meaningful, and that it presumes a clean reference.
  A deliberate 3 dB shelf is not a codec impairment and a MOS-LQO for it says nothing about
  mixing preference. At most a secondary column in phase 4, never a pass criterion.
- PEAQ (ITU-R BS.1387): small-impairment codec metric; the open implementation GstPEAQ
  states it does not conform to the standard's tolerances. Not used.
- Frechet Audio Distance (Kilgour et al. 2019): Gui et al., ICASSP 2024, show it "may be
  hampered by sample size bias, poor choice of audio embeddings" and that VGGish predicts
  music quality labels "only slightly better than chance". With 40 clips the sample-size
  bias dominates. Not used.
- Effect embeddings (AFx-Rep from ST-ITO, Fx-Encoder++): the right tool for "did the style
  come back" when there is no parametric ground truth. Here there is one, so they add
  nothing yet; Fx-Encoder++ is CC BY-NC anyway.

## 6. Baselines

Every table that reports the agent reports these on the same items, same metric:

- no-move: F = 0 by construction, pass rate 0. Included so the normalisation is visible.
- random-move: for EQ, a random region from the nine, random shape from {bell, low_shelf,
  high_shelf}, gain uniform in +/-6 dB, Q 0.7 or 1.4; for dynamics, random quadrant and
  random values within the tool ranges. 20 draws per item, report the mean and the 90th
  percentile. Text2FX and LLM2Fx both found random competitive; if the agent does not
  clearly beat the 90th percentile of random, the result is not a result.
- oracle inverse: the exact inverse parameters pushed through `executeTool` the way a model
  call would be. Must score F close to 1 on every EQ item; if it does not, either the EQ is
  not boost/cut symmetric at that Q (check against `EQ_FILTER_RESEARCH.md` and add an
  `EqTests` case) or the metric is wrong. This is run first, offline, no inference.
- table heuristic (phase 3, optional): a 30-line non-LLM rule that picks the octave band
  deviating most from a smoothed version of the clip's own spectrum and applies a bell cut
  of the deviation. In blind mode this is the real competitor; if it matches the agent, the
  LLM is adding nothing to the measurement.
- model floor: the same suite on `claude-haiku-5-5` and on a local ollama model, once.
  Not a baseline in the statistical sense, but the cheapest way to see whether the prompt is
  doing the work or the model is.

## 7. Cost

Pricing from https://platform.claude.com/docs/en/about-claude/pricing on 2026-12-03:
Claude Sonnet 5 at 2 USD per million input tokens, 10 USD output, 0.20 cache read,
2.50 five-minute cache write; the batch discount does not apply to an interactive tool loop.

Per-turn assumptions, taken from the repo's own measurements: about 2.4k cached prefix
tokens; 2.5 tool rounds on average (blind mode will use more `get_analysis` calls, say 3.5);
roughly 1.2k new uncached input per round, each later round re-sending the earlier ones;
about 300 output tokens per round. That gives 8 to 12k uncached input, 6 to 8k cache reads
and 750 to 1000 output tokens per turn, about 0.025 USD instructed and 0.035 USD blind.
The README's measured 0.80 USD for 35 runs (0.023 per turn) agrees.

| suite | tasks | turns at N=5 | cost | wall clock, 4 processes |
|---|---|---|---|---|
| smoke: I2 only, 1 run | 62 | 62 | about 1.5 USD | 5 min |
| standard: I2 + B1 on 62 items, B2 on 10 controls | 134 | 670 | 15 to 20 USD | 45 min |
| extended: add I1 and B2 on degraded items | 258 | 1290 | 30 to 40 USD | 90 min |
| noise-floor calibration: standard twice | | 1340 | 30 to 40 USD | once |

Item count behind "62": 36 EQ (12 recipes x 3 clips), 18 dynamics (6 x 3), 8 bad-preset.
Multiple processes rather than threads, because `ChatAgent` runs on the JUCE message loop.

## 8. Implementation plan

As built: phases 0 to 3 are done. The runner is an Inspect AI task, `eval/suite.py`:
items are samples, repeat runs are epochs, the verdict and the reply judge are scorers,
and runs are Inspect logs under `eval/logs/`. `RestoreProbe` kept the three things only
the C++ can do - `prepare` the degraded material and the text the agent is sent, `serve`
the plugin's tools over MCP, `score` what the agent left - and the task drives them over
a job directory per run. Before that (to 2026-12-06) the probe was the whole runner,
with its own CLI spawn, judge, sharding and JSONL records; that is what "Python only for
reporting" below argued for, and the argument held for the scorer but not for the loop
around it. The plan below is kept as written.


**Where it lives: C++, extending the probe; Python only for reporting.** The reasons are
specific. `MaterialEq` already measures real audio with the real `OfflineAnalysis` and runs
the real offline EQ-then-dynamics chain, so "what the agent is told" and "what is scored"
are the same code path. `applyShape` already builds EQ degradations from `dsp::Biquad`;
`CompressorModule` builds the dynamics ones; `BiquadCoefficients` gives the closed-form
curves for section 5.1; `juce::dsp::FFT` covers LSD and MR-STFT; `juce::AudioFormatManager`
reads WAV and FLAC and `juce_audio_formats` is already pulled in as a dependency of
`juce_dsp`; `juce::JSON` writes the results. A Python harness driving `ChatProbe` would
need a WAV-in, JSON-out protocol added to `ChatProbe`, a second implementation of the
measurement to score with, and would re-open the CLAUDE.md "two code paths for one number"
problem. Python (via `uv`, numpy only) is the right tool for the aggregation and the
summary table, and optionally for an `auraloss` cross-check of the C++ MR-STFT once.

**What changes in the existing structure.** `Case { name, prompt, track, expectation,
material(), passed() }` becomes

    struct Degradation { enum Kind; float hz, q, gainDb; CompressorSettings dyn; ... };
    struct Item { String id; File clip; Degradation deg; Mode mode; String sentence, track; };
    struct Scores { float F, rmsBefore, rmsAfter, centreResidualDb, collateralDb,
                    lsdBefore, lsdAfter, mrstftBefore, mrstftAfter,
                    psrRef, psrDeg, psrOut, lraRef, lraDeg, lraOut, gapEnergyDb...; };
    Scores score (const Item&, const AudioBuffer<float>& reference,
                  const BandStates&, const DynamicsState&);
    bool passed (const Item&, const Scores&);   // thresholds from section 5, one place

`Outcome` keeps its fields and gains `Scores`. `material()` becomes "load clip, apply
degradation". `passed()` stops being a per-case lambda. The seven existing synthetic cases
stay as items with a `synthetic` clip source, so the old numbers remain comparable. Items are
declared in a `eval/items.json` rather than a C array, so adding a clip or a recipe is data.

**Result storage.** One directory per run:
`eval/results/2026-12-10_sonnet-5_<prompt-sha8>_<git-sha8>/`, containing `run.jsonl` (one
line per turn: item id, mode, run index, degradation, final band and dynamics state,
scores, rounds, ran-out flag, usage and cost, the reply text, and a sha256 of the
transcript), `meta.json` (model id, effort, provider, probe version, sha256 of the rendered
system prompt and of the tool schema JSON, suite name, N) and `summary.json` (per-item and
per-family aggregates). `uv run eval/summarise.py` regenerates `eval/SUMMARY.md`, a table
with one row per family per mode: mean F, min-max, pass@1, pass^5, false-positive rate,
mean rounds, run-outs, cost; and a second table diffing the newest run against
`eval/baseline.json`. The prompt and schema hashes are what tie a number to a prompt
version; the git sha alone is not enough because the probe and the prompt change
independently.

**Phases and effort** (owner's time; nothing here needs new DSP):

- Phase 0, metric and oracle, 1 to 2 days, no inference. Curve residual, LSD, MR-STFT,
  loudness matching, the three baselines, `score()` and `passed()`. Register an offline
  ctest (`RestoreTests`) that asserts the oracle inverse scores F > 0.95 on every EQ recipe
  and that the curve residual and LSD agree in rank order. If the oracle fails at Q 1.4, that
  is a finding about the EQ, not the test.
- Phase 1, corpus, 2 to 3 days including the Slakh download. `eval/fetch_clips.py`
  (`uv run`), sha256 manifest, `ATTRIBUTION.md`, excerpt selection, loudness normalisation,
  the visibility tag from section 4.3, and `--describe` over the whole corpus.
- Phase 2, instructed suite, 2 days. `RestoreProbe` (or `CalibrationProbe --items`),
  JSONL output, I2 sentences from the degradation table, N=5, then the noise-floor
  calibration (two identical standard runs). Commit the first `baseline.json`.
- Phase 3, blind and dynamics, 2 to 3 days. B1 and B2 sentences, clean controls and the
  false-positive rate, the dynamics families and their scores, the table heuristic,
  `summarise.py` and `SUMMARY.md`, the gate rule in CLAUDE.md.
- Phase 4, optional. Haiku and ollama floors; a ViSQOL column; a ten-item listening check
  where the owner and one mixer rank agent output against the degraded clip and the
  reference, to see whether F above 0.5 corresponds to a preferred result. That is the
  cheapest possible answer to "whether the moves sound right".

## 9. What gates a prompt change

As practised: a prompt change is run against two identical baseline runs of the same
suite and kept only when it moves a group beyond the gap between those two. The
`eval/baseline.json` mechanism described below has not been set up.


Run the smoke suite before opening the change and the standard suite once it is
settled. A change is accepted when, against `eval/baseline.json`:

- mean F per family and per mode does not drop by more than the noise floor measured in
  phase 2 (expect something like 0.05 to 0.08; use the measured number), and
- pass^5 does not drop on any item that was 5/5 in the baseline (an item going from 5/5 to
  3/5 is a regression even if the mean F held), and
- the blind false-positive rate on clean controls does not rise, and
- run-outs and mean cost per turn do not rise by more than 20%.

A change that improves one family at the cost of another is reported as such and decided by
hand, not by the gate. The results directory of the accepted run is committed and becomes
the new baseline. The regression set (items that pass 5/5) and the capability set (items
that do not) are listed separately in `SUMMARY.md`, after the Anthropic guidance; the point
of the capability set is to watch it move, not to gate on it.

## 10. Threats to validity

**The model reads a table, not audio.** Ten octave bands, averages and peaks, crest, LUFS,
LRA, PSR and a transient rate. Any degradation narrower than an octave or smaller than the
band's natural variation is invisible to it, and the visibility tag in 4.3 only formalises
that. Blind-mode results therefore measure "can the model diagnose a defect that is legible
in a coarse spectrum given a track label", not "can it hear what is wrong". A strong blind
score on resonances would be evidence of leakage, not skill. State this next to every blind
number.

**Blind mode is underdetermined without priors.** A 250 Hz bump on an acoustic guitar is a
defect; the same bump on a kick drum is the kick. The agent has only the track label to tell
them apart, and the clean controls exist to measure how often it invents a defect. Expect
the instructed-to-blind gap to be large; the gap is the finding, and the table heuristic is
the comparison that says whether the LLM narrows it at all.

**Real material is not a cleaner test, it is a different one.** The synthetic probe
isolates the vocabulary; real clips add spectrum, dynamics and label ambiguity. Keep both.
Slakh drums are synthesized, so the bleed and gate cases are tidier than a live kit; GuitarSet
and VocalSet are real but mono and close-miked. There is no CC BY multitrack of a real band,
and this proposal does not pretend one exists.

**The vocabulary table is intuition.** The I2 sentences are generated from the plugin's own
region words, so a high I2 score partly measures self-consistency between the sentence
generator and the system prompt. The SAFE-word tier and the I1 tier are the controls: I1
removes vocabulary from the question, and the SAFE tier asks the question with someone
else's vocabulary. The SAFE data on the Wayback Machine can be used privately to check the
region centres (their warm cluster sits at 500 Hz with HF roll-off; the repo's "mud" is
300 Hz) but cannot be shipped.

**Pass thresholds are chosen, not derived.** F >= 0.5, 1.5 dB centre residual, 1.5 dB
collateral, 10 dB gap-energy reduction: these are starting points. What makes them
defensible is that no-move, random and oracle are reported on the same scale; a threshold
that random clears or oracle fails is wrong and the first suite will show it.

**Dynamics restoration is approximate by nature.** A compressor is not invertible, so
"restored" for dynamics means "statistics within tolerance", and the over-compression family
may turn out to have no good move. That is worth knowing and is why "declined to act, said
why" is counted rather than marked wrong.

**Degradations come from the plugin's own filters.** The oracle is exact because the
inverse exists in the same family. A defect made by a different EQ design, a tape machine or
a room would not have an exact inverse in the tool surface, and the score ceiling would be
below 1. Phase 4 could add a few such items (the SignalTrain LA-2A pairs are CC BY) with the
oracle replaced by a best-fit search.

**Sentences are written by the owner.** A real user does not say "cut the mud" every time.
The suite measures the prompt's vocabulary under its own phrasing; paraphrase robustness
is a separate question and should be a separate, smaller suite later.

**Nondeterminism.** Even at fixed settings, repeated runs differ (Atil et al.; the
Thinking Machines write-up on batch invariance). N=5 and a measured noise floor are the
mitigation, not a cure; a difference smaller than the floor is not a difference.

**No ears.** Nothing here says whether a restored clip sounds better. The phase 4 listening
check is small and informal. Every published system in section 2 that claims perceptual
quality ran a listening test; this proposal claims only distance to a reference.

## 11. References

All URLs fetched 2026-12-03 unless marked.

- Atil, B. et al. Non-Determinism of "Deterministic" LLM Settings. arXiv 2408.04667, 2024/2025. https://arxiv.org/abs/2408.04667
- Cartwright, M., Pardo, B. Social-EQ: Crowdsourcing an Equalization Descriptor Map. ISMIR 2013. https://archives.ismir.net/ismir2013/paper/000173.pdf
- Chinen, M. et al. ViSQOL v3: An Open Source Production Ready Objective Speech and Audio Metric. QoMEX 2020. https://arxiv.org/abs/2004.09584 ; https://github.com/google/visqol (Apache-2.0)
- Chu, A., O'Reilly, P., Barnett, J., Pardo, B. Text2FX: Harnessing CLAP Embeddings for Text-Guided Audio Effects. ICASSP 2025. https://arxiv.org/abs/2409.18847
- Clemens, M., Marasovic, A. MixAssist. COLM 2025. https://arxiv.org/abs/2507.06329
- Colonel, J., Reiss, J. Reverse engineering of a recording mix with differentiable digital signal processing. JASA 150(1), 2021. https://joshreiss.github.io/documents/2021/10.0005622.pdf (author copy; publisher page bot-walled)
- De Man, B., Reiss, J., Stables, R. Ten Years of Automatic Mixing. WIMP 2017. https://www.open-access.bcu.ac.uk/4968/
- Doh, S. et al. Can Large Language Models Predict Audio Effects Parameters from Natural Language? (LLM2Fx). WASPAA 2025. https://arxiv.org/abs/2505.20770
- Doh, S. et al. LLM2Fx-Tools: Tool Calling For Music Post-Production. ICLR 2026. https://arxiv.org/abs/2512.01559
- EBU Tech 3342 v4, Loudness Range, 2023. https://tech.ebu.ch/docs/tech/tech3342.pdf
- Elkins, K. et al. DAWZY. arXiv 2512.03289, 2025. https://arxiv.org/abs/2512.03289
- Grace, M., Hadfield, J., Olivares, R., De Jonghe, J. Demystifying evals for AI agents. Anthropic Engineering, 2026-01-09. https://www.anthropic.com/engineering/demystifying-evals-for-ai-agents
- Gui, A., Gamper, H., Braun, S., Emmanouilidou, D. Adapting Frechet Audio Distance for Generative Music Evaluation. ICASSP 2024. https://arxiv.org/abs/2311.01616
- Holters, M., Zoelzer, U. GstPEAQ: an Open Source Implementation of the PEAQ Algorithm. DAFx 2015. https://github.com/HSU-ANT/gstpeaq (LGPL-2)
- ITU-R BS.1770-5, Algorithms to measure audio programme loudness and true-peak audio level, 2023. https://www.itu.int/rec/R-REC-BS.1770/en
- Kilgour, K. et al. Frechet Audio Distance. arXiv 1812.08466, 2019. https://arxiv.org/abs/1812.08466
- Koo, J. et al. Agentic Music Post-Production (MixAgent). arXiv 2610.29093, 2026. https://arxiv.org/abs/2610.29093
- Martinez-Ramirez, M. et al. Automatic music mixing with deep learning and out-of-domain data. ISMIR 2022. https://arxiv.org/abs/2208.11428
- Patil, S. et al. The Berkeley Function Calling Leaderboard (BFCL). ICML 2025. https://proceedings.mlr.press/v267/patil25a.html ; https://gorilla.cs.berkeley.edu/blogs/8_berkeley_function_calling_leaderboard.html
- Peladeau, C., Peeters, G. Blind estimation of audio effects using an auto-encoder approach and differentiable digital signal processing. ICASSP 2024. https://arxiv.org/abs/2310.11781
- Sabin, A., Pardo, B. A method for rapid personalization of audio equalization parameters. ACM MM 2009. Verified via secondary records only.
- Shepherd, I., Grimm, E., Tapper, P., Kahsnitz, M., Kerr, I. Measuring Micro-Dynamics: Standardizing PSR. AES 143 e-brief, 2017. AES page not fetchable; definition from https://www.meterplugs.com/blog/2017/05/18/crest-factor-psr-and-plr.html
- Stables, R., Enderby, S., De Man, B., Fazekas, G., Reiss, J. SAFE: A System for the Extraction and Retrieval of Semantic Audio Descriptors. ISMIR 2014 LBD. https://www.open-access.bcu.ac.uk/3255/
- Stables, R., De Man, B., Enderby, S., Reiss, J., Fazekas, G., Wilmering, T. Semantic Description of Timbral Transformations in Music Production. ACM MM 2016. https://www.open-access.bcu.ac.uk/4105/
- Steinmetz, C., Bryan, N., Reiss, J. Style Transfer of Audio Effects with Differentiable Signal Processing (DeepAFx-ST). JAES 2022. https://arxiv.org/abs/2207.08759
- Steinmetz, C. et al. ST-ITO: Controlling Audio Effects for Style Transfer with Inference-Time Optimization. ISMIR 2024. https://arxiv.org/abs/2410.21233
- Steinmetz, C., Reiss, J. auraloss. DMRN+15, 2020. https://github.com/csteinmetz1/auraloss (Apache-2.0); pyloudnorm, AES 150, 2021. https://github.com/csteinmetz1/pyloudnorm (MIT)
- Yamamoto, R., Song, E., Kim, J.-M. Parallel WaveGAN. ICASSP 2020. https://arxiv.org/abs/1910.11480
- Yao, S., Shinn, N., Razavi, P., Narasimhan, K. tau-bench. arXiv 2406.12045, 2024. https://arxiv.org/abs/2406.12045
- Zheng, L. et al. Judging LLM-as-a-Judge with MT-Bench and Chatbot Arena. NeurIPS 2023. https://arxiv.org/abs/2306.05685
- Zheng, T., Seetharaman, P., Pardo, B. SocialFX. ACM MM 2016. https://pseeth.github.io/public/papers/zheng_seetharaman_pardo_acmmm.pdf
- Datasets: GuitarSet https://zenodo.org/records/3371780 ; VocalSet https://zenodo.org/records/1193957 ; Slakh2100 https://zenodo.org/records/4599666 ; FMA https://github.com/mdeff/fma ; LibriSpeech https://www.openslr.org/12 ; FSD50K https://zenodo.org/records/4060432 ; MUSDB18 https://zenodo.org/records/1117372 and https://sigsep.github.io/datasets/musdb.html ; MedleyDB https://medleydb.weebly.com/downloads.html ; MoisesDB https://github.com/moises-ai/moises-db ; Cambridge-MT https://cambridge-mt.com/ms3/mtk-faq/ ; MTG-Jamendo https://github.com/MTG/mtg-jamendo-dataset ; IDMT https://zenodo.org/records/7544164 ; ENST-Drums https://perso.telecom-paristech.fr/grichard/ENST-drums/ ; Anthropic pricing https://platform.claude.com/docs/en/about-claude/pricing
