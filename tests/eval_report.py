#!/usr/bin/env python3
"""Summarize eval-local.sh results as a table and JSON report."""
import argparse
import json
import math
from datetime import datetime, timezone

GROUPS = ("mouse", "keyboard", "mixed")


def median(values):
    if not values:
        return None
    s = sorted(values)
    n = len(s)
    mid = n // 2
    return s[mid] if n % 2 else (s[mid - 1] + s[mid]) / 2


def p95(values):
    if not values:
        return None
    s = sorted(values)
    return s[max(0, math.ceil(0.95 * len(s)) - 1)]


def ms(value):
    return None if value is None else int(round(value))


def summarize(runs):
    passed = [r for r in runs if r["ok"]]
    agent = [r["agent_ms"] for r in passed if r["agent_ms"] > 0]
    wall = [r["wall_ms"] for r in passed]
    snapshot = [r["snapshot_ms"] for r in passed if r["snapshot_ms"] >= 0]
    llm = [r["llm_ms"] for r in passed if r["llm_ms"] >= 0]
    return {
        "runs": len(runs),
        "passed": len(passed),
        "accuracy": round(len(passed) / len(runs), 4) if runs else 0.0,
        "median_agent_ms": ms(median(agent)),
        "p95_agent_ms": ms(p95(agent)),
        "median_wall_ms": ms(median(wall)),
        "median_snapshot_ms": ms(median(snapshot)),
        "median_llm_ms": ms(median(llm)),
    }


def stability(runs):
    passed = sum(1 for r in runs if r["ok"])
    if passed == len(runs):
        return "stable"
    if passed == 0:
        return "failed"
    return "flaky"


def build(rows, meta):
    tasks = []
    order = []
    by_task = {}
    for r in rows:
        key = (r["group"], r["name"])
        if key not in by_task:
            by_task[key] = []
            order.append(key)
        by_task[key].append(r)

    for group, name in order:
        runs = by_task[(group, name)]
        s = summarize(runs)
        passed = [r for r in runs if r["ok"]]
        tools = [r["tools"] for r in passed]
        tasks.append(
            {
                "group": group,
                "name": name,
                "runs": s["runs"],
                "passed": s["passed"],
                "accuracy": s["accuracy"],
                "stability": stability(runs),
                "median_agent_ms": s["median_agent_ms"],
                "p95_agent_ms": s["p95_agent_ms"],
                "median_wall_ms": s["median_wall_ms"],
                "median_snapshot_ms": s["median_snapshot_ms"],
                "median_llm_ms": s["median_llm_ms"],
                "mean_tool_calls": round(sum(tools) / len(tools), 2) if tools else None,
                "loop_runs": sum(1 for r in runs if r["loops"] > 0),
            }
        )

    groups = {}
    for group in GROUPS:
        runs = [r for r in rows if r["group"] == group]
        if not runs:
            continue
        s = summarize(runs)
        gtasks = [t for t in tasks if t["group"] == group]
        s["tasks"] = len(gtasks)
        s["stable_tasks"] = sum(1 for t in gtasks if t["stability"] == "stable")
        s["flaky_tasks"] = sum(1 for t in gtasks if t["stability"] == "flaky")
        s["failed_tasks"] = sum(1 for t in gtasks if t["stability"] == "failed")
        s["strict_reliability"] = round(s["stable_tasks"] / len(gtasks), 4) if gtasks else 0.0
        groups[group] = s

    totals = summarize(rows)
    totals["tasks"] = len(tasks)
    totals["stable_tasks"] = sum(1 for t in tasks if t["stability"] == "stable")
    totals["flaky_tasks"] = sum(1 for t in tasks if t["stability"] == "flaky")
    totals["failed_tasks"] = sum(1 for t in tasks if t["stability"] == "failed")
    totals["strict_reliability"] = round(totals["stable_tasks"] / len(tasks), 4) if tasks else 0.0

    return {
        "generated_at": datetime.now(timezone.utc).isoformat(timespec="seconds"),
        "model": meta["model"],
        "runs_per_task": meta["runs"],
        "max_steps": meta["max_steps"],
        "totals": totals,
        "groups": groups,
        "tasks": tasks,
        "results": rows,
    }


def print_report(report):
    print("== per-task ==")
    print(f"{'group':8s} {'task':22s} {'pass':>5s} {'acc':>6s} {'med_ms':>8s} {'p95_ms':>8s} {'ocr_ms':>7s} {'llm_ms':>7s} {'loops':>5s}  stability")
    for t in report["tasks"]:
        print(
            f"{t['group']:8s} {t['name']:22s} {t['passed']:2d}/{t['runs']:<2d} "
            f"{100 * t['accuracy']:5.1f}% {t['median_agent_ms'] or 0:8d} {t['p95_agent_ms'] or 0:8d} "
            f"{t['median_snapshot_ms'] or 0:7d} {t['median_llm_ms'] or 0:7d} {t['loop_runs']:5d}  {t['stability']}"
        )

    print("\n== group summary ==")
    print(f"{'group':8s} {'tasks':>5s} {'pass':>7s} {'acc':>7s} {'med_ms':>8s} {'p95_ms':>8s} {'stable':>6s} {'flaky':>5s} {'failed':>6s} {'strict':>7s}")
    for name, g in report["groups"].items():
        print(
            f"{name:8s} {g['tasks']:5d} {g['passed']:3d}/{g['runs']:<3d} {100 * g['accuracy']:6.1f}% "
            f"{g['median_agent_ms'] or 0:8d} {g['p95_agent_ms'] or 0:8d} {g['stable_tasks']:6d} "
            f"{g['flaky_tasks']:5d} {g['failed_tasks']:6d} {100 * g['strict_reliability']:6.1f}%"
        )
    t = report["totals"]
    print(
        f"{'overall':8s} {t['tasks']:5d} {t['passed']:3d}/{t['runs']:<3d} {100 * t['accuracy']:6.1f}% "
        f"{t['median_agent_ms'] or 0:8d} {t['p95_agent_ms'] or 0:8d} {t['stable_tasks']:6d} "
        f"{t['flaky_tasks']:5d} {t['failed_tasks']:6d} {100 * t['strict_reliability']:6.1f}%"
    )


def parse_rows(path):
    rows = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            if not line:
                continue
            parts = line.split("\t")
            if len(parts) != 11:
                raise SystemExit(f"eval report: malformed row: {line!r}")
            group, name, run, ok, agent_ms, wall_ms, tools, loops, error, snapshot_ms, llm_ms = parts
            rows.append(
                {
                    "group": group,
                    "name": name,
                    "run": int(run),
                    "ok": ok == "1",
                    "agent_ms": int(agent_ms),
                    "wall_ms": int(wall_ms),
                    "tools": int(tools),
                    "loops": int(loops),
                    "error": error,
                    "snapshot_ms": int(snapshot_ms),
                    "llm_ms": int(llm_ms),
                }
            )
    return rows


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--tsv", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--model", required=True)
    p.add_argument("--runs", type=int, required=True)
    p.add_argument("--max-steps", type=int, required=True)
    args = p.parse_args()

    rows = parse_rows(args.tsv)
    report = build(rows, {"model": args.model, "runs": args.runs, "max_steps": args.max_steps})
    print_report(report)
    with open(args.out, "w", encoding="utf-8") as f:
        json.dump(report, f, indent=2)
        f.write("\n")
    print(f"\njson: {args.out}")


if __name__ == "__main__":
    main()
