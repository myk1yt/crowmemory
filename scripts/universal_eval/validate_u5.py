#!/usr/bin/env python3
"""Validate the delivered U5 universal corpus + registry (GAHS v4).

Scheduled by tests/test_recall_precision.py (R10-03): that pytest gate runs
this module as a subprocess and fails the suite on exit != 0. Never run by
CTest (native_tests/ stays Python-free).

Checks (each failure is a named error, exit 1):

  1.  corpus files present and shaped: exactly 200 cases per split/metric,
      unique opaque case ids, ids address existing texts, 15 negatives per
      case, no positive inside the negative list, Tatoeba src ids on every
      case and probe.
  2.  content-hash id integrity (G4): every text id equals
      t+sha256(lang|norm)[:12] for lang in {iso, eng}; no case/probe id is
      reproducible from the LEGACY structured-tuple recipe
      opaque_id(kind, iso, split, metric, i) (regression guard against
      sequential/public-metadata answer keys).
  3.  GLOBAL selection/held-out disjointness (R8-01).
  4.  source-group disjointness (R10-02, G1): bounded per-language atoms
      (hub co-translation groups union same-language link components,
      ATOM_MAX cap) and delivered English stars never have delivered role
      members in two of {selection, held_out, probe}; oversized components
      are excluded from eligibility, never split. Residual undelivered
      cross-language hub spans are reported, not failed (GLM ruling).
  5.  split_hashes equal the SHA-256 of the canonical JSON of the delivered
      split member lists and differ per language.
  6.  near-duplicate audit recomputation per language: 0 duplicates and
      0 char 4-gram Jaccard>0.95 between any query and any other pair's
      document (own positive excluded).
  7.  registry gate mirror of the C++ registry_gate_check plus R10-09
      authorship coherence: author_kind == "human", translation_author
      nonempty and model-free, model_under_eval_authored False,
      source_inputs_sha256 matches source_inputs.json.
  8.  unrelated probes (R8-10): sealed mapping (hash matches), query texts
      never appear in any split case anywhere, pool texts never appear in
      any split case anywhere, query/pool groups disjoint from case groups.
  9.  tatoeba_ids.json present per language and covers every text id; src
      ids coherent with tatoeba_ids (tid_sid[q] == src[0], etc.).
  10. MANIFEST.sha256: every listed file exists (fail on missing) and every
      corpus/registry/oracle file on disk is pinned (R8-11/R9-09 guard).
  11. R10-09 real digest checks: every recorded digest is 64-lowercase-hex;
      registry export digests equal the builder pins; when the pinned
      exports are on disk, the archives are re-hashed against the pins and
      the extracted CSVs are RE-EXTRACTED from the verified archives and
      compared (source_inputs.json member digests).
  12. nonsemantic-oracle gauntlet recompute (content-free): sid order,
      delivered text content/position, length and (with exports) link-degree
      oracles must stay within the frozen chance-derived bounds on both splits:
        panel macro R@3 <= 0.2018, panel macro R@1 <= 0.0713,
        worst-language R@3 <= 0.2979 (GLM bounds, no semantic floors).
      Split-parity classifiers must stay <= 0.5183 accuracy. Lexical
      baselines are recorded (no chance ceiling) and exported by
      oracle_gauntlet.py for selector baseline enforcement.

Stdlib only. Paths are repo-relative (R8-12): the repo root is derived from
this file's location; --fixtures overrides. --skip-exports skips the
export-dependent checks (groups, degrees, archive re-derivation) for fast
mutation proofs; the scheduled pytest gate runs the full check set.
"""
import argparse
import hashlib
import json
import os
import re
import sys
import tarfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_u5_corpus as gahs  # noqa: E402
import integrity  # noqa: E402

REPO_ROOT = os.path.dirname(os.path.dirname(
    os.path.dirname(os.path.abspath(__file__))))
FIX = os.path.join(REPO_ROOT, "native_tests", "fixtures")
DEFAULT_EXPORTS = os.path.join(REPO_ROOT, "scratch", "u5_tatoeba")
N_PER_CELL = 200
ID_RE = re.compile(r"^u5-[0-9a-f]{20}$")
TID_RE = re.compile(r"^t[0-9a-f]{12}$")
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")

# frozen chance-derived oracle bounds (GLM; pool size 16 -> chance 1/16, 3/16)
# pooled constants derive at n = 12,000 per metric (both splits); cell
# constants at n = 6,000; worst-language at n = 200. No semantic floor is
# referenced or tuned by any of these.
PANEL_MACRO_R3_MAX = 0.2018
PANEL_MACRO_R1_MAX = 0.0713
CELL_MICRO_R3_MAX = 0.2077
CELL_MICRO_R1_MAX = 0.0750
WORST_LANG_R3_MAX = 0.2979
SPLIT_PARITY_MAX = 0.5183

failures = []


def check(cond, what):
    if not cond:
        failures.append(what)
        print("FAIL " + what)


def jdump(obj):
    return (json.dumps(obj, ensure_ascii=False, sort_keys=True,
                       separators=(",", ":")) + "\n").encode("utf-8")


def sha(b):
    if isinstance(b, str):
        b = b.encode("utf-8")
    return hashlib.sha256(b).hexdigest()


def normalize(t):
    t = __import__("unicodedata").normalize("NFKC", t).casefold()
    return " ".join(t.split())


def grams(t, n=4):
    t = normalize(t).replace(" ", "")
    if len(t) <= n:
        return frozenset([t]) if t else frozenset()
    return frozenset(t[i:i + n] for i in range(len(t) - n + 1))


def load(lang_dir, fname):
    path = os.path.join(lang_dir, fname)
    try:
        with open(path, "r", encoding="utf-8") as fh:
            return json.load(fh)
    except (OSError, ValueError) as exc:
        check(False, "invalid JSON in %s: %s (fail-closed)" % (path, exc))
        raise SystemExit(1)


def rank_hits(pool, key, pos, descending):
    order = sorted(pool, key=key, reverse=descending)
    return (1 if order[0] == pos else 0,
            1 if pos in order[:3] else 0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fixtures", default=FIX)
    ap.add_argument("--exports-dir", default=DEFAULT_EXPORTS)
    ap.add_argument("--skip-exports", action="store_true",
                    help="skip group/degree/archive checks (mutation proofs "
                         "only; the scheduled gate always runs full)")
    args = ap.parse_args()
    fix = args.fixtures
    univ = os.path.join(fix, "universal")
    exports_dir = args.exports_dir
    use_exports = (not args.skip_exports) and os.path.isdir(exports_dir)

    check(os.path.isdir(univ), "missing universal fixture dir")
    check(os.path.isfile(os.path.join(univ, "corpus_registry.json")),
          "missing corpus_registry.json")
    if failures:
        raise SystemExit(1)

    with open(os.path.join(univ, "corpus_registry.json"), "r",
              encoding="utf-8") as fh:
        reg = json.load(fh)

    # ---------------- registry gate + R10-09 authorship coherence
    disk_langs = set()
    corpus_dir = os.path.join(univ, "corpus")
    if os.path.isdir(corpus_dir):
        for d in sorted(os.listdir(corpus_dir)):
            if os.path.isdir(os.path.join(corpus_dir, d)):
                disk_langs.add(d)
    reg_langs = [l["iso_code"] for l in reg.get("languages", [])]
    check(len(reg_langs) == 30 and len(set(reg_langs)) == 30,
          "registry must contain exactly 30 unique languages")
    check(set(reg_langs) == disk_langs,
          "disk/registry language set mismatch: only-disk=%s only-registry=%s"
          % (sorted(disk_langs - set(reg_langs)),
             sorted(set(reg_langs) - disk_langs)))
    check(reg.get("status") == "delivery", "registry status not delivery")
    check(len(disk_langs) == 30, "disk must contain exactly 30 languages")
    check(reg.get("sign_symmetry_deviations_total") == 0,
          "registry sign-symmetry deviations must be zero")
    check(reg.get("sign_symmetry_checked_cases") == 30 * 4 * N_PER_CELL,
          "registry sign-symmetry checked-case count is incomplete")
    check(bool(reg.get("sources", {}).get("attribution")),
          "registry attribution missing (R8-11)")
    check(reg.get("sampling_design") == "gahs-v4",
          "registry sampling_design is not gahs-v4")
    check("strictly beat" in reg.get("oracle_gauntlet", {}).get(
        "lexical_baselines", ""),
        "registry does not require strict frozen-oracle baseline beating")
    for name, digest in (reg.get("sources", {}).get(
            "export_digests_sha256", {}) or {}).items():
        check(isinstance(digest, str) and bool(HEX64_RE.match(digest)),
              "bad digest record for %s (R10-09: must be 64 lowercase hex)"
              % name)
        pin = gahs.SOURCES.get(name, {}).get("sha256")
        check(pin == digest,
              "registry export digest for %s differs from builder pin"
              % name)
    src_inputs_path = os.path.join(univ, "source_inputs.json")
    check(os.path.isfile(src_inputs_path), "missing source_inputs.json")
    if os.path.isfile(src_inputs_path):
        with open(src_inputs_path, "r", encoding="utf-8") as fh:
            src_inputs = json.load(fh)
        check(reg.get("source_inputs_sha256") ==
              src_inputs.get("record_sha256"),
              "registry source_inputs_sha256 mismatch")
        check(set(src_inputs.get("inputs") or {}) == set(gahs.SOURCES),
              "source_inputs must cover exactly the two pinned archives")
        for name, meta in (src_inputs.get("inputs") or {}).items():
            check(isinstance(meta.get("archive_sha256"), str) and
                  bool(HEX64_RE.match(meta.get("archive_sha256", ""))),
                  "source_inputs %s archive digest malformed" % name)
            check(isinstance(meta.get("member_sha256"), str) and
                  bool(HEX64_RE.match(meta.get("member_sha256", ""))),
                  "source_inputs %s member digest malformed" % name)
            check(meta.get("archive_sha256") == gahs.SOURCES.get(
                name, {}).get("sha256"),
                "source_inputs %s archive digest != builder pin" % name)
        check(src_inputs.get("record_sha256") == sha(
            jdump(src_inputs.get("inputs"))),
            "source_inputs record digest mismatch")

    # ---------------- corpus walk
    global_sel, global_held = set(), set()
    fams, tfams = [], []
    gate_passing = 0
    lang_payloads = {}
    role_split = {}          # sid -> set of role splits (global)
    sid_tid_lang = {}        # sid -> (iso, tid)
    delivered_sid_lang = {}  # sid -> source language from sentences.csv
    sign_checked = sign_deviations = 0

    for iso in sorted(disk_langs & set(reg_langs)):
        entry = next(l for l in reg["languages"] if l["iso_code"] == iso)
        lang_dir = os.path.join(corpus_dir, iso)
        texts = load(lang_dir, "texts.json")
        tid_sid = load(lang_dir, "tatoeba_ids.json")
        check(set(tid_sid) == set(texts),
              "%s tatoeba_ids.json does not cover every text id (R8-06)"
              % iso)
        cases = {}
        split_ids = {"selection": set(), "held_out": set()}
        split_texts = {"selection": set(), "held_out": set()}
        for tid, t in texts.items():
            check(TID_RE.match(tid) is not None,
                  "%s text id not content-hash shaped: %s" % (iso, tid))
            n = normalize(t)
            ok_id = (tid == gahs.text_id(iso, n) or
                     tid == gahs.text_id("eng", n))
            check(ok_id,
                  "%s text id %s is not the content hash of its text" %
                  (iso, tid))
            sid = tid_sid.get(tid)
            if sid is not None:
                prev = sid_tid_lang.get(sid)
                if prev is not None:
                    check(prev == (iso, tid),
                          "sid %s maps to two text ids" % sid)
                sid_tid_lang[sid] = (iso, tid)
        for split in ("selection", "held_out"):
            for metric in ("paraphrase", "cross"):
                clist = load(lang_dir, "%s.%s.json" % (split, metric))
                cases[(split, metric)] = clist
                check(len(clist) == N_PER_CELL,
                      "%s %s.%s n=%d != %d"
                      % (iso, split, metric, len(clist), N_PER_CELL))
                for c in clist:
                    check(ID_RE.match(c["id"]) is not None,
                          "%s case id not opaque: %s" % (iso, c["id"]))
                    check(isinstance(c.get("src"), list) and
                          len(c["src"]) == 2 and
                          all(isinstance(s, int) for s in c["src"]),
                          "%s case missing Tatoeba src ids (R8-06)" % iso)
                    for key in ("q", "pos"):
                        check(c[key] in texts,
                              "%s case missing %s text" % (iso, key))
                        check(c[key] in tid_sid,
                              "%s case %s lacks Tatoeba id (R8-06)"
                              % (iso, key))
                    check(tid_sid.get(c["q"]) == c["src"][0] and
                          tid_sid.get(c["pos"]) == c["src"][1],
                          "%s case %s src ids incoherent with "
                          "tatoeba_ids.json (R10-09)" % (iso, c["id"]))
                    check(len(c["neg"]) == 15, "%s bad neg count" % iso)
                    check(len(set(c["neg"])) == 15,
                          "%s duplicate negative ids" % iso)
                    check(c["pos"] not in c["neg"],
                          "%s positive inside negatives" % iso)
                    check(c["q"] not in c["neg"],
                          "%s query inside negatives" % iso)
                    pair_a, pair_b = sorted(c["src"])
                    case_key = "%s|%s|%s|%s|%s" % (
                        iso, split, metric, pair_a, pair_b)
                    above, below, k = gahs.sign_counts(
                        case_key, c["src"][0], c["src"][1],
                        [tid_sid[t] for t in c["neg"]])
                    sign_checked += 1
                    if above != k or below != gahs.N_NEG - k:
                        sign_deviations += 1
                        check(False, "%s case %s id-symmetric negative "
                              "deviation: above=%d below=%d target=%d"
                              % (iso, c["id"], above, below, k))
                    for t in c["neg"]:
                        check(t in texts, "%s missing neg text" % iso)
                        check(t in tid_sid,
                              "%s negative lacks Tatoeba id" % iso)
                        split_ids[split].add(t)
                        role_split.setdefault(tid_sid[t], set()).add(split)
                    split_ids[split].update([c["q"], c["pos"]])
                    role_split.setdefault(tid_sid[c["q"]], set()).add(split)
                    role_split.setdefault(tid_sid[c["pos"]], set()).add(split)
                    split_texts[split].update(
                        normalize(texts[t]) for t in
                        [c["q"], c["pos"]] + c["neg"])
        all_ids = [c["id"] for c in cases[("selection", "paraphrase")] +
                   cases[("held_out", "paraphrase")] +
                   cases[("selection", "cross")] +
                   cases[("held_out", "cross")]]
        check(len(set(all_ids)) == len(all_ids), "%s duplicate case ids" % iso)

        # ---- legacy-recipe id regression guard (G4): no delivered id may be
        # reproducible from the legacy structured-tuple recipe
        # opaque_id(kind, iso, split, metric, i) with salt "u5-id-v2".
        legacy = set()
        for split in ("selection", "held_out"):
            for metric in ("paraphrase", "cross"):
                for i in range(N_PER_CELL):
                    legacy.add("u5-" + sha("|".join(
                        ["u5-id-v2", "case", iso, split, metric, str(i)])
                    )[:20])
        check(not (set(all_ids) & legacy),
              "%s case ids reproduce a legacy structured-tuple recipe" % iso)

        # split hashes
        for split in ("selection", "held_out"):
            payload = {
                "paraphrase": cases[(split, "paraphrase")],
                "cross": cases[(split, "cross")],
            }
            got = sha(jdump(payload))
            check(entry["split_hashes"][split] == got,
                  "%s %s split hash mismatch" % (iso, split))
        check(entry["split_hashes"]["selection"] !=
              entry["split_hashes"]["held_out"],
              "%s split hashes identical" % iso)
        check(entry.get("sign_symmetry", {}).get("deviations") == 0,
              "%s registry sign_symmetry deviations not zero" % iso)
        check(entry.get("sign_symmetry", {}).get("checked_cases") ==
              N_PER_CELL * 4,
              "%s registry sign_symmetry checked cases incomplete" % iso)

        # leakage audit recomputation
        by_split = {"selection": cases[("selection", "paraphrase")] +
                                 cases[("selection", "cross")],
                    "held_out": cases[("held_out", "paraphrase")] +
                                cases[("held_out", "cross")]}
        norm = {t: normalize(v) for t, v in texts.items()}
        gram = {}
        dup = near = 0
        entries = []
        for split, clist in by_split.items():
            for i, c in enumerate(clist):
                entries.append((split, i, c["q"], c["pos"]))
        docs = [(s, i, d) for s, i, q, d in entries]
        for s1, i1, q1, d1 in entries:
            nq = norm[q1]
            gq = gram.setdefault(q1, grams(texts[q1]))
            for s2, i2, d2 in docs:
                if s1 == s2 and i1 == i2:
                    continue
                nd = norm[d2]
                if nq == nd:
                    dup += 1
                    continue
                if abs(len(nq) - len(nd)) > 0.35 * max(len(nq), len(nd), 1):
                    continue
                gd = gram.setdefault(d2, grams(texts[d2]))
                inter = len(gq & gd)
                if inter / (len(gq) + len(gd) - inter) > 0.95:
                    near += 1
        check(dup == 0 and near == 0,
              "%s leakage recomputation dup=%d near=%d" % (iso, dup, near))
        check(entry["leakage_audit"]["near_duplicate_pairs"] == 0,
              "%s registry near_duplicate_pairs != 0" % iso)

        # unrelated probes (R8-10)
        unrel = load(lang_dir, "unrelated.json")
        check(len(unrel) > 0, "%s no unrelated probes" % iso)
        check(entry.get("probe_map_sha256") == sha(jdump(unrel)),
              "%s sealed probe map hash mismatch (R8-10)" % iso)
        for probe in unrel:
            check(ID_RE.match(probe["id"]) is not None,
                  "%s probe id not opaque" % iso)
            check(isinstance(probe.get("src"), int),
                  "%s probe missing Tatoeba src id (R8-06)" % iso)
            check(probe["q"] in texts, "%s unrelated missing q" % iso)
            check(tid_sid.get(probe["q"]) == probe["src"],
                  "%s probe %s src incoherent with tatoeba_ids (R10-09)"
                  % (iso, probe["id"]))
            check(len(probe["pool"]) > 0, "%s unrelated empty pool" % iso)
            check(probe["q"] not in split_ids["selection"] and
                  probe["q"] not in split_ids["held_out"],
                  "%s unrelated query overlaps split case texts (R8-10)"
                  % iso)
            for t in probe["pool"]:
                check(t in texts, "%s unrelated missing pool text" % iso)
                check(t in tid_sid,
                      "%s unrelated pool text lacks Tatoeba id" % iso)
                role_split.setdefault(tid_sid[t], set()).add("probe")
            role_split.setdefault(tid_sid[probe["q"]], set()).add("probe")
            check(not (set(probe["pool"]) &
                       (split_ids["selection"] | split_ids["held_out"])),
                  "%s unrelated pool overlaps split case texts (R8-10)"
                  % iso)

        global_sel |= split_texts["selection"]
        global_held |= split_texts["held_out"]
        fams.append(entry["typological_family"])
        tfams.extend(entry["leakage_audit"]["index_template_families"])
        tfams.extend(entry["leakage_audit"]["query_template_families"])
        if "gate-passing" in entry.get("claims", []):
            gate_passing += 1
        lang_payloads[iso] = (texts, tid_sid, cases, unrel, entry)

    check(sign_checked == 30 * 4 * N_PER_CELL,
          "id-symmetry checked %d cases, expected %d"
          % (sign_checked, 30 * 4 * N_PER_CELL))
    check(sign_deviations == 0,
          "id-symmetry deviations total=%d" % sign_deviations)
    print("id-symmetric negatives: checked=%d deviations=%d"
          % (sign_checked, sign_deviations))

    # ---- R8-01: global disjointness
    overlap = global_sel & global_held
    check(not overlap, "GLOBAL selection/held-out overlap (R8-01): %d texts"
          % len(overlap))
    print("GLOBAL split texts: selection=%d held_out=%d overlap=%d"
          % (len(global_sel), len(global_held), len(overlap)))

    # ---- registry gate mirror (continued)
    check(len(reg["languages"]) == 30, "registry: not exactly 30 languages")
    required = ["iso_code", "language_name", "typological_family",
                "script_families", "source", "license", "provenance",
                "sample_counts", "split_hashes", "leakage_audit", "ci_refs"]
    for lang in reg["languages"]:
        check(lang.get("provenance", {}).get("translation_author") ==
              "Tatoeba human contributors",
              "registry %s translation_author incoherent with Tatoeba "
              "attribution (R10-09)" % lang["iso_code"])
        for f in required:
            check(f in lang, "registry %s missing %s" % (lang["iso_code"], f))
        check(bool(lang["license"]), "registry %s empty license" %
              lang["iso_code"])
        prov = lang["provenance"]
        check(prov.get("model_under_eval_authored") is False,
              "registry %s model_under_eval_authored not false" %
              lang["iso_code"])
        # R10-09: author_kind / translation_author coherence
        check(prov.get("author_kind") == "human",
              "registry %s author_kind must be 'human'" % lang["iso_code"])
        ta = prov.get("translation_author") or ""
        check(bool(ta.strip()),
              "registry %s translation_author empty" % lang["iso_code"])
        low = ta.lower()
        for token in ("model", "gpt", "machine", "synthetic"):
            check(token not in low,
                  "registry %s translation_author references %r "
                  "(R10-09)" % (lang["iso_code"], token))
        for split in ("selection", "held_out"):
            cell = lang["sample_counts"][split]
            check(cell["paraphrase"] == 200 and cell["cross"] == 200,
                  "registry %s %s cell not exactly 200" %
                  (lang["iso_code"], split))
        check("claims" in lang, "registry %s missing claims" % lang["iso_code"])
        for claim_ in lang["claims"]:
            if claim_ in ("evaluated", "gate-passing"):
                check(len(lang["ci_refs"]) > 0,
                      "registry %s L4/L5 claim without ci_refs" %
                      lang["iso_code"])
    check(len(set(fams)) == len(fams), "registry: typological families collide")
    check(len(set(tfams)) == len(tfams), "registry: template families collide")
    if reg.get("go_claimed"):
        check(gate_passing >= 12, "registry: GO with <12 gate-passing")

    # ---- R10-02 / G1: source-group disjointness recompute
    if use_exports:
        print("group disjointness: recomputing bounded atoms from pinned "
              "exports ...")
        print("loading pinned sentence languages", flush=True)
        lang_of = gahs.load_langs(exports_dir)
        for sid, (_iso, _tid) in sid_tid_lang.items():
            check(sid in lang_of,
                  "delivered sid %s absent from pinned sentences.csv" % sid)
            if sid in lang_of:
                delivered_sid_lang[sid] = lang_of[sid]
        universe = set(disk_langs) | {"eng"}
        same, cross_l, hubs, deg, adj = gahs.load_links(
            exports_dir, lang_of, universe)
        # per-language bounded atoms
        spans = 0
        atom_total = 0
        oversized_texts = 0
        for iso in sorted(disk_langs):
            atom_of, atoms, oversized, _mh = gahs.build_atoms(iso, same, hubs)
            oversized_texts += len(oversized)
            atom_total += len(atoms)
            check(not (set(oversized) & {
                sid for sid, (owner, _tid) in sid_tid_lang.items()
                if owner == iso}),
                "%s delivered texts from an oversized atom (R10-02)" % iso)
            groups = {}
            for sid, roles in role_split.items():
                if lang_of.get(sid) != iso:
                    continue
                key = atom_of.get(sid)
                if key is None:
                    key = "solo:%d" % sid
                groups.setdefault(key, set()).update(roles)
            for key, roles in groups.items():
                check(len(roles) <= 1,
                      "%s source-group %s delivered in multiple roles/splits "
                      "%s (R10-02)" % (iso, key, sorted(roles)))
                spans += len(roles) > 1
        # delivered English stars: all delivered role members in one value
        star_spans = 0
        eng_delivered = [s for s, roles in role_split.items()
                         if lang_of.get(s) == "eng"]
        for e in eng_delivered:
            roles = set(role_split[e])
            for n in adj.get(e, ()):
                roles |= role_split.get(n, set())
            check(len(roles) <= 1,
                  "english star %d delivered across roles/splits %s (R10-02)"
                  % (e, sorted(roles)))
            star_spans += len(roles) > 1
        # residual: undelivered hubs whose members span (informational)
        residual = 0
        for iso in sorted(disk_langs):
            for e, members in hubs.get(iso, {}).items():
                if e in role_split:
                    continue
                roles = set()
                for m in members:
                    roles |= role_split.get(m, set())
                if len(roles) > 1:
                    residual += 1
        print("groups: %d atoms, %d oversized texts excluded, spans=%d, "
              "delivered-star spans=%d, undelivered-hub residual=%d "
              "(informational)" % (atom_total, oversized_texts, spans,
                                   star_spans, residual))

        # ---- R10-09: archive re-derivation
        for name, meta in gahs.SOURCES.items():
            path = os.path.join(exports_dir, name)
            if not os.path.isfile(path):
                check(False, "pinned export missing on disk: %s" % name)
                continue
            with open(path, "rb") as fh:
                got = sha(fh.read())
            check(got == meta["sha256"],
                  "export archive digest mismatch (R10-09): %s" % name)
            if got != meta["sha256"]:
                continue
            member = os.path.join(exports_dir, meta["member"])
            h = hashlib.sha256()
            with tarfile.open(path, "r:bz2") as tar:
                fobj = tar.extractfile(meta["member"])
                check(fobj is not None,
                      "archive member missing: %s in %s" % (meta["member"],
                                                            name))
                if fobj is None:
                    continue
                while True:
                    chunk = fobj.read(1 << 22)
                    if not chunk:
                        break
                    h.update(chunk)
            member_digest = h.hexdigest()
            recorded = (src_inputs.get("inputs", {}).get(name, {})
                        .get("member_sha256"))
            source_meta = (src_inputs.get("inputs") or {}).get(name, {})
            check(source_meta.get("member") == meta["member"] and
                  source_meta.get("member_bytes") ==
                  tar.getmember(meta["member"]).size,
                  "source_inputs member metadata mismatch for %s" % name)
            check(recorded == member_digest,
                  "source_inputs member digest mismatch for %s "
                  "(R10-09 re-extraction)" % name)
            if os.path.isfile(member):
                with open(member, "rb") as fh:
                    hm = hashlib.sha256()
                    while True:
                        chunk = fh.read(1 << 22)
                        if not chunk:
                            break
                        hm.update(chunk)
                check(hm.hexdigest() == member_digest,
                      "extracted %s differs from verified archive member"
                      % meta["member"])
        print("R10-09 archive re-derivation: verified")
    else:
        if not args.skip_exports:
            check(False, "pinned export directory missing: %s" % exports_dir)
        print("NOTE: exports not verified (--skip-exports or missing dir); "
              "group/degree/archive checks SKIPPED")

    # ---- R10-01/gauntlet recompute: content-free oracles (corpus level)
    def oracle_block(use_deg):
        stats = {}
        for iso, (texts, tid_sid, cases, _unrel, _e) in lang_payloads.items():
            for split in ("selection", "held_out"):
                for metric in ("paraphrase", "cross"):
                    st = stats.setdefault((metric, split),
                                          {"n": 0, "h1": {}, "h3": {}})
                    for c in cases[(split, metric)]:
                        st["n"] += 1
                        pool = [c["pos"]] + c["neg"]
                        sids = {t: int(tid_sid[t]) for t in pool}
                        lens = {t: len(texts[t]) for t in pool}
                        lq = len(texts[c["q"]])
                        qsid = int(tid_sid[c["q"]])
                        keys = {
                            "sid_desc": (lambda t: sids[t], True),
                            "sid_asc": (lambda t: sids[t], False),
                            "sid_closest": (lambda t: abs(sids[t] - qsid),
                                            False),
                            "tid_desc": (lambda t: texts[t], True),
                            "tid_asc": (lambda t: texts[t], False),
                            "len_closest": (lambda t: abs(lens[t] - lq),
                                            False),
                            "len_ratio": (lambda t: abs(lens[t] - lq) /
                                          max(lq, 1), False),
                            "len_longest": (lambda t: lens[t], True),
                            "len_shortest": (lambda t: lens[t], False),
                        }
                        if use_deg:
                            dg = {t: deg.get(sids[t], 0) for t in pool}
                            keys["deg_asc"] = (lambda t: dg[t], False)
                            keys["deg_desc"] = (lambda t: dg[t], True)
                        for name, (fn, desc) in keys.items():
                            r1, r3 = rank_hits(pool, fn, c["pos"], desc)
                            st["h1"][name] = st["h1"].get(name, 0) + r1
                            st["h3"][name] = st["h3"].get(name, 0) + r3
        return stats

    stats = oracle_block(use_exports)
    bounded = ("sid", "tid", "len", "deg")
    degree_names = ({"deg_asc", "deg_desc"} if use_exports else set())
    for (metric, split), st in sorted(stats.items()):
        n = st["n"]
        for name in sorted(st["h3"]):
            r3 = st["h3"][name] / n
            r1 = st["h1"][name] / n
            flag = ""
            if name.startswith(bounded):
                check(r3 <= CELL_MICRO_R3_MAX,
                      "oracle %s %s.%s panel R@3 %.4f > %s (content-free "
                      "bound)" % (name, metric, split, r3, CELL_MICRO_R3_MAX))
                check(r1 <= CELL_MICRO_R1_MAX,
                      "oracle %s %s.%s panel R@1 %.4f > %s"
                      % (name, metric, split, r1, CELL_MICRO_R1_MAX))
                flag = " BOUNDED"
            print("oracle %-12s %-11s %-9s n=%d R@1=%.4f R@3=%.4f%s"
                  % (name, metric, split, n, r1, r3, flag))
    # pooled per metric (both splits): the GLM derivation basis (n=12,000)
    for metric in ("paraphrase", "cross"):
        pair = [stats.get((metric, s)) for s in ("selection", "held_out")]
        pair = [p for p in pair if p]
        if len(pair) != 2:
            continue
        names = sorted(set(pair[0]["h3"]) & set(pair[1]["h3"]))
        for name in names:
            if not name.startswith(bounded):
                continue
            pooled_r3 = sum(p["h3"][name] / p["n"] for p in pair) / 2.0
            pooled_r1 = sum(p["h1"][name] / p["n"] for p in pair) / 2.0
            check(pooled_r3 <= PANEL_MACRO_R3_MAX,
                  "oracle %s %s pooled R@3 %.4f > %s (content-free bound)"
                  % (name, metric, pooled_r3, PANEL_MACRO_R3_MAX))
            check(pooled_r1 <= PANEL_MACRO_R1_MAX,
                  "oracle %s %s pooled R@1 %.4f > %s"
                  % (name, metric, pooled_r1, PANEL_MACRO_R1_MAX))
    # worst-language cells for content-free order oracles
    worst = {}
    for iso, (texts, tid_sid, cases, _u, _e) in lang_payloads.items():
        for split in ("selection", "held_out"):
            for metric in ("paraphrase", "cross"):
                h3 = {}
                for c in cases[(split, metric)]:
                    pool = [c["pos"]] + c["neg"]
                    sids = {t: int(tid_sid[t]) for t in pool}
                    lens = {t: len(texts[t]) for t in pool}
                    lq = len(texts[c["q"]])
                    qsid = int(tid_sid[c["q"]])
                    keys = {
                        "sid_desc": (lambda t: sids[t], True),
                        "sid_asc": (lambda t: sids[t], False),
                        "sid_closest": (lambda t: abs(sids[t] - qsid), False),
                        "tid_desc": (lambda t: texts[t], True),
                        "tid_asc": (lambda t: texts[t], False),
                        "len_closest": (lambda t: abs(lens[t] - lq), False),
                        "len_ratio": (lambda t: abs(lens[t] - lq) /
                                      max(lq, 1), False),
                        "len_longest": (lambda t: lens[t], True),
                        "len_shortest": (lambda t: lens[t], False)}
                    if use_exports:
                        dg = {t: deg.get(sids[t], 0) for t in pool}
                        keys["deg_asc"] = (lambda t: dg[t], False)
                        keys["deg_desc"] = (lambda t: dg[t], True)
                    for name, (fn, desc) in keys.items():
                        r1, r3 = rank_hits(pool, fn, c["pos"], desc)
                        h3[name] = h3.get(name, 0) + r3
                for name, hits in h3.items():
                    r3 = hits / N_PER_CELL
                    key = (name, metric, split)
                    if r3 > worst.get(key, (0, ""))[0]:
                        worst[key] = (r3, iso)
    for (name, metric, split), (r3, iso) in sorted(worst.items()):
        check(r3 <= WORST_LANG_R3_MAX,
              "oracle %s %s.%s worst-language %s R@3 %.4f > %s"
              % (name, metric, split, iso, r3, WORST_LANG_R3_MAX))
    print("oracle worst-language cells checked: %d" % len(worst))

    # ---- split-parity classifiers (O9): must stay at chance
    def parity_accuracy(metric):
        total = ok = 0
        for iso, (texts, tid_sid, cases, _u, _e) in lang_payloads.items():
            for truth in ("selection", "held_out"):
                for c in cases[(truth, metric)]:
                    pos = int(tid_sid[c["pos"]])
                    negs = [int(tid_sid[t]) for t in c["neg"]]
                    pred = "selection" if (sum(negs) / len(negs)) < pos \
                        else "held_out"
                    total += 1
                    ok += pred == truth
        return ok / max(total, 1)

    for metric in ("paraphrase", "cross"):
        acc = parity_accuracy(metric)
        check(acc <= SPLIT_PARITY_MAX,
              "split-parity classifier %s accuracy %.4f > %s (O9)"
              % (metric, acc, SPLIT_PARITY_MAX))
        print("split-parity classifier %-11s accuracy=%.4f (bound %.4f)"
              % (metric, acc, SPLIT_PARITY_MAX))

    # ---- frozen id/lexical oracle artifacts required by the selector
    gauntlet_path = os.path.join(univ, "oracles", "gauntlet_summary.json")
    check(os.path.isfile(gauntlet_path), "missing frozen oracle gauntlet")
    if os.path.isfile(gauntlet_path):
        with open(gauntlet_path, "r", encoding="utf-8") as fh:
            gauntlet = json.load(fh)
        current_digest = integrity.corpus_content_digest(univ)
        check(gauntlet.get("verdict") == "PASS" and not gauntlet.get("failures"),
              "frozen oracle gauntlet is not PASS")
        check(gauntlet.get("corpus_digest") == current_digest,
              "frozen oracle gauntlet corpus digest is stale")
        check(gauntlet.get("registry_sha") == integrity.registry_sha(univ),
              "frozen oracle gauntlet registry digest is stale")
        for name in ("descsid", "ascsid", "sidclosest", "desctid", "asctid",
                     "position", "lenclosest", "lenratio", "lenlongest",
                     "lenshortest", "degasc", "degdesc", "langid", "wordjac",
                     "char4g"):
            for split in ("selection", "held_out"):
                for metric in ("paraphrase", "cross"):
                    rel = "universal/oracles/%s.%s.%s.jsonl" % (
                        name, split, metric)
                    run_path = os.path.join(fix, *rel.split("/"))
                    check(os.path.isfile(run_path),
                          "missing frozen oracle run: %s" % rel)
                    if os.path.isfile(run_path):
                        with open(run_path, "rb") as rf:
                            got = sha(rf.read())
                        check(got == gauntlet["oracles"][name][
                            "%s/%s" % (metric, split)]["run_sha256"],
                            "frozen oracle run digest mismatch: %s" % rel)

    # ---- MANIFEST (R8-11/R9-09): real digest checks, pinned universe
    REQUIRED_U0_U5 = [
        "universal/corpus_registry_schema.json",
        "universal/corpus_registry.json",
        "universal/authoring_template.json",
        "universal/cluster_goldens.json",
        "universal/evidence_rung_cases.json",
        "universal/coverage_evidence.json",
        "universal/differential_corpus.json",
        "universal/lexical_v3_home/crow.db",
        "universal/source_inputs.json",
        "universal/oracles/gauntlet_summary.json",
    ]
    manifest = os.path.join(fix, "MANIFEST.sha256")
    check(os.path.isfile(manifest), "missing MANIFEST.sha256")
    manifest_digests = {}
    n_manifest = 0
    if os.path.isfile(manifest):
        with open(manifest, "r", encoding="utf-8") as fh:
            for line in fh:
                line = line.strip()
                if not line or line.startswith("#"):
                    continue
                parts = line.split(None, 1)
                if len(parts) != 2:
                    check(False, "malformed MANIFEST line: %s" % line)
                    continue
                digest, name = parts
                name = name.lstrip("*")
                check(name not in manifest_digests,
                      "duplicate MANIFEST entry: %s" % name)
                check(bool(HEX64_RE.match(digest)),
                      "MANIFEST digest for %s not 64 lowercase hex" % name)
                manifest_digests[name] = digest
                path = os.path.join(fix, name)
                check(os.path.exists(path),
                      "MANIFEST file missing (R8-11): %s" % name)
                if not os.path.exists(path):
                    continue
                with open(path, "rb") as pf:
                    got = sha(pf.read())
                check(got == digest, "manifest digest mismatch: %s" % name)
                n_manifest += 1
        for root, _dirs, files in os.walk(univ):
            for f in files:
                rel = os.path.relpath(os.path.join(root, f),
                                      fix).replace(os.sep, "/")
                check(rel in manifest_digests,
                      "delivered file not pinned in MANIFEST: %s" % rel)
        for name in manifest_digests:
            if name.startswith("universal/"):
                check(os.path.isfile(os.path.join(fix, *name.split("/"))),
                      "stale universal MANIFEST entry: %s" % name)
        check("universal/corpus_registry.json" in manifest_digests,
              "corpus_registry.json not pinned in MANIFEST")
        for rel in REQUIRED_U0_U5:
            path = os.path.join(fix, *rel.split("/"))
            check(os.path.exists(path),
                  "R9-09 required U0/U5 fixture missing on disk: %s" % rel)
            check(rel in manifest_digests,
                  "R9-09 required U0/U5 fixture unpinned in MANIFEST: %s"
                  % rel)
            if os.path.exists(path) and rel in manifest_digests:
                with open(path, "rb") as pf:
                    check(sha(pf.read()) == manifest_digests[rel],
                          "R9-09 required U0/U5 fixture digest mismatch: %s"
                          % rel)
        print("R9-09 required U0/U5 fixtures guarded: %d"
              % len(REQUIRED_U0_U5))
    print("manifest entries checked: %d" % n_manifest)

    if failures:
        print("\n%d failure(s)" % len(failures))
        raise SystemExit(1)
    print("\nALL CHECKS PASSED: %d languages" % len(disk_langs & set(reg_langs)))


if __name__ == "__main__":
    main()
