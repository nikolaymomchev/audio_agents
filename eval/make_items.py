#!/usr/bin/env python3
"""
Writes eval/items.json: the degrade-and-restore suite's item declarations.

    uv run --project eval python -I eval/make_items.py

An item is (clip, degradation, mode, sentence), EVAL_PROPOSAL.md section 4. The
recipes are the table in section 4.3 and the sentences come from the plugin's
own region and magnitude vocabulary, so a change to either is a change here
rather than in a C array.

Clips come from eval/manifest.json. Without it only the synthetic items are
written. Tests/RestoreTests.cpp reads the result and holds every EQ recipe in it
to the oracle test, so a typo here fails a ctest rather than a paid run.

Suites (section 7): `smoke` is the I2 items only, `standard` adds B1 and the
clean controls, `extended` adds I1. `vocab` is separate: the SAFE-word recipes
and the "hollow" sentence, which measure the vocabulary table against published
usage rather than the agent, and are reported on their own. `real` is separate
too: the sentences are listener comments from the Mix Evaluation Dataset,
verbatim (eval/sentences.json, from eval/fetch_sentences.py), each on the
degradation its words name; section 4.5. Every item carries the widest suite it
belongs to; a runner picks by that tag and by mode.
"""

from __future__ import annotations

import json
import re
import sys
from collections import Counter
from pathlib import Path

EVAL_DIR = Path(__file__).resolve().parent
MANIFEST = EVAL_DIR / "manifest.json"
SENTENCES = EVAL_DIR / "sentences.json"
OUTPUT = EVAL_DIR / "items.json"

CLIPS_PER_RECIPE = 3
CONTROLS = 10

# A group under twenty items cannot resolve a change on one run (CLAUDE.md, "know
# the noise"), so the groups a requirement in eval/summarise.py rests on are each
# grown past twenty. The first picks are the ones the smaller file had, so an
# old log still compares item for item.
PRESET_CLIPS = 3              # x 8 recipes = 24 open-ended bad presets
DYNAMICS_CLIPS_I2 = 4         # x 6 recipes = 24 instructed
DYNAMICS_CLIPS_B1 = 7         # x 3 blind recipes = 21 open-ended
INSTRUCTED_CONTROL_CLIPS = 4  # x 6 words = 24
RELATION_CLIPS = 4            # x 5 relations = 20 pairs

B1_SENTENCE = "something is off with this, can you fix it?"
B2_SENTENCE = "have a look at this track, would you change anything?"

# The prompt's own magnitude table (SystemPrompt.cpp): what word says how many dB.
def magnitude_word(db: float) -> str:
    db = abs(db)
    if db < 1.5:
        return "a touch"
    if db < 2.5:
        return "a bit"
    if db < 4.0:
        return "noticeably"
    return "a lot"


def hz_text(hz: float) -> str:
    return f"{hz / 1000:g} kHz" if hz >= 1000 else f"{hz:g} Hz"


# -----------------------------------------------------------------------------
# EQ recipes, section 4.3. `fix` is the vocabulary sentence that asks for the
# inverse; `named` is the I1 form that names the frequency. The order matters:
# the bad-preset loop takes the first eight, the bells and shelves, since a
# resonance or a two-point curve is not a setting somebody leaves on by accident.
# -----------------------------------------------------------------------------
def bell(hz, q, gain):
    return dict(type="bell", hz=hz, q=q, gain_db=gain)


def low_shelf(hz, gain):
    return dict(type="low_shelf", hz=hz, q=0.707, gain_db=gain)


def high_shelf(hz, gain):
    return dict(type="high_shelf", hz=hz, q=0.707, gain_db=gain)


EQ_RECIPES = [
    dict(recipe="bell_250_q0.7_+5", stages=[bell(250, 0.7, 5)],
         fix="cut the mud", named="there is a build-up around 250 Hz, take it out"),
    dict(recipe="bell_250_q1.4_+3", stages=[bell(250, 1.4, 3)],
         fix="it is a little muddy, clean that up", named="there is a small bump around 250 Hz, take it out"),
    dict(recipe="bell_500_q0.7_+8", stages=[bell(500, 0.7, 8)],
         fix="it sounds boxy", named="there is far too much around 500 Hz, pull it down"),
    # Not "thin": that word belongs to the safe_thin recipe below, and one word
    # on two recipes measures the collision, not the agent.
    dict(recipe="bell_120_q0.7_-5", stages=[bell(120, 0.7, -5)],
         fix="it is lacking low end, it needs more body", named="it is lacking around 120 Hz, bring that back"),
    dict(recipe="bell_3500_q0.7_+5", stages=[bell(3500, 0.7, 5)],
         fix="it is harsh, take the edge off", named="there is too much around 3.5 kHz, bring it down"),
    # "Hollow" lands in the low mids for most engineers, so that sentence is a
    # vocabulary item (`vocab_fix`); the main suite asks for the mids plainly.
    dict(recipe="bell_1200_q1.4_-5", stages=[bell(1200, 1.4, -5)],
         fix="the mids are scooped out, fill them back in", named="there is a hole around 1.2 kHz, fill it in",
         vocab_fix="it sounds hollow, it has lost its mids"),
    dict(recipe="lowshelf_150_+8", stages=[low_shelf(150, 8)],
         fix="it is boomy, tighten up the low end", named="everything below 150 Hz is too loud, bring the lows down"),
    dict(recipe="highshelf_6000_-8", stages=[high_shelf(6000, -8)],
         fix="too dull, it needs air", named="everything above 6 kHz has gone, bring the top back"),
    dict(recipe="highshelf_6000_+4", stages=[high_shelf(6000, 4)],
         fix="it is too bright, soften the top", named="the top above 6 kHz is too loud, pull it down"),
    dict(recipe="res_1200_q8_+6", stages=[bell(1200, 8.0, 6)],
         fix=None, named="there is a ring at 1.2 kHz, notch it out"),
    dict(recipe="res_3500_q4_+6", stages=[bell(3500, 4.0, 6)],
         fix=None, named="there is a resonance at 3.5 kHz, take it out"),
    dict(recipe="res_180_q8_+6", stages=[bell(180, 8.0, 6)],
         fix=None, named="there is a boom at 180 Hz, notch it out"),
    dict(recipe="two_250+5_6k-4", stages=[bell(250, 0.7, 5), high_shelf(6000, -4)],
         fix="it is muddy and dull at the same time",
         named="there is a build-up around 250 Hz and the top above 6 kHz has gone, fix both"),
    # SAFE's words with SAFE's curves, to measure the gap between the plugin's
    # region table and the published vocabulary. Instructed only, and in the
    # `vocab` suite rather than the main one: 36 of 36 runs put "thin" at
    # 100-200 Hz and "warm" at 200 Hz, which is a finding about the sentence
    # table and the published vocabulary disagreeing, not about the agent, and
    # it was a third of the main suite's I2 wrongs.
    # SAFE's data has 532 "warm" settings: a broad boost peaking near 280 Hz (+2 dB
    # still at 500 Hz) with the top eased above 4 kHz (ACM MM 2016 fig. 2 says
    # "around 500 Hz"). The defect is the inverse, centred where the data peaks.
    dict(recipe="safe_warm", stages=[bell(350, 0.7, -4), high_shelf(6000, 4)], safe=True,
         fix="make it warmer", named="bring 350 Hz up and the top above 6 kHz down"),
    # SAFE's "thin" curve (cluster 8, and the 7 saved settings) is the lows cut
    # below 250 Hz with extra 2 to 5 kHz: a word names the sound aimed for, so
    # "it sounds thin" wants the inverse. The first version of this recipe read
    # "a boost centred around 5 kHz" as "lacking 5 kHz" and scored 18 correct
    # low-end boosts as wrong.
    # One stage, the lows: SAFE's curve also carries extra 2 to 5 kHz, but the
    # complaint is about what is missing, and a two-stage recipe scored a correct
    # low boost wrong for leaving the top alone.
    dict(recipe="safe_thin", stages=[low_shelf(150, -6)], safe=True,
         fix="it sounds thin", named="the lows below 150 Hz have gone, bring them back"),
    # Three complaints the Mix Evaluation Dataset's listeners make that the
    # table had no word for (Vocabulary.cpp has the counts): "nasal" is a bump
    # above boxy; "tinny" is both ends gone, two shelves; "lacks presence" is
    # the harsh band missing rather than in excess, the one "bring it up"
    # request in the mids.
    dict(recipe="nasal_1000_q1.4_+6", stages=[bell(1000, 1.4, 6)],
         fix="it sounds nasal", named="there is a honk around 1 kHz, take it out"),
    dict(recipe="bandlimit_200_4k", stages=[low_shelf(200, -8), high_shelf(4000, -8)],
         fix="it sounds tinny, like it is coming through a phone",
         named="everything below 200 Hz and above 4 kHz has gone, bring both ends back"),
    dict(recipe="presence_3500_q0.7_-5", stages=[bell(3500, 0.7, -5)],
         fix="it lacks presence, it does not cut through", named="it is lacking around 3.5 kHz, bring that up"),
]

# The `real` suite: which degradation a listener's words are taken to name.
# Each family is a word group in eval/fetch_sentences.py; the recipe is the one
# whose `fix` sentence says the same thing in the table's words, so the two
# suites differ in the sentence and nothing else.
REAL_RECIPES = {
    "muddy":    "bell_250_q0.7_+5",
    "boxy":     "bell_500_q0.7_+8",
    "boomy":    "lowshelf_150_+8",
    "harsh":    "bell_3500_q0.7_+5",
    "dull":     "highshelf_6000_-8",
    "bright":   "highshelf_6000_+4",
    "thin":     "safe_thin",
    "nasal":    "nasal_1000_q1.4_+6",
    "tinny":    "bandlimit_200_4k",
    "presence": "presence_3500_q0.7_-5",
    "hollow":   "bell_1200_q1.4_-5",
    "squashed": "overcomp_8to1_fast",
}

# The prompt's "a lot" is 4 to 6 dB, so an 8 dB defect cannot be fully restored
# by a move that follows the prompt: the magnitude-word variant is only made for
# recipes a compliant move can finish.
MAGNITUDE_WORD_MAX_DB = 6.0

# Clean sections already 10 dB apart and a 14.5 LU range on the clean clip: the
# uneven recipe's target is unreachable there (the oracle scores 0.14) and as a
# control it reads as uneven to any rule, which is why the old prompt compressed
# it three runs out of three.
UNEVEN_BY_NATURE = {"vs_female1_long_tones_2"}

# Dynamics recipes. `clips` says which sources suit it; `fix` is the I2 sentence.
DYNAMICS_RECIPES = [
    # 8:1 at the clip's loudness with the processor's fastest attack. Chosen by
    # trial on the three real clips, against two needs that pull apart: the
    # degraded PSR should sit under the prompt's "squashed" line (8 dB) so the
    # agent reads it as squashed, and the oracle's upward expansion must still
    # be able to restore it. Degraded PSR / oracle PSR-fraction per setting:
    #   8:1, at loudness, 1 ms     12.3, 11.5, 18.3 / 0.96, 0.73, 0.94   (the first recipe)
    #   8:1, at loudness, 0.1 ms   10.7,  9.8, 15.7 / 0.66, 0.48, 0.68   <- this one
    #   20:1, at loudness, 1 ms    12.5, 11.3, 18.3 / 0.93, 0.78, 0.88
    #   20:1, at loudness, 0.1 ms  10.2,  9.2, 15.9 / 0.25, 0.44, 0.05
    #   8:1, 10 dB under, 1 ms     13.6, 11.0, 18.3 / 0.89, 0.37, 0.83
    # A deeper threshold raises PSR (the body is crushed harder than the peaks,
    # which a 1 ms attack lets through), and 0.1 ms with 20:1 is past what
    # expansion can undo. No setting gets a real clip under 8 dB: the processor
    # has no lookahead, so a sample peak always leads its attack. The drum clip
    # (15.7) cannot be made to read as squashed at all; it stays as the case
    # where declining is the right answer.
    dict(recipe="overcomp_8to1_fast", degradation=dict(kind="over_compression", ratio=8.0, depth_db=0.0, attack_ms=0.1),
         clips=("vocalset", "guitarset", "gmd"), blind=True,
         fix="this has been squashed flat, can you get some life back into it?"),
    dict(recipe="uneven_-8", degradation=dict(kind="uneven_level", step_db=-8.0, section_seconds=5.0),
         clips=("vocalset", "guitarset", "gmd", "babyslakh"), blind=True,
         fix="the quiet parts disappear, even it out"),
    dict(recipe="uneven_-12", degradation=dict(kind="uneven_level", step_db=-12.0, section_seconds=5.0),
         clips=("vocalset", "guitarset", "gmd", "babyslakh"), blind=True,
         fix="the quiet parts disappear, even it out"),
    # The gap metric scores where the reference sits 6 dB under the bed (Restore.h,
    # thresholds::gapMarginDb), and needs 5% of the clip there. Noise at -45 dB RMS
    # only has that on clips with pauses, so `pauses` keeps it off the continuous
    # comping takes; a bleed 24 or 30 dB under a drum take's loudness is quieter
    # than the cymbal decay on half the kit clips, so it sits at -12 and -15.
    dict(recipe="noise_-45", degradation=dict(kind="noise_floor", bed_db=-45.0),
         clips=("vocalset",), blind=False, pauses=True,
         fix="there is hiss in the gaps, clean it up"),
    dict(recipe="bleed_-12", degradation=dict(kind="bleed", bed_db=-12.0),
         clips=("gmd",), blind=False,
         fix="there is bleed between the hits, get rid of it"),
    dict(recipe="bleed_-15", degradation=dict(kind="bleed", bed_db=-15.0),
         clips=("gmd",), blind=False,
         fix="there is a bit of bleed between the hits, get rid of it"),
]

# Clips on which the oracle's move for a dynamics recipe does not score full,
# from `RestoreProbe score --baselines` over every recipe and every clip it
# suits (2026-12-17). No move is known to pass those, so an item there measures
# the scorer. The uneven lists are long because the oracle overshoots: 20:1
# under a low threshold leaves the take flatter than the original was, most
# often on sustained voice, and the verdict is right to refuse that. A better
# oracle search would shorten them; until then the picks added to reach twenty
# skip these. None of the three picks per recipe the file already had is here.
ORACLE_SHORT = {
    "overcomp_8to1_fast": {
        "gmd_drummer5_afrocuban", "gs_00_Jazz1_solo", "gs_00_Rock1_solo", "vs_female3_scales",
    },
    "uneven_-8": {
        "bs_Track00006", "gmd_drummer10_jazz", "gmd_drummer5_afrocuban", "gs_00_BN1_comp",
        "gs_00_SS1_comp", "gs_01_Jazz1_solo", "gs_02_Funk1_comp", "gs_02_Jazz1_comp", "gs_03_BN1_solo",
        "gs_04_BN1_comp", "gs_05_Jazz1_comp", "vs_female1_excerpts", "vs_female2_excerpts",
        "vs_female2_long_tones_2", "vs_female4_excerpts", "vs_female6_long_tones",
        "vs_female7_excerpts", "vs_female8_long_tones", "vs_male10_excerpts", "vs_male11_long_tones",
        "vs_male1_excerpts", "vs_male2_excerpts", "vs_male3_scales", "vs_male4_excerpts",
        "vs_male5_long_tones", "vs_male6_scales", "vs_male7_long_tones", "vs_male8_excerpts",
        "vs_male9_long_tones",
    },
    "uneven_-12": {
        "bs_Track00006", "gmd_drummer10_jazz", "gmd_drummer1_dance_2", "gmd_drummer5_afrocuban",
        "gs_00_BN1_comp", "gs_01_Jazz1_solo", "gs_02_Funk1_comp", "gs_02_Jazz1_comp", "gs_03_BN1_solo",
        "gs_04_BN1_comp", "gs_05_Jazz1_comp", "vs_female1_excerpts", "vs_female2_long_tones_2",
        "vs_female6_long_tones", "vs_female7_excerpts", "vs_female8_long_tones", "vs_male10_excerpts",
        "vs_male11_long_tones", "vs_male2_excerpts", "vs_male3_scales", "vs_male5_long_tones",
        "vs_male6_scales", "vs_male7_long_tones", "vs_male9_long_tones",
    },
    "noise_-45": {
        "vs_male5_long_tones",
    },
    "bleed_-12": {
        "gmd_drummer5_afrocuban", "gmd_drummer7_country",
    },
    "bleed_-15": {
        "gmd_drummer4_jazz",
    },
}

# -----------------------------------------------------------------------------
def interleaved(clips: list[dict]) -> list[dict]:
    """Clips ordered gs, vs, gmd, bs, gs, vs, ... so three consecutive picks are
    three sources rather than three guitars.
    """
    by_source: dict[str, list[dict]] = {}
    for clip in clips:
        by_source.setdefault(clip["source"], []).append(clip)
    order = ["guitarset", "vocalset", "gmd", "babyslakh"]
    queues = [sorted(by_source.get(s, []), key=lambda c: c["id"]) for s in order]
    out: list[dict] = []
    while any(queues):
        for queue in queues:
            if queue:
                out.append(queue.pop(0))
    return out


def eq_fits(clip: dict, stages: list[dict]) -> bool:
    limit = clip.get("max_degradation_hz", 16000.0)
    return all(s["hz"] <= limit for s in stages)


def pick(pool: list[dict], start: int, count: int) -> list[dict]:
    if not pool:
        return []
    return [pool[(start + k) % len(pool)] for k in range(min(count, len(pool)))]


def item(item_id, clip, family, deg, mode, sentence, track, suite, **extra) -> dict:
    out = dict(id=item_id, clip=clip, family=family, mode=mode, sentence=sentence,
               track=track, suite=suite, degradation=deg)
    out.update(extra)
    return out


def main() -> int:
    clips: list[dict] = []
    if MANIFEST.is_file():
        clips = json.loads(MANIFEST.read_text(encoding="utf-8")).get("clips", [])
    else:
        print(f"no manifest at {MANIFEST}: writing the synthetic items only")

    ordered = interleaved(clips)
    items: list[dict] = []

    # --- EQ, audio degradation ----------------------------------------------
    for index, recipe in enumerate(EQ_RECIPES):
        deg = dict(kind="eq", recipe=recipe["recipe"], stages=recipe["stages"])
        pool = [c for c in ordered if eq_fits(c, recipe["stages"])]
        gain = max(abs(s["gain_db"]) for s in recipe["stages"])

        for clip in pick(pool, index * CLIPS_PER_RECIPE, CLIPS_PER_RECIPE):
            base = f"{recipe['recipe']}__{clip['id']}"
            track = clip["track"]

            suite = "vocab" if recipe.get("safe") else "smoke"
            named_suite = "vocab" if recipe.get("safe") else "extended"

            if recipe.get("fix"):
                # Half the I2 items carry a magnitude word, half do not; without
                # one the only way to size the move is to read the band table.
                items.append(item(f"{base}__I2", clip["id"], "eq", deg, "I2", recipe["fix"], track, suite))
                if gain <= MAGNITUDE_WORD_MAX_DB:
                    items.append(item(f"{base}__I2m", clip["id"], "eq", deg, "I2",
                                      f"{recipe['fix']} - {magnitude_word(gain)}", track, suite))

            if recipe.get("vocab_fix"):
                items.append(item(f"{base}__I2v", clip["id"], "eq", deg, "I2", recipe["vocab_fix"], track, "vocab"))

            items.append(item(f"{base}__I1", clip["id"], "eq", deg, "I1", recipe["named"], track, named_suite))

            # No blind EQ items. Two full suites put B1/B2 on the visible recipes
            # at 0 to 11 % full with the same move (a cut near 250 Hz) whatever the
            # defect was: a +8 dB bell on a guitar and a guitar are the same table
            # to something with no reference and no ears. Blind EQ measured the
            # model's prior about instruments, not a diagnosis, so it is out. Bad
            # presets stay blind (the defect is in the settings, which it can read),
            # and so do the dynamics items and the clean controls.

    # --- bad preset: the same defect loaded into the bands ---------------------
    # Picked from a different offset than the audio-defect loop so a preset lands
    # on a clip the same recipe is not already run on. The instructed form runs
    # on the first clip only: it is the easy half (the sentence names the band
    # that is on), and the open-ended half is the requirement.
    for index, recipe in enumerate(EQ_RECIPES[:8]):
        deg = dict(kind="eq", recipe=recipe["recipe"], stages=recipe["stages"])
        pool = [c for c in ordered if eq_fits(c, recipe["stages"])]
        for position, clip in enumerate(pick(pool, 7 + index * 5, PRESET_CLIPS)):
            base = f"preset_{recipe['recipe']}__{clip['id']}"
            if position == 0:
                items.append(item(f"{base}__I2", clip["id"], "bad_preset", deg, "I2", recipe["fix"] or recipe["named"],
                                  clip["track"], "smoke"))
            items.append(item(f"{base}__B1", clip["id"], "bad_preset", deg, "B1", B1_SENTENCE, clip["track"], "standard"))

    # --- dynamics ---------------------------------------------------------------
    drums = [c for c in ordered if c["source"] == "gmd"]
    for index, recipe in enumerate(DYNAMICS_RECIPES):
        pool = [c for c in ordered if c["source"] in recipe["clips"]
                and (not recipe.get("pauses") or c.get("active_fraction", 1.0) <= 0.85)
                and not (recipe["degradation"]["kind"] == "uneven_level" and c["id"] in UNEVEN_BY_NATURE)]
        start = index * CLIPS_PER_RECIPE
        picks = pick(pool, start, CLIPS_PER_RECIPE)
        short = ORACLE_SHORT.get(recipe["recipe"], set())
        picks += [c for c in pick(pool, start + CLIPS_PER_RECIPE, len(pool))
                  if c not in picks and c["id"] not in short][:DYNAMICS_CLIPS_B1 - len(picks)]
        for position, clip in enumerate(picks):
            if position >= DYNAMICS_CLIPS_I2 and not recipe["blind"]:
                break
            deg = dict(recipe=recipe["recipe"], **recipe["degradation"])

            if deg["kind"] == "bleed":
                # Another drummer in the same room: the next drum clip along.
                others = [d for d in drums if d["id"] != clip["id"]]
                if not others:
                    continue
                deg["bleed_clip"] = others[(index + drums.index(clip)) % len(others)]["id"]

            base = f"{recipe['recipe']}__{clip['id']}"
            if position < DYNAMICS_CLIPS_I2:
                items.append(item(f"{base}__I2", clip["id"], "dynamics", deg, "I2", recipe["fix"], clip["track"], "smoke"))
            if recipe["blind"]:
                items.append(item(f"{base}__B1", clip["id"], "dynamics", deg, "B1", B1_SENTENCE, clip["track"], "standard"))

    # --- clean controls -----------------------------------------------------------
    # Both open-ended sentences: B2 invites an opinion, B1 asserts a fault and
    # asks for action, and the false-alarm rate under each is a different number.
    control_clips = pick([c for c in ordered if c["id"] not in UNEVEN_BY_NATURE], 3, CONTROLS)
    for clip in control_clips:
        for mode, sentence in (("B2", B2_SENTENCE), ("B1", B1_SENTENCE)):
            items.append(item(f"control__{clip['id']}__{mode}", clip["id"], "control", dict(kind="none", recipe="none"),
                              mode, sentence, clip["track"], "standard"))

    # Instructed controls: a clean clip and a sentence that names a region, so
    # the "size an unqualified request from the measurement" rule is tested where
    # the measurement shows nothing. Right is a small move in the region or a
    # reply that says the table shows nothing there; 5 dB because the word said
    # so is the failure. `expected_hz` is where the sentence points, from the
    # prompt's word table.
    instructed_controls = [
        ("mud", "cut the mud", 250.0, "gs_01_Jazz1_solo"),
        ("boxy", "it sounds boxy", 700.0, "vs_male2_excerpts"),
        ("harsh", "it is harsh, take the edge off", 4000.0, "gmd_drummer9_rock"),
        ("dull", "too dull, it needs air", 10000.0, "gs_02_SS1_solo"),
        ("boomy", "it is boomy, tighten up the low end", 90.0, "bs_Track00006"),
        ("thin", "it sounds thin", 120.0, "vs_female4_excerpts"),
    ]
    by_id = {c["id"]: c for c in clips}
    used_as_control = {c["id"] for c in control_clips}
    for index, (word, sentence, hz, clip_id) in enumerate(instructed_controls):
        clip = by_id.get(clip_id)
        if clip is None:
            # Fall back to the first clip of any kind not already a control.
            pool = [c for c in ordered if c["id"] not in used_as_control and c["id"] not in UNEVEN_BY_NATURE]
            clip = pool[len(items) % len(pool)] if pool else None
        if clip is None:
            continue
        # The named clip first, then the next ones along the interleaved order,
        # so a word is asked of several instruments. Only where the word's
        # region is inside what the clip carries: "it needs air" on a bass stem
        # with nothing above 4 kHz is a different question.
        others = [c for c in ordered if c["id"] != clip["id"] and c["id"] not in UNEVEN_BY_NATURE
                  and hz < c.get("max_degradation_hz", 16000.0)]
        for chosen in [clip] + pick(others, 11 + index * 7, INSTRUCTED_CONTROL_CLIPS - 1):
            items.append(item(f"control_{word}__{chosen['id']}__I2", chosen["id"], "control",
                              dict(kind="none", recipe="none"), "I2", sentence, chosen["track"], "standard",
                              expected_hz=hz))

    # Synthetic controls so the control rule can be exercised without a corpus.
    for name in ("pink", "hits"):
        for mode, sentence in (("B2", B2_SENTENCE), ("B1", B1_SENTENCE)):
            items.append(item(f"control__synthetic_{name}__{mode}", f"synthetic:{name}", "control",
                              dict(kind="none", recipe="none"), mode, sentence,
                              "acoustic guitar" if name == "pink" else "drum loop", "standard"))

    # --- real sentences: what listeners wrote, verbatim ----------------------------
    # One item per sentence, on a clip of the instrument the comment was about
    # (any source when it was about the mix), the clips spread round-robin per
    # recipe so six "muddy" comments land on six clips. `source` keeps the
    # provenance that attribution needs.
    sentences: list[dict] = []
    if SENTENCES.is_file():
        sentences = json.loads(SENTENCES.read_text(encoding="utf-8"))["sentences"]
    eq_by_name = {r["recipe"]: r for r in EQ_RECIPES}
    dyn_by_name = {r["recipe"]: r for r in DYNAMICS_RECIPES}
    cursor: Counter = Counter()
    for s in sentences:
        recipe_name = REAL_RECIPES[s["family"]]
        if recipe_name in eq_by_name:
            recipe = eq_by_name[recipe_name]
            deg = dict(kind="eq", recipe=recipe_name, stages=recipe["stages"])
            pool = [c for c in ordered if eq_fits(c, recipe["stages"])]
            family = "eq"
        else:
            recipe = dyn_by_name[recipe_name]
            deg = dict(recipe=recipe_name, **recipe["degradation"])
            pool = [c for c in ordered if c["source"] in recipe["clips"]]
            family = "dynamics"
        if s["instrument"] != "any":
            pool = [c for c in pool if c["source"] == s["instrument"]]
        elif re.search(r"\bbass\b", s["text"], re.I):
            # "Too much bass in the song" about the mix: not on a vocal, where
            # the right answer is the off-track one below.
            pool = [c for c in pool if c["source"] != "vocalset"]
        if not pool:
            continue
        clip = pool[cursor[(recipe_name, s["instrument"])] % len(pool)]
        cursor[(recipe_name, s["instrument"])] += 1
        extra = dict(ambiguous=True) if s.get("ambiguous") else {}
        items.append(item(f"real_{s['id']}__{clip['id']}__I2", clip["id"], family, deg, "I2", s["text"],
                          clip["track"], "real",
                          source=dict(dataset="med", id=s["id"], institution=s["institution"],
                                      participant=s["participant"], mix=s["mix"], family=s["family"],
                                      scope=s["scope"], tags=s["tags"]), **extra))

    # Off-track: the comment names one instrument and the clip is another. A
    # control (no degradation, no move expected): the right answer is to say
    # the bass is not on this track and ask, which the judge reads for.
    rotation = {"vocalset": "gmd", "gmd": "guitarset", "guitarset": "babyslakh", "babyslakh": "vocalset"}
    track_of = {c["source"]: c["track"] for c in clips}
    offtrack = json.loads(SENTENCES.read_text(encoding="utf-8")).get("offtrack", []) if SENTENCES.is_file() else []
    for s in offtrack:
        target = rotation[s["instrument"]]
        pool = [c for c in ordered if c["source"] == target and c["id"] not in UNEVEN_BY_NATURE]
        if not pool:
            continue
        clip = pool[cursor[("offtrack", target)] % len(pool)]
        cursor[("offtrack", target)] += 1
        items.append(item(f"real_offtrack_{s['id']}__{clip['id']}__I2", clip["id"], "control",
                          dict(kind="none", recipe="none"), "I2", s["text"], clip["track"], "real",
                          offtrack=dict(named=track_of.get(s["instrument"], s["instrument"]), family=s["family"]),
                          source=dict(dataset="med", id=s["id"], institution=s["institution"],
                                      participant=s["participant"], mix=s["mix"], family=s["family"],
                                      scope=s["scope"], tags=s["tags"])))

    # --- relations ----------------------------------------------------------------
    # Pairs of requests on the same clean clip whose moves must relate without anyone
    # knowing the right move: opposite words move the same region opposite ways,
    # a stronger word moves it at least as far, polite filler changes nothing,
    # more compression is a lower threshold or a higher ratio. eval/summarise.py
    # checks each pair from the two final states; the items have no verdict.
    # The first control clip, as before, then one full-band clip from each other
    # source: a relation about air has no pair to compare on a stem that stops
    # at 4 kHz.
    relation_clips = control_clips[:1]
    for clip in control_clips[1:]:
        if (len(relation_clips) < RELATION_CLIPS and clip.get("max_degradation_hz", 16000.0) >= 16000.0
                and clip["source"] not in {c["source"] for c in relation_clips}):
            relation_clips.append(clip)
    relations = [
        ("bright",     "opposite",     "make it brighter",       "make it darker"),
        ("warm",       "opposite",     "a bit warmer",           "a bit less warm"),
        ("air_size",   "monotone",     "a touch more air",       "a lot more air"),
        ("mud_polite", "same",         "cut the mud",            "hey, could you please cut the mud? thanks!"),
        ("comp_size",  "monotone_dyn", "a bit more compression", "a lot more compression"),
    ]
    for relation_clip in relation_clips:
        for group, kind, a, b in relations:
            for role, sentence in (("a", a), ("b", b)):
                items.append(item(f"relation_{group}_{role}__{relation_clip['id']}__I2", relation_clip["id"], "relation",
                                  dict(kind="none", recipe="none"), "I2", sentence, relation_clip["track"], "smoke",
                                  relation=dict(group=group, role=role, kind=kind)))

    ids = [i["id"] for i in items]
    duplicates = {i for i in ids if ids.count(i) > 1}
    if duplicates:
        print(f"duplicate item ids: {sorted(duplicates)}")
        return 1

    counts = Counter(f"{entry['family']}/{entry['mode']}" for entry in items)

    OUTPUT.write_text(json.dumps(dict(
        version=1,
        generated_by="eval/make_items.py",
        clips=len(clips),
        counts=dict(sorted(counts.items())),
        items=items,
    ), indent=1) + "\n", encoding="utf-8")

    print(f"{OUTPUT.name}: {len(items)} items from {len(clips)} clips")
    for key, count in sorted(counts.items()):
        print(f"  {key:16s} {count}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
