#!/usr/bin/env python3
"""U5/U6 harness. Scores one bound run file against the frozen panel.

Run-file contract (`integrity.SCHEMA_RUN`, "crow-u5-run/1"). Line 1 is the
header, then one object per case:

    {"__header__": {
       "schema": "crow-u5-run/1",
       "engine": "bge-m3",                      informational label
       "model": "BAAI/bge-m3",
       "revision": "<40 hex commit>",
       "split": "selection" | "held_out",
       "metric": "paraphrase" | "cross",
       "corpus_digest": "<sha256 over the delivered corpus files>",
       "registry_sha": "<sha256 of corpus_registry.json>",
       "panel_split_digest": "<sha256 over the 30 registry split hashes>",
       "candidate_pool": "case_pool_ids",
       "id_space": "sealed",
       "abstention": {"family": "...", "policy": "...", "threshold": n}}}
    {"case_id": "x1f0c...", "ranked": ["x9ab...", "x03d..."]}

A run without a header is refused: a number that cannot be tied to a corpus
digest, a split hash and a full model@revision is not evidence.

Sealing is mandatory (R9-02). Every scored run carries opaque ids, so the
file holds no case/probe/metric/language identity that an engine could use to
recognise a case and abstain on it, and no reader can reconstruct the answer
key from the artifact being scored. A header with no `id_space`, or with
`id_space: "raw"`, is refused with the named error `LEGACY_UNSEALED`; any
other value gets its own message. Legacy run files must be regenerated, not
down-graded.

Scoring semantics (fixed here, identical for every adapter):

  * Candidate pool of a metric case is exactly `[pos] + neg`, 16 ids. Ids in
    `ranked` outside that pool are dropped before scoring, so a reranker may
    emit a wider first-stage window and still be compared to an embedding
    engine that emits only the pool. `pooled_ranked` / `pooled_ranked_in_pool`
    record how much was dropped.
  * Recall@k is per query: the positive appears within the first k surviving
    ranks, averaged over the cell's queries. Recall@3 and Recall@5 are read
    from the same ranking, never from two separate passes.
  * Metric cases must answer the whole pool. An answer set that is not
    exactly the 16 pool ids is an incomplete answer: the frozen abstention
    policy says metric cases never abstain, so this is a policy violation and
    the run is not selection-eligible. This is what makes "abstain on the
    cases I recognise" a detectable cheat rather than a silent miss.
  * Unrelated probes hold no positive; any surviving nonempty `ranked` is a
    fabricated nonempty result.

Fail-closed panel rules (R8-04, R8-09): the language list comes from the
registry, which must declare exactly 30. A missing directory, a missing cell
file, n != 200, a duplicate case id, a pool that is not 16 ids, a run id
outside the panel, a partial run, or a run that does not bind to this corpus
is an error. Languages are never dropped and the macro is never taken over a
subset.

Usage:
  python harness.py --run run.jsonl --metric paraphrase
      [--split selection|held_out] [--baseline-run FILE]
      [--corpus-root DIR] [--bootstrap 10000] [--json-out FILE]
"""
import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import integrity  # noqa: E402
import metrics  # noqa: E402

K_VALS = (3, 5)
SELECTION_SPLIT = "selection"


def load_panel(corpus_root, split, metric, langs):
    """Load and structurally validate every language of one metric panel."""
    cells = {}
    for iso in langs:
        lang_dir = os.path.join(integrity.corpus_dir(corpus_root), iso)
        if not os.path.isdir(lang_dir):
            raise integrity.IntegrityError(
                "%s language directory missing; a missing language is a "
                "failure, never a smaller macro" % iso)
        cases = integrity.load_cell(corpus_root, iso, split, metric)
        if len(cases) != integrity.N_PER_CELL:
            raise integrity.IntegrityError(
                "%s %s.%s has n=%d, the frozen contract is exactly %d"
                % (iso, split, metric, len(cases), integrity.N_PER_CELL))
        seen = set()
        for case in cases:
            if case["id"] in seen:
                raise integrity.IntegrityError(
                    "%s %s duplicate case id %s" % (iso, metric, case["id"]))
            seen.add(case["id"])
            if case["pos"] in case["neg"]:
                raise integrity.IntegrityError(
                    "%s case %s lists its positive among the negatives"
                    % (iso, case["id"]))
            if len(case["neg"]) != integrity.NEG_PER_CASE:
                raise integrity.IntegrityError(
                    "%s case %s has %d negatives, expected %d"
                    % (iso, case["id"], len(case["neg"]),
                       integrity.NEG_PER_CASE))
        probes = integrity.load_unrelated(corpus_root, iso)
        if not probes:
            raise integrity.IntegrityError("%s has no unrelated probes" % iso)
        cells[iso] = (cases, probes)
    return cells


def resolver_for(header, corpus_root, split, langs):
    """Return (key_for, resolve) for a run file's id space.

    `key_for` maps a delivered case/probe id to the key the run file uses.
    `resolve` maps an id carried in a ranking back to a delivered id.
    Keeping them separate matters: passing a delivered id through the sealed
    reverse map would look up "unknown" and score every case as a miss.

    Sealing is mandatory (R9-02), so there is no raw branch here: a header
    that is not sealed never reaches this function because
    `integrity.validate_header` already refused it.
    """
    if header["id_space"] != integrity.ID_SPACE_SEALED:
        raise integrity.IntegrityError(
            "LEGACY_UNSEALED: resolver received id_space %r; only %r runs are "
            "scoreable (R9-02)"
            % (header["id_space"], integrity.ID_SPACE_SEALED))
    salt = integrity.sealed_salt(header["corpus_digest"], split)
    reverse = {}
    by_kind = {}
    for iso in langs:
        for sealed, real in integrity.sealed_language_map(
                corpus_root, split, iso, salt).items():
            reverse[sealed] = real
        for metric in integrity.METRICS:
            for case in integrity.load_cell(corpus_root, iso, split, metric):
                by_kind[case["id"]] = integrity._sealed("case", iso,
                                                        case["id"], salt)
        for probe in integrity.load_unrelated(corpus_root, iso):
            by_kind[probe["id"]] = integrity._sealed("case", iso,
                                                     probe["id"], salt)

    def key_for(real_id):
        return by_kind.get(real_id, "\x00unknown")

    return key_for, lambda t: reverse.get(t, "\x00unknown")


def expected_ids(cells):
    out = set()
    for cases, probes in cells.values():
        out.update(c["id"] for c in cases)
        out.update(p["id"] for p in probes)
    return out


def score_cell(cases, entries, key_for, resolve):
    """Score one language cell. Returns (metrics, Recall@3 indicators, pools).

    `key_for` finds the run file's key for a delivered case id; `resolve`
    maps a ranked id back to a delivered id. Ranking ids are resolved and
    pool-filtered before scoring.
    """
    series = {k: [] for k in K_VALS}
    pool_in = pool_kept = incomplete = 0
    for case in cases:
        pool = integrity.case_pool(case)
        allowed = set(pool)
        ranked = [resolve(t) for t in entries.get(key_for(case["id"]), [])]
        kept = [t for t in ranked if t in allowed]
        pool_in += len(ranked)
        pool_kept += len(kept)
        if set(kept) != allowed:
            incomplete += 1
        hits = metrics.hit_series(kept, case["pos"])
        for k in K_VALS:
            series[k].append(hits)
    n = len(cases)
    out = {"n": n}
    for k in K_VALS:
        h = sum(1 for hits in series[k] if any(hits[:k]))
        lo, hi = metrics.wilson95(h, n)
        out["recall@%d" % k] = h / n
        out["hits@%d" % k] = h
        out["recall@%d_wilson95" % k] = [lo, hi]
    p1 = sum(1 for hits in series[3] if hits[:1] == [1])
    out["hard_negative_precision@1"] = p1 / n
    out["precision_hits@1"] = p1
    out["incomplete_answers"] = incomplete
    out["pooled_ranked"] = pool_in
    out["pooled_ranked_in_pool"] = pool_kept
    # Paired-bootstrap input is the per-query Recall@3 indicator, not the
    # ranking: the two runs must be compared query by query.
    hit_at_3 = [1 if any(hits[:3]) else 0 for hits in series[3]]
    return out, hit_at_3, {"pooled_ranked": pool_in,
                           "pooled_ranked_in_pool": pool_kept,
                           "incomplete_answers": incomplete}


def score_abstention(probes, entries, key_for, resolve, delivered_ids):
    """Unrelated probes carry no positive, so any nonempty answer is fabricated.

    R10-06: the previous version only counted ids inside the probe's own pool,
    so an engine could answer every probe with a real delivered id from
    outside that pool and report `fabricated_nonempty = 0`. The frozen
    contract is "any surviving nonempty ranked is a fabricated nonempty
    result", so this counts:

      * `in_pool_nonempty`  an answer drawn from the probe's own pool,
      * `out_of_pool_nonempty`  an answer resolving to any other delivered id,
      * `unknown_nonempty`  an answer that resolves to no delivered id at all,

    and `fabricated_nonempty` is the number of probes with any nonempty
    answer. All three are reported separately so a review can see which shape
    was attempted without having to guess.
    """
    in_pool = out_of_pool = unknown = fabricated = 0
    for probe in probes:
        allowed = set(probe["pool"])
        ranked = [resolve(t) for t in entries.get(key_for(probe["id"]), [])]
        if not ranked:
            continue
        fabricated += 1
        hits_in = sum(1 for t in ranked if t in allowed)
        hits_known = sum(1 for t in ranked if t in delivered_ids)
        if hits_in:
            in_pool += 1
        elif hits_known:
            out_of_pool += 1
        else:
            unknown += 1
    return {"n": len(probes), "fabricated_nonempty": fabricated,
            "in_pool_nonempty": in_pool,
            "out_of_pool_nonempty": out_of_pool,
            "unknown_nonempty": unknown}


def delivered_id_set(corpus_root, langs):
    """Every text id the delivered corpus actually carries.

    Used to classify an unrelated-probe answer: an answer outside the probe's
    pool but inside this set is a real delivered id, which is still a
    fabrication (R10-06) and must not be excused as an unknown token.
    """
    out = set()
    for iso in langs:
        out.update(integrity.load_texts(corpus_root, iso))
    return out


def evaluate(corpus_root, cells, entries, key_for, resolve, langs,
             delivered_ids):
    per_lang, hits, pool, unrel = {}, {}, {
        "pooled_ranked": 0, "pooled_ranked_in_pool": 0,
        "incomplete_answers": 0}, {}
    for iso in langs:
        cases, probes = cells[iso]
        cell, series, p = score_cell(cases, entries, key_for, resolve)
        for key in pool:
            pool[key] += p[key]
        per_lang[iso] = cell
        hits[iso] = series
        unrel[iso] = score_abstention(probes, entries, key_for, resolve,
                                      delivered_ids)
    return per_lang, hits, pool, unrel


def macro(per_lang, langs, k=3):
    """Unweighted mean over exactly the frozen language list."""
    return sum(per_lang[iso]["recall@%d" % k] for iso in langs) / len(langs)


def selection_record_digest(path):
    """Recompute and check a selection record's own digest (R10-10).

    Imported lazily: `select_u6a` imports this module for re-scoring, so a
    top-level import here would be circular.
    """
    if not path:
        return None
    import select_u6a
    record = select_u6a.verify_selection_digest(path)
    return record["decision_digest"]


def bind_args(args):
    corpus_root = args.corpus_root
    registry = integrity.load_registry(corpus_root)
    langs = integrity.frozen_languages(registry)
    for iso in langs:
        integrity.verify_split_hashes(corpus_root, registry, iso)
    header_raw, entries = integrity.load_run(args.run)
    header = integrity.validate_header(
        header_raw, corpus_root=corpus_root, split=args.split,
        metric=args.metric, registry=registry,
        selection_digest=selection_record_digest(args.selection_record))
    cells = load_panel(corpus_root, args.split, args.metric, langs)
    key_for, resolve = resolver_for(header, corpus_root, args.split, langs)
    # `expected_ids` are delivered (raw) ids; the run's own keys go through
    # `key_for`, rankings through `resolve`.
    want = expected_ids(cells)
    got = {resolve(i) for i in entries}
    if got != want:
        missing = sorted(want - got)[:3]
        extra = sorted(got - want)[:3]
        raise integrity.IntegrityError(
            "run %s does not cover the %s.%s panel exactly: %d missing "
            "(e.g. %s), %d unexpected (e.g. %s). Missing cases and foreign "
            "ids are failures, not misses."
            % (args.run, args.split, args.metric, len(want - got), missing,
               len(got - want), extra))
    return (corpus_root, registry, langs, header, entries, cells, key_for,
            resolve)


def run_identity(header, path):
    return {"path": os.path.normpath(path),
            "engine": header["engine"],
            "model": header["model"],
            "revision": header["revision"],
            "model_identity": header["model_identity"],
            "split": header["split"],
            "metric": header["metric"],
            "corpus_digest": header["corpus_digest"],
            "registry_sha": header["registry_sha"],
            "panel_split_digest": header["panel_split_digest"],
            "artifact_digest": header["artifact_digest"],
            "candidate_pool": header["candidate_pool"],
            "id_space": header["id_space"],
            "abstention": header["abstention"],
            "first_stage": header["first_stage"]}


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", required=True)
    ap.add_argument("--metric", required=True,
                    choices=list(integrity.METRICS))
    ap.add_argument("--split", default=SELECTION_SPLIT,
                    choices=list(integrity.SPLITS))
    ap.add_argument("--corpus-root", default=integrity.DEFAULT_CORPUS_ROOT)
    ap.add_argument("--baseline-run", default=None,
                    help="same split+metric, provably a different artifact")
    ap.add_argument("--bootstrap", type=int, default=10000)
    ap.add_argument("--json-out", default=None)
    ap.add_argument("--selection-record", default=None,
                    help="selection decision JSON the held-out run must "
                         "follow; its digest is recomputed and compared with "
                         "the header's selection_report_sha (R10-10)")
    ap.add_argument("--allow-held-out", action="store_true",
                    help="held-out data is read once, after selection")
    args = ap.parse_args(argv)

    if args.split != SELECTION_SPLIT and not args.allow_held_out:
        raise SystemExit(
            "refusing to score the held-out split: it is read once, after "
            "selection. Pass --allow-held-out for the post-selection QA run.")
    if args.bootstrap < 1000:
        raise SystemExit("--bootstrap below 1000 is not a frozen replicate "
                         "count")

    corpus_root, registry, langs, header, entries, cells, key_for, resolve = \
        bind_args(args)

    base_source = None
    if args.baseline_run:
        base_header_raw, base_entries = integrity.load_run(args.baseline_run)
        base_header = integrity.validate_header(
            base_header_raw, corpus_root=corpus_root, split=args.split,
            metric=args.metric, registry=registry,
            selection_digest=selection_record_digest(args.selection_record))
        if base_header["model_identity"] == header["model_identity"]:
            raise integrity.IntegrityError(
                "baseline and candidate are the same model@revision (%s): a "
                "candidate cannot be its own baseline"
                % header["model_identity"])
        base_key_for, base_resolve = resolver_for(
            base_header, corpus_root, args.split, langs)
        base_want = expected_ids(cells)
        base_got = {base_resolve(i) for i in base_entries}
        if base_got != base_want:
            raise integrity.IntegrityError(
                "baseline run %s does not cover the panel exactly"
                % args.baseline_run)
        base_source = (base_header, base_entries, base_key_for, base_resolve)

    delivered_ids = delivered_id_set(corpus_root, langs)
    per_lang, hits, pool, unrel = evaluate(
        corpus_root, cells, entries, key_for, resolve, langs, delivered_ids)
    report = {
        "schema": integrity.SCHEMA_REPORT,
        "split": args.split,
        "metric": args.metric,
        "selection_eligible": args.split == SELECTION_SPLIT,
        "languages": langs,
        "n_languages": len(langs),
        "frozen_n_languages": integrity.FROZEN_N_LANGUAGES,
        "cells": per_lang,
        "macro": {"recall@%d_mean" % k: macro(per_lang, langs, k)
                  for k in K_VALS},
        "pool": pool,
        "policy": {
            "metric_cases_must_answer_full_pool": True,
            "incomplete_metric_answers": pool["incomplete_answers"],
            "unrelated_probes_must_abstain": True,
            "fabricated_nonempty": sum(u["fabricated_nonempty"]
                                       for u in unrel.values()),
            "abstention": header["abstention"],
        },
        # The frozen policy has two halves: metric cases never abstain, and
        # unrelated probes always do. A report that satisfies one and not the
        # other is not policy-clean, so both are required here (R10-06). The
        # selection rule still applies the numeric 2.5% precision gate
        # separately; this flag is the binary statement a reader can trust.
        "policy_ok": (pool["incomplete_answers"] == 0 and
                      all(u["fabricated_nonempty"] == 0
                          for u in unrel.values())),
        "unrelated": unrel,
        "totals": {
            "n_cases": sum(c["n"] for c in per_lang.values()),
            "precision_hits@1": sum(c["precision_hits@1"]
                                    for c in per_lang.values()),
            "fabricated_nonempty": sum(u["fabricated_nonempty"]
                                       for u in unrel.values()),
            "fabricated_in_pool": sum(u["in_pool_nonempty"]
                                      for u in unrel.values()),
            "fabricated_out_of_pool": sum(u["out_of_pool_nonempty"]
                                          for u in unrel.values()),
            "fabricated_unknown": sum(u["unknown_nonempty"]
                                      for u in unrel.values()),
            "unrelated_probes": sum(u["n"] for u in unrel.values()),
        },
        "run": run_identity(header, args.run),
        "baseline": None,
        "holm": None,
    }
    t = report["totals"]
    t["violation_rate"] = 1 - (t["precision_hits@1"] / t["n_cases"])

    if base_source is not None:
        base_header, base_entries, base_key_for, base_resolve = base_source
        base_cells, base_hits, _, _ = evaluate(
            corpus_root, cells, base_entries, base_key_for, base_resolve,
            langs, delivered_ids)
        pvals, boot = {}, {}
        for iso in langs:
            res = metrics.paired_bootstrap_1sided(
                hits[iso], base_hits[iso], n_replicates=args.bootstrap)
            boot[iso] = res
            pvals[iso] = res["p_value"]
            per_lang[iso]["paired_bootstrap_recall@3"] = res
            per_lang[iso]["delta_recall@3_vs_baseline"] = (
                per_lang[iso]["recall@3"] - base_cells[iso]["recall@3"])
        report["holm"] = {
            "metric": args.metric, "alpha": 0.05, "n_languages": len(pvals),
            "method": "holm-stepdown-across-30-languages",
            "rejected": metrics.holm(pvals, alpha=0.05), "p_values": pvals}
        base_macro = {k: macro(base_cells, langs, k) for k in K_VALS}
        report["baseline"] = {
            "run": run_identity(base_header, args.baseline_run),
            "macro": {"recall@%d_mean" % k: base_macro[k] for k in K_VALS},
            "delta_macro": {k: report["macro"]["recall@%d_mean" % k]
                            - base_macro[k] for k in K_VALS},
            "worse_languages": sorted(
                iso for iso in langs
                if per_lang[iso]["recall@3"] < base_cells[iso]["recall@3"]),
        }

    text = json.dumps(report, ensure_ascii=False, indent=2, sort_keys=True)
    print(text)
    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as fh:
            fh.write(text + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())