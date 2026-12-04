#!/usr/bin/env python3
"""
Cuts the evaluation corpus out of the raw dataset archives.

    uv run --project eval python -I eval/fetch_clips.py --raw <dir>
    uv run --project eval python -I eval/fetch_clips.py --raw <dir> --describe

Four sources, all CC BY 4.0: GuitarSet mono-mic (20 clips), VocalSet (20),
Groove MIDI Dataset drum audio (10) and BabySlakh bass stems (10). Each clip is
20 s (or the whole file when it is between 15 and 20 s), loudness-normalised to
-18 LUFS, written at its native sample rate as eval/clips/<id>.flac, and recorded
in eval/manifest.json with the file it came from, the offset, the sha256 of the
output and the attribution. eval/ATTRIBUTION.md is generated from the manifest.

Selection is deterministic - sorted archive listings, round-robin across
players, singers, drummers and tracks - so two people with the same archives
cut the same corpus. The window inside a file is the 20 s with the most seconds
of signal above -45 dBFS, earliest on a tie, which is what keeps a bass stem's
clip on a passage where the bass is playing.

The raw directory is treated as untrusted data: archive members are extracted
by name into a separate work directory, nothing is executed from it, and this
script is meant to run under python -I. Audio measurement for --describe comes
from the repo's own ClipDescribe (OfflineAnalysis) when it has been built; the
numpy fallback is labelled as an approximation because it is one.

Nothing here downloads anything. The archives are fetched by hand, from:
  GuitarSet   https://zenodo.org/records/3371780   audio_mono-mic.zip
  VocalSet    https://zenodo.org/records/1193957   VocalSet.zip
  GMD         https://magenta.tensorflow.org/datasets/groove   groove-v1.0.0.zip
  BabySlakh   https://zenodo.org/records/4603870   babyslakh_16k.tar.gz
"""

from __future__ import annotations

import argparse
import csv
import hashlib
import io
import json
import re
import shutil
import subprocess
import sys
import tarfile
import zipfile
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np
import pyloudnorm as pyln
import soundfile as sf
import yaml

TARGET_LUFS = -18.0
CLIP_SECONDS = 20.0
MIN_SECONDS = 15.0
ACTIVE_DBFS = -45.0          # a second with RMS above this counts as playing
PEAK_CEILING_DBFS = -1.0     # normalisation never pushes a sample past this

EVAL_DIR = Path(__file__).resolve().parent
REPO_DIR = EVAL_DIR.parent

# One record per source. `attribution` is the string that goes next to every
# clip; `track` is what the agent is told the material is.
SOURCES = {
    "guitarset": dict(
        archive="guitarset/audio_mono-mic.zip",
        count=20,
        name="GuitarSet",
        license="CC BY 4.0",
        license_url="https://creativecommons.org/licenses/by/4.0/",
        url="https://doi.org/10.5281/zenodo.3371780",
        attribution="Q. Xi, R. Bittner, J. Pauwels, X. Ye, J. P. Bello. GuitarSet: A Dataset for Guitar "
                    "Transcription. ISMIR 2018. Zenodo, https://doi.org/10.5281/zenodo.3371780. CC BY 4.0.",
        track="acoustic guitar",
    ),
    "vocalset": dict(
        archive="vocalset/VocalSet.zip",
        count=20,
        name="VocalSet",
        license="CC BY 4.0",
        license_url="https://creativecommons.org/licenses/by/4.0/",
        url="https://doi.org/10.5281/zenodo.1193957",
        attribution="J. Wilkins, P. Seetharaman, A. Wahl, B. Pardo. VocalSet: A Singing Voice Dataset. "
                    "ISMIR 2018. Zenodo, https://doi.org/10.5281/zenodo.1193957. CC BY 4.0.",
        track="solo vocal",
    ),
    "gmd": dict(
        archive="gmd/groove-v1.0.0.zip",
        count=10,
        name="Groove MIDI Dataset",
        license="CC BY 4.0",
        license_url="https://creativecommons.org/licenses/by/4.0/",
        url="https://magenta.tensorflow.org/datasets/groove",
        attribution="J. Gillick, A. Roberts, J. Engel, D. Eck, D. Bamman. Learning to Groove with Inverse "
                    "Sequence Transformations. ICML 2019. https://magenta.tensorflow.org/datasets/groove. CC BY 4.0.",
        track="drum kit",
    ),
    "babyslakh": dict(
        archive="babyslakh/babyslakh_16k.tar.gz",
        count=10,
        name="BabySlakh",
        license="CC BY 4.0",
        license_url="https://creativecommons.org/licenses/by/4.0/",
        url="https://doi.org/10.5281/zenodo.4603870",
        attribution="E. Manilow, G. Wichern, P. Seetharaman, J. Le Roux. Cutting Music Source Separation Some "
                    "Slakh: A Dataset to Study the Impact of Training Data Quality and Quantity. WASPAA 2019. "
                    "Zenodo, https://doi.org/10.5281/zenodo.4603870. CC BY 4.0.",
        track="bass guitar",
    ),
}


@dataclass
class Candidate:
    source: str
    clip_id: str
    member: str                      # path inside the archive
    meta: dict = field(default_factory=dict)
    # A 16 kHz stem has nothing above 8 kHz, so the item generator must not hand
    # it a defect up there. Set per source after the file is read.
    max_degradation_hz: float | None = None


# -----------------------------------------------------------------------------
# selection
# -----------------------------------------------------------------------------
def select_guitarset(zf: zipfile.ZipFile, count: int) -> list[Candidate]:
    """Round-robin over the six players, alternating comp and solo, never the
    same style twice for one player while another is available.

    Member names look like 00_SS3-84-Bb_comp_mic.wav: player, style+number,
    tempo, key, comp|solo.
    """
    pattern = re.compile(r"^(\d\d)_([A-Za-z]+)(\d)-(\d+)-([A-Za-z#b]+)_(comp|solo)_mic\.wav$")
    by_player: dict[str, list[tuple[str, str, str, str]]] = {}

    for info in sorted(zf.infolist(), key=lambda i: i.filename):
        match = pattern.match(Path(info.filename).name)
        if not match or "/" in info.filename:
            continue
        player, style, number, bpm, key, part = match.groups()
        by_player.setdefault(player, []).append((style, number, part, info.filename))

    chosen: list[Candidate] = []
    used_styles: dict[str, set[str]] = {p: set() for p in by_player}
    round_index = 0

    # A few more than asked for, so a file that turns out unusable has a
    # stand-in without the selection being re-run by hand.
    while len(chosen) < count + 4 and round_index < 12:
        want_part = "comp" if round_index % 2 == 0 else "solo"
        for index, player in enumerate(sorted(by_player)):
            if len(chosen) >= count + 4:
                break
            pool = [c for c in by_player[player] if c[3] not in {x.member for x in chosen}]
            preferred = [c for c in pool if c[2] == want_part and c[0] not in used_styles[player]]
            fallback = [c for c in pool if c[0] not in used_styles[player]] or pool
            options = preferred or fallback
            if not options:
                continue
            # Rotate the style with the player, so a round is not six of one.
            styles = sorted({c[0] for c in options})
            style = styles[(index + round_index) % len(styles)]
            pick = next(c for c in options if c[0] == style)
            style, number, part, member = pick
            used_styles[player].add(style)
            chosen.append(Candidate(
                source="guitarset",
                clip_id=f"gs_{player}_{style}{number}_{part}",
                member=member,
                meta=dict(player=player, style=style, part=part),
            ))
        round_index += 1

    return chosen


def select_vocalset(zf: zipfile.ZipFile, count: int) -> list[Candidate]:
    """One clip per singer first (all twenty have a file of 15 s or more), then
    a second round if more are wanted, rotating the technique by singer so the
    corpus is not twenty scales.

    Members are FULL/<singer>/<technique>/<variant>/<file>.wav, 44.1 kHz 16-bit
    mono, so the uncompressed size says the duration before anything is
    extracted.
    """
    min_bytes = int(MIN_SECONDS * 44100 * 2) + 44
    by_singer: dict[str, list[tuple[str, str]]] = {}

    for info in sorted(zf.infolist(), key=lambda i: i.filename):
        parts = info.filename.split("/")
        if len(parts) < 4 or parts[0] != "FULL" or "__MACOSX" in info.filename:
            continue
        if not info.filename.endswith(".wav") or info.file_size < min_bytes:
            continue
        singer, technique = parts[1], parts[2]
        by_singer.setdefault(singer, []).append((technique, info.filename))

    def singer_key(name: str) -> tuple[int, int]:
        match = re.match(r"(female|male)(\d+)", name)
        return (0 if match.group(1) == "female" else 1, int(match.group(2))) if match else (2, 0)

    singers = sorted(by_singer, key=singer_key)
    chosen: list[Candidate] = []
    taken: set[str] = set()
    round_index = 0

    # Two rounds' worth: a chosen file can still fail the activity check (one
    # VocalSet excerpt is near silence), and the caller stops at `count`.
    while len(chosen) < 2 * count and round_index < 6:
        for index, singer in enumerate(singers):
            if len(chosen) >= 2 * count:
                break
            files = [f for f in by_singer[singer] if f[1] not in taken]
            if not files:
                continue
            techniques = sorted({t for t, _ in files})
            # Rotate which technique a singer contributes so neighbours differ.
            technique = techniques[(index + round_index) % len(techniques)]
            member = next(f for t, f in files if t == technique)
            taken.add(member)
            suffix = "" if round_index == 0 else f"_{round_index + 1}"
            chosen.append(Candidate(
                source="vocalset",
                clip_id=f"vs_{singer}_{technique}{suffix}",
                member=member,
                meta=dict(singer=singer, technique=technique, variant=member.split("/")[3] if len(member.split("/")) > 4 else ""),
            ))
        round_index += 1

    return chosen


def select_gmd(zf: zipfile.ZipFile, count: int) -> list[Candidate]:
    """One performance per drummer, 20 s or longer, a style family nobody else
    has taken while one is available, beats before fills. info.csv carries all
    of that, so no audio is read to choose.
    """
    with zf.open("groove/info.csv") as handle:
        rows = list(csv.DictReader(io.TextIOWrapper(handle, encoding="utf-8")))

    rows = [r for r in rows if float(r["duration"]) >= CLIP_SECONDS and r["audio_filename"]]
    rows.sort(key=lambda r: (r["drummer"], r["beat_type"] != "beat", r["style"], r["id"]))

    by_drummer: dict[str, list[dict]] = {}
    for row in rows:
        by_drummer.setdefault(row["drummer"], []).append(row)

    def drummer_key(name: str) -> int:
        match = re.search(r"(\d+)", name)
        return int(match.group(1)) if match else 0

    chosen: list[Candidate] = []
    used_styles: set[str] = set()
    taken: set[str] = set()
    round_index = 0

    # Two rounds' worth; the caller stops at `count`. drummer2 has no audio for
    # any performance over 20 s, so a tenth drummer is a second from another.
    while len(chosen) < 2 * count and round_index < 4:
        for drummer in sorted(by_drummer, key=drummer_key):
            if len(chosen) >= 2 * count:
                break
            pool = [r for r in by_drummer[drummer] if r["audio_filename"] not in taken]
            fresh = [r for r in pool if r["style"].split("/")[0] not in used_styles]
            pick = (fresh or pool or [None])[0]
            if pick is None:
                continue
            family = pick["style"].split("/")[0]
            used_styles.add(family)
            taken.add(pick["audio_filename"])
            suffix = "" if round_index == 0 else f"_{round_index + 1}"
            chosen.append(Candidate(
                source="gmd",
                clip_id=f"gmd_{drummer}_{family}{suffix}",
                member="groove/" + pick["audio_filename"],
                meta=dict(drummer=drummer, style=pick["style"], bpm=int(pick["bpm"]),
                          beat_type=pick["beat_type"], split=pick["split"], session=pick["session"]),
            ))
        round_index += 1

    return chosen


def select_babyslakh(tf: tarfile.TarFile, count: int) -> list[Candidate]:
    """Every track's bass stem, as metadata.yaml names it and as long as the
    stem file is actually in the archive. More than `count` come back on
    purpose: whether the bass is playing in some 20 s window is only known once
    the audio is read, so the caller keeps the first `count` that pass.
    """
    names = set(tf.getnames())
    candidates: list[Candidate] = []

    for member in sorted(names):
        if not member.endswith("/metadata.yaml"):
            continue
        track_dir = member.rsplit("/", 1)[0]
        track = track_dir.rsplit("/", 1)[-1]

        with tf.extractfile(member) as handle:
            meta = yaml.safe_load(handle)

        for stem_id, stem in sorted((meta.get("stems") or {}).items()):
            if stem.get("inst_class") != "Bass" or stem.get("is_drum"):
                continue
            stem_member = f"{track_dir}/stems/{stem_id}.wav"
            if stem_member not in names:
                continue
            candidates.append(Candidate(
                source="babyslakh",
                clip_id=f"bs_{track}",
                member=stem_member,
                meta=dict(track=track, stem=stem_id, program=stem.get("midi_program_name"),
                          plugin=stem.get("plugin_name")),
            ))
            break   # one bass per track

    return candidates


# -----------------------------------------------------------------------------
# audio
# -----------------------------------------------------------------------------
def active_seconds(mono: np.ndarray, rate: int) -> np.ndarray:
    """Per whole second: is the RMS above the activity floor."""
    block = rate
    count = len(mono) // block
    if count == 0:
        return np.zeros(0, dtype=bool)
    frames = mono[: count * block].reshape(count, block)
    rms = np.sqrt(np.mean(frames.astype(np.float64) ** 2, axis=1))
    return 20 * np.log10(np.maximum(rms, 1e-9)) > ACTIVE_DBFS


def best_window(audio: np.ndarray, rate: int) -> tuple[int, int, float]:
    """(offset, length, active fraction) for the clip window: the 20 s with the
    most active seconds, earliest on a tie; the whole file when it is shorter
    than 20 s.
    """
    total = len(audio)
    length = min(total, int(CLIP_SECONDS * rate))
    mono = audio if audio.ndim == 1 else audio.mean(axis=1)
    active = active_seconds(mono, rate)

    if total <= length or len(active) == 0:
        fraction = float(active.mean()) if len(active) else 0.0
        return 0, length, fraction

    window = int(CLIP_SECONDS)
    best_offset, best_count = 0, -1
    for start in range(0, max(1, len(active) - window + 1)):
        count = int(active[start:start + window].sum())
        if count > best_count:
            best_offset, best_count = start, count
    return best_offset * rate, length, best_count / window


def normalise(audio: np.ndarray, rate: int) -> tuple[np.ndarray, float, float]:
    """Scale to TARGET_LUFS; returns (audio, loudness after, peak dBFS after).
    A clip whose peaks would pass the ceiling is held under it instead, and
    the manifest records the loudness it actually landed at.
    """
    meter = pyln.Meter(rate)
    loudness = meter.integrated_loudness(audio)
    gain = 10 ** ((TARGET_LUFS - loudness) / 20)
    peak = float(np.max(np.abs(audio))) * gain
    ceiling = 10 ** (PEAK_CEILING_DBFS / 20)
    if peak > ceiling:
        gain *= ceiling / peak
    scaled = (audio * gain).astype(np.float32)
    return scaled, float(meter.integrated_loudness(scaled)), 20 * float(np.log10(max(1e-9, float(np.max(np.abs(scaled))))))


def sha256_of(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def archive_ok(path: Path) -> bool:
    if not path.is_file():
        print(f"  missing: {path}")
        return False
    try:
        if path.suffix == ".zip":
            with zipfile.ZipFile(path) as zf:
                bad = zf.testzip()
            if bad:
                print(f"  corrupt member in {path.name}: {bad}")
                return False
        else:
            with tarfile.open(path, "r:gz") as tf:
                for _ in tf:
                    pass
    except (zipfile.BadZipFile, tarfile.TarError, EOFError, OSError) as error:
        print(f"  unreadable {path.name}: {error}")
        return False
    return True


# -----------------------------------------------------------------------------
# cutting
# -----------------------------------------------------------------------------
def cut_clip(candidate: Candidate, wav_path: Path, clips_dir: Path, source: dict,
             min_active: float) -> dict | None:
    audio, rate = sf.read(wav_path, dtype="float32", always_2d=False)

    if len(audio) < MIN_SECONDS * rate:
        print(f"  skip {candidate.clip_id}: {len(audio) / rate:.1f} s is under {MIN_SECONDS:.0f} s")
        return None

    offset, length, active = best_window(audio, rate)
    if active < min_active:
        print(f"  skip {candidate.clip_id}: only {active:.0%} of the best window has signal")
        return None

    window = audio[offset: offset + length]
    scaled, loudness, peak_db = normalise(window, rate)

    out_path = clips_dir / f"{candidate.clip_id}.flac"
    sf.write(out_path, scaled, rate, subtype="PCM_24", format="FLAC")

    channels = 1 if scaled.ndim == 1 else scaled.shape[1]
    # Everything above the clip's own band edge is nothing to EQ; a defect is
    # kept well under Nyquist so its whole shape is inside the audio.
    max_hz = 4000.0 if rate <= 16000 else 16000.0

    entry = dict(
        id=candidate.clip_id,
        source=candidate.source,
        dataset=source["name"],
        source_file=candidate.member,
        source_archive=source["archive"],
        offset_seconds=round(offset / rate, 3),
        duration_seconds=round(length / rate, 3),
        sample_rate=rate,
        channels=channels,
        loudness_lufs=round(loudness, 2),
        peak_dbfs=round(peak_db, 2),
        active_fraction=round(active, 2),
        max_degradation_hz=max_hz,
        track=source["track"],
        license=source["license"],
        license_url=source["license_url"],
        url=source["url"],
        attribution=source["attribution"],
        meta=candidate.meta,
        file=f"clips/{out_path.name}",
        sha256=sha256_of(out_path),
    )
    print(f"  {candidate.clip_id:34s} {length / rate:5.1f} s @ {offset / rate:5.1f} s  {rate} Hz  "
          f"{loudness:6.1f} LUFS  peak {peak_db:5.1f}  active {active:.0%}")
    return entry


def process_source(key: str, raw: Path, work: Path, clips_dir: Path) -> list[dict]:
    source = SOURCES[key]
    archive = raw / source["archive"]
    print(f"{source['name']} ({archive.name})")

    if not archive_ok(archive):
        print(f"  skipped: archive not usable")
        return []

    extract_dir = work / key
    extract_dir.mkdir(parents=True, exist_ok=True)
    entries: list[dict] = []
    count = source["count"]

    if key == "babyslakh":
        with tarfile.open(archive, "r:gz") as tf:
            candidates = select_babyslakh(tf, count)
            members = [tf.getmember(c.member) for c in candidates]
            tf.extractall(extract_dir, members=members, filter="data")
        # A stem is kept only when the bass is playing through most of its
        # best window: a bass that sits out the verse is not bass material.
        for candidate in candidates:
            if len(entries) >= count:
                break
            entry = cut_clip(candidate, extract_dir / candidate.member, clips_dir, source, min_active=0.8)
            if entry:
                entries.append(entry)
        return entries

    with zipfile.ZipFile(archive) as zf:
        if key == "guitarset":
            candidates = select_guitarset(zf, count)
        elif key == "vocalset":
            candidates = select_vocalset(zf, count)
        else:
            candidates = select_gmd(zf, count)

        for candidate in candidates:
            zf.extract(candidate.member, extract_dir)

    for candidate in candidates:
        if len(entries) >= count:
            break
        entry = cut_clip(candidate, extract_dir / candidate.member, clips_dir, source, min_active=0.5)
        if entry:
            entries.append(entry)

    if len(entries) < count:
        print(f"  only {len(entries)} of {count} wanted")
    return entries


# -----------------------------------------------------------------------------
# outputs
# -----------------------------------------------------------------------------
def write_attribution(manifest: dict, path: Path) -> None:
    lines = [
        "# Evaluation corpus attribution",
        "",
        "Generated by `eval/fetch_clips.py` from `eval/manifest.json`; do not edit by hand.",
        "",
        "The clips under `eval/clips/` are excerpts of the recordings below, cut to 20 s and",
        "loudness-normalised to -18 LUFS, or as close to it as a -1 dBFS peak ceiling allows",
        "(the manifest records each clip's measured loudness). They are not in the repository;",
        "the script cuts them from the original archives. All sources are Creative Commons Attribution 4.0",
        "(https://creativecommons.org/licenses/by/4.0/), which is separate from and does not",
        "change the MIT licence on the code. The battery further degrades each clip with EQ",
        "and dynamics changes so the agent can be scored on undoing them; those derivatives are",
        "generated on the fly and never redistributed.",
        "",
    ]
    clips = manifest["clips"]
    for key, source in SOURCES.items():
        mine = [c for c in clips if c["source"] == key]
        if not mine:
            continue
        lines += [f"## {source['name']} ({len(mine)} clips)", "",
                  f"{source['attribution']}", "",
                  f"Source: {source['url']}  ", f"Licence: {source['license']} ({source['license_url']})", "",
                  "| clip | source file | offset s | length s | rate |", "|---|---|---|---|---|"]
        for c in mine:
            lines.append(f"| `{c['id']}` | `{c['source_file']}` | {c['offset_seconds']:.1f} | "
                         f"{c['duration_seconds']:.1f} | {c['sample_rate']} |")
        lines.append("")
    path.write_text("\n".join(lines), encoding="utf-8")


def find_clip_describe(explicit: str | None) -> Path | None:
    if explicit:
        path = Path(explicit)
        return path if path.is_file() else None
    for config in ("Release", "Debug"):
        for name in ("ClipDescribe", "ClipDescribe.exe"):
            path = REPO_DIR / "build" / "ClipDescribe_artefacts" / config / name
            if path.is_file():
                return path
    return None


def describe_numpy(path: Path) -> dict:
    """Describe-only approximation when ClipDescribe is not built. Not
    OfflineAnalysis: crest is peak over RMS of the mono mixdown, loudness is
    pyloudnorm's gated integrated value, and the octave bands are rfft power
    sums over one whole-file window. Good enough to spot a silent or clipped
    clip, not comparable to what the agent is told.
    """
    audio, rate = sf.read(path, dtype="float32", always_2d=True)
    mono = audio.mean(axis=1)
    peak = float(np.max(np.abs(audio)))
    rms = float(np.sqrt(np.mean(mono ** 2)))
    spectrum = np.abs(np.fft.rfft(mono * np.hanning(len(mono)))) ** 2
    freqs = np.fft.rfftfreq(len(mono), 1 / rate)
    bands = []
    for octave in range(10):
        centre = 31.25 * 2 ** octave
        inside = (freqs >= centre / np.sqrt(2)) & (freqs < centre * np.sqrt(2))
        power = spectrum[inside].sum() * (2 / len(mono)) ** 2 if inside.any() else 0.0
        bands.append(10 * np.log10(max(power, 1e-10)))
    return dict(
        loudness_lufs=float(pyln.Meter(rate).integrated_loudness(audio)),
        crest_db=20 * np.log10(max(peak, 1e-9) / max(rms, 1e-9)),
        psr_db=None, loudness_range_lu=None, transients_per_second=None,
        octave_average_db=bands, approximation=True,
    )


def describe(manifest: dict, clips_dir: Path, tool: Path | None) -> None:
    if tool is None:
        print("ClipDescribe is not built; printing a numpy APPROXIMATION (not OfflineAnalysis).")
        print("Build it with: cmake --build build --target ClipDescribe\n")

    labels = ["31", "63", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"]
    print(f"{'clip':34s} {'LUFS':>6s} {'crest':>6s} {'PSR':>5s} {'LRA':>5s} {'tr/s':>5s}  " + " ".join(f"{l:>4s}" for l in labels))

    for clip in manifest["clips"]:
        path = clips_dir.parent / clip["file"]
        if not path.is_file():
            print(f"{clip['id']:34s} missing")
            continue
        if tool:
            result = subprocess.run([str(tool), str(path)], capture_output=True, text=True, check=False)
            if result.returncode != 0 or not result.stdout.strip():
                print(f"{clip['id']:34s} ClipDescribe failed: {result.stderr.strip()}")
                continue
            data = json.loads(result.stdout.strip().splitlines()[-1])
        else:
            data = describe_numpy(path)

        def fmt(value, width, decimals=1):
            return f"{value:{width}.{decimals}f}" if isinstance(value, (int, float)) else " " * (width - 1) + "-"

        bands = " ".join(f"{b:4.0f}" for b in data["octave_average_db"])
        print(f"{clip['id']:34s} {fmt(data.get('loudness_lufs'), 6)} {fmt(data.get('crest_db'), 6)} "
              f"{fmt(data.get('psr_db'), 5)} {fmt(data.get('loudness_range_lu'), 5)} "
              f"{fmt(data.get('transients_per_second'), 5)}  {bands}")


# -----------------------------------------------------------------------------
def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--raw", type=Path, help="directory holding the downloaded archives (needed to cut)")
    parser.add_argument("--work", type=Path, help="where archive members are extracted (default: <raw>/../work)")
    parser.add_argument("--out", type=Path, default=EVAL_DIR, help="eval directory (default: next to this script)")
    parser.add_argument("--sources", nargs="*", choices=sorted(SOURCES), help="only these sources")
    parser.add_argument("--describe", action="store_true", help="measure the clips in the manifest and print a table")
    parser.add_argument("--attribution-only", action="store_true", help="rewrite ATTRIBUTION.md from the manifest, cut nothing")
    parser.add_argument("--clip-describe", help="path to the ClipDescribe binary for --describe")
    parser.add_argument("--keep-work", action="store_true", help="leave the extracted members in place")
    args = parser.parse_args()

    out_dir: Path = args.out.resolve()
    clips_dir = out_dir / "clips"
    manifest_path = out_dir / "manifest.json"

    if args.describe or args.attribution_only:
        if not manifest_path.is_file():
            print(f"no manifest at {manifest_path}; cut the clips first")
            return 1
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        if args.describe:
            describe(manifest, clips_dir, find_clip_describe(args.clip_describe))
        else:
            write_attribution(manifest, out_dir / "ATTRIBUTION.md")
            print(f"wrote {out_dir / 'ATTRIBUTION.md'}")
        return 0

    if args.raw is None:
        print("--raw is needed to cut clips")
        return 2

    raw: Path = args.raw.resolve()
    work: Path = (args.work or raw.parent / "work").resolve()
    if work == raw or raw in work.parents:
        print("the work directory must not be inside the raw directory")
        return 2

    clips_dir.mkdir(parents=True, exist_ok=True)
    work.mkdir(parents=True, exist_ok=True)

    existing = json.loads(manifest_path.read_text(encoding="utf-8")) if manifest_path.is_file() else {"clips": []}
    sources = args.sources or list(SOURCES)

    # Re-cut only the requested sources; keep the others' entries as they are.
    kept = [c for c in existing.get("clips", []) if c["source"] not in sources]
    new_entries: list[dict] = []
    skipped: list[str] = []

    for key in sources:
        entries = process_source(key, raw, work, clips_dir)
        if not entries:
            skipped.append(key)
        new_entries += entries
        print()

    clips = sorted(kept + new_entries, key=lambda c: (list(SOURCES).index(c["source"]), c["id"]))
    manifest = dict(
        version=1,
        generated_by="eval/fetch_clips.py",
        target_lufs=TARGET_LUFS,
        clip_seconds=CLIP_SECONDS,
        sources={k: {kk: vv for kk, vv in v.items() if kk != "count"} for k, v in SOURCES.items()},
        clips=clips,
    )
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    write_attribution(manifest, out_dir / "ATTRIBUTION.md")

    if not args.keep_work:
        shutil.rmtree(work, ignore_errors=True)

    per_source = {k: sum(1 for c in clips if c["source"] == k) for k in SOURCES}
    total_bytes = sum((out_dir / c["file"]).stat().st_size for c in clips if (out_dir / c["file"]).is_file())
    print(f"manifest: {len(clips)} clips, {total_bytes / 1e6:.1f} MB  " + "  ".join(f"{k} {n}" for k, n in per_source.items()))
    if skipped:
        print(f"not processed: {', '.join(skipped)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
