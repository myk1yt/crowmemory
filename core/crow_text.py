"""crow_text.py - shared text utilities for Crow Memory v2 (contract S5).

Stdlib only (os, re, math, unicodedata, bisect).

- _smart_truncate(text, limit=None) : env CROW_HINT_MAX_CHARS aware cut at
  sentence/space boundary (default 500, floor 450).
- _normalize(text) : the one lexical normalization — Unicode NFC, simple
  lowercase (not casefold), the Turkish U+0130 fold and the Arabic mark
  policy. Byte-level text is never rewritten, only the token stream is
  normalized, and it is normalized here so every comparison agrees.
- _tokenize(text) : a maximal run of letters, digits and combining marks is
  one word, whatever the script (so "café" is a single word and a matra or a
  vowel mark joins the word it belongs to); scripts written without
  inter-word spaces (Hangul/CJK/Thai/Lao/traditional Mongolian/...) become
  character unigrams+bigrams instead. Stopword-free.
- token_cosine(a_tokens, b_tokens) : cosine similarity over frequency vectors.
"""

import math
import os
import re
import unicodedata
from bisect import bisect_right
from functools import lru_cache

HINT_MAX_CHARS_DEFAULT = 500
HINT_MAX_CHARS_FLOOR = 450

# Sentence terminators (ASCII + CJK full-width).
_SENT_END_RE = re.compile(r"[.!?。！？\n]")

# Scripts written without inter-word spaces, sorted and disjoint (mirrors
# kSpacelessBlocks in src/text/crow_text.cpp).
_SPACELESS_BLOCKS = (
    (0x0E00, 0x0E7F),    # Thai
    (0x0E80, 0x0EFF),    # Lao
    (0x0F00, 0x0FFF),    # Tibetan
    (0x1000, 0x109F),    # Burmese
    (0x1100, 0x11FF),    # Hangul jamo
    (0x1780, 0x17FF),    # Khmer
    # Traditional Mongolian free variation selectors only (mirrors kMarkRanges):
    # U+180E, the Mongolian vowel separator, is a Cf format character, not a
    # mark, and stays a separator outside every spaceless run (R4-C6).
    (0x180B, 0x180D),
    (0x180F, 0x180F),
    (0x1810, 0x1819),    # traditional Mongolian digits
    (0x1820, 0x1878),    # traditional Mongolian letters
    (0x1880, 0x18AA),    # traditional Mongolian letters (Ali Gali/Sibe)
    (0x2E80, 0x30FF),    # CJK radicals / kana
    (0x3130, 0x318F),    # Hangul compatibility jamo
    (0x3400, 0x4DBF),    # CJK ext A
    (0x4E00, 0x9FFF),    # CJK unified
    (0xA000, 0xA4CF),    # Yi
    (0xAC00, 0xD7AF),    # Hangul syllables
    (0xF900, 0xFAFF),    # CJK compatibility ideographs
    (0x20000, 0x2FA1F),  # CJK ext B .. compatibility supplement
)

# The Arabic mark policy (mirrors kArabicRemovedMarks): tatweel and the vowel
# marks carry no lexical identity. Shadda U+0651, maddah U+0653, the hamza
# marks U+0654/U+0655, the Quranic annotation signs and every Arabic
# Extended-A mark are absent, so they keep two otherwise identical words apart.
_ARABIC_REMOVED_MARKS = (
    (0x0640, 0x0640),
    (0x064B, 0x0650),
    (0x0652, 0x0652),
    (0x0656, 0x065F),
    (0x0670, 0x0670),
)

_SPACELESS_FIRSTS = tuple(first for first, _ in _SPACELESS_BLOCKS)
_MARK_FIRSTS = tuple(first for first, _ in _ARABIC_REMOVED_MARKS)


def _in_blocks(blocks, firsts, o: int) -> bool:
    """Membership in a sorted, disjoint range list."""
    index = bisect_right(firsts, o) - 1
    return index >= 0 and o <= blocks[index][1]


def _in_spaceless_block(o: int) -> bool:
    """True for scripts written without inter-word spaces."""
    return _in_blocks(_SPACELESS_BLOCKS, _SPACELESS_FIRSTS, o)


def _in_removed_mark(o: int) -> bool:
    return _in_blocks(_ARABIC_REMOVED_MARKS, _MARK_FIRSTS, o)


def _normalize(text: str) -> str:
    """NFC, then simple lowercase, then the Turkish fold and the Arabic mark
    policy. Mirrors crow::text::lexical_normalize byte for byte.

    NFC runs first so composed and decomposed input agree (Latin accents and
    Hangul syllables). str.lower() is the simple mapping for every code point
    but U+0130, whose pair folds back to a plain "i": so ẞ -> ß while ß stays
    ß, and Straße never equals Strasse. Dotless ı stays a different letter.
    """
    t = unicodedata.normalize("NFC", text)
    t = t.lower()
    t = t.replace("i\u0307", "i")
    if any(_in_removed_mark(ord(c)) for c in t):
        t = "".join(c for c in t if not _in_removed_mark(ord(c)))
    return t


@lru_cache(maxsize=8192)
def _tokenize_cached(text: str) -> tuple[str, ...]:
    tokens: list[str] = []
    word: list[str] = []
    prev_cjk = ""
    in_block = _in_spaceless_block
    for ch in _normalize(text):
        o = ord(ch)
        if o < 0x80:
            if ch.isalnum():
                word.append(ch)
                prev_cjk = ""
                continue
            # ASCII punctuation, control characters and whitespace separate
            # tokens without touching the bigram state.
            if word:
                tokens.append("".join(word))
                word.clear()
            continue
        if ch.isspace():
            if word:
                tokens.append("".join(word))
                word.clear()
            continue
        if in_block(o):
            # Space-less script char: unigram + bigram with the previous char.
            if word:
                tokens.append("".join(word))
                word.clear()
            tokens.append(ch)
            if prev_cjk:
                tokens.append(prev_cjk + ch)
            prev_cjk = ch
            continue
        if unicodedata.category(ch)[0] in "PSZC":
            # Punctuation, symbols and separators split words.
            if word:
                tokens.append("".join(word))
                word.clear()
            prev_cjk = ""
            continue
        # A combining mark joins the word it belongs to and never starts one.
        if not word and unicodedata.category(ch).startswith("M"):
            continue
        word.append(ch)
        prev_cjk = ""
    if word:
        tokens.append("".join(word))
    return tuple(tokens)


def _tokenize(text: str) -> list[str]:
    """Tokenize per contract S3: the lexical normalization (NFC + simple
    lowercase + Turkish/Arabic policy) then one word per maximal run of
    letters, digits and combining marks; scripts without inter-word spaces
    become character unigrams+bigrams. Stopword-free. Cached per process
    (bounded lru_cache)."""
    return list(_tokenize_cached(text or ""))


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
