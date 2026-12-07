"""Two or more battery runs side by side, on the items they share.

    uv run --project eval python -I eval/compare.py eval/logs/<before>.eval eval/logs/<after>.eval

Per family/mode: full / partial / wrong counts and the mean primary score for
each run, then the agreement between the first two runs' verdicts, item by
item, and the items whose verdict changed. Two identical runs agree on about
87 % of items, so a change that moves a group by less than that noise did not
move it. A run here is one log; pass several logs for one run as a
comma-separated list. A run is headed by its `--tags` / `--metadata` label when
it has one, else by the log's name.
"""

import sys
from collections import Counter, defaultdict
from pathlib import Path
from statistics import mean

from inspect_ai.log import read_eval_log

sys.path.insert(0, str(Path(__file__).resolve().parent))   # python -I drops it
from summarise import run_label  # noqa: E402


def load(spec):
    """item id -> [verdict per epoch], the item for each id, and the run's label."""
    verdicts, items, primary, label = defaultdict(list), {}, defaultdict(list), ""
    for path in spec.split(","):
        log = read_eval_log(path)
        label = label or run_label(log) or path.split("/")[-1][:24]
        for s in log.samples or []:
            if s.error or "unscorable" in s.metadata or not s.scores:
                continue
            verdicts[s.id].append(s.scores["restore"].answer)
            primary[s.id].append(s.scores["restore"].value["primary"])
            items[s.id] = s.metadata["item"]
    return verdicts, primary, items, label


def main(argv):
    if len(argv) < 3 or argv[1] in ("-h", "--help"):
        print(__doc__)
        return 2
    names = argv[1:]
    runs = [load(n) for n in names]
    ids = sorted(set.intersection(*[set(r[0]) for r in runs]))
    items = runs[0][2]
    print(f"items in common: {len(ids)}\n")

    groups = sorted({f"{items[i]['family']}/{items[i]['mode']}" for i in ids})
    width = 26
    print(f"{'family/mode':16s}" + "".join(f"{r[3][:24]:>{width}s}" for r in runs))
    print(" " * 16 + "".join(f"{'full/partial/wrong  prim':>{width}s}" for _ in names))

    def row(label, selected):
        line = f"{label:16s}"
        for verdicts, primary, _, _ in runs:
            vs = [v for i in selected for v in verdicts[i]]
            ps = [p for i in selected for p in primary[i]]
            c = Counter(vs)
            line += f"{c['full']:>{width - 14}d}/{c['partial']}/{c['wrong']}  {mean(ps):+.2f}"
        print(line)

    for g in groups:
        row(g, [i for i in ids if f"{items[i]['family']}/{items[i]['mode']}" == g])
    row("ALL", ids)

    # Agreement is per item on the first epoch of each run, which is what two
    # single runs of the same prompt would compare.
    a, b = runs[0][0], runs[1][0]
    same = sum(a[i][0] == b[i][0] for i in ids)
    print(f"\nverdict agreement, first epoch: {same}/{len(ids)} = {100 * same // len(ids)}%")

    # Changed when the share of each tier differs, so a two-epoch run and a
    # three-epoch run that were full every time read as the same.
    def shares(vs):
        return {t: round(vs.count(t) / len(vs), 2) for t in ("full", "partial", "wrong")}

    changed = [(i, a[i], b[i]) for i in ids if shares(a[i]) != shares(b[i])]
    if changed:
        print(f"\nitems whose verdicts differ ({len(changed)}):")
        for i, va, vb in changed:
            print(f"  {i:60s} {'/'.join(va)} -> {'/'.join(vb)}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
