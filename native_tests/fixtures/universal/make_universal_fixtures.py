#!/usr/bin/env python3
# Authoring-time generator/verifier for native_tests/fixtures/universal/.
#
# Contract source: docs/261128_0002_session_universal-language-semantic/
# IMPLEMENTATION_PLAN.md (v3 amendments bind). This script is NEVER run by
# CTest and never touches the frozen multilingual corpus. It writes:
#
#   cluster_goldens.json        spaceless cluster behavioural goldens
#   corpus_registry_schema.json machine-readable universal corpus gates
#   authoring_template.json     30-slot deterministic authoring template
#   evidence_rung_cases.json    rung ceiling+floor evidence cases (n>=200+CI)
#   lexical_v3_home/crow.db     lexical-only CROW_BRAIN=0 no-model v3 home,
#                               the shared U4c Python-refusal artifact
#                               (shape-verified, never byte-regenerated)
#
# Usage:
#   python make_universal_fixtures.py --binary <path-to-crow> [--out DIR]
#   python make_universal_fixtures.py --verify [--binary <path-to-crow>]
#
# --verify regenerates every generated file in memory and byte-compares it
# against the checked-in copy (0 diffs required), and re-checks the v3 home
# shape. No fabricated language data: cluster strings are structural probes,
# the corpus template holds placeholders only, and the v3 home carries three
# probe rows written by the real binary.
import argparse
import hashlib
import json
import os
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import unicodedata

RUNGS = ["enumerated", "encodable", "tokenizable", "model-declared",
         "evaluated", "gate-passing"]


def jbytes(obj):
    return (json.dumps(obj, ensure_ascii=False, indent=2) + "\n").encode("utf-8")


# --------------------------------------------------------------- cluster goldens
def gen_cluster_goldens():
    cases = []

    def add(cid, kind, key, value, query, expect, brain="default",
            expect_key=None):
        case = {
            "id": cid,
            "kind": kind,
            "row_key": key,
            "row_value": value,
            "query": query,
            "expect": expect,
            "brain": brain,
        }
        if expect_key is not None:
            case["expect_key"] = expect_key
        cases.append(case)

    # Full-run spaceless-script matches: one unbroken run, byte-identical key.
    add("lao_exact_full_run", "full_run",
        "ພາສາລາວ", "ການພັດທະນາຊອບແວໃນນະຄອນຫຼວງວຽງຈັນ",
        "ພາສາລາວ", "top1")
    add("khmer_exact_full_run", "full_run",
        "ភាសាខ្មែរ", "ការអភិវឌ្ឍកម្មវិធីក្នុងភាសាខ្មែរ",
        "ភាសាខ្មែរ", "top1")
    add("myanmar_exact_full_run", "full_run",
        "မြန်မာဘာသာ", "ရန်ကုန်မြို့တွင်ဆော့ဖ်ဝဲဖွံ့ဖြိုးရေး",
        "မြန်မာဘာသာ", "top1")
    add("mongolian_exact_full_run", "full_run",
        "ᠮᠣᠩᠭᠣᠯ", "ᠮᠣᠩᠭᠣᠯ ᠪᠢᠴᠢᠭ ᠦᠨᠳᠦᠰᠦᠲᠡᠨ",
        "ᠮᠣᠩᠭᠣᠯ", "top1")
    add("thai_exact_full_run", "full_run",
        "วิศวกรซอฟต์แวร์", "การพัฒนาระบบคลาวด์ในกรุงเทพมหานคร",
        "วิศวกรซอฟต์แวร์", "top1")
    add("cjk_multi_run_full", "full_run",
        "东京仓储系统", "上海物流网络的仓储调度优化方案",
        "东京仓储系统", "top1")
    add("hangul_multi_run_full", "full_run",
        "한국어처리", "자연어처리기와 형태소분석기 설계",
        "한국어처리", "top1")
    add("devanagari_cluster_exact", "full_run",
        "हिन्दी", "देवनागरी लिपि में सॉफ्टवेयर विकास",
        "हिन्दी", "top1")

    # Base+combining cluster integrity: NFD queries retrieve NFC rows and the
    # returned key stays the stored NFC byte sequence.
    add("nfd_greek_polytonic_retrieves_nfc", "composition",
        "Ἀθήνα", "παλαιά πόλη και ακρόπολη",
        unicodedata.normalize("NFD", "Ἀθήνα"), "top1", expect_key="Ἀθήνα")
    add("nfd_hangul_jamo_retrieves_nfc", "composition",
        "한글", "한국어 문자 체계와 조합 원리",
        unicodedata.normalize("NFD", "한글"), "top1", expect_key="한글")
    add("nfd_latin_accent_retrieves_nfc", "composition",
        "résumé drafting", "professional summary formatting",
        unicodedata.normalize("NFD", "résumé drafting"), "top1",
        expect_key="résumé drafting")

    # Mark-only / zero-overlap probes fabricate nothing (lexical-oracle mode).
    add("mark_only_thai_tone_empty", "mark_only",
        "ทดสอบเสียงวรรณยุกต์", "การออกเสียงภาษาไทยในบทเรียน",
        "่", "empty", brain="off")
    add("mark_only_acute_empty", "mark_only",
        "abc def", "plain latin row for mark probe",
        "́", "empty", brain="off")
    add("zero_overlap_english_over_thai_empty", "no_overlap",
        "วิศวกรซอฟต์แวร์", "การพัฒนาระบบคลาวด์ในกรุงเทพมหานคร",
        "quantum lattice entanglement", "empty", brain="off")
    add("zero_overlap_ascii_over_lao_empty", "no_overlap",
        "ພາສາລາວ", "ການພັດທະນາຊອບແວໃນນະຄອນຫຼວງວຽງຈັນ",
        "kinetic viscosity diagram", "empty", brain="off")

    # ASCII/spaced invariance: whitespace-run variants keep the same match.
    add("whitespace_run_invariance_latin", "space_invariance",
        "use snake case for python names", "naming policy probe row",
        "use  snake   case for python names", "top1",
        expect_key="use snake case for python names")
    add("whitespace_run_invariance_cyrillic", "space_invariance",
        "настройка сборки", "инструкция по сборке проекта",
        "настройка   сборки", "top1", expect_key="настройка сборки")

    # Format-linked cluster: a ZWNJ-linked Persian word round-trips
    # byte-identically (Cf format chars link into the cluster).
    add("persian_zwnj_format_linked", "format_linked",
        "می‌خواهم",
        "برنامه نویسی نرم افزار در تهران",
        "می‌خواهم", "top1",
        expect_key="می‌خواهم")

    # R3-02 discriminating goldens: a no-op U4a stays red on these.
    #
    # (a) A query that is a sub-run of a longer spaceless row and ends INSIDE
    #     a base+combining cluster (the bare base "ก" without its tone mark
    #     "่" of the row's "ก่" cluster). Cluster-granular run-in-full
    #     matching (the R4-C3 rule at cluster granularity) cannot cover the
    #     query's torn final cluster, so it fabricates nothing.
    add("torn_cluster_subrun_no_match", "cluster_integrity",
        "ก่าก่า", "การทดสอบพยัญชนะไทยเบื้องต้น",
        "ก่าก", "empty", brain="off")
    # (b) The match REQUIRES the format-linked Cf cluster to stay intact: the
    #     query severs the ZWNJ from its linked base (a lone U+200C followed
    #     by "خواهم"), so the torn Cf cluster matches nothing.
    add("format_linked_cf_torn_no_match", "format_linked",
        "می‌خواهم",
        "برنامه نویسی نرم افزار در تهران",
        "‌خواهم", "empty", brain="off")
    # (b') Positive control for the same rule: the sub-run keeps the Cf
    #      cluster intact, so the match survives.
    add("format_linked_cf_intact_subrun", "format_linked",
        "نمی‌خواهم",
        "کتاب خواندن در کتابخانه مرکزی",
        "می‌خواهم", "top1",
        expect_key="نمی‌خواهم")

    return {
        "schema": "crow-cluster-goldens/1",
        "contract": "IMPLEMENTATION_PLAN.md U4a: base+combining/format-linked "
                    "clusters for spaceless scripts; ASCII/spaced byte-identical; "
                    "no dictionary-segmentation claim",
        "expectations": {
            "top1": "recall --top-k 3 --no-stats returns exactly one hint and "
                    "hits[0].key is byte-identical to expect_key or row_key",
            "empty": "recall returns an empty array (never a fallback row)",
        },
        "cases": cases,
    }


# ------------------------------------------------------------ corpus registry
def gen_corpus_registry_schema():
    return {
        "schema": "crow-universal-corpus/1",
        "contract": "IMPLEMENTATION_PLAN.md U5 + v3 amendments: >=30 typologically "
                    "diverse languages, n>=200 per metric cell on selection AND "
                    "held-out, source/license/provenance, split hashes, leakage "
                    "audit; no model under evaluation may author or translate "
                    "expected answers",
        "status_values": ["template", "delivery"],
        "language_entry_required_fields": [
            "iso_code", "language_name", "typological_family",
            "script_families", "source", "license", "provenance",
            "sample_counts", "split_hashes", "leakage_audit", "ci_refs",
        ],
        "provenance_required_fields": [
            "author_kind", "model_under_eval_authored", "translation_author",
        ],
        "author_kind_values": ["human", "mixed", "model"],
        "sample_counts_shape": {
            "selection": ["paraphrase", "cross"],
            "held_out": ["paraphrase", "cross"],
        },
        "gates": {
            "min_languages": 30,
            "min_samples_per_metric_cell": 200,
            "exact_samples_per_metric_cell": 200,
            "requires_ci_refs_for_l4": True,
            "split_hashes_must_differ": True,
            "max_near_duplicate_pairs": 0,
            "model_under_eval_authorship_allowed": False,
            "typological_families_must_be_pairwise_distinct": True,
            "template_families_must_be_pairwise_distinct": True,
            "go_min_languages_passing_both_cells": 12,
            "go_claim_field": "go_claimed",
        },
    }


def gen_authoring_template():
    languages = []
    for i in range(1, 31):
        n = "%02d" % i
        languages.append({
            "iso_code": "<ISO_639_3_%s>" % n,
            "language_name": "<LANGUAGE_NAME_%s>" % n,
            "typological_family": "<FAMILY_%s>" % n,
            "script_families": ["<SCRIPT_%s>" % n],
            "source": "<LICENSED_SOURCE_URL_%s>" % n,
            "license": "<SPDX_ID_%s>" % n,
            "provenance": {
                "author_kind": "human",
                "model_under_eval_authored": False,
                "translation_author": "<PROVENANCE_%s>" % n,
            },
            "sample_counts": {
                "selection": {"paraphrase": 0, "cross": 0},
                "held_out": {"paraphrase": 0, "cross": 0},
            },
            "split_hashes": {
                "selection": "<SHA256_SELECTION_%s>" % n,
                "held_out": "<SHA256_HELDOUT_%s>" % n,
            },
            "leakage_audit": {
                "near_duplicate_pairs": 0,
                "index_template_families": [],
                "query_template_families": [],
            },
            "ci_refs": [],
            "texts": {
                "index": [],
                "query_paraphrase": [],
                "query_cross": [],
            },
        })
    return {
        "schema": "crow-universal-corpus/1",
        "status": "template",
        "authoring_note": "Deterministic 30-slot template. Replace every "
                          "<PLACEHOLDER> with licensed data and fill texts only "
                          "from licensed native/parallel sources; structural "
                          "generated exemplars support encoding/tokenization "
                          "smoke only. Placeholder values are not language data "
                          "and must never be scored as evaluation results.",
        "fill_rules": [
            "sample_counts must reach >=200 per metric cell on BOTH splits",
            "exactly n=200 per metric is the frozen selection protocol size",
            "split_hashes are SHA-256 of the frozen split member lists",
            "selection and held-out hashes must differ (disjoint data)",
            "near_duplicate_pairs must be 0 after the leakage audit",
            "model_under_eval_authored stays false; no candidate-authored "
            "or candidate-translated expected answers",
            "fewer than 30 filled languages blocks completion pending a "
            "scope decision; it is never silently reduced",
        ],
        "languages": languages,
    }


def gen_evidence_rung_cases():
    base = ["exemplar:cldr-45", "token:strict-utf8", "model:blink-multilingual-64m"]

    def case(cid, evidence, max_rung, min_rung, note):
        return {"id": cid, "evidence": evidence, "max_rung": max_rung,
                "min_rung": min_rung, "note": note}

    return {
        "schema": "crow-coverage-evidence-cases/1",
        "contract": "IMPLEMENTATION_PLAN.md v3: rung is the evidence ceiling; "
                    "the ladder is cumulative (L(n) implies evidence for all "
                    "lower rungs); evaluated and gate-passing require n>=200 "
                    "plus CI evidence refs, otherwise the rung is capped below "
                    "evaluated; lower rung wins conflicts (competing cells "
                    "resolve to the lower cell). min_rung is the R3-03 floor: "
                    "any non-empty evidence proves >= encodable and token: "
                    "evidence proves >= tokenizable",
        "ref_grammar": "^[a-z0-9][a-z0-9._:-]{0,62}$",
        "ref_kinds": {
            "exemplar": "exemplar:<source-id> main+aux exemplar extraction",
            "token": "token:<pass-id> bounded nonempty token stream evidence",
            "model": "model:<artifact-id> pinned model declaration",
            "eval": "eval:<para|cross>:n<N> evaluation cell with N samples",
            "ci": "ci:<method> confidence-interval evidence reference",
            "gate": "gate:pass registered per-language gate pass",
        },
        "rung_order": RUNGS,
        "cases": [
            case("no_evidence_enumerated", [], "enumerated", "enumerated",
                 "no-evidence locales remain counted and cannot pass"),
            case("exemplar_only_encodable", ["exemplar:cldr-45"], "encodable",
                 "encodable",
                 "exemplar evidence reaches encodable only (R3-03 floor "
                 "driver: exemplar: evidence => >= encodable)"),
            case("token_evidence_tokenizable",
                 ["exemplar:cldr-45", "token:strict-utf8"], "tokenizable",
                 "tokenizable",
                 "token stream evidence reaches tokenizable (R3-03 floor "
                 "driver: token: evidence => >= tokenizable)"),
            case("model_declared", base, "model-declared", "tokenizable",
                 "pinned model declaration, no evaluation"),
            case("eval_n150_caps_below_evaluated",
                 base + ["eval:para:n150", "eval:cross:n150", "ci:bootstrap95"],
                 "model-declared", "tokenizable",
                 "n<200 cells can never claim evaluated"),
            case("eval_missing_ci_caps_below_evaluated",
                 base + ["eval:para:n200", "eval:cross:n200"], "model-declared",
                 "tokenizable",
                 "n>=200 without CI evidence refs stays capped"),
            case("eval_single_metric_caps_below_evaluated",
                 base + ["eval:para:n200", "ci:bootstrap95"], "model-declared",
                 "tokenizable", "both para and cross cells are required"),
            case("eval_without_model_declaration_conflict",
                 ["exemplar:cldr-45", "token:strict-utf8", "eval:para:n200",
                  "eval:cross:n200", "ci:bootstrap95"], "tokenizable",
                 "tokenizable",
                 "lower rung wins conflicts: no model declaration, no evaluated"),
            case("evaluated_two_metrics_n200_ci",
                 base + ["eval:para:n200", "eval:cross:n200", "ci:bootstrap95"],
                 "evaluated", "tokenizable",
                 "n>=200 both cells plus CI evidence refs"),
            case("gate_passing",
                 base + ["eval:para:n200", "eval:cross:n200", "ci:bootstrap95",
                         "gate:pass"], "gate-passing", "tokenizable",
                 "registered gate pass on top of the evaluated evidence"),
            case("gate_without_eval_caps_below_evaluated",
                 base + ["gate:pass"], "model-declared", "tokenizable",
                 "a gate claim without evaluation evidence is capped"),
            # R3-10: the ladder is cumulative - L(n) requires evidence for
            # every lower rung. A live entry whose evidence list leaves the
            # floor above the ceiling is incoherent and fails the live floor/
            # ceiling sandwich loudly; these cases pin the ceiling half.
            case("model_without_lower_rungs_caps_at_enumerated",
                 ["model:blink-multilingual-64m"], "enumerated", "encodable",
                 "cumulative ladder: a model declaration without exemplar/"
                 "token evidence cannot license L3 (floor/ceiling sandwich "
                 "makes such a list fail loudly in a live document)"),
            case("token_without_exemplar_caps_at_enumerated",
                 ["token:strict-utf8"], "enumerated", "tokenizable",
                 "cumulative ladder: token evidence without exemplar evidence "
                 "cannot license L2 (incoherent list fails the live sandwich)"),
            case("competing_cells_lower_wins",
                 base + ["eval:para:n300", "eval:para:n150", "eval:cross:n200",
                         "ci:bootstrap95"], "model-declared", "tokenizable",
                 "competing para cells resolve to the lower cell (n150), so "
                 "the n>=200 requirement stays unmet"),
            case("eval_oversized_n_tail_rejected",
                 base + ["eval:para:n999999999999", "eval:cross:n200",
                         "ci:bootstrap95"], "model-declared", "tokenizable",
                 "a >9-digit n tail is a rejected ref (bounded parse), never "
                 "a wrapped integer that fabricates n>=200"),
        ],
    }


# ------------------------------------------------------------- v3 lexical home
# U4c: lexical_v3_home/crow.db is the shared artifact the U4c Python refusal
# suite (core/crow_db.py refusing v3 native homes for reads and writes)
# consumes; native_tests pins its shape and serves it in the native shadow.
# R3-21: the home is shape-verified, NOT byte-regenerated - --verify re-checks
# the on-disk shape and digest, it never rebuilds this binary artifact.
def build_lexical_v3_home(binary, out_dir):
    home = tempfile.mkdtemp(prefix="crow_u0_v3home_")
    try:
        # R3-21: a minimal explicit environment, as the C++ harness builds -
        # no ambient host CROW_*/locale/proxy state may leak into the fixture.
        env = {
            "PATH": os.environ.get("PATH", ""),
            "SystemRoot": os.environ.get("SystemRoot", ""),
            "WINDIR": os.environ.get("WINDIR", ""),
            "TEMP": os.environ.get("TEMP", ""),
            "TMP": os.environ.get("TMP", ""),
            "CROW_HOME": home,
            "CROW_DEPLOY_HOME": home,
            "CROW_NO_MODEL": "1",
            "CROW_BRAIN": "0",
            "CROW_TEST_NOW": "1763000000",
        }
        rows = [
            ("lexical probe row",
             "the retired python runtime must refuse this v3 native home"),
            ("second lexical probe",
             "run pytest before release and keep the tokenizer at version three"),
            ("한국어 어휘 단독 행",
             "이 행은 벡터 없이 텍스트만 저장된 v3 홈의 어휘 조회 확인용이다"),
        ]
        for key, value in rows:
            subprocess.run(
                [binary, "ingest", "--key", key, "--value", value,
                 "--register", "context", "--polarity", "1.0"],
                env=env, check=True, capture_output=True)
        db = os.path.join(home, "crow.db")
        conn = sqlite3.connect(db)
        try:
            conn.execute(
                "INSERT OR REPLACE INTO brain_meta(key, value) "
                "VALUES('tokenizer_version', '3')")
            conn.commit()
        finally:
            conn.close()
        verify_v3_home_shape(db)
        dest_dir = os.path.join(out_dir, "lexical_v3_home")
        os.makedirs(dest_dir, exist_ok=True)
        shutil.copyfile(db, os.path.join(dest_dir, "crow.db"))
    finally:
        shutil.rmtree(home, ignore_errors=True)


def verify_v3_home_shape(db_path):
    conn = sqlite3.connect(db_path)
    try:
        version = conn.execute(
            "SELECT value FROM brain_meta WHERE key='tokenizer_version'"
        ).fetchone()
        if version is None or version[0] != "3":
            raise SystemExit("v3 home must carry tokenizer_version=3")
        identity = conn.execute(
            "SELECT COUNT(*) FROM brain_meta WHERE key='encoder_identity'"
        ).fetchone()[0]
        if identity != 0:
            raise SystemExit("v3 lexical home must carry no encoder identity")
        rows = conn.execute(
            "SELECT COUNT(*) FROM memories WHERE "
            "COALESCE(key_vec, x'') != x'' OR COALESCE(val_vec, x'') != x''"
        ).fetchone()[0]
        if rows != 0:
            raise SystemExit("v3 lexical home must carry zero vector rows")
        total = conn.execute("SELECT COUNT(*) FROM memories").fetchone()[0]
        if total < 3:
            raise SystemExit("v3 lexical home must keep its probe rows")
        # R3-19: tokens are the central artifact of the token migration this
        # fixture represents (the shared U4c artifact); every row needs them.
        empty_tokens = conn.execute(
            "SELECT COUNT(*) FROM memories WHERE COALESCE(tokens, x'') = x''"
        ).fetchone()[0]
        if empty_tokens != 0:
            raise SystemExit("v3 lexical home rows must carry nonempty tokens")
    finally:
        conn.close()


# ----------------------------------------------------------------------- main
def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


GENERATED = [
    ("cluster_goldens.json", gen_cluster_goldens),
    ("corpus_registry_schema.json", gen_corpus_registry_schema),
    ("authoring_template.json", gen_authoring_template),
    ("evidence_rung_cases.json", gen_evidence_rung_cases),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", help="path to the built crow binary")
    ap.add_argument("--out", default=os.path.dirname(os.path.abspath(__file__)))
    ap.add_argument("--verify", action="store_true")
    args = ap.parse_args()

    diffs = 0
    for name, fn in GENERATED:
        data = jbytes(fn())
        path = os.path.join(args.out, name)
        if args.verify:
            with open(path, "rb") as fh:
                on_disk = fh.read()
            if on_disk != data:
                print("DIFF %s" % name)
                diffs += 1
            else:
                print("ok   %s %s" % (sha256_bytes(data)[:16], name))
        else:
            with open(path, "wb") as fh:
                fh.write(data)
            print("wrote %s %s" % (sha256_bytes(data)[:16], name))

    db_path = os.path.join(args.out, "lexical_v3_home", "crow.db")
    if args.verify:
        if not os.path.exists(db_path):
            print("DIFF lexical_v3_home/crow.db missing")
            diffs += 1
        else:
            verify_v3_home_shape(db_path)
            with open(db_path, "rb") as fh:
                print("ok   %s lexical_v3_home/crow.db"
                      % sha256_bytes(fh.read())[:16])
    else:
        if not args.binary:
            raise SystemExit("--binary is required to build lexical_v3_home")
        build_lexical_v3_home(args.binary, args.out)
        with open(db_path, "rb") as fh:
            print("wrote %s lexical_v3_home/crow.db"
                  % sha256_bytes(fh.read())[:16])

    if diffs:
        raise SystemExit("%d diff(s)" % diffs)
    print("0 diff(s)" if args.verify else "done")


if __name__ == "__main__":
    main()
