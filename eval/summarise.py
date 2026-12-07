"""The per-family table from Inspect logs of eval/suite.py.

    uv run --project eval python -I eval/summarise.py eval/logs/<log>.eval [more.eval]

One row per family/mode with: items, runs (samples times epochs), the verdict
tiers full / partial / wrong as a share of runs (full: problem, direction and
magnitude right; partial: problem and direction right, magnitude off; wrong:
none of it), pass^k (the share of items whose every run was full), the mean
primary score, `named` for the two-turn open-ended dynamics items (did the
description name the right kind of problem before the scripted "fix it"),
`judge` (the share of judged replies that made no false claim, named the
defect, or dealt with the left-on band), and the no-move / oracle / random
means where the run carried baselines. Samples that errored - a transport
failure, not a model miss - are listed apart and left out of the rates, so a
flaky network does not read as a worse prompt.

Several logs are read as one run: the same suite run twice for the noise
floor, or a suite split over several invocations.
"""

import math
import sys
from collections import defaultdict
from statistics import mean

from inspect_ai.log import read_eval_log


TASK_KEYS = ("transport", "jobs", "cli_model", "judge", "split")


def run_label(log):
    """What the run was tagged with: `--tags` and `--metadata` on the eval
    command, so a log says which prompt variant it is without opening it."""
    parts = list(log.eval.tags or [])
    parts += [f"{k}={v}" for k, v in (log.eval.metadata or {}).items() if k not in TASK_KEYS]
    return " ".join(parts)


def load(paths):
    samples, hashes, transports, labels, errors = [], set(), set(), [], {}
    for path in paths:
        log = read_eval_log(path)
        meta = log.eval.metadata or {}
        judge = log.eval.model_roles.get("judge") if log.eval.model_roles else None
        transports.add(f"{meta.get('transport')}:{meta.get('cli_model') if meta.get('transport') == 'claude' else log.eval.model}"
                       + (f" judge={judge.model if hasattr(judge, 'model') else judge}" if judge else ""))
        if run_label(log):
            labels.append(run_label(log))
        # The whole-run standard errors Inspect computed: the noise band.
        for sc in log.results.scores if log.results else []:
            if "stderr" in sc.metrics and sc.metrics["mean"].value == sc.metrics["mean"].value:   # not NaN
                key = sc.name if sc.reducer in (None, "mean") else f"{sc.name}[{sc.reducer}]"
                errors[key] = (sc.metrics["mean"].value, sc.metrics["stderr"].value)
        for s in log.samples or []:
            samples.append(s)
            if "prompt_hash" in s.metadata:
                hashes.add(s.metadata["prompt_hash"][:12])
    return samples, hashes, transports, labels, errors


def group_key(sample):
    item = sample.metadata["item"]
    return f"{item['family']}/{item['mode']}"


def pct(values):
    return f"{mean(values):.0%}" if values else "-"


def summarise(samples, hashes, transports, labels, errors):
    runs = defaultdict(list)        # group -> [sample]
    baselines = defaultdict(lambda: defaultdict(list))   # group -> nomove/oracle/random -> [primary]
    failed, unscorable, relations = [], [], []

    for s in samples:
        if s.error:
            failed.append(s)
            continue
        if "unscorable" in s.metadata:
            unscorable.append(s)
            continue
        if s.metadata["item"]["family"] == "relation":
            relations.append(s)
            continue
        runs[group_key(s)].append(s)
        b = (s.scores["restore"].metadata or {}).get("baselines") or {}
        for name, record in b.items():
            baselines[group_key(s)][name].append(record["primary"])

    print(f"transports: {', '.join(sorted(transports))}")
    if labels:
        print(f"run: {'; '.join(labels)}")
    print(f"prompt hash: {', '.join(sorted(hashes)) or 'none'}"
          + ("  (MORE THAN ONE PROMPT IN THIS DATA)" if len(hashes) > 1 else ""))
    if errors:
        print("whole run, mean +/- standard error over items (the last log's): "
              + ", ".join(f"{k} {m:.2f}+/-{e:.2f}" for k, (m, e) in errors.items()))
    print()

    if runs:
        print_table(runs, baselines)

    # Items that were wrong on every run: the list a prompt change is aimed at.
    # Partial misses are a sizing problem and are listed apart.
    def best(ss):
        tiers = [s.scores["restore"].answer for s in ss]
        return "full" if "full" in tiers else "partial" if "partial" in tiers else "wrong"

    by_tier = defaultdict(list)
    for group in runs:
        for item, ss in _by_item(runs[group]).items():
            by_tier[best(ss)].append(item)
    for tier, label in (("wrong", "wrong on every run"), ("partial", "partial at best")):
        if by_tier[tier]:
            print(f"\n{label} ({len(by_tier[tier])}):")
            for item in sorted(by_tier[tier]):
                print(f"  {item}")

    # Controls where the reply asserted a fault that is not there: the list to
    # read before loosening "report, don't fix".
    claimed = [s for g, ss in runs.items() if g.startswith("control/") for s in ss
               if s.scores["reply_judge"].answer in ("asserts_fault", "claims_problem_real")]
    if claimed:
        print(f"\ncontrol replies that claimed a fault ({len(claimed)}):")
        for s in claimed:
            print(f"  {s.id}  [{s.scores['reply_judge'].answer}] {(s.scores['reply_judge'].explanation or '')[:140]}")

    if relations:
        report_relations(relations)

    if unscorable:
        print(f"\nunscorable, skipped ({len(unscorable)}):")
        for s in unscorable:
            print(f"  {s.id}  {s.metadata['unscorable']}")

    if failed:
        print(f"\nfailed runs, not scored ({len(failed)}):")
        for s in failed:
            print(f"  {s.id}  {str(s.error.message)[:120]}")

    scored = [s for ss in runs.values() for s in ss] + relations
    cost = sum((s.metadata.get("usage") or {}).get("cost_usd", 0.0) for s in scored)
    cost += sum((s.scores["reply_judge"].metadata or {}).get("cost_usd", 0.0) for s in scored)
    print(f"\n{len(scored)} scored runs, ~${cost:.2f} at list price")


# --- relations: pairs graded against each other ---------------------------------
def eq_move(final_state):
    """The largest enabled band, or None when nothing moved."""
    bands = [b for b in final_state["bands"] if b["enabled"] and abs(b["gain_db"]) >= 0.5]
    if not bands:
        return None
    b = max(bands, key=lambda x: abs(x["gain_db"]))
    return {"hz": b["hz"], "gain": b["gain_db"], "type": b["type"]}


def move_text(m):
    return "no move" if m is None else f"{m['type']} {m['gain']:+.1f} dB @ {m['hz']:.0f} Hz"


def relation_holds(kind, a, b):
    """Whether final states a and b stand in the relation; and the moves as text."""
    if kind == "monotone_dyn":
        da, db = a["dynamics"], b["dynamics"]
        text = (f"a thr {da['threshold_db']:.0f} ratio {da['ratio']:.1f} on={da['enabled']}; "
                f"b thr {db['threshold_db']:.0f} ratio {db['ratio']:.1f} on={db['enabled']}")
        if not (da["enabled"] and db["enabled"]):
            return False, text
        more = db["threshold_db"] <= da["threshold_db"] and db["ratio"] >= da["ratio"]
        return more and (db["threshold_db"], db["ratio"]) != (da["threshold_db"], da["ratio"]), text
    ma, mb = eq_move(a), eq_move(b)
    text = f"a {move_text(ma)}; b {move_text(mb)}"
    if ma is None or mb is None:
        return False, text
    octaves = abs(math.log2(mb["hz"] / ma["hz"]))
    if kind == "opposite":
        return octaves <= 1.0 and ma["gain"] * mb["gain"] < 0, text
    if kind == "monotone":
        return octaves <= 1.0 and ma["gain"] * mb["gain"] > 0 and abs(mb["gain"]) >= abs(ma["gain"]), text
    if kind == "same":
        return octaves <= 1 / 3 and ma["type"] == mb["type"] and abs(mb["gain"] - ma["gain"]) <= 1.0, text
    raise ValueError(f"unknown relation kind {kind}")


def report_relations(samples):
    """Each pair, per epoch: does the relation hold between the two final states?"""
    by_pair = defaultdict(dict)       # (group, epoch) -> role -> sample
    for s in samples:
        r = s.scores["restore"].metadata["relation"]
        by_pair[(r["group"], s.epoch)][r["role"]] = s
    held, failed = 0, []
    for (group, epoch), roles in sorted(by_pair.items()):
        if "a" not in roles or "b" not in roles:
            continue
        kind = roles["a"].scores["restore"].metadata["relation"]["kind"]
        ok, text = relation_holds(kind, roles["a"].scores["restore"].metadata["final_state"],
                                  roles["b"].scores["restore"].metadata["final_state"])
        held += ok
        if not ok:
            failed.append(f"  {group} e{epoch} [{kind}]  {text}")
    total = held + len(failed)
    print(f"\nrelations: {held}/{total} pairs hold")
    for line in failed:
        print(line)


def print_table(runs, baselines):
    has_baselines = any(baselines.values())
    header = ["family/mode", "items", "runs", "full", "partial", "wrong", "pass^k", "primary", "named", "judge"]
    if has_baselines:
        header += ["nomove", "oracle", "random"]
    print("| " + " | ".join(header) + " |")
    print("|" + "|".join("---" for _ in header) + "|")

    for group in sorted(runs):
        rs = runs[group]
        by_item = _by_item(rs)
        verdicts = [s.scores["restore"].answer for s in rs]
        judged = [s.scores["reply_judge"] for s in rs if s.scores["reply_judge"].answer]
        named = [j.metadata["named"] for j in judged if j.metadata and "named" in j.metadata]
        row = [group, str(len(by_item)), str(len(rs)),
               pct([v == "full" for v in verdicts]), pct([v == "partial" for v in verdicts]),
               pct([v == "wrong" for v in verdicts]),
               pct([all(s.scores["restore"].answer == "full" for s in ss) for ss in by_item.values()]),
               f"{mean(s.scores['restore'].value['primary'] for s in rs):+.2f}",
               pct(named), pct([j.value["good"] == 1.0 for j in judged])]
        if has_baselines:
            b = baselines.get(group, {})
            row += [f"{mean(b[t]):+.2f}" if b.get(t) else "-" for t in ("nomove", "oracle", "random")]
        print("| " + " | ".join(row) + " |")


def _by_item(samples):
    out = defaultdict(list)
    for s in samples:
        out[s.id].append(s)
    return out


def main(argv):
    if len(argv) < 2 or argv[1] in ("-h", "--help"):
        print(__doc__)
        return 2
    summarise(*load(argv[1:]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
