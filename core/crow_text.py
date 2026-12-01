"""crow_text.py - shared text utilities for Crow Memory v2 (contract S5).

Stdlib only (os, re, math, functools) plus the generated UCD 18.0.0 property
tables of core/crow_unicode_data.py, the deterministic Python twin of
src/text/crow_unicode_data.hpp. No hand-maintained Unicode range lives here
anymore: the whitespace, word-formation, mark, format-linked Cf, Arabic
removal, spaceless-script and NFC (decomposition, combining class, primary
composite, composition exclusion) answers all come from the pinned generated
data. Simple lowercase deliberately stays the host str.lower policy: the
minimized pinned UCD inputs carry no case-mapping column, so a generated
lowercase table would have to be fabricated (named limitation C10 of the
U4a-data unit). The C++ twin uses the Unicode 14 lowercase table captured
from the CPython 3.11.9 oracle, so the byte parity between the two is
INTERPRETER-CONDITIONAL: it holds on a CPython whose unicodedata is Unicode
14.0.0 (3.10..3.12; the oracle pinned for this session is 3.11.9). On a
newer interpreter, post-14 cased letters carry lowercase mappings the pinned
table does not have and the two authorities diverge for those code points.

- _smart_truncate(text, limit=None) : env CROW_HINT_MAX_CHARS aware cut at
  sentence/space boundary (default 500, floor 450).
- _normalize(text) : the one lexical normalization — Unicode NFC, simple
  lowercase (not casefold), the Turkish U+0130 fold and the Arabic mark
  policy. Byte-level text is never rewritten, only the token stream is
  normalized, and it is normalized here so every comparison agrees.
- _tokenize(text) : the U4a grapheme-cluster tokenizer. A maximal run of
  letters, digits, combining marks and the linked Cf (U+200C ZWNJ, U+200D
  ZWJ) is one word, whatever the script, so "café" is one word and a matra
  or a vowel mark joins the word it belongs to. A linked Cf inside a word
  also publishes the cluster sub-runs it splits, the Cf staying glued to
  the cluster it terminates: an intact sub-run of a row word matches, and a
  sub-run torn off inside a cluster (ZWNJ without its left base) produces a
  different token and can never fabricate a match. Every other Cf code
  point - the Mongolian vowel separator U+180E above all - stays a
  separator (R4-C6). Scripts written without inter-word spaces (Hangul,
  CJK, kana, Thai, Lao, Khmer, Myanmar, Tibetan, traditional Mongolian,
  ...) become grapheme-cluster unigrams plus adjacent cluster bigrams: the
  unit is one base with the marks and trailing Cf links that join it, so a
  base+combining cluster is never cut in half. The ASCII and spaced-script
  token bytes are identical to the v2 tokenizer; the cluster merging and
  the Cf sub-runs are the deliberate v3 delta. No dictionary segmentation
  and no UAX #29 claim: the cluster model is base + combining marks + the
  two linked Cf code points.
- token_cosine(a_tokens, b_tokens) : cosine similarity over frequency vectors.
"""

import math
import os
import re
from functools import lru_cache

try:
    import crow_unicode_data as cud
except ImportError:  # package-relative import (core.crow_unicode_data)
    from . import crow_unicode_data as cud

HINT_MAX_CHARS_DEFAULT = 500
HINT_MAX_CHARS_FLOOR = 450

# Sentence terminators (ASCII + CJK full-width).
_SENT_END_RE = re.compile(r"[.!?。！？\n]")

# The Arabic mark policy of the lexical contract, read from the generated
# overlay (verbatim kArabicRemovedMarks): tatweel and the vowel marks carry no
# lexical identity. Shadda U+0651, maddah U+0653, the hamza marks U+0654/
# U+0655, the Quranic annotation signs and every Arabic Extended-A mark are
# absent, so they keep two otherwise identical words apart.
_in_removed_mark = cud.is_arabic_policy_removed

# Hangul stays algorithmic in the generated data (the tables carry no Hangul
# rows), exactly as the shipped engine handles it.
_HANGUL_S_BASE = 0xAC00
_HANGUL_L_BASE = 0x1100
_HANGUL_V_BASE = 0x1161
_HANGUL_T_BASE = 0x11A7
_HANGUL_L_COUNT = 19
_HANGUL_V_COUNT = 21
_HANGUL_T_COUNT = 28
_HANGUL_N_COUNT = _HANGUL_V_COUNT * _HANGUL_T_COUNT
_HANGUL_S_COUNT = _HANGUL_L_COUNT * _HANGUL_N_COUNT


def _in_spaceless_block(o: int) -> bool:
    """True for scripts written without inter-word spaces (generated data)."""
    return cud.is_spaceless_script(o)


# ---------------------------------------------------------------------------
# NFC from the generated UCD 18 tables (mirrors crow::text::nfc_normalize)
# ---------------------------------------------------------------------------

def _append_decomposition(cp: int, out: list) -> None:
    """Full canonical decomposition of one code point (Hangul algorithmic)."""
    if _HANGUL_S_BASE <= cp < _HANGUL_S_BASE + _HANGUL_S_COUNT:
        index = cp - _HANGUL_S_BASE
        out.append(_HANGUL_L_BASE + index // _HANGUL_N_COUNT)
        out.append(_HANGUL_V_BASE + (index % _HANGUL_N_COUNT) // _HANGUL_T_COUNT)
        trailing = index % _HANGUL_T_COUNT
        if trailing != 0:
            out.append(_HANGUL_T_BASE + trailing)
        return
    decomposition = cud.canonical_decomposition(cp)
    if decomposition is None:
        out.append(cp)
    else:
        out.extend(decomposition)


def _primary_composite(first: int, second: int):
    """The primary composite of first + second, or None (Hangul algorithmic)."""
    if _HANGUL_L_BASE <= first < _HANGUL_L_BASE + _HANGUL_L_COUNT and \
            _HANGUL_V_BASE <= second < _HANGUL_V_BASE + _HANGUL_V_COUNT:
        l = first - _HANGUL_L_BASE
        v = second - _HANGUL_V_BASE
        return _HANGUL_S_BASE + (l * _HANGUL_V_COUNT + v) * _HANGUL_T_COUNT
    if _HANGUL_S_BASE <= first < _HANGUL_S_BASE + _HANGUL_S_COUNT and \
            (first - _HANGUL_S_BASE) % _HANGUL_T_COUNT == 0 and \
            _HANGUL_T_BASE < second < _HANGUL_T_BASE + _HANGUL_T_COUNT:
        return first + (second - _HANGUL_T_BASE)
    return cud.find_primary_composite(first, second)


def _canonical_order(cps: list) -> None:
    """Canonical ordering: a run of non-starters is stably sorted by
    combining class, and every starter resets the run."""
    for i in range(1, len(cps)):
        cc = cud.combining_class(cps[i])
        if cc == 0:
            continue
        j = i
        while j > 0:
            previous = cud.combining_class(cps[j - 1])
            if previous == 0 or previous <= cc:
                break
            j -= 1
        if j == i:
            continue
        moved = cps.pop(i)
        cps.insert(j, moved)


def _compose_canonical(cps: list) -> list:
    """Canonical composition over a canonically ordered decomposition. A pair
    composes only when nothing between the last starter and the mark blocks
    it: a starter, or a mark whose combining class is at least the
    candidate's."""
    out: list = []
    starter = 0
    has_starter = False
    for cp in cps:
        cc = cud.combining_class(cp)
        if has_starter:
            adjacent = len(out) == starter + 1
            blocked = (not adjacent) and cud.combining_class(out[-1]) >= cc
            if not blocked:
                composite = _primary_composite(out[starter], cp)
                if composite is not None:
                    out[starter] = composite
                    continue
        if cc == 0:
            starter = len(out)
            has_starter = True
        out.append(cp)
    return out


# R7-10: inputs of this size or larger are computed normally but never
# retained in the caches, so one oversized ingest cannot flush the warm
# working set. This bounds cache RETENTION only; the returned values are
# identical for every length.
_CACHE_SKIP_CHARS = 64 * 1024


def _nfc_uncached(text: str) -> str:
    cps: list = []
    for ch in text:
        _append_decomposition(ord(ch), cps)
    _canonical_order(cps)
    return "".join(chr(cp) for cp in _compose_canonical(cps))


@lru_cache(maxsize=8192)
def _nfc_cached(text: str) -> str:
    return _nfc_uncached(text)


def _nfc(text: str) -> str:
    """Unicode NFC computed from the generated tables.

    ASCII has no canonical decomposition, no non-zero combining class and no
    primary composite, so it is already NFC and keeps the fast path. Text of
    at least _CACHE_SKIP_CHARS code points bypasses cache retention (R7-10).
    """
    if text.isascii():
        return text
    if len(text) >= _CACHE_SKIP_CHARS:
        return _nfc_uncached(text)
    return _nfc_cached(text)


def _normalize(text: str) -> str:
    """NFC, then simple lowercase, then the Turkish fold and the Arabic mark
    policy. Mirrors crow::text::lexical_normalize byte for byte.

    NFC runs first so composed and decomposed input agree (Latin accents and
    Hangul syllables). str.lower() is the simple mapping for every code point
    but U+0130, whose pair folds back to a plain "i": so ẞ -> ß while ß stays
    ß, and Straße never equals Strasse. Dotless ı stays a different letter.
    """
    t = _nfc(text)
    t = t.lower()
    t = t.replace("i\u0307", "i")
    if any(_in_removed_mark(ord(c)) for c in t):
        t = "".join(c for c in t if not _in_removed_mark(ord(c)))
    return t


# ---------------------------------------------------------------------------
# U4a grapheme-cluster tokenizer
# ---------------------------------------------------------------------------

@lru_cache(maxsize=8192)
def _tokenize_cached(text: str) -> tuple[str, ...]:
    return _tokenize_uncached(text)


def _tokenize_uncached(text: str) -> tuple[str, ...]:
    tokens: list[str] = []

    # --- word-run state (ASCII and every spaced script) ---
    word = ""             # the whole current word run, linked Cf included
    piece = ""            # the current Cf-split sub-run of that word run
    pieces: list[str] = []
    word_has_base = False
    had_cf = False

    # --- spaceless cluster state ---
    unit = ""             # the cluster being accumulated
    unit_link = False     # a linked Cf at the cluster tail awaits its base
    prev_unit = ""        # last completed cluster (survives spaces, not P/S)
    run_merged = False    # the current spaceless run merged marks/links

    def flush_word():
        nonlocal word, piece, pieces, word_has_base, had_cf
        if word and word_has_base:
            tokens.append(word)
            if had_cf:
                # The intact word above already carries every internal Cf in
                # its bytes; publish additionally the cluster sub-runs the
                # linked Cf split off. The Cf stays on the RIGHT edge of
                # the cluster it terminates, so the completed piece ends
                # with it; a torn sub-run whose Cf has no left base carries
                # the Cf as a leading orphan instead. Both shapes differ
                # from anything the intact row publishes, so a torn query
                # can never fabricate a match.
                for done in pieces:
                    if done != word:
                        tokens.append(done)
                if piece and piece != word:
                    tokens.append(piece)
        word = ""
        piece = ""
        pieces = []
        word_has_base = False
        had_cf = False

    def emit_unit():
        """Publish the accumulated spaceless cluster as unigram + bigram."""
        nonlocal unit, unit_link, prev_unit, run_merged
        if unit:
            tokens.append(unit)
            if prev_unit:
                tokens.append(prev_unit + unit)
            if len(unit) > 1:
                run_merged = True
            prev_unit = unit
        unit = ""
        unit_link = False

    for ch in _normalize(text):
        o = ord(ch)
        if o < 0x80:
            emit_unit()
            if ch.isalnum():
                word += ch
                piece += ch
                word_has_base = True
                prev_unit = ""
                continue
            if ch.isspace():
                # ASCII space is a word boundary that keeps the v2 cluster
                # chain across it when every touched cluster is bare (the
                # run-adjacency evidence of the frozen multi-run admission,
                # R4-C3), but breaks it once a run merged marks or links:
                # a merged run's boundary pair is not a real cluster
                # adjacency and would let a torn sub-run recombine across
                # the space and fabricate a match (U4a goldens).
                emit_unit()
                flush_word()
                if run_merged:
                    prev_unit = ""
                    run_merged = False
                continue
            # ASCII punctuation and control characters separate tokens and
            # break the cluster chain (v2 parity).
            flush_word()
            prev_unit = ""
            continue
        if cud.is_whitespace(o):
            emit_unit()
            flush_word()
            if run_merged:
                prev_unit = ""
                run_merged = False
            continue
        if cud.is_format_linked(o):
            # The linked Cf policy. Inside a spaceless run it joins the
            # cluster it is attached to and pulls the next base in (a joined
            # cluster is never cut in half). In a word run it joins the word
            # bytes and terminates the current cluster sub-run.
            if unit:
                unit += ch
                unit_link = True
                continue
            word += ch
            piece += ch
            if word_has_base:
                pieces.append(piece)
                piece = ""
                had_cf = True
            prev_unit = ""
            continue
        if _in_spaceless_block(o):
            flush_word()
            if cud.is_combining_mark(o):
                # A combining mark never starts a cluster: it extends the one
                # being accumulated, and an orphan mark carries no cluster.
                if unit:
                    unit += ch
                continue
            if unit_link:
                # The linked Cf pulls this base into the same cluster; the
                # joined cluster is never cut in half.
                unit += ch
                unit_link = False
                continue
            emit_unit()
            unit = ch
            continue
        emit_unit()
        if cud.splits_word(o):
            # Punctuation, symbols, separators and the unassigned fold split
            # words and break the cluster chain. Every non-linked Cf, U+180E
            # included, is a separator here (R4-C6).
            flush_word()
            prev_unit = ""
            run_merged = False
            continue
        if cud.is_combining_mark(o):
            # A combining mark joins the word it belongs to and never starts
            # one; a mark with no word to join carries no word of its own.
            # The shipped rule leaves the bigram state untouched for such an
            # orphan, so the clear happens only when the mark really joined.
            if word:
                word += ch
                piece += ch
                prev_unit = ""
            continue
        word += ch
        piece += ch
        word_has_base = True
        prev_unit = ""
    emit_unit()
    flush_word()
    return tuple(tokens)


def _tokenize(text: str) -> list[str]:
    """Tokenize per contract S3 (U4a cluster edition): the lexical
    normalization (NFC + simple lowercase + Turkish/Arabic policy), then one
    word per maximal run of letters, digits, combining marks and linked Cf,
    plus the Cf-terminated cluster sub-runs of such a word; scripts without
    inter-word spaces become grapheme-cluster unigrams+bigrams. Stopword-
    free. Cached per process (bounded lru_cache); inputs of at least 64 KiB
    code points are tokenized without cache retention (R7-10)."""
    prepared = text or ""
    if len(prepared) >= _CACHE_SKIP_CHARS:
        return list(_tokenize_uncached(prepared))
    return list(_tokenize_cached(prepared))


def _is_spaceless_token(token: str) -> bool:
    """True when the token is a spaceless cluster unigram or cluster bigram
    rather than a word term: every code point is from a spaceless script or
    is a combining mark / linked Cf attached to one. Mirrors
    crow::text::is_spaceless_token; lexical recall routes word terms to the
    BM25 channel and these cluster terms to the bigram channel."""
    if not token:
        return False
    for ch in token:
        o = ord(ch)
        if cud.is_spaceless_script(o) or cud.is_combining_mark(o) or \
                cud.is_format_linked(o):
            continue
        return False
    return True


@lru_cache(maxsize=8192)
def _freq_cached(tokens: tuple[str, ...]) -> tuple[tuple[str, int], ...]:
    freq: dict[str, int] = {}
    for t in tokens:
        freq[t] = freq.get(t, 0) + 1
    return tuple(freq.items())


def token_cosine(a_tokens: list[str], b_tokens: list[str]) -> float:
    """Cosine similarity over token frequency vectors. Empty side -> 0.0."""
    if not a_tokens or not b_tokens:
        return 0.0
    fa = dict(_freq_cached(tuple(a_tokens)))
    fb = dict(_freq_cached(tuple(b_tokens)))
    if len(fa) > len(fb):
        fa, fb = fb, fa
    dot = 0.0
    for t, c in fa.items():
        other = fb.get(t)
        if other:
            dot += c * other
    na = math.sqrt(sum(c * c for c in fa.values()))
    nb = math.sqrt(sum(c * c for c in fb.values()))
    if na == 0.0 or nb == 0.0:
        return 0.0
    return dot / (na * nb)


def _smart_truncate(text: str, limit: int | None = None) -> str:
    """Cut text at the last sentence/space boundary at or below limit.

    limit=None resolves from env CROW_HINT_MAX_CHARS (default 500, floor 450).
    An explicit limit is honored as-is. '...' is appended only when the text
    was actually truncated (mid-text cut). A cut that lands exactly on a
    sentence terminator gets ' ...' to avoid '....' runs.
    """
    if limit is None:
        limit = HINT_MAX_CHARS_DEFAULT
        env = os.environ.get("CROW_HINT_MAX_CHARS")
        if env:
            try:
                limit = int(env)
            except ValueError:
                limit = HINT_MAX_CHARS_DEFAULT
        limit = max(HINT_MAX_CHARS_FLOOR, limit)
    if not text:
        return ""
    if len(text) <= limit:
        return text

    # reserve room for the ellipsis so the result never exceeds limit
    window = text[:limit - 3]
    cut = -1
    for m in _SENT_END_RE.finditer(window):
        cut = m.end()
    if cut <= 0:
        sp = window.rfind(" ")
        cut = sp + 1 if sp > 0 else len(window)
    out = window[:cut].rstrip()
    if not out:
        out = window.rstrip()
    suffix = " ..." if out and out[-1] in ".!?。！？" else "..."
    if len(out) + len(suffix) > limit:
        out = out[:limit - len(suffix)].rstrip()
    return out + suffix
