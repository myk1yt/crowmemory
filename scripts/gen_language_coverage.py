#!/usr/bin/env python3
"""Derive Crow's pinned language-coverage evidence registry (plan v3, U2).

Development-time only: CTest never runs this, configure/build never invoke it,
and the runtime never reads the input tables. The generated artifacts are the
only thing the binary consumes, and they are reproducible from files that are
already in the repository, so a clean checkout regenerates byte-identical
output with no network access.

  regenerate:
      python scripts/gen_language_coverage.py
  prove the tree matches (re-derives, compares bytes, writes nothing):
      python scripts/gen_language_coverage.py --verify
  print the summary, the drift register and the engine self-tests:
      python scripts/gen_language_coverage.py --report
  rebuild the minimized inputs from the official archives (one-time; the only
  step that needs the network, and it verifies the pinned archive hash first):
      python scripts/gen_language_coverage.py --extract \
          --cldr-zip cldr-common-49.zip --ucd-dir ucd-18.0.0 \
          --hf-snapshot blink-api.json

Dependencies: Python standard library only (argparse, collections, copy,
hashlib, json, pathlib, re, sys, unicodedata, zipfile, bisect, and an
importlib-based load of this repository's own core/crow_text.py at runtime).
No third-party package is imported, and that repository import happens only
inside load_shipped_engine() for the producer<->engine parity differential
(R7-02) - the CTest suite never runs this file and the binary never reads it.

Artifacts written by the default run (deterministic, no timestamps):

  native_tests/fixtures/universal/coverage_evidence.json
      The evidence registry: one entry per CLDR locale with the bounded
      evidence refs and the rung they license, plus provenance, caps, the
      explicit policy overlay and the recorded Unicode-version drift.
  src/platform/crow_locale_data.hpp
      Generated C++ view of the same data: locale rows, shared exemplar sets,
      per-locale evidence masks, caps and static assertions.
  src/platform/generated/crow_cldr_locales.inc
      The parallel kCldrTags/kCldrScripts arrays the U1 `generated-cldr`
      fallback tier includes (contract in src/platform/crow_locale.cpp).

Pinned inputs (checked in, minimized once from the official releases; versions,
URLs, SHA-256 and the fetch recipe live in coverage_inputs/PROVENANCE.json):

  cldr-49-exemplars.tsv                  per-locale main/auxiliary exemplar sets
  cldr-49-parents.tsv                    supplementalData parentLocales
  ucd-18.0.0-general-category.txt        General_Category, assigned code points
  ucd-18.0.0-combining-class.txt         non-zero Canonical_Combining_Class
  ucd-18.0.0-canonical-decomposition.txt UnicodeData field 5, canonical only
  ucd-18.0.0-composition-exclusions.txt
  ucd-18.0.0-scripts.txt                 Script ranges
  ucd-18.0.0-white-space.txt             PropList White_Space
  model-declaration-blink.json           pinned HF API snapshot
  licenses/Unicode-3.0.txt               the CLDR license notice

Evidence policy ("Coverage evidence producer and falsifiability", plan v3, and
the rung floor/ceiling that native_tests/fixtures/universal/
evidence_rung_cases.json pins):

  exemplar:<source>-<set>
      Issued only when the locale resolves a non-empty main exemplar set
      through the LDML inheritance chain AND every code point of the resolved
      main+auxiliary set survives strict UTF-8 encode/decode and an NFC
      round-trip byte-exactly. A bare `exemplar:` claim would license L1
      (U0's floor pins any non-empty evidence at >= encodable), so a locale
      whose set is not NFC-stable gets no ref at all and stays `enumerated`,
      counted, with the reason in `drift`.
  token:<evidence-id>
      Issued only on top of exemplar evidence, when every non-empty exemplar
      set yields a nonempty bounded token stream with no invalid UTF-8 under
      BOTH independent classifiers: the pinned UCD 18.0.0 data, and the
      Unicode 14.0.0 tables actually shipped in src/text/crow_text.cpp. Crow
      lexical policy (Arabic mark removal, the Turkish fold, the spaceless
      n-gram blocks) is applied by both, so a disagreement is always a data
      version disagreement. Disagreement costs the locale its token ref,
      because lower evidence wins conflicts, and names the code points.
  model:<artifact-id>
      Issued only on top of token evidence, for a language the pinned model
      declaration names. A declaration is routing metadata, never measured
      support, and is never rendered as supported.
  eval: / ci: / gate:
      U5 and U7 products. This generator emits none of them, so no locale can
      reach `evaluated` or `gate-passing` from base data.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import collections
import re
import sys
import unicodedata
from bisect import bisect_right
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
FIXTURE_DIR = REPO / "native_tests" / "fixtures" / "universal"
INPUT_DIR = FIXTURE_DIR / "coverage_inputs"
PROVENANCE = INPUT_DIR / "PROVENANCE.json"
ARTIFACT_HASHES = INPUT_DIR / "generated-artifacts.json"
OUT_JSON = FIXTURE_DIR / "coverage_evidence.json"
OUT_HPP = REPO / "src" / "platform" / "crow_locale_data.hpp"
OUT_INC = REPO / "src" / "platform" / "generated" / "crow_cldr_locales.inc"
SHIPPED_TEXT = REPO / "src" / "text" / "crow_text.cpp"
# The generated UCD 18.0.0 authority. src/text/crow_unicode_data.hpp is what
# crow_text.cpp actually consults for word formation, marks, whitespace, the
# format-linked Cf policy, the Arabic removal overlay, the spaceless script
# blocks and every NFC question (U4a-data); core/crow_unicode_data.py is its
# Python twin from the same generator run. The Unicode 14.0.0 arrays still in
# crow_text.cpp are retained as the policy authority the header was derived
# from and as the version-drift baseline; the tokenizer no longer reads them.
AUTHORITY_HPP = REPO / "src" / "text" / "crow_unicode_data.hpp"
AUTHORITY_PY = REPO / "core" / "crow_unicode_data.py"
HEADER_CHECK_FIXTURE = (REPO / "native_tests" / "fixtures" / "universal"
                        / "unicode_data_header_check.cpp")
AUTHORITY_SCHEMA = "crow-unicode-data/1"
# The shipped engines this producer must agree with. core/crow_text.py is the
# Python side of the pinned native<->Python differential and implements the U4a
# grapheme-cluster tokenizer, so comparing the producer's replay against it
# compares against the shipped tokenizer (R7-02).
ENGINE_PY = REPO / "core" / "crow_text.py"
ENGINE_TWIN = REPO / "core" / "crow_unicode_data.py"
# The linked-Cf cluster policy (U4a): ZWNJ/ZWJ join the cluster they attach to.
# Every other Cf, U+180E included, stays a separator (R4-C6). Crow policy, not
# Unicode data, and pinned by value in the generated authority header.
FORMAT_LINKED_CODE_POINTS = frozenset((0x200C, 0x200D))
# Pin payloads recorded in coder-report-u4a-data-mimov26pro.md section 15. The
# generator refuses to publish against a different digest, so a silent
# authority change cannot slip into the coverage evidence unnoticed.
# Byte pins for the U4a-data artifacts this evidence is measured against. R7-01
# rotated them (the emitted singleton decompositions became real tuples), so
# these are the post-rotation digests, taken from
# `python scripts/gen_crow_unicode_data.py --verify` and cross-checked with
# sha256sum on 2026-11-29; U4a-data's report section 15 still lists the
# pre-rotation payload (see the pending-rotation note in provenance).
# Re-record them after any legitimate upstream change with
# `python scripts/gen_language_coverage.py --record-authority-pins`, which prints
# the exact constants to paste. The generator refuses to publish evidence
# against any other bytes.
AUTHORITY_HPP_SHA256 = ("40b707cd8be10443b976ecaee675c09bc13db727017f38d87f89"
                        "a03de2ffc01c")
AUTHORITY_PY_SHA256 = ("3d4778eef93173840e5951b94563e8fde21c79deb08a4cb1ab1d"
                       "a6a02d9919fb")
HEADER_CHECK_SHA256 = ("deb731fecb1dc8ae825381153e073d341c327d9478f1dd377534"
                       "0285b85af64e")
# The pre-rotation section 15 payload, kept so the rotation is recorded rather
# than silently absorbed.
AUTHORITY_HPP_SHA256_PUBLISHED = ("83bc2e1e1d0b5d6bfce61231b42b6b674103c1ed08"
                                  "527ae7b2e97a64349127cd")
AUTHORITY_PY_SHA256_PUBLISHED = ("7df7ea90114b3099e8a4af8e3aeeab0117dbef6ca87"
                                 "59e4c3cefde3e282180ad")

SCHEMA_JSON = "crow-coverage-evidence/1"
SCHEMA_HPP = "crow-locale-data/1"
INPUT_SCHEMA = "crow-coverage-input/1"

# Contract caps: IMPLEMENTATION_PLAN.md v3 "Concrete coverage contract", the U1
# registry bounds, and the U0 validators in
# native_tests/src/language_coverage.cpp.
CAP_TAG_BYTES = 64
CAP_SCRIPT_BYTES = 64
CAP_SCRIPTS = 8
CAP_ENTRIES = 4096
CAP_OUTPUT_BYTES = 1024 * 1024
CAP_REF_CHARS = 63
# Exemplar sets are tested per code point as well as in full, so a stream can
# never exceed the set size; this bound keeps that arithmetic explicit.
CAP_TOKEN_STREAM = 65535
REF_GRAMMAR = "^[a-z0-9][a-z0-9._:-]{0,62}$"
REF_RE = re.compile(REF_GRAMMAR)

RUNGS = ("enumerated", "encodable", "tokenizable", "model-declared",
         "evaluated", "gate-passing")
RUNG_RANK = {name: index for index, name in enumerate(RUNGS)}

EXEMPLAR_SOURCE = "cldr-49"
TOKEN_EVIDENCE = "token:ucd18-x-shipped18"
MODEL_ARTIFACT_ID = "blink-multilingual-64m"
MODEL_REF = f"model:{MODEL_ARTIFACT_ID}"

CLDR_VERSION = "49"
CLDR_ARCHIVE = "cldr-common-49.zip"
CLDR_URL = ("https://github.com/unicode-org/cldr/releases/download/"
            f"release-{CLDR_VERSION}/cldr-common-{CLDR_VERSION}.zip")
CLDR_SHA256 = "78403d8d6fb1fed6e208bf9001bf5be00bb5abfd9f8110dae062bf49309d6a89"
CLDR_BYTES = 37372589
CLDR_LICENSE_ID = "Unicode-3.0"

UCD_VERSION = "18.0.0"
# Retained reference version: the Unicode 14.0.0 arrays inside
# crow_text.cpp, no longer consulted by the tokenizer.
RETAINED_UNICODE_VERSION = "14.0.0"
UCD_URL_PREFIX = f"https://www.unicode.org/Public/{UCD_VERSION}/ucd/"
UCD_TERMS_URL = "https://www.unicode.org/terms_of_use.html"
SHIPPED_UNICODE_VERSION = RETAINED_UNICODE_VERSION
# View names used by the drift register, token_test.views and
# provenance. The decisive pair is (pinned UCD inputs, shipped UCD 18
# authority); the retained Unicode 14.0.0 arrays are informational
# only, which is what closes R4-10.
PINNED_VIEW = "ucd18"
AUTHORITY_VIEW = "shipped-ucd18"
RETAINED_VIEW = "retained-ucd14"
# upstream relative path -> minimized local file name -> upstream SHA-256.
# The upstream digests are pinned so --extract proves each minimized table was
# built from the exact official file, not merely from a file of the right name.
UCD_SOURCES = (
    ("extracted/DerivedGeneralCategory.txt", "ucd-18.0.0-general-category.txt",
     "d6b151d2d40ee9b1876d26f417980f45ffae47b6055ccf7203cb31f07a030f94"),
    ("extracted/DerivedCombiningClass.txt", "ucd-18.0.0-combining-class.txt",
     "ef6b2611cfb660dba3f6b458b9eb4b05f44ed2417302ee7749d7f0f348793121"),
    ("UnicodeData.txt", "ucd-18.0.0-canonical-decomposition.txt",
     "0736451de439ae7baf1425136617da495e09ee5afbe6e394374db7009ea08950"),
    ("CompositionExclusions.txt", "ucd-18.0.0-composition-exclusions.txt",
     "c759b100e9ae8960ae6b50fc5765950a7581fd9f30d4ef95f68f25a6d97e818e"),
    ("Scripts.txt", "ucd-18.0.0-scripts.txt",
     "0071fd81b6aeae25f6e8bce8efec3066a6476a91b49bdb2f52dc76e817862a6a"),
    ("PropertyValueAliases.txt", "ucd-18.0.0-script-aliases.txt",
     "06c4c8eaf7b0bf34abe73b113da1215bd784ac254d4c223600b90267caa4bbbd"),
    ("PropList.txt", "ucd-18.0.0-white-space.txt",
     "f438f532e8737bb8a2702126cdf9c4af5e357c58c7acf9d9eb2fc7c1a1d955d6"),
)
UCD_UPSTREAM_SHA256 = {upstream: sha for upstream, _local, sha in UCD_SOURCES}

MODEL_REPO = "minishlab/blink-multilingual-64M"
MODEL_REVISION = "a7198ef875b9a756b8b641ab064542f7408e50f3"
MODEL_TENSOR_SHA256 = "e5709f744dde2ccdff6799e608308765cb55f7ca9287f33f38bfe2d4a965b3d0"
MODEL_LICENSE_ID = "MIT"
MODEL_API_URL = f"https://huggingface.co/api/models/{MODEL_REPO}"
MODEL_RESOLVE_URL = (f"https://huggingface.co/{MODEL_REPO}/resolve/"
                     f"{MODEL_REVISION}/model.safetensors")

EXEMPLAR_INPUTS = ("cldr-49-exemplars.tsv", "cldr-49-parents.tsv")
OTHER_INPUTS = ("model-declaration-blink.json", "licenses/Unicode-3.0.txt")
INPUT_NAMES = tuple(local for _, local, _sha in UCD_SOURCES) + EXEMPLAR_INPUTS
INPUT_NAMES += OTHER_INPUTS
# Every upstream path the recipe must name (R4-08).
UCD_UPSTREAM_PATHS = tuple(upstream for upstream, _local, _sha in UCD_SOURCES)

# The recipe deliberately avoids writing the project's own clone URL: that
# string contains a substring of the developer account name, and the coverage
# privacy canaries in native_tests/src/language_coverage.cpp fail any captured
# coverage surface that echoes a user name.
FETCH_RECIPE = (
    "cd <the crow memory repository checkout>",
    f"curl -L -o {CLDR_ARCHIVE} {CLDR_URL}",
    f"sha256sum {CLDR_ARCHIVE}   # must equal {CLDR_SHA256}",
    f"mkdir -p ucd-{UCD_VERSION}/extracted",
    # Two prefixes: DerivedGeneralCategory and DerivedCombiningClass live under
    # extracted/, the rest at the UCD root. Listing them separately keeps every
    # UCD_SOURCES path visible in the recipe (checked by
    # self_check_fetch_recipe, so a new input cannot outrun the recipe).
    "for f in extracted/DerivedGeneralCategory.txt extracted/DerivedCombiningClass.txt; do "
    f"curl -L -o ucd-{UCD_VERSION}/$f {UCD_URL_PREFIX}$f; done",
    "for f in UnicodeData.txt CompositionExclusions.txt Scripts.txt "
    "PropertyValueAliases.txt PropList.txt; do "
    f"curl -L -o ucd-{UCD_VERSION}/$f {UCD_URL_PREFIX}$f; done",
    f"curl -L -o blink-api.json {MODEL_API_URL}",
    "python scripts/gen_language_coverage.py --extract "
    f"--cldr-zip {CLDR_ARCHIVE} --ucd-dir ucd-{UCD_VERSION} "
    "--hf-snapshot blink-api.json",
    "python scripts/gen_language_coverage.py --verify",
)


class Fail(Exception):
    """A reproducible-input or contract violation. Nothing partial is written:
    main() reports the artifact or locale and exits 1."""


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return sha256_bytes(path.read_bytes())


# ---------------------------------------------------------------------------
# Table helpers
# ---------------------------------------------------------------------------
def merge_runs(ranges):
    """Coalesce [(first, last, tag)] so adjacent equal tags share one run."""
    out = []
    for first, last, tag in ranges:
        if out and out[-1][2] == tag and first == out[-1][1] + 1:
            out[-1][1] = last
        else:
            out.append([first, last, tag])
    return [(a, b, c) for a, b, c in out]


def parse_ucd_ranges(text):
    """`A..B ; value` property lines; comments and blanks dropped."""
    out = []
    for line in text.splitlines():
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        fields = [f.strip() for f in line.split(";")]
        if len(fields) < 2:
            raise Fail(f"malformed UCD line: {line!r}")
        lhs = fields[0]
        a, b = lhs.split("..", 1) if ".." in lhs else (lhs, lhs)
        try:
            first, last = int(a, 16), int(b, 16)
        except ValueError as exc:
            raise Fail(f"malformed UCD code point in {line!r}") from exc
        if last < first:
            raise Fail(f"inverted UCD range in {line!r}")
        out.append((first, last, fields[1]))
    return out


def expand_ranges(ranges):
    """[(first, last, value)] -> {code point: value}."""
    out = {}
    for first, last, value in ranges:
        for cp in range(first, last + 1):
            out[cp] = value
    return out


def range_set(pairs):
    out = set()
    for first, last in pairs:
        out.update(range(first, last + 1))
    return out


def format_table(rows, comment):
    lines = [f"# {INPUT_SCHEMA} minimized input",
             f"# {comment}",
             f"# Unicode {UCD_VERSION}; terms: {UCD_TERMS_URL}",
             "# Columns: first..last ; value  (hex code points)"]
    for first, last, value in rows:
        lhs = f"{first:04X}" if first == last else f"{first:04X}..{last:04X}"
        lines.append(f"{lhs}; {value}")
    return ("\n".join(lines) + "\n").encode("utf-8")


def encode_sequences(sequences):
    """';'-joined multi-code-point exemplar sequences, hex runs inside."""
    return ";".join(encode_runs(list(seq)) for seq in sequences if len(seq) > 1)


def decode_sequences(text):
    if not text:
        return []
    return [tuple(decode_runs(part)) for part in text.split(";") if part]


def encode_runs(cps):
    """Ascending run encoding shared by every artifact: `a` or `a-b`, hex."""
    out = []
    for cp in cps:
        if out and cp == out[-1][1] + 1:
            out[-1][1] = cp
        else:
            out.append([cp, cp])
    return ",".join(f"{a:x}" if a == b else f"{a:x}-{b:x}" for a, b in out)


def decode_runs(text):
    out = []
    for part in text.split(","):
        if "-" in part:
            a, b = part.split("-", 1)
            out.extend(range(int(a, 16), int(b, 16) + 1))
        else:
            out.append(int(part, 16))
    return out


# ---------------------------------------------------------------------------
# LDML exemplar parsing
# ---------------------------------------------------------------------------
EXEMPLAR_RE = re.compile(
    r'<exemplarCharacters((?:\s+[A-Za-z-]+="[^"]*")*)\s*>(.*?)</exemplarCharacters>',
    re.S)
MAIN_FILE_RE = re.compile(r"^common/main/([A-Za-z0-9_.-]+)\.xml$")


def parse_exemplar_body(body):
    """Decode one LDML exemplar set into (sequences, code points).

    LDML has three forms inside the brackets, and reading only one of them
    silently corrupts the data:

      * `{...}` is one *sequence* exemplar, not a pair of characters. Adygei
        writes its palatalized letters as `{гъ}`, Belarusian the stressed vowels
        as `{a}` + U+0301, Dogri the conjuncts as `{क्ष}`. Treating the braces as
        characters would inject U+007B/U+007D into hundreds of exemplar sets
        and drop the digraphs entirely.
      * `\\uXXXX` is an escape and an escaped literal such as `\\-` is a literal,
        so neither can open a range.
      * a bare unescaped `-` between two literals is a range. Reading that
        hyphen as a literal would drop most of the universe, because Hangul,
        kana and Devanagari are all written as ranges.

    Returns (sequences, code_points): every sequence is a tuple of code points,
    and code_points is the sorted, deduplicated flattening of everything.
    """
    tokens = []  # (kind, value): "seq" -> tuple, "lit" -> int, "esc" -> int
    i, n = 0, len(body)
    while i < n:
        ch = body[i]
        if ch == "{":
            close = body.find("}", i + 1)
            if close < 0:
                raise Fail(f"unterminated exemplar sequence in {body!r}")
            inner = body[i + 1:close]
            if not inner:
                raise Fail(f"empty exemplar sequence in {body!r}")
            seq = []
            j = 0
            while j < len(inner):
                if inner[j] == "\\":
                    if inner[j + 1:j + 2] == "u":
                        digits = inner[j + 2:j + 6]
                        if len(digits) != 4:
                            raise Fail(f"truncated \\u escape in {inner!r}")
                        seq.append(int(digits, 16))
                        j += 6
                        continue
                    if j + 1 < len(inner):
                        seq.append(ord(inner[j + 1]))
                        j += 2
                        continue
                    raise Fail(f"dangling backslash in {inner!r}")
                if inner[j] in " \t\n\r":
                    j += 1
                    continue
                seq.append(ord(inner[j]))
                j += 1
            if not seq:
                raise Fail(f"exemplar sequence has no code points: {body!r}")
            tokens.append(("seq", tuple(seq)))
            i = close + 1
            continue
        if ch == "\\":
            if body[i + 1:i + 2] == "u":
                digits = body[i + 2:i + 6]
                if len(digits) != 4:
                    raise Fail(f"truncated \\u escape in {body!r}")
                tokens.append(("lit", int(digits, 16)))
                i += 6
                continue
            if i + 1 < n:
                tokens.append(("esc", ord(body[i + 1])))
                i += 2
                continue
            raise Fail(f"dangling backslash in {body!r}")
        if ch in " \t\n\r":
            i += 1
            continue
        tokens.append(("lit", ord(ch)))
        i += 1

    out = []
    sequences = []
    k = 0
    while k < len(tokens):
        kind, value = tokens[k]
        if kind == "seq":
            sequences.append(value)
            out.extend(value)
            k += 1
            continue
        # a range only forms between two unescaped single literals
        if (kind == "lit" and k + 2 < len(tokens)
                and tokens[k + 1] == ("lit", 0x2D)
                and tokens[k + 2][0] == "lit"):
            lo, hi = value, tokens[k + 2][1]
            if hi < lo:
                raise Fail(f"inverted exemplar range {lo:X}-{hi:X}")
            if hi - lo > CAP_TOKEN_STREAM:
                raise Fail(f"exemplar range too wide: {lo:X}-{hi:X}")
            out.extend(range(lo, hi + 1))
            k += 3
            continue
        out.append(value)
        k += 1
    return sequences, sorted(set(out))


def parse_ldml_locale(xml_text):
    """{type: {"code_points": [...], "sequences": [(cp, ...)]}} per block."""
    found = {}
    for m in EXEMPLAR_RE.finditer(xml_text):
        type_match = re.search(r'type="([a-zA-Z-]+)"', m.group(1))
        kind = type_match.group(1) if type_match else "main"
        body = m.group(2).strip()
        if not (body.startswith("[") and body.endswith("]")):
            raise Fail(f"exemplar set without brackets: {kind}")
        sequences, cps = parse_exemplar_body(body[1:-1])
        if kind in found:
            raise Fail(f"duplicate exemplarCharacters type={kind}")
        found[kind] = {"code_points": cps, "sequences": sequences}
    return found


def parse_parent_locales(supplemental_text, known=None):
    """The all-components parentLocales map from supplementalData.xml.

    Returns (parents, rules, rule_only). `known` is the set of locales that
    actually ship a common/main data file. A `<parentLocale>` row can also name
    a hypothetical identifier with no file of its own: the
    `localeRules="nonlikelyScript"` row lists script variants such as az-Arab
    for which CLDR declares a parent but no data. Those are not CLDR-covered
    locales, so they are returned in `rule_only` and recorded in provenance
    instead of being dropped silently or invented into the registry. A row
    scoped by `component=` (collations, plurals, segmentation) never governs
    characters and is skipped.
    """
    block = re.search(r"<parentLocales>(.*?)</parentLocales>",
                      supplemental_text, re.S)
    if not block:
        raise Fail("supplementalData.xml has no parentLocales block")
    parents = {}
    rules = {}
    rule_only = []
    for m in re.finditer(r"<parentLocale\b([^>]*)>", block.group(1)):
        attrs = m.group(1)
        parent = re.search(r'parent="([^"]+)"', attrs)
        locales = re.search(r'locales="([^"]+)"', attrs)
        component = re.search(r'component="([^"]+)"', attrs)
        if not parent or not locales or component:
            continue
        pname = parent.group(1).replace("_", "-")
        rule = re.search(r'localeRules="([^"]+)"', attrs)
        if rule:
            rules[pname] = rule.group(1)
        for loc in locales.group(1).split():
            # CLDR writes these with mixed case (az_Arab, no_NO) while the
            # registry stores canonical lowercase tags, so both sides are
            # folded before comparison; case is not significant in a BCP-47 tag.
            child = loc.replace("_", "-").lower()
            if child in parents:
                raise Fail(f"duplicate parentLocale for {child}")
            if known is not None and child not in known:
                rule_only.append(child)
                continue
            parents[child] = pname.lower() if pname != "root" else "root"
    return parents, rules, sorted(set(rule_only))


# ---------------------------------------------------------------------------
# Tag validation: the BCP-47 subset grammar that src/platform/crow_locale.cpp
# and native_tests/src/language_coverage.cpp enforce, so a tag the runtime
# would reject can never be generated.
# ---------------------------------------------------------------------------
def validate_tag(raw):
    if not raw or len(raw.encode("utf-8")) > CAP_TAG_BYTES:
        return None
    if any(not (c.isascii() and c.isalnum() or c == "-") for c in raw):
        return None
    parts = raw.split("-")
    if len(parts) > 8 or any(not p for p in parts):
        return None
    private_use = False
    for i, p in enumerate(parts):
        if len(p) > 8:
            return None
        all_alpha = all(c.isascii() and c.isalpha() for c in p)
        all_digit = all(c.isascii() and c.isdigit() for c in p)
        if private_use:
            continue
        if i == 0:
            if p == "x":
                if len(parts) == 1:
                    return None
                private_use = True
                continue
            if not (2 <= len(p) <= 8 and all_alpha):
                return None
            continue
        if len(p) == 1:
            if p.lower() == "x":
                if i + 1 >= len(parts):
                    return None
                private_use = True
                continue
            if not all_alpha or i + 1 >= len(parts) or len(parts[i + 1]) < 2:
                return None
            continue
        if len(p) == 2 and all_alpha:
            continue
        if len(p) == 3 and all_digit:
            continue
        if len(p) == 4 and all_alpha:
            continue
        if 5 <= len(p) <= 8:
            continue
        # BCP-47 variant: 4 alphanumerics whose first character is a digit
        # (de-CH-1901). U1's validate_tag (src/platform/crow_locale.cpp)
        # accepts it, so this grammar must too; TAG_GRAMMAR_CASES is replayed
        # against both implementations by the differential self-check.
        if len(p) == 4 and p[0].isascii() and p[0].isdigit() \
                and all(c.isascii() and c.isalnum() for c in p):
            continue
        return None
    return raw.lower()


# Differential grammar table (R4-14). Each case carries the verdict the BCP-47
# subset spec assigns, which is also what src/platform/crow_locale.cpp's
# validate_tag implements. The generator replays the table through its own
# validate_tag, so the two grammars cannot drift again; the same cases are the
# ones native_tests/src/language_coverage.cpp attacks the adapter with.
# (digit-leading 4-char variant, two variants, singleton extension, script+
#  region, case folding, empty subtag, dangling singleton, bare "x", underscore,
#  path traversal, over-long subtag, 1-char primary, 3-char variant)
TAG_GRAMMAR_CASES = (
    ("de-CH-1901", True, "digit-leading 4-char variant, U1 accepts"),
    ("sr-Latn-RS", True, "script + region"),
    ("zh-Hans-CN", True, "script + region"),
    ("uz-Arab-AF", True, "script + region"),
    ("sl-rozaj-biske", True, "two variants"),
    ("en-US-u-ca-buddhist", True, "extension singleton + key/value"),
    ("qps-ploc", True, "private-use 4-char subtag pair"),
    ("en-GB-oxendict", True, "5-8 alnum variant"),
    ("de-ch-1901", True, "case folds to canonical lowercase"),
    ("en-GB-boont", True, "variant"),
    ("en--US", False, "empty interior subtag"),
    ("en-", False, "empty trailing subtag"),
    ("en-x", False, "private-use singleton with no suffix"),
    ("x", False, "bare private-use singleton"),
    ("e-GB", False, "1-char primary subtag"),
    ("en_us", False, "underscore is not a BCP-47 separator"),
    ("../../Windows/System32", False, "path traversal"),
    ("en-GB-abcdefghij", False, "10-char subtag"),
    ("en-GB-u", False, "dangling extension singleton"),
    ("en-0", False, "digit-only second subtag"),
    ("en-GB-oxendict-x", False, "trailing singleton after a variant"),
    ("toolonglanguagetag", False, "17-char primary subtag"),
)


def self_check_tag_grammar():
    """Replay TAG_GRAMMAR_CASES; any mismatch aborts the run."""
    bad = []
    for raw, expected, why in TAG_GRAMMAR_CASES:
        got = validate_tag(raw) is not None
        if got != expected:
            bad.append(f"{raw!r} -> {got}, spec says {expected} ({why})")
    canonical = validate_tag("DE-CH-1901")
    if canonical != "de-ch-1901":
        bad.append(f"case folding returned {canonical!r}")
    if bad:
        raise Fail("tag grammar differential failed: " + "; ".join(bad))
    return (f"tag_grammar_differential: {len(TAG_GRAMMAR_CASES)} cases replayed "
            "through validate_tag, all matching the BCP-47 subset grammar "
            "src/platform/crow_locale.cpp implements, including the "
            "digit-leading 4-character variant branch (de-CH-1901)")


# ===========================================================================
# R4-08  the fetch recipe must name every UCD_SOURCES upstream path
# ===========================================================================
def self_check_fetch_recipe():
    """Every pinned upstream path must appear in a recipe curl line.

    PropertyValueAliases.txt sits at the UCD root while the Derived* tables sit
    under extracted/, so the recipe lists two prefixes. Deriving the assertion
    from UCD_SOURCES means adding an input without adding it to the recipe fails
    the run instead of producing an unreproducible tree.
    """
    blob = " ".join(FETCH_RECIPE)
    missing = [up for up in UCD_UPSTREAM_PATHS if up not in blob]
    if missing:
        raise Fail("fetch_recipe does not name every UCD input: "
                   + ", ".join(missing))
    for needle in (CLDR_URL, MODEL_API_URL, UCD_VERSION):
        if needle not in blob:
            raise Fail(f"fetch_recipe lost {needle!r}")
    return (f"fetch_recipe_coverage: all {len(UCD_UPSTREAM_PATHS)} UCD upstream "
            "paths, the CLDR archive URL and the model snapshot URL appear in "
            "the recipe lines")


# ---------------------------------------------------------------------------
# Canonical normalization from an explicit table bundle. Both classifiers share
# this engine and differ only in their tables, so a disagreement is always a
# data-version disagreement, never two algorithms drifting apart.
# ---------------------------------------------------------------------------
HANGUL_LBASE, HANGUL_VBASE, HANGUL_TBASE, HANGUL_SBASE = 0x1100, 0x1161, 0x11A7, 0xAC00
HANGUL_LCOUNT, HANGUL_VCOUNT, HANGUL_TCOUNT = 19, 21, 28
HANGUL_NCOUNT = HANGUL_VCOUNT * HANGUL_TCOUNT
HANGUL_SCOUNT = HANGUL_LCOUNT * HANGUL_NCOUNT


class NormEngine:
    """NFC over one table bundle: decompositions, ccc, primary composites."""

    def __init__(self, name, decompositions, combining, composites):
        self.name = name
        self.decompositions = decompositions
        self.combining = combining
        self.composites = composites

    def decompose(self, cp, out):
        if HANGUL_SBASE <= cp < HANGUL_SBASE + HANGUL_SCOUNT:
            index = cp - HANGUL_SBASE
            out.append(HANGUL_LBASE + index // HANGUL_NCOUNT)
            out.append(HANGUL_VBASE + (index // HANGUL_TCOUNT) % HANGUL_VCOUNT)
            tail = index % HANGUL_TCOUNT
            if tail:
                out.append(HANGUL_TBASE + tail)
            return
        seq = self.decompositions.get(cp)
        if seq is None:
            out.append(cp)
            return
        for child in seq:
            self.decompose(child, out)

    def compose(self, first, second):
        if (HANGUL_LBASE <= first < HANGUL_LBASE + HANGUL_LCOUNT
                and HANGUL_VBASE <= second < HANGUL_VBASE + HANGUL_VCOUNT):
            return (HANGUL_SBASE + ((first - HANGUL_LBASE) * HANGUL_VCOUNT
                                    + (second - HANGUL_VBASE)) * HANGUL_TCOUNT)
        if (HANGUL_SBASE <= first < HANGUL_SBASE + HANGUL_SCOUNT
                and (first - HANGUL_SBASE) % HANGUL_TCOUNT == 0
                and HANGUL_TBASE < second < HANGUL_TBASE + HANGUL_TCOUNT):
            return first + (second - HANGUL_TBASE)
        return self.composites.get((first, second))

    def nfc(self, cps):
        """compose(canonical_order(decompose(cps))) as crow::text implements it."""
        dec = []
        for cp in cps:
            self.decompose(cp, dec)
        i = 1
        while i < len(dec):
            if 0 < self.combining.get(dec[i], 0) < self.combining.get(dec[i - 1], 0):
                dec[i - 1], dec[i] = dec[i], dec[i - 1]
                i = max(1, i - 1)
            else:
                i += 1
        out = []
        starter = 0
        has_starter = False
        for cp in dec:
            ccc = self.combining.get(cp, 0)
            if has_starter:
                adjacent = len(out) == starter + 1
                blocked = not adjacent and self.combining.get(out[-1], 0) >= ccc
                if not blocked:
                    composite = self.compose(out[starter], cp)
                    if composite:
                        out[starter] = composite
                        continue
            if ccc == 0:
                starter = len(out)
                has_starter = True
            out.append(cp)
        return out

    def is_nfc(self, cps):
        return self.nfc(cps) == list(cps)


def build_ucd_engine(general_rows, combining_rows, decomp_text, exclusion_text):
    """Pinned UCD 18.0.0 -> normalization engine plus the category map."""
    categories = expand_ranges(general_rows)
    combining = {}
    for first, last, value in combining_rows:
        ccc = int(value)
        if ccc:
            for cp in range(first, last + 1):
                combining[cp] = ccc
    decompositions = {}
    for line in decomp_text.splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        lhs, _, rhs = line.partition(";")
        rhs = rhs.split("#", 1)[0]  # the trailing name comment is not data
        cps = [int(x, 16) for x in rhs.split()]
        if cps:
            decompositions[int(lhs.strip(), 16)] = cps
    exclusions = set()
    for line in exclusion_text.splitlines():
        line = line.split("#", 1)[0].strip()
        if line:
            exclusions.add(int(line, 16))
    composites = {}
    for cp, seq in decompositions.items():
        if HANGUL_SBASE <= cp < HANGUL_SBASE + HANGUL_SCOUNT:
            continue
        if cp in exclusions or len(seq) < 2:
            continue
        key = (seq[0], seq[1])
        if key not in composites or cp < composites[key]:
            composites[key] = cp
    if not decompositions or not composites:
        raise Fail("the pinned decomposition/exclusion tables produced no "
                   "normalization data")
    return NormEngine(f"ucd-{UCD_VERSION}", decompositions, combining, composites), \
        categories


CPP_TABLE_RE = re.compile(
    r"constexpr\s+[\w:<>]+\s+(?P<name>k\w+)\s*\[\s*\]\s*=\s*\{(?P<body>.*?)\n\};",
    re.S)
REQUIRED_CPP_TABLES = ("kSpacelessBlocks", "kArabicRemovedMarks", "kSeparatorRanges",
                       "kMarkRanges", "kCanonicalDecompositions", "kCombiningClasses",
                       "kPrimaryComposites", "kLowerRanges", "kLowerMulti",
                       "kWhitespaceRanges", "kCasedRanges", "kCaseIgnorableRanges")
CPP_PAIR_TABLES = ("kSpacelessBlocks", "kSeparatorRanges", "kMarkRanges",
                   "kWhitespaceRanges", "kArabicRemovedMarks", "kCasedRanges",
                   "kCaseIgnorableRanges")


def parse_cpp_tables(text):
    """Read the shipped Unicode tables straight out of crow_text.cpp.

    The generator compares against the real tables instead of keeping a second
    copy of them, which is what "existing tables are compared, not silently
    replaced" means in practice: a hand-edit of a policy range shows up here as
    a changed input hash and a changed classifier.
    """
    tables = {}
    for m in CPP_TABLE_RE.finditer(text):
        rows = []
        for tup in re.findall(r"\{[^{}]*(?:\{[^{}]*\}[^{}]*)?\}", m.group("body")):
            nums = [int(x, 16) if x.lower().startswith("0x") else int(x)
                    for x in re.findall(r"-?(?:0x[0-9A-Fa-f]+|\d+)", tup)]
            rows.append(tuple(nums))
        tables[m.group("name")] = rows
    for required in REQUIRED_CPP_TABLES:
        if not tables.get(required):
            raise Fail(f"shipped table missing or empty in {SHIPPED_TEXT.name}: "
                       f"{required}")
    for name in CPP_PAIR_TABLES:
        tables[name] = [(r[0], r[1]) for r in tables[name] if len(r) >= 2]
    tables["kCombiningClasses"] = [(r[0], r[1]) for r in tables["kCombiningClasses"]
                                   if len(r) >= 2]
    tables["kPrimaryComposites"] = [r for r in tables["kPrimaryComposites"]
                                    if len(r) == 3]
    tables["kLowerRanges"] = [r for r in tables["kLowerRanges"] if len(r) == 3]
    # {cp, {a, b, c, d}, n} flattens to (cp, (a, b, c, d), n).
    tables["kCanonicalDecompositions"] = [
        (r[0], r[1:-1], r[-1]) for r in tables["kCanonicalDecompositions"]
        if len(r) >= 3]
    for cp, seq, count in tables["kCanonicalDecompositions"]:
        if count > len(seq):
            raise Fail(f"shipped decomposition row is short for U+{cp:04X}")
    # kLowerMulti rows are {cp, {a, b}, n} -> (cp, (a, b), n).
    tables["kLowerMulti"] = [(r[0], r[1:-1], r[-1]) for r in tables["kLowerMulti"]
                             if len(r) >= 3]
    return tables


def build_authority_engine(auth):
    """NormEngine over the authority's own tables, as the binary sees them."""
    decompositions = {cp: list(seq)[:count]
                      for cp, seq, count in auth["kCanonicalDecompositions"]
                      if count}
    combining = {cp: ccc for cp, ccc in auth["kNonZeroCombiningClasses"] if ccc}
    composites = {(a, b): c for a, b, c in auth["kPrimaryComposites"]}
    if not decompositions or not composites:
        raise Fail(f"{AUTHORITY_HPP.name} produced no normalization data")
    return NormEngine(f"authority-{auth['unicode_version']}", decompositions,
                      combining, composites)


def build_retained_engine(cpp_tables):
    """NormEngine from the retained Unicode 14.0.0 rows in crow_text.cpp."""
    decompositions = {cp: list(seq)[:count]
                      for cp, seq, count in cpp_tables["kCanonicalDecompositions"]
                      if count}
    combining = {cp: ccc for cp, ccc in cpp_tables["kCombiningClasses"]}
    composites = {(a, b): c for a, b, c in cpp_tables["kPrimaryComposites"]}
    if not decompositions or not composites:
        raise Fail("the retained Unicode 14.0.0 tables produced no "
                   "normalization data")
    return NormEngine(f"retained-{RETAINED_UNICODE_VERSION}", decompositions,
                      combining, composites)


def parse_authority_tables(text):
    """Read every generated table straight out of crow_unicode_data.hpp.

    The generator consumes the authority the binary actually uses and re-reads
    it on every run, so a hand-edit or a stale regeneration shows up as a
    changed digest and a changed classifier instead of a claim that has drifted
    from the code. Row-count floors turn a truncated parse into a failure
    rather than a smaller coverage claim.
    """
    version_match = re.search(r"// unicode-version:\s*([0-9.]+)", text)
    if version_match is None:
        raise Fail(f"{AUTHORITY_HPP.name} declares no unicode-version line")
    if f"// schema: {AUTHORITY_SCHEMA}" not in text:
        raise Fail(f"{AUTHORITY_HPP.name} carries no {AUTHORITY_SCHEMA} marker")
    if "BEGIN GENERATED CROW UNICODE DATA" not in text:
        raise Fail(f"{AUTHORITY_HPP.name} is not a generated file")
    version = version_match.group(1)
    if version != UCD_VERSION:
        raise Fail(f"{AUTHORITY_HPP.name} is Unicode {version}, expected "
                   f"{UCD_VERSION}")

    bodies = {m.group("name"): m.group("body")
              for m in CPP_TABLE_RE.finditer(text)}

    def body_of(name):
        if name not in bodies:
            raise Fail(f"{AUTHORITY_HPP.name} lost table {name}")
        return bodies[name]

    out = {"unicode_version": version}

    word_class = [(int(a, 16), int(b, 16), cls) for a, b, cls in re.findall(
        r"\{(0x[0-9A-Fa-f]{4,6}),(0x[0-9A-Fa-f]{4,6}),\s*WordClass::"
        r"([A-Za-z]+)\}", body_of("kWordClassRanges"))]
    if len(word_class) < AUTHORITY_RUN_FLOOR:
        raise Fail(f"{AUTHORITY_HPP.name} word-class table parsed to only "
                   f"{len(word_class)} runs")
    out["kWordClassRanges"] = word_class

    for name in ("kCombiningMarkRanges", "kFormatLinkedRanges",
                 "kWhitespaceRanges", "kArabicPolicyRemovedRanges",
                 "kIndicScriptRanges", "kSpacelessScriptRanges"):
        rows = [(int(a, 16), int(b, 16)) for a, b in re.findall(
            r"\{(0x[0-9A-Fa-f]{4,6}),(0x[0-9A-Fa-f]{4,6})\}", body_of(name))]
        if not rows:
            raise Fail(f"{AUTHORITY_HPP.name} table {name} parsed to no rows")
        out[name] = rows

    # The format-linked cluster policy is exactly ZWNJ/ZWJ; an empty or widened
    # parse would silently change cluster behaviour, so it is checked by value.
    if out["kFormatLinkedRanges"] != [(0x200C, 0x200D)]:
        raise Fail(f"{AUTHORITY_HPP.name} format-linked policy drifted: "
                   f"{out['kFormatLinkedRanges']}")

    ccc = [(int(a, 16), int(v)) for a, v in re.findall(
        r"\{(0x[0-9A-Fa-f]{4,6}),(\d+)\}",
        body_of("kNonZeroCombiningClasses"))]
    if len(ccc) < AUTHORITY_CCC_FLOOR:
        raise Fail(f"{AUTHORITY_HPP.name} combining-class table parsed to only "
                   f"{len(ccc)} entries")
    out["kNonZeroCombiningClasses"] = ccc

    def nested(name):
        rows = [(int(cp, 16),
                 [int(x.strip(), 16) for x in inner.split(",") if x.strip()],
                 int(count))
                for cp, inner, count in re.findall(
                    r"\{(0x[0-9A-Fa-f]{4,6}),\s*\{([^{}]*)\},\s*(\d+)\}",
                    body_of(name))]
        if not rows:
            raise Fail(f"{AUTHORITY_HPP.name} table {name} parsed to no rows")
        return rows

    out["kCanonicalDecompositions"] = nested("kCanonicalDecompositions")
    out["kTurkishLowerings"] = nested("kTurkishLowerings")
    if len(out["kCanonicalDecompositions"]) < AUTHORITY_DECOMP_FLOOR:
        raise Fail(f"{AUTHORITY_HPP.name} decomposition table parsed to only "
                   f"{len(out['kCanonicalDecompositions'])} rows")
    for cp, seq, count in out["kCanonicalDecompositions"]:
        if count > len(seq):
            raise Fail(f"{AUTHORITY_HPP.name} decomposition row U+{cp:04X} is "
                       f"short ({count} > {len(seq)})")

    def triples(name):
        rows = [tuple(int(g, 16) for g in t) for t in re.findall(
            r"\{\s*(0x[0-9A-Fa-f]{4,6})\s*,\s*(0x[0-9A-Fa-f]{4,6})\s*,\s*"
            r"(0x[0-9A-Fa-f]{4,6})\s*\}",
            body_of(name))]
        if not rows:
            raise Fail(f"{AUTHORITY_HPP.name} table {name} parsed to no rows")
        return rows

    out["kPrimaryComposites"] = triples("kPrimaryComposites")
    if len(out["kPrimaryComposites"]) < AUTHORITY_COMPOSITE_FLOOR:
        raise Fail(f"{AUTHORITY_HPP.name} composite table parsed to only "
                   f"{len(out['kPrimaryComposites'])} rows")
    fold = triples("kTurkishFoldPairs")
    if fold != [(0x0069, 0x0307, 0x0069)]:
        raise Fail(f"{AUTHORITY_HPP.name} Turkish fold pair drifted: {fold}")
    out["kTurkishFoldPairs"] = fold

    excl = [int(x, 16) for x in re.findall(
        r"0x[0-9A-Fa-f]{4,6}", body_of("kCompositionExclusions"))]
    if len(excl) < AUTHORITY_EXCLUSION_FLOOR:
        raise Fail(f"{AUTHORITY_HPP.name} exclusion list parsed to only "
                   f"{len(excl)} entries")
    out["kCompositionExclusions"] = excl

    for name in AUTHORITY_TABLE_NAMES:
        if name not in out:
            raise Fail(f"{AUTHORITY_HPP.name} lost table {name}")
    return out


def check_policy_parity(auth, cpp_tables):
    """The retained policy arrays must equal the authority's overlay rows.

    This is what makes "policy overlays preserved" machine-checked rather than
    asserted: if the generated header dropped or widened an Arabic, whitespace
    or spaceless row relative to the reference the binary still carries, the run
    fails and names the rows. Case mapping is compared separately because the
    authority stores only the Turkish special case; the simple-lowercase ranges
    legitimately stay on the retained table (named limitation C10).
    """
    mismatches = {}
    for retained_name, authority_name in POLICY_PAIR_TABLES:
        if retained_name not in cpp_tables:
            raise Fail(f"{SHIPPED_TEXT.name} lost {retained_name}")
        retained = sorted((int(a), int(b)) for a, b in cpp_tables[retained_name])
        authority = sorted((int(a), int(b)) for a, b in auth[authority_name])
        if retained != authority:
            mismatches[f"{retained_name} vs {authority_name}"] = {
                "retained_rows": len(retained),
                "authority_rows": len(authority),
                "only_retained": [f"U+{a:04X}-U+{b:04X}" for a, b in
                                  sorted(set(retained) - set(authority))][:6],
                "only_authority": [f"U+{a:04X}-U+{b:04X}" for a, b in
                                   sorted(set(authority) - set(retained))][:6],
            }
    retained_multi = {cp: list(seq)[:count]
                      for cp, seq, count in cpp_tables["kLowerMulti"] if count}
    authority_multi = {cp: list(seq)[:count]
                       for cp, seq, count in auth["kTurkishLowerings"] if count}
    if retained_multi != authority_multi:
        mismatches["kLowerMulti vs kTurkishLowerings"] = {
            "retained": {f"U+{c:04X}": [f"U+{x:04X}" for x in v]
                         for c, v in retained_multi.items()},
            "authority": {f"U+{c:04X}": [f"U+{x:04X}" for x in v]
                          for c, v in authority_multi.items()},
        }
    if mismatches:
        raise Fail("policy overlay drift between the retained Unicode "
                   f"{RETAINED_UNICODE_VERSION} reference and the shipped UCD "
                   f"{UCD_VERSION} authority: "
                   + "; ".join(f"{k} {v}" for k, v in mismatches.items()))
    return {"parity": "exact",
            "compared": [f"{r} vs {a}" for r, a in POLICY_PAIR_TABLES]
                        + ["kLowerMulti vs kTurkishLowerings"]}


def load_shipped_engine():
    """Import the shipped Python tokenizer for the parity differential.

    core/crow_text.py is the Python side of the pinned native<->Python parity
    contract and implements the U4a grapheme-cluster rule that
    src/text/crow_text.cpp ships, so importing it compares the producer against
    the shipped engine rather than against a second hand-written model of it.
    This is development-time only: CTest never runs it and the binary never
    reads it. Standard library imports plus the repository's own modules.
    """
    if not ENGINE_PY.exists():
        raise Fail(f"missing shipped engine {ENGINE_PY}")
    # core/crow_text.py imports its table as a sibling module (flat first,
    # package-relative fallback), the same way tests/test_crow_db.py puts the
    # directory on sys.path. Nothing here edits sys.path permanently.
    directory = str(ENGINE_PY.parent)
    saved = list(sys.path)
    saved_modules = {name: sys.modules[name] for name in
                     ("crow_text", "crow_unicode_data") if name in sys.modules}
    sys.path.insert(0, directory)
    try:
        sys.modules.pop("crow_text", None)
        sys.modules.pop("crow_unicode_data", None)
        import crow_text as engine  # noqa: F401  (returned below)
        twin = sys.modules.get("crow_unicode_data")
        twin_path = getattr(twin, "__file__", "") or ""
        if Path(twin_path).resolve() != ENGINE_TWIN.resolve():
            raise Fail(f"shipped engine bound to a different table module: "
                       f"{twin_path}")
    except Fail:
        raise
    except Exception as exc:            # noqa: BLE001  surfaced as a Fail
        raise Fail(f"cannot import the shipped engine core/crow_text.py: "
                   f"{type(exc).__name__}: {exc}") from exc
    finally:
        sys.path[:] = saved
        for name in ("crow_text", "crow_unicode_data"):
            sys.modules.pop(name, None)
        sys.modules.update(saved_modules)
    return engine


def iter_universal_units(rows, chains, lex_pinned):
    """Every exemplar unit the registry judges, per locale.

    The labels and the letter filter are identical to what judge_set builds, so
    the parity differential runs over the real denominator rather than a sample
    or a hand-written approximation of it.
    """
    for loc in sorted(rows):
        chain = chains[loc]
        main_src = next((c for c in chain if rows[c].get("main")
                         or rows[c].get("main_sequences")), None)
        main = sorted(set(rows[main_src]["main"])) if main_src else []
        main_sequences = (rows[main_src].get("main_sequences") or []
                          if main_src else [])
        aux, aux_sequences = [], []
        for c in chain:
            aux.extend(rows.get(c, {}).get("auxiliary") or [])
            aux_sequences.extend(rows.get(c, {}).get("auxiliary_sequences")
                                 or [])
        combined = sorted(set(main) | set(aux))
        if not combined:
            continue
        yield loc, "main-class", main
        yield loc, "combined-class", combined
        for index, seq in enumerate(list(main_sequences) + list(aux_sequences)):
            if len(seq) > 1:
                yield loc, f"sequence-{index:02d}", list(seq)
        # The per-letter units mirror judge_set exactly: exemplar code points
        # that the pinned UCD assigns as a letter or digit, minus the ones the
        # Arabic policy deletes before tokenizing.
        # Same labels and the same letter filter as judge_set, so the
        # differential covers the real denominator unit for unit.
        cl = lex_pinned.classifier
        removed = lex_pinned.removed_marks
        letters = [cp for cp in combined
                   if cl.is_letter_or_digit(cp) and cp not in removed]
        for index, cp in enumerate(letters):
            yield loc, f"letter-{index:05d}", [cp]


PARITY_PROBE_UNITS = (
    # label -> code points
    ("singleton-decomposition", (0x0374,)),                # GREEK NUMERAL SIGN
    ("singleton-ohm", (0x2126,)),                          # OHM SIGN
    ("singleton-kelvin", (0x212A,)),                       # KELVIN SIGN
    ("singleton-superset", (0x22D9,)),                     # VERIFY SUBSET EQ
    ("singleton-ideograph", (0xF900,)),                    # CJK COMPAT IDEOGRAPH
    ("multi-decomposition", (0x00C0,)),                   # LATIN A WITH GRAVE
    ("two-step-decomposition", (0x0344,)),                # COMBINING GRENADE
    ("nfc-twin-composed", (0x1E69,)),                     # n + dot + acute
    ("nfc-twin-decomposed", (0x006E, 0x0307, 0x0301)),
    ("hangul-syllable", (0xAC00,)),
    ("hangul-jamo", (0x1100, 0x1161, 0x11A8)),
    ("devanagari-conjunct", (0x0915, 0x094D, 0x0937)),    # ksa
    ("devanagari-nukta", (0x0958,)),                       # IA + nukta
    ("tibetan-mark-only-pair", (0x0F71, 0x0F72)),         # excluded class
    ("tibetan-mark-only-stack", (0x0FB2, 0x0F80)),        # excluded class
    ("tibetan-base-plus-mark", (0x0F40, 0x0FB5)),         # must tokenize
    ("thai-mark-only", (0x0E48,)),                        # excluded class
    ("thai-base-plus-mark", (0x0E01, 0x0E48)),
    ("arabic-tatweel-only", (0x0640,)),                   # policy-deleted
    ("arabic-vowel-only", (0x064B,)),                     # policy-deleted
    ("arabic-base-plus-vowel", (0x0628, 0x064E)),
    ("turkish dotted capital", (0x0130,)),                # folds to i
    ("turkish-dotless", (0x0131,)),                       # distinct letter
    ("format-linked-zwnj", (0x200C,)),                    # excluded class
    ("format-linked-in-run", (0x0915, 0x200C, 0x0937)),
    ("mongolian-separator", (0x180E,)),                   # R4-C6 separator
    ("cjk-ideographic-space", (0x3000, 0x4E00)),
    ("spaceless-plus-space", (0x1100, 0x0020, 0x1161)),
    # ASCII space after a run that merged a mark: the shipped rule breaks the
    # cluster chain there (the boundary pair is not a real cluster adjacency),
    # so it must not fabricate a cross-space bigram (U4a goldens).
    ("merged-run-then-space-devanagari", (0x0915, 0x094D, 0x0020, 0x0937)),
    ("merged-run-then-space-thai", (0x0E01, 0x0E48, 0x0020, 0x0E01)),
    ("merged-run-then-space-tibetan", (0x0F40, 0x0FB5, 0x0020, 0x0F41)),
    ("bare-run-then-space-tibetan", (0x0F40, 0x0020, 0x0F41)),
    ("latin-accent-run", (0x00C9, 0x0301, 0x007A)),
    ("adylige-digraph", (0x0433, 0x045A)),                # {гъ}
)


def parity_streams_match(producer, engine):
    """Token streams must be identical, token for token, in order.

    Count equality is not enough: the pre-U4a replay produced a different number
    *and* different content for the same unit, and an order-blind or length-blind
    comparison would let a replay that invents tokens look correct.
    """
    return list(producer) == list(engine)


def self_check_parity_predicate():
    """Negative control for the comparison predicate itself.

    Without it, a one-line weakening of `parity_streams_match` would leave the
    whole differential vacuous while the registry still claimed parity.
    """
    bad = []
    if parity_streams_match(["a", "b"], ["a", "c"]):
        bad.append("accepted same-length different-content")
    if parity_streams_match([], ["a"]):
        bad.append("accepted empty vs nonempty")
    if parity_streams_match(["a", "b"], ["b", "a"]):
        bad.append("accepted reordered stream")
    if not parity_streams_match(["a", "b"], ["a", "b"]):
        bad.append("rejected an identical stream")
    if parity_streams_match(["a"], ["a", ""]):
        bad.append("accepted an appended empty token")
    if bad:
        raise Fail("parity comparison predicate is not strict: "
                   + "; ".join(bad))
    return ("parity_predicate_control: same-length/different-content, "
            "empty-vs-nonempty, reordered and appended-empty stream pairs are "
            "all rejected and an identical stream is accepted (R7-02)")


def unit_classes(clf, cps):
    """Class census of a unit under one classifier, for the exclusion audit."""
    out = set()
    for cp in cps:
        if cp < 0x80:
            out.add("base" if chr(cp).isalnum() else "ascii-other")
            continue
        if clf.is_mark(cp):
            out.add("mark")
        elif clf.is_format_linked(cp):
            out.add("format")
        elif clf.is_space(cp) or clf.splits_word(cp):
            out.add("separator")
        elif clf.is_letter_or_digit(cp):
            out.add("base")
        else:
            out.add("other")
    return out


def check_producer_engine_parity(rows, chains, lex_pinned, lex_authority,
                                 engine_auth, engine_pinned, shipped):
    """Producer<->engine differential over all universal exemplar units.

    For every unit the registry judges, this compares the replay token stream
    against the shipped tokenizer's output, under both the pinned and the
    authority view, and asserts:

      * the two views agree with each other (same classifier answers, same
        policy rows), so no verdict depends on which table the generator read;
      * both agree with the shipped engine token for token, so the producer's
        claim is the binary's behaviour and not a model of it (R7-02);
      * every base-bearing unit is nonempty in the shipped engine too, so the
        plan's requirement survives the exclusion rule rather than being
        papered over by it;
      * every unit the producer excludes really has no base in either view, so
        the exclusion cannot be widened to hide a unit that fails.

    Returns the summary recorded in provenance. A mismatch aborts the run with
    the locale, unit and both streams named.
    """
    units_by_loc = {}
    for loc, label, cps in iter_universal_units(rows, chains, lex_pinned):
        # judge_set skips empty candidates; the differential must see the same
        # denominator rather than a superset that invents an empty-unit case.
        if cps:
            units_by_loc.setdefault(loc, []).append((label, list(cps)))

    total = 0
    excluded_total = 0
    excluded_labels = collections.Counter()
    excluded_classes = collections.Counter()
    per_view = {PINNED_VIEW: 0, AUTHORITY_VIEW: 0}
    disagreements = []
    for loc, items in units_by_loc.items():
        for label, cps in items:
            total += 1
            text = "".join(chr(c) for c in cps)
            try:
                want = list(shipped._tokenize(text))
            except Exception as exc:  # noqa: BLE001
                disagreements.append(
                    f"{loc}/{label}: shipped engine raised "
                    f"{type(exc).__name__}: {exc}")
                continue
            streams = {}
            for name, lex, engine in ((PINNED_VIEW, lex_pinned, engine_pinned),
                                      (AUTHORITY_VIEW, lex_authority,
                                       engine_auth)):
                streams[name] = lex.tokenize(cps)
                per_view[name] += 1
            if not parity_streams_match(streams[PINNED_VIEW],
                                        streams[AUTHORITY_VIEW]):
                disagreements.append(
                    f"{loc}/{label} ({text[:16]!r}): views disagree "
                    f"pinned={len(streams[PINNED_VIEW])} "
                    f"authority={len(streams[AUTHORITY_VIEW])}")
            if not parity_streams_match(streams[AUTHORITY_VIEW], want):
                disagreements.append(
                    f"{loc}/{label} ({text[:16]!r}): producer "
                    f"{len(streams[AUTHORITY_VIEW])} token(s) "
                    f"{[t.encode('unicode_escape').decode()[:24] for t in streams[AUTHORITY_VIEW][:3]]}"
                    f" != shipped {len(want)} "
                    f"{[t.encode('unicode_escape').decode()[:24] for t in want[:3]]}")
            has_base = lex_authority.has_base(cps)
            if has_base and not want:
                disagreements.append(
                    f"{loc}/{label}: base-bearing unit produces no token in the "
                    "shipped engine")
            if not has_base:
                excluded_total += 1
                excluded_labels[label.split("-")[0]] += 1
                classes = unit_classes(lex_authority.classifier, cps)
                # The exclusion is legal only when no code point carries a base
                # in either view, and only for units that are not class-level.
                if "base" in classes:
                    disagreements.append(
                        f"{loc}/{label}: excluded although a base code point is "
                        f"present ({sorted(classes)})")
                if label in ("main-class", "combined-class"):
                    disagreements.append(
                        f"{loc}/{label}: a class-level unit is never excludable")
                for cls in classes:
                    excluded_classes[cls] += 1
                if lex_pinned.has_base(cps):
                    disagreements.append(
                        f"{loc}/{label}: excluded in the authority view but "
                        "base-bearing in the pinned view")
                if want:
                    disagreements.append(
                        f"{loc}/{label}: marked excluded yet the shipped engine "
                        f"returns {len(want)} token(s)")
    # Supplementary probes: same rule, fixed units, never registered. The
    # exemplar universe contains no singleton canonical decomposition, so
    # without these the differential would not exercise the shape the shipped
    # tokenizer actually hits on ordinary input.
    probe_mismatch = 0
    for label, cps in PARITY_PROBE_UNITS:
        text = "".join(chr(c) for c in cps)
        try:
            want = list(shipped._tokenize(text))
        except Exception as exc:  # noqa: BLE001
            disagreements.append(f"probe/{label}: engine raised "
                                 f"{type(exc).__name__}: {exc}")
            continue
        got_pinned = lex_pinned.tokenize(list(cps))
        got_auth = lex_authority.tokenize(list(cps))
        if got_pinned != got_auth:
            disagreements.append(
                f"probe/{label}: views disagree "
                f"pinned={len(got_pinned)} authority={len(got_auth)}")
        if not parity_streams_match(got_auth, want):
            probe_mismatch += 1
            disagreements.append(
                f"probe/{label} ({text[:12]!r}): producer "
                f"{[t.encode('unicode_escape').decode()[:20] for t in got_auth[:3]]}"
                f" != shipped "
                f"{[t.encode('unicode_escape').decode()[:20] for t in want[:3]]}")
        if lex_authority.has_base(cps) and not want:
            disagreements.append(f"probe/{label}: base-bearing probe is empty")
        total += 1
        if not lex_authority.has_base(cps) and want:
            disagreements.append(
                f"probe/{label}: excluded probe still returns "
                f"{len(want)} token(s)")

    if disagreements:
        raise Fail(
            "producer<->engine parity differential failed for "
            f"{len(disagreements)} of {total} universal exemplar units: "
            + " | ".join(disagreements[:6]))
    return {
        "engine": "core/crow_text.py::_tokenize (U4a grapheme-cluster edition)",
        "engine_sha256": sha256_file(ENGINE_PY),
        "twin_sha256": sha256_file(ENGINE_TWIN),
        "units_compared": total,
        "units_per_view": per_view,
        "probe_units": len(PARITY_PROBE_UNITS),
        "probe_reason": ("the CLDR 49 exemplar universe contains no singleton "
                         "canonical decomposition, so these fixed probes carry "
                         "the differential over the shapes the shipped "
                         "tokenizer meets on ordinary input; they are never "
                         "registered and never change a verdict"),
        "lexical_units_excluded": excluded_total,
        "excluded_unit_kinds": dict(sorted(excluded_labels.items())),
        "excluded_unit_classes": dict(sorted(excluded_classes.items())),
        "never_excludable": ["main-class", "combined-class",
                             "letter-<index>: every base code point, alone"],
        "token_streams_identical": True,
        "rule": ("producer replay equals the shipped tokenizer token for token "
                 "on every universal exemplar unit, both views agree, every "
                 "base-bearing unit is nonempty in the shipped engine, and an "
                 "excluded unit is excluded only when no view sees a base "
                 "(R7-02)"),
    }


def self_check_authority(auth, lex_pinned, lex_authority, lex_retained):
    """Prove the authority really is UCD 18-native where R4-10 matters.

    Two independent assertions, so a token ref cannot be earned by a bookkeeping
    change alone:

      * the authority's word-class table must agree with the separately parsed
        pinned UCD inputs over the whole consulted domain - so the classifier is
        not simply a re-reading of the same file;
      * the Sunuwar block must be word-forming in the authority while every one
        of those code points is still a separator in the retained Unicode 14.0.0
        arrays - so the earned evidence reflects a real behaviour change and the
        drift register stays meaningful rather than vacuous.
    """
    domain = sorted(set(lex_pinned.classifier.categories)
                    | set(DRIFT_PROBE_RANGE))
    disagree = []
    for cp in domain:
        pinned = lex_pinned.classifier
        authority = lex_authority.classifier
        if authority.is_unassigned(cp) != pinned.is_unassigned(cp):
            disagree.append(("assigned", cp))
        elif authority.is_mark(cp) != pinned.is_mark(cp):
            disagree.append(("mark", cp))
        elif (authority.is_letter_or_digit(cp)
              != pinned.is_letter_or_digit(cp)):
            disagree.append(("word-forming", cp))
    if disagree:
        raise Fail(f"authority word-class disagrees with the pinned UCD "
                   f"{UCD_VERSION} inputs for {len(disagree)} code points, "
                   f"first {disagree[0][0]} at U+{disagree[0][1]:04X}")
    probe = list(DRIFT_PROBE_RANGE)
    not_forming = [cp for cp in probe
                   if not lex_authority.classifier.is_letter_or_digit(cp)]
    if not_forming:
        raise Fail("the authority does not treat the R4-10 Sunuwar letters as "
                   "word-forming: "
                   + ", ".join(f"U+{c:04X}" for c in not_forming[:6]))
    still_split = [cp for cp in probe
                   if lex_retained.classifier.splits_word(cp)
                   or lex_retained.classifier.is_space(cp)]
    if len(still_split) != len(probe):
        raise Fail("the retained Unicode 14.0.0 baseline unexpectedly already "
                   f"assigns {len(probe) - len(still_split)} of the Sunuwar "
                   "block; the drift register would be vacuous")
    return (f"authority_self_check: word-class agrees with the separately "
            f"parsed pinned UCD {UCD_VERSION} inputs over {len(domain)} code "
            f"points, and all {len(probe)} Sunuwar letters U+11BC0-U+11BE0 are "
            f"word-forming in the shipped authority while remaining "
            f"separators in the retained Unicode {RETAINED_UNICODE_VERSION} "
            "arrays (R4-10 closes behaviourally, not by relabeling)")


# ---------------------------------------------------------------------------
# Crow lexical tokenizer, replayed from the shipped policy ranges
# ---------------------------------------------------------------------------
class UcdClassifier:
    """Answers the tokenizer's category questions from the pinned UCD table."""

    name = f"ucd-{UCD_VERSION}"

    def __init__(self, categories, whitespace):
        self.categories = categories
        self.whitespace = whitespace

    def is_space(self, cp):
        return cp in self.whitespace

    def splits_word(self, cp):
        return self.categories.get(cp, "Cn")[0] in "PSZC"

    def is_mark(self, cp):
        return self.categories.get(cp, "Cn")[0] == "M"

    def is_unassigned(self, cp):
        return self.categories.get(cp, "Cn") == "Cn"

    def is_letter_or_digit(self, cp):
        return self.categories.get(cp, "Cn")[0] in "LN"

    def is_format_linked(self, cp):
        # The linked-Cf policy is Crow policy rather than Unicode data, so the
        # pinned view answers it from the same two code points the authority
        # pins (U+200C/U+200D) instead of from a category column.
        return cp in FORMAT_LINKED_CODE_POINTS


# Word class names in the generated authority header. Unassigned is the
# header's own explicit class, and splits_word() folds it into the separator
# side exactly as crow_unicode_data.hpp does.
WORD_CLASS_SPACE = "Space"
WORD_CLASS_MARK = "Mark"
WORD_CLASS_FORMAT_LINKED = "FormatLinked"
WORD_CLASS_SPLITTERS = ("Separator", "Unassigned")
WORD_CLASS_WORDS = ("Letter", "Number")

AUTHORITY_TABLE_NAMES = (
    "kWordClassRanges", "kCombiningMarkRanges", "kFormatLinkedRanges",
    "kWhitespaceRanges", "kArabicPolicyRemovedRanges", "kIndicScriptRanges",
    "kSpacelessScriptRanges", "kNonZeroCombiningClasses",
    "kCanonicalDecompositions", "kPrimaryComposites", "kCompositionExclusions",
    "kTurkishLowerings", "kTurkishFoldPairs")
# Retained policy arrays and the authority arrays that must mirror them.
POLICY_PAIR_TABLES = (("kSpacelessBlocks", "kSpacelessScriptRanges"),
                      ("kArabicRemovedMarks", "kArabicPolicyRemovedRanges"),
                      ("kWhitespaceRanges", "kWhitespaceRanges"))
# A truncated parse is a failure, never a smaller coverage claim.
AUTHORITY_RUN_FLOOR = 1000
AUTHORITY_CCC_FLOOR = 500
AUTHORITY_DECOMP_FLOOR = 2000
AUTHORITY_COMPOSITE_FLOOR = 900
AUTHORITY_EXCLUSION_FLOOR = 50
# The R4-10 block whose letters Unicode 14.0.0 never assigned.
DRIFT_PROBE_RANGE = range(0x11BC0, 0x11BE1)


class AuthorityClassifier:
    """The generated UCD 18.0.0 authority that crow_text actually consults.

    Every predicate mirrors a constexpr helper in
    src/text/crow_unicode_data.hpp: splits_word() is
    `word_class == Separator || word_class == Unassigned`, is_mark() the Mark
    class, is_space() the Space class. FormatLinked (U+200C/U+200D, the U4a
    cluster policy) neither splits a word nor is a mark, exactly as the binary
    behaves, so the class is modelled rather than folded away.
    """

    name = f"{AUTHORITY_VIEW}-{UCD_VERSION}"

    def __init__(self, word_class_ranges):
        # Sorted, disjoint runs indexed by first code point. The header covers
        # the whole code space, so a binary search answers every question
        # without materialising 1.1M entries.
        merged = merge_runs(word_class_ranges)
        self.firsts = [first for first, _last, _name in merged]
        self.runs = merged

    def class_of(self, cp):
        index = bisect_right(self.firsts, cp) - 1
        if index < 0:
            return "Unassigned"
        _first, last, name = self.runs[index]
        if cp > last:
            return "Unassigned"
        return name

    def is_space(self, cp):
        return self.class_of(cp) == WORD_CLASS_SPACE

    def splits_word(self, cp):
        return self.class_of(cp) in WORD_CLASS_SPLITTERS

    def is_mark(self, cp):
        return self.class_of(cp) == WORD_CLASS_MARK

    def is_unassigned(self, cp):
        return self.class_of(cp) == "Unassigned"

    def is_letter_or_digit(self, cp):
        return self.class_of(cp) in WORD_CLASS_WORDS

    def is_format_linked(self, cp):
        return self.class_of(cp) == WORD_CLASS_FORMAT_LINKED


class RetainedClassifier:
    """The retained Unicode 14.0.0 consequence ranges in crow_text.cpp.

    These arrays are no longer consulted by the tokenizer: U4a-data moved every
    word-formation, mark, whitespace, format-linked, Arabic-overlay,
    spaceless-block and NFC lookup to the generated UCD 18.0.0 authority. The
    generator still reads them because they are the policy reference the header
    was derived from and the version-drift baseline, and because case mapping
    legitimately still lives there. A code point they miss is recorded as drift
    and can no longer deny a token ref (R4-10).
    """

    name = f"{RETAINED_VIEW}-{RETAINED_UNICODE_VERSION}"

    def __init__(self, cpp_tables):
        self.separator = range_set(cpp_tables["kSeparatorRanges"])
        self.marks = range_set(cpp_tables["kMarkRanges"])
        self.whitespace = range_set(cpp_tables["kWhitespaceRanges"])

    def is_space(self, cp):
        return cp in self.whitespace

    def splits_word(self, cp):
        return cp in self.separator

    def is_mark(self, cp):
        return cp in self.marks

    def is_format_linked(self, cp):
        return cp in FORMAT_LINKED_CODE_POINTS

    def is_unassigned(self, cp):
        # The retained tables fold unassigned code points into the separator
        # set, so "not word-forming" is the honest question here.
        return cp in self.separator

    def is_letter_or_digit(self, cp):
        return cp not in self.separator and cp not in self.marks \
            and cp not in self.whitespace

    def is_format_linked(self, cp):
        return cp in FORMAT_LINKED_CODE_POINTS


class Lexicon:
    """crow::text::tokenize over one classifier.

    The Arabic mark removal, the Turkish U+0130 expansion and its fold, and the
    spaceless-script n-gram blocks are Crow policy, not Unicode data. Each view
    reads them from the source the binary actually consults: the authority view
    takes the generated rows, the pinned and retained views take the reference
    rows (identical, which check_policy_parity enforces). The simple-lowercase
    table is always the retained Unicode 14.0.0 one, because the minimized
    pinned UCD inputs carry no case column (named limitation C10).
    """

    def __init__(self, cpp_tables, classifier, policy=None, engine=None):
        # `policy` overrides the spaceless/Arabic overlay rows. The shipped view
        # passes the authority's rows because that is what the binary consults;
        # the pinned and retained views keep the reference rows. Case mapping is
        # always the retained Unicode 14.0.0 table: the minimized pinned UCD
        # inputs carry no case column, so crow_text.cpp still answers lowercase
        # from kLowerRanges/kLowerMulti by the named limitation C10, and the
        # generator must not invent a newer mapping it cannot source.
        self.classifier = classifier
        source = policy or cpp_tables
        spaceless_key = "kSpacelessScriptRanges" if policy else "kSpacelessBlocks"
        arabic_key = ("kArabicPolicyRemovedRanges" if policy
                      else "kArabicRemovedMarks")
        self.policy_source = ("authority" if policy else "retained")
        self.spaceless = range_set(source[spaceless_key])
        self.removed_marks = range_set(source[arabic_key])
        self.lower_ranges = sorted((first, last, delta)
                                   for first, last, delta in cpp_tables["kLowerRanges"])
        self.lower_firsts = [r[0] for r in self.lower_ranges]
        self.lower_multi = {cp: list(seq)[:count]
                            for cp, seq, count in cpp_tables["kLowerMulti"] if count}
        # The normalization engine of this view. The shipped tokenizer
        # normalizes before it segments (core/crow_text.py _normalize:
        # NFC -> lowercase -> Turkish fold -> Arabic removal), so a replay that
        # skips the NFC step is not the shipped rule (R7-02).
        self.engine = engine

    def lower(self, cp):
        multi = self.lower_multi.get(cp)
        if multi:
            return multi
        index = bisect_right(self.lower_firsts, cp) - 1
        if index >= 0:
            first, last, delta = self.lower_ranges[index]
            if cp <= last:
                return [cp + delta]
        return [cp]

    def has_base(self, cps):
        """True when a unit carries a base (letter or digit) code point.

        The binding plan clarification is narrow: standalone combining-mark-only
        and format-only exemplar units are encoding evidence, not independently
        searchable words, so they leave the `token:` evidence denominator. Every
        base-bearing unit must still produce a nonempty bounded token stream
        under the actual shipped tokenizer, so this predicate is the only thing
        a unit has to fail to be excluded, and it is checked against the same
        classifier that produced the tokens.
        """
        # Evaluated on the lexical stream, not the raw unit: the shipped
        # tokenizer normalizes first, and the Arabic policy deletes tatweel and
        # the short vowel marks before any segmentation happens. A unit whose
        # only base is a policy-deleted character (U+0640 alone) genuinely
        # carries nothing, so calling it base-bearing would demand a token from
        # input the binary erases.
        cl = self.classifier
        for cp in self.stream(cps):
            if cp < 0x80:
                if chr(cp).isalnum():
                    return True
                continue
            if cl.is_mark(cp) or cl.is_format_linked(cp):
                continue
            if cl.is_letter_or_digit(cp):
                return True
        return False

    def stream(self, cps):
        """The shipped lexical normalization, in the shipped order.

        core/crow_text.py::_normalize is NFC -> simple lowercase -> the
        U+0069+U+0307 fold -> the Arabic removal filter, and this method follows
        that order exactly. The NFC step is not decoration: without it a
        decomposed exemplar and its composed twin tokenize differently, which is
        part of the parity R7-02 guarantees.
        """
        if self.engine is None:
            raise Fail("a Lexicon without its normalization engine cannot "
                       "replay the shipped tokenizer")
        seq = self.engine.nfc(list(cps))
        lowered = []
        for cp in seq:
            lowered.extend(self.lower(cp))
        out = []
        i = 0
        n = len(lowered)
        while i < n:
            if lowered[i] == 0x69 and i + 1 < n and lowered[i + 1] == 0x0307:
                out.append(0x69)
                i += 2
                continue
            if lowered[i] in self.removed_marks:
                i += 1
                continue
            out.append(lowered[i])
            i += 1
        return out

    def tokenize(self, cps):
        """An exact port of the shipped U4a grapheme-cluster tokenizer.

        Mirrors `crow::text::_tokenize_cached` / `crow_text.cpp` clause for
        clause: a word run (letters, digits, marks and linked Cf) publishes one
        word plus, when a linked Cf split it, the Cf-terminated cluster
        sub-runs; a spaceless run publishes grapheme-cluster unigrams and
        adjacent-cluster bigrams; a combining mark never starts a cluster or a
        word, so an orphan mark carries nothing; ASCII whitespace keeps the
        cluster chain only while no run merged marks or links (the U4a golden
        rule); and every non-linked Cf, U+180E included, stays a separator
        (R4-C6).

        The previous replay predated U4a: it emitted a token per spaceless code
        point, which credited a mark-only Tibetan sequence with 3 tokens the
        shipped engine returns none for (R7-02). This method is now the
        authority view's engine replay, and
        `check_producer_engine_parity` compares it against the shipped engine
        itself over every universal exemplar unit.
        """
        cl = self.classifier
        tokens = []
        word, piece, pieces = [], [], []
        word_has_base = False
        had_cf = False
        unit, unit_link, prev_unit = [], False, []
        run_merged = False

        def text_of(seq):
            return "".join(chr(c) for c in seq)

        def emit_unit():
            nonlocal unit, unit_link, prev_unit, run_merged
            if unit:
                tokens.append(text_of(unit))
                if prev_unit:
                    tokens.append(text_of(prev_unit) + text_of(unit))
                if len(unit) > 1:
                    run_merged = True
                prev_unit = unit
            unit = []
            unit_link = False

        def flush_word():
            nonlocal word, piece, pieces, word_has_base, had_cf
            if word and word_has_base:
                tokens.append(text_of(word))
                if had_cf:
                    for done in pieces:
                        if done != word:
                            tokens.append(text_of(done))
                    if piece and piece != word:
                        tokens.append(text_of(piece))
            word, piece, pieces = [], [], []
            word_has_base = False
            had_cf = False

        for cp in self.stream(cps):
            if cp < 0x80:
                emit_unit()
                ch = chr(cp)
                if ch.isalnum():
                    word.append(cp)
                    piece.append(cp)
                    word_has_base = True
                    prev_unit = []
                    continue
                if ch.isspace():
                    emit_unit()
                    flush_word()
                    if run_merged:
                        prev_unit = []
                        run_merged = False
                    continue
                flush_word()
                prev_unit = []
                continue
            if cl.is_space(cp):
                emit_unit()
                flush_word()
                if run_merged:
                    prev_unit = []
                    run_merged = False
                continue
            if cl.is_format_linked(cp):
                if unit:
                    unit = unit + [cp]
                    unit_link = True
                    continue
                word.append(cp)
                piece.append(cp)
                if word_has_base:
                    pieces.append(piece)
                    piece = []
                    had_cf = True
                prev_unit = []
                continue
            if cp in self.spaceless:
                flush_word()
                if cl.is_mark(cp):
                    if unit:
                        unit = unit + [cp]
                    continue
                if unit_link:
                    unit = unit + [cp]
                    unit_link = False
                    continue
                emit_unit()
                unit = [cp]
                continue
            emit_unit()
            if cl.splits_word(cp):
                flush_word()
                prev_unit = []
                run_merged = False
                continue
            if cl.is_mark(cp):
                if word:
                    word.append(cp)
                    piece.append(cp)
                    prev_unit = []
                continue
            word.append(cp)
            piece.append(cp)
            word_has_base = True
            prev_unit = []
        emit_unit()
        flush_word()
        return tokens


# ---------------------------------------------------------------------------
# Inheritance
# ---------------------------------------------------------------------------
def resolve_chains(rows, parents):
    for child, parent in parents.items():
        if child not in rows:
            raise Fail(f"parentLocale names an unknown locale: {child}")
        if parent != "root" and parent not in rows:
            raise Fail(f"parentLocale target is not a CLDR locale: {parent}")
        if parent == child:
            raise Fail(f"parentLocale is self-referential: {child}")

    def chain(loc):
        # LDML inheritance: an explicit parentLocale row wins, otherwise drop
        # the territory, then the script, then land on root. An intermediate
        # step can name an identifier CLDR ships no file for (bal-Latn-PK
        # passes through bal-Latn and bal); such a step contributes nothing, so
        # it is skipped rather than treated as a locale with evidence.
        seen = []
        cur = loc
        while cur and cur not in seen:
            if cur in rows or cur == "root":
                seen.append(cur)
            if cur == "root":
                break
            if cur in parents:
                cur = parents[cur]
                continue
            parts = cur.split("-")
            if len(parts) >= 3:
                cur = "-".join(parts[:2])
            elif len(parts) == 2:
                cur = parts[0]
            else:
                cur = "root"
        if seen[-1] != "root":
            seen.append("root")
        return seen

    return {loc: chain(loc) for loc in rows}


def canonical_scripts(cps, scripts_by_cp):
    """ISO 15924 routing metadata for one exemplar set, capped like the U1 API.

    Generic ranges (Common/Inherited/Symbol/Math/Emoji) are dropped: they carry
    no routing information and LOCALE_SSCRIPTS never reports them.
    """
    seen = []
    for cp in cps:
        name = scripts_by_cp.get(cp)
        if name is None or name in ("Zyyy", "Zzzz", "Zinh", "Zsym", "Zsye",
                                    "Qaai"):
            continue
        if name not in seen:
            seen.append(name)
    kept = [n for n in seen if re.fullmatch(r"[A-Z][a-z]{3}", n)
            and not n.startswith("Z")][:CAP_SCRIPTS]
    while kept and sum(len(n) for n in kept) + len(kept) - 1 > CAP_SCRIPT_BYTES:
        kept.pop()
    return kept


# ---------------------------------------------------------------------------
# Registry
# ---------------------------------------------------------------------------
def judge_set(main, aux, main_sequences, aux_sequences,
              engine_ucd, engine_shipped, lex_ucd, lex_shipped,
              engine_retained=None, lex_retained=None):
    """One verdict per resolved exemplar set.

    Returns (encodable, tokenizable, unstable_ucd, unstable_shipped,
    unassigned_ucd, unassigned_shipped, max_token_stream, detail).

    encodable (L1). Every main+auxiliary code point survives strict UTF-8
    encode/decode and a per-code-point NFC round-trip byte-exactly, under both
    the pinned UCD inputs and the shipped authority (the generated UCD 18.0.0
    header crow_text actually consults). A string that cannot be encoded at all
    is data corruption and aborts the run; a code point that is not NFC-stable is
    real coverage information and goes to the drift register.

    tokenizable (L2). The contract asks that "each nonempty exemplar produces a
    nonempty bounded token stream with no invalid UTF-8", under BOTH decisive
    views: the pinned minimized UCD tables, and the generated UCD 18.0.0
    authority the binary reads. The retained Unicode 14.0.0 arrays are evaluated
    as a third, informational view: they no longer answer any tokenizer
    question, so a code point they did not assign is recorded as version drift
    and cannot deny evidence (R4-10). The units that question is meaningful
    for are:

      * the main character class and the main+auxiliary union,
      * every LDML `{...}` sequence exemplar (Adygei {гъ}, Dogri {क्ष}),
      * every exemplar code point the pinned UCD classifies as a letter or a
        digit, tested on its own.

    A bare combining mark, format control or punctuation character is *not* a
    per-character unit: crow::text gives a mark with no starter no token by
    documented design, and the Arabic policy removes tatweel and the short vowel
    marks before tokenizing, so demanding a lone token from them would deny
    tokenizable to Arabic, Belarusian and every other marked orthography while
    proving nothing. Those characters are still exercised by the class-level and
    sequence-level units, which is where their contribution actually shows up.

    A letter the shipped authority does not treat as word-forming fails the
    per-letter unit and costs the locale its token ref, because that is the
    binary in front of us. A letter that only the *retained* Unicode 14.0.0
    arrays miss (Sunuwar U+11BC0..U+11BE0, the R4-10 case) is recorded in
    `retained14_letters_not_word_forming` without denying evidence: U4a-data
    moved those lookups to the authority, and the authority assigns them.
    """
    combined = sorted(set(main) | set(aux))
    blob = "".join(chr(c) for c in combined)
    try:
        encoded = blob.encode("utf-8", "strict")
    except UnicodeEncodeError as exc:
        raise Fail("an exemplar code point cannot be encoded as UTF-8: "
                   f"{exc}") from exc
    if encoded.decode("utf-8", "strict") != blob:
        raise Fail("the exemplar set did not survive the UTF-8 round-trip")
    unstable_ucd = [cp for cp in combined if not engine_ucd.is_nfc([cp])]
    unstable_ship = [cp for cp in combined if not engine_shipped.is_nfc([cp])]
    # Informational: the retained Unicode 14.0.0 reference. Recorded, never
    # decisive.
    unstable_retained = ([cp for cp in combined
                          if not engine_retained.is_nfc([cp])]
                         if engine_retained is not None else [])
    unassigned_ucd = [cp for cp in combined
                      if lex_ucd.classifier.categories.get(cp, "Cn") == "Cn"]
    letter_cp = lambda cp: lex_ucd.classifier.is_letter_or_digit(cp)  # noqa: E731
    # Crow's own lexical policy deletes some characters before tokenizing
    # (Arabic tatweel U+0640 is a letter that the mark policy drops), so a lone
    # token from those is impossible by design and demanding one would deny
    # tokenizable to every Arabic-script locale. The policy stays visible in the
    # overlay; the deletion is not treated as a coverage failure.
    policy_removed = lex_ucd.removed_marks
    letters = [cp for cp in combined if letter_cp(cp) and cp not in policy_removed]
    # The authority is the shipped behaviour: a letter it does not form words
    # with denies the token ref.
    unassigned_ship = [cp for cp in letters
                       if lex_shipped.classifier.splits_word(cp)
                       or lex_shipped.classifier.is_space(cp)]
    # The retained Unicode 14.0.0 baseline: drift, recorded, not decisive.
    retained_gap = ([cp for cp in letters
                     if lex_retained.classifier.splits_word(cp)
                     or lex_retained.classifier.is_space(cp)]
                    if lex_retained is not None else [])
    # R4-10: encodable is decided by the pinned inputs and the shipped UCD 18
    # authority. A code point that only the retained Unicode 14.0.0 reference
    # normalizes differently is version drift, recorded below, not a refusal.
    encodable = not unstable_ucd and not unstable_ship
    detail = {}
    size = 0
    views = {}
    candidates = [("main-class", list(main)),
                  ("combined-class", list(combined))]
    for index, seq in enumerate(list(main_sequences) + list(aux_sequences)):
        if len(seq) > 1:
            candidates.append((f"sequence-{index:02d}", list(seq)))
    for index, cp in enumerate(letters):
        candidates.append((f"letter-{index:05d}", [cp]))
    # Denominator split: base-bearing units must tokenize, mark-only/format-only
    # units are recorded as excluded rather than demanded.
    units = []
    excluded_units = []
    for label, cps in candidates:
        if not cps:
            continue
        if lex_shipped.has_base(cps):
            units.append((label, cps))
            continue
        classes = {("mark" if lex_shipped.classifier.is_mark(c) else
                    "format" if lex_shipped.classifier.is_format_linked(c) else
                    "separator" if lex_shipped.classifier.splits_word(c) or
                    lex_shipped.classifier.is_space(c) else "other")
                   for c in cps}
        excluded_units.append({
            "unit": label,
            "codes": [f"U+{c:04X}" for c in cps],
            "classes": sorted(classes),
            "reason": "mark-only/format-only: encoding evidence, not an "
                      "independently searchable word (plan v3 R7-02 rule)",
        })
    views_decisive = ((PINNED_VIEW, lex_ucd), (AUTHORITY_VIEW, lex_shipped))
    if lex_retained is not None:
        views_decisive = views_decisive + ((RETAINED_VIEW, lex_retained),)
    for name, lexicon in views_decisive:
        streams = {}
        for label, cps in units:
            if not cps:
                continue
            stream = lexicon.tokenize(cps)
            for token in stream:
                if (token.encode("utf-8", "strict")
                        .decode("utf-8", "strict") != token):
                    raise Fail("a generated token is not valid UTF-8")
            streams[label] = len(stream)
            size = max(size, len(stream))
            if len(stream) > CAP_TOKEN_STREAM:
                raise Fail(f"{name} token stream {len(stream)} exceeds the "
                           f"bounded cap {CAP_TOKEN_STREAM}")
        views[name] = streams
        detail[name] = streams
    detail["excluded_units"] = excluded_units
    detail["unit_count"] = len(units)
    ok = {name: all(count > 0 for count in streams.values())
          for name, streams in views.items()}
    decisive = [name for name, _lex in ((PINNED_VIEW, lex_ucd),
                                        (AUTHORITY_VIEW, lex_shipped))]
    tokenizable = (all(ok[name] for name in decisive)
                   and not unassigned_ucd and not unassigned_ship)
    detail["views_passing"] = sorted(name for name, passed in ok.items()
                                     if passed)
    detail["views_failing"] = sorted(name for name, passed in ok.items()
                                     if not passed)
    # A retained-baseline-only failure is drift, not a refusal: exclude it from
    # the disagreement registers the evidence rules consult.
    detail["decisive_failing"] = sorted(name for name in decisive
                                        if not ok[name])
    detail["retained_gap"] = retained_gap
    detail["retained_not_nfc"] = unstable_retained
    return (encodable, tokenizable, unstable_ucd, unstable_ship, unassigned_ucd,
            unassigned_ship, size, detail)


def empty_unit_names(detail):
    """Which exemplar units produced no token in which view (for the report)."""
    return {view: {label: count for label, count in streams.items()
                   if count == 0}
            for view, streams in detail.items() if isinstance(streams, dict)}


def build_registry(rows, parents, engine_ucd, engine_shipped, lex_ucd,
                   lex_shipped, scripts_by_cp, model_languages, provenance, notes,
                   cpp_tables, engine_retained=None, lex_retained=None):
    if "root" not in rows:
        raise Fail("the CLDR universe has no root locale")
    chains = resolve_chains(rows, parents)

    sets = {}
    set_records = []
    # The verdict cache is keyed on the full input tuple judge_set consumes
    # (see verdict_key below), so identical resolved sets share one expensive
    # evaluation while any difference in partition or sequences re-evaluates.
    judgements = {}
    locales = []
    drift = {"exemplar_not_nfc": {}, "exemplar_unassigned_ucd18": {},
             "exemplar_letter_unassigned_shipped": {},
             "retained14_letters_not_word_forming": {},
             "retained14_not_nfc": {},
             "token_letter_not_word_forming": {}, "token_view_disagree": {},
             "no_word_forming_exemplars": {}}
    max_stream = 0
    exemplar_cps = set()

    for loc in sorted(rows):
        tag = validate_tag(loc)
        if tag is None:
            raise Fail(f"CLDR locale id is not a valid BCP-47 subset tag: {loc!r}")
        if tag != loc:
            raise Fail(f"CLDR locale id is not canonical lowercase: {loc!r}")
        chain = chains[loc]
        main_src = next((c for c in chain
                         if rows[c].get("main") or rows[c].get("main_sequences")),
                        None)
        main = sorted(set(rows[main_src]["main"])) if main_src else []
        main_sequences = (rows[main_src].get("main_sequences") or []
                          if main_src else [])
        aux = []
        aux_sequences = []
        for c in chain:
            aux.extend(rows.get(c, {}).get("auxiliary") or [])
            aux_sequences.extend(rows.get(c, {}).get("auxiliary_sequences") or [])
        combined = sorted(set(main) | set(aux))
        exemplar_cps.update(combined)

        set_id = None
        if combined:
            key = tuple(combined)
            if key not in sets:
                sets[key] = len(set_records)
                set_records.append({
                    "runs": encode_runs(combined),
                    "code_points": len(combined),
                    "scripts": canonical_scripts(combined, scripts_by_cp),
                })
            set_id = sets[key]

        if set_id is None:
            encodable = False
            tokenizable = False
        else:
            # The cache key must cover every input judge_set consumes. Keying it
            # on the shared set id alone would let a locale whose main/aux
            # partition or brace sequences differ from the first locale that
            # created the id reuse that verdict, so the identity is the full
            # tuple (R4-09). Two locales that resolve to the same set id and the
            # same partition/sequences still share one expensive evaluation.
            verdict_key = (tuple(combined), tuple(main),
                           tuple(main_sequences), tuple(aux_sequences))
            if verdict_key not in judgements:
                judgements[verdict_key] = judge_set(
                    main, [c for c in combined if c not in set(main)],
                    main_sequences, aux_sequences,
                    engine_ucd, engine_shipped, lex_ucd, lex_shipped,
                    engine_retained, lex_retained)
            encodable, tokenizable, unstable_ucd, unstable_ship, unassigned, \
                unassigned_ship, size, detail = judgements[verdict_key]
            max_stream = max(max_stream, size)
            if unstable_ucd or unstable_ship:
                # Decisive: the pinned inputs or the shipped authority do not
                # round-trip, so the locale gets no evidence at all.
                drift["exemplar_not_nfc"][tag] = {
                    PINNED_VIEW: [f"U+{c:04X}" for c in unstable_ucd[:6]],
                    AUTHORITY_VIEW: [f"U+{c:04X}" for c in unstable_ship[:6]],
                }
            elif detail["retained_not_nfc"]:
                # Informational: only the retained Unicode 14.0.0 reference
                # differs. Evidence stands; the difference is recorded.
                drift["retained14_not_nfc"][tag] = {
                    "retained": RETAINED_VIEW,
                    "first": [f"U+{c:04X}" for c in
                              detail["retained_not_nfc"][:6]],
                }
            if unassigned:
                drift["exemplar_unassigned_ucd18"][tag] = [
                    f"U+{c:04X}" for c in unassigned[:6]]
            if unassigned_ship:
                drift["exemplar_letter_unassigned_shipped"][tag] = {
                    "count": len(unassigned_ship),
                    "authority": AUTHORITY_VIEW,
                    "first": [f"U+{c:04X}" for c in unassigned_ship[:6]],
                }
            retained_gap = detail["retained_gap"]
            if retained_gap:
                # R4-10: the retained Unicode 14.0.0 arrays would still split
                # these letters, but the binary no longer consults them. The
                # entry documents the version drift and never caps the rung.
                drift["retained14_letters_not_word_forming"][tag] = {
                    "count": len(retained_gap),
                    "retained": RETAINED_VIEW,
                    "first": [f"U+{c:04X}" for c in retained_gap[:6]],
                }
            if encodable:
                entry = {"empty_units": empty_unit_names(detail),
                         "letters_not_forming_in_authority":
                             len(unassigned_ship),
                         "letters_not_forming_in_retained14":
                             len(retained_gap),
                         "letters_unknown_to_pinned_ucd": len(unassigned)}
                if unassigned or unassigned_ship:
                    drift["token_letter_not_word_forming"][tag] = entry
                elif detail["decisive_failing"]:
                    # A decisive view that produced no token for a unit is
                    # recorded whatever the aggregate decided, so the
                    # contradiction check below can catch an over-permissive
                    # aggregate.
                    if len(detail["decisive_failing"]) == 1:
                        drift["token_view_disagree"][tag] = entry
                    else:
                        drift["no_word_forming_exemplars"][tag] = entry

        evidence = []
        if main and encodable:
            evidence.append(f"exemplar:{EXEMPLAR_SOURCE}-{set_id:04d}")
            if tokenizable:
                evidence.append(TOKEN_EVIDENCE)
                if tag.split("-")[0] in model_languages:
                    evidence.append(MODEL_REF)

        if MODEL_REF in evidence:
            rung = "model-declared"
        elif TOKEN_EVIDENCE in evidence:
            rung = "tokenizable"
        elif evidence:
            rung = "encodable"
        else:
            rung = "enumerated"

        locales.append({
            "tag": tag,
            "scripts": (set_records[set_id]["scripts"] if set_id is not None else []),
            "evidence_set": set_id,
            "main_count": len(main),
            "main_sequence_count": len(main_sequences),
            "aux_count": len(combined) - len(main),
            "inherited_from": (main_src if main_src and main_src != loc else None),
            "source": "generated-cldr",
            "rung": rung,
            "evidence": evidence,
        })

    # A model declaration can name a language CLDR ships no locale file for
    # (co, hmn, ht, ilo, la, min, ny, pap, sm, ss in CLDR 49). Those languages
    # get no row here, so the gap is recorded explicitly instead of being
    # invisible in the rung counts.
    covered_languages = {rec["tag"].split("-")[0] for rec in locales}
    declared_with_ref = {rec["tag"].split("-")[0] for rec in locales
                         if MODEL_REF in rec["evidence"]}
    uncovered = sorted(language for language in model_languages
                       if language not in covered_languages)
    # Declared languages that DO have a CLDR locale but stopped below L3 (their
    # exemplar set earned no token ref): a real gap, not a rounding error.
    declared_below_l3 = sorted(language for language in model_languages
                               if language in covered_languages
                               and language not in declared_with_ref)
    by_rung = {name: 0 for name in RUNGS}
    for rec in locales:
        by_rung[rec["rung"]] += 1
    if by_rung["evaluated"] or by_rung["gate-passing"]:
        raise Fail("base data must never claim evaluated or gate-passing")

    non_nfc_cps = {cp for entry in drift["exemplar_not_nfc"].values()
                   for side in (PINNED_VIEW, AUTHORITY_VIEW)
                   for cp in [int(v.split("+")[1], 16) for v in entry[side]]}
    caps = {
        "tag_bytes": CAP_TAG_BYTES,
        "script_bytes": CAP_SCRIPT_BYTES,
        "scripts": CAP_SCRIPTS,
        "entries": CAP_ENTRIES,
        "output_bytes": CAP_OUTPUT_BYTES,
        "ref_chars": CAP_REF_CHARS,
        "token_stream": CAP_TOKEN_STREAM,
        "observed_locale_count": len(locales),
        "observed_max_tag_bytes": max(len(r["tag"].encode("utf-8"))
                                      for r in locales),
        "observed_max_scripts": max(len(r["scripts"]) for r in locales),
        "observed_max_script_bytes": max(
            (len(" ".join(r["scripts"]).encode("utf-8")) for r in locales), default=0),
        "observed_max_set_code_points": max(
            (s["code_points"] for s in set_records), default=0),
        "observed_max_token_stream": max_stream,
        "observed_distinct_exemplar_code_points": len(exemplar_cps),
        # Two different resolved sets sharing a set id never share a verdict
        # (R4-09): the counts differ on CLDR 49 because brace-sequence
        # membership varies across locales that flatten to the same characters.
        "observed_distinct_set_ids": len(set_records),
        "observed_distinct_verdict_keys": len(judgements),
        # R7-02 denominator accounting: how many exemplar units were excluded as
        # mark-only/format-only, against how many base-bearing units had to
        # produce a token.
        "observed_lexical_units": sum(
            len(j[7]["excluded_units"]) + j[7]["unit_count"]
            for j in judgements.values()),
        "observed_excluded_units": sum(
            len(j[7]["excluded_units"]) for j in judgements.values()),
        "observed_non_nfc_exemplar_code_points": len(non_nfc_cps),
    }

    return {
        "schema": SCHEMA_JSON,
        "generator": "scripts/gen_language_coverage.py",
        "contract": ("docs/261128_0002_session_universal-language-semantic/"
                     "IMPLEMENTATION_PLAN.md v3 (U2 generated coverage data)"),
        "ref_grammar": REF_GRAMMAR,
        "rung_order": list(RUNGS),
        "token_test": {
            "evidence_id": TOKEN_EVIDENCE,
            "rule": ("every base-bearing exemplar unit produces a nonempty "
                    "bounded token stream with no invalid UTF-8 under the "
                    "actual shipped tokenizer, in both decisive views; "
                    "standalone combining-mark-only and format-only units are "
                    "encoding evidence, not independently searchable words, and "
                    "are excluded from this denominator rather than demanded "
                    "(plan v3 R7-02 clarification)"),
            "tokenizer": ("the shipped U4a grapheme-cluster rule: a word run of "
                          "letters/digits/marks/linked Cf plus its "
                          "Cf-terminated cluster sub-runs, and "
                          "cluster unigrams+adjacent bigrams for spaceless "
                          "scripts; a combining mark never starts a cluster or "
                          "a word, so an orphan mark carries nothing"),
            "units": ["the resolved main character class",
                      "the resolved main+auxiliary class",
                      "every LDML brace sequence exemplar",
                      "every exemplar code point the pinned UCD assigns as a "
                      "letter or digit, alone"],
            "excluded_units": ("a unit with no base code point: standalone "
                              "combining-mark-only and format-only sequences "
                              "(for example the Tibetan mark pairs of bo) plus "
                              "any bare mark or format character. crow::text "
                              "gives a mark with no starter no token by "
                              "documented design and the Arabic policy removes "
                              "tatweel and the short vowel marks, so a "
                              "lone-token demand on them would deny tokenizable "
                              "to marked orthographies while proving nothing. "
                              "The exclusion is per unit, is named in "
                              "provenance.producer_engine_parity, and never "
                              "applies to a unit that carries a letter or digit"),
            "excluded_does_not_cover": ("letters, digits, punctuation and "
                                        "separator units, every multi-code "
                                        "point sequence that contains a base, "
                                        "and both class-level units: those all "
                                        "still have to produce tokens"),
            "views": [PINNED_VIEW, AUTHORITY_VIEW],
            "informational_views": [RETAINED_VIEW],
            "view_sources": {
                PINNED_VIEW: ("minimized pinned UCD "
                              f"{UCD_VERSION} inputs under coverage_inputs"),
                AUTHORITY_VIEW: ("generated UCD "
                                 f"{UCD_VERSION} authority actually consulted by "
                                 "src/text/crow_text.cpp"),
                RETAINED_VIEW: ("retained Unicode "
                                f"{RETAINED_UNICODE_VERSION} arrays in "
                                "src/text/crow_text.cpp, no longer consulted; "
                                "recorded as drift only (R4-10)"),
            },
            "policy_note": ("case mapping is the retained Unicode "
                            f"{RETAINED_UNICODE_VERSION} table in both views, "
                            "because the minimized pinned UCD inputs carry no "
                            "case column (named limitation C10)"),
        },

        "provenance": provenance,
        "caps": caps,
        "evidence_sets": set_records,
        "locales": locales,
        "policy_overlay": policy_overlay(lex_shipped, lex_ucd),
        "policy_source_rows": {
            name: len(cpp_tables[name]) for name in REQUIRED_CPP_TABLES},
        "policy_source_code_points": {
            name: sum(last - first + 1 for first, last in cpp_tables[name])
            for name in ("kSpacelessBlocks", "kArabicRemovedMarks",
                         "kSeparatorRanges", "kMarkRanges",
                         "kWhitespaceRanges")},
        "drift": drift,
        "uncovered_model_languages": uncovered,
        "model_languages_below_model_declared": declared_below_l3,
        "notes": notes,
        "summary": {
            "locales": len(locales),
            "evidence_sets": len(set_records),
            "with_main_exemplar": sum(1 for r in locales
                                  if r["main_count"] or r["main_sequence_count"]),
            "without_main_exemplar": sum(1 for r in locales
                                         if not r["main_count"]
                                         and not r["main_sequence_count"]),
            "main_exemplar_not_encodable": sum(
                1 for r in locales
                if (r["main_count"] or r["main_sequence_count"])
                and not r["evidence"]),
            "without_evidence": sum(1 for r in locales if not r["evidence"]),
            "inherited_main": sum(1 for r in locales if r["inherited_from"]),
            "locales_with_model_declaration": sum(
                1 for r in locales if MODEL_REF in r["evidence"]),
            "declared_model_languages": len(model_languages),
            "model_languages_without_cldr_locale": len(uncovered),
            "model_languages_below_model_declared": len(declared_below_l3),
            "drift_locales": len(drift_keys(drift)),
            "by_rung": by_rung,
        },
    }


def drift_keys(drift):
    """Every locale whose evidence was reduced by a recorded data difference."""
    keys = set()
    for entries in drift.values():
        keys.update(entries)
    return keys


def policy_overlay(lex_shipped, lex_ucd):
    """The explicitly pinned Crow policies, recorded beside the generated UCD
    data instead of merged into it: plan v3 requires that Arabic, Turkish and
    Indic handling survives as an intentional overlay rather than being
    silently replaced by generated tables."""
    def pairs(values):
        out = []
        for cp in sorted(values):
            if out and cp == out[-1][1] + 1:
                out[-1][1] = cp
            else:
                out.append([cp, cp])
        return [[f"U+{a:04X}", f"U+{b:04X}"] for a, b in out]

    arabic = lex_shipped.removed_marks
    not_marks = [f"U+{cp:04X}" for cp in sorted(arabic)
                 if not lex_ucd.classifier.categories.get(cp, "Cn")
                 .startswith("M")]
    return {
        "note": ("base data plus this overlay is the lexical policy. U4a "
                 "consumes both; the frozen 15-language corpus and its goldens "
                 "stay byte-identical, so nothing here may silently replace a "
                 "shipped range"),
        "arabic": {
            "source": "src/text/crow_text.cpp kArabicRemovedMarks",
            "removed_before_tokenize": pairs(arabic),
            "kept_significant": ["U+0651 shadda", "U+0653 maddah",
                                 "U+0654/U+0655 hamza", "U+0610-U+061A",
                                 "U+06D6-U+06ED", "U+0870-U+0887"],
            "not_marks_under_ucd18": not_marks,
            "rationale": ("tatweel and the short vowel marks carry no lexical "
                          "identity, so removing them keeps a vocalized and a "
                          "plain spelling of one word together; shadda, "
                          "maddah, hamza and the Quranic signs stay "
                          "distinguishing"),
        },
        "turkish": {
            "source": "src/text/crow_text.cpp kLowerMulti + lexical_code_points",
            "special_casing": {"U+0130": ["U+0069", "U+0307"]},
            "fold": "the lowered pair i + U+0307 collapses back to a plain i",
            "distinct": "U+0131 dotless i stays a separate letter",
            "sharp_s": "U+00DF never becomes ss; U+1E9E lowercases to U+00DF",
            "rationale": ("simple lowercase everywhere else, so Izmir == "
                          "izmir while ISLAM != Islam stays exact in the "
                          "matcher"),
        },
        "indic": {
            "source": "src/text/crow_text.cpp kMarkRanges + kSpacelessBlocks",
            "scripts": ["Devanagari", "Bengali", "Gurmukhi", "Gujarati", "Oriya",
                        "Tamil", "Telugu", "Kannada", "Malayalam", "Sinhala"],
            "policy": ("matras, anusvaras and viramas are M* and never start a "
                       "word, so they join the run they belong to; no Indic "
                       "script is in the spaceless block list, so Indic text "
                       "tokenizes as whole words rather than n-grams"),
            "reviewed_by": "U4a grapheme-cluster tokenizer",
        },
        "spaceless_scripts": {
            "source": "src/text/crow_text.cpp kSpacelessBlocks",
            "ranges": pairs(lex_shipped.spaceless),
            "policy": "character unigrams plus adjacent bigrams",
            "mongolian": ("U+180E is a Cf format character, not a mark, and "
                          "stays a separator (R4-C6)"),
        },
    }


# ---------------------------------------------------------------------------
# Engine self-tests: the pinned tables must reproduce the host normalizer on
# every code point the host has assigned in the relevant domains. Unicode
# normalization is version-stable by policy, so a mismatch is an extraction or
# engine bug, never a Unicode-version difference.
# ---------------------------------------------------------------------------
def self_test_engines(engine_ucd, engine_shipped, exemplar_cps, lex_ucd,
                      lex_shipped):
    # The host normalizer is the only offline oracle, and it can only judge
    # code points its own Unicode version assigned. Normalization is
    # version-stable for assigned characters by UAX#15 policy, so agreement on
    # that domain proves both engines implement NFC; a code point the host does
    # not know (added after 14.0.0) is not a test failure, it is drift, and the
    # drift register is where it belongs.
    host = unicodedata.unidata_version
    domain = set(exemplar_cps)
    domain.update(engine_ucd.decompositions)
    domain.update(engine_shipped.decompositions)
    domain.update(range(0x1100, 0x1200))
    domain.update(range(HANGUL_SBASE, HANGUL_SBASE + HANGUL_SCOUNT, 211))
    domain.update(cp for cp in range(0x110000) if cp % 997 == 0)

    # Primary oracle: the pinned UCD tables must be internally consistent, and
    # the check is UAX#15's own stability property, not naive recomposition.
    # Canonical decomposition followed by composition must yield the same normal
    # form as composing the character directly, for every decomposing code point.
    # (Asserting "the decomposition recomposes back to the character" would be
    # wrong: the 81 Composition_Exclusions, plus the Full_Composition_Exclusions
    # members such as U+0344, are by design never recomposed.) An extraction that
    # truncated a decomposition row or dropped an exclusion fails here.
    pinned_checked = 0
    pinned_mismatch = []
    for cp, seq in sorted(engine_ucd.decompositions.items()):
        if not seq:
            continue
        pinned_checked += 1
        if engine_ucd.nfc(seq) != engine_ucd.nfc([cp]):
            pinned_mismatch.append((cp, seq))
    if pinned_mismatch:
        raise Fail(f"pinned UCD {UCD_VERSION} decomposition/exclusion tables are "
                   f"not stable under NFC for {len(pinned_mismatch)} of "
                   f"{pinned_checked} decomposing code points, first "
                   f"U+{pinned_mismatch[0][0]:04X}")
    # NFC must be idempotent over a stride of the whole plane: normalizing an
    # already-normal result must not move it.
    idem_checked = 0
    idem_bad = []
    for cp in range(0, 0x110000, 7):
        if 0xD800 <= cp <= 0xDFFF:
            continue
        once = engine_ucd.nfc([cp])
        idem_checked += 1
        if engine_ucd.nfc(once) != once:
            idem_bad.append(cp)
    if idem_bad:
        raise Fail(f"NFC is not idempotent for {len(idem_bad)} of "
                   f"{idem_checked} sampled code points, first "
                   f"U+{idem_bad[0]:04X}")
    # The two pinned engines must agree wherever both claim data: a difference
    # here is an extraction bug, because normalization is version-stable for
    # assigned characters.
    overlap = sorted(set(engine_ucd.decompositions)
                     | set(engine_shipped.decompositions))
    engine_bad = [cp for cp in overlap
                  if engine_ucd.nfc([cp]) != engine_shipped.nfc([cp])]
    if engine_bad:
        raise Fail(f"the two pinned engines disagree on NFC for "
                   f"{len(engine_bad)} of {len(overlap)} decomposing code "
                   f"points, first U+{engine_bad[0]:04X}")

    # "Assigned" is decided by the pinned General_Category table, never by the
    # host's Unicode version, so the pass domain does not move when the machine
    # running the generator changes (R4-15).
    assigned = [cp for cp in sorted(domain)
                if 0 <= cp < 0x110000 and not (0xD800 <= cp <= 0xDFFF)
                and lex_ucd.classifier.categories.get(cp, "Cn") != "Cn"]
    checked = len(overlap)

    # Secondary cross-check, reported but never decisive: wherever host CPython
    # also assigns the code point, its normalization must agree with the pinned
    # tables. A disagreement is version drift over the overlap, and it names the
    # code points so the gap is auditable rather than hidden.
    host_overlap = 0
    host_disagree = []
    for cp in assigned:
        if unicodedata.category(chr(cp)) == "Cn":
            continue
        host_overlap += 1
        if unicodedata.normalize("NFC", chr(cp)) != "".join(
                chr(c) for c in engine_ucd.nfc([cp])):
            host_disagree.append(cp)
    # The pinned-oracle note is deterministic (it depends only on the pinned
    # tables), so it belongs in the artifact. The host cross-check numbers move
    # with the machine's CPython build, so they go to stdout only: no artifact
    # byte may depend on the host Unicode version.
    if host_disagree:
        print(f"note: CPython {host} disagrees with the pinned UCD "
              f"{UCD_VERSION} tables on {len(host_disagree)} of "
              f"{host_overlap} overlapping code points "
              f"({', '.join('U+%04X' % c for c in host_disagree[:6])}); the "
              "pinned tables are the authority")
    else:
        print(f"note: CPython {host} normalization agrees with the pinned UCD "
              f"tables on all {host_overlap} overlapping code points")
    notes = [
        f"pinned_ucd_oracle: assignment is decided by the pinned UCD "
        f"{UCD_VERSION} General_Category table ({len(assigned)} of {len(domain)} "
        f"candidates), never by the host build; NFC is stable for all "
        f"{pinned_checked} decomposing code points, idempotent across "
        f"{idem_checked} sampled, and the two engines agree on all {checked} of "
        "the shared decomposition domain",
    ]

    ordered = [cp for cp in sorted(exemplar_cps) if cp >= 0x80]
    disagree_class = [cp for cp in ordered
                      if (lex_ucd.classifier.splits_word(cp)
                          != lex_shipped.classifier.splits_word(cp)
                          or lex_ucd.classifier.is_mark(cp)
                          != lex_shipped.classifier.is_mark(cp)
                          or lex_ucd.classifier.is_space(cp)
                          != lex_shipped.classifier.is_space(cp))]
    notes.append(
        f"classifier_drift_{PINNED_VIEW}_vs_{AUTHORITY_VIEW}: "
        f"{len(disagree_class)} of {len(ordered)} non-ASCII exemplar code "
        "points are classified differently between the pinned UCD inputs and "
        "the shipped UCD 18 authority (word-splitting, mark or space); both "
        "decisive views must agree for a token ref to issue (ASCII never "
        "reaches a classifier: both views take the tokenizer's ASCII fast "
        "path; the retained Unicode "
        f"{RETAINED_UNICODE_VERSION} arrays are informational only)"
        + (f" (first: {', '.join('U+%04X' % c for c in disagree_class[:6])})"
           if disagree_class else ""))
    disagree_decomp = [cp for cp in ordered
                       if (cp in engine_ucd.decompositions)
                       != (cp in engine_shipped.decompositions)]
    notes.append(f"decomposition_domain_drift: {len(disagree_decomp)} exemplar "
                 "code points decompose under one engine but not the other"
                 + (f" (first: {', '.join('U+%04X' % c for c in disagree_decomp[:6])})"
                    if disagree_decomp else ""))
    unassigned = [cp for cp in ordered
                  if lex_ucd.classifier.categories.get(cp, "Cn") == "Cn"]
    notes.append(f"exemplar_unassigned_in_ucd18: {len(unassigned)} exemplar "
                 "code points the pinned UCD table does not assign "
                 + (f"({', '.join('U+%04X' % c for c in unassigned[:6])} ...)"
                    if unassigned else ""))
    return notes


# ---------------------------------------------------------------------------
# Emitters
# ---------------------------------------------------------------------------
def artifact_hashes_bytes(registry_sha, hpp, inc) -> bytes:
    """Pin every generated file that lives outside native_tests/fixtures.

    MANIFEST.sha256 can only reach files under the fixtures directory, so the
    generated artifacts get their own hash record inside it: a tampered or stale
    file is then detectable by the fixture manifest test alone, without running
    Python or the generator. The U4a-data authority artifacts are recorded here
    too (coder-report-u4a-data-mimov26pro.md section 15) because they also live
    outside the fixtures tree; their digests are re-read from disk, and the
    generator has already refused to run if they differ from the constants.
    """
    doc = {
        "schema": INPUT_SCHEMA,
        "generator": "scripts/gen_language_coverage.py",
        "registry_sha256": registry_sha,
        # Pin sets: "u2" are the coverage artifacts this generator writes,
        # "u4a-data" are the authority artifacts recorded by
        # coder-report-u4a-data-mimov26pro.md section 15 and verified on read.
        "pin_sets": {"u2": 2, "u4a-data": 2},
        "artifacts": [
            # LF is now the checkout form as well: .gitattributes pins
            # src/platform/crow_locale_data.hpp and src/platform/generated/**
            # with -text (R4-11), so the recorded digest is byte-exact in any
            # working tree and no CRLF normalization is accepted here or by
            # --verify.
            {"path": "src/platform/crow_locale_data.hpp",
             "sha256": sha256_bytes(hpp), "bytes": len(hpp),
             "line_endings": "LF, pinned by .gitattributes (-text)"},
            {"path": "src/platform/generated/crow_cldr_locales.inc",
             "sha256": sha256_bytes(inc), "bytes": len(inc),
             "line_endings": "LF, pinned by .gitattributes (-text)"},
            # U4a-data: the Unicode authority the coverage evidence is measured
            # against, plus its python twin and its validation TU.
            {"path": "src/text/crow_unicode_data.hpp",
             "sha256": sha256_file(AUTHORITY_HPP),
             "bytes": AUTHORITY_HPP.stat().st_size,
             "line_endings": "LF, written by scripts/gen_crow_unicode_data.py",
             "producer": "scripts/gen_crow_unicode_data.py"},
            {"path": "core/crow_unicode_data.py",
             "sha256": sha256_file(AUTHORITY_PY),
             "bytes": AUTHORITY_PY.stat().st_size,
             "line_endings": "LF, written by scripts/gen_crow_unicode_data.py",
             "producer": "scripts/gen_crow_unicode_data.py"},
        ],
    }
    return json_bytes(doc)


def json_bytes(obj) -> bytes:
    return (json.dumps(obj, ensure_ascii=True, indent=2) + "\n").encode("utf-8")


MASK_EXEMPLAR, MASK_ENCODABLE, MASK_TOKEN, MASK_MODEL = 1, 2, 4, 8


def locale_mask(rec) -> int:
    """The mask is derived from the emitted refs, never from the rung, so the
    two representations of the same evidence cannot drift apart silently."""
    mask = 0
    for ref in rec["evidence"]:
        if ref.startswith("exemplar:"):
            mask |= MASK_EXEMPLAR | MASK_ENCODABLE
        elif ref == TOKEN_EVIDENCE:
            mask |= MASK_TOKEN
        elif ref == MODEL_REF:
            mask |= MASK_MODEL
    return mask


def cumulative(mask) -> bool:
    """The ladder rule, in one place, mirrored by the generated C++ helper."""
    if (mask & MASK_MODEL) and not (mask & MASK_TOKEN):
        return False
    if (mask & MASK_TOKEN) and not (mask & MASK_ENCODABLE):
        return False
    if (mask & MASK_ENCODABLE) and not (mask & MASK_EXEMPLAR):
        return False
    return True


def hpp_bytes(registry, registry_sha) -> bytes:
    locales = registry["locales"]
    sets = registry["evidence_sets"]
    caps = registry["caps"]
    ucd_files = registry["provenance"]["ucd"]["files"]
    out = []
    add = out.append
    add("#pragma once")
    add("")
    add("// GENERATED by scripts/gen_language_coverage.py -- DO NOT EDIT.")
    add("//")
    add(f"// Pinned language-coverage base data (plan v3 U2): the CLDR "
        f"{CLDR_VERSION}")
    add(f"// exemplar sets and UCD {UCD_VERSION} metadata behind the admin-only")
    add("// `coverage` action. Regenerate with")
    add("//")
    add("//     python scripts/gen_language_coverage.py")
    add("//")
    add("// and prove the tree with the same command plus --verify. The")
    add("// generator reads only checked-in files under")
    add("// native_tests/fixtures/universal/coverage_inputs, so a clean")
    add("// checkout reproduces these bytes with no network access.")
    add(f"// schema {SCHEMA_HPP} over registry {SCHEMA_JSON}")
    add(f"// registry sha256 {registry_sha}")
    add(f"// cldr {CLDR_VERSION} sha256 {CLDR_SHA256}")
    for name in sorted(ucd_files):
        add(f"// ucd {UCD_VERSION} {name} sha256 {ucd_files[name]['sha256']}")
    add("// locales {l} | evidence sets {s} | distinct exemplar code points {d}"
        " | max token stream {t}".format(
            l=len(locales), s=len(sets),
            d=caps["observed_distinct_exemplar_code_points"],
            t=caps["observed_max_token_stream"]))
    add("")
    add("#include <cstddef>")
    add("#include <cstdint>")
    add("")
    add("namespace crow {")
    add("namespace platform {")
    add("namespace locales {")
    add("")
    add(f'inline constexpr const char* kCldrSchema = "{SCHEMA_HPP}";')
    add('inline constexpr const char* kCldrSource = "generated-cldr";')
    add(f'inline constexpr const char* kCldrVersion = "cldr-{CLDR_VERSION}";')
    add(f'inline constexpr const char* kCldrUcdVersion = "ucd-{UCD_VERSION}";')
    add(f'inline constexpr const char* kCldrRegistrySha256 = "{registry_sha}";')
    add(f'inline constexpr const char* kCldrRefGrammar = "{REF_GRAMMAR}";')
    add(f'inline constexpr const char* kCldrTokenEvidence = "{TOKEN_EVIDENCE}";')
    add(f'inline constexpr const char* kCldrModelRef = "{MODEL_REF}";')
    add(f"inline constexpr std::size_t kCldrLocaleCount = {len(locales)};")
    add(f"inline constexpr std::size_t kCldrEvidenceSetCount = {len(sets)};")
    add("inline constexpr std::size_t kCldrNoEvidenceSet = 65535;")
    for key, ident in (("observed_max_tag_bytes", "kCldrMaxTagBytes"),
                       ("observed_max_scripts", "kCldrMaxScripts"),
                       ("observed_max_script_bytes", "kCldrMaxScriptBytes"),
                       ("observed_max_set_code_points", "kCldrMaxSetCodePoints"),
                       ("observed_max_token_stream", "kCldrMaxTokenStream")):
        add(f"inline constexpr std::size_t {ident} = {caps[key]};")
    add("")
    add("// Per-locale evidence bits. Only the rungs base data can justify are")
    add("// representable: `evaluated` and `gate-passing` need U5/U7 refs and are")
    add("// never set here. The ladder is cumulative, so a higher bit implies")
    add("// every lower one (cldr_evidence_is_cumulative).")
    add("enum CldrEvidence : std::uint8_t {")
    add("    kCldrEvidenceNone = 0,")
    add(f"    kCldrEvidenceExemplar = 1u << 0,      // exemplar:{EXEMPLAR_SOURCE}-<set>")
    add("    kCldrEvidenceEncodable = 1u << 1,      // strict UTF-8 + NFC round trip")
    add(f"    kCldrEvidenceTokenizable = 1u << 2,    // {TOKEN_EVIDENCE}")
    add(f"    kCldrEvidenceModelDeclared = 1u << 3,  // {MODEL_REF}")
    add("};")
    add("")
    add("// One resolved CLDR exemplar set, shared by every locale that inherits")
    add("// it, so each character range is stored once.")
    add("struct CldrEvidenceSet {")
    add("    const char* runs;         // hex first[-last], ',' separated")
    add("    const char* scripts;      // space separated ISO 15924, \"\" when none")
    add("    std::uint16_t code_points;")
    add("};")
    add("")
    add("struct CldrLocale {")
    add("    const char* tag;             // lowercase BCP-47 subset, <= 64 bytes")
    add("    const char* scripts;         // routing metadata only, never a filter")
    add("    std::uint16_t evidence_set;  // index, or kCldrNoEvidenceSet")
    add("    std::uint16_t main_count;    // resolved main exemplar characters")
    add("    std::uint16_t aux_count;     // additional auxiliary characters")
    add("    std::uint8_t mask;           // CldrEvidence bits")
    add("};")
    add("")
    add("inline constexpr CldrEvidenceSet kCldrEvidenceSets[] = {")
    for i, rec in enumerate(sets):
        add(f'    {{"{rec["runs"]}", "{" ".join(rec["scripts"])}", '
            f'{rec["code_points"]}}},  // set {i}')
    add("};")
    add("")
    add("inline constexpr CldrLocale kCldrLocales[] = {")
    for rec in locales:
        set_id = rec["evidence_set"] if rec["evidence_set"] is not None else 65535
        add(f'    {{"{rec["tag"]}", "{" ".join(rec["scripts"])}", {set_id}, '
            f'{rec["main_count"]}, {rec["aux_count"]}, {locale_mask(rec)}}},')
    add("};")
    add("")
    add("static_assert(kCldrLocaleCount <= 4096, \"coverage entry cap\");")
    add("static_assert(kCldrMaxTagBytes <= 64, \"tag cap\");")
    add("static_assert(kCldrMaxScriptBytes <= 64, \"scripts cap\");")
    add("static_assert(kCldrMaxScripts <= 8, \"script count cap\");")
    add(f"static_assert(kCldrMaxTokenStream <= {CAP_TOKEN_STREAM}, "
        "\"token stream cap\");")
    add("static_assert(sizeof(kCldrLocales) / sizeof(kCldrLocales[0]) =="
        " kCldrLocaleCount, \"locale row count drifted\");")
    add("static_assert(sizeof(kCldrEvidenceSets) / sizeof(kCldrEvidenceSets[0]) =="
        " kCldrEvidenceSetCount, \"evidence set count drifted\");")
    add("")
    add("// The cumulative ladder: no higher bit without every lower one, so a")
    add("// consumer can never read more support than the pinned evidence proves.")
    add("constexpr bool cldr_evidence_is_cumulative(std::uint8_t mask) {")
    add("    if ((mask & kCldrEvidenceModelDeclared) !="
        " 0 && (mask & kCldrEvidenceTokenizable) == 0) {")
    add("        return false;")
    add("    }")
    add("    if ((mask & kCldrEvidenceTokenizable) != 0")
    add("        && (mask & kCldrEvidenceEncodable) == 0) {")
    add("        return false;")
    add("    }")
    add("    if ((mask & kCldrEvidenceEncodable) != 0")
    add("        && (mask & kCldrEvidenceExemplar) == 0) {")
    add("        return false;")
    add("    }")
    add("    return true;")
    add("}")
    add("")
    add("inline constexpr bool kCldrMasksAreCumulative = [] {")
    add("    for (const CldrLocale& row : kCldrLocales) {")
    add("        if (!cldr_evidence_is_cumulative(row.mask)) {")
    add("            return false;")
    add("        }")
    add("    }")
    add("    return true;")
    add("}();")
    add("static_assert(kCldrMasksAreCumulative, \"evidence ladder is not "
        "cumulative\");")
    add("")
    add("}  // namespace locales")
    add("}  // namespace platform")
    add("}  // namespace crow")
    add("")
    return "\n".join(out).encode("utf-8")


def inc_bytes(registry) -> bytes:
    locales = registry["locales"]
    sets = registry["evidence_sets"]
    out = []
    add = out.append
    add("// GENERATED by scripts/gen_language_coverage.py -- DO NOT EDIT.")
    add(f"// CLDR {CLDR_VERSION} locale universe for the U1 `generated-cldr`")
    add("// fallback tier (src/platform/crow_locale.cpp). kCldrTags and")
    add("// kCldrScripts are parallel arrays and the consumer caps its walk.")
    add("// This file declares no headers: it is #included inside a function.")
    add(f"// locales {len(locales)} | evidence sets {len(sets)}")
    add("static const char* const kCldrTags[] = {")
    for rec in locales:
        add(f'    "{rec["tag"]}",')
    add("};")
    add("static const char* const kCldrScripts[] = {")
    for rec in locales:
        add(f'    "{" ".join(rec["scripts"])}",')
    add("};")
    add("static const std::size_t kCldrUniverseCount =")
    add("    sizeof(kCldrTags) / sizeof(kCldrTags[0]);")
    add("static_assert(sizeof(kCldrScripts) / sizeof(kCldrScripts[0]) =="
        " kCldrUniverseCount, \"parallel arrays drifted\");")
    add("static_assert(kCldrUniverseCount <= 4096, \"coverage entry cap\");")
    add("")
    return "\n".join(out).encode("utf-8")


# ---------------------------------------------------------------------------
# Pinned input loading
# ---------------------------------------------------------------------------
def collect_input_hashes():
    missing = [n for n in INPUT_NAMES if not (INPUT_DIR / n).exists()]
    if missing:
        raise Fail("missing pinned input(s): " + ", ".join(missing))
    return {n: sha256_file(INPUT_DIR / n) for n in INPUT_NAMES}


def load_provenance(input_hashes):
    if not PROVENANCE.exists():
        raise Fail(f"missing pinned provenance record: {PROVENANCE}")
    doc = json.loads(PROVENANCE.read_text(encoding="utf-8"))
    if doc.get("schema") != INPUT_SCHEMA:
        raise Fail("coverage_inputs/PROVENANCE.json has the wrong schema")
    for name, digest in doc.get("inputs", {}).items():
        if name not in input_hashes:
            raise Fail(f"provenance names an unknown input: {name}")
        if input_hashes[name] != digest:
            raise Fail(f"pinned input hash drift: {name}")
    for name in input_hashes:
        if name not in doc["inputs"]:
            raise Fail(f"input is not pinned in provenance: {name}")
    if doc["cldr"]["sha256"] != CLDR_SHA256:
        raise Fail("provenance pins a different CLDR archive hash")
    if doc["ucd"]["version"] != UCD_VERSION:
        raise Fail("provenance pins a different UCD version")
    if doc["model"]["revision"] != MODEL_REVISION:
        raise Fail("provenance pins a different model revision")
    # The record must pin the official file's own digest for every minimized
    # UCD table, so provenance names the exact upstream bytes and not merely a
    # same-named file (R4-08).
    pinned = doc["ucd"].get("upstream_sha256", {})
    for _upstream, local, sha in UCD_SOURCES:
        if pinned.get(local) != sha:
            raise Fail(f"provenance does not pin the upstream hash of {local}")
    if len(pinned) != len(UCD_SOURCES):
        raise Fail("provenance pins upstream hashes for the wrong number of "
                   "UCD files")
    return doc


def model_languages_from(path):
    """Language tags from the pinned HF API snapshot, cross-checked against the
    repository's own model pins so a stale snapshot fails loudly."""
    doc = json.loads(path.read_text(encoding="utf-8"))
    if doc.get("modelId") != MODEL_REPO and doc.get("id") != MODEL_REPO:
        raise Fail("model declaration snapshot is for a different repository")
    if doc.get("sha") != MODEL_REVISION:
        raise Fail("model declaration snapshot revision drift")
    card = doc.get("cardData") or {}
    if (card.get("license") or "").lower() != MODEL_LICENSE_ID.lower():
        raise Fail("model declaration license drift")
    languages = sorted({v for v in (card.get("language") or [])
                        if isinstance(v, str) and re.fullmatch(r"[a-z]{2,3}", v)
                        and v != "und" and not v.startswith("q")})
    if len(languages) < 100:
        raise Fail(f"model declaration snapshot lists only {len(languages)} "
                   "languages")
    return languages


def read_minimized_inputs():
    rows = {}
    text = (INPUT_DIR / "cldr-49-exemplars.tsv").read_text(encoding="utf-8")
    header = None
    for line in text.splitlines():
        if not line or line.startswith("#"):
            continue
        if header is None:
            if not line.startswith("locale\t"):
                raise Fail("cldr-49-exemplars.tsv lost its header row")
            header = line.split("\t")
            continue
        parts = line.split("\t")
        if len(parts) != len(header):
            raise Fail(f"malformed exemplar row: {line!r}")
        rows[parts[0]] = {
            "main": decode_runs(parts[1]) if parts[1] else [],
            "auxiliary": decode_runs(parts[2]) if parts[2] else [],
            "main_sequences": decode_sequences(parts[3]) if len(parts) > 3 else [],
            "auxiliary_sequences": decode_sequences(parts[4])
            if len(parts) > 4 else [],
        }
    if header is None:
        raise Fail("cldr-49-exemplars.tsv has no header row")
    for loc, rec in rows.items():
        if "main" not in rec:
            raise Fail(f"{loc}: exemplar row lost its main column")
        for kind, cps in rec.items():
            if kind.endswith("_sequences"):
                for seq in cps:
                    if not seq or any(not 0 <= c <= 0x10FFFF or
                                      0xD800 <= c <= 0xDFFF for c in seq):
                        raise Fail(f"{loc} {kind} has an invalid sequence")
                continue
            if cps != sorted(set(cps)):
                raise Fail(f"{loc} {kind} exemplars are not canonical")
            for cp in cps:
                if not 0 <= cp <= 0x10FFFF or 0xD800 <= cp <= 0xDFFF:
                    raise Fail(f"{loc} {kind} exemplars carry an invalid code "
                               f"point U+{cp:X}")

    parents = {}
    parent_text = (INPUT_DIR / "cldr-49-parents.tsv").read_text(encoding="utf-8")
    seen_header = False
    for line in parent_text.splitlines():
        if not line or line.startswith("#"):
            continue
        if not seen_header:
            if not line.startswith("locale\tparent"):
                raise Fail("cldr-49-parents.tsv lost its header row")
            seen_header = True
            continue
        parts = line.split("\t")
        if len(parts) != 3 or not parts[1]:
            raise Fail(f"malformed parent row: {line!r}")
        parents[parts[0]] = parts[1]

    def read(name):
        return (INPUT_DIR / name).read_text(encoding="utf-8")

    general = parse_ucd_ranges(read("ucd-18.0.0-general-category.txt"))
    if any(cat == "Cn" for _, _, cat in general):
        raise Fail("the minimized category table kept unassigned rows")
    whitespace = range_set([(first, last) for first, last, value in
                            parse_ucd_ranges(read("ucd-18.0.0-white-space.txt"))
                            if value.lower() in ("yes", "true")])
    if not whitespace:
        raise Fail("the minimized White_Space table is empty")
    script_alias = {}
    for line in read("ucd-18.0.0-script-aliases.txt").splitlines():
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        fields = [f.strip() for f in line.split(";")]
        if len(fields) < 2:
            raise Fail(f"malformed script alias row: {line!r}")
        code, name = fields[0], fields[1]
        if not re.fullmatch(r"[A-Z][a-z]{3}", code):
            raise Fail(f"script alias code is not ISO 15924 alpha-4: {line!r}")
        if name in script_alias and script_alias[name] != code:
            raise Fail(f"conflicting script alias for {name}")
        script_alias[name] = code
    if len(script_alias) < 150:
        raise Fail(f"the pinned alias table only carries {len(script_alias)} "
                   "scripts")
    tables = {
        "general": general,
        "combining": parse_ucd_ranges(read("ucd-18.0.0-combining-class.txt")),
        "decomp": read("ucd-18.0.0-canonical-decomposition.txt"),
        "exclusions": read("ucd-18.0.0-composition-exclusions.txt"),
        "scripts": parse_ucd_ranges(read("ucd-18.0.0-scripts.txt")),
        "script_alias": script_alias,
        "whitespace_ucd": whitespace,
    }
    return rows, parents, tables


def load_inputs():
    """Everything the derivation needs, from checked-in files only."""
    input_hashes = collect_input_hashes()
    doc = load_provenance(input_hashes)
    rows, parents, tables = read_minimized_inputs()
    engine_ucd, categories = build_ucd_engine(
        tables["general"], tables["combining"], tables["decomp"],
        tables["exclusions"])
    shipped_text = SHIPPED_TEXT.read_text(encoding="utf-8")
    cpp = parse_cpp_tables(shipped_text)

    # The shipped classifier is the generated UCD 18.0.0 authority that
    # crow_text.cpp actually consults. Its digest must equal the recorded pin,
    # so a stale or hand-edited authority refuses the run instead of quietly
    # changing what the evidence claims about the binary (R4-10).
    for path, want, label in ((AUTHORITY_HPP, AUTHORITY_HPP_SHA256,
                               "Unicode authority header"),
                              (AUTHORITY_PY, AUTHORITY_PY_SHA256,
                               "authority python twin"),
                              (HEADER_CHECK_FIXTURE, HEADER_CHECK_SHA256,
                               "authority header check fixture")):
        if not path.exists():
            raise Fail(f"missing {label}: {path}")
        data = path.read_bytes()
        if b"\r" in data:
            raise Fail(f"{path.name} contains a CR byte; it must be LF")
        got = sha256_bytes(data)
        if got != want:
            raise Fail(f"{path.name} digest {got[:16]} does not match the "
                       f"recorded pin {want[:16]}; re-record the pin from the "
                       "generator's own output rather than editing this "
                       "constant blind")

    auth = parse_authority_tables(AUTHORITY_HPP.read_text(encoding="utf-8"))
    check_policy_parity(auth, cpp)

    engine_shipped = build_authority_engine(auth)
    engine_retained = build_retained_engine(cpp)
    # The pinned view reads the minimized UCD inputs; the shipped/authority view
    # reads the generated word-class table and the generated policy rows, which
    # is precisely what the binary does; the retained view reads the Unicode
    # 14.0.0 arrays and is informational only.
    lex_ucd = Lexicon(cpp, UcdClassifier(categories, tables["whitespace_ucd"]),
                      engine=engine_ucd)
    lex_shipped = Lexicon(
        cpp, AuthorityClassifier(auth["kWordClassRanges"]),
        policy={"kSpacelessScriptRanges": auth["kSpacelessScriptRanges"],
                "kArabicPolicyRemovedRanges":
                    auth["kArabicPolicyRemovedRanges"]},
        engine=engine_shipped)
    lex_retained = Lexicon(cpp, RetainedClassifier(cpp),
                           engine=engine_retained)

    # R7-02: producer<->engine parity differential over every universal
    # exemplar unit. The shipped engine is the repository's own
    # core/crow_text.py (the Python side of the pinned native<->Python
    # contract), so this compares the replay against the tokenizer that
    # actually runs, not against a second model of it.
    shipped_engine = load_shipped_engine()
    parity = check_producer_engine_parity(rows, resolve_chains(rows, parents),
                                         lex_ucd, lex_shipped, engine_shipped,
                                         engine_ucd, shipped_engine)
    # Pin-rotation provenance (R7-01 rotation, incorporated under R9-04).
    # U4a-data recorded the rotated payloads in coder-report-u4a-data §21
    # ("recorded, not applied"): this unit applied them and cross-checked each
    # value against `python scripts/gen_crow_unicode_data.py --verify` and
    # `python scripts/gen_language_coverage.py --record-authority-pins`, so no
    # digest here is estimated. §15 keeps the pre-rotation table for history.
    parity["pin_rotation"] = {
        "status": "applied",
        "note": ("U4a-data rotated both authority artifacts for R7-01 and "
                 "published the exact post-rotation payloads in its coder "
                 "report section 21; section 15 still carries the "
                 "pre-rotation table for history. This unit applied the "
                 "section 21 values and re-verified them against the "
                 "generator's own --verify output, so the constants, the "
                 "record and the native CT_EQ literals agree with the bytes on "
                 "disk."),
        "published_section_15_pre_rotation": {
            "src/text/crow_unicode_data.hpp": AUTHORITY_HPP_SHA256_PUBLISHED,
            "core/crow_unicode_data.py": AUTHORITY_PY_SHA256_PUBLISHED,
        },
        "applied_section_21": {
            "src/text/crow_unicode_data.hpp": AUTHORITY_HPP_SHA256,
            "core/crow_unicode_data.py": AUTHORITY_PY_SHA256,
        },
        "unchanged": {
            "native_tests/fixtures/universal/unicode_data_header_check.cpp":
                HEADER_CHECK_SHA256,
        },
        "recovered_by": "python scripts/gen_language_coverage.py "
                        "--record-authority-pins",
    }
    model_languages = model_languages_from(INPUT_DIR / "model-declaration-blink.json")
    exemplar_cps = set()
    for rec in rows.values():
        exemplar_cps.update(rec.get("main") or [])
        exemplar_cps.update(rec.get("auxiliary") or [])
    notes = self_test_engines(engine_ucd, engine_shipped, exemplar_cps,
                              lex_ucd, lex_shipped)
    notes.append(self_check_authority(auth, lex_ucd, lex_shipped,
                                      lex_retained))
    notes.append(self_check_parity_predicate())
    notes.append(
        f"producer_engine_parity: {parity['units_compared']} universal exemplar "
        f"units replayed against core/crow_text.py::_tokenize, all streams "
        f"identical in both decisive views ({parity['token_streams_identical']}), "
        f"{parity['lexical_units_excluded']} per-locale unit instances "
        "(kinds " + ",".join(parity['excluded_unit_kinds']) + ", classes "
        + ",".join(parity['excluded_unit_classes']) + ") excluded from the "
        "lexical denominator per the plan clarification; caps."
        "observed_excluded_units counts the same exclusions per distinct "
        "verdict key (R7-02)")
    notes.append(self_check_tag_grammar())
    notes.append(self_check_fetch_recipe())

    provenance = {
        "classifiers": {
            "pinned": lex_ucd.classifier.name,
            "shipped_authority": lex_shipped.classifier.name,
            "retained_reference": lex_retained.classifier.name,
            "decisive": [PINNED_VIEW, AUTHORITY_VIEW],
            "informational": [RETAINED_VIEW],
            "agreement": ("a token ref needs the pinned UCD inputs and the "
                          "shipped UCD "
                          f"{UCD_VERSION} authority to both produce a nonempty "
                          "bounded stream for the full set, every LDML "
                          "sequence and every lone letter/digit exemplar; the "
                          "retained Unicode "
                          f"{RETAINED_UNICODE_VERSION} arrays no longer answer "
                          "any tokenizer question, so they cannot deny a ref "
                          "(R4-10)"),
        },
        "cldr": {
            "version": CLDR_VERSION,
            "artifact": CLDR_ARCHIVE,
            "url": doc["cldr"]["url"],
            "sha256": CLDR_SHA256,
            "bytes": CLDR_BYTES,
            "license": doc["cldr"]["license"],
            "license_file": "coverage_inputs/" + doc["cldr"]["license_file"],
            "inputs": doc["cldr"]["upstream_files"],
            "locales": doc["cldr"]["locales"],
            "parent_count": doc["cldr"]["parent_count"],
            "rule_only_parent_targets": doc["cldr"]["rule_only_parent_targets"],
        },
        "ucd": {
            "version": UCD_VERSION,
            "url_prefix": UCD_URL_PREFIX,
            "terms": UCD_TERMS_URL,
            # local name -> upstream path, its URL, the minimized table's hash
            # and the official file's own hash, so provenance names the exact
            # bytes every minimized table was derived from (R4-08).
            "files": {local: {"upstream": upstream,
                              "url": UCD_URL_PREFIX + upstream,
                              "sha256": input_hashes[local],
                              "upstream_sha256": upstream_sha}
                      for upstream, local, upstream_sha in UCD_SOURCES},
            "script_codes": ("ISO 15924 alpha-4, mapped from the Scripts.txt "
                             "long names through the pinned PropertyValueAliases"
                             " sc lines"),
        },
        "model_declaration": {
            "artifact_id": MODEL_ARTIFACT_ID,
            "repo": MODEL_REPO,
            "revision": MODEL_REVISION,
            "tensor_sha256": MODEL_TENSOR_SHA256,
            "license": MODEL_LICENSE_ID,
            "snapshot_url": MODEL_API_URL,
            "snapshot_file": "coverage_inputs/model-declaration-blink.json",
            "snapshot_sha256": input_hashes["model-declaration-blink.json"],
            "declared_languages": len(model_languages),
            "note": ("a pinned declaration is routing metadata, not measured "
                     "support: model-declared stays below evaluated and is "
                     "never rendered as supported"),
        },
        "shipped_authority": {
            "file": "src/text/crow_unicode_data.hpp",
            "sha256": sha256_file(AUTHORITY_HPP),
            "recorded_pin_sha256": AUTHORITY_HPP_SHA256,
            "python_twin": "core/crow_unicode_data.py",
            "python_twin_sha256": sha256_file(AUTHORITY_PY),
            "header_check_fixture": "universal/unicode_data_header_check.cpp",
            "header_check_sha256": sha256_file(HEADER_CHECK_FIXTURE),
            "schema": AUTHORITY_SCHEMA,
            "unicode_version": auth["unicode_version"],
            "producer": "scripts/gen_crow_unicode_data.py",
            "role": ("the generated UCD "
                     f"{UCD_VERSION} authority that src/text/crow_text.cpp "
                     "actually consults for word formation, marks, whitespace, "
                     "the format-linked Cf policy, the Arabic removal overlay, "
                     "the spaceless script blocks and every NFC question; it is "
                     "the shipped classifier of the token test"),
            "table_rows": {name: len(auth[name])
                           for name in AUTHORITY_TABLE_NAMES},
            "policy_parity": check_policy_parity(auth, cpp),
        },
        "shipped_tables": {
            "file": "src/text/crow_text.cpp",
            "sha256": sha256_file(SHIPPED_TEXT),
            "unicode_version": RETAINED_UNICODE_VERSION,
            "retained": True,
            "role": ("retained Unicode "
                     f"{RETAINED_UNICODE_VERSION} reference: the policy "
                     "authority the generated header was derived from and the "
                     "version-drift baseline. Its arrays are no longer consulted "
                     "by the tokenizer, so they are evaluated as an "
                     "informational view and cannot deny a token ref "
                     "(R4-10). Case mapping still comes from here (named "
                     "limitation C10)."),
            # Sizes pin the overlay: the policy ranges the registry records must
            # cover exactly these many rows and code points, so a silently
            # dropped or hand-edited policy block fails the run.
            "table_rows": {name: len(cpp[name]) for name in REQUIRED_CPP_TABLES},
            "range_code_points": {
                name: sum(last - first + 1 for first, last in cpp[name])
                for name in ("kSpacelessBlocks", "kArabicRemovedMarks",
                             "kSeparatorRanges", "kMarkRanges",
                             "kWhitespaceRanges")},
        },
        "minimized_inputs": input_hashes,
        "fetch_recipe": list(FETCH_RECIPE),
    }
    alias = tables["script_alias"]
    missing = sorted({name for _, _, name in tables["scripts"]
                      if name not in alias})
    if missing:
        raise Fail("Scripts.txt names have no ISO 15924 alias: "
                   + ", ".join(missing[:8]))
    scripts_by_cp = {}
    for first, last, name in tables["scripts"]:
        code = alias[name]
        for cp in range(first, last + 1):
            scripts_by_cp[cp] = code

    provenance["producer_engine_parity"] = parity
    return (rows, parents, engine_ucd, engine_shipped, lex_ucd, lex_shipped,
            scripts_by_cp, model_languages, provenance, notes, cpp,
            engine_retained, lex_retained)


# ---------------------------------------------------------------------------
# Contract checks (before anything is written)
# ---------------------------------------------------------------------------
def strict_checks(registry):
    locales = registry["locales"]
    if len(locales) > CAP_ENTRIES:
        raise Fail(f"{len(locales)} locales exceeds the {CAP_ENTRIES} cap")
    tags = [r["tag"] for r in locales]
    if len(set(tags)) != len(tags):
        raise Fail("duplicate locale tag in the registry")
    if tags != sorted(tags):
        raise Fail("locale rows are not sorted by tag")
    for rec in locales:
        tag = rec["tag"]
        if validate_tag(tag) != tag:
            raise Fail(f"non-canonical tag in registry: {tag!r}")
        if len(tag.encode("utf-8")) > CAP_TAG_BYTES:
            raise Fail(f"tag exceeds the byte cap: {tag!r}")
        scripts = rec["scripts"]
        if len(scripts) > CAP_SCRIPTS:
            raise Fail(f"script count exceeds the cap for {tag}")
        if len(" ".join(scripts).encode("utf-8")) > CAP_SCRIPT_BYTES:
            raise Fail(f"scripts exceed the byte cap for {tag}")
        for script in scripts:
            if not re.fullmatch(r"[A-Z][a-z]{3}", script):
                raise Fail(f"malformed ISO 15924 code {script!r} for {tag}")
        refs = list(rec["evidence"])
        if not isinstance(refs, list):
            raise Fail(f"evidence is not a list for {tag}")
        if len(set(refs)) != len(refs):
            raise Fail(f"duplicate evidence ref for {tag}")
        for ref in refs:
            if not REF_RE.match(ref):
                raise Fail(f"evidence ref outside the pinned grammar: {ref!r}")
            if len(ref) > CAP_REF_CHARS:
                raise Fail(f"evidence ref exceeds the length cap: {ref!r}")
            if any(c.isspace() for c in ref):
                raise Fail(f"evidence ref carries whitespace: {ref!r}")
            kind = ref.split(":", 1)[0]
            if kind not in ("exemplar", "token", "model"):
                raise Fail(f"base data may not issue {kind}: evidence for {tag}")
            if kind == "exemplar" and not ref.startswith(f"exemplar:{EXEMPLAR_SOURCE}-"):
                raise Fail(f"exemplar ref names an unpinned source: {ref!r}")
        has_exemplar = any(r.startswith("exemplar:") for r in refs)
        has_token = TOKEN_EVIDENCE in refs
        has_model = MODEL_REF in refs
        if has_model and not has_token:
            raise Fail(f"model declaration without token evidence: {tag}")
        if has_token and not has_exemplar:
            raise Fail(f"token evidence without exemplar evidence: {tag}")
        if rec["rung"] not in RUNGS:
            raise Fail(f"unknown rung {rec['rung']!r} for {tag}")
        if rec["rung"] in ("evaluated", "gate-passing"):
            raise Fail(f"base data cannot claim {rec['rung']} for {tag}")
        licensed = ("model-declared" if has_model else
                    "tokenizable" if has_token else
                    "encodable" if has_exemplar else "enumerated")
        if rec["rung"] != licensed:
            raise Fail(f"rung {rec['rung']!r} is not what the refs license "
                       f"({licensed!r}) for {tag}")
        # U0's floor: any non-empty evidence proves >= encodable.
        if refs and RUNG_RANK[rec["rung"]] < RUNG_RANK["encodable"]:
            raise Fail(f"evidence below the encodable floor for {tag}")
        if not has_exemplar and (has_token or has_model):
            raise Fail(f"incoherent ref list for {tag}")
        if rec["evidence_set"] is None and refs:
            raise Fail(f"evidence without an evidence set for {tag}")
        if (rec["main_count"] or rec.get("main_sequence_count", 0)) and not refs:
            explained = any(tag in entries for entries in registry["drift"].values())
            if not explained:
                raise Fail(f"{tag}: a resolved main exemplar set issued no "
                           "evidence and no drift entry; a refusal must stay "
                           "explicit")
        if not rec["main_count"] and refs:
            raise Fail(f"{tag}: evidence without a main exemplar set")
        if locale_mask(rec) and not cumulative(locale_mask(rec)):
            raise Fail(f"non-cumulative evidence mask for {tag}")
    sets = registry["evidence_sets"]
    for i, rec in enumerate(sets):
        cps = decode_runs(rec["runs"])
        if cps != sorted(set(cps)):
            raise Fail(f"evidence set {i} runs are not canonical")
        if not cps:
            raise Fail(f"empty evidence set {i} stored")
        if len(cps) != rec["code_points"]:
            raise Fail(f"evidence set {i} count drifted")
        if len(cps) > 65535 or len(cps) > rec["code_points"]:
            raise Fail(f"evidence set {i} exceeds the 16-bit count field")
        if len(rec["scripts"]) > CAP_SCRIPTS:
            raise Fail(f"evidence set {i} exceeds the script cap")
    used = {r["evidence_set"] for r in locales}
    for i in range(len(sets)):
        if i not in used:
            raise Fail(f"evidence set {i} is unreferenced (dead data)")
    summary = registry["summary"]
    if sum(summary["by_rung"].values()) != len(locales):
        raise Fail("summary.by_rung does not account for every locale")
    # Recount per rung, so moving a count between two rungs (which keeps the sum
    # intact) is caught rather than only an off-by-total error.
    counted = {name: 0 for name in RUNGS}
    for rec in locales:
        counted[rec["rung"]] += 1
    if counted != summary["by_rung"]:
        raise Fail("summary.by_rung disagrees with the rows: "
                   + ", ".join(f"{k} {summary['by_rung'][k]}!={counted[k]}"
                               for k in RUNGS if counted[k] != summary["by_rung"][k]))
    if summary["locales"] != len(locales):
        raise Fail("summary.locales drifted from the population")
    if (summary["with_main_exemplar"] + summary["without_main_exemplar"]
            != len(locales)):
        raise Fail("main-exemplar accounting is incomplete")
    if (summary["without_evidence"]
            != summary["without_main_exemplar"]
            + summary["main_exemplar_not_encodable"]):
        raise Fail("no-evidence accounting is incomplete")
    if (summary["locales_with_model_declaration"]
            + summary["model_languages_without_cldr_locale"]
            + summary["model_languages_below_model_declared"]
            < summary["declared_model_languages"]):
        raise Fail("model declaration accounting is incomplete")
    # Falsifiable model-declaration accounting (R4-15): the summary counts must
    # equal values recomputed from the rows, and the three declared-language
    # buckets must partition the declaration exactly. A hand-edited summary or a
    # model ref without token evidence now fails instead of passing vacuously.
    model_rows = sum(1 for r in locales if MODEL_REF in r["evidence"])
    if summary["locales_with_model_declaration"] != model_rows:
        raise Fail("summary.locales_with_model_declaration disagrees with the "
                   "rows")
    token_rows = sum(1 for r in locales if TOKEN_EVIDENCE in r["evidence"])
    if model_rows > token_rows:
        raise Fail("model declarations outnumber tokenizable locales")
    declared_with_ref = {r["tag"].split("-")[0] for r in locales
                         if MODEL_REF in r["evidence"]}
    if summary["declared_model_languages"] != (
            len(declared_with_ref)
            + summary["model_languages_without_cldr_locale"]
            + summary["model_languages_below_model_declared"]):
        raise Fail("declared-language buckets do not partition the declaration")
    uncovered = set(registry["uncovered_model_languages"])
    below_l3 = set(registry["model_languages_below_model_declared"])
    if uncovered & declared_with_ref or below_l3 & declared_with_ref:
        raise Fail("a declared language is counted both as reaching L3 and not")
    if uncovered & below_l3:
        raise Fail("a language is counted both uncovered and below L3")
    if summary["model_languages_without_cldr_locale"] != len(uncovered):
        raise Fail("uncovered_model_languages count disagrees with the summary")
    if summary["model_languages_below_model_declared"] != len(below_l3):
        raise Fail("below-L3 count disagrees with the summary")
    if len(json_bytes(registry)) > CAP_OUTPUT_BYTES:
        raise Fail(f"registry is {len(json_bytes(registry))} bytes, over the "
                   f"{CAP_OUTPUT_BYTES}-byte cap")
    overlay = registry["policy_overlay"]
    for key in ("arabic", "turkish", "indic", "spaceless_scripts"):
        if key not in overlay or not overlay[key]:
            raise Fail(f"policy overlay lost {key}")

    # A locale that carries a token ref may not simultaneously be recorded as a
    # tokenization drift case: either the evidence holds in both views or it is
    # refused. This is what stops a loosened pass rule from quietly promoting
    # the very locales the drift register says failed.
    refused = set()
    for kind in ("token_view_disagree", "no_word_forming_exemplars",
                 "token_letter_not_word_forming", "exemplar_not_nfc",
                 "exemplar_unassigned_ucd18",
                 "exemplar_letter_unassigned_shipped"):
        refused.update(registry["drift"].get(kind, {}))
    token_kinds = ("token_view_disagree", "no_word_forming_exemplars",
                   "token_letter_not_word_forming")
    retained_kinds = ("retained14_letters_not_word_forming",
                      "retained14_not_nfc")
    for rec in locales:
        tag = rec["tag"]
        if TOKEN_EVIDENCE in rec["evidence"] and tag in refused:
            raise Fail(f"{tag}: token ref contradicts a drift entry")

        # ...and the reverse: a reduced rung must always say why. An
        # unexplained reduction is how a silent coverage loss would look.
        if rec["rung"] == "enumerated" and rec["main_count"]:
            if tag not in registry["drift"]["exemplar_not_nfc"]:
                raise Fail(f"{tag}: main exemplar reduced to enumerated with "
                           "no drift entry")
        if rec["rung"] == "encodable" and rec["main_count"]:
            if not any(tag in registry["drift"][kind] for kind in token_kinds):
                raise Fail(f"{tag}: stuck at encodable with no tokenization "
                           "drift entry")

    # The overlay must cover exactly the code points the shipped tables cover,
    # so dropping tatweel or a spaceless block fails loudly.
    cps = registry["policy_source_code_points"]
    if cps != registry["provenance"]["shipped_tables"]["range_code_points"]:
        raise Fail("policy_source_code_points disagrees with provenance")

    def covered(ranges):
        # the overlay spells code points as "U+0640" for human readers
        return sum(int(last, 16) - int(first, 16) + 1
                   for first, last in
                   ((f[2:], l[2:]) for f, l in ranges))

    arabic = overlay["arabic"]["removed_before_tokenize"]
    if covered(arabic) != cps["kArabicRemovedMarks"]:
        raise Fail(f"arabic overlay covers {covered(arabic)} code points but "
                   "kArabicRemovedMarks covers "
                   f"{cps['kArabicRemovedMarks']}")
    spaceless = overlay["spaceless_scripts"]["ranges"]
    if covered(spaceless) != cps["kSpacelessBlocks"]:
        raise Fail(f"spaceless overlay covers {covered(spaceless)} code points "
                   f"but kSpacelessBlocks covers {cps['kSpacelessBlocks']}")
    if not overlay["turkish"]["special_casing"]:
        raise Fail("turkish overlay lost its special casing record")
    if registry["policy_source_rows"].get("kCanonicalDecompositions", 0) <= 0:
        raise Fail("shipped decomposition row count is not recorded")
    for name, count in registry["policy_source_rows"].items():
        if registry["provenance"]["shipped_tables"]["table_rows"][name] != count:
            raise Fail(f"policy_source_rows/{name} disagrees with provenance")
    for name in ("cldr", "ucd", "model_declaration", "shipped_tables",
                 "minimized_inputs", "fetch_recipe"):
        if name not in registry["provenance"]:
            raise Fail(f"provenance lost {name}")
    # The provenance keys themselves are part of the contract: a regenerated
    # tree must still name the artifact, the upstream files and the hashes.
    required_keys = {
        "cldr": ("version", "artifact", "url", "sha256", "bytes", "license",
                 "license_file", "inputs", "locales", "parent_count",
                 "rule_only_parent_targets"),
        "ucd": ("version", "url_prefix", "terms", "files"),
        "model_declaration": ("artifact_id", "repo", "revision",
                              "tensor_sha256", "license", "snapshot_url",
                              "snapshot_file", "snapshot_sha256",
                              "declared_languages", "note"),
        "shipped_tables": ("file", "sha256", "unicode_version", "role",
                           "table_rows", "range_code_points"),
    }
    for section, keys in required_keys.items():
        have = registry["provenance"][section]
        for key in keys:
            if key not in have:
                raise Fail(f"provenance.{section} lost {key}")
        if section == "ucd":
            for _up, local, upstream_sha in UCD_SOURCES:
                entry = have["files"].get(local)
                if not entry or "upstream" not in entry or "url" not in entry                         or "sha256" not in entry:
                    raise Fail(f"provenance.ucd.files lost {local}")
                # The official file the minimized table came from is pinned too,
                # so provenance names the exact upstream bytes (R4-08).
                if entry.get("upstream_sha256") != upstream_sha:
                    raise Fail(f"provenance.ucd.files/{local} lost its pinned "
                               "upstream hash")
    # Cross-checks that run per category in a loop of their own, so a validation
    # path that omits one category cannot hide an entry: every drift key must be a
    # real locale, and a reduction reason must match the rung the row carries.
    by_tag = {rec["tag"]: rec for rec in locales}
    retained_kinds_union = set()
    for kind in ("retained14_letters_not_word_forming", "retained14_not_nfc"):
        retained_kinds_union.update(registry["drift"][kind])
    rung_rule = {
        # A locale with no NFC round-trip has no evidence at all.
        "exemplar_not_nfc": ("enumerated",),
        # A refused token ref leaves the exemplar ref, hence exactly encodable.
        "token_letter_not_word_forming": ("encodable",),
        "token_view_disagree": ("encodable",),
        "no_word_forming_exemplars": ("encodable",),
        # Retained-baseline-only differences are informational: the locale keeps
        # whatever its refs license, so any non-refusal rung is legal.
        "retained14_letters_not_word_forming": (
            "encodable", "tokenizable", "model-declared"),
        "retained14_not_nfc": ("encodable", "tokenizable", "model-declared"),
    }
    # One pass per category, no skips: every entry must name a real locale,
    # must be non-empty, must name at least one code point or unit, and must
    # agree with the rung the row carries. Skipping a category therefore makes
    # the falsification probe (which injects into all categories) fail.
    for tag, entries in registry["drift"].items():
        rule = rung_rule.get(tag, ())
        for loc, detail in entries.items():
            if loc not in by_tag:
                raise Fail(f"drift category {tag} names no real locale: {loc!r}")
            if not detail:
                raise Fail(f"empty drift entry for {loc} in {tag}")
            if isinstance(detail, dict):
                named = any(
                    (isinstance(v, list) and v) or isinstance(v, dict)
                    for v in detail.values())
                if not named:
                    raise Fail(f"drift entry for {loc} in {tag} names nothing")
            elif isinstance(detail, list) and not detail:
                raise Fail(f"drift entry for {loc} in {tag} names no code point")
            if (tag in retained_kinds_union
                    and not by_tag[loc]["evidence"]
                    and by_tag[loc]["main_count"]):
                raise Fail(f"{loc}: a retained-baseline-only drift entry must "
                           "not have removed evidence (R4-10)")
            if rule and by_tag[loc]["rung"] not in rule:
                raise Fail(f"drift category {tag} entry {loc} carries rung "
                           f"{by_tag[loc]['rung']!r}, expected one of "
                           + "/".join(rule))
    for ref_kind in ("eval", "ci", "gate"):
        blob = json.dumps(registry)
        if f'"{ref_kind}:' in blob:
            raise Fail(f"base data must not carry {ref_kind} evidence refs")


# ---------------------------------------------------------------------------
# Falsification (R4-16). These run inside the tracked --verify path so the
# checks no longer live in an untracked scratch harness: each applies a
# mutation to the in-memory registry (never to a file) and requires
# strict_checks to refuse it. A guard that no mutation can trip is itself a
# failure, which is what keeps the validation surface honest.
# ---------------------------------------------------------------------------
def falsification_proofs(registry):
    """Return a list of proof notes; raises Fail if any guard is inert."""
    import copy as _copy

    def expect_reject(mutated, label):
        try:
            strict_checks(mutated)
        except Fail:
            return
        raise Fail(f"falsification failed: {label} passed strict_checks")

    def mutate(fn, label):
        probe = _copy.deepcopy(registry)
        fn(probe)
        expect_reject(probe, label)

    def add_eval(rec):
        rec["evidence"].append("eval:para:n200")

    def add_ci(rec):
        rec["evidence"].append("ci:bootstrap95")

    def add_gate(rec):
        rec["evidence"].append("gate:pass")

    def model_without_token(rec):
        rec["evidence"] = [r for r in rec["evidence"]
                           if r != TOKEN_EVIDENCE] + [MODEL_REF]

    def token_without_exemplar(rec):
        rec["evidence"] = [r for r in rec["evidence"]
                           if not r.startswith("exemplar:")]

    def rung_above_ceiling(rec):
        rec["rung"] = "evaluated"

    def uppercase_ref(rec):
        rec["evidence"] = [r.upper() if r.startswith("token:") else r
                           for r in rec["evidence"]]

    def ref_with_path(rec):
        rec["evidence"] = ["exemplar:cldr-49-0001/../etc"]

    def empty_drift(probe):
        # Injected into every category rather than edited in place: the current
        # data may have zero drift entries, and a mutation that silently does
        # nothing would pass.
        for kind in probe["drift"]:
            probe["drift"][kind]["probe-locale"] = {}

    def empty_drift_each(kind):
        def apply(probe):
            probe["drift"][kind]["probe-locale"] = {}
        return apply

    def shrink_arabic(probe):
        probe["policy_overlay"]["arabic"]["removed_before_tokenize"] = []

    def shrink_spaceless(probe):
        probe["policy_overlay"]["spaceless_scripts"]["ranges"] = []

    def summary_pad(probe):
        probe["summary"]["locales_with_model_declaration"] += 1

    def summary_shrink(probe):
        probe["summary"]["locales_with_model_declaration"] -= 1

    def summary_uncovered(probe):
        probe["summary"]["model_languages_without_cldr_locale"] += 1
        probe["summary"]["model_languages_below_model_declared"] -= 1

    def summary_rung(probe):
        probe["summary"]["by_rung"]["tokenizable"] += 1
        probe["summary"]["by_rung"]["model-declared"] -= 1

    def drop_provenance_key(probe):
        del probe["provenance"]["model_declaration"]["artifact_id"]

    def drop_upstream_hash(probe):
        for entry in probe["provenance"]["ucd"]["files"].values():
            entry.pop("upstream_sha256", None)

    def dead_evidence_set(probe):
        probe["locales"][0]["evidence_set"] = 0
        probe["locales"][0]["evidence"] = []

    def unexplained_reduction(probe):
        for rec in probe["locales"]:
            if rec["rung"] == "model-declared":
                rec["rung"] = "encodable"
                rec["evidence"] = [r for r in rec["evidence"]
                                   if r == next(x for x in rec["evidence"]
                                                if x.startswith("exemplar:"))]
                break

    tokenized = next(r for r in registry["locales"]
                     if TOKEN_EVIDENCE in r["evidence"])
    indexed = registry["locales"].index(tokenized)

    per_row = [
        (add_eval, "fabricated eval: ref"),
        (add_ci, "fabricated ci: ref"),
        (add_gate, "fabricated gate: ref"),
        (model_without_token, "model ref without token evidence"),
        (token_without_exemplar, "token ref without exemplar evidence"),
        (rung_above_ceiling, "rung claiming evaluated"),
        (uppercase_ref, "uppercase evidence ref"),
        (ref_with_path, "evidence ref containing a path"),
    ]
    for fn, label in per_row:
        def apply_row(probe, _fn=fn):
            _fn(probe["locales"][indexed])
        mutate(apply_row, label)

    whole_doc = [
        (empty_drift, "empty drift entry"),
        (shrink_arabic, "shrunken Arabic policy overlay"),
        (shrink_spaceless, "shrunken spaceless overlay"),
        (summary_pad, "padded model-declaration count"),
        (summary_shrink, "shrunk model-declaration count"),
        (summary_uncovered, "declared-language buckets rebalanced"),
        (summary_rung, "rung counts that do not sum to the population"),
        (drop_provenance_key, "provenance lost artifact_id"),
        (drop_upstream_hash, "provenance lost a pinned upstream hash"),
        (dead_evidence_set, "row pointing at an unreferenced set"),
        (unexplained_reduction, "silent reduction with no drift entry"),
    ]
    for fn, label in whole_doc:
        mutate(fn, label)

    # Per-category probes: each drift category must be validated on its own, so
    # a loop that skips one is fatal even when that category is empty in the
    # current data.
    for kind in registry["drift"]:
        mutate(empty_drift_each(kind),
               f"empty drift entry injected only into {kind}")

    # And the positive control: the untouched registry must pass, so a guard
    # cannot be satisfied by an always-raising code path.
    strict_checks(_copy.deepcopy(registry))
    return (f"falsification: {len(per_row) + len(whole_doc) + len(registry['drift'])}"
            f" mutations of the in-memory registry ({len(per_row)} per-row ref "
            f"abuses, {len(whole_doc)} document-wide, "
            f"{len(registry['drift'])} one per drift category) were each refused "
            "by strict_checks, and the unmutated registry passed")


# ---------------------------------------------------------------------------
# --extract: rebuild the minimized inputs from the official archives
# ---------------------------------------------------------------------------
def extract(cldr_zip, ucd_dir, hf_snapshot):
    if not cldr_zip.exists():
        raise Fail(f"CLDR archive not found: {cldr_zip}")
    got = sha256_file(cldr_zip)
    if got != CLDR_SHA256:
        raise Fail(f"CLDR archive hash drift: {got} != {CLDR_SHA256}")
    z = zipfile.ZipFile(cldr_zip)
    rows = {}
    for name in z.namelist():
        m = MAIN_FILE_RE.match(name)
        if not m:
            continue
        # CLDR file names carry an uppercase region (ady-JO.xml) while the
        # runtime registry stores canonical lowercase BCP-47 tags, so the
        # minimized table is written in the form the binary actually uses.
        loc = m.group(1).replace("_", "-").lower()
        if loc in rows:
            raise Fail(f"CLDR file names collide after case folding: {loc}")
        rows[loc] = parse_ldml_locale(z.read(name).decode("utf-8"))
    if "root" not in rows:
        raise Fail("the CLDR release has no root.xml")
    supplemental = z.read("common/supplemental/supplementalData.xml").decode("utf-8")
    parents, rules, rule_only = parse_parent_locales(supplemental, set(rows))
    print(f"parentLocales: {len(parents)} data-backed, {len(rule_only)} "
          f"rule-only identifiers with no CLDR data file, localeRules "
          f"{sorted(set(rules.values())) or 'none'}")
    license_text = z.read("LICENSE").decode("utf-8")

    pinned_upstream = {up: sha for up, _local, sha in UCD_SOURCES}

    def upstream(relative):
        path = ucd_dir / relative
        if not path.exists():
            path = ucd_dir / Path(relative).name
        if not path.exists():
            raise Fail(f"upstream UCD file missing: {relative}")
        data = path.read_bytes()
        want = pinned_upstream.get(relative)
        if want is None:
            raise Fail(f"upstream UCD file has no pinned hash: {relative}")
        got = sha256_bytes(data)
        if got != want:
            raise Fail(f"upstream UCD file hash drift: {relative} "
                       f"({got[:16]} != pinned {want[:16]})")
        return data.decode("utf-8")

    general = merge_runs(parse_ucd_ranges(
        upstream("extracted/DerivedGeneralCategory.txt")))
    combining = [(a, b, v) for a, b, v in parse_ucd_ranges(
        upstream("extracted/DerivedCombiningClass.txt")) if v != "0"]
    decomp_lines = []
    for line in upstream("UnicodeData.txt").splitlines():
        fields = line.rstrip("\n").split(";")
        if len(fields) < 6 or not fields[5] or fields[5].startswith("<"):
            continue
        cps = [int(x, 16) for x in fields[5].split()]
        decomp_lines.append(f"{fields[0]} ; "
                            + " ".join(f"{c:04X}" for c in cps)
                            + f"  # {fields[1]}")
    exclusions = "".join(
        line + "\n" for line in upstream("CompositionExclusions.txt").splitlines()
        if line.split("#", 1)[0].strip())
    scripts = merge_runs(parse_ucd_ranges(upstream("Scripts.txt")))
    # PropList rows are `code range ; Property # comment`: there is no value
    # column, so membership is the property name and the minimized table
    # records the boolean explicitly.
    ws_rows = []
    for line in upstream("PropList.txt").splitlines():
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        fields = [f.strip() for f in line.split(";")]
        if len(fields) < 2 or fields[1] != "White_Space":
            continue
        lhs = fields[0]
        a, b = lhs.split("..", 1) if ".." in lhs else (lhs, lhs)
        ws_rows.append((int(a, 16), int(b, 16), "Yes"))
    whitespace = merge_runs(ws_rows)
    if not whitespace:
        raise Fail("PropList.txt carried no White_Space ranges")

    files = {}
    files["ucd-18.0.0-general-category.txt"] = format_table(
        [(a, b, c) for a, b, c in general if c != "Cn"],
        f"DerivedGeneralCategory, assigned code points only; upstream "
        f"{UCD_URL_PREFIX}extracted/DerivedGeneralCategory.txt")
    files["ucd-18.0.0-combining-class.txt"] = format_table(
        combining, f"DerivedCombiningClass, non-zero classes only; upstream "
        f"{UCD_URL_PREFIX}extracted/DerivedCombiningClass.txt")
    files["ucd-18.0.0-canonical-decomposition.txt"] = (
        f"# {INPUT_SCHEMA} minimized input\n"
        f"# UnicodeData field 5, canonical decompositions only\n"
        f"# {UCD_URL_PREFIX}UnicodeData.txt\n"
        f"# Unicode {UCD_VERSION}; terms: {UCD_TERMS_URL}\n"
        "# Columns: code point ; decomposition  (hex)\n"
        + "\n".join(decomp_lines) + "\n").encode("utf-8")
    files["ucd-18.0.0-composition-exclusions.txt"] = (
        f"# {INPUT_SCHEMA} minimized input\n"
        f"# CompositionExclusions (upstream comments kept verbatim)\n"
        f"# {UCD_URL_PREFIX}CompositionExclusions.txt\n"
        f"# Unicode {UCD_VERSION}; terms: {UCD_TERMS_URL}\n"
        + exclusions).encode("utf-8")
    files["ucd-18.0.0-scripts.txt"] = format_table(
        scripts, f"Scripts; {UCD_URL_PREFIX}Scripts.txt")
    files["ucd-18.0.0-white-space.txt"] = format_table(
        whitespace, f"PropList White_Space; {UCD_URL_PREFIX}PropList.txt")
    # Scripts.txt names scripts in long form ("Arabic"); the runtime and the
    # coverage contract speak ISO 15924 alpha-4 codes ("Arab"), so the alias
    # table is pinned next to it and the mapping stays auditable instead of
    # living in a hardcoded dict.
    aliases = []
    for line in upstream("PropertyValueAliases.txt").splitlines():
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        fields = [f.strip() for f in line.split(";")]
        if len(fields) < 3 or fields[0] != "sc":
            continue
        aliases.append(f"{fields[1]} ; {fields[2]}")
    if len(aliases) < 150:
        raise Fail(f"PropertyValueAliases.txt yielded only {len(aliases)} "
                   "script aliases")
    files["ucd-18.0.0-script-aliases.txt"] = (
        f"# {INPUT_SCHEMA} minimized input\n"
        f"# PropertyValueAliases sc lines: ISO 15924 alpha-4 ; script name\n"
        f"# {UCD_URL_PREFIX}PropertyValueAliases.txt\n"
        f"# Unicode {UCD_VERSION}; terms: {UCD_TERMS_URL}\n"
        + "".join(f"{line}\n" for line in aliases)).encode("utf-8")

    lines = ["locale\tmain\tauxiliary\tmain_sequences\tauxiliary_sequences"]
    for loc in sorted(rows):
        main = rows[loc].get("main") or {"code_points": [], "sequences": []}
        aux = rows[loc].get("auxiliary") or {"code_points": [], "sequences": []}
        lines.append(
            f"{loc}\t{encode_runs(main['code_points'])}\t"
            f"{encode_runs(aux['code_points'])}\t"
            f"{encode_sequences(main['sequences'])}\t"
            f"{encode_sequences(aux['sequences'])}")
    files["cldr-49-exemplars.tsv"] = (
        f"# {INPUT_SCHEMA} minimized input\n"
        f"# CLDR {CLDR_VERSION} common/main/*.xml exemplarCharacters "
        f"(main + auxiliary)\n# {CLDR_URL}\n"
        f"# {CLDR_LICENSE_ID}; see licenses/Unicode-3.0.txt\n"
        "# Columns: locale, main code points, auxiliary code points,\n"
        "# main sequences, auxiliary sequences. Code point columns are hex\n"
        "# first[-last] runs; sequence columns are ';'-joined multi-code-point\n"
        "# LDML {brace} exemplars (Adygei {гъ}, Dogri {क्ष}, Belarusian {а́}),\n"
        "# which are also flattened into the code point columns.\n"
        + "\n".join(lines) + "\n").encode("utf-8")

    plines = ["locale\tparent\tlocale_rules"]
    for loc in sorted(parents):
        plines.append(f"{loc}\t{parents[loc]}\t{rules.get(parents[loc], '')}")
    files["cldr-49-parents.tsv"] = (
        f"# {INPUT_SCHEMA} minimized input\n"
        f"# CLDR {CLDR_VERSION} supplementalData.xml parentLocales that apply "
        f"to all components\n# {CLDR_URL}\n# {CLDR_LICENSE_ID}\n"
        f"# rule-only identifiers a parentLocale row names but which have no\n"
        f"# CLDR data file of their own, so they are not CLDR-covered locales:\n"
        f"#   {', '.join(rule_only)}\n"
        + "\n".join(plines) + "\n").encode("utf-8")
    files["model-declaration-blink.json"] = (
        hf_snapshot.read_bytes().rstrip(b"\r\n") + b"\n")
    files["licenses/Unicode-3.0.txt"] = license_text.encode("utf-8")

    INPUT_DIR.mkdir(parents=True, exist_ok=True)
    (INPUT_DIR / "licenses").mkdir(parents=True, exist_ok=True)
    for name in INPUT_NAMES:
        path = INPUT_DIR / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(files[name])
        print(f"wrote {path.relative_to(REPO).as_posix()} "
              f"({len(files[name])} bytes)")

    hashes = {n: sha256_file(INPUT_DIR / n) for n in INPUT_NAMES}
    provenance = {
        "schema": INPUT_SCHEMA,
        "generator": "scripts/gen_language_coverage.py --extract",
        "inputs": hashes,
        "cldr": {
            "version": CLDR_VERSION,
            "artifact": CLDR_ARCHIVE,
            "url": CLDR_URL,
            "sha256": CLDR_SHA256,
            "bytes": CLDR_BYTES,
            "license": CLDR_LICENSE_ID,
            "license_file": "licenses/Unicode-3.0.txt",
            "upstream_files": ["common/main/*.xml",
                               "common/supplemental/supplementalData.xml",
                               "LICENSE"],
            "locales": len(rows),
            "parent_count": len(parents),
            "rule_only_parent_targets": rule_only,
        },
        "ucd": {
            "version": UCD_VERSION,
            "url_prefix": UCD_URL_PREFIX,
            "terms": UCD_TERMS_URL,
            "files": {local: upstream for upstream, local, _s in UCD_SOURCES},
            "upstream_sha256": {local: sha for _u, local, sha in UCD_SOURCES},
        },
        "model": {
            "repo": MODEL_REPO,
            "revision": MODEL_REVISION,
            "tensor_sha256": MODEL_TENSOR_SHA256,
            "license": MODEL_LICENSE_ID,
            "api_url": MODEL_API_URL,
            "artifact_url": MODEL_RESOLVE_URL,
            "file": "model-declaration-blink.json",
            "note": ("an HF API snapshot: a declaration of the languages the "
                     "artifact was trained on, never measured support"),
        },
        "fetch_recipe": list(FETCH_RECIPE),
    }
    data = json_bytes(provenance)
    PROVENANCE.write_bytes(data)
    print(f"wrote {PROVENANCE.relative_to(REPO).as_posix()} ({len(data)} bytes)")


# ---------------------------------------------------------------------------
# --verify: independent C++/JSON representation drift
# ---------------------------------------------------------------------------
def parse_emitted_hpp(path):
    text = path.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    count = re.search(r"kCldrLocaleCount = (\d+);", text)
    sets = re.search(r"kCldrEvidenceSetCount = (\d+);", text)
    sha = re.search(r'kCldrRegistrySha256 = "([0-9a-f]{64})"', text)
    rows = re.findall(r'^    \{"([a-z0-9-]+)", "[^"]*", (\d+), (\d+), (\d+), '
                      r'(\d+)\},$', text, re.M)
    if not (count and sets and sha):
        raise Fail("the generated header lost its identity constants")
    return int(count.group(1)), int(sets.group(1)), sha.group(1), rows


def verify(registry, registry_sha):
    problems = []
    targets = {
        OUT_JSON: json_bytes(registry),
        OUT_HPP: hpp_bytes(registry, registry_sha),
        OUT_INC: inc_bytes(registry),
    }
    for path, want in targets.items():
        rel = path.relative_to(REPO).as_posix()
        if not path.exists():
            problems.append(f"missing generated artifact: {rel}")
            continue
        have = path.read_bytes()
        if have == want:
            print(f"OK       {rel} ({len(have)} bytes)")
            continue
        problems.append(f"artifact drifted: {rel} have {sha256_bytes(have)[:16]} "
                        f"want {sha256_bytes(want)[:16]}")
    if problems:
        for problem in problems:
            print("FAIL     " + problem, file=sys.stderr)
        return 1

    locales, sets, sha, rows = parse_emitted_hpp(OUT_HPP)
    if locales != len(registry["locales"]) or sets != len(registry["evidence_sets"]):
        print("FAIL     header counts drifted from the registry", file=sys.stderr)
        return 1
    if sha != registry_sha:
        print("FAIL     the header binds a different registry hash", file=sys.stderr)
        return 1
    want_rows = [(r["tag"], r["evidence_set"] if r["evidence_set"] is not None
                  else 65535, r["main_count"], r["aux_count"], locale_mask(r))
                 for r in registry["locales"]]
    got_rows = [(r[0], int(r[1]), int(r[2]), int(r[3]), int(r[4])) for r in rows]
    if got_rows != want_rows:
        print("FAIL     header locale rows drifted from the registry", file=sys.stderr)
        return 1
    if not all(cumulative(mask) for _, _, _, _, mask in want_rows):
        print("FAIL     a generated evidence mask breaks the ladder", file=sys.stderr)
        return 1
    if ARTIFACT_HASHES.exists():
        record = json.loads(ARTIFACT_HASHES.read_text(encoding="utf-8"))
        if record.get("registry_sha256") != registry_sha:
            print("FAIL     the artifact hash record binds a different "
                  "registry", file=sys.stderr)
            return 1
        for entry in record["artifacts"]:
            path = REPO / entry["path"]
            if not path.exists():
                print(f"FAIL     pinned artifact missing: {entry['path']}",
                      file=sys.stderr)
                return 1
            digest = sha256_bytes(path.read_bytes())
            if digest != entry["sha256"]:
                print(f"FAIL     pinned artifact hash drift: {entry['path']} "
                      f"(have {digest[:16]}, want {entry['sha256'][:16]})",
                      file=sys.stderr)
                return 1
        print(f"OK       hashes {ARTIFACT_HASHES.relative_to(REPO).as_posix()} "
              f"matches the generated C++ artifacts")
    else:
        print("FAIL     missing artifact hash record: "
              f"{ARTIFACT_HASHES.relative_to(REPO).as_posix()} (run without "
              "--verify first)", file=sys.stderr)
        return 1
    # The .inc tier must agree with the registry row-for-row as well.
    inc_text = OUT_INC.read_bytes().replace(b"\r\n", b"\n").decode("utf-8")
    inc_tags = re.findall(r'^    "([a-z0-9-]+)",$', inc_text, re.M)
    if inc_tags != [r["tag"] for r in registry["locales"]]:
        print("FAIL     the generated CLDR universe drifted", file=sys.stderr)
        return 1
    print(f"OK       drift  {len(got_rows)} header rows and "
          f"{len(inc_tags)} universe tags match the registry, binding "
          f"{registry_sha[:16]}")
    # R4-11: with the .gitattributes -text pins in place the working tree must
    # carry the artifacts byte-exactly in LF. A CR byte here means the pin was
    # lost, which would make every future regeneration look like drift.
    for path in (OUT_HPP, OUT_INC):
        body = path.read_bytes()
        if b"\r" in body:
            print(f"FAIL     {path.relative_to(REPO).as_posix()} contains a CR "
                  "byte; the -text LF pin is missing or the file was rewritten",
                  file=sys.stderr)
            return 1
    print("OK       lf       both generated C++ artifacts are LF-only "
          "(.gitattributes -text pin in force)")
    # R4-16: the falsification harness runs here, on in-memory mutations only.
    try:
        print("OK       falsify  " + falsification_proofs(registry))
    except Fail as exc:
        print(f"FAIL     falsification: {exc}", file=sys.stderr)
        return 1
    summary = registry["summary"]
    print(f"OK       {SCHEMA_JSON}: {summary['locales']} locales, "
          f"{summary['evidence_sets']} evidence sets, "
          f"{len(json_bytes(registry))} bytes")
    return 0


# ---------------------------------------------------------------------------
def report(registry):
    summary = registry["summary"]
    caps = registry["caps"]
    print(f"schema          {registry['schema']}")
    print(f"locales         {summary['locales']}")
    print(f"evidence sets   {summary['evidence_sets']}")
    print(f"main exemplar   {summary['with_main_exemplar']} "
          f"(none {summary['without_main_exemplar']})")
    print(f"inherited main  {summary['inherited_main']}")
    print(f"not encodable   {summary['main_exemplar_not_encodable']}")
    print(f"no evidence     {summary['without_evidence']}")
    print(f"model rows      {summary['locales_with_model_declaration']} locales")
    with_ref = (summary["declared_model_languages"]
                - summary["model_languages_without_cldr_locale"]
                - summary["model_languages_below_model_declared"])
    print(f"model languages {summary['declared_model_languages']} declared, "
          f"{with_ref} reached model-declared")
    if registry["uncovered_model_languages"]:
        print("  no CLDR locale  "
              + ", ".join(registry["uncovered_model_languages"]))
    if registry["model_languages_below_model_declared"]:
        print("  below L3        "
              + ", ".join(registry["model_languages_below_model_declared"]))
    print(f"drift locales   {summary['drift_locales']}")
    print(f"json bytes      {len(json_bytes(registry))}")
    for rung in RUNGS:
        print(f"  {rung:15s} {summary['by_rung'][rung]}")
    print("caps")
    for key, value in caps.items():
        print(f"  {key:44s} {value}")
    for kind, entries in registry["drift"].items():
        if not entries:
            print(f"drift/{kind}: none")
            continue
        print(f"drift/{kind}: {len(entries)} locale(s)")
        for loc, detail in sorted(entries.items())[:10]:
            print(f"  {loc}: {detail}")
    print("self-tests")
    for note in registry["notes"]:
        print(f"  {note}")


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Regenerate Crow's pinned language-coverage base data.")
    parser.add_argument("--verify", action="store_true",
                        help="re-derive, compare bytes and representations; "
                             "write nothing")
    parser.add_argument("--extract", action="store_true",
                        help="rebuild the minimized inputs from the official "
                             "archives (one-time development step)")
    parser.add_argument("--report", action="store_true",
                        help="print the summary, drift register and "
                             "self-tests; write nothing")
    parser.add_argument("--cldr-zip", type=Path)
    parser.add_argument("--ucd-dir", type=Path)
    parser.add_argument("--hf-snapshot", type=Path)
    parser.add_argument("--out-json", type=Path,
                        help="write the registry elsewhere (diagnostics only)")
    parser.add_argument("--no-cpp", action="store_true",
                        help="skip the C++ artifacts")
    parser.add_argument("--record-authority-pins", action="store_true",
                        help="print the current U4a-data artifact digests as "
                             "ready-to-paste generator constants (development "
                             "step after a legitimate upstream rotation)")
    args = parser.parse_args(argv)

    if args.record_authority_pins:
        for path, constant in ((AUTHORITY_HPP, "AUTHORITY_HPP_SHA256"),
                               (AUTHORITY_PY, "AUTHORITY_PY_SHA256"),
                               (HEADER_CHECK_FIXTURE, "HEADER_CHECK_SHA256")):
            if not path.exists():
                print(f"missing {path}", file=sys.stderr)
                return 1
            data = path.read_bytes()
            crlf = data.count(b"\r")
            print(f'{constant} = "{sha256_bytes(data)}"  '
                  f'# {len(data)} B, {path.relative_to(REPO).as_posix()}'
                  + (f", WARNING {crlf} CR bytes" if crlf else ""))
        print("Paste these into the constants near the top of this file, then "
              "re-run --verify. Never edit a digest by hand.")
        return 0

    try:
        if args.extract:
            if not (args.cldr_zip and args.ucd_dir and args.hf_snapshot):
                print("--extract needs --cldr-zip, --ucd-dir and --hf-snapshot",
                      file=sys.stderr)
                return 2
            extract(args.cldr_zip, args.ucd_dir, args.hf_snapshot)
            return 0
        (rows, parents, engine_ucd, engine_shipped, lex_ucd, lex_shipped,
         scripts_by_cp, model_languages, provenance, notes, cpp_tables,
         engine_retained, lex_retained) = load_inputs()
        registry = build_registry(rows, parents, engine_ucd, engine_shipped,
                                  lex_ucd, lex_shipped, scripts_by_cp,
                                  model_languages, provenance, notes,
                                  cpp_tables, engine_retained, lex_retained)
        strict_checks(registry)
    except Fail as exc:
        print(f"coverage generation refused: {exc}", file=sys.stderr)
        return 1
    except (OSError, ValueError, json.JSONDecodeError) as exc:
        print(f"coverage generation failed on input: {type(exc).__name__}: {exc}",
              file=sys.stderr)
        return 1

    if args.out_json:
        args.out_json.write_bytes(json_bytes(registry))
        print(f"wrote {args.out_json}")
        return 0
    registry_sha = sha256_bytes(json_bytes(registry))
    if args.report:
        report(registry)
        return 0
    if args.verify:
        return verify(registry, registry_sha)

    OUT_JSON.parent.mkdir(parents=True, exist_ok=True)
    data = json_bytes(registry)
    OUT_JSON.write_bytes(data)
    print(f"wrote {OUT_JSON.relative_to(REPO).as_posix()} "
          f"({len(data)} bytes, sha256 {registry_sha})")
    if not args.no_cpp:
        OUT_HPP.parent.mkdir(parents=True, exist_ok=True)
        OUT_INC.parent.mkdir(parents=True, exist_ok=True)
        hpp = hpp_bytes(registry, registry_sha)
        inc = inc_bytes(registry)
        OUT_HPP.write_bytes(hpp)
        OUT_INC.write_bytes(inc)
        print(f"wrote {OUT_HPP.relative_to(REPO).as_posix()} ({len(hpp)} bytes)")
        print(f"wrote {OUT_INC.relative_to(REPO).as_posix()} ({len(inc)} bytes)")
        hashes = artifact_hashes_bytes(registry_sha, hpp, inc)
        ARTIFACT_HASHES.write_bytes(hashes)
        print(f"wrote {ARTIFACT_HASHES.relative_to(REPO).as_posix()} "
              f"({len(hashes)} bytes)")
    report(registry)
    return 0


if __name__ == "__main__":
    sys.exit(main())
