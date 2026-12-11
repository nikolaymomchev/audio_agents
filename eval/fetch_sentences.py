#!/usr/bin/env python3
"""
Picks the real-listener sentences for the `real` suite out of the Mix
Evaluation Dataset and writes eval/sentences.json.

    uv run --project eval python -I eval/fetch_sentences.py --data <dir>/data.json

Source: Brecht De Man and Joshua D. Reiss, "The Mix Evaluation Dataset", DAFx
2017, as republished by the med-web browser (github.com/rd-conx/med-web,
data.json): 5,473 listener evaluations of 205 mixes of 20 songs, each a rating
and a free-text comment, 4,659 of them split by hand into statements tagged
instrument/aspect (vocal/spectral, drums/dynamics, ...) with a valence. Nothing
here downloads anything: fetch data.json by hand and pass its path. The file is
treated as untrusted data (parsed as JSON, nothing else), and this script is
meant to run under python -I.

What is kept: English comments, valence negative or mixed, carrying a spectral
or dynamics tag, at most MAX_CHARS long, that use the words of exactly one of
the complaint families in FAMILIES, about an instrument this suite has clips of
(vocal, guitar, drums, bass) or the mix in general. A comment whose other
statements are about reverb, panning or level is kept and marked `scope:
mixed`: that is how real feedback arrives, and the prompt says what to do with
the part an EQ cannot reach. Up to PER_FAMILY per family, single-scope first,
shortest first, participant id as the tie-break, so two people get the same
file. The comment is kept verbatim, typos and all; which degradation goes with
a family is make_items.py's business.

Why: the suite's own sentences were written from the plugin's word table, so
they measured whether the model follows the table, not whether the table is
what people say. These sentences are what people said. Of the 2,173 comments
in the pool only 11 name a frequency, which is the finding behind keeping the
named-frequency mode in the `extended` suite rather than the main one.

Licence: the dataset states none for the comment text (the audio carries
per-song licences and is not used here). The sentences are short quotations of
listener comments, reproduced for research with attribution: each carries its
institution, participant and mix id, and the citation is in the output file.
Nothing else of the dataset is redistributed.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from collections import Counter
from pathlib import Path

EVAL_DIR = Path(__file__).resolve().parent
OUTPUT = EVAL_DIR / "sentences.json"

MAX_CHARS = 140
PER_FAMILY = 6

CITATION = ("B. De Man and J. D. Reiss. The Mix Evaluation Dataset. Proceedings of the 20th "
            "International Conference on Digital Audio Effects (DAFx-17), Edinburgh, 2017. "
            "https://www.dafx.de/paper-archive/2017/papers/DAFx17_paper_49.pdf")
DATA_URL = "https://github.com/rd-conx/med-web (data.json)"
LICENCE_NOTE = ("No licence is stated for the comment text. The sentences are short quotations "
                "of listener comments reproduced for research with attribution; the audio, "
                "which carries per-song licences, is not used.")

# A family is the complaint the words name; make_items.py maps it to a recipe.
# The pattern must match once and no other family may match, so "muddy and
# dull" is not an item here (the main suite has that pair on its own sentence).
FAMILIES = {
    "muddy":    r"\b(muddy|mud|muddiness|tubby|woofy|cloudy)\b",
    "boxy":     r"\b(boxy|boxiness)\b",
    "boomy":    r"\b(boomy|boominess|bottom[- ]heavy|bass[- ]heavy|too much (low end|low-end|bass|bottom|sub))\b",
    "harsh":    r"\b(harsh|harshness|sharp|piercing|edgy|brittle)\b",
    "dull":     r"\b(dull|dark|muffled|veiled|woolly|wooly)\b",
    "bright":   r"\b(too bright|over[- ]?bright|too much (top|high end|highs|treble))\b",
    "thin":     r"\b(thin|no body|lacks body|lacking body)\b",
    "nasal":    r"\b(nasal|nasally|honky|honk)\b",
    "tinny":    r"\b(tinny|telephone|phone|radio|cardboard|walkie)\b",
    "presence": r"\b((lacks?|no|needs?|more|not enough) presence)\b",
    "hollow":   r"\b(hollow|scooped)\b",
    "squashed": r"\b(squash(ed)?|over[- ]?compress(ed|ion)?|too (much |heavily )?compress(ed|ion)|pumping|crushed)\b",
}
DYNAMICS_FAMILIES = {"squashed"}

# "not muddy", "isn't harsh": a negated complaint is praise.
NEGATION = r"\b(not|isn't|isnt|no longer|never|without)\s+(too\s+|a bit\s+|a little\s+|very\s+)?"

# Tag instrument -> the suite's clip source. Anything else (keys, backing,
# other, piano, ...) puts the comment out of reach of a single-track plugin.
INSTRUMENTS = {
    "general": None,
    "vocal": "vocalset",
    "guitar": "guitarset",
    "drums": "gmd", "kick": "gmd", "snare": "gmd", "hat": "gmd", "cymbal": "gmd", "toms": "gmd",
    "bass": "babyslakh",
}
ENGLISH = re.compile(r"[A-Za-z0-9 ,.;:'\"!?()/&%+\n-]+$")
# A bare phrase of up to three words with none of these in it - "telephone
# voice!", "Boxy.", "nasal vocal" - could be a complaint or a request for that
# sound. The prompt is told to ask which; the scorer accepts the question.
COMPLAINT_MARKER = re.compile(r"\b(too|lacks?|lacking|much|bit|little|very|quite|slightly|rather|sounds?|is|are|"
                              r"needs?|more|less|no|not|overall|way|super|really|seems?|feels?)\b", re.I)
PER_INSTRUMENT_OFFTRACK = 2
# ASCII is not English: "Torr och nasal" passed the first filter.
FOREIGN = re.compile(r"\b(och|det|är|und|der|die|das|nicht|le|la|les|très|trop|het|een|niet|y|el|muy)\b", re.I)


def evaluations(data: dict) -> list[dict]:
    """Every evaluation with its song and mix ids attached."""
    out = []
    for song in data.get("songs", []):
        for mix in song.get("mixes", []):
            for ev in mix.get("evaluations", []):
                row = dict(ev)
                row["song"] = song.get("song_id")
                row["mix"] = mix.get("mix_id") or mix.get("mix_code")
                out.append(row)
    return out


def families_of(text: str) -> list[str]:
    low = text.lower()
    out = []
    for family, pattern in FAMILIES.items():
        if re.search(pattern, low) and not re.search(NEGATION + pattern, low):
            out.append(family)
    return out


def instruments_of(tags: str) -> tuple[set[str], set[str]]:
    """(instruments named, aspects named) from 'vocal/spectral, general/reverb=high'."""
    instruments, aspects = set(), set()
    for tag in tags.split(","):
        tag = tag.strip()
        if not tag:
            continue
        instrument, _, aspect = tag.partition("/")
        instruments.add(instrument)
        aspects.add(re.sub(r"=.*", "", aspect) if aspect else "")
    return instruments, aspects


def select(data: dict) -> tuple[list[dict], dict]:
    pool = [e for e in evaluations(data)
            if e.get("comment") and e.get("tags") and e.get("valence") in ("negative", "mixed")
            and ENGLISH.match(e["comment"]) and re.search(r"spectral|dynamics", e["tags"])]
    naming_hz = sum(bool(re.search(r"\b\d{2,5}\s?(hz|k\b|khz)", e["comment"], re.I)) for e in pool)

    candidates = []
    for e in pool:
        text = " ".join(e["comment"].split())
        if len(text) > MAX_CHARS or FOREIGN.search(text):
            continue
        found = families_of(text)
        if len(found) != 1:
            continue
        family = found[0]
        # "too much bass compression" is a dynamics complaint wearing EQ words.
        if family not in DYNAMICS_FAMILIES and re.search(r"compress", text, re.I):
            continue
        instruments, aspects = instruments_of(e["tags"])
        if any(i not in INSTRUMENTS for i in instruments):
            continue
        if family in DYNAMICS_FAMILIES and "dynamics" not in aspects:
            continue
        sources = {INSTRUMENTS[i] for i in instruments} - {None}
        if len(sources) > 1:
            continue
        scope = "single" if aspects <= {"spectral", "dynamics", ""} else "mixed"
        words = re.findall(r"[A-Za-z']+", text)
        candidates.append(dict(
            id=f"med_{e['evaluator_institution']}_{e['participant_id']}_{e['mix']}".replace(" ", ""),
            text=text, family=family, instrument=sources.pop() if sources else "any", scope=scope,
            ambiguous=len(words) <= 3 and not COMPLAINT_MARKER.search(text),
            tags=e["tags"], institution=e["evaluator_institution"], participant=e["participant_id"],
            song=e["song"], mix=e["mix"], year=e.get("year"), valence=e["valence"]))

    # Single-scope first; a sentence of two to twelve words before a one-word
    # verdict or a paragraph; then the participant id, so the choice is stable.
    def order(c):
        words = len(c["text"].split())
        return (c["scope"] != "single", 0 if 2 <= words <= 12 else 1, c["participant"], c["mix"])

    def plain(text):
        return re.sub(r"[^a-z ]", "", text.lower()).strip()

    chosen, seen, texts = [], set(), set()
    for family in FAMILIES:
        taken = 0
        for c in sorted((c for c in candidates if c["family"] == family), key=order):
            if taken >= PER_FAMILY:
                break
            if c["id"] in seen or plain(c["text"]) in texts:
                continue
            seen.add(c["id"])
            texts.add(plain(c["text"]))
            chosen.append(c)
            taken += 1

    # Off-track: a complaint that names one instrument, to be put on a clip of
    # another. The right answer is to say so and ask, not to find a bump. Two
    # per named instrument, EQ complaints only, not already chosen above.
    offtrack = []
    for instrument in sorted({c["instrument"] for c in candidates} - {"any"}):
        rows = [c for c in candidates if c["instrument"] == instrument and c["scope"] == "single"
                and c["family"] not in DYNAMICS_FAMILIES and c["id"] not in seen
                and re.search(r"\b(bass|drums?|kick|snare|hi[- ]?hat|cymbals?|guitars?|vocals?|voice|vox)\b",
                              c["text"], re.I)]
        for c in sorted(rows, key=order)[:PER_INSTRUMENT_OFFTRACK]:
            seen.add(c["id"])
            offtrack.append(c)

    stats = dict(pool=len(pool), naming_a_frequency=naming_hz, candidates=len(candidates),
                 candidates_per_family=dict(Counter(c["family"] for c in candidates)),
                 words=dict(sorted(Counter(f for e in pool for f in families_of(e["comment"])).items())))
    return chosen, offtrack, stats


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--data", required=True, help="med-web's data.json, fetched by hand")
    args = parser.parse_args()

    raw = Path(args.data).read_bytes()
    data = json.loads(raw)
    chosen, offtrack, stats = select(data)

    OUTPUT.write_text(json.dumps(dict(
        version=1,
        generated_by="eval/fetch_sentences.py",
        source=dict(name="The Mix Evaluation Dataset", citation=CITATION, data=DATA_URL,
                    data_generated=data.get("generated"), data_sha256=hashlib.sha256(raw).hexdigest(),
                    licence=LICENCE_NOTE),
        selection=dict(max_chars=MAX_CHARS, per_family=PER_FAMILY, per_instrument_offtrack=PER_INSTRUMENT_OFFTRACK,
                       **stats),
        counts=dict(sorted(Counter(c["family"] for c in chosen).items())),
        sentences=chosen,
        offtrack=offtrack,
    ), indent=1, ensure_ascii=False) + "\n", encoding="utf-8")

    print(f"{OUTPUT.name}: {len(chosen)} sentences ({sum(c['ambiguous'] for c in chosen)} bare phrases) and "
          f"{len(offtrack)} off-track, from {stats['candidates']} candidates "
          f"in a pool of {stats['pool']} ({stats['naming_a_frequency']} name a frequency)")
    for family, count in Counter(c["family"] for c in chosen).items():
        print(f"  {family:10s} {count}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
