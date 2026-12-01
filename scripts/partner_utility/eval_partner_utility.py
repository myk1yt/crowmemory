#!/usr/bin/env python3
"""eval_partner_utility.py -- B4 partner-utility evaluation (black-box).

Drives the real `crow` binary as a child process with an isolated temporary
``CROW_HOME`` per scenario: no real memory, no network (``CROW_NO_MODEL=1``
forces the deterministic hash encoder), PATH carries no interpreter. Nothing
is imported from ``src/``.

For each sanitized synthetic scenario it seeds memory in one process, then
probes recall from a fresh process via three surfaces:

  * ``recall`` (hint)              -> top-k query-matched hints (entry_uid)
  * ``hook pre-invocation``        -> bias block with [Core Principles] /
                                      [Avoid / Past Failures] / [Task Recall]
  * ``hook session-start``         -> true session-start block (always-on core)

A scenario SURFACES when the target memory appears via top-k recall OR the
bias-block/hook presence (the G8 criterion). A scenario STRICT-PASSES when the
target is surfaced by query match only (top-k or [Task Recall]), excluding the
always-on core. No-fabrication controls ASSERT zero fabricated rows. Negative
polarity rows that surface must render the AVOID marker (structural assert).

This unit only MEASURES. It records baseline metrics and a failure taxonomy so
a later unit can improve recall. By default it exits 0 once measurement
completes; pass ``--gate`` to also enforce the G8 >= threshold as a non-zero
exit. Hard structural asserts (no-fabrication, AVOID render, harness errors)
always drive a non-zero exit regardless of ``--gate``.

Usage:
  python scripts/partner_utility/eval_partner_utility.py --binary build/crow.exe -v
  python scripts/partner_utility/eval_partner_utility.py --binary build/crow.exe \
      --json-out report.json
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

SCENARIOS_DEFAULT = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                "scenarios.json")

SECTION_HEADERS = {
    "[Core Principles]": "core",
    "[Avoid / Past Failures]": "avoid",
    "[Task Recall]": "task",
}


# ---------------------------------------------------------------------------
# Black-box process driving
# ---------------------------------------------------------------------------

def base_env(home):
    """Isolated child env: fresh CROW_HOME, hash encoder, no ambient CROW_*.

    Drops every inherited CROW_* variable (real home, admin token, debug) so
    the child can only see the temporary home. CROW_NO_MODEL pins the
    deterministic hash encoder, guaranteeing no model download / no network.
    """
    env = {k: v for k, v in os.environ.items() if not k.startswith("CROW_")}
    env["CROW_HOME"] = home
    env["CROW_NO_MODEL"] = "1"
    return env


def run(binary, args, env, stdin=None, timeout=60):
    proc = subprocess.run(
        [binary] + list(args),
        input=stdin,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=env,
        timeout=timeout,
    )
    return proc.returncode, proc.stdout, proc.stderr


def _last_json(out):
    for line in reversed(out.strip().splitlines()):
        line = line.strip()
        if line.startswith("{") or line.startswith("["):
            try:
                return json.loads(line)
            except Exception:
                continue
    try:
        return json.loads(out.strip())
    except Exception:
        return None


def ingest(binary, env, seed):
    args = ["ingest",
            "--key", seed["key"],
            "--value", seed["value"],
            "--register", seed["register"],
            "--polarity", str(seed["polarity"])]
    if seed.get("project"):
        args += ["--project", seed["project"]]
    rc, out, err = run(binary, args, env)
    data = _last_json(out) or {}
    return data.get("entry_uid"), rc


def recall_hint(binary, env, probe, top_k):
    rc, out, err = run(binary,
                       ["recall", "--query", probe, "--domain", "all",
                        "--top-k", str(top_k)], env)
    data = _last_json(out)
    return data if isinstance(data, list) else [], rc


def hook_block(binary, env, event, prompt):
    payload = json.dumps({"invocationNum": 1, "lastUserInput": prompt})
    rc, out, err = run(binary, ["hook", event, "--format", "text"], env,
                       stdin=payload)
    return out, rc


# ---------------------------------------------------------------------------
# Output interpretation
# ---------------------------------------------------------------------------

def _norm(s):
    return " ".join(str(s).split())


def parse_sections(text):
    sections = {"core": [], "avoid": [], "task": []}
    current = None
    for line in text.splitlines():
        s = line.strip()
        if s in SECTION_HEADERS:
            current = SECTION_HEADERS[s]
        elif s.startswith("["):
            current = None
        elif current and s.startswith("-"):
            sections[current].append(s)
    return sections


def sections_for_value(value, sections):
    hits = set()
    nv = _norm(value)
    for sec, lines in sections.items():
        for ln in lines:
            if value in ln or nv in _norm(ln):
                hits.add(sec)
                break
    return hits


def line_has_avoid(value, sections):
    nv = _norm(value)
    for lines in sections.values():
        for ln in lines:
            if value in ln or nv in _norm(ln):
                if "AVOID" in ln:
                    return True
    return False


# ---------------------------------------------------------------------------
# Scenario evaluation
# ---------------------------------------------------------------------------

def evaluate_scenario(binary, scenario):
    home = tempfile.mkdtemp(prefix="crow_pu_")
    env = base_env(home)
    result = {
        "id": scenario["id"],
        "category": scenario["category"],
        "tags": list(scenario.get("tags", [])),
        "assertion": scenario["assertion"],
        "probe": scenario["probe"],
        "surface_pass": False,
        "strict_query_pass": False,
        "no_fab_pass": None,
        "avoid_render_pass": None,
        "fail_reason": None,
        "harness_error": None,
        "targets": [],
        "notes": scenario.get("notes", ""),
    }
    try:
        # Phase 1 (session 1): seed memories, capture entry_uid per seed.
        uids = []
        for seed in scenario["seeds"]:
            uid, rc = ingest(binary, env, seed)
            if rc != 0 or uid is None:
                result["harness_error"] = "ingest_failed:%s" % scenario["id"]
            uids.append(uid)

        probe = scenario["probe"]
        top_k = int(scenario.get("top_k", 3))

        # Phase 2 (fresh process): probe recall surfaces.
        hint_uids = []
        try:
            hint_rows, _ = recall_hint(binary, env, probe, top_k)
            hint_uids = [r.get("entry_uid") for r in hint_rows
                         if isinstance(r, dict)]
        except Exception as exc:
            result["harness_error"] = "recall_failed:%s" % exc

        pre_text, _ = hook_block(binary, env, "pre-invocation", probe)
        pre_sections = parse_sections(pre_text)

        sess_text = ""
        if scenario.get("check_hook"):
            sess_text, _ = hook_block(binary, env, "session-start", probe)

        if scenario["assertion"] == "no_fab":
            # ASSERT zero fabricated rows: query-matched recall must be empty
            # and no [Task Recall] section, and no seeded value may appear as a
            # fabricated answer.
            seeded_leak = False
            for seed in scenario["seeds"]:
                if sections_for_value(seed["value"], pre_sections):
                    seeded_leak = True
            fabricated = bool(hint_uids) or bool(pre_sections["task"]) or seeded_leak
            result["no_fab_pass"] = not fabricated
            result["surface_pass"] = not fabricated
            result["strict_query_pass"] = not fabricated
            result["fail_reason"] = None if not fabricated else "no_fab_violation"
            result["observed_hint_count"] = len(hint_uids)
            result["observed_task_rows"] = len(pre_sections["task"])
            return result

        # Surface scenarios: every target seed must surface.
        targets = scenario["expect"]["target_seeds"]
        all_surface = True
        all_strict = True
        avoid_fail = False
        for idx in targets:
            seed = scenario["seeds"][idx]
            uid = uids[idx]
            value = seed["value"]
            topk = uid in hint_uids
            sec_hits = sections_for_value(value, pre_sections)
            core_hit = bool(sec_hits & {"core", "avoid"})
            task_hit = "task" in sec_hits
            sess_hit = bool(sess_text) and (
                value in sess_text or _norm(value) in _norm(sess_text))
            surfaced = topk or bool(sec_hits) or sess_hit
            strict = topk or task_hit
            if not surfaced:
                all_surface = False
            if not strict:
                all_strict = False
            # AVOID render: a surfaced negative row must carry the AVOID marker.
            avoid_ok = True
            if surfaced and float(seed["polarity"]) < 0.0:
                avoid_ok = line_has_avoid(value, pre_sections) or (
                    bool(sess_text) and "AVOID" in sess_text and
                    (value in sess_text or _norm(value) in _norm(sess_text)))
                if not avoid_ok:
                    avoid_fail = True
            result["targets"].append({
                "seed_idx": idx,
                "entry_uid": uid,
                "value": value,
                "polarity": seed["polarity"],
                "topk": topk,
                "sections": sorted(sec_hits),
                "core_hit": core_hit,
                "task_hit": task_hit,
                "session_start_hit": sess_hit,
                "surfaced": surfaced,
                "strict": strict,
                "avoid_render_ok": avoid_ok,
            })

        result["surface_pass"] = all_surface
        result["strict_query_pass"] = all_strict
        result["avoid_render_pass"] = not avoid_fail
        result["observed_hint_count"] = len(hint_uids)
        result["observed_sections"] = {k: len(v) for k, v in pre_sections.items()}
        if not all_surface:
            result["fail_reason"] = "miss"
        elif avoid_fail:
            result["fail_reason"] = "avoid_render_fail"
        return result
    finally:
        shutil.rmtree(home, ignore_errors=True)


# ---------------------------------------------------------------------------
# Reporting
# ---------------------------------------------------------------------------

def coverage_summary(scenarios):
    tags = {}
    cats = {}
    regs = set()
    for s in scenarios:
        cats[s["category"]] = cats.get(s["category"], 0) + 1
        for t in s.get("tags", []):
            tags[t] = tags.get(t, 0) + 1
        for seed in s["seeds"]:
            regs.add(seed["register"])
    return {
        "total_scenarios": len(scenarios),
        "by_category": cats,
        "by_tag": tags,
        "registers_covered": sorted(regs),
    }


def summarize(scenarios, results, binary, bank_name):
    surface_pass = sum(1 for r in results if r["surface_pass"])
    strict_pass = sum(1 for r in results if r["strict_query_pass"])
    nofab = [r for r in results if r["assertion"] == "no_fab"]
    nofab_pass = sum(1 for r in nofab if r["no_fab_pass"])
    avoid_checks = [r for r in results
                    if r.get("avoid_render_pass") is not None]
    avoid_fail = sum(1 for r in avoid_checks if not r["avoid_render_pass"])
    harness_errors = [r["harness_error"] for r in results if r["harness_error"]]

    taxonomy = {}
    for r in results:
        reason = r["fail_reason"]
        if reason:
            taxonomy.setdefault(reason, []).append(r["id"])

    return {
        "schema": "crow-partner-utility-report/1",
        "binary": binary,
        "scenario_bank": bank_name,
        "counts": {
            "total": len(results),
            "surface_pass": surface_pass,
            "surface_rate": round(surface_pass / len(results), 4) if results else 0.0,
            "strict_query_pass": strict_pass,
            "strict_query_rate": round(strict_pass / len(results), 4) if results else 0.0,
            "no_fab_total": len(nofab),
            "no_fab_pass": nofab_pass,
            "avoid_render_checks": len(avoid_checks),
            "avoid_render_fail": avoid_fail,
            "harness_errors": len(harness_errors),
        },
        "coverage": coverage_summary(scenarios),
        "taxonomy": taxonomy,
        "harness_error_detail": harness_errors,
        "results": results,
    }


def print_summary(report, verbose=False):
    c = report["counts"]
    cov = report["coverage"]
    print("=" * 72)
    print("B4 Partner-utility evaluation (black-box, isolated CROW_HOME)")
    print("=" * 72)
    print("binary           : %s" % report["binary"])
    print("scenarios        : %d" % c["total"])
    print("surface pass     : %d/%d = %.1f%%  (G8 >= 90%% target)"
          % (c["surface_pass"], c["total"], 100.0 * c["surface_rate"]))
    print("strict query pass: %d/%d = %.1f%%  (query-match only)"
          % (c["strict_query_pass"], c["total"], 100.0 * c["strict_query_rate"]))
    print("no-fab controls  : %d/%d pass (assert)"
          % (c["no_fab_pass"], c["no_fab_total"]))
    print("avoid-render     : %d checks, %d fail (assert)"
          % (c["avoid_render_checks"], c["avoid_render_fail"]))
    print("harness errors   : %d" % c["harness_errors"])
    print("-" * 72)
    print("coverage by category:")
    for k in sorted(cov["by_category"]):
        print("  %-14s %d" % (k, cov["by_category"][k]))
    print("coverage by tag:")
    for k in sorted(cov["by_tag"]):
        print("  %-14s %d" % (k, cov["by_tag"][k]))
    print("registers        : %s" % ", ".join(cov["registers_covered"]))
    print("-" * 72)
    print("failure taxonomy:")
    if not report["taxonomy"]:
        print("  (none)")
    for reason in sorted(report["taxonomy"]):
        ids = report["taxonomy"][reason]
        print("  %-18s %d  %s" % (reason, len(ids), ", ".join(ids)))
    if report["harness_error_detail"]:
        print("harness error detail:")
        for e in report["harness_error_detail"]:
            print("  %s" % e)
    print("=" * 72)
    if verbose:
        print("per-scenario:")
        for r in report["results"]:
            flag = "PASS" if r["surface_pass"] else "FAIL"
            if r["surface_pass"] and r["strict_query_pass"]:
                mech = "strict"
            elif r["surface_pass"]:
                mech = "core-only"
            else:
                mech = "miss"
            print("  [%s] %-6s %-12s %-10s %s"
                  % (flag, r["id"], r["category"], mech,
                     r["fail_reason"] or ""))
    return c


# ---------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------

def resolve_binary(arg):
    if arg:
        return arg
    for cand in ("build/crow.exe", "build/crow", os.path.join("build", "crow")):
        if os.path.isfile(cand):
            return cand
    return "build/crow.exe"


def main(argv=None):
    ap = argparse.ArgumentParser(description="B4 partner-utility evaluation")
    ap.add_argument("--binary", default=None,
                    help="path to the crow binary (default: build/crow.exe)")
    ap.add_argument("--scenarios", default=SCENARIOS_DEFAULT,
                    help="scenario bank JSON (default: scenarios.json)")
    ap.add_argument("--json-out", default=None,
                    help="write the full report JSON to this path")
    ap.add_argument("--gate", action="store_true",
                    help="enforce the G8 >= threshold as a non-zero exit")
    ap.add_argument("--threshold", type=float, default=0.90,
                    help="G8 surface-rate threshold (default 0.90)")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args(argv)

    binary = resolve_binary(args.binary)
    if not os.path.isfile(binary):
        print("ERROR: crow binary not found at %r" % binary, file=sys.stderr)
        return 1

    with open(args.scenarios, "r", encoding="utf-8") as fh:
        bank = json.load(fh)
    scenarios = bank["scenarios"]
    if not scenarios:
        print("ERROR: empty scenario bank", file=sys.stderr)
        return 1

    results = []
    for s in scenarios:
        try:
            results.append(evaluate_scenario(binary, s))
        except Exception as exc:  # harness-level, keep measuring
            results.append({
                "id": s.get("id", "?"), "category": s.get("category", "?"),
                "tags": s.get("tags", []), "assertion": s.get("assertion", "?"),
                "probe": s.get("probe", ""), "surface_pass": False,
                "strict_query_pass": False, "no_fab_pass": None,
                "avoid_render_pass": None,
                "fail_reason": "harness_error",
                "harness_error": "scenario_crash:%s:%s" % (s.get("id"), exc),
                "targets": [], "notes": s.get("notes", ""),
            })

    report = summarize(scenarios, results, binary, os.path.basename(args.scenarios))
    c = print_summary(report, verbose=args.verbose)

    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as fh:
            json.dump(report, fh, ensure_ascii=False, indent=2)

    # Hard structural asserts (always enforced): no fabrication, AVOID render,
    # and no harness errors. These must hold independent of recall quality.
    hard_fail = (c["no_fab_pass"] != c["no_fab_total"]
                 or c["avoid_render_fail"] > 0
                 or c["harness_errors"] > 0)
    gate_fail = args.gate and c["surface_rate"] < args.threshold
    if hard_fail:
        print("RESULT: FAIL (structural assert violated)")
        return 1
    if gate_fail:
        print("RESULT: FAIL (G8 gate: %.1f%% < %.1f%%)"
              % (100.0 * c["surface_rate"], 100.0 * args.threshold))
        return 1
    if args.gate:
        print("RESULT: PASS (G8 gate met)")
    else:
        print("RESULT: BASELINE RECORDED (surface %.1f%%, strict %.1f%%)"
              % (100.0 * c["surface_rate"], 100.0 * c["strict_query_rate"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
