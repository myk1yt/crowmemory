#!/usr/bin/env python3
"""Count Tatoeba same-language and L<->eng link availability per language.

Reads the extracted Tatoeba exports (sentences_base.csv: id<TAB>lang<TAB>text,
links.csv: id<TAB>id) and reports, for every language with enough material:

  * sentences: total sentences in the language
  * same_lang_links: linked pairs where BOTH sentences are the same language
    (independent human re-translations of one source = genuine paraphrases)
  * eng_links: linked pairs between the language and English

Used to pick the 30 typologically diverse U5 languages that can fill
200 selection + 200 held-out pairs per metric cell without fabrication.
Deterministic, stdlib only. Development probe: it reads a local extraction of
the pinned exports and writes nothing.

The export directory is a required argument (R10-05): this is the one probe
whose input is not in the repo, so guessing a location would make its numbers
unreproducible on any other checkout.
"""
import argparse
import os
import sys
from collections import defaultdict


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--export-dir", required=True,
                    help="directory holding a sentence export and links.csv")
    ap.add_argument("--file", default=None,
                    help="sentence export (default: sentences.csv if present, "
                         "else sentences_base.csv)")
    ap.add_argument("--min-pairs", type=int, default=400)
    args = ap.parse_args(argv)

    base = args.export_dir
    name = args.file
    if name is None:
        for candidate in ("sentences.csv", "sentences_base.csv"):
            if os.path.exists(os.path.join(base, candidate)):
                name = candidate
                break
        else:
            raise SystemExit("no sentence export in %s" % base)
    sent_path = os.path.join(base, name)

    lang_of = {}
    skipped = 0
    with open(sent_path, "r", encoding="utf-8") as fh:
        for line in fh:
            parts = line.rstrip("\n").split("\t")
            if len(parts) < 2:
                continue
            sid, lang = parts[0], parts[1]
            # "\N" is the export's missing-value marker, not a language. A
            # column that is entirely \N means the wrong file was read; that
            # is reported rather than silently producing an empty table.
            if not lang or lang == "\\N":
                skipped += 1
                continue
            lang_of[int(sid)] = lang
    if not lang_of:
        raise SystemExit(
            "%s in %s has no usable language values (%d rows skipped as "
            "missing); pass --file with a full export"
            % (name, base, skipped))

    counts = defaultdict(lambda: [0, 0])  # lang -> [same_lang_links, eng_links]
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
                counts[la][0] += 1
            elif lb == "eng":
                counts[la][1] += 1
            elif la == "eng":
                counts[lb][1] += 1

    rows = sorted(counts.items(), key=lambda kv: (-kv[1][0], -kv[1][1]))
    print("%-10s %14s %12s" % ("lang", "same_lang", "eng_links"))
    for lang, (same, eng) in rows:
        if same >= args.min_pairs or eng >= args.min_pairs:
            print("%-10s %14d %12d" % (lang, same, eng))
    return 0


if __name__ == "__main__":
    sys.exit(main())