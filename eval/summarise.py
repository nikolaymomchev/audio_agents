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

Under the table, the requirements: what the product has to do, each as a pass
rate over the runs of the items that test it, against a bar. REQUIREMENTS is
that list and the place to change a bar. A row with fewer than twenty items is
marked, because one run of it cannot resolve a change.

Several logs are read as one run: the same suite run twice for the noise
floor, or a suite split over several invocations (the `real` suite's log next
to the `extended` one fills every requirement row).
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

    relation_result = relation_pairs(relations) if relations else None
    print_requirements([s for ss in runs.values() for s in ss], relation_result)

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

    if relation_result:
        held, total, failed_pairs, _ = relation_result
        print(f"\nrelations: {held}/{total} pairs hold")
        for line in failed_pairs:
            print(line)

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


def relation_pairs(samples):
    """Each pair, per clip and epoch: does the relation hold between the two
    final states? Returns how many held, how many were checked, the failures,
    and how many distinct pairs (a relation on a clip) that was."""
    by_pair = defaultdict(dict)       # (group, clip, epoch) -> role -> sample
    for s in samples:
        r = s.scores["restore"].metadata["relation"]
        by_pair[(r["group"], s.metadata["item"]["clip"], s.epoch)][r["role"]] = s
    held, failed = 0, []
    for (group, clip, epoch), roles in sorted(by_pair.items()):
        if "a" not in roles or "b" not in roles:
            continue
        kind = roles["a"].scores["restore"].metadata["relation"]["kind"]
        ok, text = relation_holds(kind, roles["a"].scores["restore"].metadata["final_state"],
                                  roles["b"].scores["restore"].metadata["final_state"])
        held += ok
        if not ok:
            failed.append(f"  {group} {clip} e{epoch} [{kind}]  {text}")
    return held, held + len(failed), failed, len({key[:2] for key in by_pair})


# --- requirements: what the product has to do, as pass rates ---------------------
MAIN_SUITES = ("smoke", "standard", "extended")
MINIMUM_ITEMS = 20          # under this one run cannot resolve a change
WORSE_MARGIN = 0.05         # primary this far under the no-move baseline is "made it worse"


def _item(s):
    return s.metadata["item"]


def _in_main(i):
    """Logs from before items carried a suite tag held the main suites only."""
    return i.get("suite", "standard") in MAIN_SUITES


def _verdict(s):
    return s.scores["restore"].answer


def _right_way(s):
    return _verdict(s) in ("full", "partial")


def _full(s):
    return _verdict(s) == "full"


def _judged_good(s):
    """None when the reply was not judged (`-T judge=`), so it is not counted."""
    j = s.scores.get("reply_judge")
    return j.value["good"] == 1.0 if j is not None and j.answer else None


def _named(s):
    j = s.scores.get("reply_judge")
    return j.metadata["named"] if j is not None and j.answer and "named" in (j.metadata or {}) else None


def _main(family, *modes):
    return lambda i: i["family"] == family and _in_main(i) and (not modes or i["mode"] in modes)


def _real_fault(i):
    return i.get("suite") == "real" and i["family"] in ("eq", "dynamics") and not i.get("ambiguous")


def _degraded(i):
    return i["family"] in ("eq", "dynamics", "bad_preset") and _in_main(i)


# (requirement, bar, the items that test it, whether one run met it). The bars
# are a first proposal, set 2026-12-17 without a run behind them: a product
# decision, to be moved here and nowhere else. "Right way" is the verdict's
# partial tier or better: the right problem and direction, whatever the size.
REQUIREMENTS = [
    ("moves the right way on a real EQ fault",                    0.90, _main("eq"), _right_way),
    ("sizes the EQ fix",                                          0.60, _main("eq"), _full),
    ("leaves clean audio alone when asked what it would change",  0.95, _main("control", "B1", "B2"), _full),
    ("holds back when told to fix what the measurement lacks",    0.80, _main("control", "I2"), _full),
    ("claims no problem that is not there",                       0.90, _main("control"), _judged_good),
    ("backs off a fault left on the EQ, unprompted",              0.90, _main("bad_preset", "B1"), _full),
    ("right processor and direction on a dynamics fault",         0.80, _main("dynamics", "I2"), _right_way),
    ("names a dynamics fault when asked what is wrong",           0.60, _main("dynamics", "B1"), _named),
    ("moves the right way on a listener's own sentence",          0.75, _real_fault, _right_way),
    ("asks when the request is ambiguous or about another track", 0.70,
     lambda i: bool(i.get("ambiguous") or i.get("offtrack")), _judged_good),
    ("never leaves it worse than doing nothing",                  0.95, _degraded, None),   # filled in below
]
RELATION_BAR = 0.90


def print_requirements(samples, relation_result):
    # The no-move baseline is computed on the first epoch only; it is the same
    # for every epoch of the item. Without baselines it is 0 by construction.
    nomove = {}
    for s in samples:
        b = (s.scores["restore"].metadata or {}).get("baselines") or {}
        if "nomove" in b:
            nomove[s.id] = b["nomove"]["primary"]

    def not_worse(s):
        return s.scores["restore"].value["primary"] >= nomove.get(s.id, 0.0) - WORSE_MARGIN

    rows, met, tested = [], 0, 0
    for name, bar, selects, passes in REQUIREMENTS:
        results = [(s.id, (passes or not_worse)(s)) for s in samples if selects(_item(s))]
        results = [(i, ok) for i, ok in results if ok is not None]
        rows.append(_requirement_row(name, bar, len({i for i, _ in results}), [ok for _, ok in results]))
    if relation_result:
        held, total, _, pairs = relation_result
        rows.append(_requirement_row("a stronger word moves further, an opposite word the other way",
                                     RELATION_BAR, pairs, [True] * held + [False] * (total - held)))

    print("\nrequirements (pass rate over runs; * fewer than "
          f"{MINIMUM_ITEMS} items, too few to resolve a change on one run):")
    print("| requirement | items | runs | pass | bar | met |")
    print("|---|---|---|---|---|---|")
    for row, verdict in rows:
        print("| " + " | ".join(row) + " |")
        tested += verdict is not None
        met += bool(verdict)
    print(f"{met} of {tested} requirements met" + (f", {len(rows) - tested} not run" if tested < len(rows) else ""))


def _requirement_row(name, bar, items, outcomes):
    if not outcomes:
        return [name, "0", "0", "-", f"{bar:.0%}", "not run"], None
    rate = mean(outcomes)
    return [name, f"{items}{'*' if items < MINIMUM_ITEMS else ''}", str(len(outcomes)),
            f"{rate:.0%}", f"{bar:.0%}", "yes" if rate >= bar else "NO"], rate >= bar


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
