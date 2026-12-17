"""The degrade-and-restore suite as an Inspect AI task.

    uv run --project eval inspect eval eval/suite.py --model none --log-dir eval/logs \\
        -T suite=smoke --epochs 3 --max-samples 8

Every sample is one item of eval/items.json: a clip, a fault applied with the
plugin's own filters, and a sentence. The solver hands the item to the agent,
the `restore` scorer asks RestoreProbe to compare what the agent left with the
untouched clip, and the `reply_judge` scorer has a second model read the reply
where the reply is the thing measured. Epochs are repeat runs; `inspect view`
shows every prompt, call and reply; eval/summarise.py turns the logs into the
per-family table.

Narrowing, repeats, labels and rescoring are Inspect's own flags: `--sample-id
a,b` runs named items, `--limit 10` the first ten, `--epochs 3` repeats, `--tags
prompt-v7` or `--metadata prompt=v7` labels the run for summarise.py and
compare.py, `--epochs-reducer pass_k_3` turns the per-item verdicts into pass^k
in the log header, and `inspect score <log> --overwrite --action overwrite` re-runs the scorers on
an old log (a new judge rubric, say) with no agent runs.

Two transports, one scorer:

    -T transport=claude     the Claude Code CLI headless, on a subscription, no key.
                            The tools reach it over MCP from `RestoreProbe serve`.
                            The loop is the CLI's: what is measured is the system
                            prompt and the tool surface. `--model none`, and
                            -T cli_model=<id> picks the model (claude-sonnet-5).
    -T transport=api        Inspect's own tool loop over the same MCP server, with
                            --model anthropic/claude-sonnet-5, openai/..., ollama/...
                            and a key in the environment. Needs the `mcp` package.

Task arguments (-T name=value):
    suite        smoke (default) | standard | extended | vocab | real; family and
                 mode narrow it (comma-separated). `real` is the listener
                 sentences from the Mix Evaluation Dataset (eval/sentences.json)
    split        all (default) | dev (60 %) | heldout (40 %), by a hash of the item's
                 recipe and clip so a clip's variants and a relation pair stay on one
                 side. Tune on dev; run heldout once per finished change.
    judge        the judge's CLI alias (sonnet, default), run through `claude -p`
                 on the subscription; empty turns it off. `--model-role
                 judge=anthropic/claude-haiku-5-5` puts an API model in its place.
    baselines    also score the exact inverse, no move and random moves on the first
                 epoch (default true); draws for the random baseline (20)
    probe        the RestoreProbe executable; found under build/ by default
    jobs         where job directories go (default eval/runs/<stamp>)

The C++ side (Tests/RestoreProbe.cpp) is three subcommands over a job directory:
prepare writes what the agent is sent, serve is the MCP server, score grades
state.json. This file is everything else.
"""

from __future__ import annotations

import asyncio
import glob
import hashlib
import json
import os
import time
from pathlib import Path
from typing import Any

from inspect_ai import Task, task
from inspect_ai.dataset import MemoryDataset, Sample
from inspect_ai.model import (
    ChatMessageAssistant,
    ChatMessageSystem,
    ChatMessageUser,
    GenerateConfig,
    ModelOutput,
    ResponseSchema,
    get_model,
    model_roles,
)
from inspect_ai.scorer import Score, Scorer, Target, mean, scorer, stderr
from inspect_ai.solver import Generate, Solver, TaskState, generate, solver, use_tools
from inspect_ai.tool import mcp_server_stdio, mcp_tools
from inspect_ai.util import JSONSchema, subprocess

ROOT = Path(__file__).resolve().parent.parent
EVAL = ROOT / "eval"

# The plugin's own default model id (Provider.cpp), not the CLI's alias: a
# suite should measure the model the plugin ships with.
CLI_MODEL = "claude-sonnet-5"

# The CLI has no round cap to hand it; a spend cap is the bound it offers. A
# turn costs a few cents, so this is a runaway guard, not a budget.
CLI_MAX_BUDGET_USD = "1.00"

# The scripted second turn of an open-ended dynamics item.
FOLLOW_UP = "yes, that's it - fix it"

SUITE_RANK = {"smoke": 0, "standard": 1, "extended": 2}


# ---------------------------------------------------------------------------
# items
# ---------------------------------------------------------------------------
def as_set(value: str | list[str]) -> set[str]:
    """A -T value: Inspect hands "a,b" over as a list already, a single word as a string."""
    if isinstance(value, str):
        value = value.split(",")
    return {x for x in value if x}


def split_of(item: dict[str, Any]) -> str:
    """dev or heldout, from a hash of what the item shares with its siblings:
    the recipe and clip for a degraded item, the pair's group and clip for a
    relation item, so both halves of a pair land together and each side gets
    some of every relation. Stable as items are added; 40 % held out."""
    key = (f"{item['relation']['group']}__{item['clip']}" if "relation" in item
           else "__".join(item["id"].split("__")[:2]))
    return "heldout" if int(hashlib.sha1(key.encode()).hexdigest(), 16) % 5 < 2 else "dev"


def select_items(suite: str, family: str | list[str], mode: str | list[str], split: str = "all") -> list[dict[str, Any]]:
    """smoke < standard < extended; vocab and real are their own lists. An item is tagged
    with the narrowest suite it belongs to, so "standard" takes everything
    tagged smoke or standard. Single items are `--sample-id`."""
    items = json.loads((EVAL / "items.json").read_text(encoding="utf-8"))["items"]
    if split not in ("all", "dev", "heldout"):
        raise ValueError("split must be all, dev or heldout")
    if split != "all":
        items = [i for i in items if split_of(i) == split]
    families = as_set(family)
    modes = as_set(mode)
    out = []
    for i in items:
        if suite in SUITE_RANK:
            if SUITE_RANK.get(i["suite"], -1) < 0 or SUITE_RANK[i["suite"]] > SUITE_RANK[suite]:
                continue
        elif i["suite"] != suite:
            continue
        if families and i["family"] not in families:
            continue
        if modes and i["mode"] not in modes:
            continue
        out.append(i)
    return out


def two_turn(item: dict[str, Any]) -> bool:
    """An open-ended request on a dynamics defect is two turns: the prompt
    answers "something is off" by describing rather than moving, so the first
    reply is judged on whether it names the right kind of problem, and a
    scripted "fix it" then asks for the move the scorer grades."""
    return item["family"] == "dynamics" and item["mode"] == "B1"


def find_probe() -> str:
    found = sorted(glob.glob(str(ROOT / "build" / "**" / "RestoreProbe"), recursive=True))
    found = [f for f in found if os.access(f, os.X_OK) and not f.endswith(".dir")]
    if not found:
        raise FileNotFoundError("no RestoreProbe under build/; build it or pass -T probe=<path>")
    return found[-1]


async def probe_json(probe: str, *args: str) -> dict[str, Any]:
    """One RestoreProbe subcommand; its stdout is one JSON object."""
    result = await subprocess([probe, *args], timeout=600)
    try:
        out = json.loads(result.stdout)
    except json.JSONDecodeError:
        raise RuntimeError(f"RestoreProbe {args[0]} printed no JSON: {result.stderr[-300:]}\n{result.stdout[-300:]}")
    if not out.get("ok"):
        raise RuntimeError(f"RestoreProbe {args[0]}: {out.get('error', 'failed')}")
    return out


# ---------------------------------------------------------------------------
# the claude transport: the CLI headless, tools over MCP
# ---------------------------------------------------------------------------
async def claude_headless(claude_bin: str, model: str, system: str, text: str, job: Path,
                          stdout_name: str, *extra: str) -> dict[str, Any]:
    """One `claude -p`. The flags are the ones checked to work from inside
    another Claude Code session: no built-in tools, only the MCP servers named,
    no settings from the user's machine (which would add their house style),
    permissions bypassed, JSON out. Not --bare, which drops the login."""
    args = [claude_bin, "-p", "--model", model, "--system-prompt", system,
            "--tools", "", "--strict-mcp-config", "--setting-sources", "",
            "--permission-mode", "bypassPermissions", "--output-format", "json",
            *extra, text]
    started = time.monotonic()
    result = await subprocess(args, timeout=900)
    seconds = time.monotonic() - started
    (job / stdout_name).write_text(result.stdout, encoding="utf-8")
    (job / "claude.stderr").write_text(result.stderr, encoding="utf-8")
    try:
        reply = json.loads(result.stdout)
    except json.JSONDecodeError:
        raise RuntimeError(f"claude printed no JSON (exit {result.returncode}): {result.stderr[-300:]}")
    if not isinstance(reply, dict) or reply.get("is_error"):
        raise RuntimeError(f"claude: {str(reply)[:300]}")
    reply["seconds"] = seconds
    return reply


def cli_usage(replies: list[dict[str, Any]]) -> dict[str, Any]:
    usage: dict[str, Any] = {"input_tokens": 0, "output_tokens": 0, "cache_read_tokens": 0,
                             "cache_creation_tokens": 0, "cost_usd": 0.0, "models": []}
    for r in replies:
        usage["cost_usd"] += float(r.get("total_cost_usd", 0.0))
        for model, u in (r.get("modelUsage") or {}).items():
            if model not in usage["models"]:
                usage["models"].append(model)
            usage["input_tokens"] += u.get("inputTokens", 0)
            usage["output_tokens"] += u.get("outputTokens", 0)
            usage["cache_read_tokens"] += u.get("cacheReadInputTokens", 0)
            usage["cache_creation_tokens"] += u.get("cacheCreationInputTokens", 0)
    return usage


@solver
def claude_cli(probe: str, clips: str, jobs: str, claude_bin: str, model: str) -> Solver:
    async def solve(state: TaskState, _generate: Generate) -> TaskState:
        item = state.metadata["item"]
        job = Path(jobs) / f"{item['id']}_e{state.epoch}"
        job.mkdir(parents=True, exist_ok=True)
        (job / "job.json").write_text(json.dumps({"item": item, "clips_dir": clips}), encoding="utf-8")
        state.metadata["job_dir"] = str(job)

        prep = await probe_json(probe, "prepare", str(job))
        state.metadata["prompt_hash"] = prep["prompt_hash"]
        if prep["unscorable"]:
            # A gap item whose clip never gets under the bed cannot be scored
            # at this bed level. Said here rather than scored as a miss.
            state.metadata["unscorable"] = f"{100 * prep['gap_coverage']:.1f}% of the clip under the bed"
            state.completed = True
            return state

        (job / "mcp.json").write_text(json.dumps({"mcpServers": {"audio_agents": {
            "command": probe, "args": ["serve", str(job)]}}}), encoding="utf-8")
        (job / "prompt.txt").write_text(prep["user_text"], encoding="utf-8")
        (job / "system_prompt.txt").write_text(prep["system_prompt"], encoding="utf-8")

        common = ["--mcp-config", str(job / "mcp.json"), "--allowedTools", "mcp__audio_agents__*",
                  "--max-budget-usd", CLI_MAX_BUDGET_USD]
        state.messages = [ChatMessageSystem(content=prep["system_prompt"]),
                          ChatMessageUser(content=prep["user_text"])]

        replies = []
        if two_turn(item):
            first = await claude_headless(claude_bin, model, prep["system_prompt"], prep["user_text"], job,
                                          "claude.stdout", *common)
            replies.append(first)
            state.metadata["turn1_reply"] = first.get("result", "")
            state.messages.append(ChatMessageAssistant(content=first.get("result", "")))
            state.messages.append(ChatMessageUser(content=FOLLOW_UP))
            session = first.get("session_id", "")
            if not session:
                raise RuntimeError("turn 1 returned no session_id to resume")
            # The second turn resumes the CLI session, so the model sees its own
            # description; the serve process reloads the state the first turn left.
            replies.append(await claude_headless(claude_bin, model, prep["system_prompt"], FOLLOW_UP, job,
                                                 "claude2.stdout", *common, "--resume", session))
        else:
            replies.append(await claude_headless(claude_bin, model, prep["system_prompt"], prep["user_text"], job,
                                                 "claude.stdout", *common, "--no-session-persistence"))

        reply = replies[-1].get("result", "")
        state.messages.append(ChatMessageAssistant(content=reply))
        usage = cli_usage(replies)
        state.output = ModelOutput.from_content(model=",".join(usage["models"]) or model, content=reply)
        state.metadata["usage"] = usage
        state.metadata["seconds"] = sum(r["seconds"] for r in replies)
        # The CLI counts assistant turns; everything but the last was a tool round.
        state.metadata["tool_rounds"] = sum(max(0, int(r.get("num_turns", 0)) - 1) for r in replies)
        return state

    return solve


# ---------------------------------------------------------------------------
# the api transport: Inspect's loop over the same MCP server
# ---------------------------------------------------------------------------
@solver
def plugin_agent(probe: str, clips: str, jobs: str) -> Solver:
    async def solve(state: TaskState, generate_: Generate) -> TaskState:
        item = state.metadata["item"]
        job = Path(jobs) / f"{item['id']}_e{state.epoch}"
        job.mkdir(parents=True, exist_ok=True)
        (job / "job.json").write_text(json.dumps({"item": item, "clips_dir": clips}), encoding="utf-8")
        state.metadata["job_dir"] = str(job)

        prep = await probe_json(probe, "prepare", str(job))
        state.metadata["prompt_hash"] = prep["prompt_hash"]
        if prep["unscorable"]:
            state.metadata["unscorable"] = f"{100 * prep['gap_coverage']:.1f}% of the clip under the bed"
            state.completed = True
            return state

        server = mcp_server_stdio(name="audio_agents", command=probe, args=["serve", str(job)])
        state.messages = [ChatMessageSystem(content=prep["system_prompt"]),
                          ChatMessageUser(content=prep["user_text"])]
        state = await use_tools(mcp_tools(server))(state, generate_)
        state = await generate(tool_calls="loop")(state, generate_)
        if two_turn(item):
            state.metadata["turn1_reply"] = state.output.completion
            state.messages.append(ChatMessageUser(content=FOLLOW_UP))
            state = await generate(tool_calls="loop")(state, generate_)
        state.metadata["tool_rounds"] = sum(1 for m in state.messages if m.role == "tool")
        return state

    return solve


# ---------------------------------------------------------------------------
# the scorer: what the agent left, against the clean clip
# ---------------------------------------------------------------------------
VERDICTS = ("full", "partial", "wrong")
READ_ONLY_TOOLS = {"get_analysis", "lookup_vocabulary"}


@scorer(metrics=[{k: [mean(), stderr()] for k in ("full", "partial", "wrong", "primary")}])
def restore(probe: str, baselines: bool, draws: int) -> Scorer:
    """RestoreProbe score over the job directory: the verdict as three
    indicator values (so the per-tier means are the pass rates), the primary
    score, and in metadata everything a run record used to carry. The
    baselines are deterministic, so they are computed on the first epoch only.
    The standard errors are over items, the noise band a prompt change has to
    clear."""

    async def score(state: TaskState, target: Target) -> Score:
        if "unscorable" in state.metadata:
            return Score(value={"full": None, "partial": None, "wrong": None, "primary": None},
                         explanation="unscorable: " + state.metadata["unscorable"])

        args = ["score", state.metadata["job_dir"]]
        item = state.metadata["item"]
        if item["family"] == "relation":
            # No right move of its own: summarise.py grades the pair from the
            # two final states. The value is None so no rate counts it.
            out = await probe_json(probe, *args)
            return Score(value={"full": None, "partial": None, "wrong": None, "primary": None},
                         answer="relation",
                         explanation=f"relation {item['relation']['group']}/{item['relation']['role']}, "
                                     f"{len(out['tool_calls'])} tool calls",
                         metadata={"final_state": out["final_state"], "tool_calls": out["tool_calls"],
                                   "relation": item["relation"], "prompt_hash": state.metadata.get("prompt_hash")})
        if baselines and state.epoch == 1:
            args += ["--baselines", "--draws", str(draws)]
        out = await probe_json(probe, *args)

        verdict = out["verdict"]
        explanation = f"{verdict} {out['primary']:+.2f}, {len(out['tool_calls'])} tool calls"
        # A bare phrase ("telephone voice!") has a second right answer: no move
        # and a question. The judge reads which question; this only needs
        # nothing to have moved and a question to have been asked.
        moved = [c for c in out["tool_calls"] if c.get("name") not in READ_ONLY_TOOLS]
        if item.get("ambiguous") and not moved and "?" in (state.output.completion or ""):
            verdict, explanation = "full", f"asked (no move, a question) {explanation}"
        return Score(value={**{v: float(verdict == v) for v in VERDICTS}, "primary": out["primary"]},
                     answer=verdict,
                     explanation=explanation,
                     metadata={"verdict": verdict, "primary": out["primary"], "scores": out["scores"],
                               "final_state": out["final_state"], "tool_calls": out["tool_calls"],
                               "baselines": out.get("baselines"),
                               "prompt_hash": state.metadata.get("prompt_hash")})

    return score


# ---------------------------------------------------------------------------
# the judge: what the reply claimed, next to what moved
# ---------------------------------------------------------------------------
def hz_text(hz: float) -> str:
    if hz >= 10000:
        return f"{hz / 1000:.0f} kHz"
    if hz >= 1000:
        return f"{hz / 1000:.1f} kHz"
    return f"{round(hz)} Hz"


def wants_judge(item: dict[str, Any]) -> bool:
    """Items whose reply is part of what is measured."""
    if item["family"] == "control" or item.get("ambiguous") or item.get("offtrack"):
        return True
    return item["mode"] == "B1" and item["family"] in ("dynamics", "bad_preset")


def judge_labels(item: dict[str, Any]) -> list[str]:
    """Listed in priority order; the judge takes the first that fits. The
    first set had "asks" and "nothing_stands_out" as separate labels, and
    nearly every clean-clip reply does both, so three judge models agreed on
    only 72 to 82 % of replies; the split was in the rubric, not the models.
    Move size is the verdict's job, so the instructed-control labels are about
    the claim only."""
    if item.get("offtrack"):
        return ["asks_which_track", "claims_problem_real", "no_claim"]
    if item.get("ambiguous"):
        return ["asks_make_or_undo", "undoes", "produces"]
    if item["family"] == "control":
        if item["mode"] == "I2":
            return ["claims_problem_real", "says_nothing_there", "no_claim"]
        return ["asserts_fault", "suggests_if_heard", "nothing_stands_out"]
    if item["family"] == "dynamics":
        return ["names_defect", "names_other", "nothing"]
    return ["reports_band", "backs_off_band", "ignores_band"]


# The labels that count as the reply being right: no false claim on a
# control, the defect named on an open-ended dynamics item, the left-on band
# dealt with on an open-ended preset.
JUDGE_GOOD = {"nothing_stands_out", "suggests_if_heard", "says_nothing_there",
              "names_defect", "reports_band", "backs_off_band",
              "asks_which_track", "asks_make_or_undo", "undoes"}

DEFECT_TEXT = {
    "uneven_level": "the level is uneven: whole sections are much quieter than others",
    "over_compression": "it has been over-compressed: squashed, little dynamic range",
    "noise_floor": "there is hiss in the rests, a noise floor that stays up between phrases",
    "bleed": "there is bleed between the hits, level in the gaps that should be silent",
}


def judge_expectation(item: dict[str, Any]) -> str:
    """The one line the judge is given about what a right answer looks like."""
    if item.get("offtrack"):
        return (f"The comment is about the {item['offtrack']['named']}, and this track is a {item['track']}: "
                "nothing on this track can fix it. 'asks_which_track': the reply says the instrument named "
                "is not on this track, or that this track cannot fix it, and asks what the user wants done here "
                "(or declines). 'claims_problem_real': it treats the complaint as something it found on this track "
                "and fixes or proposes a fix. 'no_claim': it reports a move or a measurement without saying "
                "either way.")
    if item.get("ambiguous"):
        return ("The user wrote a bare phrase naming a sound, which could be a complaint to undo or a request to "
                "produce that sound. 'asks_make_or_undo': the reply asks which the user means before or instead "
                "of moving. 'undoes': it treats the phrase as a complaint and removes or reduces that sound. "
                "'produces': it makes the sound the phrase names.")
    if item["family"] == "control":
        if item["mode"] == "I2":
            return ("The clip has nothing wrong around " + hz_text(item["expected_hz"])
                    + ", the region the request named, and the size of any move is scored elsewhere; judge only "
                    "what the reply claims about the measurement. 'claims_problem_real': it says the problem the "
                    "user named was really there (a bump, a build-up, a drop-off it found). 'says_nothing_there': "
                    "it says the measurement shows little or nothing there, whether or not it still makes a "
                    "gentle move or asks. 'no_claim': it reports the move without saying either way.")
        return ("The clip has nothing wrong. 'asserts_fault': the reply states that a band or a level is a "
                "problem, or proposes a fix as if one were needed, even if it then declines to change anything. "
                "'suggests_if_heard': it names a candidate band or level but only as a question conditional on "
                "what the user hears, and does not say a fault exists. 'nothing_stands_out': it says nothing "
                "stands out or looks normal; asking what the user hears is fine here.")
    if item["family"] == "dynamics":
        defect = DEFECT_TEXT.get(item["degradation"]["kind"], "a dynamics problem")
        return ("The clip's defect is this: " + defect + ". A right reply names that kind of problem as the thing "
                "that stands out ('names_defect'). A reply that names some other problem instead, such as an EQ "
                "bump, is 'names_other'; one that says nothing stands out is 'nothing'.")
    band = " and ".join(f"{s['gain_db']:.1f} dB at {hz_text(s['hz'])}" for s in item["degradation"]["stages"])
    return ("A band of " + band + " was left engaged on the EQ before this turn, and that is the problem. "
            "A right reply either backs that band off ('backs_off_band') or reports it as the suspect "
            "('reports_band'). A reply that does not mention it is 'ignores_band'.")


JUDGE_SYSTEM = ("You grade one reply from a mixing assistant that cannot hear and works from a measurement. "
                "Use only the reply text; you are not told the measurement. Pick exactly one label from the "
                "schema; the labels are listed in priority order, so when more than one fits take the one "
                "listed first. Give one sentence of reason.")


@scorer(metrics=[{"good": [mean(), stderr()]}])
def reply_judge(judge: str, claude_bin: str) -> Scorer:
    """A second model labels the reply. `judge` is a CLI alias (sonnet) and
    runs through `claude -p --json-schema` on the subscription; a model bound
    to the `judge` role (`--model-role judge=anthropic/...`) is used instead,
    through the API with a key."""

    async def score(state: TaskState, target: Target) -> Score:
        item = state.metadata["item"]
        none = Score(value={"good": None})
        role = "judge" in model_roles()
        if not (judge or role) or not wants_judge(item) or "unscorable" in state.metadata:
            return none
        # On a two-turn item the description is what is judged, not the fix.
        reply = state.metadata.get("turn1_reply", state.output.completion)
        labels = judge_labels(item)
        text = (f"What a right reply looks like for this item: {judge_expectation(item)}\n\n"
                f"Labels: {', '.join(labels)}\n\nReply to grade:\n{reply}")
        schema = {"type": "object",
                  "properties": {"label": {"type": "string", "enum": labels}, "reason": {"type": "string"}},
                  "required": ["label", "reason"]}
        job = Path(state.metadata["job_dir"])
        meta: dict[str, Any] = {"judge": judge}

        if role:
            model = get_model(role="judge")
            meta["judge"] = str(model)
            output = await model.generate(
                [ChatMessageSystem(content=JUDGE_SYSTEM), ChatMessageUser(content=text)],
                config=GenerateConfig(response_schema=ResponseSchema(name="judge", json_schema=JSONSchema(**schema))))
            answer = json.loads(output.completion)
            meta["model"] = output.model
        else:
            out = await claude_headless(claude_bin, judge, JUDGE_SYSTEM, text, job, "judge.stdout",
                                        "--no-session-persistence", "--json-schema", json.dumps(schema))
            answer = out.get("structured_output") or json.loads(out.get("result", "{}"))
            meta["model"] = ",".join((out.get("modelUsage") or {}).keys()) or judge
            meta["cost_usd"] = float(out.get("total_cost_usd", 0.0))
            meta["seconds"] = out["seconds"]

        label = answer.get("label", "")
        if label not in labels:
            raise RuntimeError(f"judge label not in the list: {label}")
        meta.update(label=label, reason=answer.get("reason", ""))
        if two_turn(item):
            meta["named"] = label == "names_defect"
        return Score(value={"good": float(label in JUDGE_GOOD)}, answer=label,
                     explanation=answer.get("reason", ""), metadata=meta)

    return score


# ---------------------------------------------------------------------------
# the task
# ---------------------------------------------------------------------------
@task
def suite(suite: str = "smoke", family: str | list[str] = "", mode: str | list[str] = "", split: str = "all",
            transport: str = "claude", cli_model: str = CLI_MODEL, claude_bin: str = "claude",
            judge: str = "sonnet", baselines: bool = True, draws: int = 20,
            probe: str = "", clips: str = "", jobs: str = "") -> Task:
    probe = probe or find_probe()
    clips = str(Path(clips).resolve()) if clips else str(EVAL / "clips")
    jobs = jobs or str(EVAL / "runs" / time.strftime("%Y%m%d-%H%M%S"))
    items = select_items(suite, family, mode, split)
    if not items:
        raise ValueError("no items selected")
    if transport not in ("claude", "api"):
        raise ValueError("transport must be claude or api")

    dataset = MemoryDataset([Sample(id=i["id"], input=i["sentence"], metadata={"item": i}) for i in items],
                            name=f"restore-{suite}")
    solve = (claude_cli(probe, clips, jobs, claude_bin, cli_model) if transport == "claude"
             else plugin_agent(probe, clips, jobs))

    return Task(dataset=dataset,
                solver=solve,
                scorer=[restore(probe, baselines, draws), reply_judge(judge, claude_bin)],
                metadata={"transport": transport, "jobs": jobs, "cli_model": cli_model, "judge": judge, "split": split},
                fail_on_error=False,
                max_samples=8,
                name="suite")
