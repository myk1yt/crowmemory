#!/usr/bin/env python3
"""Nonsemantic oracle gauntlet for the U5 GAHS corpus (R10-01 / O1-O12).

Builds every content-free oracle as a REAL sealed run file (R9-02) and
scores it through the production harness on BOTH splits, so the numbers are
the same artefacts a model run would produce. Chance over a 16-id pool:
R@1 = 1/16 = 0.0625, R@3 = 3/16 = 0.1875.

Content-free oracles (sid/tid order, length, link degree, language,
position) must stay within the frozen chance-derived bounds (GLM):
    panel macro R@3 <= 0.2018, panel macro R@1 <= 0.0713,
    worst-language R@3 <= 0.2979, split-parity accuracy <= 0.5183.
Lexical baselines (word Jaccard, char 4-gram Jaccard) are meaningful
retrieval baselines: recorded WITHOUT a chance ceiling, exported for
selector baseline enforcement (a candidate must strictly beat them on both
metrics — harness owner integrates in select_u6a.py).

Outputs:
  * <out>/: every oracle run file + harness report (regenerable evidence)
  * <fixtures>/universal/oracles/: gauntlet_summary.json plus every frozen
    oracle baseline run (content-free and lexical), MANIFEST-pinned
Deterministic and stdlib-only (no models, no downloads).
"""
import argparse
import contextlib
import hashlib
import io
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_u5_corpus as gahs  # noqa: E402
import harness  # noqa: E402
import integrity  # noqa: E402
import select_u6a  # noqa: E402

REPO_ROOT = os.path.dirname(os.path.dirname(
    os.path.dirname(os.path.abspath(__file__))))
DEFAULT_CORPUS = os.path.join(REPO_ROOT, "native_tests", "fixtures",
                              "universal")
DEFAULT_OUT = os.path.join(REPO_ROOT, "scratch", "u5_oracles")
DEFAULT_EXPORTS = os.path.join(REPO_ROOT, "scratch", "u5_tatoeba")

PANEL_MACRO_R3_MAX = 0.2018      # pooled per metric (both splits, n=12,000)
PANEL_MACRO_R1_MAX = 0.0713     # pooled per metric (both splits, n=12,000)
CELL_MICRO_R3_MAX = 0.2077      # per metric x split cell (n=6,000)
CELL_MICRO_R1_MAX = 0.0750      # per metric x split cell (n=6,000)
WORST_LANG_R3_MAX = 0.2979      # per language cell (n=200)
SPLIT_PARITY_MAX = 0.5183       # classifier accuracy (n=12,000)
BANDED = {"descsid", "ascsid", "desctid", "asctid", "lenclosest",
          "lenlongest", "lenshortest", "degasc", "degdesc", "langid",
          "position", "sidclosest", "lenratio"}
SHIPPED = ("descsid", "ascsid", "desctid", "asctid", "position",
           "lenclosest", "lenlongest", "lenshortest", "degasc", "degdesc",
           "langid", "wordjac", "char4g")


def jdump(obj):
    return (json.dumps(obj, ensure_ascii=False, sort_keys=True,
                       separators=(",", ":")) + "\n").encode("utf-8")


def sha_text(s):
    return hashlib.sha256(s.encode("utf-8")).hexdigest()


def oracle_rank(name, case, texts, tid_sid, deg):
    """Return pool ids ordered by the oracle's nonsemantic key."""
    pool = integrity.case_pool(case)
    lens = {t: len(texts[t]) for t in pool}
    lq = len(texts[case["q"]])
    sids = {t: int(tid_sid[t]) for t in pool}

    def tid_key(t):
        return t

    if name == "descsid":
        return sorted(pool, key=lambda t: (-sids[t], t))
    if name == "ascsid":
        return sorted(pool, key=lambda t: (sids[t], t))
    if name == "desctid":
        return sorted(pool, key=lambda t: (texts[t], t), reverse=True)
    if name == "asctid":
        return sorted(pool, key=lambda t: (texts[t], t))
    if name == "position":
        order = {t: i for i, t in enumerate(texts)}
        return sorted(pool, key=lambda t: order[t])
    if name == "lenclosest":
        return sorted(pool, key=lambda t: (abs(lens[t] - lq), t))
    if name == "lenlongest":
        return sorted(pool, key=lambda t: (-lens[t], t))
    if name == "lenshortest":
        return sorted(pool, key=lambda t: (lens[t], t))
    if name == "degasc":
        return sorted(pool, key=lambda t: (deg.get(sids[t], 0), t))
    if name == "degdesc":
        return sorted(pool, key=lambda t: (-deg.get(sids[t], 0), t))
    if name == "sidclosest":
        query_sid = int(tid_sid[case["q"]])
        return sorted(pool, key=lambda t: (abs(sids[t] - query_sid), t))
    if name == "lenratio":
        return sorted(pool, key=lambda t: (
            abs(lens[t] - lq) / max(lq, 1), t))
    if name == "langid":
        # candidate-language identity is constant inside every U5 pool
        # (cross: all-English; paraphrase: all same-language) -> ties only
        return sorted(pool, key=tid_key)
    if name == "wordjac":
        wq = frozenset(texts[case["q"]].casefold().split())

        def wj(t):
            wt = frozenset(texts[t].casefold().split())
            return -len(wq & wt) / max(len(wq | wt), 1)
        return sorted(pool, key=lambda t: (wj(t), t))
    if name == "char4g":
        gq = gahs.grams(texts[case["q"]])

        def cj(t):
            gt = gahs.grams(texts[t])
            return -len(gq & gt) / max(len(gq | gt), 1)
        return sorted(pool, key=lambda t: (cj(t), t))
    raise ValueError("unknown oracle %s" % name)


def build_run(name, corpus_root, split, metric, lang_data, deg, out_path,
              selection_digest=None):
    corpus_digest = integrity.corpus_content_digest(corpus_root)
    registry = integrity.load_registry(corpus_root)
    langs = integrity.frozen_languages(registry)
    pspd = integrity.panel_split_digest(registry, split, langs)
    rev = sha_text("oracle|%s|%s" % (name, corpus_digest))[:40]
    artifact = sha_text("oracle-artifact|%s|%s" % (name, corpus_digest))
    fields = dict(
        engine="oracle/%s" % name,
        model="oracle/%s" % name,
        revision=rev,
        split=split,
        metric=metric,
        corpus_digest=corpus_digest,
        registry_sha=integrity.registry_sha(corpus_root),
        panel_split_digest=pspd,
        artifact_digest=artifact,
        abstention={"family": "static-embedding",
                    "policy": "top1-cosine<0.5", "threshold": 0.5},
        first_stage="oracle-%s" % name,
    )
    if split == "held_out":
        # R10-10: held-out runs must follow a real, digested decision record
        fields["selection_report_sha"] = selection_digest
    header = integrity.run_header(**fields)
    n_entries = 0
    with open(out_path, "w", encoding="utf-8") as fh:
        fh.write(json.dumps(header, ensure_ascii=False,
                            separators=(",", ":")) + "\n")
        for iso in langs:
            texts, tid_sid, cases, probes = lang_data[iso]
            emit = integrity.sealed_emitter(corpus_root, split, iso,
                                            corpus_digest)
            for c in cases[(split, metric)]:
                ranked = [emit(t) for t in oracle_rank(name, c, texts,
                                                       tid_sid, deg)]
                fh.write(json.dumps(
                    {"case_id": emit(c["id"]), "ranked": ranked},
                    ensure_ascii=False, separators=(",", ":")) + "\n")
                n_entries += 1
            for p in probes:
                fh.write(json.dumps(
                    {"case_id": emit(p["id"]), "ranked": []},
                    ensure_ascii=False, separators=(",", ":")) + "\n")
                n_entries += 1
    return n_entries


def score_run(run_path, metric, split, corpus_root, rep_path,
              selection_record=None):
    buf = io.StringIO()
    argv = ["--run", run_path, "--metric", metric, "--split", split,
            "--corpus-root", corpus_root, "--json-out", rep_path]
    if split == "held_out":
        argv += ["--allow-held-out", "--selection-record", selection_record]
    with contextlib.redirect_stdout(buf):
        harness.main(argv)
    with open(rep_path, "r", encoding="utf-8") as fh:
        rep = json.load(fh)
    macro_r3 = rep["macro"]["recall@3_mean"]
    macro_r5 = rep["macro"]["recall@5_mean"]
    t = rep["totals"]
    r1 = t["precision_hits@1"] / t["n_cases"]
    worst_r3 = min(c["recall@3"] for c in rep["cells"].values())
    worst_lang = min(rep["cells"], key=lambda iso: rep["cells"][iso]["recall@3"])
    return {"macro_r3": macro_r3, "macro_r5": macro_r5, "macro_r1": r1,
            "worst_language": worst_lang, "worst_language_r3": worst_r3,
            "fabricated_nonempty": t["fabricated_nonempty"],
            "incomplete_answers": rep["pool"]["incomplete_answers"],
            "policy_ok": rep["policy_ok"]}


def ship_gauntlet(summary, out_dir, corpus_root, skip_repin=False):
    """Ship oracle runs + summary into the fixtures tree and re-pin MANIFEST.

    Gated on verdict PASS (u5-v4-remedy-pick): a failed gauntlet must never
    mutate shipped frozen baselines or the frozen MANIFEST. On PASS every
    oracle run is copied into <corpus_root>/oracles/ (stale predecessors go
    to the recycle bin), the summary is written there, and the manifest is
    re-pinned. Returns the list of shipped relative paths ([] on FAIL).
    """
    if summary.get("verdict") != "PASS":
        return []
    ship_dir = os.path.join(corpus_root, "oracles")
    os.makedirs(ship_dir, exist_ok=True)
    shipped = []
    for name in summary["oracles"]:
        for split in integrity.SPLITS:
            for metric in integrity.METRICS:
                src = os.path.join(out_dir,
                                   "%s.%s.%s.jsonl" % (name, split, metric))
                if not os.path.isfile(src):
                    continue
                old = os.path.join(ship_dir, os.path.basename(src))
                if os.path.isfile(old) and integrity.sha256_file(old) != \
                        integrity.sha256_file(src):
                    gahs.recycle_path(old)
                dst = os.path.join(ship_dir,
                                   "%s.%s.%s.jsonl" % (name, split, metric))
                with open(src, "rb") as fi, open(dst, "wb") as fo:
                    fo.write(fi.read())
                shipped.append(os.path.relpath(dst, REPO_ROOT).replace(
                    os.sep, "/"))
    summary["shipped_baseline_runs"] = shipped
    with open(os.path.join(ship_dir, "gauntlet_summary.json"), "wb") as fh:
        fh.write(jdump(summary))
    if not skip_repin:
        changed = gahs.repin_manifest(
            os.path.join(os.path.dirname(corpus_root), "MANIFEST.sha256"),
            os.path.dirname(corpus_root))
        print("MANIFEST re-pinned: %d universal entries changed" % changed)
    return shipped


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--corpus-root", default=DEFAULT_CORPUS)
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--exports-dir", default=DEFAULT_EXPORTS)
    ap.add_argument("--skip-repin", action="store_true")
    args = ap.parse_args()
    corpus_root = args.corpus_root
    os.makedirs(args.out, exist_ok=True)

    registry = integrity.load_registry(corpus_root)
    langs = integrity.frozen_languages(registry)

    lang_data = {}
    all_sids = set()
    for iso in langs:
        base = os.path.join(integrity.corpus_dir(corpus_root), iso)
        with open(os.path.join(base, "texts.json"), encoding="utf-8") as fh:
            texts = json.load(fh)
        with open(os.path.join(base, "tatoeba_ids.json"),
                  encoding="utf-8") as fh:
            tid_sid = json.load(fh)
        cases = {}
        for split in integrity.SPLITS:
            for metric in integrity.METRICS:
                cases[(split, metric)] = integrity.load_cell(
                    corpus_root, iso, split, metric)
        probes = integrity.load_unrelated(corpus_root, iso)
        lang_data[iso] = (texts, tid_sid, cases, probes)
        all_sids.update(int(s) for s in tid_sid.values())

    # Public link degrees are global, not restricted to delivered neighbours.
    deg = {}
    if os.path.isdir(args.exports_dir):
        links = os.path.join(args.exports_dir, "links.csv")
        if os.path.isfile(links):
            with open(links, "r", encoding="utf-8") as fh:
                for line in fh:
                    parts = line.split()
                    if len(parts) != 2:
                        continue
                    a, b = int(parts[0]), int(parts[1])
                    deg[a] = deg.get(a, 0) + 1
                    deg[b] = deg.get(b, 0) + 1
            deg = {sid: deg.get(sid, 0) for sid in all_sids}
            print("global degrees computed for %d delivered sids" % len(deg))
        else:
            print("NOTE: links.csv absent; deg oracles skipped")
    names = ["descsid", "ascsid", "sidclosest", "desctid", "asctid",
             "position", "lenclosest", "lenratio", "lenlongest",
             "lenshortest"]
    if deg:
        names += ["degasc", "degdesc"]
    if not deg:
        print("NOTE: degasc/degdesc skipped (no exports)")
    names += ["langid", "wordjac", "char4g"]

    # R10-10: a real, digested decision record that every held-out oracle
    # run follows (held-out data is read once, after selection).
    binding = select_u6a._seal({
        "schema": integrity.SCHEMA_SELECTION,
        "split": "selection",
        "rule": "lexicographic-v3",
        "verdict": "NO_CANDIDATE",
        "winner": None,
        "advanced": [],
        "engines": {},
        "margins_pp": {"over_bge_m3": 5, "over_production": 10},
        "inputs": {},
        "note": "oracle gauntlet evidence binding (R10-10): held-out oracle "
                "measurement record, not a model decision",
    })
    binding_path = os.path.join(args.out, "oracle_gauntlet_binding.json")
    with open(binding_path, "w", encoding="utf-8") as fh:
        fh.write(json.dumps(binding, ensure_ascii=False, indent=2,
                            sort_keys=True) + "\n")
    selection_digest = binding["decision_digest"]

    summary = {
        "schema": "crow-u5-oracle-gauntlet/1",
        "corpus_digest": integrity.corpus_content_digest(corpus_root),
        "registry_sha": integrity.registry_sha(corpus_root),
        "bounds": {"pooled_per_metric_r3_max": PANEL_MACRO_R3_MAX,
                   "pooled_per_metric_r1_max": PANEL_MACRO_R1_MAX,
                   "cell_r3_max": CELL_MICRO_R3_MAX,
                   "cell_r1_max": CELL_MICRO_R1_MAX,
                   "worst_language_r3_max": WORST_LANG_R3_MAX,
                   "split_parity_accuracy_max": SPLIT_PARITY_MAX,
                   "derivation": "chance + 4 sigma binomial; pooled "
                                 "constants at n=12000 per metric, cell "
                                 "constants at n=6000, worst-language at "
                                 "n=200, parity at n=12000"},
        "note": "content-free oracles bounded; lexical baselines recorded "
                "without chance ceiling and exported for selector "
                "baseline enforcement (must be strictly beaten)",
        "oracles": {},
        "verdict": None,
    }
    for name in names:
        summary["oracles"][name] = {"class": "content-free"
                                    if name in BANDED else "lexical"}
        for split in integrity.SPLITS:
            for metric in integrity.METRICS:
                if name == "langid" and metric == "paraphrase":
                    summary["oracles"][name]["%s/%s" % (metric, split)] = (
                        {"status": "N/A (same-language pools by definition)"})
                    continue
                run_path = os.path.join(args.out,
                                        "%s.%s.%s.jsonl" % (name, split,
                                                            metric))
                rep_path = os.path.join(args.out,
                                        "%s.%s.%s.rep.json" % (name, split,
                                                               metric))
                n = build_run(name, corpus_root, split, metric, lang_data,
                              deg, run_path, selection_digest=selection_digest)
                m = score_run(run_path, metric, split, corpus_root, rep_path,
                              selection_record=binding_path)
                m["entries"] = n
                m["run_path"] = os.path.relpath(run_path,
                                                REPO_ROOT).replace(os.sep,
                                                                   "/")
                m["report_path"] = os.path.relpath(rep_path,
                                                   REPO_ROOT).replace(
                                                       os.sep, "/")
                with open(run_path, "rb") as fh:
                    m["run_sha256"] = hashlib.sha256(fh.read()).hexdigest()
                summary["oracles"][name]["%s/%s" % (metric, split)] = m
                print("oracle %-10s %-11s %-9s macroR1=%.4f macroR3=%.4f "
                      "worst=%s %.4f" % (name, metric, split, m["macro_r1"],
                                         m["macro_r3"],
                                         m["worst_language"],
                                         m["worst_language_r3"]))
                m["gated"] = name in BANDED

    # lenratio de-duplication without hiding the channel (R10-07 spirit):
    # its key is a per-case constant rescale of lenclosest's key, so both
    # rankings are identical. Keep measuring and shipping lenratio -- the
    # length-ratio channel stays visible -- but verify the identity on the
    # real runs and count chance-bound violations once, under lenclosest.
    lenratio_alias = True
    for split in integrity.SPLITS:
        for metric in integrity.METRICS:
            a = summary["oracles"]["lenclosest"]["%s/%s" % (metric, split)]
            b = summary["oracles"]["lenratio"]["%s/%s" % (metric, split)]
            same = abs(a["macro_r3"] - b["macro_r3"]) <= 1e-12 and \
                abs(a["macro_r1"] - b["macro_r1"]) <= 1e-12
            if same:
                b["rank_alias_of"] = "lenclosest"
            else:
                lenratio_alias = False
    if lenratio_alias:
        print("lenratio verified rank-alias of lenclosest; "
              "bound violations counted once")

    # Phase 2: frozen chance-bound evaluation over the scored summary.
    failures = []
    for name in names:
        for split in integrity.SPLITS:
            for metric in integrity.METRICS:
                m = summary["oracles"][name]["%s/%s" % (metric, split)]
                if "status" in m:
                    continue
                if m.get("fabricated_nonempty") != 0 or \
                        not m["policy_ok"] or m["incomplete_answers"] != 0:
                    failures.append("%s %s.%s run policy violated" %
                                    (name, metric, split))
                if not m.get("gated"):
                    continue
                if name == "lenratio" and lenratio_alias:
                    continue        # counted once, under lenclosest
                if m["macro_r3"] > CELL_MICRO_R3_MAX:
                    failures.append("%s %s.%s panel R@3 %.4f > %s"
                                    % (name, metric, split,
                                       m["macro_r3"], CELL_MICRO_R3_MAX))
                if m["macro_r1"] > CELL_MICRO_R1_MAX:
                    failures.append("%s %s.%s panel R@1 %.4f > %s"
                                    % (name, metric, split,
                                       m["macro_r1"], CELL_MICRO_R1_MAX))
                if m["worst_language_r3"] > WORST_LANG_R3_MAX:
                    failures.append("%s %s.%s worst-language %s %.4f > %s"
                                    % (name, metric, split,
                                       m["worst_language"],
                                       m["worst_language_r3"],
                                       WORST_LANG_R3_MAX))

    # pooled-metric bound: the GLM constants derive at n = 12,000 per
    # metric (both splits); per-cell companions use chance + 4 sigma at
    # n = 6,000. Neither references any semantic floor.
    for name in names:
        if name not in BANDED:
            continue
        for metric in integrity.METRICS:
            cells = [summary["oracles"][name].get("%s/%s" % (metric, s))
                     for s in integrity.SPLITS]
            cells = [c for c in cells if isinstance(c, dict) and
                     "macro_r3" in c]
            if len(cells) != 2:
                continue
            pooled_r3 = sum(c["macro_r3"] for c in cells) / 2.0
            pooled_r1 = sum(c["macro_r1"] for c in cells) / 2.0
            summary["oracles"][name]["pooled/%s" % metric] = {
                "macro_r3": pooled_r3, "macro_r1": pooled_r1}
            print("oracle %-10s %-11s pooled    macroR1=%.4f macroR3=%.4f"
                  % (name, metric, pooled_r1, pooled_r3))
            if name == "lenratio" and lenratio_alias:
                continue        # counted once, under lenclosest
            if pooled_r3 > PANEL_MACRO_R3_MAX:
                failures.append("%s %s pooled panel R@3 %.4f > %s"
                                % (name, metric, pooled_r3,
                                   PANEL_MACRO_R3_MAX))
            if pooled_r1 > PANEL_MACRO_R1_MAX:
                failures.append("%s %s pooled panel R@1 %.4f > %s"
                                % (name, metric, pooled_r1,
                                   PANEL_MACRO_R1_MAX))

    # split-parity classifiers (O9)
    def parity_accuracy(metric):
        total = ok = 0
        for iso in langs:
            _texts, tid_sid, cases, _p = lang_data[iso]
            for truth in integrity.SPLITS:
                for c in cases[(truth, metric)]:
                    pos = int(tid_sid[c["pos"]])
                    negs = [int(tid_sid[t]) for t in c["neg"]]
                    pred = "selection" if (sum(negs) / len(negs)) < pos \
                        else "held_out"
                    total += 1
                    ok += pred == truth
        return ok / max(total, 1)

    summary["split_parity"] = {}
    for metric in integrity.METRICS:
        acc = parity_accuracy(metric)
        summary["split_parity"][metric] = acc
        print("split-parity %-11s accuracy=%.4f" % (metric, acc))
        if acc > SPLIT_PARITY_MAX:
            failures.append("split-parity %s accuracy %.4f > %s"
                            % (metric, acc, SPLIT_PARITY_MAX))

    summary["failures"] = failures
    summary["verdict"] = "PASS" if not failures else "FAIL"
    summary["held_out_binding"] = {
        "record": os.path.relpath(binding_path, REPO_ROOT).replace(os.sep,
                                                                   "/"),
        "decision_digest": selection_digest,
    }

    # Ship frozen baselines and re-pin MANIFEST only on PASS. On FAIL the
    # run set stays in out_dir (regenerable evidence) and both the shipped
    # oracle tree and the frozen MANIFEST are left untouched.
    if summary["verdict"] == "PASS":
        ship_gauntlet(summary, args.out, corpus_root,
                      skip_repin=args.skip_repin)
    else:
        summary["shipped_baseline_runs"] = []
        with open(os.path.join(args.out, "gauntlet_summary.json"), "wb") as fh:
            fh.write(jdump(summary))
        print("FAIL: summary kept at %s; fixtures/oracles and MANIFEST "
              "untouched" % os.path.join(args.out, "gauntlet_summary.json"))

    print("\nGAUNTLET %s (%d failures)" % (summary["verdict"], len(failures)))
    for f in failures:
        print("  FAIL " + f)
    raise SystemExit(0 if not failures else 1)


if __name__ == "__main__":
    main()
