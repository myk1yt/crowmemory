#!/usr/bin/env python3
"""U6a embedding-model adapter. Selection split only.

Emits a `crow-u5-run/1` run file (see harness.py for the contract) for a
sentence-transformers dense model or a model2vec static model, plus an
unrelated-fabrication panel under the frozen per-family abstention policy.

Candidate-pool semantics are identical to the reranker adapter (R8-08): every
scored case ranks exactly the 16 ids `[pos] + neg`, and every unrelated probe
ranks exactly its 20-id pool. A wider index is fine; the emitted `ranked`
list is always the pool. The two adapters therefore produce metric-comparable
numbers, and `--mode` records which stage produced a file so a reader can see
that a reranked 32-window file and an embedded 16-pool file are different
procedures over the same scoring surface.

Abstention is frozen before any run and identical for every model of one
family (R8-07). The family and policy are written into the header, and
`integrity.FROZEN_ABSTENTION` refuses any other value downstream. Metric
cases always answer the full pool; only unrelated probes may abstain.

Caches are keyed by `model@revision + corpus digest + panel split digest +
language` and their stored ids are compared exactly, so a cache written for a
different model or a different corpus is a miss, never a silent hit (R8-14).

Output ids are sealed (R9-02): every case id and every ranked id is replaced
by an opaque token derived from the corpus digest, the language and the real
id. A run file therefore carries no readable case, probe, metric or language
identity, and an id that has no sealed form is a hard error rather than a raw
id written into the artifact.

Usage:
  python embed_run.py --corpus-root DIR --model REPO --revision SHA40 \
      --family dense-embedding --out run.jsonl [--static] [--metric paraphrase]
      [--lat] [--cache-dir DIR] [--threads N]
"""
import argparse
import hashlib
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import integrity  # noqa: E402

SELECTION_SPLIT = "selection"
KEEP_TOP = 16


def iter_langs(corpus_root, langs):
    for iso in langs:
        yield iso, os.path.join(integrity.corpus_dir(corpus_root), iso)


def load_cache(cache_dir, key, iso, ids):
    """Return cached vectors only if the stored ids match exactly."""
    if not cache_dir:
        return None
    vec_path = os.path.join(cache_dir, "%s.%s.npy" % (key, iso))
    ids_path = os.path.join(cache_dir, "%s.%s.ids.json" % (key, iso))
    if not (os.path.exists(vec_path) and os.path.exists(ids_path)):
        return None
    with open(ids_path, "r", encoding="utf-8") as fh:
        stored = json.load(fh)
    if stored != ids:
        print("cache miss %s %s (ids changed)" % (key, iso), flush=True)
        return None
    import numpy as np
    vecs = np.load(vec_path)
    if vecs.shape[0] != len(ids):
        print("cache miss %s %s (shape %r vs %d ids)"
              % (key, iso, vecs.shape, len(ids)), flush=True)
        return None
    return vecs


def save_cache(cache_dir, key, iso, ids, vecs):
    if not cache_dir:
        return
    import numpy as np
    os.makedirs(cache_dir, exist_ok=True)
    np.save(os.path.join(cache_dir, "%s.%s.npy" % (key, iso)), vecs)
    with open(os.path.join(cache_dir, "%s.%s.ids.json" % (key, iso)), "w",
              encoding="utf-8") as fh:
        json.dump(ids, fh)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--corpus-root", default=integrity.DEFAULT_CORPUS_ROOT)
    ap.add_argument("--model", required=True)
    ap.add_argument("--revision", required=True,
                    help="full 40-hex commit; a branch name is refused")
    ap.add_argument("--family", required=True,
                    choices=sorted(integrity.FROZEN_ABSTENTION))
    ap.add_argument("--metric", default="paraphrase",
                    choices=list(integrity.METRICS))
    ap.add_argument("--static", action="store_true",
                    help="load via model2vec (production blink-style static)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--lat", default=None)
    ap.add_argument("--lat-sample", type=int, default=200)
    ap.add_argument("--cache-dir", default=None)
    ap.add_argument("--threads", type=int, default=0)
    ap.add_argument("--resolution", required=True,
                    help="resolve_models.py output; the loaded bytes are "
                         "checked against it before any number is written "
                         "(R10-04)")
    ap.add_argument("--snapshot-root", default=None,
                    help="HF cache root holding the snapshot to verify")
    args = ap.parse_args(argv)

    ident = integrity.model_identity(args.model, args.revision)
    # A local path has no revision semantics: two different directories can be
    # passed with the same claimed 40-hex commit. Refuse it outright rather
    # than pretend the path is pinned (R10-04).
    if os.path.isdir(args.model) or args.model.startswith((".", "/", "~")) or \
            (os.name == "nt" and ":" in args.model):
        raise integrity.IntegrityError(
            "--model %r is a filesystem path; a path cannot be tied to a "
            "revision, so it can never prove which bytes produced a run "
            "(R10-04)" % (args.model,))
    corpus_root = args.corpus_root
    registry = integrity.load_registry(corpus_root)
    langs = integrity.frozen_languages(registry)
    digest = integrity.corpus_content_digest(corpus_root)
    panel = integrity.panel_split_digest(registry, SELECTION_SPLIT, langs)
    policy = integrity.FROZEN_ABSTENTION[args.family]

    if args.threads:
        import torch
        torch.set_num_threads(args.threads)

    import numpy as np
    if args.static:
        from model2vec import StaticModel
        # The revision in the header must be the revision that was loaded.
        # StaticModel forwards to the Hub, so pass it: loading the default
        # branch and recording a pin is exactly the H1 defect.
        model = StaticModel.from_pretrained(args.model,
                                            revision=args.revision)
        dim = int(model.dim) if hasattr(model, "dim") else \
            int(np.asarray(model.embedding).shape[1])

        def encode(texts):
            return np.asarray(model.encode(list(texts)), dtype=np.float32)
    else:
        from sentence_transformers import SentenceTransformer
        model = SentenceTransformer(args.model, revision=args.revision,
                                   device="cpu")
        dim = model.get_sentence_embedding_dimension()

        def encode(texts):
            return np.asarray(model.encode(
                list(texts), batch_size=256, convert_to_numpy=True,
                normalize_embeddings=True, show_progress_bar=False),
                dtype=np.float32)

    # Prove the bytes on disk are the bytes the resolution record names, for
    # both families: pinning a commit selects a revision but does not by
    # itself show the local snapshot is that revision's content (R10-04).
    verified = integrity.verify_loaded_artifact(
        args.model, args.revision, args.resolution,
        snapshot_root=args.snapshot_root)
    artifact = verified["artifact_digest"]

    import numpy as np
    lat = {"model_identity": ident, "dim": dim, "device": "cpu",
           "family": args.family, "split": SELECTION_SPLIT,
           "metric": args.metric, "mode": "embed",
           "artifact_digest": artifact, "artifact_verified": True,
           "abstention": policy, "batch1_query_ms": []}
    unrel_top1 = []
    n_lines = 0
    with open(args.out, "w", encoding="utf-8") as fh:
        fh.write(integrity.as_run_line(integrity.run_header(
            engine=args.model, model=args.model, revision=args.revision,
            split=SELECTION_SPLIT, metric=args.metric,
            corpus_digest=digest, registry_sha=integrity.registry_sha(
                corpus_root), panel_split_digest=panel,
            id_space=integrity.ID_SPACE_SEALED,
            artifact_digest=artifact,
            abstention={"family": args.family, "policy": policy["policy"]},
            created=time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()))) + "\n")
        for iso, lang_dir in iter_langs(corpus_root, langs):
            emit = integrity.sealed_emitter(corpus_root, SELECTION_SPLIT, iso,
                                            digest)
            texts = integrity.load_texts(corpus_root, iso)
            cases = integrity.load_cell(corpus_root, iso, SELECTION_SPLIT,
                                        args.metric)
            probes = integrity.load_unrelated(corpus_root, iso)
            used = set()
            for case in cases:
                used.update(integrity.case_pool(case))
                used.add(case["q"])
            for probe in probes:
                used.add(probe["q"])
                used.update(probe["pool"])
            ids = sorted(t for t in used if t in texts)
            missing = sorted(used - set(ids))
            if missing:
                raise integrity.IntegrityError(
                    "%s references %d text ids absent from texts.json"
                    % (iso, len(missing)))
            key = integrity.cache_key_verified(ident, artifact, digest, panel, iso)
            vecs = load_cache(args.cache_dir, key, iso, ids)
            t0 = time.perf_counter()
            if vecs is None:
                vecs = encode([texts[i] for i in ids])
                save_cache(args.cache_dir, key, iso, ids, vecs)
                print("encoded %s %s: %d texts in %.0fs"
                      % (ident, iso, len(ids), time.perf_counter() - t0),
                      flush=True)
            norm = np.linalg.norm(vecs, axis=1, keepdims=True)
            norm[norm == 0.0] = 1.0
            vecs = (vecs / norm).astype(np.float32)
            lat.setdefault("encode_s", {})[iso] = round(
                time.perf_counter() - t0, 1)
            index = {tid: vecs[k] for k, tid in enumerate(ids)}

            if len(lat["batch1_query_ms"]) < args.lat_sample:
                for case in cases[:args.lat_sample -
                                  len(lat["batch1_query_ms"])]:
                    t1 = time.perf_counter()
                    encode([texts[case["q"]]])
                    lat["batch1_query_ms"].append(
                        (time.perf_counter() - t1) * 1000.0)

            for case in cases:
                pool = integrity.case_pool(case)
                qv = index[case["q"]]
                sims = np.asarray([index[c] for c in pool]) @ qv
                order = sorted(range(len(pool)),
                               key=lambda i: (-float(sims[i]), pool[i]))
                ranked = [pool[i] for i in order]
                fh.write(integrity.as_run_line(
                    {"case_id": emit(case["id"]),
                     "ranked": [emit(t) for t in ranked]}) + "\n")
                n_lines += 1
            for probe in probes:
                pool = probe["pool"]
                qv = index[probe["q"]]
                sims = np.asarray([index[t] for t in pool]) @ qv
                best = float(max(sims))
                unrel_top1.append(best)
                if best < policy["threshold"]:
                    ranked = []
                else:
                    order = sorted(range(len(pool)),
                                   key=lambda i: (-float(sims[i]), pool[i]))
                    ranked = [pool[i] for i in order]
                fh.write(integrity.as_run_line(
                    {"case_id": emit(probe["id"]),
                     "ranked": [emit(t) for t in ranked],
                     "top1_cosine": best}) + "\n")
                n_lines += 1

    qs = sorted(lat["batch1_query_ms"])
    if qs:
        lat["batch1_query_p50_ms"] = qs[len(qs) // 2]
        lat["batch1_query_p95_ms"] = qs[max(0, int(len(qs) * 0.95) - 1)]
        lat["batch1_query_n"] = len(qs)
    del lat["batch1_query_ms"]
    unrel_top1.sort()
    lat["unrelated_top1_cosine"] = {
        "min": unrel_top1[0], "p50": unrel_top1[len(unrel_top1) // 2],
        "max": unrel_top1[-1], "n": len(unrel_top1)}
    if args.lat:
        with open(args.lat, "w", encoding="utf-8") as fh:
            json.dump(lat, fh, indent=2, sort_keys=True)
    print("wrote %d entries -> %s ; unrelated top1 cosine p50=%.3f max=%.3f"
          % (n_lines, args.out, lat["unrelated_top1_cosine"]["p50"],
             lat["unrelated_top1_cosine"]["max"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())