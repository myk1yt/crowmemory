#!/usr/bin/env python3
"""Authoring-time validator for fixtures/multilingual/corpus.json.

Never run by CTest. Reviewers re-run this to prove the frozen corpus obeys its
own declared policy (see corpus.json "policy"):

  1. 75 memories, 5 per language, 15 languages, valid registers.
  2. paraphrase and cross queries share zero tokens with their target memory;
     for zh/ja additionally zero shared character bigrams.
  3. exact queries identify exactly one memory (spaced: token dominance;
     zh/ja: substring of exactly one memory).
  4. unrelated queries share no content token with any memory.
  5. edge/mixed sections are structurally sound and NFD probes are not NFC.

Usage:  python validate_corpus.py [path/to/corpus.json]
        (defaults to corpus.json next to this script)
"""
import json
import re
import sys
import unicodedata
from pathlib import Path


def simple_lower(s: str) -> str:
    # Unicode simple case mapping (not full casefold): Python's str.lower()
    # uses the simple mapping for all single-codepoint cases except a small
    # documented set; the corpus avoids the multi-char exceptions (final sigma).
    return s.lower()


def tokens(s: str):
    s = simple_lower(unicodedata.normalize("NFC", s))
    return [t for t in re.split(r"[^0-9a-zÀ-ɏͰ-῿Ⰰ-퟿豈-﷏ﷰ-�]+", s) if t]


def bigrams(s: str):
    s = simple_lower(unicodedata.normalize("NFC", s))
    letters = [c for c in s if c.isalpha()]
    return {letters[i] + letters[i + 1] for i in range(len(letters) - 1)}


def overlap(a: str, b: str, la: str, lb: str):
    shared = set(tokens(a)) & set(tokens(b))
    if "zh" in (la, lb) or "ja" in (la, lb):
        shared |= bigrams(a) & bigrams(b)
    return shared


def content_tokens(s: str):
    return {t for t in tokens(s) if len(t) >= 4 and not t.isdigit()}


def main() -> int:
    path = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).with_name("corpus.json")
    d = json.loads(path.read_text(encoding="utf-8"))
    mems = d["memories"]
    errs, warns = [], []

    if len(mems) != 75:
        errs.append(f"expected 75 memories, got {len(mems)}")
    ids = [m["id"] for m in mems]
    if len(set(ids)) != len(ids):
        errs.append("duplicate memory ids")
    langs = {}
    for m in mems:
        langs.setdefault(m["lang"], []).append(m)
        if m["register"] not in ("arch", "bug", "style", "context", "life_avoid"):
            errs.append(f"{m['id']}: bad register {m['register']}")
        for f in ("key", "value", "exact", "paraphrase"):
            if not m[f].strip():
                errs.append(f"{m['id']}: empty {f}")
        if m["cross"]["query_lang"] == m["lang"]:
            errs.append(f"{m['id']}: cross query is same-language")
        for s in (m["key"], m["value"], m["exact"], m["paraphrase"], m["cross"]["query"]):
            if "�" in s:
                errs.append(f"{m['id']}: U+FFFD in text")
    for L in d["languages"]:
        if len(langs.get(L, [])) != 5:
            errs.append(f"language {L}: {len(langs.get(L, []))} memories")

    # 2. paraphrase / cross zero-overlap with target
    for m in mems:
        target = m["key"] + " " + m["value"]
        sh = overlap(m["paraphrase"], target, m["lang"], m["lang"])
        if sh:
            errs.append(f"para overlap {m['id']}: {sorted(sh)[:6]}")
        sh = overlap(m["cross"]["query"], target, m["cross"]["query_lang"], m["lang"])
        if sh:
            errs.append(f"cross overlap {m['id']}: {sorted(sh)[:6]}")
        for o in mems:
            if o["id"] == m["id"]:
                continue
            other = o["key"] + " " + o["value"]
            for q, ql, kind in ((m["paraphrase"], m["lang"], "para"),
                                (m["cross"]["query"], m["cross"]["query_lang"], "cross")):
                hit = content_tokens(q) & content_tokens(other)
                if hit:
                    warns.append(f"{kind} {m['id']} content-hits {o['id']}: {sorted(hit)[:5]}")

    # 3. exact identifies one memory
    for m in mems:
        target = m["key"] + " " + m["value"]
        q = m["exact"]
        if m["lang"] in ("zh", "ja", "th"):
            hits = [o["id"] for o in mems if q in (o["key"] + " " + o["value"])]
            if hits != [m["id"]]:
                errs.append(f"exact substring {m['id']} matches {hits}")
        else:
            qt, tt = set(tokens(q)), set(tokens(target))
            if not qt <= tt:
                errs.append(f"exact not subset {m['id']}: {sorted(qt - tt)}")
            for o in mems:
                if o["id"] == m["id"]:
                    continue
                a = len(qt & set(tokens(o["key"] + " " + o["value"])))
                if a >= len(qt):
                    errs.append(f"exact {m['id']} fully collides {o['id']}")

    # 4. unrelated
    for u in d["unrelated"]:
        for m in mems:
            hit = content_tokens(u["query"]) & content_tokens(m["key"] + " " + m["value"])
            if hit:
                errs.append(f"unrelated {u['query'][:24]!r} content-hits {m['id']}: {sorted(hit)[:5]}")
            sh = overlap(u["query"], m["key"] + " " + m["value"], u["lang"], m["lang"])
            if sh:
                warns.append(f"unrelated {u['query'][:24]!r} overlaps {m['id']}: {sorted(sh)[:5]}")

    # 5. edge cases / mixed
    names = set()
    for e in d["edge_cases"]:
        if e["name"] in names:
            errs.append("duplicate edge name " + e["name"])
        names.add(e["name"])
        if not e["match"]:
            errs.append("edge " + e["name"] + " has no match query")
        for q in e["match"] + e["forbid"]:
            if not q.strip():
                errs.append(f"edge {e['name']}: empty query")
            if "�" in q:
                errs.append(f"edge {e['name']}: U+FFFD in query")
        if e["name"].startswith("nfc_"):
            if not any(q != unicodedata.normalize("NFC", q) for q in e["match"]):
                errs.append(f"edge {e['name']}: needs a decomposed (NFD) match probe")
    for mx in d["mixed"]:
        keys = {mm["key"] for mm in mx["memories"]}
        if mx["expect_key"] not in keys or mx["control_expect_key"] not in keys:
            errs.append("mixed " + mx["name"] + ": expect_key not in memories")

    print(f"memories={len(mems)} unrelated={len(d['unrelated'])} edge={len(d['edge_cases'])} mixed={len(d['mixed'])}")
    print(f"ERRORS={len(errs)}")
    for e in errs:
        print("  E", e)
    print(f"WARNINGS={len(warns)}")
    for w in warns:
        print("  W", w)
    return 1 if errs else 0


if __name__ == "__main__":
    sys.exit(main())
