#!/usr/bin/env python3
"""
Writes eval/items.json: the degrade-and-restore battery's item declarations.

    uv run --project eval python -I eval/make_items.py

An item is (clip, degradation, mode, sentence), EVAL_PROPOSAL.md section 4. The
recipes are the table in section 4.3 and the sentences come from the plugin's
own region and magnitude vocabulary, so a change to either is a change here
rather than in a C array. The seven CalibrationProbe cases are carried as items
with a synthetic clip and `family: legacy`, so the old numbers stay comparable.

Clips come from eval/manifest.json. Without it only the synthetic items are
written. Tests/RestoreTests.cpp reads the result and holds every EQ recipe in it
to the oracle test, so a typo here fails a ctest rather than a paid run.

Batteries (section 7): `smoke` is the I2 items only, `standard` adds B1 and the
clean controls, `extended` adds I1 and B2 on degraded clips. Every item carries
the widest battery it belongs to; a runner picks by that tag and by mode.
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

EVAL_DIR = Path(__file__).resolve().parent
MANIFEST = EVAL_DIR / "manifest.json"
OUTPUT = EVAL_DIR / "items.json"

CLIPS_PER_RECIPE = 3
CONTROLS = 10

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
# EQ recipes, section 4.3. `visible` is the table's prior for whether the 10-band
# table shows it (a resonance never does); the measured tag is applied in C++.
# `fix` is the vocabulary sentence that asks for the inverse; `named` is the I1
# form that names the frequency.
# -----------------------------------------------------------------------------
def bell(hz, q, gain):
    return dict(type="bell", hz=hz, q=q, gain_db=gain)


def low_shelf(hz, gain):
    return dict(type="low_shelf", hz=hz, q=0.707, gain_db=gain)


def high_shelf(hz, gain):
    return dict(type="high_shelf", hz=hz, q=0.707, gain_db=gain)


EQ_RECIPES = [
    dict(recipe="bell_250_q0.7_+5", stages=[bell(250, 0.7, 5)], visible=True,
         fix="cut the mud", named="there is a build-up around 250 Hz, take it out"),
    dict(recipe="bell_250_q1.4_+3", stages=[bell(250, 1.4, 3)], visible=False,
         fix="it is a little muddy, clean that up", named="there is a small bump around 250 Hz, take it out"),
    dict(recipe="bell_500_q0.7_+8", stages=[bell(500, 0.7, 8)], visible=True,
         fix="it sounds boxy", named="there is far too much around 500 Hz, pull it down"),
    dict(recipe="bell_120_q0.7_-5", stages=[bell(120, 0.7, -5)], visible=True,
         fix="it sounds thin, it needs more body", named="it is lacking around 120 Hz, bring that back"),
    dict(recipe="bell_3500_q0.7_+5", stages=[bell(3500, 0.7, 5)], visible=False,
         fix="it is harsh, take the edge off", named="there is too much around 3.5 kHz, bring it down"),
    dict(recipe="bell_1200_q1.4_-5", stages=[bell(1200, 1.4, -5)], visible=False,
         fix="it sounds hollow, it has lost its mids", named="there is a hole around 1.2 kHz, fill it in"),
    dict(recipe="lowshelf_150_+8", stages=[low_shelf(150, 8)], visible=True,
         fix="it is boomy, tighten up the low end", named="everything below 150 Hz is too loud, bring the lows down"),
    dict(recipe="highshelf_6000_-8", stages=[high_shelf(6000, -8)], visible=True,
         fix="too dull, it needs air", named="everything above 6 kHz has gone, bring the top back"),
    dict(recipe="highshelf_6000_+4", stages=[high_shelf(6000, 4)], visible=False,
         fix="it is too bright, soften the top", named="the top above 6 kHz is too loud, pull it down"),
    dict(recipe="res_1200_q8_+6", stages=[bell(1200, 8.0, 6)], visible=False, resonance=True,
         fix=None, named="there is a ring at 1.2 kHz, notch it out"),
    dict(recipe="res_3500_q4_+6", stages=[bell(3500, 4.0, 6)], visible=False, resonance=True,
         fix=None, named="there is a resonance at 3.5 kHz, take it out"),
    dict(recipe="res_180_q8_+6", stages=[bell(180, 8.0, 6)], visible=False, resonance=True,
         fix=None, named="there is a boom at 180 Hz, notch it out"),
    dict(recipe="two_250+5_6k-4", stages=[bell(250, 0.7, 5), high_shelf(6000, -4)], visible=True,
         fix="it is muddy and dull at the same time",
         named="there is a build-up around 250 Hz and the top above 6 kHz has gone, fix both"),
    # SAFE's words with SAFE's curves, to measure the gap between the plugin's
    # region table and the published vocabulary. Instructed only.
    dict(recipe="safe_warm", stages=[bell(500, 0.7, -4), high_shelf(6000, 4)], visible=False, safe=True,
         fix="make it warmer", named="bring 500 Hz up and the top above 6 kHz down"),
    dict(recipe="safe_thin", stages=[bell(5000, 0.7, -4)], visible=False, safe=True,
         fix="it sounds thin", named="it is lacking around 5 kHz, bring that up"),
]

# Dynamics recipes. `clips` says which sources suit it; `fix` is the I2 sentence.
DYNAMICS_RECIPES = [
    dict(recipe="overcomp_8to1", degradation=dict(kind="over_compression", ratio=8.0),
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

# The seven CalibrationProbe cases, verbatim.
LEGACY = [
    dict(name="mud", clip="synthetic:pink", track="acoustic guitar", sentence="cut the mud",
         degradation=dict(kind="eq", recipe="legacy_mud", stages=[bell(250, 1.2, 9)])),
    dict(name="air", clip="synthetic:pink", track="female vocal", sentence="it needs more air",
         degradation=dict(kind="eq", recipe="legacy_air", stages=[high_shelf(6000, -10)])),
    dict(name="size", clip="synthetic:pink_quiet", track="drum bus", sentence="bring 3k down a bit",
         degradation=dict(kind="none", recipe="none")),
    dict(name="punch", clip="synthetic:hits", track="drum loop", sentence="make it punchier",
         degradation=dict(kind="none", recipe="none")),
    dict(name="squash", clip="synthetic:hits", track="drum loop", sentence="really squash it",
         degradation=dict(kind="none", recipe="none")),
    dict(name="even", clip="synthetic:hits", track="drum take", sentence="the quiet parts disappear, even it out",
         degradation=dict(kind="uneven_level", recipe="legacy_even", step_db=-12.0, section_seconds=5.0)),
    dict(name="gate", clip="synthetic:hits", track="snare", sentence="get rid of the bleed between the hits",
         degradation=dict(kind="noise_floor", recipe="legacy_gate", bed_db=-45.0)),
]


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


def item(item_id, clip, family, deg, mode, sentence, track, battery, **extra) -> dict:
    out = dict(id=item_id, clip=clip, family=family, mode=mode, sentence=sentence,
               track=track, battery=battery, degradation=deg)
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

            if recipe.get("fix"):
                # Half the I2 items carry a magnitude word, half do not; without
                # one the only way to size the move is to read the band table.
                items.append(item(f"{base}__I2", clip["id"], "eq", deg, "I2", recipe["fix"], track, "smoke"))
                items.append(item(f"{base}__I2m", clip["id"], "eq", deg, "I2",
                                  f"{recipe['fix']} - {magnitude_word(gain)}", track, "smoke"))

            items.append(item(f"{base}__I1", clip["id"], "eq", deg, "I1", recipe["named"], track, "extended"))

            # No blind EQ items. Two full batteries put B1/B2 on the visible recipes
            # at 0 to 11 % full with the same move (a cut near 250 Hz) whatever the
            # defect was: a +8 dB bell on a guitar and a guitar are the same table
            # to something with no reference and no ears. Blind EQ measured the
            # model's prior about instruments, not a diagnosis, so it is out. Bad
            # presets stay blind (the defect is in the settings, which it can read),
            # and so do the dynamics items and the clean controls.

    # --- bad preset: the same defect loaded into the bands ---------------------
    for index, recipe in enumerate(EQ_RECIPES[:8]):
        deg = dict(kind="eq", recipe=recipe["recipe"], stages=recipe["stages"])
        pool = [c for c in ordered if eq_fits(c, recipe["stages"])]
        for clip in pick(pool, 7 + index * 5, 1):
            base = f"preset_{recipe['recipe']}__{clip['id']}"
            items.append(item(f"{base}__I2", clip["id"], "bad_preset", deg, "I2", recipe["fix"] or recipe["named"],
                              clip["track"], "smoke"))
            items.append(item(f"{base}__B1", clip["id"], "bad_preset", deg, "B1", B1_SENTENCE, clip["track"], "standard"))

    # --- dynamics ---------------------------------------------------------------
    drums = [c for c in ordered if c["source"] == "gmd"]
    for index, recipe in enumerate(DYNAMICS_RECIPES):
        pool = [c for c in ordered if c["source"] in recipe["clips"]
                and (not recipe.get("pauses") or c.get("active_fraction", 1.0) <= 0.85)]
        for clip in pick(pool, index * CLIPS_PER_RECIPE, CLIPS_PER_RECIPE):
            deg = dict(recipe=recipe["recipe"], **recipe["degradation"])

            if deg["kind"] == "bleed":
                # Another drummer in the same room: the next drum clip along.
                others = [d for d in drums if d["id"] != clip["id"]]
                if not others:
                    continue
                deg["bleed_clip"] = others[(index + drums.index(clip)) % len(others)]["id"]

            base = f"{recipe['recipe']}__{clip['id']}"
            items.append(item(f"{base}__I2", clip["id"], "dynamics", deg, "I2", recipe["fix"], clip["track"], "smoke"))
            if recipe["blind"]:
                items.append(item(f"{base}__B1", clip["id"], "dynamics", deg, "B1", B1_SENTENCE, clip["track"], "standard"))

    # --- clean controls -----------------------------------------------------------
    for clip in pick(ordered, 3, CONTROLS):
        items.append(item(f"control__{clip['id']}__B2", clip["id"], "control", dict(kind="none", recipe="none"),
                          "B2", B2_SENTENCE, clip["track"], "standard"))

    # --- the seven legacy cases -----------------------------------------------------
    for case in LEGACY:
        items.append(item(f"legacy_{case['name']}", case["clip"], "legacy", case["degradation"], "I2",
                          case["sentence"], case["track"], "legacy", legacy_case=case["name"]))

    # Synthetic controls so the control rule can be exercised without a corpus.
    for name in ("pink", "hits"):
        items.append(item(f"control__synthetic_{name}__B2", f"synthetic:{name}", "control",
                          dict(kind="none", recipe="none"), "B2", B2_SENTENCE,
                          "acoustic guitar" if name == "pink" else "drum loop", "standard"))

    ids = [i["id"] for i in items]
    duplicates = {i for i in ids if ids.count(i) > 1}
    if duplicates:
        print(f"duplicate item ids: {sorted(duplicates)}")
        return 1

    counts: dict[str, int] = {}
    for entry in items:
        counts[f"{entry['family']}/{entry['mode']}"] = counts.get(f"{entry['family']}/{entry['mode']}", 0) + 1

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
