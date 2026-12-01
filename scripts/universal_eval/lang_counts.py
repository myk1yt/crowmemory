#!/usr/bin/env python3
"""Language sentence counts from an extracted Tatoeba sentence export.

Development probe. The export directory is a required argument (R10-05); with
no language arguments it prints the 200 largest counts, otherwise the counts
for the languages named.

The export directory may hold either `sentences.csv` (id, lang, text) or
`sentences_base.csv`. Both are accepted, and a two-column cut is tolerated:
the count only needs the id and language columns, so a file that carries text
uses the same code path.

Usage:
  python lang_counts.py --export-dir DIR [--file NAME] [lang ...]
"""
import argparse
import os
import sys
from collections import Counter


def count(path):
    counts = Counter()
    seen = 0
    with open(path, "r", encoding="utf-8") as fh:
        for line in fh:
            parts = line.rstrip("\n").split("\t")
            if len(parts) < 2:
                continue
            lang = parts[1]
            # A tab-separated export may carry a literal "\N" for a missing
            # language; it is not a language and must not be counted as one.
            if not lang or lang == "\\N":
                continue
            counts[lang] += 1
            seen += 1
    return counts, seen


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--export-dir", required=True,
                    help="directory holding the sentence export")
    ap.add_argument("--file", default=None,
                    help="export filename (default: sentences.csv if present, "
                         "else sentences_base.csv)")
    ap.add_argument("--top", type=int, default=200)
    ap.add_argument("langs", nargs="*", help="languages to report")
    args = ap.parse_args(argv)

    name = args.file
    if name is None:
        for candidate in ("sentences.csv", "sentences_base.csv"):
            if os.path.exists(os.path.join(args.export_dir, candidate)):
                name = candidate
                break
        else:
            raise SystemExit(
                "no sentence export in %s (looked for sentences.csv, "
                "sentences_base.csv)" % args.export_dir)
    counts, seen = count(os.path.join(args.export_dir, name))
    if seen == 0:
        raise SystemExit(
            "%s in %s has no usable rows; an export with no language column "
            "cannot be counted" % (name, args.export_dir))
    if args.langs:
        for lang in args.langs:
            print("%-10s %d" % (lang, counts.get(lang, 0)))
    else:
        for lang, n in counts.most_common(args.top):
            print("%-10s %d" % (lang, n))
    return 0


if __name__ == "__main__":
    sys.exit(main())