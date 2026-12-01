#!/usr/bin/env python3
"""Count same-language and L<->eng link pairs per Tatoeba language.

Development probe over a local extraction of the pinned exports. Reads
`sentences.csv` (id<TAB>lang<TAB>text) and `links.csv` (id id) and prints the
languages that have at least `--min-pairs` of both link kinds.

The export directory is a required argument (R10-05): it lives outside the
repo, so a guessed location would only reproduce on the author's machine.
Deterministic, stdlib only, writes nothing.
"""
import argparse
import sys
from collections import defaultdict


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--export-dir", required=True,
                    help="directory holding sentences.csv and links.csv")
    ap.add_argument("--min-pairs", type=int, default=200)
    args = ap.parse_args(argv)

    base = args.export_dir
    lang_of = {}
    with open("%s/sentences.csv" % base, "r", encoding="utf-8") as fh:
        for line in fh:
            parts = line.rstrip("\n").split("\t")
            if len(parts) == 3:
                lang_of[int(parts[0])] = parts[1]

    same = defaultdict(int)
    cross = defaultdict(int)
    with open("%s/links.csv" % base, "r", encoding="utf-8") as fh:
        for line in fh:
            parts = line.split()
            if len(parts) != 2:
                continue
            a, b = int(parts[0]), int(parts[1])
            la, lb = lang_of.get(a), lang_of.get(b)
            if la is None or lb is None:
                continue
            if la == lb:
                same[la] += 1
            elif lb == "eng":
                cross[la] += 1
            elif la == "eng":
                cross[lb] += 1

    rows = sorted(set(same) | set(cross),
                  key=lambda l: (-min(same[l], cross[l]), -same[l]))
    print("%-10s %12s %12s" % ("lang", "same_lang", "eng_links"))
    for lang in rows:
        if same[lang] >= args.min_pairs and cross[lang] >= args.min_pairs:
            print("%-10s %12d %12d" % (lang, same[lang], cross[lang]))
    return 0


if __name__ == "__main__":
    sys.exit(main())