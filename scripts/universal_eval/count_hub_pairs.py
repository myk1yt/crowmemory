#!/usr/bin/env python3
"""Count English-hub co-translation groups per language.

For every English sentence, how many same-language translations it has; two or
more forms a paraphrase-pair source. Reports languages with at least
`--min-pairs` hub pairs.

Development probe over a local extraction of the pinned exports. The export
directory is a required argument (R10-05). Deterministic, stdlib only, writes
nothing.
"""
import argparse
import sys
from collections import defaultdict


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--export-dir", required=True,
                    help="directory holding sentences.csv and links.csv")
    ap.add_argument("--min-pairs", type=int, default=200)
    ap.add_argument("--pair-cap", type=int, default=64,
                    help="cap per hub group, matching the builder's cap")
    args = ap.parse_args(argv)

    base = args.export_dir
    lang_of = {}
    with open("%s/sentences.csv" % base, "r", encoding="utf-8") as fh:
        for line in fh:
            p = line.rstrip("\n").split("\t")
            if len(p) == 3:
                lang_of[int(p[0])] = p[1]

    hubs = defaultdict(lambda: defaultdict(list))  # lang -> hub -> [sids]
    with open("%s/links.csv" % base, "r", encoding="utf-8") as fh:
        for line in fh:
            p = line.split()
            if len(p) != 2:
                continue
            a, b = int(p[0]), int(p[1])
            la, lb = lang_of.get(a), lang_of.get(b)
            if lb == "eng" and la and la != "eng":
                hubs[la][b].append(a)
            elif la == "eng" and lb and lb != "eng":
                hubs[lb][a].append(b)

    print("%-10s %12s" % ("lang", "hub_pairs"))
    rows = []
    for lang, hubmap in hubs.items():
        pairs = 0
        for members in hubmap.values():
            k = len(members)
            if k >= 2:
                pairs += min(k * (k - 1) // 2, args.pair_cap)
        if pairs >= args.min_pairs:
            rows.append((lang, pairs))
    for lang, pairs in sorted(rows, key=lambda x: -x[1]):
        print("%-10s %12d" % (lang, pairs))
    return 0


if __name__ == "__main__":
    sys.exit(main())