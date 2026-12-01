#!/usr/bin/env python3
"""U6a reranker adapter. Selection split only.

Emits a `crow-u5-run/1` run file (see harness.py for the contract).

Protocol, frozen before runs:
  1. First stage: a pinned embedding model ranks the full per-language
     texts.json store; the top-32 texts form the rerank window (N<=32 deep
     budget). Coverage@8/16/32 = fraction of cases whose positive is in the
     first-stage top-N, measured per language and metric. Admission gate:
     coverage@32 >= 0.95 paraphrase and >= 0.90 cross for every language of
     the frozen 30.
  2. Second stage: the cross-encoder reranks that window. The run file emits
     the window filtered to the case's scoring pool (R8-08): the harness
     scores `[pos] + neg` for every engine, so a reranker that emits a wider
     window and an embedder that emits only the pool are compared on the same
     surface. The filter is applied here, at the source, and the harness
     applies the same filter again as a backstop. `--mode rerank` records that
     the procedure differs even though the scoring surface does not.
  3. Unrelated probes: rerank the 20-text pool; the frozen cross-encoder
     policy abstains (empty answer) when the top rerank logit is < 0.0.

Resume is safe because the cache and the run file are keyed by artifact
identity: a run file whose header does not match the current corpus digest,
panel split digest or model@revision is refused rather than appended to
(R8-05, R8-14).

Output ids are sealed (R9-02): every case id, probe id and ranked id is
replaced by an opaque token derived from the corpus digest, the language and
the real id, so the file carries no readable case, probe, metric or language
identity. Resume compares sealed ids for that reason: a delivered id would
never match, and every case would be re-scored on resume.

Usage:
  python rerank_run.py --corpus-root DIR --reranker REPO --revision SHA40 \
      --out run.jsonl [--metric paraphrase] [--first-stage REPO:SHA40]
      [--coverage cov.json] [--lat lat.json] [--cache-dir DIR]
"""
import argparse
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import integrity  # noqa: E402

SELECTION_SPLIT = "selection"
TOP_N = 32
PROBE_WINDOW = 20
COVERAGE_GATE = {"paraphrase": 0.95, "cross": 0.90}


def iter_langs(corpus_root, langs):
    for iso in langs:
        yield iso, os.path.join(integrity.corpus_dir(corpus_root), iso)


def first_stage_index(corpus_root, iso, encoder, cache_dir, ident, digest,
                      panel, artifact):
    """Full-store first-stage vectors, cached under verified identity."""
    import numpy as np
    texts = integrity.load_texts(corpus_root, iso)
    ids = sorted(texts)
    key = integrity.cache_key_verified(ident, artifact, digest, panel, iso)
    vec_path = os.path.join(cache_dir, "%s.%s.npy" % (key, iso))
    ids_path = os.path.join(cache_dir, "%s.%s.ids.json" % (key, iso))
    if os.path.exists(vec_path) and os.path.exists(ids_path):
        with open(ids_path, "r", encoding="utf-8") as fh:
            stored = json.load(fh)
        vecs = np.load(vec_path)
        if stored == ids and vecs.shape[0] == len(ids):
            return ids, vecs
        print("cache miss %s (identity or ids changed)" % iso, flush=True)
    os.makedirs(cache_dir, exist_ok=True)
    vecs = np.asarray(encoder.encode(
        [texts[i] for i in ids], batch_size=128, convert_to_numpy=True,
        normalize_embeddings=True, show_progress_bar=False), dtype=np.float32)
    np.save(vec_path, vecs)
    with open(ids_path, "w", encoding="utf-8") as fh:
        json.dump(ids, fh)
    print("encoded first-stage %s %s" % (key, iso), flush=True)
    return ids, vecs


def parse_stage(spec):
    if ":" in spec or "@" in spec:
        repo, rev = spec.replace(":", "@", 1).split("@", 1)
        return repo, integrity.check_revision(rev, "first-stage revision")
    raise SystemExit("--first-stage must be REPO@SHA40, got %r" % spec)


def existing_header(path):
    if not os.path.exists(path):
        return None
    with open(path, "r", encoding="utf-8") as fh:
        first = fh.readline().strip()
    if not first:
        return None
    obj = json.loads(first)
    if "__header__" not in obj:
        raise integrity.IntegrityError(
            "%s has data but no header; it cannot be resumed safely" % path)
    return obj["__header__"]


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--corpus-root", default=integrity.DEFAULT_CORPUS_ROOT)
    ap.add_argument("--reranker", required=True)
    ap.add_argument("--revision", required=True,
                    help="full 40-hex commit; a branch name is refused")
    ap.add_argument("--metric", default="paraphrase",
                    choices=list(integrity.METRICS))
    ap.add_argument("--first-stage", required=True,
                    help="REPO@SHA40 of the pinned first-stage embedder")
    ap.add_argument("--out", required=True)
    ap.add_argument("--coverage", default=None)
    ap.add_argument("--lat", default=None)
    ap.add_argument("--cache-dir", default=None)
    ap.add_argument("--max-length", type=int, default=512)
    ap.add_argument("--resolution", required=True,
                    help="resolve_models.py output covering the reranker and "
                         "the first stage; both are digest-checked (R10-04)")
    ap.add_argument("--snapshot-root", default=None,
                    help="HF cache root holding the snapshots to verify")
    args = ap.parse_args(argv)

    import numpy as np
    from sentence_transformers import SentenceTransformer, CrossEncoder

    ident = integrity.model_identity(args.reranker, args.revision)
    stage_repo, stage_rev = parse_stage(args.first_stage)
    stage_ident = integrity.model_identity(stage_repo, stage_rev)
    for label, repo in (("--reranker", args.reranker),
                        ("--first-stage", stage_repo)):
        if os.path.isdir(repo) or repo.startswith((".", "/", "~")) or \
                (os.name == "nt" and ":" in repo):
            raise integrity.IntegrityError(
                "%s %r is a filesystem path; a path cannot be tied to a "
                "revision (R10-04)" % (label, repo))
    corpus_root = args.corpus_root
    registry = integrity.load_registry(corpus_root)
    langs = integrity.frozen_languages(registry)
    digest = integrity.corpus_content_digest(corpus_root)
    panel = integrity.panel_split_digest(registry, SELECTION_SPLIT, langs)
    policy = integrity.FROZEN_ABSTENTION["cross-encoder"]

    # Both stages are baselines of the frozen rule, so both are verified: a
    # drifted first stage moves the rerank window, and a drifted reranker moves
    # the scores. Neither may be labelled with a commit it did not load.
    verified = integrity.verify_loaded_artifact(
        args.reranker, args.revision, args.resolution,
        snapshot_root=args.snapshot_root)
    stage_verified = integrity.verify_loaded_artifact(
        stage_repo, stage_rev, args.resolution,
        snapshot_root=args.snapshot_root)
    artifact = verified["artifact_digest"]
    stage_artifact = stage_verified["artifact_digest"]

    header_out = integrity.run_header(
        engine=args.reranker, model=args.reranker, revision=args.revision,
        split=SELECTION_SPLIT, metric=args.metric, corpus_digest=digest,
        registry_sha=integrity.registry_sha(corpus_root),
        panel_split_digest=panel, id_space=integrity.ID_SPACE_SEALED,
        artifact_digest=artifact,
        first_stage_artifact_digest=stage_artifact,
        abstention={"family": "cross-encoder", "policy": policy["policy"]},
        first_stage=stage_ident,
        created=time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()))
    prior = existing_header(args.out)
    if prior is not None:
        bound = integrity.validate_header(
            prior, corpus_root=corpus_root, split=SELECTION_SPLIT,
            metric=args.metric, registry=registry)
        if bound["model_identity"] != ident or \
                (bound["first_stage"] or "") != stage_ident:
            raise integrity.IntegrityError(
                "%s was written for %s (first stage %s); refusing to append "
                "a run for %s" % (args.out, bound["model_identity"],
                                  bound["first_stage"], ident))
        existing = set()
        with open(args.out, "r", encoding="utf-8") as fh:
            fh.readline()
            for line in fh:
                line = line.strip()
                if line:
                    existing.add(json.loads(line)["case_id"])
        mode = "a"
    else:
        existing = set()
        mode = "w"

    cache_dir = args.cache_dir or os.path.join(
        os.path.dirname(os.path.abspath(args.out)) or ".", "rerank_cache")
    stage1 = SentenceTransformer(stage_repo, revision=stage_rev, device="cpu")
    ce = CrossEncoder(args.reranker, revision=args.revision, device="cpu",
                      max_length=args.max_length)

    lat = {"model_identity": ident, "first_stage": stage_ident,
           "device": "cpu", "family": "cross-encoder",
           "split": SELECTION_SPLIT, "metric": args.metric, "mode": "rerank",
           "abstention": policy, "batch1_pair_ms": []}
    coverage = {}
    unrel_top1 = []
    n_lines = 0
    with open(args.out, mode, encoding="utf-8") as fh:
        if mode == "w":
            fh.write(integrity.as_run_line(header_out) + "\n")
        for iso, _lang_dir in iter_langs(corpus_root, langs):
            # `existing` holds sealed ids, because sealed runs write sealed
            # ids. Comparing a delivered id against it would silently re-score
            # every case on resume.
            emit = integrity.sealed_emitter(corpus_root, SELECTION_SPLIT, iso,
                                            digest)
            texts = integrity.load_texts(corpus_root, iso)
            cases = integrity.load_cell(corpus_root, iso, SELECTION_SPLIT,
                                        args.metric)
            probes = integrity.load_unrelated(corpus_root, iso)
            ids, vecs = first_stage_index(
                corpus_root, iso, stage1, cache_dir, stage_ident, digest,
                panel, stage_artifact)
            pos_of = {tid: k for k, tid in enumerate(ids)}
            cover = {n: 0 for n in (8, 16, 32)}
            for case in cases:
                qv = vecs[pos_of[case["q"]]]
                sims = vecs @ qv
                top = np.argpartition(-sims, TOP_N - 1)[:TOP_N]
                window = [ids[i] for i in top[np.argsort(-sims[top])]]
                for n in (8, 16, 32):
                    if case["pos"] in window[:n]:
                        cover[n] += 1
                if emit(case["id"]) in existing:
                    continue
                pool = integrity.case_pool(case)
                pool_set = set(pool)
                ranked_pool = [t for t in window if t in pool_set]
                if case["pos"] not in ranked_pool:
                    # The positive fell outside the rerank window: the case is
                    # a miss for this procedure, and emitting only the window
                    # would silently drop it. Rank the remaining pool ids by
                    # first-stage similarity after the reranked ones so the
                    # file still answers the full pool (metric cases never
                    # abstain).
                    rest = [t for t in pool if t not in set(ranked_pool)]
                    rest.sort(key=lambda t: (-float(vecs[pos_of[t]] @ qv), t))
                    ranked_pool = ranked_pool + rest
                else:
                    pairs = [(texts[case["q"]], texts[t]) for t in ranked_pool]
                    if len(lat["batch1_pair_ms"]) < 200:
                        t0 = time.perf_counter()
                        ce.predict(pairs[:1])
                        lat["batch1_pair_ms"].append(
                            (time.perf_counter() - t0) * 1000.0)
                    scores = ce.predict(pairs)
                    order = sorted(range(len(ranked_pool)),
                                   key=lambda i: (-float(scores[i]),
                                                  ranked_pool[i]))
                    ranked_pool = [ranked_pool[i] for i in order]
                fh.write(integrity.as_run_line(
                    {"case_id": emit(case["id"]),
                     "ranked": [emit(t) for t in ranked_pool]}) + "\n")
                n_lines += 1
            # R10-07: coverage is recorded under the metric this run actually
# measured. Writing one metric's numbers under both keys gated a floor for
# a metric that was never measured, which is a spurious GO.
            coverage[iso] = {args.metric: {
                "coverage@%d" % n: cover[n] / len(cases),
                "n": len(cases)} for n in (8, 16, 32)}
            coverage[iso]["n"] = len(cases)
            coverage[iso]["metric"] = args.metric
            fh.flush()
            for probe in probes:
                if emit(probe["id"]) in existing:
                    continue
                pool = probe["pool"]
                qv = vecs[pos_of[probe["q"]]]
                sims = np.asarray([vecs[pos_of[t]] for t in pool]) @ qv
                order1 = np.argsort(-sims)[:PROBE_WINDOW]
                window = [pool[i] for i in order1]
                scores = ce.predict([(texts[probe["q"]], texts[t])
                                     for t in window])
                best = float(max(scores))
                unrel_top1.append(best)
                if best < policy["threshold"]:
                    ranked = []
                else:
                    order = sorted(range(len(window)),
                                   key=lambda i: (-float(scores[i]),
                                                  window[i]))
                    ranked = [window[i] for i in order]
                fh.write(integrity.as_run_line(
                    {"case_id": emit(probe["id"]),
                     "ranked": [emit(t) for t in ranked],
                     "top1_logit": best}) + "\n")
                n_lines += 1
            fh.flush()
            print("lang done %s (%d new lines)" % (iso, n_lines), flush=True)

    if args.coverage:
        with open(args.coverage, "w", encoding="utf-8") as fh:
            json.dump(coverage, fh, indent=2, sort_keys=True)
    qs = sorted(lat["batch1_pair_ms"])
    if qs:
        lat["batch1_pair_p50_ms"] = qs[len(qs) // 2]
        lat["batch1_pair_p95_ms"] = qs[max(0, int(len(qs) * 0.95) - 1)]
        lat["batch1_pair_n"] = len(qs)
    del lat["batch1_pair_ms"]
    if unrel_top1:
        unrel_top1.sort()
        lat["unrelated_top1_logit"] = {
            "min": unrel_top1[0], "p50": unrel_top1[len(unrel_top1) // 2],
            "max": unrel_top1[-1], "n": len(unrel_top1)}
    if args.lat:
        with open(args.lat, "w", encoding="utf-8") as fh:
            json.dump(lat, fh, indent=2, sort_keys=True)
    # The admission gate reads only the measured metric. A single-metric run
    # must never emit a verdict for the metric it did not measure (R10-07);
    # a caller that needs both floors runs both metrics and passes both files
    # to `rerank_coverage_gate`.
    metric_cov = {iso: coverage[iso][args.metric]["coverage@32"]
                  for iso in langs}
    worst = min(metric_cov.values())
    macro_cover = sum(metric_cov.values()) / len(metric_cov)
    admitted = integrity.coverage_passes(worst, args.metric)
    print("wrote %d new entries -> %s ; metric=%s macro coverage@32=%.4f ; "
          "worst-language=%.4f ; floor=%.2f ; admitted=%s"
          % (n_lines, args.out, args.metric, macro_cover, worst,
             integrity.COVERAGE_GATE[args.metric], admitted))
    if not admitted:
        print("NO-GO: coverage@32 %.4f for %r is below the frozen floor %.2f "
              "in at least one language (the gate is per language, not only "
              "macro)" % (worst, args.metric,
                          integrity.COVERAGE_GATE[args.metric]),
              file=sys.stderr)
    return 0 if admitted else 4


if __name__ == "__main__":
    sys.exit(main())