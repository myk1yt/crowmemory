#!/usr/bin/env python3
"""Nonsemantic language-identification baseline (gameability probe).

Ranks every cross candidate by "Englishness" only: ASCII-letter fraction
plus a small English stopword count. It reads NO query content and uses NO
semantic signal. This is the baseline class the round-8 review showed could
solve the old cross panels (macro R@3 0.920) by picking the lone
non-query-language document.

On the rebuilt corpus the cross positive sits in an English-document pool
(positive + 15 English hard negatives), so the language-identification
signal is uninformative and this baseline must score at chance level
(~1/16 for Recall@3 over a 16-candidate pool).

Emits an integrity-bound run file (crow-u5-run/1) so the number it
produces is scored by the same harness path as any engine. Deterministic,
stdlib only. Evidence tool, not a candidate, never selection input.
"""
import argparse
import json
import os
import string
import sys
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

STOPWORDS = set(
    "the a an and or but if then of to in on for with is are was were be "
    "been it its this that i you he she we they not no do does did have "
    "has had will would can could".split())


def englishness(t):
    t = unicodedata.normalize("NFKC", t).casefold()
    letters = sum(1 for ch in t if ch in string.ascii_lowercase)
    total = max(1, sum(1 for ch in t if ch.isalpha()))
    words = t.split()
    stops = sum(1 for w in words if w in STOPWORDS)
    return (letters / total, stops)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--corpus-root", default=integrity.DEFAULT_CORPUS_ROOT)
    ap.add_argument("--out", required=True)
    ap.add_argument("--split", default="selection",
                    choices=list(integrity.SPLITS))
    args = ap.parse_args(argv)

    corpus_root = args.corpus_root
    registry = integrity.load_registry(corpus_root)
    langs = integrity.frozen_languages(registry)
    digest = integrity.corpus_content_digest(corpus_root)
    header = integrity.run_header(
        engine="langid-baseline",
        model="u5-baseline/langid",
        revision="0" * 40,
        family="static-embedding",
        abstention={"family": "static-embedding",
                    "policy": "top1-cosine<0.5"},
        split=args.split,
        metric="cross",
        corpus_digest=digest,
        registry_sha=integrity.registry_sha(corpus_root),
        panel_split_digest=integrity.panel_split_digest(
            registry, args.split, langs),
        id_space=integrity.ID_SPACE_SEALED,
            artifact_digest=NO_ARTIFACT_DIGEST,
    )

    lines = [integrity.as_run_line(header)]
    for iso in langs:
        emit = integrity.sealed_emitter(corpus_root, args.split, iso, digest)
        texts = integrity.load_texts(corpus_root, iso)
        for case in integrity.load_cell(corpus_root, iso, args.split,
                                        "cross"):
            pool = integrity.case_pool(case)
            # full 16-id answer set; ranked by Englishness, deterministic
            ranked = sorted(pool,
                            key=lambda t: (-englishness(texts[t])[0],
                                           -englishness(texts[t])[1],
                                           t))
            lines.append(integrity.as_run_line(
                {"case_id": emit(case["id"]),
                 "ranked": [emit(t) for t in ranked]}))
        # unrelated probes carry no positive: the baseline abstains with
        # an empty ranking, so its fabrication panel is honest
        for probe in integrity.load_unrelated(corpus_root, iso):
            lines.append(integrity.as_run_line(
                {"case_id": emit(probe["id"]), "ranked": []}))
    with open(args.out, "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")
    print("wrote %d cross run entries -> %s" % (len(lines) - 1, args.out))


if __name__ == "__main__":
    sys.exit(main())
