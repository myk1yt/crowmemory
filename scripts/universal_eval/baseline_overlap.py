#!/usr/bin/env python3
"""Development lexical-overlap baseline adapter. Harness smoke only.

Produces a bound `crow-u5-run/1` file for harness.py by ranking each case's
16-id scoring pool with normalized word-shingle overlap between query and
candidate text. Deterministic and stdlib-only.

This is NOT a semantic candidate, NOT selection evidence, and must never be
reported as production, bge-m3 or candidate quality. It exists to prove the
harness metrics, bootstrap, Holm and verdict plumbing end to end, so it is
labelled `engine`: "smoke-baseline" and `abstention.family`:
"static-embedding" with the empty-answer policy: it never emits a nonempty
answer for an unrelated probe, which is the zero-fabrication behaviour a real
engine has to earn.

Output ids are sealed (R9-02), so the file is scorable by the sealed-only
harness and leaks no readable case or text id.

Usage:
  python baseline_overlap.py --corpus-root DIR --out run.jsonl
      [--split selection|held_out] [--metric paraphrase|cross]
"""
import argparse
import json
import os
import sys
import time
import unicodedata

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import integrity  # noqa: E402

# This adapter has no weights: it is a lexical/language-ID smoke probe, not a
# model. R10-04 requires every scored run to carry an artifact digest, so it
# declares the digest of its own (empty) artifact manifest rather than quoting
# a model's. `select_u6a.legal()` refuses it for that reason: a probe with no
# resolution record can never be a candidate.
NO_ARTIFACT_DIGEST = __import__("hashlib").sha256(
    b"crow-u5-run/1:no-weights:smoke-probe").hexdigest()

ENGINE = "smoke-baseline"
MODEL = "local/lexical-overlap-smoke"
# A fixed identity for a script that has no weights. It is not a claim about
# any model; it exists so the harness binding checks have something honest to
# compare and so this file can never be mistaken for a candidate run.
REVISION = "0" * 40


def norm_words(text):
    return unicodedata.normalize("NFKC", text).casefold().split()


def score(query_words, doc_words):
    q, d = set(query_words), set(doc_words)
    if not q or not d:
        return 0.0
    return len(q & d) / len(q | d)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--corpus-root", default=integrity.DEFAULT_CORPUS_ROOT)
    ap.add_argument("--split", default="selection",
                    choices=list(integrity.SPLITS))
    ap.add_argument("--metric", required=True,
                    choices=list(integrity.METRICS))
    ap.add_argument("--out", required=True)
    args = ap.parse_args(argv)

    corpus_root = args.corpus_root
    registry = integrity.load_registry(corpus_root)
    langs = integrity.frozen_languages(registry)
    digest = integrity.corpus_content_digest(corpus_root)
    panel = integrity.panel_split_digest(registry, args.split, langs)
    policy = integrity.FROZEN_ABSTENTION["static-embedding"]

    n = 0
    with open(args.out, "w", encoding="utf-8") as fh:
        fh.write(integrity.as_run_line(integrity.run_header(
            engine=ENGINE, model=MODEL, revision=REVISION,
            split=args.split, metric=args.metric, corpus_digest=digest,
            registry_sha=integrity.registry_sha(corpus_root),
            panel_split_digest=panel, id_space=integrity.ID_SPACE_SEALED,
            artifact_digest=NO_ARTIFACT_DIGEST,
            abstention={"family": "static-embedding",
                        "policy": policy["policy"]},
            created=time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()))) + "\n")
        for iso in langs:
            emit = integrity.sealed_emitter(corpus_root, args.split, iso,
                                             digest)
            texts = integrity.load_texts(corpus_root, iso)
            cases = integrity.load_cell(corpus_root, iso, args.split,
                                        args.metric)
            for case in cases:
                qw = norm_words(texts[case["q"]])
                pool = integrity.case_pool(case)
                ranked = sorted(pool, key=lambda t: (-score(
                    qw, norm_words(texts[t])), t))
                fh.write(integrity.as_run_line(
                    {"case_id": emit(case["id"]),
                     "ranked": [emit(t) for t in ranked]}) + "\n")
                n += 1
            for probe in integrity.load_unrelated(corpus_root, iso):
                fh.write(integrity.as_run_line(
                    {"case_id": emit(probe["id"]), "ranked": []}) + "\n")
                n += 1
    print("wrote %d run entries -> %s" % (n, args.out))
    return 0


if __name__ == "__main__":
    sys.exit(main())