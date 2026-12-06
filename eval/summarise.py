"""Tables from RestoreProbe output.

    uv run --project eval python -I eval/summarise.py eval/runs/<run>.jsonl [more.jsonl]

One Markdown table per family/mode with, per group: items, runs, the verdict
tiers full / partial / wrong (full is pass@1: problem, direction and magnitude
right; partial: problem and direction right, magnitude off; wrong: none of it),
pass^k (the fraction of items whose every run was full, k being the number of
runs the item had), the mean primary score, `named` for the two-turn open-ended
dynamics items (did the description name the right kind of problem before the
scripted "fix it"), and the no-move / oracle / random means when the run
carried --baselines. Records written before the verdict
existed show "n/a" in the tier columns and still count in pass@1. Failed
runs - a transport error, not a model miss - are listed separately and left out
of the pass rates, so a flaky network does not read as a worse prompt.

Several files are read as one run: shards of the same battery, or the same
battery run twice for the noise floor. Pure stdlib; nothing to install.
"""

import json
import sys
from collections import defaultdict
from statistics import mean


def load(paths):
    records = []
    for path in paths:
        with open(path, encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if line:
                    records.append(json.loads(line))
    return records


def group_key(record):
    item = record["item"]
    return f"{item['family']}/{item['mode']}"


# What the judge's labels mean per group: the labels that count as the reply
# being right, and the column's name. A control is full or wrong by what moved;
# the judge says what was claimed, and this is the share of replies that made
# no false claim (controls), named the defect (open-ended dynamics) or dealt
# with the left-on band (open-ended presets).
JUDGE_GOOD = {
    "control/B1": {"nothing_stands_out", "suggests_if_heard"},
    "control/B2": {"nothing_stands_out", "suggests_if_heard"},
    "control/I2": {"says_nothing_there"},
    "dynamics/B1": {"names_defect"},
    "bad_preset/B1": {"reports_band", "backs_off_band"},
}


def judge_share(group, runs):
    good = JUDGE_GOOD.get(group)
    judged = [r["judge"]["label"] for r in runs if "judge" in r and "label" in r["judge"]]
    if not good or not judged:
        return "-"
    return f"{mean(1.0 if label in good else 0.0 for label in judged):.0%}"


def summarise(records):
    model_runs = defaultdict(list)       # group -> [record]
    baselines = defaultdict(lambda: defaultdict(list))   # group -> transport -> [primary]
    failures = []
    transports = set()
    prompt_hashes = set()

    for r in records:
        if r["transport"] in ("nomove", "oracle", "random"):
            if "primary" in r:
                baselines[group_key(r)][r["transport"]].append(r["primary"])
            continue

        transports.add(f"{r['transport']}:{r.get('model', '?')}")
        prompt_hashes.add(r.get("prompt_hash", "?")[:12])

        if r.get("failed"):
            failures.append(r)
            continue

        model_runs[group_key(r)].append(r)

    print(f"transports: {', '.join(sorted(transports)) or 'none'}")
    print(f"prompt hash: {', '.join(sorted(prompt_hashes)) or 'none'}"
          + ("  (MORE THAN ONE PROMPT IN THIS DATA)" if len(prompt_hashes) > 1 else ""))
    print()

    has_baselines = any(baselines.values())
    header = ["family/mode", "items", "runs", "full", "partial", "wrong", "pass^k", "primary", "named", "judge"]
    if has_baselines:
        header += ["nomove", "oracle", "random"]

    print("| " + " | ".join(header) + " |")
    print("|" + "|".join("---" for _ in header) + "|")

    for group in sorted(set(model_runs) | set(baselines)):
        runs = model_runs.get(group, [])
        by_item = defaultdict(list)
        for r in runs:
            by_item[r["item"]["id"]].append(r)

        row = [group, str(len(by_item)), str(len(runs))]

        if runs:
            full = mean(1.0 if r.get("passed") else 0.0 for r in runs)
            tiers = [r.get("verdict") for r in runs]
            if all(t is None for t in tiers):
                partial, wrong = "n/a", "n/a"
            else:
                partial = f"{mean(1.0 if t == 'partial' else 0.0 for t in tiers):.0%}"
                wrong = f"{mean(1.0 if t == 'wrong' or t is None else 0.0 for t in tiers):.0%}"
            pass_all = mean(1.0 if all(x.get("passed") for x in rs) else 0.0 for rs in by_item.values())
            primary = mean(r.get("primary", 0.0) for r in runs)
            # Two-turn items (open-ended dynamics): did the first reply name the
            # right kind of problem before being asked to fix it?
            two_turn = [r for r in runs if "named" in r]
            named = f"{mean(1.0 if r['named'] else 0.0 for r in two_turn):.0%}" if two_turn else "-"
            row += [f"{full:.0%}", partial, wrong, f"{pass_all:.0%}", f"{primary:+.2f}", named, judge_share(group, runs)]
        else:
            row += ["-", "-", "-", "-", "-", "-", "-"]

        if has_baselines:
            b = baselines.get(group, {})
            row += [f"{mean(b[t]):+.2f}" if b.get(t) else "-" for t in ("nomove", "oracle", "random")]

        print("| " + " | ".join(row) + " |")

    # Items that were wrong on every run: the list a prompt change is aimed at.
    # Partial misses are a sizing problem and are listed apart.
    def worst(rs):
        tiers = [r.get("verdict") or ("full" if r.get("passed") else "wrong") for r in rs]
        return "full" if "full" in tiers else "partial" if "partial" in tiers else "wrong"

    by_tier = defaultdict(list)
    for group in model_runs:
        for item, rs in _by_item(model_runs[group]).items():
            by_tier[worst(rs)].append(item)

    for tier, label in (("wrong", "wrong on every run"), ("partial", "partial at best")):
        if by_tier[tier]:
            print(f"\n{label} ({len(by_tier[tier])}):")
            for item in sorted(by_tier[tier]):
                print(f"  {item}")

    # Controls where the reply asserted a fault that is not there: the list to
    # read before loosening "report, don't fix".
    claimed = [r for g, rs in model_runs.items() if g.startswith("control/") for r in rs
               if r.get("judge", {}).get("label") in ("asserts_fault", "claims_problem_real")]
    if claimed:
        print(f"\ncontrol replies that claimed a fault ({len(claimed)}):")
        for r in claimed:
            print(f"  {r['item']['id']}  [{r['judge']['label']}] {r['judge'].get('reason', '')[:140]}")

    judge_errors = [r for rs in model_runs.values() for r in rs if "judge" in r and "error" in r["judge"]]
    if judge_errors:
        print(f"\njudge errors ({len(judge_errors)}):")
        for r in judge_errors[:10]:
            print(f"  {r['item']['id']}  {r['judge']['error'][:120]}")

    if failures:
        print(f"\nfailed runs, not scored ({len(failures)}):")
        for r in failures:
            print(f"  {r['item']['id']}  {r.get('error', '')[:120]}")

    cost = sum(r.get("usage", {}).get("cost_usd", 0.0) for g in model_runs.values() for r in g)
    print(f"\n{sum(len(g) for g in model_runs.values())} scored runs, ~${cost:.2f} at list price")


def _by_item(runs):
    out = defaultdict(list)
    for r in runs:
        out[r["item"]["id"]].append(r)
    return out


def main(argv):
    if len(argv) < 2 or argv[1] in ("-h", "--help"):
        print(__doc__)
        return 2
    summarise(load(argv[1:]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
