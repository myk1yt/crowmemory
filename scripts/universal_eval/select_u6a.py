#!/usr/bin/env python3
"""U6a frozen selection rule. Selection split only, exactly one verdict.

Applies the lexicographic rule frozen in IMPLEMENTATION_PLAN.md v3 line 12
(fix-list-8 R8-04: "fail-closed split guard + implement the pass/fail rule
mechanically"):

  1. Legal: the candidate must carry a full model@revision, a resolving
     license and a size within the artifact ceiling. A candidate with no
     resolution record is ILLEGAL, not merely unranked.
  2. Precision, latency and package pass:
       * pooled hard-negative violation rate <= 2.5% in each metric panel,
         computed from integer counts at the boundary;
       * zero fabricated nonempty unrelated results in either panel;
       * every metric case answered with its full 16-id pool;
       * measured batch-1 p95 within the frozen deep ceiling and package
         bytes within the artifact ceiling.
  3. Both macro Recall@3 margins, on the same split and the same corpus
     digest: candidate - bge-m3 >= +5 percentage points AND candidate -
     production >= +10 percentage points, for paraphrase and for cross.
  4. Maximise the mean of the paraphrase and cross macro Recall@3. Ties:
     lower batch-1 p95 latency, then smaller artifact bytes, then engine
     name for determinism. Exactly one winner advances; a tie that survives
     every frozen tiebreak is reported as TIE_UNRESOLVED rather than being
     broken silently.

Every input is a `crow-u5-report/1` JSON report from `harness.py` plus that
engine's latency file. Reports are refused when `selection_eligible` is not
true, when the split is not "selection", when the language panel is not the
frozen 30, when the corpus digest or panel split digest differ between the
candidate and either baseline, when a report's own policy check failed, or
when two inputs claim the same `model@revision`.

Output is `crow-u5-selection/1`: a decision record, not a leaderboard. A
report with no margins is a measurement; only this decides a winner.

Usage:
  python select_u6a.py --reports candidate=para.json,cross.json \
      bge-m3=para.json,cross.json production=para.json,cross.json \
      [--latency candidate=lat.json] [--json-out selection.json]
"""
import argparse
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import integrity  # noqa: E402

SELECTION_SPLIT = "selection"
# Margin gates in thousandths of a point, exact at the boundary.
MARGIN_BGE_PP = 5
MARGIN_PROD_PP = 10
# Frozen deep ceilings (plan v3): batch-1 p95 <= 1500 ms, artifact <= 2 GiB.
P95_MS_MAX = 1500.0
ARTIFACT_BYTES_MAX = 2 * 1024 ** 3
METRICS = ("paraphrase", "cross")


class SelectionError(Exception):
    """An input that cannot participate in a selection decision."""


def load(path):
    with open(path, "r", encoding="utf-8") as fh:
        return json.load(fh)


def parse_pairs(items, what):
    """Parse `name=path` or `name=path,path` into {name: [path, ...]}."""
    out = {}
    for item in items or []:
        if "=" not in item:
            raise SelectionError("%s entry %r is not name=path" % (what, item))
        name, paths = item.split("=", 1)
        if not name:
            raise SelectionError("%s entry %r has no engine name"
                                 % (what, item))
        if name in out:
            raise SelectionError("%s engine %r declared twice" % (what, name))
        out[name] = [p for p in paths.split(",") if p]
    return out


def check_report(rep, path, expect_metric=None):
    """Refuse a report that cannot legally drive selection."""
    if rep.get("schema") != integrity.SCHEMA_REPORT:
        raise SelectionError("%s schema %r != %r"
                             % (path, rep.get("schema"),
                                integrity.SCHEMA_REPORT))
    if rep.get("split") != SELECTION_SPLIT:
        raise SelectionError(
            "%s split is %r; only the selection split may drive selection"
            % (path, rep.get("split")))
    if rep.get("selection_eligible") is not True:
        raise SelectionError("%s is not stamped selection_eligible" % path)
    metric = rep.get("metric")
    if metric not in METRICS:
        raise SelectionError("%s metric %r not in %s"
                             % (path, metric, list(METRICS)))
    if expect_metric is not None and metric != expect_metric:
        raise SelectionError("%s metric %r != expected %r"
                             % (path, metric, expect_metric))
    langs = rep.get("languages")
    if not isinstance(langs, list) or \
            len(langs) != integrity.FROZEN_N_LANGUAGES or \
            len(set(langs)) != len(langs):
        raise SelectionError(
            "%s panel is not the frozen %d languages (%r)"
            % (path, integrity.FROZEN_N_LANGUAGES,
               len(langs) if isinstance(langs, list) else langs))
    cells = rep.get("cells") or {}
    missing = [iso for iso in langs if iso not in cells]
    if missing:
        raise SelectionError("%s is missing cells for %s"
                             % (path, missing[:5]))
    for iso in langs:
        if cells[iso].get("n") != integrity.N_PER_CELL:
            raise SelectionError(
                "%s cell %s has n=%r, the frozen contract is exactly %d"
                % (path, iso, cells[iso].get("n"), integrity.N_PER_CELL))
    if rep.get("policy_ok") is not True:
        raise SelectionError(
            "%s answered %r metric cases incompletely; metric cases never "
            "abstain under the frozen policy"
            % (path, (rep.get("policy") or {}).get("incomplete_metric_answers")))
    if not isinstance(rep.get("run"), dict):
        raise SelectionError("%s has no run identity block" % path)
    id_space = rep["run"].get("id_space")
    if id_space != integrity.ID_SPACE_SEALED:
        raise SelectionError(
            "%s reports id_space %r; only %r runs may drive selection "
            "(R9-02: sealed ids are mandatory)"
            % (path, id_space, integrity.ID_SPACE_SEALED))
    ident = integrity.model_identity(rep["run"].get("model"),
                                     rep["run"].get("revision"))
    if ident != rep["run"].get("model_identity"):
        raise SelectionError("%s run identity %r != model@revision %r"
                             % (path, rep["run"].get("model_identity"), ident))
    for field in ("corpus_digest", "panel_split_digest"):
        if not rep["run"].get(field):
            raise SelectionError("%s run identity has no %s" % (path, field))
    if not rep.get("corpus_digest") and not rep["run"].get("corpus_digest"):
        raise SelectionError("%s carries no corpus digest" % path)
    boot = rep.get("run", {}).get("abstention")
    if not isinstance(boot, dict) or boot.get("family") not in \
            integrity.FROZEN_ABSTENTION:
        raise SelectionError("%s carries no frozen abstention family" % path)
    return ident


def panel_identity(rep):
    run = rep["run"]
    return {"model_identity": run["model_identity"],
            "corpus_digest": run["corpus_digest"],
            "panel_split_digest": run["panel_split_digest"],
            "split": rep["split"],
            "abstention": run["abstention"]}


def panel_state(rep):
    """Counts for one metric report, as integers where the rule is exact."""
    cells = rep["cells"]
    n = sum(c["n"] for c in cells.values())
    hits = sum(c["precision_hits@1"] for c in cells.values())
    fab = sum(u["fabricated_nonempty"] for u in rep["unrelated"].values())
    incomplete = sum(c.get("incomplete_answers", 0) for c in cells.values())
    return {"n": n, "precision_hits": hits, "violations": n - hits,
            "fabricated": fab, "incomplete": incomplete,
            "macro_r3": rep["macro"]["recall@3_mean"],
            "macro_r5": rep["macro"]["recall@5_mean"]}


def rescore(run_path, report, corpus_root):
    """Re-derive a report's numbers from its bound run file (R10-08).

    The previous stage accepted any self-consistent `crow-u5-report/1` JSON:
    `check_report` verified shape, never a number, so a hand-written report
    with real digests and a fabricated macro produced a `WINNER`. This
    re-scores the sealed run through the same code the harness uses and
    refuses the report unless every gating figure reproduces.

    Returns the re-derived state dict. Raises SelectionError on any mismatch,
    including a missing run file, so a report without its run artifact cannot
    participate in a decision.
    """
    import harness  # local import: harness imports nothing from select_u6a

    if not run_path or not os.path.exists(run_path):
        raise SelectionError(
            "report %r has no bound run file (%r); a decision may only use "
            "numbers that can be re-derived (R10-08)"
            % (report.get("run", {}).get("path"), run_path))
    run_sha = integrity.sha256_file(run_path)
    claimed = (report.get("produced_by") or {}).get("run_file_sha256")
    if claimed and claimed != run_sha:
        raise SelectionError(
            "run file %s hashes to %s but the report records %s; the report "
            "does not describe this artifact (R10-08)"
            % (run_path, run_sha, claimed))

    import contextlib
    import io
    buf = io.StringIO()
    try:
        with contextlib.redirect_stdout(buf):
            harness.main(["--run", run_path, "--metric", report["metric"],
                          "--split", SELECTION_SPLIT,
                          "--corpus-root", corpus_root])
    except (integrity.IntegrityError, SystemExit) as exc:
        raise SelectionError(
            "cannot re-derive %s from %s: %s" % (report["metric"], run_path,
                                                 exc))
    fresh = json.loads(buf.getvalue())

    want_macro = report["macro"]["recall@3_mean"]
    have_macro = fresh["macro"]["recall@3_mean"]
    if abs(want_macro - have_macro) > 1e-12:
        raise SelectionError(
            "%s reports macro Recall@3 %.12f but its run file re-derives "
            "%.12f; the report is not evidence (R10-08)"
            % (run_path, want_macro, have_macro))
    want_hits = sum(c["precision_hits@1"] for c in report["cells"].values())
    have_hits = sum(c["precision_hits@1"] for c in fresh["cells"].values())
    if want_hits != have_hits:
        raise SelectionError(
            "%s reports %d precision hits but its run file re-derives %d "
            "(R10-08)" % (run_path, want_hits, have_hits))
    want_fab = sum(u["fabricated_nonempty"]
                   for u in report["unrelated"].values())
    have_fab = sum(u["fabricated_nonempty"] for u in fresh["unrelated"].values())
    if want_fab != have_fab:
        raise SelectionError(
            "%s reports %d fabricated probe answers but its run file "
            "re-derives %d (R10-08)" % (run_path, want_fab, have_fab))
    for field in ("model_identity", "corpus_digest", "panel_split_digest",
                  "artifact_digest"):
        if report["run"].get(field) != fresh["run"].get(field):
            raise SelectionError(
                "%s run identity field %s is %r but the run file says %r "
                "(R10-08)" % (run_path, field, report["run"].get(field),
                              fresh["run"].get(field)))
    return {"state": panel_state(fresh),
            "run_sha256": run_sha,
            "report_sha256": integrity.sha256_bytes(
                integrity.canonical_json_bytes(report)),
            "rescore": {"macro_recall@3": have_macro,
                        "precision_hits": have_hits,
                        "fabricated": have_fab}}


def gather(name, paths, latency, resolved, corpus_root=None):
    """Load one engine's two metric reports and its latency record."""
    reports = {}
    ident = None
    for path in paths:
        rep = load(path)
        rident = check_report(rep, path)
        if ident is not None and rident != ident:
            raise SelectionError(
                "%s files disagree on model@revision: %s vs %s"
                % (name, ident, rident))
        ident = rident
        metric = rep["metric"]
        if metric in reports:
            raise SelectionError("%s declares metric %r twice" % (name, metric))
        reports[metric] = rep
    if sorted(reports) != sorted(METRICS):
        raise SelectionError("%s must supply both paraphrase and cross "
                             "reports, got %s" % (name, sorted(reports)))
    a, b = panel_identity(reports["paraphrase"]), panel_identity(
        reports["cross"])
    for field in ("model_identity", "corpus_digest", "panel_split_digest",
                  "split"):
        if a[field] != b[field]:
            raise SelectionError(
                "%s paraphrase and cross reports disagree on %s" % (name,
                                                                     field))
    lat = latency.get(name) or {}
    p95 = lat.get("batch1_query_p95_ms", lat.get("batch1_pair_p95_ms"))
    provenance = {}
    states = {}
    if corpus_root is not None:
        for metric in METRICS:
            derived = rescore(reports[metric]["run"].get("path"),
                              reports[metric], corpus_root)
            states[metric] = derived["state"]
            provenance[metric] = {"run_sha256": derived["run_sha256"],
                                  "report_sha256": derived["report_sha256"],
                                  "bind": derived["rescore"]}
    else:
        states = {metric: panel_state(reports[metric]) for metric in METRICS}
    return {
        "name": name,
        "model_identity": ident,
        "identity": a,
        "reports": reports,
        "provenance": provenance,
        "paraphrase": states["paraphrase"],
        "cross": states["cross"],
        "p95_ms": p95,
        "package_bytes": lat.get("package_bytes"),
        "latency_record": bool(lat),
        "resolution": resolved.get(name),
    }


def legal(engine):
    """Step 1: legal, native-feasible candidates only."""
    res = engine["resolution"]
    if not res:
        return False, "no resolution record (license/size/hashes unresolved)"
    if res.get("error"):
        return False, "resolution failed: %s" % res["error"]
    if not res.get("license"):
        return False, "no declared license"
    total = res.get("total_bytes")
    if total is None:
        return False, "no artifact size"
    if total > ARTIFACT_BYTES_MAX:
        return False, "artifact %d bytes exceeds the 2 GiB ceiling" % total
    if not res.get("revision") or res.get("revision") != \
            engine["model_identity"].split("@", 1)[1]:
        return False, "resolution revision does not match model@revision"
    if not res.get("native_feasible"):
        return False, "native feasibility not established (%s)" % (
            res.get("native_feasible_reason") or "U6b spike absent")
    return True, "legal, licensed, sized, native-feasible"


def precision_gate(engine):
    """Step 2a: violation rate <= 2.5% per metric panel, zero fabrication."""
    reasons = []
    ok = True
    for metric in METRICS:
        st = engine[metric]
        if not integrity.precision_passes(st["violations"], st["n"]):
            ok = False
            reasons.append("%s violation rate %.4f > 0.025 (%d/%d)"
                           % (metric, st["violations"] / st["n"],
                              st["violations"], st["n"]))
        if st["fabricated"]:
            ok = False
            reasons.append("%s has %d fabricated nonempty unrelated results"
                           % (metric, st["fabricated"]))
        if st["incomplete"]:
            ok = False
            reasons.append("%s has %d incomplete metric answers"
                           % (metric, st["incomplete"]))
    return ok, reasons or ["precision and abstention clean"]


def package_gate(engine):
    """Step 2b: measured latency and package size inside the frozen ceilings."""
    reasons = []
    ok = True
    p95 = engine["p95_ms"]
    if p95 is None:
        ok = False
        reasons.append("no measured batch-1 p95 latency")
    elif p95 > P95_MS_MAX:
        ok = False
        reasons.append("batch-1 p95 %.1f ms > %.0f ms" % (p95, P95_MS_MAX))
    size = engine["package_bytes"] if engine["package_bytes"] is not None \
        else (engine["resolution"] or {}).get("total_bytes")
    if size is None:
        ok = False
        reasons.append("no package size")
    elif size > ARTIFACT_BYTES_MAX:
        ok = False
        reasons.append("package %d bytes > 2 GiB" % size)
    return ok, reasons or ["latency and package within ceilings"]


def margin_gate(engine, baseline, margin_pp):
    """Step 3: >= margin percentage points on both metric macro Recall@3."""
    ok = True
    reasons = []
    for metric in METRICS:
        delta_pp = 100.0 * (engine[metric]["macro_r3"] -
                            baseline[metric]["macro_r3"])
        # Exact boundary: delta_pp >= margin_pp, compared in thousandths.
        if round(delta_pp * 1000) < margin_pp * 1000:
            ok = False
            reasons.append("%s delta %.2f pp < %d pp"
                           % (metric, delta_pp, margin_pp))
        else:
            reasons.append("%s delta %.2f pp >= %d pp"
                           % (metric, delta_pp, margin_pp))
    return ok, reasons


def sort_key(engine):
    """Step 4 ordering: maximise mean macro R@3, then lower p95, then size."""
    mean_r3 = (engine["paraphrase"]["macro_r3"] +
               engine["cross"]["macro_r3"]) / 2.0
    p95 = engine["p95_ms"] if engine["p95_ms"] is not None else float("inf")
    size = engine["package_bytes"] if engine["package_bytes"] is not None \
        else float("inf")
    return (-mean_r3, p95, size, engine["name"])


def decision_digest(record):
    """Digest of a selection record's gating content.

    R10-10: `selection_report_sha` used to be checked for presence only, so
    "held-out is read once, after selection" was a claim rather than a
    control. This digest covers exactly the fields a held-out run has to
    follow: the verdict, the winner, the rule, the margins and each engine's
    identity and re-derived numbers. The recorded `inputs` block (report and
    run hashes) is deliberately excluded so re-hashing a record does not
    change it, and so the caller can recompute this value from the record it
    actually holds.
    """
    payload = {
        "schema": record.get("schema"),
        "split": record.get("split"),
        "rule": record.get("rule"),
        "verdict": record.get("verdict"),
        "winner": record.get("winner"),
        "advanced": record.get("advanced"),
        "margins_pp": record.get("margins_pp"),
        "oracle_baselines": (record.get("inputs") or {}).get(
            "oracle_baselines"),
        "engines": record.get("engines"),
    }
    return integrity.sha256_bytes(integrity.canonical_json_bytes(payload))


def _seal(record):
    record = dict(record)
    record.pop("decision_digest", None)
    record["decision_digest"] = decision_digest(record)
    return record


def verify_selection_digest(path_or_record):
    """Recompute a recorded selection digest and compare (R10-10).

    Accepts a path or an already-parsed record. Returns the record on
    success; raises SelectionError when the file has no digest or when the
    digest does not match the content it ships with.
    """
    record = (load(path_or_record) if isinstance(path_or_record, str)
              else path_or_record)
    claimed = record.get("decision_digest")
    if not claimed:
        raise SelectionError(
            "selection record has no decision_digest; a held-out run cannot "
            "bind to a decision that is not self-identifying (R10-10)")
    have = decision_digest(record)
    if have != claimed:
        raise SelectionError(
            "selection record digest %s does not match its content %s; the "
            "record was edited after the decision (R10-10)"
            % (claimed, have))
    return record


def verify_selection_report_sha(header, selection_path):
    """Compare a held-out run's quoted digest with a real selection record."""
    if not selection_path:
        raise SelectionError(
            "this header quotes selection_report_sha %r but no selection "
            "record was supplied; pass --selection-record so the claim can "
            "be checked instead of trusted (R10-10)"
            % (header.get("selection_report_sha"),))
    record = verify_selection_digest(selection_path)
    recorded = record.get("decision_digest")
    quoted = header.get("selection_report_sha")
    if quoted != recorded:
        raise SelectionError(
            "held-out header quotes selection_report_sha %r but the selection "
            "record digests to %r; the held-out run does not follow this "
            "decision (R10-10)" % (quoted, recorded))
    return record


def frozen_oracle_baselines(corpus_root):
    """Re-score every shipped oracle and freeze the best baseline per metric."""
    import harness

    root = os.path.join(corpus_root, "oracles")
    summary_path = os.path.join(root, "gauntlet_summary.json")
    summary = load(summary_path)
    if summary.get("verdict") != "PASS" or summary.get("failures"):
        raise SelectionError("frozen oracle gauntlet is not PASS")
    corpus_digest = integrity.corpus_content_digest(corpus_root)
    if summary.get("corpus_digest") != corpus_digest:
        raise SelectionError("oracle gauntlet belongs to another corpus digest")
    measured = {}
    for name, oracle in summary["oracles"].items():
        if oracle.get("class") not in ("content-free", "lexical"):
            raise SelectionError("unknown frozen oracle class: %s" % name)
        for metric in METRICS:
            if "status" in (summary["oracles"][name].get(
                    "%s/selection" % metric) or {}):
                if not (name == "langid" and metric == "paraphrase"):
                    raise SelectionError("unexpected skipped oracle baseline")
                continue
            run_path = os.path.join(root, "%s.selection.%s.jsonl"
                                    % (name, metric))
            run_sha = integrity.sha256_file(run_path)
            recorded = summary["oracles"][name]["%s/selection" % metric]
            if recorded.get("run_sha256") != run_sha:
                raise SelectionError("frozen oracle run digest mismatch: %s"
                                     % run_path)
            import contextlib
            import io
            buf = io.StringIO()
            try:
                with contextlib.redirect_stdout(buf):
                    harness.main(["--run", run_path, "--metric", metric,
                                  "--split", SELECTION_SPLIT,
                                  "--corpus-root", corpus_root])
            except (integrity.IntegrityError, SystemExit) as exc:
                raise SelectionError("cannot re-score frozen oracle %s: %s"
                                     % (run_path, exc))
            fresh = json.loads(buf.getvalue())
            macro = fresh["macro"]["recall@3_mean"]
            if abs(macro - recorded["macro_r3"]) > 1e-12:
                raise SelectionError("frozen oracle summary macro mismatch: %s"
                                     % run_path)
            old = measured.get(metric)
            if old is None or macro > old["macro_recall@3"]:
                measured[metric] = {"oracle": name, "macro_recall@3": macro,
                                    "run_sha256": run_sha}
    for name, oracle in summary["oracles"].items():
        if oracle.get("class") != "content-free":
            continue
        for split in integrity.SPLITS:
            for metric in METRICS:
                cell = oracle.get("%s/%s" % (metric, split)) or {}
                if "status" in cell:
                    if not (name == "langid" and metric == "paraphrase"):
                        raise SelectionError("unexpected skipped oracle cell")
                    continue
                if cell.get("macro_r3", 1.0) > 0.2018 or \
                        cell.get("worst_language_r3", 1.0) > 0.2979:
                    raise SelectionError("frozen content-free oracle is above "
                                         "its chance bound")
    return {"corpus_digest": corpus_digest,
            "summary_sha256": integrity.sha256_file(summary_path),
            "metrics": measured}


def oracle_gate(engine, baselines):
    """A candidate must strictly beat the best frozen oracle on both metrics."""
    if not isinstance(baselines, dict) or \
            set(baselines.get("metrics", {})) != set(METRICS):
        raise SelectionError("frozen oracle baselines are required (R10-01)")
    if not isinstance(baselines.get("summary_sha256"), str) or \
            not re.fullmatch(r"[0-9a-f]{64}", baselines["summary_sha256"]):
        raise SelectionError("frozen oracle summary digest is missing")
    if baselines.get("corpus_digest") != engine["identity"]["corpus_digest"]:
        raise SelectionError("frozen oracle baselines belong to another corpus")
    reasons = []
    passed = True
    for metric in METRICS:
        base = baselines["metrics"][metric]["macro_recall@3"]
        value = engine[metric]["macro_r3"]
        if value <= base:
            passed = False
            reasons.append("%s R@3 %.12f does not strictly beat frozen %s "
                           "oracle %.12f" % (metric, value,
                                             baselines["metrics"][metric]["oracle"],
                                             base))
        else:
            reasons.append("%s R@3 %.12f > frozen oracle %.12f"
                           % (metric, value, base))
    return passed, reasons


def decide(engines, require_baselines=True, oracle_baselines=None):
    """Apply the frozen rule. Returns a decision record with one verdict."""
    rows = {}
    identities = {}
    for name, eng in engines.items():
        ident = eng["model_identity"]
        if ident in identities:
            raise SelectionError(
                "engines %r and %r both claim %s: a duplicate or mixed "
                "revision cannot be ranked" % (identities[ident], name, ident))
        identities[ident] = name

    ref = None
    for name, eng in engines.items():
        ident = eng["identity"]
        if ref is None:
            ref = (name, ident)
            continue
        for field in ("corpus_digest", "panel_split_digest"):
            if ident[field] != ref[1][field]:
                raise SelectionError(
                    "%s and %s were scored against different %s values; "
                    "they are not comparable" % (ref[0], name, field))

    oracle_pass = {}
    oracle_reasons = {}
    for name, eng in engines.items():
        op, orr = oracle_gate(eng, oracle_baselines)
        oracle_pass[name] = op
        oracle_reasons[name] = orr

    if require_baselines:
        for needed in ("bge-m3", "production"):
            if needed not in engines:
                raise SelectionError(
                    "the rule needs a %r baseline report on the same split"
                    % needed)

    for name, eng in sorted(engines.items()):
        lg, lr = legal(eng)
        pg, pr = precision_gate(eng)
        kg, kr = package_gate(eng)
        reason = {"legal": lr, "precision": pr, "package": kr, "margins": [],
                  "oracle": oracle_reasons[name]}
        step3 = False
        if lg and pg and kg and require_baselines:
            m1, r1 = margin_gate(eng, engines["bge-m3"], MARGIN_BGE_PP)
            m2, r2 = margin_gate(eng, engines["production"], MARGIN_PROD_PP)
            reason["margins"] = r1 + r2
            step3 = m1 and m2
        elif not require_baselines:
            step3 = False
            reason["margins"] = ["no baselines supplied (exploratory only)"]
        passed = lg and pg and kg and step3 and oracle_pass[name]
        mean_r3 = (eng["paraphrase"]["macro_r3"] +
                   eng["cross"]["macro_r3"]) / 2.0
        rows[name] = {
            "model_identity": eng["model_identity"],
            "paraphrase_macro_recall@3": eng["paraphrase"]["macro_r3"],
            "cross_macro_recall@3": eng["cross"]["macro_r3"],
            "mean_macro_recall@3": mean_r3,
            "paraphrase_violation_rate": (eng["paraphrase"]["violations"] /
                                          eng["paraphrase"]["n"]),
            "cross_violation_rate": (eng["cross"]["violations"] /
                                     eng["cross"]["n"]),
            "fabricated_nonempty": (eng["paraphrase"]["fabricated"] +
                                    eng["cross"]["fabricated"]),
            "incomplete_answers": (eng["paraphrase"]["incomplete"] +
                                   eng["cross"]["incomplete"]),
            "p95_ms": eng["p95_ms"],
            "package_bytes": eng["package_bytes"],
            "legal": lg, "precision_pass": pg, "package_pass": kg,
            "margin_pass": step3,
            "oracle_pass": oracle_pass[name],
            "eligible": passed,
            "reasons": reason,
        }

    inputs = {"oracle_baselines": oracle_baselines}
    for name, eng in engines.items():
        for metric in METRICS:
            prov = (eng.get("provenance") or {}).get(metric) or {}
            inputs["%s/%s" % (name, metric)] = {
                "report_sha256": prov.get("report_sha256"),
                "run_sha256": prov.get("run_sha256"),
                "bound": bool(prov.get("run_sha256")),
            }

    eligible = [n for n, r in rows.items() if r["eligible"]]
    if not eligible:
        return _seal({
            "schema": integrity.SCHEMA_SELECTION,
            "split": SELECTION_SPLIT,
            "rule": "lexicographic-v3",
            "verdict": "NO_CANDIDATE",
            "winner": None,
            "advanced": [],
            "engines": rows,
            "margins_pp": {"over_bge_m3": MARGIN_BGE_PP,
                           "over_production": MARGIN_PROD_PP},
            "inputs": inputs,
            "note": "no candidate passed all four steps; semantic completion "
                    "remains UNMET and research continues",
        })
    eligible.sort(key=lambda n: sort_key(engines[n]))
    top = rows[eligible[0]]
    tied = [n for n in eligible
            if sort_key(engines[n])[:3] == sort_key(engines[eligible[0]])[:3]]
    verdict = "WINNER" if len(tied) == 1 else "TIE_UNRESOLVED"
    return _seal({
        "schema": integrity.SCHEMA_SELECTION,
        "split": SELECTION_SPLIT,
        "rule": "lexicographic-v3",
        "verdict": verdict,
        "winner": eligible[0] if verdict == "WINNER" else None,
        "advanced": [eligible[0]] if verdict == "WINNER" else [],
        "tied": tied if verdict != "WINNER" else [],
        "engines": rows,
        "margins_pp": {"over_bge_m3": MARGIN_BGE_PP,
                       "over_production": MARGIN_PROD_PP},
        "inputs": inputs,
        "note": ("exactly one candidate advances to held-out QA"
                 if verdict == "WINNER"
                 else "the frozen tiebreaks did not separate the leaders; "
                      "no silent tiebreak is applied"),
    })


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--reports", nargs="+", required=True,
                    help="engine=para.json,cross.json (repeatable)")
    ap.add_argument("--latency", nargs="*", default=[],
                    help="engine=lat.json (repeatable)")
    ap.add_argument("--resolved", default=None,
                    help="resolve_models.py output; required for legality")
    ap.add_argument("--allow-missing-baselines", action="store_true",
                    help="exploratory table only; never yields a winner")
    ap.add_argument("--corpus-root", default=integrity.DEFAULT_CORPUS_ROOT,
                    help="the corpus the reports claim; their run files are "
                         "re-scored against it (R10-08)")
    ap.add_argument("--require-bound", action="store_true",
                    help="refuse any report whose run file cannot be "
                         "re-scored; implied whenever --json-out is used")
    ap.add_argument("--json-out", default=None)
    args = ap.parse_args(argv)

    report_paths = parse_pairs(args.reports, "--reports")
    latency_paths = parse_pairs(args.latency, "--latency")
    latency = {name: load(paths[0]) for name, paths in latency_paths.items()
               if paths}
    resolved = {}
    if args.resolved:
        for entry in load(args.resolved):
            if entry.get("label") and "repo" in entry:
                resolved[entry["label"]] = entry
    # Re-scoring is not optional when a decision is written out: a decision
    # record is the artifact a later audit reads, so its inputs must be
    # re-derivable. `--allow-missing-baselines` stays exploratory and is
    # refused together with --json-out.
    bound = bool(args.json_out) or args.require_bound
    if bound and args.allow_missing_baselines:
        raise SystemExit(
            "--allow-missing-baselines is an exploratory table; it may not "
            "write a decision record")
    engines = {name: gather(name, paths, latency, resolved,
                            corpus_root=args.corpus_root if bound else None)
               for name, paths in report_paths.items()}
    oracle_baselines = frozen_oracle_baselines(args.corpus_root)
    decision = decide(engines,
                      require_baselines=not args.allow_missing_baselines,
                      oracle_baselines=oracle_baselines)
    text = json.dumps(decision, ensure_ascii=False, indent=2, sort_keys=True)
    print(text)
    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as fh:
            fh.write(text + "\n")
    return 0 if decision["verdict"] != "NO_CANDIDATE" else 3


if __name__ == "__main__":
    sys.exit(main())