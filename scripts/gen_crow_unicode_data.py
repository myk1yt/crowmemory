#!/usr/bin/env python3
"""gen_crow_unicode_data.py - generate src/text/crow_unicode_data.hpp (U4a-data).

The U4a grapheme-cluster tokenizer works over base+combining/format-linked
clusters for spaceless scripts while keeping ASCII and spaced-script behavior
byte-identical.  This generator emits the Unicode property data that tokenizer
needs as one deterministic C++ header, from the pinned UCD 18.0.0 inputs in
native_tests/fixtures/universal/coverage_inputs:

  word-forming categories     kWordClassRanges (total coverage, explicit
                              Unassigned; WordClass = Letter/Number/Mark/
                              FormatLinked/Separator/Space)
  combining marks             kCombiningMarkRanges (General_Category M*)
  format-linked Cf policy     kFormatLinkedRanges (Crow policy, see below)
  Arabic policy overlay       kArabicPolicyRemovedRanges
  Turkish policy overlay      kTurkishLowerings + kTurkishFoldPairs
  Indic policy overlay        kIndicScriptRanges
  spaceless policy overlay    kSpacelessScriptRanges
  whitespace policy overlay   kWhitespaceRanges (UCD White_Space plus the
                              preserved CPython extras U+001C..U+001F)
  NFC metadata                kNonZeroCombiningClasses,
                              kCanonicalDecompositions (full form),
                              kPrimaryComposites, kCompositionExclusions

Policy authority, never silently replaced (plan v3 "policy overlay"): the
Arabic removal set, the Turkish U+0130 lowering, the spaceless blocks and the
whitespace extras are re-read from the shipped tables in src/text/crow_text.cpp
on every run and re-emitted verbatim, so a hand edit of the policy in either
file shows up as a verify failure instead of a silent rewrite.  The fold rule
(i + U+0307 collapses to i) and the format-linked Cf set are pinned here with
their rationale and asserted in the header.

Format-linked Cf policy (Crow policy, not a Unicode claim): U+200C ZWNJ and
U+200D ZWJ attach to the cluster on their left and pull the following base
into that cluster (goldens persian_zwnj_format_linked,
format_linked_cf_intact_subrun; fix-list-3 R3-02).  With no base to their
left (run start or right after a separator) they form no cluster and start
no token: a torn Cf, pinned by golden format_linked_cf_torn_no_match.  Every
other Cf code point keeps the shipped separator behavior, in particular
U+180E (R4-C6: a Cf format character, never admitted into a spaceless run).
No dictionary segmentation and no UAX #29 claim is made anywhere: the cluster
model is base + following combining marks + format-linked Cf only.

Sunuwar (R4-10): U+11BC0..U+11BE0 are General_Category=Lo in UCD 18.0.0 and
are emitted as assigned WordClass::Letter code points.  The shipped Unicode
14.0.0 tables treat them as unassigned, which is exactly the recorded drift.

Determinism: the outputs depend only on the pinned input files (verified by
SHA-256) and the policy rows in src/text/crow_text.cpp.  No timestamp, no
host locale, no Python Unicode database enters the emitted bytes; the host
oracle (CPython unicodedata/str) is used only by --verify to cross-check the
shipped tables against the Unicode 14.0.0 oracle they were generated from.

Two deterministic outputs from the same model:

  src/text/crow_unicode_data.hpp   C++20 header (schema crow-unicode-data/1)
  core/crow_unicode_data.py        Python twin (schema crow-unicode-data-py/1),
                                   the property source core/crow_text.py reads
                                   (U4a integration): word class,
                                   combining/format policy and NFC metadata
                                   as lookup data.  Simple lowercase stays the
                                   host str.lower policy of the interpreter
                                   running core/crow_text.py; agreement with
                                   the C++ Unicode 14.0.0 lowercase table is
                                   conditional on that interpreter's Unicode
                                   database being 14.0.0 (the pinned inputs
                                   carry no case mapping), not unconditional.

Commands:

  python scripts/gen_crow_unicode_data.py            # regenerate both outputs
  python scripts/gen_crow_unicode_data.py --verify   # pins, byte identity of
                                                     # both outputs, invariants,
                                                     # drift register
  python scripts/gen_crow_unicode_data.py --out X --out-py Y
                                                     # write both outputs
                                                     # elsewhere (double-run
                                                     # identity)

Exit codes: 0 success, 1 verification or generation failure, 2 usage.
"""
from __future__ import annotations

import argparse
import hashlib
import re
import sys
import unicodedata
from bisect import bisect_right
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
INPUT_DIR = REPO / "native_tests" / "fixtures" / "universal" / "coverage_inputs"
OUT_HPP = REPO / "src" / "text" / "crow_unicode_data.hpp"
OUT_PY = REPO / "core" / "crow_unicode_data.py"
SHIPPED_CPP = REPO / "src" / "text" / "crow_text.cpp"
PROVENANCE = INPUT_DIR / "PROVENANCE.json"

SCHEMA = "crow-unicode-data/1"
SCHEMA_PY = "crow-unicode-data-py/1"
UCD_VERSION = "18.0.0"
SHIPPED_UNICODE_VERSION = "14.0.0"
ORACLE_UNICODE_VERSION = "14.0.0"

# Pinned input versions and hashes (PROVENANCE.json "inputs", the UCD subset
# this generator consumes).  A changed byte must be re-pinned here on purpose.
PINNED_INPUTS = {
    "ucd-18.0.0-general-category.txt":
        "b8e446e912220d09cfc062454178dbcbb7dbd23699d16451cdcec4342019a5a8",
    "ucd-18.0.0-combining-class.txt":
        "e032d072eec46022747bd98ade763ca803c0df21ca14db59ea1df300c06e6a86",
    "ucd-18.0.0-canonical-decomposition.txt":
        "510ca042e0da2ec326a7ee40de1c7df4d71b0df9a40ff66ddcf0634c2d61870f",
    "ucd-18.0.0-composition-exclusions.txt":
        "0237f96633f0276440aa023ad2018a54473039234dfe7b7885c36451586f6270",
    "ucd-18.0.0-scripts.txt":
        "57c32b5a2e0a1957e14ba694044c9b623a54debc177feeed5f56256b6c0f8d60",
    "ucd-18.0.0-white-space.txt":
        "7965aae9d1e13bec6d819c3c7d7e26a59db0a435e9e5d777b4d8aa53bb77f8a1",
}
CONSUMED_INPUTS = tuple(sorted(PINNED_INPUTS))

# Crow policy pins (see the module docstring for rationale).  These are
# asserted against the policy authority in src/text/crow_text.cpp; a mismatch
# is a verify failure, never a silent edit.
FORMAT_LINKED_CPS = (0x200C, 0x200D)          # ZWNJ, ZWJ: cluster-linking Cf
EXPECTED_FORMAT_LINKED_RANGES = ((0x200C, 0x200D),)
EXPECTED_WHITESPACE_EXTRAS = ((0x001C, 0x001F),)  # CPython str.isspace extras
EXPECTED_ARABIC_REMOVED_RANGES = (
    (0x0640, 0x0640),
    (0x064B, 0x0650),
    (0x0652, 0x0652),
    (0x0656, 0x065F),
    (0x0670, 0x0670),
)
EXPECTED_TURKISH_LOWERING = (0x0130, (0x0069, 0x0307))  # U+0130 -> i + U+0307
EXPECTED_TURKISH_FOLD = (0x0069, 0x0307, 0x0069)        # i + U+0307 -> i
INDIC_SCRIPTS = ("Devanagari", "Bengali", "Gurmukhi", "Gujarati", "Oriya",
                 "Tamil", "Telugu", "Kannada", "Malayalam", "Sinhala")

SUNUWAR_LETTERS = (0x11BC0, 0x11BE0)  # R4-10: assigned letters in UCD 18.0.0
MAX_CODE_POINT = 0x10FFFF

# Canonical decomposition table shape, matching the shipped
# CanonicalDecomposition struct so a consumer can adopt either table as-is.
MAX_DECOMPOSITION_LEN = 4

WORD_CLASSES = ("Unassigned", "Letter", "Number", "Mark", "FormatLinked",
                "Separator", "Space")


class Fail(Exception):
    """A verification or generation failure."""


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    return sha256_bytes(path.read_bytes())


def merge_runs(pairs):
    """[(first, last), ...] -> maximal merged runs, sorted."""
    out = []
    for first, last in sorted(pairs):
        if first > last:
            raise Fail(f"empty range U+{first:04X}..U+{last:04X}")
        if out and first <= out[-1][1] + 1:
            out[-1][1] = max(out[-1][1], last)
        else:
            out.append([first, last])
    return [(a, b) for a, b in out]


def check_pins():
    for name, expected in PINNED_INPUTS.items():
        path = INPUT_DIR / name
        if not path.is_file():
            raise Fail(f"pinned input missing: {path}")
        actual = sha256_file(path)
        if actual != expected:
            raise Fail(f"pinned input hash mismatch for {name}: "
                       f"expected {expected}, got {actual}")
    return [f"{name}={digest[:16]}..." for name, digest in
            sorted(PINNED_INPUTS.items())]


def check_provenance_consistency():
    """The pins above must agree with PROVENANCE.json so the two cannot drift."""
    import json
    data = json.loads(PROVENANCE.read_text(encoding="utf-8"))
    recorded = data.get("inputs", {})
    for name, digest in PINNED_INPUTS.items():
        if recorded.get(name) != digest:
            raise Fail(f"PROVENANCE.json disagrees with the generator pin "
                       f"for {name}: {recorded.get(name)} != {digest}")
    ucd = data.get("ucd", {})
    if ucd.get("version") != UCD_VERSION:
        raise Fail(f"PROVENANCE.json UCD version {ucd.get('version')!r} "
                   f"!= {UCD_VERSION!r}")


# ---------------------------------------------------------------------------
# Pinned UCD 18.0.0 input parsers
# ---------------------------------------------------------------------------
def parse_range_rows(text, path_name):
    """'0041..005A; Lu' / '0100; Lu' rows -> [(first, last, value)]."""
    rows = []
    for lineno, line in enumerate(text.splitlines(), 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        code, _, value = line.partition(";")
        code = code.strip()
        value = value.strip()
        if not value:
            raise Fail(f"{path_name}:{lineno}: row without a value")
        if ".." in code:
            first_s, _, last_s = code.partition("..")
            first, last = int(first_s, 16), int(last_s, 16)
        else:
            first = last = int(code, 16)
        if first > last or last > MAX_CODE_POINT:
            raise Fail(f"{path_name}:{lineno}: bad range {code}")
        rows.append((first, last, value))
    if not rows:
        raise Fail(f"{path_name}: no rows")
    rows.sort()
    for (_, prev_last, _), (first, _, _) in zip(rows, rows[1:]):
        if first <= prev_last:
            raise Fail(f"{path_name}: overlapping input ranges")
    return rows


def load_pinned_inputs():
    out = {}
    for name in CONSUMED_INPUTS:
        out[name] = (INPUT_DIR / name).read_text(encoding="utf-8")
    return out


def parse_decompositions(text):
    """'00C0 ; 0041 0300  # name' rows -> {cp: [direct decomposition]}."""
    decomps = {}
    for lineno, line in enumerate(text.splitlines(), 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        lhs, _, rhs = line.partition(";")
        cp = int(lhs.strip(), 16)
        seq = [int(x, 16) for x in rhs.split()]
        if cp in decomps:
            raise Fail(f"canonical-decomposition:{lineno}: duplicate U+{cp:04X}")
        if not seq or len(seq) > 2:
            raise Fail(f"canonical-decomposition:{lineno}: direct mapping "
                       f"length {len(seq)} (expected 1 or 2)")
        decomps[cp] = seq
    if not decomps:
        raise Fail("canonical-decomposition: no rows")
    return decomps


def parse_exclusions(text):
    excluded = []
    for lineno, line in enumerate(text.splitlines(), 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        excluded.append(int(line, 16))
    if not excluded:
        raise Fail("composition-exclusions: no rows")
    return sorted(set(excluded))


# ---------------------------------------------------------------------------
# Shipped policy authority: src/text/crow_text.cpp tables
# ---------------------------------------------------------------------------
CPP_TABLE_RE = re.compile(
    r"constexpr\s+[\w:<>]+\s+(?P<name>k\w+)\s*\[\s*\]\s*=\s*\{(?P<body>.*?)\n\};",
    re.S)


def parse_cpp_tables(text):
    """Read the shipped Unicode/policy tables straight out of crow_text.cpp."""
    tables = {}
    for match in CPP_TABLE_RE.finditer(text):
        rows = []
        for tup in re.findall(r"\{[^{}]*(?:\{[^{}]*\}[^{}]*)?\}", match.group("body")):
            nums = [int(x, 16) if x.lower().startswith("0x") else int(x)
                    for x in re.findall(r"-?(?:0x[0-9A-Fa-f]+|\d+)", tup)]
            rows.append(tuple(nums))
        tables[match.group("name")] = rows
    return tables


def shipped_pair_table(tables, name):
    rows = tables.get(name) or []
    pairs = [(r[0], r[1]) for r in rows if len(r) >= 2]
    for first, last in pairs:
        if first > last:
            raise Fail(f"shipped {name}: empty range U+{first:04X}")
    return pairs


# ---------------------------------------------------------------------------
# Model build
# ---------------------------------------------------------------------------
def build_word_class_ranges(gc_rows, whitespace, format_linked):
    """Total coverage 0..0x10FFFF of the word-forming category model.

    Classification precedence: the whitespace policy set wins, then the
    format-linked Cf policy, then General_Category (M* marks, L* letters,
    N* numbers); P/S/Z/C fall to Separator and unassigned code points to the
    explicit Unassigned class.  The shipped tokenizer folds Unassigned into
    its separator set; splits_word() below reproduces that exactly.
    """
    gaps = []
    cursor = 0
    for first, last, _ in gc_rows:
        if first > cursor:
            gaps.append((cursor, first - 1, "Cn"))
        cursor = last + 1
    if cursor <= MAX_CODE_POINT:
        gaps.append((cursor, MAX_CODE_POINT, "Cn"))
    ordered = sorted([(a, b, v) for a, b, v in gc_rows] + gaps)

    def classify(cp, gc):
        if cp in whitespace:
            return "Space"
        if cp in format_linked:
            return "FormatLinked"
        if gc in ("Mn", "Mc", "Me"):
            return "Mark"
        if gc in ("Lu", "Ll", "Lt", "Lm", "Lo"):
            return "Letter"
        if gc in ("Nd", "Nl", "No"):
            return "Number"
        if gc == "Cn":
            return "Unassigned"
        return "Separator"

    spans = []
    for first, last, gc in ordered:
        cls = classify(first, gc)
        # classify() depends only on gc plus the two policy sets; the policy
        # sets are range sets, so a span crossing a policy boundary must be
        # split at every boundary inside it.
        bounds = {first, last + 1}
        for set_ in (whitespace, format_linked):
            for a, b in set_.runs:
                if first < a <= last:
                    bounds.add(a)
                if first <= b < last:
                    bounds.add(b + 1)
        points = sorted(b for b in bounds if first <= b <= last + 1)
        for lo, hi in zip(points, points[1:]):
            spans.append((lo, hi - 1, classify(lo, gc)))

    merged = []
    for first, last, cls in spans:
        if merged and merged[-1][2] == cls and merged[-1][1] + 1 == first:
            merged[-1][1] = last
        else:
            merged.append([first, last, cls])
    return [(a, b, c) for a, b, c in merged]


class RangeSet:
    """Sorted disjoint [first, last] runs plus set membership."""

    def __init__(self, pairs):
        self.runs = merge_runs(pairs)
        self.members = set()
        for first, last in self.runs:
            self.members.update(range(first, last + 1))

    def __contains__(self, cp):
        return cp in self.members


def expand_full_decompositions(direct):
    """Direct (field 5) mappings -> full canonical decompositions."""
    full = {}

    def expand(cp, stack):
        if cp in full:
            return full[cp]
        if cp in stack:
            raise Fail(f"canonical decomposition cycle at U+{cp:04X}")
        seq = direct.get(cp)
        if seq is None:
            return [cp]
        out = []
        for child in seq:
            out.extend(expand(child, stack | {cp}))
        if len(out) > MAX_DECOMPOSITION_LEN:
            raise Fail(f"full decomposition of U+{cp:04X} has {len(out)} "
                       f"code points (max {MAX_DECOMPOSITION_LEN})")
        return out

    for cp in sorted(direct):
        full[cp] = expand(cp, frozenset())
    return full


def derive_primary_composites(direct, combining, exclusions):
    """UAX #15 primary composites from the direct decomposition mapping.

    A primary composite has a canonical decomposition of exactly two code
    points [a, b] with a a starter (ccc 0), and the character is not fully
    composition excluded: not in CompositionExclusions.txt, not a singleton
    (length != 2 covers those) and not a non-starter decomposition (ccc(a) is
    checked).  On a pair collision the lowest code point wins, which is what
    the shipped table does as well.
    """
    composites = {}
    for cp in sorted(direct):
        seq = direct[cp]
        if len(seq) != 2:
            continue
        a, b = seq
        if cp in exclusions:
            continue
        if combining.get(a, 0) != 0:
            continue
        key = (a, b)
        if key not in composites or cp < composites[key]:
            composites[key] = cp
    return sorted((a, b, c) for (a, b), c in composites.items())


class Model:
    """Everything the header needs, built from the pinned inputs + authority."""

    def __init__(self):
        inputs = load_pinned_inputs()
        gc_rows = parse_range_rows(
            inputs["ucd-18.0.0-general-category.txt"], "general-category")
        ccc_rows = parse_range_rows(
            inputs["ucd-18.0.0-combining-class.txt"], "combining-class")
        ws_rows = parse_range_rows(
            inputs["ucd-18.0.0-white-space.txt"], "white-space")
        script_rows = parse_range_rows(
            inputs["ucd-18.0.0-scripts.txt"], "scripts")
        self.direct = parse_decompositions(
            inputs["ucd-18.0.0-canonical-decomposition.txt"])
        self.exclusions = parse_exclusions(
            inputs["ucd-18.0.0-composition-exclusions.txt"])

        self.gc_rows = gc_rows
        self.gc_map = {}
        for first, last, gc in gc_rows:
            for cp in range(first, last + 1):
                self.gc_map[cp] = gc

        self.combining = {}
        for first, last, value in ccc_rows:
            ccc = int(value)
            if not 0 < ccc <= 255:
                raise Fail(f"combining class out of range: {value}")
            for cp in range(first, last + 1):
                self.combining[cp] = ccc

        self.ucd_whitespace = RangeSet([(a, b) for a, b, _ in ws_rows])
        self.format_linked = RangeSet(list(FORMAT_LINKED_CPS and
                                           [(c, c) for c in FORMAT_LINKED_CPS]))
        self.script_rows = script_rows
        self.scripts_by_cp = {}
        for first, last, name in script_rows:
            for cp in range(first, last + 1):
                self.scripts_by_cp[cp] = name

        # Policy authority re-read from the shipped tables.
        shipped_text = SHIPPED_CPP.read_text(encoding="utf-8")
        self.shipped_tables = parse_cpp_tables(shipped_text)
        self.shipped_pairs = {
            name: shipped_pair_table(self.shipped_tables, name)
            for name in ("kWhitespaceRanges", "kMarkRanges", "kSeparatorRanges",
                         "kSpacelessBlocks", "kArabicRemovedMarks",
                         "kCasedRanges", "kCaseIgnorableRanges")
        }
        self.ship_sets = {
            name: RangeSet(pairs)
            for name, pairs in self.shipped_pairs.items()
        }
        self.ship_ws = shipped_pair_table(self.shipped_tables, "kWhitespaceRanges")
        self.ship_spaceless = shipped_pair_table(self.shipped_tables,
                                                 "kSpacelessBlocks")
        self.ship_arabic = shipped_pair_table(self.shipped_tables,
                                              "kArabicRemovedMarks")
        lower_multi = [(r[0], tuple(r[1:-1]), r[-1])
                       for r in self.shipped_tables.get("kLowerMulti", [])
                       if len(r) >= 3]

        # Whitespace policy: UCD White_Space plus the shipped extras, computed
        # from the authority and checked against the pinned expectation.
        ship_ws = RangeSet(self.ship_ws)
        extras = sorted(ship_ws.members - self.ucd_whitespace.members)
        extra_runs = merge_runs([(cp, cp) for cp in extras])
        if tuple(extra_runs) != EXPECTED_WHITESPACE_EXTRAS:
            raise Fail(f"whitespace policy extras {extra_runs} != pinned "
                       f"{EXPECTED_WHITESPACE_EXTRAS}")
        self.whitespace_extras = extra_runs
        self.whitespace = RangeSet(
            [(a, b) for a, b in self.ucd_whitespace.runs] + extra_runs)

        if tuple(self.ship_arabic) != EXPECTED_ARABIC_REMOVED_RANGES:
            raise Fail(f"shipped kArabicRemovedMarks {self.ship_arabic} != "
                       f"pinned {EXPECTED_ARABIC_REMOVED_RANGES}")
        if len(lower_multi) != 1 or \
                (lower_multi[0][0], lower_multi[0][1]) != \
                (EXPECTED_TURKISH_LOWERING[0],
                 tuple(EXPECTED_TURKISH_LOWERING[1])):
            raise Fail(f"shipped kLowerMulti {lower_multi} != pinned Turkish "
                       f"lowering {EXPECTED_TURKISH_LOWERING}")
        self.turkish_lowering = (lower_multi[0][0], list(lower_multi[0][1]),
                                 lower_multi[0][2])

        self.word_class_ranges = build_word_class_ranges(
            gc_rows, self.whitespace, self.format_linked)
        self._word_class_starts = [row[0] for row in self.word_class_ranges]
        self.mark_ranges = merge_runs(
            [(a, b) for a, b, gc in gc_rows if gc in ("Mn", "Mc", "Me")])
        self.indic_ranges = merge_runs(
            [(a, b) for a, b, name in script_rows if name in INDIC_SCRIPTS])
        if not self.indic_ranges:
            raise Fail("the Indic policy overlay produced no script ranges")
        # Emitted verbatim: the same rows, in the same order, as the policy
        # authority stores them (including touching runs).
        self.spaceless_ranges = sorted(self.ship_spaceless)
        for (_, prev_last), (first, _) in zip(self.spaceless_ranges,
                                              self.spaceless_ranges[1:]):
            if prev_last >= first:
                raise Fail("shipped kSpacelessBlocks rows overlap")
        self.spaceless_set = RangeSet(self.spaceless_ranges)

        self.full_decomps = expand_full_decompositions(self.direct)
        self.composites = derive_primary_composites(
            self.direct, self.combining, set(self.exclusions))
        self.ccc_entries = sorted(self.combining.items())

    def word_class(self, cp):
        if cp < 0 or cp > MAX_CODE_POINT:
            return "Unassigned"
        starts = self._word_class_starts
        index = bisect_right(starts, cp) - 1
        if index < 0:
            return "Unassigned"
        first, last, cls = self.word_class_ranges[index]
        return cls if first <= cp <= last else "Unassigned"

    def splits_word(self, cp):
        return self.word_class(cp) in ("Separator", "Unassigned")


def ascii_expected_class(cp):
    """The ASCII word-class policy, stated independently of any table.

    This function is the spec: the generated data must agree with it on all
    128 ASCII code points, and the shipped classifier must agree with it too
    (the verify pass compares all three).  Whitespace is exactly the CPython
    set (tab/newline/vertical tab/form feed/carriage return, the file and
    group separators U+001C..U+001F, and space), letters and digits form
    words, everything else separates.
    """
    if cp in (0x09, 0x0A, 0x0B, 0x0C, 0x0D) or 0x1C <= cp <= 0x20:
        return "Space"
    if 0x30 <= cp <= 0x39:
        return "Number"
    if 0x41 <= cp <= 0x5A or 0x61 <= cp <= 0x7A:
        return "Letter"
    return "Separator"


# ---------------------------------------------------------------------------
# Header emission (deterministic: sorted rows, fixed wrapping, no metadata
# that varies between runs)
# ---------------------------------------------------------------------------
def wrap_rows(rows, indent="    ", width=92):
    lines = []
    current = indent
    for row in rows:
        piece = row + ","
        if current.strip() and len(current) + 1 + len(piece) > width:
            lines.append(current.rstrip())
            current = indent + piece
        else:
            current = current + (" " if current.strip() else "") + piece
    if current.strip():
        lines.append(current.rstrip())
    return lines


def hex_cp(cp, width=4):
    return f"0x{cp:0{width}X}"


def emit_header(model: Model) -> str:
    lines = []
    add = lines.append

    add("#pragma once")
    add("")
    add("// ==== BEGIN GENERATED CROW UNICODE DATA (do not edit by hand) ====")
    add(f"// schema: {SCHEMA}")
    add("// generator: scripts/gen_crow_unicode_data.py (Python stdlib only)")
    add(f"// unicode-version: {UCD_VERSION}")
    add("// pinned inputs (SHA-256, native_tests/fixtures/universal/"
        "coverage_inputs):")
    for name in CONSUMED_INPUTS:
        add(f"//   {name}  {PINNED_INPUTS[name]}")
    add("// policy overlays (verbatim from the authority in "
        "src/text/crow_text.cpp):")
    add("//   kArabicPolicyRemovedRanges = kArabicRemovedMarks")
    add("//   kTurkishLowerings          = kLowerMulti (U+0130 -> i + U+0307)")
    add("//   kSpacelessScriptRanges     = kSpacelessBlocks")
    add("//   kWhitespaceRanges          = UCD White_Space + U+001C..U+001F")
    add("// policy pins (Crow policy, asserted below):")
    add("//   kFormatLinkedRanges        = U+200C..U+200D (ZWNJ/ZWJ)")
    add("//   kTurkishFoldPairs          = i + U+0307 -> i")
    add(f"//   kIndicScriptRanges         = UCD {UCD_VERSION} Script ranges "
        f"for {len(INDIC_SCRIPTS)} Indic scripts")
    add("// regeneration: python scripts/gen_crow_unicode_data.py")
    add("// verification: python scripts/gen_crow_unicode_data.py --verify")
    add("// python twin: core/crow_unicode_data.py (same generator, same pins)")
    add("//")
    add("// This header is data only.  It is consumed by the U4a grapheme-")
    add("// cluster tokenizer: base + following combining marks + format-")
    add("// linked Cf.  It makes no dictionary-segmentation claim and no")
    add("// UAX #29 claim.  ASCII and spaced-script classification is")
    add("// byte-identical to the shipped Unicode "
        f"{SHIPPED_UNICODE_VERSION} tables on every")
    add("// code point those tables assigned; the drift is confined to code")
    add("// points unassigned in "
        f"Unicode {SHIPPED_UNICODE_VERSION} (for example the Sunuwar letters")
    add("// U+11BC0..U+11BE0 of R4-10) and to the two format-linked Cf code")
    add("// points of the U4a policy.")
    add("// ==== END GENERATED HEADER PROLOGUE ====")
    add("")
    add("#include <array>")
    add("#include <cstddef>")
    add("#include <cstdint>")
    add("")
    add("namespace crow::text::unicode_data {")
    add("")
    add("// The word-forming category of every code point.  WordClass::Mark")
    add("// extends the run it belongs to and never starts one (the shipped")
    add("// kMarkRanges policy).  WordClass::FormatLinked is the Cf cluster")
    add("// policy: U+200C/U+200D attach to the cluster on their left and")
    add("// pull the following base into it; with no base to their left they")
    add("// form no cluster and start no token (torn Cf).  Every other Cf")
    add("// code point is a Separator, in particular U+180E (R4-C6).")
    add("// WordClass::Unassigned is the explicit unknown/unassigned class;")
    add("// splits_word() folds it into the separator side exactly like the")
    add(f"// shipped Unicode {SHIPPED_UNICODE_VERSION} tokenizer does.")
    add("enum class WordClass : std::uint8_t {")
    add("    Unassigned = 0,")
    add("    Letter = 1,")
    add("    Number = 2,")
    add("    Mark = 3,")
    add("    FormatLinked = 4,")
    add("    Separator = 5,")
    add("    Space = 6,")
    add("};")
    add("")
    add("// A closed code-point interval [first, last].")
    add("struct PairRange {")
    add("    std::uint32_t first;")
    add("    std::uint32_t last;")
    add("};")
    add("")
    add("// A closed interval carrying one word-forming category.")
    add("struct WordClassRange {")
    add("    std::uint32_t first;")
    add("    std::uint32_t last;")
    add("    WordClass word_class;")
    add("};")
    add("")
    add("// A code point with a non-zero Canonical_Combining_Class.")
    add("struct CombiningClass {")
    add("    std::uint32_t cp;")
    add("    std::uint8_t ccc;")
    add("};")
    add("")
    add("// A code point whose canonical decomposition differs from itself")
    add(f"// (full form; Hangul syllables decompose algorithmically).")
    add("struct CanonicalDecomposition {")
    add("    std::uint32_t cp;")
    add(f"    std::array<std::uint32_t, {MAX_DECOMPOSITION_LEN}> out;")
    add("    std::uint8_t count;")
    add("};")
    add("")
    add("// A primary composite: compose(first, second) == composite under NFC.")
    add("struct PrimaryComposite {")
    add("    std::uint32_t first;")
    add("    std::uint32_t second;")
    add("    std::uint32_t composite;")
    add("};")
    add("")
    add("// Turkish policy overlay: a lowering the simple mapping cannot")
    add("// express (U+0130 lowers to i + U+0307; see kTurkishFoldPairs).")
    add("struct TurkishLowering {")
    add("    std::uint32_t cp;")
    add("    std::array<std::uint32_t, 2> out;")
    add("    std::uint8_t count;")
    add("};")
    add("")
    add("// Turkish policy overlay: the lowered pair (first, second) folds to")
    add("// result inside lexical_code_points.  U+0131 dotless i is not in")
    add("// this table and stays a separate letter.")
    add("struct TurkishFold {")
    add("    std::uint32_t first;")
    add("    std::uint32_t second;")
    add("    std::uint32_t result;")
    add("};")
    add("")
    add("// ---- word-forming categories (total coverage of 0..0x10FFFF) ----")
    add("// Sunuwar U+11BC0..U+11BE0 (R4-10) is WordClass::Letter in here:")
    add("// UCD " + UCD_VERSION + " assigns them General_Category=Lo.")
    rows = []
    for first, last, cls in model.word_class_ranges:
        rows.append(f"{{{hex_cp(first)},{hex_cp(last)},WordClass::{cls}}}")
    add("constexpr WordClassRange kWordClassRanges[] = {")
    lines.extend(wrap_rows(rows))
    add("};")
    add("constexpr std::size_t kWordClassRanges_count = "
        "sizeof(kWordClassRanges) / sizeof(kWordClassRanges[0]);")
    add("")
    add("// ---- combining marks (General_Category M*) ----")
    add("constexpr PairRange kCombiningMarkRanges[] = {")
    lines.extend(wrap_rows([f"{{{hex_cp(a)},{hex_cp(b)}}}"
                            for a, b in model.mark_ranges]))
    add("};")
    add("constexpr std::size_t kCombiningMarkRanges_count = "
        "sizeof(kCombiningMarkRanges) / sizeof(kCombiningMarkRanges[0]);")
    add("")
    add("// ---- format-linked Cf policy ----")
    add("// ZWNJ U+200C and ZWJ U+200D attach to the cluster on their left and")
    add("// pull the following base into it (goldens persian_zwnj_format_linked,")
    add("// format_linked_cf_intact_subrun; fix-list-3 R3-02); with no base to")
    add("// their left they form no cluster and start no token (torn Cf, golden")
    add("// format_linked_cf_torn_no_match).  Every other Cf code point keeps")
    add("// the shipped separator behavior; U+180E is Cf and stays a separator")
    add("// (R4-C6).")
    add("constexpr PairRange kFormatLinkedRanges[] = {")
    lines.extend(wrap_rows([f"{{{hex_cp(a)},{hex_cp(b)}}}"
                            for a, b in EXPECTED_FORMAT_LINKED_RANGES]))
    add("};")
    add("constexpr std::size_t kFormatLinkedRanges_count = "
        "sizeof(kFormatLinkedRanges) / sizeof(kFormatLinkedRanges[0]);")
    add("")
    add("// ---- whitespace policy (UCD White_Space + preserved extras) ----")
    add("// U+001C..U+001F are not White_Space in the UCD but are whitespace")
    add("// to the shipped CPython str.isspace oracle; kept so ASCII and")
    add("// spaced-script behavior stays byte-identical.")
    add("constexpr PairRange kWhitespaceRanges[] = {")
    lines.extend(wrap_rows([f"{{{hex_cp(a)},{hex_cp(b)}}}"
                            for a, b in model.whitespace.runs]))
    add("};")
    add("constexpr std::size_t kWhitespaceRanges_count = "
        "sizeof(kWhitespaceRanges) / sizeof(kWhitespaceRanges[0]);")
    add("")
    add("// ---- Arabic policy overlay (verbatim kArabicRemovedMarks) ----")
    add("// tatweel and the short vowel marks carry no lexical identity and")
    add("// are removed before tokenizing; shadda, maddah, hamza and the")
    add("// Quranic signs are not in this table and stay distinguishing.")
    add("constexpr PairRange kArabicPolicyRemovedRanges[] = {")
    lines.extend(wrap_rows([f"{{{hex_cp(a)},{hex_cp(b)}}}"
                            for a, b in model.ship_arabic]))
    add("};")
    add("constexpr std::size_t kArabicPolicyRemovedRanges_count =")
    add("    sizeof(kArabicPolicyRemovedRanges) / "
        "sizeof(kArabicPolicyRemovedRanges[0]);")
    add("")
    add("// ---- Turkish policy overlay ----")
    cp, out, count = model.turkish_lowering
    add("constexpr TurkishLowering kTurkishLowerings[] = {")
    add(f"    {{{hex_cp(cp)}, {{{hex_cp(out[0])}, {hex_cp(out[1])}}}, "
        f"{count}}},")
    add("};")
    add("constexpr std::size_t kTurkishLowerings_count = "
        "sizeof(kTurkishLowerings) / sizeof(kTurkishLowerings[0]);")
    add("")
    add("constexpr TurkishFold kTurkishFoldPairs[] = {")
    a, b, r = EXPECTED_TURKISH_FOLD
    add(f"    {{{hex_cp(a)}, {hex_cp(b)}, {hex_cp(r)}}},")
    add("};")
    add("constexpr std::size_t kTurkishFoldPairs_count = "
        "sizeof(kTurkishFoldPairs) / sizeof(kTurkishFoldPairs[0]);")
    add("")
    add("// ---- Indic policy overlay ----")
    add("// Matras, anusvaras and viramas are WordClass::Mark and never start")
    add("// a word, so they join the run they belong to; no Indic script is")
    add("// in kSpacelessScriptRanges, so Indic text tokenizes as whole words")
    add("// rather than n-grams.  These are the UCD "
        + UCD_VERSION + " Script ranges of:")
    add("//   " + ", ".join(INDIC_SCRIPTS))
    add("constexpr PairRange kIndicScriptRanges[] = {")
    lines.extend(wrap_rows([f"{{{hex_cp(a)},{hex_cp(b)}}}"
                            for a, b in model.indic_ranges]))
    add("};")
    add("constexpr std::size_t kIndicScriptRanges_count = "
        "sizeof(kIndicScriptRanges) / sizeof(kIndicScriptRanges[0]);")
    add("")
    add("// ---- spaceless policy overlay (verbatim kSpacelessBlocks) ----")
    add("// Character unigrams plus adjacent bigrams, and only for these")
    add("// blocks.  The Mongolian selectors mirror kCombiningMarkRanges")
    add("// exactly: U+180E is Cf and must not be admitted into a run.")
    add("constexpr PairRange kSpacelessScriptRanges[] = {")
    lines.extend(wrap_rows([f"{{{hex_cp(a)},{hex_cp(b)}}}"
                            for a, b in model.spaceless_ranges]))
    add("};")
    add("constexpr std::size_t kSpacelessScriptRanges_count =")
    add("    sizeof(kSpacelessScriptRanges) / "
        "sizeof(kSpacelessScriptRanges[0]);")
    add("")
    add("// ---- NFC metadata ----")
    add("// Non-zero Canonical_Combining_Class values; everything else is 0.")
    add("constexpr CombiningClass kNonZeroCombiningClasses[] = {")
    lines.extend(wrap_rows([f"{{{hex_cp(cp)},{ccc}}}"
                            for cp, ccc in model.ccc_entries]))
    add("};")
    add("constexpr std::size_t kNonZeroCombiningClasses_count =")
    add("    sizeof(kNonZeroCombiningClasses) / "
        "sizeof(kNonZeroCombiningClasses[0]);")
    add("")
    add("// Full canonical decompositions (Hangul syllables decompose")
    add("// algorithmically and are not in this table).")
    add("constexpr CanonicalDecomposition kCanonicalDecompositions[] = {")
    rows = []
    for cp in sorted(model.full_decomps):
        seq = model.full_decomps[cp]
        body = ", ".join(hex_cp(x) for x in seq)
        rows.append(f"{{{hex_cp(cp)}, {{{body}}}, {len(seq)}}}")
    lines.extend(wrap_rows(rows))
    add("};")
    add("constexpr std::size_t kCanonicalDecompositions_count =")
    add("    sizeof(kCanonicalDecompositions) / "
        "sizeof(kCanonicalDecompositions[0]);")
    add("")
    add("// Primary composites, sorted by (first, second).")
    add("constexpr PrimaryComposite kPrimaryComposites[] = {")
    lines.extend(wrap_rows([f"{{{hex_cp(a)},{hex_cp(b)},{hex_cp(c)}}}"
                            for a, b, c in model.composites]))
    add("};")
    add("constexpr std::size_t kPrimaryComposites_count = "
        "sizeof(kPrimaryComposites) / sizeof(kPrimaryComposites[0]);")
    add("")
    add("// Composition exclusions (CompositionExclusions.txt rows).")
    add("constexpr std::uint32_t kCompositionExclusions[] = {")
    lines.extend(wrap_rows([hex_cp(cp) for cp in model.exclusions]))
    add("};")
    add("constexpr std::size_t kCompositionExclusions_count =")
    add("    sizeof(kCompositionExclusions) / "
        "sizeof(kCompositionExclusions[0]);")
    add("")
    add("// ---- mechanical assertions ----")
    add("namespace detail {")
    add("")
    add("template <typename T>")
    add("constexpr bool ranges_sorted_and_disjoint(const T* ranges, "
        "std::size_t count) noexcept {")
    add("    for (std::size_t i = 0; i < count; ++i) {")
    add("        if (ranges[i].first > ranges[i].last) {")
    add("            return false;")
    add("        }")
    add("        if (i > 0 && ranges[i - 1].last >= ranges[i].first) {")
    add("            return false;")
    add("        }")
    add("    }")
    add("    return true;")
    add("}")
    add("")
    add("constexpr bool word_class_covers_code_space(const WordClassRange* r,")
    add("                                             std::size_t n) noexcept {")
    add("    if (n == 0 || r[0].first != 0 || r[n - 1].last != 0x10FFFFu) {")
    add("        return false;")
    add("    }")
    add("    for (std::size_t i = 1; i < n; ++i) {")
    add("        if (r[i - 1].last + 1 != r[i].first) {")
    add("            return false;")
    add("        }")
    add("    }")
    add("    return true;")
    add("}")
    add("")
    add("template <typename T>")
    add("constexpr bool entries_sorted_by_cp(const T* entries, "
        "std::size_t count) noexcept {")
    add("    for (std::size_t i = 1; i < count; ++i) {")
    add("        if (entries[i - 1].cp >= entries[i].cp) {")
    add("            return false;")
    add("        }")
    add("    }")
    add("    return true;")
    add("}")
    add("")
    add("constexpr bool composites_sorted(const PrimaryComposite* entries,")
    add("                                 std::size_t count) noexcept {")
    add("    for (std::size_t i = 1; i < count; ++i) {")
    add("        if (entries[i - 1].first > entries[i].first ||")
    add("            (entries[i - 1].first == entries[i].first &&")
    add("             entries[i - 1].second >= entries[i].second)) {")
    add("            return false;")
    add("        }")
    add("    }")
    add("    return true;")
    add("}")
    add("")
    add("constexpr bool exclusions_sorted(const std::uint32_t* entries,")
    add("                                 std::size_t count) noexcept {")
    add("    for (std::size_t i = 1; i < count; ++i) {")
    add("        if (entries[i - 1] >= entries[i]) {")
    add("            return false;")
    add("        }")
    add("    }")
    add("    return true;")
    add("}")
    add("")
    add("// The ASCII word-class policy, asserted exhaustively below.")
    add("constexpr WordClass kAsciiExpectedWordClass[128] = {")
    rows = []
    for cp in range(128):
        rows.append(f"WordClass::{ascii_expected_class(cp)}")
    for chunk_start in range(0, 128, 8):
        chunk = rows[chunk_start:chunk_start + 8]
        add("    " + ", ".join(chunk) + ",")
    add("};")
    add("")
    add("constexpr const WordClassRange* find_word_class_range("
        "std::uint32_t cp) noexcept {")
    add("    std::size_t lo = 0;")
    add("    std::size_t hi = kWordClassRanges_count;")
    add("    while (lo < hi) {")
    add("        const std::size_t mid = lo + (hi - lo) / 2;")
    add("        if (cp < kWordClassRanges[mid].first) {")
    add("            hi = mid;")
    add("        } else if (cp > kWordClassRanges[mid].last) {")
    add("            lo = mid + 1;")
    add("        } else {")
    add("            return &kWordClassRanges[mid];")
    add("        }")
    add("    }")
    add("    return nullptr;")
    add("}")
    add("")
    add("constexpr bool in_pair_ranges(const PairRange* ranges, "
        "std::size_t count, std::uint32_t cp) noexcept {")
    add("    std::size_t lo = 0;")
    add("    std::size_t hi = count;")
    add("    while (lo < hi) {")
    add("        const std::size_t mid = lo + (hi - lo) / 2;")
    add("        if (cp < ranges[mid].first) {")
    add("            hi = mid;")
    add("        } else if (cp > ranges[mid].last) {")
    add("            lo = mid + 1;")
    add("        } else {")
    add("            return true;")
    add("        }")
    add("    }")
    add("    return false;")
    add("}")
    add("")
    add("}  // namespace detail")
    add("")
    add("// ---- lookup helpers ----")
    add("constexpr WordClass word_class(std::uint32_t cp) noexcept {")
    add("    const WordClassRange* range = detail::find_word_class_range(cp);")
    add("    return range == nullptr ? WordClass::Unassigned "
        ": range->word_class;")
    add("}")
    add("")
    add("// Letters, digits and marks take part in a word; marks extend a run")
    add("// and never start one (is_word_forming excludes them).")
    add("constexpr bool is_word_forming(std::uint32_t cp) noexcept {")
    add("    const WordClass wc = word_class(cp);")
    add("    return wc == WordClass::Letter || wc == WordClass::Number;")
    add("}")
    add("")
    add("constexpr bool is_combining_mark(std::uint32_t cp) noexcept {")
    add("    return word_class(cp) == WordClass::Mark;")
    add("}")
    add("")
    add("constexpr bool is_format_linked(std::uint32_t cp) noexcept {")
    add("    return word_class(cp) == WordClass::FormatLinked;")
    add("}")
    add("")
    add("constexpr bool is_whitespace(std::uint32_t cp) noexcept {")
    add("    return word_class(cp) == WordClass::Space;")
    add("}")
    add("")
    add("// The shipped tokenizer question: does this code point break a word?")
    add("// Separator and the explicit Unassigned class both break one.")
    add("constexpr bool splits_word(std::uint32_t cp) noexcept {")
    add("    const WordClass wc = word_class(cp);")
    add("    return wc == WordClass::Separator || wc == WordClass::Unassigned;")
    add("}")
    add("")
    add("constexpr bool is_arabic_policy_removed(std::uint32_t cp) noexcept {")
    add("    return detail::in_pair_ranges(kArabicPolicyRemovedRanges,")
    add("                                  kArabicPolicyRemovedRanges_count, cp);")
    add("}")
    add("")
    add("constexpr bool is_spaceless_script(std::uint32_t cp) noexcept {")
    add("    return detail::in_pair_ranges(kSpacelessScriptRanges,")
    add("                                  kSpacelessScriptRanges_count, cp);")
    add("}")
    add("")
    add("constexpr bool is_indic_script(std::uint32_t cp) noexcept {")
    add("    return detail::in_pair_ranges(kIndicScriptRanges,")
    add("                                  kIndicScriptRanges_count, cp);")
    add("}")
    add("")
    add("constexpr std::uint8_t combining_class(std::uint32_t cp) noexcept {")
    add("    std::size_t lo = 0;")
    add("    std::size_t hi = kNonZeroCombiningClasses_count;")
    add("    while (lo < hi) {")
    add("        const std::size_t mid = lo + (hi - lo) / 2;")
    add("        if (cp < kNonZeroCombiningClasses[mid].cp) {")
    add("            hi = mid;")
    add("        } else if (cp > kNonZeroCombiningClasses[mid].cp) {")
    add("            lo = mid + 1;")
    add("        } else {")
    add("            return kNonZeroCombiningClasses[mid].ccc;")
    add("        }")
    add("    }")
    add("    return 0;")
    add("}")
    add("")
    add("constexpr const CanonicalDecomposition* "
        "find_canonical_decomposition(std::uint32_t cp) noexcept {")
    add("    std::size_t lo = 0;")
    add("    std::size_t hi = kCanonicalDecompositions_count;")
    add("    while (lo < hi) {")
    add("        const std::size_t mid = lo + (hi - lo) / 2;")
    add("        if (cp < kCanonicalDecompositions[mid].cp) {")
    add("            hi = mid;")
    add("        } else if (cp > kCanonicalDecompositions[mid].cp) {")
    add("            lo = mid + 1;")
    add("        } else {")
    add("            return &kCanonicalDecompositions[mid];")
    add("        }")
    add("    }")
    add("    return nullptr;")
    add("}")
    add("")
    add("constexpr const PrimaryComposite* find_primary_composite(")
    add("    std::uint32_t first, std::uint32_t second) noexcept {")
    add("    std::size_t lo = 0;")
    add("    std::size_t hi = kPrimaryComposites_count;")
    add("    while (lo < hi) {")
    add("        const std::size_t mid = lo + (hi - lo) / 2;")
    add("        const PrimaryComposite& row = kPrimaryComposites[mid];")
    add("        if (first < row.first || (first == row.first && "
        "second < row.second)) {")
    add("            hi = mid;")
    add("        } else if (first > row.first || (first == row.first && "
        "second > row.second)) {")
    add("            lo = mid + 1;")
    add("        } else {")
    add("            return &row;")
    add("        }")
    add("    }")
    add("    return nullptr;")
    add("}")
    add("")
    add("constexpr bool is_composition_excluded(std::uint32_t cp) noexcept {")
    add("    std::size_t lo = 0;")
    add("    std::size_t hi = kCompositionExclusions_count;")
    add("    while (lo < hi) {")
    add("        const std::size_t mid = lo + (hi - lo) / 2;")
    add("        if (cp < kCompositionExclusions[mid]) {")
    add("            hi = mid;")
    add("        } else if (cp > kCompositionExclusions[mid]) {")
    add("            lo = mid + 1;")
    add("        } else {")
    add("            return true;")
    add("        }")
    add("    }")
    add("    return false;")
    add("}")
    add("")
    add("constexpr const TurkishLowering* find_turkish_lowering("
        "std::uint32_t cp) noexcept {")
    add("    for (std::size_t i = 0; i < kTurkishLowerings_count; ++i) {")
    add("        if (kTurkishLowerings[i].cp == cp) {")
    add("            return &kTurkishLowerings[i];")
    add("        }")
    add("    }")
    add("    return nullptr;")
    add("}")
    add("")
    add("constexpr const TurkishFold* find_turkish_fold(std::uint32_t first,")
    add("                                               std::uint32_t second)"
        " noexcept {")
    add("    for (std::size_t i = 0; i < kTurkishFoldPairs_count; ++i) {")
    add("        if (kTurkishFoldPairs[i].first == first &&")
    add("            kTurkishFoldPairs[i].second == second) {")
    add("            return &kTurkishFoldPairs[i];")
    add("        }")
    add("    }")
    add("    return nullptr;")
    add("}")
    add("")
    add("// ---- mechanical assertions ----")
    add("static_assert(detail::ranges_sorted_and_disjoint(kWordClassRanges, "
        "kWordClassRanges_count));")
    add("static_assert(detail::word_class_covers_code_space(kWordClassRanges, "
        "kWordClassRanges_count));")
    add("static_assert(detail::ranges_sorted_and_disjoint(kCombiningMarkRanges, "
        "kCombiningMarkRanges_count));")
    add("static_assert(detail::ranges_sorted_and_disjoint(kFormatLinkedRanges, "
        "kFormatLinkedRanges_count));")
    add("static_assert(detail::ranges_sorted_and_disjoint(kWhitespaceRanges, "
        "kWhitespaceRanges_count));")
    add("static_assert(detail::ranges_sorted_and_disjoint("
        "kArabicPolicyRemovedRanges, kArabicPolicyRemovedRanges_count));")
    add("static_assert(detail::ranges_sorted_and_disjoint(kIndicScriptRanges, "
        "kIndicScriptRanges_count));")
    add("static_assert(detail::ranges_sorted_and_disjoint("
        "kSpacelessScriptRanges, kSpacelessScriptRanges_count));")
    add("static_assert(detail::entries_sorted_by_cp(kNonZeroCombiningClasses, "
        "kNonZeroCombiningClasses_count));")
    add("static_assert(detail::entries_sorted_by_cp(kCanonicalDecompositions, "
        "kCanonicalDecompositions_count));")
    add("static_assert(detail::composites_sorted(kPrimaryComposites, "
        "kPrimaryComposites_count));")
    add("static_assert(detail::exclusions_sorted(kCompositionExclusions, "
        "kCompositionExclusions_count));")
    add("")
    add("// ASCII behaves exactly as the shipped classifier behaves.")
    add("constexpr bool ascii_word_classes_match_policy() noexcept {")
    add("    for (std::uint32_t cp = 0; cp < 128; ++cp) {")
    add("        if (word_class(cp) != detail::kAsciiExpectedWordClass[cp]) {")
    add("            return false;")
    add("        }")
    add("    }")
    add("    return true;")
    add("}")
    add("static_assert(ascii_word_classes_match_policy());")
    add("static_assert(word_class(0x0009u) == WordClass::Space);")
    add("static_assert(word_class(0x001Cu) == WordClass::Space);")
    add("static_assert(word_class(0x0020u) == WordClass::Space);")
    add("static_assert(word_class('A') == WordClass::Letter);")
    add("static_assert(word_class('z') == WordClass::Letter);")
    add("static_assert(word_class('0') == WordClass::Number);")
    add("static_assert(word_class('!') == WordClass::Separator);")
    add("static_assert(word_class(0x007Fu) == WordClass::Separator);")
    add("")
    add("// R4-10: the Sunuwar letters are assigned letters, not separators.")
    add("constexpr bool sunuwar_letters_assigned() noexcept {")
    add(f"    for (std::uint32_t cp = {hex_cp(SUNUWAR_LETTERS[0])}u;")
    add(f"         cp <= {hex_cp(SUNUWAR_LETTERS[1])}u; ++cp) {{")
    add("        if (word_class(cp) != WordClass::Letter) {")
    add("            return false;")
    add("        }")
    add("    }")
    add("    return true;")
    add("}")
    add("static_assert(sunuwar_letters_assigned());")
    add("")
    add("// Format-linked Cf policy: ZWNJ/ZWJ join clusters, U+180E does not.")
    add("static_assert(is_format_linked(0x200Cu));")
    add("static_assert(is_format_linked(0x200Du));")
    add("static_assert(!is_format_linked(0x180Eu));")
    add("static_assert(splits_word(0x180Eu));  // R4-C6")
    add("static_assert(splits_word(0x200Bu));  // ZWSP stays a separator")
    add("static_assert(splits_word(0x00ADu));  // soft hyphen stays a separator")
    add("")
    add("// Turkish policy overlay is present and complete.")
    add("static_assert(kTurkishLowerings_count == 1);")
    add("static_assert(kTurkishLowerings[0].cp == 0x0130u);")
    add("static_assert(kTurkishLowerings[0].out[0] == 0x0069u);")
    add("static_assert(kTurkishLowerings[0].out[1] == 0x0307u);")
    add("static_assert(kTurkishFoldPairs_count == 1);")
    add("static_assert(kTurkishFoldPairs[0].first == 0x0069u);")
    add("static_assert(kTurkishFoldPairs[0].second == 0x0307u);")
    add("static_assert(kTurkishFoldPairs[0].result == 0x0069u);")
    add("")
    add("// Arabic policy overlay is present and complete.")
    add("static_assert(kArabicPolicyRemovedRanges_count == 5);")
    add("static_assert(kArabicPolicyRemovedRanges[0].first == 0x0640u);")
    add("static_assert(kArabicPolicyRemovedRanges[4].last == 0x0670u);")
    add("static_assert(is_arabic_policy_removed(0x0640u));")
    add("static_assert(!is_arabic_policy_removed(0x0651u));  // shadda keeps")
    add("")
    add("// Marks extend a run and never start one (the M* policy).")
    add("static_assert(is_combining_mark(0x0300u));")
    add("static_assert(is_combining_mark(0x0903u));")
    add("static_assert(!is_combining_mark(0x0041u));")
    add("")
    add("// NFC metadata anchors.")
    add("static_assert(combining_class(0x0301u) == 230);")
    add("static_assert(combining_class(0x0041u) == 0);")
    add("static_assert(find_canonical_decomposition(0x00C0u) != nullptr);")
    add("static_assert(find_canonical_decomposition(0x0301u) == nullptr);")
    add("static_assert(find_primary_composite(0x0041u, 0x0301u) != nullptr);")
    add("static_assert(find_primary_composite(0x0041u, 0x0301u)->composite "
        "== 0x00C1u);")
    add("static_assert(is_composition_excluded(0x0958u));")
    add("static_assert(!is_composition_excluded(0x00C0u));")
    add("")
    add("}  // namespace crow::text::unicode_data")
    add("")
    add("// ==== END GENERATED CROW UNICODE DATA ====")
    return "\n".join(lines) + "\n"


def emit_core_py(model: Model) -> str:
    """core/crow_unicode_data.py: the Python twin of the C++ header.

    Same model, same rows, Python literals and bisect lookups, so
    core/crow_text.py can adopt pinned Unicode 18.0.0 properties instead of
    leaning on the host unicodedata module.  Data and lookups only: no
    tokenizer, no normalizer, no policy that the C++ header does not carry.
    """
    lines = []
    add = lines.append

    add('"""core/crow_unicode_data.py - generated Unicode 18.0.0 property data.')
    add("")
    add(f"schema: {SCHEMA_PY}")
    add("generator: scripts/gen_crow_unicode_data.py (Python stdlib only)")
    add(f"unicode-version: {UCD_VERSION}")
    add("Do not edit by hand.  Regenerate with:")
    add("    python scripts/gen_crow_unicode_data.py")
    add("Verify with:")
    add("    python scripts/gen_crow_unicode_data.py --verify")
    add("")
    add("The bounded property set core/crow_text.py needs for its tokenizer")
    add("and lexical normalization, pinned from the UCD 18.0.0 inputs in")
    add("native_tests/fixtures/universal/coverage_inputs (SHA-256 below):")
    add("word-forming categories (WORD_CLASS_RANGES, total coverage of")
    add("0..0x10FFFF with an explicit Unassigned class), combining marks, the")
    add("format-linked Cf policy (U+200C/U+200D attach to the cluster on")
    add("their left and pull the following base into it; with no base to")
    add("their left they form no cluster and start no token; every other Cf")
    add("stays a separator, U+180E in particular, R4-C6), the whitespace")
    add("policy (UCD White_Space plus the preserved U+001C..U+001F extras) and")
    add("the Arabic/Turkish/Indic/spaceless policy overlays, plus NFC")
    add("metadata (full canonical decompositions, non-zero combining classes,")
    add("primary composites, composition exclusions).  The overlays are")
    add("verbatim from the policy authority in src/text/crow_text.cpp.")
    add("")
    add("Scope: data only.  No dictionary-segmentation claim and no UAX #29")
    add("claim; the cluster model is base + following combining marks +")
    add("format-linked Cf.  Simple lowercase stays the host str.lower policy")
    add("of core/crow_text.py and is not fabricated here: the pinned minimized")
    add("inputs carry no case mapping.  Any lowercase agreement with the C++")
    add("Unicode 14.0.0 table is conditional on the interpreter running")
    add("core/crow_text.py (its Unicode database must be 14.0.0, as on the")
    add("pinned CPython 3.11.9 build), not unconditional.  Sunuwar")
    add("U+11BC0..U+11BE0 (R4-10) are assigned letters in this data.")
    add('"""')
    add("")
    add("from bisect import bisect_right")
    add("")
    add(f"SCHEMA = {SCHEMA_PY!r}")
    add("GENERATOR = \"scripts/gen_crow_unicode_data.py\"")
    add(f"UNICODE_VERSION = {UCD_VERSION!r}")
    add("INPUT_SHA256 = {")
    for name in CONSUMED_INPUTS:
        add(f"    {name!r}:")
        add(f"        {PINNED_INPUTS[name]!r},")
    add("}")
    add("")
    add("MAX_CODE_POINT = 0x10FFFF")
    add("")
    add("# The word-forming category of every code point.  Mark extends the run")
    add("# it belongs to and never starts one; FormatLinked is the Cf cluster")
    add("# policy; Unassigned is the explicit unknown/unassigned class and")
    add("# splits_word() folds it into the separator side exactly like the")
    add(f"# shipped Unicode {SHIPPED_UNICODE_VERSION} tokenizer does.")
    add("WORD_CLASSES = (")
    for cls in WORD_CLASSES:
        add(f"    {cls!r},")
    add(")")
    add("")
    add("# (first, last, WORD_CLASSES value), sorted, disjoint, total coverage.")
    add("WORD_CLASS_RANGES = (")
    rows = [f"({hex_cp(first)}, {hex_cp(last)}, {cls!r})"
            for first, last, cls in model.word_class_ranges]
    lines.extend(wrap_rows(rows))
    add(")")
    add("")
    add("# General_Category M* (Unicode 18.0.0).")
    add("COMBINING_MARK_RANGES = (")
    lines.extend(wrap_rows([f"({hex_cp(a)}, {hex_cp(b)})"
                            for a, b in model.mark_ranges]))
    add(")")
    add("")
    add("# Crow policy: ZWNJ U+200C and ZWJ U+200D attach to the cluster on")
    add("# their left and pull the following base into it (goldens")
    add("# persian_zwnj_format_linked, format_linked_cf_intact_subrun;")
    add("# fix-list-3 R3-02); with no base to their left they form no cluster")
    add("# and start no token (torn Cf, golden format_linked_cf_torn_no_match).")
    add("FORMAT_LINKED_RANGES = (")
    lines.extend(wrap_rows([f"({hex_cp(a)}, {hex_cp(b)})"
                            for a, b in EXPECTED_FORMAT_LINKED_RANGES]))
    add(")")
    add("")
    add("# UCD White_Space plus the preserved extras U+001C..U+001F (the CPython")
    add("# str.isspace oracle the shipped tables were generated from).")
    add("WHITESPACE_RANGES = (")
    lines.extend(wrap_rows([f"({hex_cp(a)}, {hex_cp(b)})"
                            for a, b in model.whitespace.runs]))
    add(")")
    add("")
    add("# Arabic policy overlay: removed before tokenizing (verbatim from")
    add("# kArabicRemovedMarks).  Shadda U+0651, maddah U+0653, the hamza marks")
    add("# and the Quranic signs are absent and stay distinguishing.")
    add("ARABIC_POLICY_REMOVED_RANGES = (")
    lines.extend(wrap_rows([f"({hex_cp(a)}, {hex_cp(b)})"
                            for a, b in model.ship_arabic]))
    add(")")
    add("")
    add("# Turkish policy overlay: U+0130 lowers to i + U+0307 and that pair")
    add("# folds back to a plain i; U+0131 dotless i stays a separate letter")
    add("# and U+00DF never becomes ss.")
    add("TURKISH_LOWERINGS = (")
    cp, out, _count = model.turkish_lowering
    add(f"    ({hex_cp(cp)}, ({hex_cp(out[0])}, {hex_cp(out[1])})),")
    add(")")
    add("TURKISH_FOLD_PAIRS = (")
    a, b, r = EXPECTED_TURKISH_FOLD
    add(f"    ({hex_cp(a)}, {hex_cp(b)}, {hex_cp(r)}),")
    add(")")
    add("")
    add("# Indic policy overlay: the UCD Scripts ranges of the Indic scripts")
    add("# whose marks join the run and never start a word (no Indic script is")
    add("# in SPACELESS_SCRIPT_RANGES).")
    add("INDIC_SCRIPT_RANGES = (")
    lines.extend(wrap_rows([f"({hex_cp(a)}, {hex_cp(b)})"
                            for a, b in model.indic_ranges]))
    add(")")
    add("")
    add("# Spaceless policy overlay, verbatim kSpacelessBlocks (touching runs")
    add("# kept): character unigrams plus adjacent bigrams, and only for these")
    add("# blocks.  U+180E is Cf and is not admitted into a run (R4-C6).")
    add("SPACELESS_SCRIPT_RANGES = (")
    lines.extend(wrap_rows([f"({hex_cp(a)}, {hex_cp(b)})"
                            for a, b in model.spaceless_ranges]))
    add(")")
    add("")
    add("# Non-zero Canonical_Combining_Class values; everything else is 0.")
    add("NON_ZERO_COMBINING_CLASSES = (")
    lines.extend(wrap_rows([f"({hex_cp(cp)}, {ccc})"
                            for cp, ccc in model.ccc_entries]))
    add(")")
    add("")
    add("# Full canonical decompositions (Hangul syllables decompose")
    add("# algorithmically and are not in this table).  Tuple bodies are")
    add("# emitted unconditionally: a singleton decomposition is a true")
    add("# one-element tuple, never a bare integer.")
    add("CANONICAL_DECOMPOSITIONS = (")
    rows = []
    for cp in sorted(model.full_decomps):
        seq = model.full_decomps[cp]
        body = ", ".join(hex_cp(x) for x in seq)
        if len(seq) == 1:
            body += ","
        rows.append(f"({hex_cp(cp)}, ({body}))")
    lines.extend(wrap_rows(rows))
    add(")")
    add("")
    add("# Primary composites, sorted by (first, second).")
    add("PRIMARY_COMPOSITES = (")
    lines.extend(wrap_rows([f"({hex_cp(a)}, {hex_cp(b)}, {hex_cp(c)})"
                            for a, b, c in model.composites]))
    add(")")
    add("")
    add("# Composition exclusions (CompositionExclusions.txt rows).")
    add("COMPOSITION_EXCLUSIONS = (")
    lines.extend(wrap_rows([hex_cp(cp) for cp in model.exclusions]))
    add(")")
    add("")
    add("_MAX_CODE_POINT = MAX_CODE_POINT")
    add("_WORD_CLASS_FIRSTS = tuple(row[0] for row in WORD_CLASS_RANGES)")
    add("_COMBINING_MARK_FIRSTS = tuple(first for first, _ in"
        " COMBINING_MARK_RANGES)")
    add("_FORMAT_LINKED_FIRSTS = tuple(first for first, _ in"
        " FORMAT_LINKED_RANGES)")
    add("_WHITESPACE_FIRSTS = tuple(first for first, _ in WHITESPACE_RANGES)")
    add("_ARABIC_REMOVED_FIRSTS = tuple(first for first, _ in"
        " ARABIC_POLICY_REMOVED_RANGES)")
    add("_INDIC_FIRSTS = tuple(first for first, _ in INDIC_SCRIPT_RANGES)")
    add("_SPACELESS_FIRSTS = tuple(first for first, _ in"
        " SPACELESS_SCRIPT_RANGES)")
    add("_COMBINING_CLASSES = dict(NON_ZERO_COMBINING_CLASSES)")
    add("_DECOMPOSITIONS = dict(CANONICAL_DECOMPOSITIONS)")
    add("_PRIMARY_COMPOSITES = {(a, b): c for a, b, c in PRIMARY_COMPOSITES}")
    add("_COMPOSITION_EXCLUSIONS = frozenset(COMPOSITION_EXCLUSIONS)")
    add("_TURKISH_LOWERINGS = {cp: out for cp, out in TURKISH_LOWERINGS}")
    add("_TURKISH_FOLDS = {(a, b): result for a, b, result in"
        " TURKISH_FOLD_PAIRS}")
    add("")
    add("")
    add("def _in_ranges(ranges, firsts, cp):")
    add("    \"\"\"Membership in a sorted, disjoint range tuple.\"\"\"")
    add("    index = bisect_right(firsts, cp) - 1")
    add("    return index >= 0 and cp <= ranges[index][1]")
    add("")
    add("")
    add("def word_class(cp):")
    add("    \"\"\"The word-forming category name; 'Unassigned' outside"
        " 0..0x10FFFF.\"\"\"")
    add("    if cp < 0 or cp > _MAX_CODE_POINT:")
    add("        return \"Unassigned\"")
    add("    index = bisect_right(_WORD_CLASS_FIRSTS, cp) - 1")
    add("    if index < 0:")
    add("        return \"Unassigned\"")
    add("    first, last, cls = WORD_CLASS_RANGES[index]")
    add("    return cls if first <= cp <= last else \"Unassigned\"")
    add("")
    add("")
    add("def is_word_forming(cp):")
    add("    \"\"\"Letters and digits form words; marks extend a run and never"
        " start one.\"\"\"")
    add("    return word_class(cp) in (\"Letter\", \"Number\")")
    add("")
    add("")
    add("def is_combining_mark(cp):")
    add("    return _in_ranges(COMBINING_MARK_RANGES, _COMBINING_MARK_FIRSTS,"
        " cp)")
    add("")
    add("")
    add("def is_format_linked(cp):")
    add("    return _in_ranges(FORMAT_LINKED_RANGES, _FORMAT_LINKED_FIRSTS,"
        " cp)")
    add("")
    add("")
    add("def is_whitespace(cp):")
    add("    return _in_ranges(WHITESPACE_RANGES, _WHITESPACE_FIRSTS, cp)")
    add("")
    add("")
    add("def splits_word(cp):")
    add("    \"\"\"The shipped tokenizer question: does this code point break"
        " a word?")
    add("    Separator and the explicit Unassigned class both break one.\"\"\"")
    add("    return word_class(cp) in (\"Separator\", \"Unassigned\")")
    add("")
    add("")
    add("def is_arabic_policy_removed(cp):")
    add("    return _in_ranges(ARABIC_POLICY_REMOVED_RANGES,"
        " _ARABIC_REMOVED_FIRSTS, cp)")
    add("")
    add("")
    add("def is_spaceless_script(cp):")
    add("    return _in_ranges(SPACELESS_SCRIPT_RANGES, _SPACELESS_FIRSTS,"
        " cp)")
    add("")
    add("")
    add("def is_indic_script(cp):")
    add("    return _in_ranges(INDIC_SCRIPT_RANGES, _INDIC_FIRSTS, cp)")
    add("")
    add("")
    add("def combining_class(cp):")
    add("    \"\"\"Canonical_Combining_Class; 0 when absent.\"\"\"")
    add("    return _COMBINING_CLASSES.get(cp, 0)")
    add("")
    add("")
    add("def canonical_decomposition(cp):")
    add("    \"\"\"Full canonical decomposition tuple, or None.\"\"\"")
    add("    return _DECOMPOSITIONS.get(cp)")
    add("")
    add("")
    add("def find_primary_composite(first, second):")
    add("    \"\"\"compose(first, second) under NFC, or None.\"\"\"")
    add("    return _PRIMARY_COMPOSITES.get((first, second))")
    add("")
    add("")
    add("def is_composition_excluded(cp):")
    add("    return cp in _COMPOSITION_EXCLUSIONS")
    add("")
    add("")
    add("def find_turkish_lowering(cp):")
    add("    \"\"\"Turkish policy lowering tuple, or None.\"\"\"")
    add("    return _TURKISH_LOWERINGS.get(cp)")
    add("")
    add("")
    add("def find_turkish_fold(first, second):")
    add("    \"\"\"Turkish fold result for a lowered pair, or None.\"\"\"")
    add("    return _TURKISH_FOLDS.get((first, second))")
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------------------
# Verification
# ---------------------------------------------------------------------------
def compress_ranges(cps):
    return merge_runs([(cp, cp) for cp in cps])


def fmt_ranges(runs, limit=8):
    shown = ", ".join(f"U+{a:04X}" if a == b else f"U+{a:04X}..U+{b:04X}"
                      for a, b in runs[:limit])
    if len(runs) > limit:
        shown += f", ... (+{len(runs) - limit} runs)"
    return shown


def in_pairs(runs, cp):
    for first, last in runs:
        if first <= cp <= last:
            return True
    return False


def shipped_role(model, cp):
    """The word-formation role the shipped tokenizer gives a code point.

    Faithful to the branch order of crow::text::tokenize: the ASCII alnum
    branch, then whitespace, then the spaceless blocks (that policy branch
    emits its own tokens), then the separator and mark tables.  Roles: Word
    (joins a word), Mark (extends, never starts), Space (ends the word, emits
    nothing), Break (ends the word), Spaceless (the preserved spaceless policy
    branch decides it, identically on both sides).
    """
    if cp in model.ship_sets["kWhitespaceRanges"].members:
        return "Space"
    if cp < 0x80:
        return "Word" if chr(cp).isalnum() else "Break"
    if cp in model.ship_sets["kSpacelessBlocks"].members:
        return "Spaceless"
    if cp in model.ship_sets["kMarkRanges"].members:
        return "Mark"
    if cp in model.ship_sets["kSeparatorRanges"].members:
        return "Break"
    return "Word"


def new_role(model, cp):
    """The same roles from the generated data, plus the U4a Format role."""
    if model.word_class(cp) == "Space":
        return "Space"
    if cp < 0x80:
        return "Word" if chr(cp).isalnum() else "Break"
    if cp in model.spaceless_set.members:
        return "Spaceless"
    wc = model.word_class(cp)
    return {"Mark": "Mark", "FormatLinked": "Format", "Letter": "Word",
            "Number": "Word", "Separator": "Break",
            "Unassigned": "Break"}[wc]


def run_verify(model: Model, header_text: str, core_text: str,
               out_path: Path, out_py_path: Path):
    report = []
    ok = lambda name, detail: report.append(f"[ok] {name}: {detail}")  # noqa: E731
    info = lambda name, detail: report.append(f"[info] {name}: {detail}")  # noqa: E731

    # 1. pins
    check_pins()
    check_provenance_consistency()
    ok("pins", f"{len(PINNED_INPUTS)}/{len(PINNED_INPUTS)} input SHA-256 match, "
               "PROVENANCE.json agrees")

    # 2. byte identity of the committed outputs
    if out_path.is_file():
        committed = out_path.read_bytes()
        if committed != header_text.encode("utf-8"):
            raise Fail(f"{out_path.name} differs from the regenerated header; "
                       "run the generator and review the diff")
        ok("regen", f"byte-identical to {out_path.name} "
                    f"(sha256 {sha256_bytes(committed)[:16]}...)")
    else:
        raise Fail(f"missing generated header: {out_path}")
    if out_py_path.is_file():
        committed_py = out_py_path.read_bytes()
        if committed_py != core_text.encode("utf-8"):
            raise Fail(f"{out_py_path.name} differs from the regenerated "
                       "Python twin; run the generator and review the diff")
        ok("regen-py", f"byte-identical to {out_py_path.name} "
                       f"(sha256 {sha256_bytes(committed_py)[:16]}...)")
    else:
        raise Fail(f"missing generated Python twin: {out_py_path}")

    # 3. invariants on the model (mirror the header static_asserts)
    tables = {
        "kCombiningMarkRanges": model.mark_ranges,
        "kFormatLinkedRanges": list(EXPECTED_FORMAT_LINKED_RANGES),
        "kWhitespaceRanges": model.whitespace.runs,
        "kArabicPolicyRemovedRanges": model.ship_arabic,
        "kIndicScriptRanges": model.indic_ranges,
    }
    for name, runs in tables.items():
        if merge_runs(runs) != [(a, b) for a, b in runs]:
            raise Fail(f"{name}: ranges are not maximal sorted disjoint runs")
    # kSpacelessScriptRanges is emitted verbatim (touching runs are kept) and
    # only has to be sorted and disjoint.
    for index, (first, last) in enumerate(model.spaceless_ranges):
        if first > last:
            raise Fail(f"kSpacelessScriptRanges[{index}]: empty range")
        if index and model.spaceless_ranges[index - 1][1] >= first:
            raise Fail(f"kSpacelessScriptRanges[{index}]: overlapping ranges")
    # kWordClassRanges is maximal per class: sorted, disjoint, and no two
    # touching runs share a class (touching runs of different classes are the
    # point of the table).
    wc_runs = model.word_class_ranges
    for index, (first, last, cls) in enumerate(wc_runs):
        if first > last:
            raise Fail(f"kWordClassRanges[{index}]: empty range")
        if index:
            prev_first, prev_last, prev_cls = wc_runs[index - 1]
            if prev_last >= first:
                raise Fail(f"kWordClassRanges[{index}]: overlapping ranges")
            if prev_cls == cls and prev_last + 1 == first:
                raise Fail(f"kWordClassRanges[{index}]: unmerged runs")
    ok("ranges", f"sorted and disjoint: kWordClassRanges, "
                 f"{', '.join(sorted(tables))}")

    coverage = model.word_class_ranges
    if coverage[0][0] != 0 or coverage[-1][1] != MAX_CODE_POINT:
        raise Fail("kWordClassRanges does not span 0..0x10FFFF")
    for (_, prev_last, _), (first, _, _) in zip(coverage, coverage[1:]):
        if prev_last + 1 != first:
            raise Fail(f"coverage gap after U+{prev_last:04X}")
    ok("coverage", f"kWordClassRanges covers 0..0x10FFFF in "
                   f"{len(coverage)} runs")

    for cp in range(SUNUWAR_LETTERS[0], SUNUWAR_LETTERS[1] + 1):
        if model.word_class(cp) != "Letter":
            raise Fail(f"Sunuwar U+{cp:04X} is {model.word_class(cp)}, "
                       "expected Letter")
    ok("sunuwar", f"U+{SUNUWAR_LETTERS[0]:04X}..U+{SUNUWAR_LETTERS[1]:04X} "
                  "are WordClass::Letter (R4-10)")

    for cp in range(128):
        if model.word_class(cp) != ascii_expected_class(cp):
            raise Fail(f"ASCII U+{cp:02X}: {model.word_class(cp)} != policy "
                       f"{ascii_expected_class(cp)}")
    ok("ascii-policy", "128/128 ASCII code points match the pinned policy")

    if tuple(model.whitespace_extras) != EXPECTED_WHITESPACE_EXTRAS:
        raise Fail("whitespace policy extras changed")
    if tuple(model.ship_arabic) != EXPECTED_ARABIC_REMOVED_RANGES:
        raise Fail("Arabic policy overlay changed")
    if model.turkish_lowering[0:2] != \
            (EXPECTED_TURKISH_LOWERING[0], list(EXPECTED_TURKISH_LOWERING[1])):
        raise Fail("Turkish policy overlay changed")
    ok("policy", "arabic/turkish/indic/spaceless/format-linked/whitespace "
                 "overlays match the authority and the pins")

    # 3b. tuple shape of the Python twin (R7-01): every decomposition row
    # must carry a real tuple body; a singleton is a one-element tuple, never
    # a bare integer.
    bad_singletons = re.findall(
        r"\((0x[0-9A-Fa-f]+), \((0x[0-9A-Fa-f]+)\)\)", core_text)
    if bad_singletons:
        raise Fail(f"python twin has {len(bad_singletons)} singleton "
                   f"decomposition rows without a tuple body: "
                   f"{bad_singletons[:4]}")
    singleton_rows = re.findall(
        r"\((0x[0-9A-Fa-f]+), \((0x[0-9A-Fa-f]+),\)\)", core_text)
    ok("tuple-shape", f"every decomposition row has a tuple body "
                      f"({len(singleton_rows)} singleton rows are "
                      "one-element tuples)")

    # 4. host-oracle cross-checks (Unicode 14.0.0 oracle only)
    oracle = unicodedata.unidata_version
    if oracle != ORACLE_UNICODE_VERSION:
        info("oracle", f"host unicodedata is {oracle}, shipped tables claim "
                       f"{ORACLE_UNICODE_VERSION}; oracle cross-checks skipped")
    else:
        verify_against_oracle(model, report)
        ok("oracle", "shipped tables reproduce the CPython "
                     f"{ORACLE_UNICODE_VERSION} oracle")

    # 5. drift register
    drift = build_drift_register(model)
    report.append("")
    report.append(f"== drift register (shipped Unicode "
                  f"{SHIPPED_UNICODE_VERSION} vs pinned UCD {UCD_VERSION}) ==")
    report.extend(drift["lines"])
    for line in drift["failures"]:
        raise Fail(line)

    return "\n".join(report)


def verify_against_oracle(model: Model, report):
    """Every shipped table against the Unicode 14.0.0 oracle it came from.

    A mismatch here is a hand edit of a shipped table (or an extraction bug),
    and is reported as drift rather than silently fixed.
    """
    info = lambda name, detail: report.append(f"[info] {name}: {detail}")  # noqa: E731

    # whitespace: str.isspace
    ship_ws = set()
    for a, b in model.ship_ws:
        ship_ws.update(range(a, b + 1))
    oracle_ws = {cp for cp in range(0x110000) if chr(cp).isspace()}
    if ship_ws != oracle_ws:
        raise Fail("shipped kWhitespaceRanges differs from the str.isspace "
                   f"oracle: extra={fmt_ranges(compress_ranges(ship_ws - oracle_ws))} "
                   f"missing={fmt_ranges(compress_ranges(oracle_ws - ship_ws))}")
    info("kWhitespaceRanges", "== str.isspace() oracle (exact)")

    # marks, separators: unicodedata.category
    oracle_gc = {}
    for cp in range(0x110000):
        gc = unicodedata.category(chr(cp))
        if gc != "Cn":
            oracle_gc[cp] = gc
    oracle_marks = {cp for cp, gc in oracle_gc.items()
                    if gc in ("Mn", "Mc", "Me")}
    ship_marks = set()
    for a, b in shipped_pair_table(model.shipped_tables, "kMarkRanges"):
        ship_marks.update(range(a, b + 1))
    if ship_marks != oracle_marks:
        raise Fail("shipped kMarkRanges differs from the Gc M* oracle: "
                   f"extra={fmt_ranges(compress_ranges(ship_marks - oracle_marks))} "
                   f"missing={fmt_ranges(compress_ranges(oracle_marks - ship_marks))}")
    info("kMarkRanges", "== General_Category M* oracle (exact)")

    # separators: P/S/Z/C/Cn minus whitespace, over the domain the tokenizer
    # actually consults.  The shipped table omits ASCII (the alnum branch
    # decides those) and the spaceless blocks (that branch runs first); a row
    # outside the consulted domain is unreachable and never entered the table.
    ship_spaceless = set()
    for a, b in shipped_pair_table(model.shipped_tables, "kSpacelessBlocks"):
        ship_spaceless.update(range(a, b + 1))
    oracle_split = {cp for cp, gc in oracle_gc.items()
                    if gc[0] in "PSZC"} | {cp for cp in range(0x110000)
                                            if cp not in oracle_gc}
    oracle_split -= oracle_ws
    oracle_split -= set(range(0x80))
    oracle_split -= set(range(0xD800, 0xE000))  # surrogates: never produced
    # by the UTF-8 decoder, unreachable to the tokenizer
    oracle_split -= ship_spaceless
    ship_split = set()
    for a, b in shipped_pair_table(model.shipped_tables, "kSeparatorRanges"):
        ship_split.update(range(a, b + 1))
    if ship_split != oracle_split:
        raise Fail("shipped kSeparatorRanges differs from the P/S/Z/C "
                   f"oracle: extra={fmt_ranges(compress_ranges(ship_split - oracle_split))} "
                   f"missing={fmt_ranges(compress_ranges(oracle_split - ship_split))}")
    info("kSeparatorRanges", "== P/S/Z/C/Cn minus whitespace/ASCII/spaceless "
                             "oracle over the consulted domain (exact)")

    # lowercase: str.lower
    ship_lower = {}
    for first, last, delta in model.shipped_tables["kLowerRanges"]:
        for cp in range(first, last + 1):
            ship_lower[cp] = [cp + delta]
    for cp, seq, count in [(r[0], list(r[1:-1]), r[-1])
                           for r in model.shipped_tables["kLowerMulti"]
                           if len(r) >= 3]:
        ship_lower[cp] = list(seq)[:count]
    oracle_lower = {}
    for cp in range(0x110000):
        out = [ord(c) for c in chr(cp).lower()]
        if out != [cp]:
            oracle_lower[cp] = out
    if ship_lower != oracle_lower:
        differing = [cp for cp in set(ship_lower) | set(oracle_lower)
                     if ship_lower.get(cp) != oracle_lower.get(cp)]
        raise Fail(f"shipped kLowerRanges/kLowerMulti differ from the "
                   f"str.lower oracle on {len(differing)} code points: "
                   f"{fmt_ranges(compress_ranges(differing))}")
    info("kLowerRanges+kLowerMulti", "== str.lower() oracle (exact on this "
                                     "interpreter; conditional on the host "
                                     "build's Unicode database being "
                                     f"{ORACLE_UNICODE_VERSION})")

    # combining classes: unicodedata.combining
    ship_ccc = dict((r[0], r[1]) for r in model.shipped_tables["kCombiningClasses"]
                    if len(r) >= 2)
    oracle_ccc = {cp: unicodedata.combining(chr(cp))
                  for cp in range(0x110000)
                  if unicodedata.combining(chr(cp))}
    if ship_ccc != oracle_ccc:
        differing = [cp for cp in set(ship_ccc) | set(oracle_ccc)
                     if ship_ccc.get(cp) != oracle_ccc.get(cp)]
        raise Fail(f"shipped kCombiningClasses differ from the "
                   f"unicodedata.combining oracle on {len(differing)} code "
                   f"points: {fmt_ranges(compress_ranges(differing))}")
    info("kCombiningClasses", "== unicodedata.combining oracle (exact)")

    # canonical decompositions (full form): recursive unicodedata
    def oracle_full(cp):
        out = []

        def expand(x):
            raw = unicodedata.decomposition(chr(x))
            if not raw or raw.startswith("<"):
                out.append(x)
                return
            for part in raw.split():
                expand(int(part, 16))

        expand(cp)
        return out

    ship_decomp = {}
    for row in model.shipped_tables["kCanonicalDecompositions"]:
        cp, seq, count = row[0], list(row[1:-1]), row[-1]
        ship_decomp[cp] = list(seq)[:count]
    bad = []
    for cp, seq in ship_decomp.items():
        if oracle_full(cp) != seq:
            bad.append(cp)
    oracle_decomp_cps = {cp for cp in range(0x110000)
                         if unicodedata.decomposition(chr(cp))
                         and not unicodedata.decomposition(chr(cp)).startswith("<")}
    if set(ship_decomp) != oracle_decomp_cps:
        raise Fail("shipped kCanonicalDecompositions membership differs from "
                   f"the oracle: extra={len(set(ship_decomp) - oracle_decomp_cps)} "
                   f"missing={len(oracle_decomp_cps - set(ship_decomp))}")
    if bad:
        raise Fail(f"shipped kCanonicalDecompositions differ from the oracle "
                   f"on {len(bad)} code points: {fmt_ranges(compress_ranges(bad))}")
    info("kCanonicalDecompositions", "== full canonical decomposition oracle "
                                     "(exact)")

    # primary composites: the derivation rule must reproduce the oracle rows
    ship_comps = [(r[0], r[1], r[2]) for r in model.shipped_tables["kPrimaryComposites"]
                  if len(r) == 3]
    oracle_direct = {}
    for cp in range(0x110000):
        raw = unicodedata.decomposition(chr(cp))
        if raw and not raw.startswith("<"):
            oracle_direct[cp] = [int(x, 16) for x in raw.split()]
    oracle_excluded = set()
    for cp, seq in oracle_direct.items():
        if len(seq) == 2 and unicodedata.combining(chr(seq[0])) == 0:
            if unicodedata.normalize("NFC", chr(seq[0]) + chr(seq[1])) != chr(cp):
                oracle_excluded.add(cp)
    derived = derive_primary_composites(oracle_direct, oracle_ccc, oracle_excluded)
    if derived != sorted(ship_comps):
        missing = sorted(set(ship_comps) - set(derived))
        extra = sorted(set(derived) - set(ship_comps))
        raise Fail("primary composite rule does not reproduce the shipped "
                   f"table: missing={missing[:4]} extra={extra[:4]} "
                   f"({len(missing)}/{len(extra)})")
    info("kPrimaryComposites", "derivation rule reproduces the shipped table "
                               f"({len(ship_comps)} rows, exact)")

    # the rule against the pinned UCD 18 rows on their 14-assigned overlap
    disagree = []
    for cp, seq in sorted(model.direct.items()):
        if len(seq) != 2:
            continue
        a, b = seq
        if any(x not in oracle_gc for x in (cp, a, b)):
            continue  # version drift domain, not a rule question
        if oracle_direct.get(cp) != seq:
            continue
        rule_says = cp in {c for _, _, c in model.composites} and \
            any(pa == a and pb == b for pa, pb, _ in model.composites)
        nfc_says = unicodedata.normalize("NFC", chr(a) + chr(b)) == chr(cp)
        if rule_says != nfc_says:
            disagree.append(cp)
    if disagree:
        raise Fail(f"primary composite rule disagrees with the NFC oracle on "
                   f"{len(disagree)} pinned rows: "
                   f"{fmt_ranges(compress_ranges(disagree))}")
    info("primary-composite-rule", "agrees with the NFC oracle on every "
                                   f"pinned 14-assigned overlap row")


def build_drift_register(model: Model):
    """Shipped Unicode 14.0.0 tables vs pinned UCD 18.0.0 data."""
    lines = []
    failures = []

    # classification drift (the behavior-relevant one): the word-formation
    # role of every code point, shipped tokenizer vs generated data.  The
    # surrogate range is unreachable (the UTF-8 decoder never produces it) and
    # neither tokenizer consults it; it is counted separately.
    changed = []
    for cp in range(0x110000):
        if 0xD800 <= cp <= 0xDFFF:
            continue
        old = shipped_role(model, cp)
        new = new_role(model, cp)
        if old != new:
            changed.append((cp, old, new))
    assigned14 = {cp for cp in range(0x110000)
                  if unicodedata.category(chr(cp)) != "Cn"} \
        if unicodedata.unidata_version == ORACLE_UNICODE_VERSION else None
    policy_cps = set(FORMAT_LINKED_CPS)
    new_assignments = []
    assigned_drift = []
    for cp, old, new in changed:
        if assigned14 is not None and cp in assigned14:
            assigned_drift.append((cp, old, new))
        else:
            new_assignments.append((cp, old, new))
    lines.append(f"[classification] role drift on code points: {len(changed)} "
                 "(surrogates U+D800..U+DFFF excluded as unreachable)")
    lines.append(f"  role-visible new assignments (unassigned in Unicode "
                 f"{SHIPPED_UNICODE_VERSION}): {len(new_assignments)} code points")
    lines.append(f"  assigned in Unicode {SHIPPED_UNICODE_VERSION} and "
                 f"changed: {len(assigned_drift)} code points")
    for cp, old, new in assigned_drift:
        tag = "policy (format-linked Cf)" if cp in policy_cps else "UNEXPECTED"
        lines.append(f"    U+{cp:04X} {old} -> {new} [{tag}]")
        if cp not in policy_cps:
            failures.append(
                f"classification drift on code point assigned in Unicode "
                f"{SHIPPED_UNICODE_VERSION} outside the format-linked policy: "
                f"U+{cp:04X} {old} -> {new}")

    # Unicode 18.0.0 additions census: every code point the pinned data
    # assigns that the Unicode 14.0.0 oracle did not (Sunuwar and the other
    # newer scripts live here, including code points inside the spaceless
    # policy blocks whose role does not change).
    if assigned14 is not None:
        additions = sorted(cp for cp in model.gc_map
                           if cp not in assigned14
                           and not 0xD800 <= cp <= 0xDFFF)
    else:
        additions = sorted(cp for cp, _, _ in new_assignments)
    by_script = {}
    for cp in additions:
        name = model.scripts_by_cp.get(cp, "Unknown")
        by_script.setdefault(name, []).append(cp)
    lines.append(f"[unicode-{UCD_VERSION} additions] {len(additions)} code "
                 f"points newly assigned since Unicode {SHIPPED_UNICODE_VERSION}, "
                 "by script:")
    for name in sorted(by_script, key=lambda n: (-len(by_script[n]), n)):
        cps = by_script[name]
        lines.append(f"    script {name}: {len(cps)} code points "
                     f"({fmt_ranges(compress_ranges(cps), limit=3)})")
    sunuwar = by_script.get("Sunuwar", [])
    if sunuwar:
        lines.append(f"  R4-10 Sunuwar: {len(sunuwar)} code points become "
                     f"assigned ({fmt_ranges(compress_ranges(sunuwar), limit=3)}); "
                     "U+11BC0..U+11BE0 are WordClass::Letter in the generated "
                     "data and suz-sunu/suz-sunu-np can form words under it "
                     "(integration is U4a, not this phase)")

    # ASCII must be untouched
    ascii_changed = [cp for cp, _, _ in changed if cp < 0x80]
    lines.append(f"[ascii] changed code points: {len(ascii_changed)}")
    if ascii_changed:
        failures.append(f"ASCII classification drift: {ascii_changed}")

    # per-table set drift
    def set_of(runs):
        out = set()
        for a, b in runs:
            out.update(range(a, b + 1))
        return out

    def report_set(name, old_runs, new_runs, old_total=None):
        old_set, new_set = set_of(old_runs), set_of(new_runs)
        added = new_set - old_set
        removed = old_set - new_set
        lines.append(f"[{name}] runs shipped={len(old_runs)} new={len(new_runs)}"
                     f" code points added={len(added)} removed={len(removed)}")
        if added:
            lines.append(f"    added: {fmt_ranges(compress_ranges(added))}")
        if removed:
            lines.append(f"    removed: {fmt_ranges(compress_ranges(removed))}")
        return added, removed

    report_set("kWhitespaceRanges", model.ship_ws, model.whitespace.runs)
    report_set("kMarkRanges",
               shipped_pair_table(model.shipped_tables, "kMarkRanges"),
               model.mark_ranges)
    ship_split = shipped_pair_table(model.shipped_tables, "kSeparatorRanges")
    ship_spaceless = set()
    for a, b in model.spaceless_ranges:
        ship_spaceless.update(range(a, b + 1))
    # Compare over the domain both sides answer: non-ASCII, non-whitespace and
    # outside the spaceless blocks (the shipped table only stores rows the
    # tokenizer consults).
    domain = set(range(0x80, 0x110000)) - model.whitespace.members \
        - ship_spaceless - set(range(0xD800, 0xE000))
    ship_split_d = {cp for cp in set_of(ship_split) if cp in domain}
    new_split_d = {cp for a, b, cls in model.word_class_ranges
                   if cls in ("Separator", "Unassigned")
                   for cp in range(a, b + 1) if cp in domain}
    added, removed = report_set(
        "kSeparatorRanges",
        merge_runs([(cp, cp) for cp in ship_split_d]),
        merge_runs([(cp, cp) for cp in new_split_d]))
    lines.append("    note: compared over the consulted domain (non-ASCII, "
                 "non-whitespace, non-spaceless); the delta includes the "
                 "format-linked Cf policy (U+200C/U+200D leave the separator "
                 f"set) and every new assignment of Unicode {UCD_VERSION}")

    ship_ccc = dict((r[0], r[1]) for r in model.shipped_tables["kCombiningClasses"]
                    if len(r) >= 2)
    changed_ccc = [cp for cp in set(ship_ccc) | set(model.combining)
                   if ship_ccc.get(cp, 0) != model.combining.get(cp, 0)]
    lines.append(f"[kCombiningClasses] entries shipped={len(ship_ccc)} "
                 f"new={len(model.combining)} changed code points="
                 f"{len(changed_ccc)}")
    if changed_ccc:
        lines.append(f"    changed: {fmt_ranges(compress_ranges(changed_ccc))}")

    ship_decomp = {}
    for row in model.shipped_tables["kCanonicalDecompositions"]:
        cp, seq, count = row[0], list(row[1:-1]), row[-1]
        ship_decomp[cp] = list(seq)[:count]
    decomp_changed = [cp for cp in set(ship_decomp) | set(model.full_decomps)
                      if ship_decomp.get(cp) != model.full_decomps.get(cp)]
    lines.append(f"[kCanonicalDecompositions] entries shipped="
                 f"{len(ship_decomp)} new={len(model.full_decomps)} "
                 f"changed code points={len(decomp_changed)}")
    if decomp_changed:
        lines.append(f"    changed: {fmt_ranges(compress_ranges(decomp_changed))}")

    ship_comps = set((r[0], r[1], r[2]) for r in
                     model.shipped_tables["kPrimaryComposites"] if len(r) == 3)
    new_comps = set(model.composites)
    comp_added = sorted(new_comps - ship_comps)
    comp_removed = sorted(ship_comps - new_comps)
    lines.append(f"[kPrimaryComposites] rows shipped={len(ship_comps)} "
                 f"new={len(new_comps)} added={len(comp_added)} "
                 f"removed={len(comp_removed)}")
    if comp_added:
        lines.append(f"    added pairs: "
                     f"{[(hex(a), hex(b), hex(c)) for a, b, c in comp_added[:6]]}"
                     + (f" ... (+{len(comp_added) - 6})" if len(comp_added) > 6 else ""))
    if comp_removed:
        lines.append(f"    removed pairs: "
                     f"{[(hex(a), hex(b), hex(c)) for a, b, c in comp_removed[:6]]}"
                     + (f" ... (+{len(comp_removed) - 6})" if len(comp_removed) > 6 else ""))

    # policy tables: identical by construction, still stated
    lines.append(f"[kSpacelessScriptRanges] == shipped kSpacelessBlocks "
                 f"({len(model.spaceless_ranges)} runs, policy preserved)")
    lines.append(f"[kArabicPolicyRemovedRanges] == shipped kArabicRemovedMarks "
                 f"({len(model.ship_arabic)} runs, policy preserved)")
    lines.append(f"[kTurkishLowerings/kTurkishFoldPairs] == shipped policy "
                 "(U+0130 -> i + U+0307, fold i + U+0307 -> i, preserved)")

    # tables that the pinned inputs cannot cross-check
    ship_cased = shipped_pair_table(model.shipped_tables, "kCasedRanges")
    ship_ignorable = shipped_pair_table(model.shipped_tables,
                                        "kCaseIgnorableRanges")
    lines.append(f"[kCasedRanges/kCaseIgnorableRanges] shipped runs="
                 f"{len(ship_cased)}/{len(ship_ignorable)}; UCD cross-check "
                 "needs DerivedCoreProperties.txt (Cased, Case_Ignorable) which "
                 "the pinned minimized inputs do not carry; necessary-condition "
                 "checks only")
    gc_map = model.gc_map
    cased_members = model.ship_sets["kCasedRanges"].members
    ignorable_members = model.ship_sets["kCaseIgnorableRanges"].members
    missing_cased = [cp for cp, gc in gc_map.items()
                     if gc in ("Lu", "Ll") and cp not in cased_members]
    if missing_cased:
        lines.append(f"    kCasedRanges missing assigned Lu/Ll: "
                     f"{fmt_ranges(compress_ranges(missing_cased))}")
        if assigned14 is not None:
            unexpected = [cp for cp in missing_cased if cp in assigned14]
            if unexpected:
                failures.append(
                    f"kCasedRanges misses code points assigned in Unicode "
                    f"{SHIPPED_UNICODE_VERSION}: "
                    f"{fmt_ranges(compress_ranges(unexpected))}")
    missing_ignorable = [cp for cp, gc in gc_map.items()
                         if gc in ("Mn", "Me", "Cf")
                         and cp not in ignorable_members]
    if missing_ignorable:
        lines.append(f"    kCaseIgnorableRanges missing assigned Mn/Me/Cf: "
                     f"{fmt_ranges(compress_ranges(missing_ignorable))}")
        if assigned14 is not None:
            unexpected = [cp for cp in missing_ignorable if cp in assigned14]
            if unexpected:
                failures.append(
                    f"kCaseIgnorableRanges misses code points assigned in "
                    f"Unicode {SHIPPED_UNICODE_VERSION}: "
                    f"{fmt_ranges(compress_ranges(unexpected))}")
    if not missing_cased and not missing_ignorable:
        lines.append("    necessary conditions hold (Lu/Ll subset of Cased, "
                     "Mn/Me/Cf subset of Case_Ignorable)")
    lines.append(f"[kLowerRanges/kLowerMulti] UCD cross-check unavailable: the "
                 "pinned minimized inputs carry no case mapping (full "
                 "UnicodeData.txt field 13); the Unicode "
                 f"{ORACLE_UNICODE_VERSION} oracle check above covers them")

    return {"lines": lines, "failures": failures}


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------
def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Generate src/text/crow_unicode_data.hpp from the pinned "
                    "UCD 18.0.0 inputs (U4a-data).")
    parser.add_argument("--verify", action="store_true",
                        help="check input pins, byte identity of the generated "
                             "header, table invariants and the drift register")
    parser.add_argument("--out", type=Path, default=OUT_HPP,
                        help="C++ header output path (default: %(default)s)")
    parser.add_argument("--out-py", type=Path, default=OUT_PY,
                        help="Python twin output path (default: %(default)s)")
    args = parser.parse_args(argv)

    try:
        check_pins()
        check_provenance_consistency()
        model = Model()
        header_text = emit_header(model)
        core_text = emit_core_py(model)
    except Fail as exc:
        print(f"gen_crow_unicode_data: FAIL: {exc}", file=sys.stderr)
        return 1

    if args.verify:
        try:
            report = run_verify(model, header_text, core_text,
                                args.out, args.out_py)
        except Fail as exc:
            print(f"gen_crow_unicode_data: verify FAIL: {exc}", file=sys.stderr)
            return 1
        print(report)
        counts = {
            "kWordClassRanges": len(model.word_class_ranges),
            "kCombiningMarkRanges": len(model.mark_ranges),
            "kFormatLinkedRanges": len(EXPECTED_FORMAT_LINKED_RANGES),
            "kWhitespaceRanges": len(model.whitespace.runs),
            "kArabicPolicyRemovedRanges": len(model.ship_arabic),
            "kTurkishLowerings": 1,
            "kTurkishFoldPairs": 1,
            "kIndicScriptRanges": len(model.indic_ranges),
            "kSpacelessScriptRanges": len(model.spaceless_ranges),
            "kNonZeroCombiningClasses": len(model.ccc_entries),
            "kCanonicalDecompositions": len(model.full_decomps),
            "kPrimaryComposites": len(model.composites),
            "kCompositionExclusions": len(model.exclusions),
        }
        print("")
        print("== table counts ==")
        for name, count in counts.items():
            print(f"  {name}: {count} rows")
        print(f"  header bytes: {len(header_text.encode('utf-8'))}")
        print(f"  header sha256: {sha256_bytes(header_text.encode('utf-8'))}")
        print(f"  python twin bytes: {len(core_text.encode('utf-8'))}")
        print(f"  python twin sha256: "
              f"{sha256_bytes(core_text.encode('utf-8'))}")
        print("verify PASS")
        return 0

    args.out.write_bytes(header_text.encode("utf-8"))
    args.out_py.write_bytes(core_text.encode("utf-8"))
    print(f"gen_crow_unicode_data: wrote {args.out} "
          f"({len(header_text.encode('utf-8'))} bytes)")
    print(f"gen_crow_unicode_data: wrote {args.out_py} "
          f"({len(core_text.encode('utf-8'))} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
