#!/usr/bin/env python3
"""Summarize VoxNotch JSONL session logs into harness-improvement signals."""
import argparse
import collections
import glob
import json
import math
import os
import sys


def percentile(values, pct):
    if not values:
        return None
    s = sorted(values)
    idx = max(0, min(len(s) - 1, math.ceil(pct / 100.0 * len(s)) - 1))
    return s[idx]


def load_sessions(directory):
    sessions = []
    bad_lines = 0
    for path in sorted(glob.glob(os.path.join(directory, "*.jsonl"))):
        events = []
        with open(path, encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if not line:
                    continue
                try:
                    events.append(json.loads(line))
                except json.JSONDecodeError:
                    bad_lines += 1
        sessions.append({"path": path, "events": events})
    return sessions, bad_lines


def summarize(sessions, bad_lines):
    kinds = collections.Counter()
    backends = collections.Counter()
    models = collections.Counter()
    modes = collections.Counter()
    tool_names = collections.Counter()
    tool_errors = collections.Counter()
    refusal_reasons = collections.Counter()
    resolve_failures = collections.Counter()
    stt_ms, plan_ms, tool_ms, total_ms = [], [], [], []
    confidences = []
    empty_transcripts = 0
    triggered = 0
    plans = 0
    refusals = 0
    utterances = 0
    tasks = 0
    examples = collections.defaultdict(list)

    for session in sessions:
        for event in session["events"]:
            kind = event.get("kind", "")
            kinds[kind] += 1
            if kind == "session_start":
                backends[event.get("backend", "")] += 1
                models[event.get("model", "")] += 1
            elif kind == "run":
                modes[event.get("mode", "")] += 1
            elif kind == "utterance":
                utterances += 1
            elif kind == "task":
                tasks += 1
            elif kind == "stt":
                stt_ms.append(event.get("ms", 0))
                if not str(event.get("text", "")).strip():
                    empty_transcripts += 1
            elif kind == "plan":
                plans += 1
                plan_ms.append(event.get("ms", 0))
                confidences.append(event.get("confidence", 0))
                if event.get("triggered"):
                    triggered += 1
                reason = event.get("refusal_reason") or ""
                if reason:
                    refusal_reasons[reason] += 1
                    if len(examples[reason]) < 5:
                        examples[reason].append(event.get("transcript") or session["path"])
            elif kind == "refusal":
                refusals += 1
                reason = event.get("reason", "")
                refusal_reasons[reason] += 1
                if len(examples[reason]) < 5:
                    examples[reason].append(event.get("reply", ""))
            elif kind == "resolve":
                if not event.get("ok"):
                    detail = event.get("detail", "") or event.get("reply", "")
                    resolve_failures[detail] += 1
            elif kind == "tool":
                name = event.get("name", "")
                tool_names[name] += 1
                tool_ms.append(event.get("ms", 0))
                result = str(event.get("result", ""))
                if result.startswith("error:") or result.startswith("failed"):
                    tool_errors[name] += 1
            elif kind == "reply":
                total_ms.append(event.get("total_ms", 0))

    total_tools = sum(tool_names.values())
    tool_error_total = sum(tool_errors.values())
    findings = []
    if bad_lines:
        findings.append(f"{bad_lines} malformed JSONL lines; check log writes or concurrent truncation.")
    if empty_transcripts:
        findings.append(f"{empty_transcripts} empty STT results; check VAD tail trimming and microphone level.")
    if resolve_failures:
        top = ", ".join(f"{k} x{v}" for k, v in resolve_failures.most_common(3))
        findings.append(f"Target resolution failed: {top}. Consider OCR aliases or clearer tool descriptions.")
    if tool_error_total:
        findings.append(f"{tool_error_total}/{total_tools} tool calls failed ({100.0 * tool_error_total / total_tools:.0f}%).")
    if refusals:
        top = ", ".join(f"{k} x{v}" for k, v in refusal_reasons.most_common(3))
        findings.append(f"{refusals} refusals: {top}. Check whether they are correct refusals or missing triggers.")
    p95_plan = percentile(plan_ms, 95)
    if p95_plan is not None and p95_plan > 500:
        findings.append(f"Planner p95 is {p95_plan:.0f} ms; consider fewer tools or shorter arguments.")
    p95_tool = percentile(tool_ms, 95)
    if p95_tool is not None and p95_tool > 1000:
        findings.append(f"Tool p95 is {p95_tool:.0f} ms; inspect slow input/launch paths.")
    if not findings:
        findings.append("No harness-level problems found in these sessions.")

    return {
        "sessions": len(sessions),
        "events": sum(len(s["events"]) for s in sessions),
        "bad_lines": bad_lines,
        "backends": dict(backends),
        "models": dict(models),
        "modes": dict(modes),
        "utterances": utterances,
        "tasks": tasks,
        "plans": plans,
        "triggered_plans": triggered,
        "refusals": refusals,
        "refusal_reasons": dict(refusal_reasons),
        "tool_calls": dict(tool_names),
        "tool_errors": dict(tool_errors),
        "latency_ms": {
            "stt_p50": percentile(stt_ms, 50),
            "stt_p95": percentile(stt_ms, 95),
            "plan_p50": percentile(plan_ms, 50),
            "plan_p95": percentile(plan_ms, 95),
            "tool_p50": percentile(tool_ms, 50),
            "tool_p95": percentile(tool_ms, 95),
            "agent_total_p50": percentile(total_ms, 50),
            "agent_total_p95": percentile(total_ms, 95),
        },
        "confidence_p50": percentile(confidences, 50),
        "examples": {k: v for k, v in examples.items()},
        "findings": findings,
    }


def print_report(report, directory):
    print(f"sessions: {report['sessions']}  events: {report['events']}  dir: {directory}")
    if report["backends"]:
        print("backends:", ", ".join(f"{k}={v}" for k, v in report["backends"].items()))
    print(f"utterances: {report['utterances']}  tasks: {report['tasks']}  plans: {report['plans']} "
          f"(triggered {report['triggered_plans']})  refusals: {report['refusals']}")
    lat = report["latency_ms"]
    fmt = lambda v: "-" if v is None else f"{v:.0f}"
    print(f"latency ms: stt p50/p95 {fmt(lat['stt_p50'])}/{fmt(lat['stt_p95'])}  "
          f"plan {fmt(lat['plan_p50'])}/{fmt(lat['plan_p95'])}  "
          f"tool {fmt(lat['tool_p50'])}/{fmt(lat['tool_p95'])}  "
          f"agent {fmt(lat['agent_total_p50'])}/{fmt(lat['agent_total_p95'])}")
    if report["tool_calls"]:
        print("tools:", ", ".join(f"{k}={v}" for k, v in report["tool_calls"].items()))
    if report["refusal_reasons"]:
        print("refusals:", ", ".join(f"{k}={v}" for k, v in report["refusal_reasons"].items()))
    print("findings:")
    for finding in report["findings"]:
        print("  -", finding)


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    p = argparse.ArgumentParser()
    p.add_argument("--dir", default=os.path.join(root, "sessions"))
    p.add_argument("--json-out", default="")
    args = p.parse_args()
    if not os.path.isdir(args.dir):
        print(f"analyze-sessions: no session directory: {args.dir}", file=sys.stderr)
        return 1
    sessions, bad_lines = load_sessions(args.dir)
    report = summarize(sessions, bad_lines)
    print_report(report, args.dir)
    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump(report, f, indent=2)
            f.write("\n")
        print("json:", args.json_out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
