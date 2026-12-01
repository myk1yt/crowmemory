#!/usr/bin/env python3
"""Bounded U5-C source ingestion + arm census (owner decision C).

Ingests a *bounded* prefix of HPLT Monolingual v3 (CC0-packaged web text) for
the 11 C-list languages, pins URL/bytes/SHA256/license/provenance, extracts
records deterministically, and runs the arm census to measure exactly what the
new source adds to the frozen U5 binding gates.

Binding gates per language (from the frozen tally, ``scratch/u5_tally.out``):

    atoms      >= 6000          (bounded co-translation source-group atoms)
    para_pairs >= 1600          (intra-atom paraphrase pairs)
    cross_pairs>= 1600          (L<->eng translation pairs)
    need = 2 * (N_PER_CELL + SURPLUS) = 2 * (200 + 600) = 1600

Structural fact this tool measures: ``build_u5_corpus.build_atoms`` builds
atoms only from co-translation *link edges* (English-hub sharing + same-language
edges in Tatoeba ``links.csv``). A monolingual web corpus (HPLT) contributes
sentences but ZERO link edges, so it cannot create a single new atom and cannot
create a single new paraphrase pair. The arm census therefore reports a
``+pool / +0 atoms / +0 para_pairs / +0 cross_pairs`` delta and the 11 languages
remain below the atom ceiling regardless of HPLT volume.

No production code, no config, no shipped fixture is modified. All outputs land
under ``scratch/u5_hplt/``. Deterministic given pinned bytes + ``CROW_TEST_NOW``.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import sys
import time
import urllib.request
import urllib.error

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_u5_corpus as B  # noqa: E402

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SCRATCH = os.path.join(REPO_ROOT, "scratch", "u5_hplt")

HPLT_BASE = "https://data.hplt-project.org/three/sorted"
HPLT_LICENSE = "CC0-1.0 (packaging/curation waiver)"
HPLT_RIGHTS_NOTE = (
    "HPLT waives the packaging/curation under CC0 but does NOT own the "
    "underlying web text; a takedown policy applies. Underlying web-text "
    "rights are not cleared (HPLT dataset paper, arXiv:2403.14009).")

# U5 iso -> HPLT v3 sorted code. None = language absent from HPLT v3.
# Verified by HEAD on <HPLT_BASE>/<code>.map (2026-12-01): 10/11 present;
# Yiddish (yid) absent under yid_Hebr / yid_Latn / yi_Hebr / yiid_Hebr -> gap.
C_LANGS = {
    "cmn": "cmn_Hans",
    "ara": "arb_Arab",
    "vie": "vie_Latn",
    "bul": "bul_Cyrl",
    "hin": "hin_Deva",
    "ben": "ben_Beng",
    "kor": "kor_Hang",
    "ind": "ind_Latn",
    "ron": "ron_Latn",
    "yid": None,
    "nob": "nob_Latn",
}

MAX_BYTES = 4 * 1024 * 1024     # bounded download cap per language (4 MiB)
MAX_RECORDS = 2000              # bounded deterministic extraction per language


def sha256_bytes(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def bounded_download(url: str, max_bytes: int, dest: str, timeout: int = 60):
    """Fetch at most ``max_bytes`` from ``url``. Returns (bytes, sha256).

    Uses an HTTP Range request when the server honours it (206) and always caps
    the read at ``max_bytes``, so a 45 GiB shard is never pulled whole.
    """
    req = urllib.request.Request(
        url, headers={"Range": "bytes=0-%d" % (max_bytes - 1),
                      "User-Agent": "crow-u5c-ingest/1.0"})
    data = b""
    status = None
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            status = resp.status
            buf = io.BytesIO()
            while buf.tell() < max_bytes:
                chunk = resp.read(min(65536, max_bytes - buf.tell()))
                if not chunk:
                    break
                buf.write(chunk)
            data = buf.getvalue()
    except urllib.error.HTTPError as e:
        return {"ok": False, "status": e.code, "error": str(e)}
    except Exception as e:  # noqa: BLE001
        return {"ok": False, "status": status, "error": repr(e)}
    with open(dest, "wb") as fh:
        fh.write(data)
    return {"ok": True, "status": status, "bytes": len(data),
            "sha256": sha256_bytes(data)}


def extract_records(zst_path: str, max_records: int):
    """Deterministically extract complete JSONL records from a zstd prefix.

    The prefix may be a truncated zstd frame; the streaming decompressor yields
    whatever complete records precede the truncation and then stops. Given the
    pinned bytes this is byte-for-byte reproducible.
    """
    import zstandard  # local tooling dependency (pinned in report)
    out = []
    with open(zst_path, "rb") as fh:
        raw = fh.read()
    dctx = zstandard.ZstdDecompressor()
    try:
        dec = dctx.decompressobj()
        text = dec.decompress(raw).decode("utf-8", "replace")
    except Exception:
        # truncated frame: fall back to incremental reader
        text = ""
        try:
            stream = dctx.stream_reader(io.BytesIO(raw))
            chunks = []
            while len(out) < max_records:
                c = stream.read(65536)
                if not c:
                    break
                chunks.append(c)
            text = b"".join(chunks).decode("utf-8", "replace")
        except Exception:
            pass
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            rec = json.loads(line)
        except Exception:
            break  # truncated tail record; stop deterministically
        if isinstance(rec, dict) and rec.get("text"):
            out.append({
                "hplt_id": rec.get("id"),
                "text": rec["text"],
                "doc_url": rec.get("u") or rec.get("url"),
                "lang": (rec.get("lang") or [None])[0],
                "prob": (rec.get("prob") or [None])[0],
            })
        if len(out) >= max_records:
            break
    return out


def census_baseline(iso, lang_of, text_of, same, cross, hubs, deg):
    """(pool, atoms, para_pairs, cross_pairs) exactly as scratch/u5_tally.py."""
    atom_of, atoms, oversized, _mh = B.build_atoms(iso, same, hubs)
    pool = [s for s, l in lang_of.items() if l == iso
            and B.MIN_LEN <= len(text_of[s].strip()) <= B.MAX_LEN
            and deg.get(s, 0) <= B.ADJ_CAP and s not in oversized]
    pairs = B.para_pairs_for(iso, atoms, text_of,
                             lambda s: B.normalize(text_of[s].strip()))
    cpre = [1 for a, b in cross.get(iso, [])
            if lang_of.get(b) == "eng"
            and B.MIN_LEN <= len(text_of[a].strip()) <= B.MAX_LEN
            and B.MIN_LEN <= len(text_of[b].strip()) <= B.MAX_LEN
            and abs(len(text_of[a].strip()) - len(text_of[b].strip())) >= 1]
    return {"pool": len(pool), "atoms": len(atoms),
            "para_pairs": len(pairs), "cross_pairs": len(cpre),
            "atom_of": atom_of, "atoms_map": atoms, "oversized": oversized}


def run_census(c_langs, hplt_extracted):
    """Baseline vs augmented (HPLT-as-unlinked-nodes) binding metrics.

    Loads the FULL frozen language universe so the baseline absolute counts
    match the authoritative ``scratch/u5_tally.out``; only ``c_langs`` rows are
    reported. The measured quantity is the DELTA (HPLT-injected minus baseline),
    which is universe-independent.
    """
    universe = {iso for iso, _, _, _ in B.LANGUAGES} | {"eng"}
    exports = B.DEFAULT_EXPORTS
    lang_of, text_of = B.load_sentences(exports, universe)
    same, cross, hubs, deg, _adj = B.load_links(exports, lang_of, universe)

    rows = []
    for iso in c_langs:
        base = census_baseline(iso, lang_of, text_of, same, cross, hubs, deg)
        # Augment: inject HPLT sentences as brand-new UNLINKED sids.
        sid = 900_000_000
        a_lang = dict(lang_of)
        a_text = dict(text_of)
        a_deg = dict(deg)
        added = 0
        for rec in hplt_extracted.get(iso, []):
            a_lang[sid] = iso
            a_text[sid] = rec["text"]
            a_deg[sid] = 0          # monolingual: no link edges
            sid += 1
            added += 1
        aug = census_baseline(iso, a_lang, a_text, same, cross, hubs, a_deg)
        rows.append({
            "iso": iso,
            "pool_before": base["pool"], "pool_after": aug["pool"],
            "atoms_before": base["atoms"], "atoms_after": aug["atoms"],
            "para_before": base["para_pairs"], "para_after": aug["para_pairs"],
            "cross_before": base["cross_pairs"], "cross_after": aug["cross_pairs"],
            "hplt_sentences_added": added,
            "atoms_delta": aug["atoms"] - base["atoms"],
            "para_delta": aug["para_pairs"] - base["para_pairs"],
            "cross_delta": aug["cross_pairs"] - base["cross_pairs"],
            "atoms_gap_to_6000": max(0, 6000 - aug["atoms"]),
            "para_gap_to_1600": max(0, 1600 - aug["para_pairs"]),
            "binding_pass": (aug["atoms"] >= 6000 and
                             aug["para_pairs"] >= 1600 and
                             aug["cross_pairs"] >= 1600),
        })
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=SCRATCH)
    ap.add_argument("--max-bytes", type=int, default=MAX_BYTES)
    ap.add_argument("--max-records", type=int, default=MAX_RECORDS)
    ap.add_argument("--skip-download", action="store_true",
                    help="reuse already-downloaded prefixes under --out")
    ap.add_argument("--census", action="store_true",
                    help="run the (slow) Tatoeba arm census after download")
    ap.add_argument("--langs", default=",".join(C_LANGS))
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    langs = [x for x in args.langs.split(",") if x]

    # ---- Phase 1: bounded download + pin + deterministic extraction
    provenance = {
        "schema": "crow-u5c-source-inputs/1",
        "generated_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "hplt_license": HPLT_LICENSE,
        "hplt_rights_note": HPLT_RIGHTS_NOTE,
        "hplt_base": HPLT_BASE,
        "bounds": {"max_bytes_per_lang": args.max_bytes,
                   "max_records_per_lang": args.max_records},
        "languages": {},
    }
    extracted = {}
    for iso in langs:
        code = C_LANGS.get(iso)
        entry = {"u5_iso": iso, "hplt_code": code}
        if code is None:
            entry["status"] = "ABSENT_FROM_HPLT_V3"
            entry["note"] = ("Yiddish not published under HPLT v3 sorted "
                             "release (yid_Hebr/yid_Latn/yi_Hebr all 404); "
                             "reported as a gap, NOT silently substituted.")
            provenance["languages"][iso] = entry
            print("%-4s ABSENT from HPLT v3 -> gap (no substitute)" % iso,
                  flush=True)
            continue
        map_url = "%s/%s.map" % (HPLT_BASE, code)
        try:
            with urllib.request.urlopen(
                    urllib.request.Request(
                        map_url, headers={"User-Agent": "crow-u5c-ingest/1.0"}),
                    timeout=30) as r:
                shard_urls = [ln.strip()
                              for ln in r.read().decode().splitlines()
                              if ln.strip().startswith("http")]
        except Exception as e:  # noqa: BLE001
            entry["status"] = "MAP_FETCH_FAILED"
            entry["error"] = repr(e)
            provenance["languages"][iso] = entry
            continue
        shard = shard_urls[0] if shard_urls else None
        entry["map_url"] = map_url
        entry["shard_url"] = shard
        entry["shard_count"] = len(shard_urls)
        if shard is None:
            entry["status"] = "NO_SHARDS"
            provenance["languages"][iso] = entry
            continue
        dest = os.path.join(args.out, "%s.prefix.jsonl.zst" % iso)
        if args.skip_download and os.path.isfile(dest):
            raw = open(dest, "rb").read()
            dl = {"ok": True, "status": "cached", "bytes": len(raw),
                  "sha256": sha256_bytes(raw)}
        else:
            dl = bounded_download(shard, args.max_bytes, dest)
        entry["download"] = dl
        if not dl.get("ok"):
            entry["status"] = "DOWNLOAD_FAILED"
            provenance["languages"][iso] = entry
            print("%-4s download failed: %s" % (iso, dl), flush=True)
            continue
        recs = extract_records(dest, args.max_records)
        extracted[iso] = recs
        ext_path = os.path.join(args.out, "%s.extracted.jsonl" % iso)
        with open(ext_path, "w", encoding="utf-8") as fh:
            for r in recs:
                fh.write(json.dumps(r, ensure_ascii=False) + "\n")
        entry["status"] = "OK"
        entry["extracted_records"] = len(recs)
        entry["extracted_sha256"] = sha256_bytes(
            open(ext_path, "rb").read())
        entry["record_schema_fields"] = sorted({k for r in recs[:50]
                                                for k in r})
        entry["has_translation_link_field"] = False   # monolingual web docs
        provenance["languages"][iso] = entry
        print("%-4s %-10s bytes=%d sha=%s records=%d"
              % (iso, code, dl["bytes"], dl["sha256"][:16], len(recs)),
              flush=True)

    pin_path = os.path.join(args.out, "source_inputs_u5c.json")
    with open(pin_path, "w", encoding="utf-8") as fh:
        json.dump(provenance, fh, ensure_ascii=False, indent=2, sort_keys=True)
        fh.write("\n")
    print("PINNED", pin_path, flush=True)

    # ---- Phase 2: arm census (slow; Tatoeba load)
    if args.census:
        c_langs = [x for x in langs if C_LANGS.get(x) is not None]
        rows = run_census(c_langs, extracted)
        census_path = os.path.join(args.out, "census_u5c.json")
        with open(census_path, "w", encoding="utf-8") as fh:
            json.dump({"schema": "crow-u5c-arm-census/1",
                       "rows": rows}, fh, ensure_ascii=False, indent=2,
                      sort_keys=True)
            fh.write("\n")
        hdr = ("%-4s %8s %8s %6s %7s %7s %6s %6s %6s %6s %6s %6s  %s"
               % ("iso", "poolB", "poolA", "dPool", "atomB", "atomA",
                  "dB", "paraB", "paraA", "dP", "gapA", "gapP", "pass"))
        print(hdr)
        for r in rows:
            print("%-4s %8d %8d %+6d %7d %7d %+6d %7d %7d %+6d %6d %6d  %s"
                  % (r["iso"], r["pool_before"], r["pool_after"],
                     r["pool_after"] - r["pool_before"],
                     r["atoms_before"], r["atoms_after"], r["atoms_delta"],
                     r["para_before"], r["para_after"], r["para_delta"],
                     r["atoms_gap_to_6000"], r["para_gap_to_1600"],
                     "PASS" if r["binding_pass"] else "BLOCKED"))
        print("CENSUS", census_path, flush=True)


if __name__ == "__main__":
    main()
