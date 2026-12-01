#pragma once

// crow_text.hpp - text utilities for Crow Brain v2 (contract S3/S5).
//
// This is the native twin of core/crow_text.py. Every function here is a
// behavioural port, not a re-imagination: the Python module is the oracle and
// the differential corpus recorded in the unit report compares the two
// byte for byte. Later modules (db, sanitize, security, hooks, cli, mcp)
// should call these helpers instead of growing their own text rules, so the
// tokenizer, the FTS term class, the code-point rules and the hint cap stay
// identical everywhere.
//
// Only the C++20 standard library is used. No platform branch lives here, so
// the header compiles unchanged on Windows and POSIX.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace crow::text {

// --- hint cap (contract S5) -------------------------------------------------
// CROW_HINT_MAX_CHARS is honoured, but never below the floor: a recall hint
// that is too short to carry a lesson is worse than a slightly long one.
inline constexpr std::size_t kHintMaxCharsDefault = 500;
inline constexpr std::size_t kHintMaxCharsFloor = 450;

// --- UTF-8 code-point helpers ----------------------------------------------

// Number of Unicode code points, which is what Python's len(str) counts.
// Bytes that are not valid UTF-8 each count as one replacement code point,
// exactly like CPython's bytes.decode("utf-8", "replace").
[[nodiscard]] std::size_t code_point_count(std::string_view text);

// text[begin:end] by code-point index. Indices are clamped the way Python
// clamps a non-negative slice: begin is pinned to [0, count], end to
// [begin, count], so an inverted range yields an empty string.
[[nodiscard]] std::string code_point_slice(std::string_view text, std::size_t begin,
                                          std::size_t end);

// True when text is well-formed UTF-8 (no overlong form, no surrogate, no
// truncated sequence, no stray continuation byte).
[[nodiscard]] bool is_valid_utf8(std::string_view text);

// The code point that str.isspace() reports true for (the \s class of the
// tokenizer regex and the set str.rstrip() strips).
[[nodiscard]] bool is_unicode_space(std::uint32_t code_point);

// Collapse every run of Unicode whitespace to one space and drop leading and
// trailing whitespace, i.e. " ".join(text.split()).
[[nodiscard]] std::string flatten_whitespace(std::string_view text);

// --- lexical normalization (contract S3) ------------------------------------
// Byte-level text stays exactly as the user wrote it; only the token stream is
// normalized, and it is normalized once, here, so every caller that compares
// lexical text agrees with the tokenizer.

// Unicode NFC: canonical decomposition, canonical ordering of every
// combining-mark run, then canonical composition. Hangul syllables are
// composed and decomposed by the algorithmic rules. Text that is already
// composed (and all ASCII) is returned unchanged.
[[nodiscard]] std::string nfc_normalize(std::string_view text);

// NFC, then simple lowercase (not casefold, so `ß` stays `ß`, `ẞ` folds to
// `ß`, and `Straße` != `Strasse`), then the Turkish fold of U+0130: the one
// multi-code-point lowercase mapping `i` + U+0307 folds back to `i` while
// dotless `ı` stays a different letter, then the Arabic mark policy: tatweel
// U+0640 and the vowel marks U+064B..U+0650, U+0652, U+0656..U+065F and U+0670
// are removed, while shadda, maddah, the hamza marks, the Quranic annotation
// signs and every Arabic Extended-A mark are preserved. Other accents, Indic
// matras and every other mark stay: non-ASCII `cafe` != `café`, and the legacy
// all-ASCII FTS5 path stays accent-insensitive as before.
[[nodiscard]] std::string lexical_normalize(std::string_view text);

// Near-twin lexical distinction (T8b semantic veto).
// True when two lexical-normalized tokens are the SAME word under a broader fold
// than the matcher uses - they differ only by combining marks (canonical
// decomposition with every mark dropped), by the sharp-s expansion `ß` -> `ss`,
// or by the dotless-i fold - and are therefore words the lexical policy
// deliberately declares DIFFERENT (`café` != `cafe`, `Straße` != `Strasse`,
// `ışık` != `isik`, `مدّة` != `مدة`, `किताब` != `कताब`). The fold also covers
// a single inserted/deleted/substituted letter between two long-enough tokens.
//
// The verdict is deliberately BOUNDED, matching is_near_twin exactly: two
// O(1) prefilter windows reject any pair whose code-point counts differ by
// more than 2 (the ß->ss expansion is the widest possible swing) or whose
// skeleton byte lengths differ by more than 8, before any folding runs; the
// mark/ß/i fold speaks only for tokens of at least 3 code points, and the
// one-edit rule only for tokens of at least 4 code points, because shorter
// tokens (single letters, kana, Thai clusters) collide under the fold for
// reasons unrelated to a declared distinction. Pairs outside those bounds
// return false even when the fold would call them twins. Equal tokens return
// false: an exact match is not a twin.
[[nodiscard]] bool near_twin_token(std::string_view a, std::string_view b);

// Precomputed twin key of one token, so a caller can test the SAME query token
// against many stored terms without rebuilding its skeleton every time (the veto
// runs inside the recall warm path, so it must not allocate per pair).
struct TwinKey {
    std::size_t code_points = 0;
    std::string skeleton;
};
[[nodiscard]] TwinKey twin_key(std::string_view token);
[[nodiscard]] bool is_near_twin(const TwinKey& key, std::string_view token);

// --- tokenizer (contract S3, U4a grapheme-cluster edition) -------------------
// Tokenizes the lexical normalization of the text. A maximal run of letters,
// digits, combining marks and the format-linked Cf policy set (U+200C ZWNJ,
// U+200D ZWJ) is one word, whatever the script, so `café` is a single word, a
// combining mark joins the word it belongs to, and a Persian word written with
// ZWNJ stays one word. A linked Cf inside a word also publishes the cluster
// sub-runs it splits, the Cf glued to the cluster it terminates, so an intact
// sub-run of a row word matches while a sub-run torn off inside a
// base+combining cluster (or a Cf without its left base) is a different token
// and can never fabricate a match. Every other Cf code point - the Mongolian
// vowel separator U+180E above all - stays a separator (R4-C6). Scripts
// written without inter-word spaces (Hangul, CJK, kana, Thai, Lao, Khmer,
// Myanmar, Tibetan, traditional Mongolian, ...) become grapheme-cluster
// unigrams plus adjacent cluster bigrams: the unit is one base with the marks
// and trailing links that join it, so a cluster is never cut in half. The
// cluster model is base + combining marks + the two linked Cf code points: no
// dictionary segmentation and no UAX #29 claim. Punctuation, symbols and
// whitespace separate tokens. Stopword-free.
[[nodiscard]] std::vector<std::string> tokenize(std::string_view text);

// " ".join(tokenize(key_text + " " + value_text)): the v2.1 `tokens` column.
// Tokens never contain whitespace, so splitting the blob on whitespace
// reproduces the token list exactly.
[[nodiscard]] std::string tokens_blob(std::string_view key_text, std::string_view value_text);

// --- frequency vectors and cosine ------------------------------------------

// Term counts in first-seen order. Order is part of the contract: the Python
// oracle accumulates the norm and the dot product in that order, and keeping
// it makes the floating-point result bit-identical.
struct TokenVector {
    std::vector<std::string> terms;
    std::vector<std::uint32_t> counts;

    [[nodiscard]] std::size_t distinct() const noexcept { return terms.size(); }
    [[nodiscard]] bool empty() const noexcept { return terms.empty(); }
    // sqrt(sum(count^2)) summed in first-seen order.
    [[nodiscard]] double norm() const noexcept;
};

[[nodiscard]] TokenVector token_vector(const std::vector<std::string>& tokens);
[[nodiscard]] TokenVector token_vector_from_blob(std::string_view blob);
[[nodiscard]] TokenVector token_vector_from_text(std::string_view key_text,
                                                std::string_view value_text);

// Cosine similarity over frequency vectors; an empty side scores 0.0.
[[nodiscard]] double cosine(const TokenVector& a, const TokenVector& b);
// token_cosine(a_tokens, b_tokens) of the oracle.
[[nodiscard]] double token_cosine(const std::vector<std::string>& a, const std::vector<std::string>& b);

// --- channel routing (multilingual lexical recall) ----------------------------
// True when the code point belongs to a script written without inter-word
// spaces (Hangul, CJK, kana, Thai, Lao, traditional Mongolian, ...): the
// tokenizer emits character unigrams and adjacent bigrams for these instead
// of word runs.
[[nodiscard]] bool is_spaceless_script(std::uint32_t code_point);
// True when every code point of the token belongs to a spaceless script, i.e.
// the token is a spaceless unigram or bigram rather than a word term. Lexical
// recall routes word terms to the in-process BM25 channel and spaceless
// bigrams to the idf-weighted bigram cosine channel.
[[nodiscard]] bool is_spaceless_token(std::string_view token);

// --- FTS5 term extraction ---------------------------------------------------
// The legacy BM25 half is an FTS5 `unicode61` index, which is authoritative
// only for an all-ASCII query: it folds case, strips Latin-script diacritics and
// treats a combining mark as a separator, so it does not agree with crow::text
// on non-ASCII text (it splits "الكِتَاب" at the kasra and indexes "café" as
// "cafe"). A query that carries any non-ASCII code point therefore yields no
// FTS terms and is scored by the in-process lexical channel instead; an
// all-ASCII query yields its ASCII alphanumeric/underscore runs exactly as
// before.
[[nodiscard]] std::vector<std::string> fts_terms(std::string_view query);
// `"t1" OR "t2"` for the terms, with embedded quotes removed, ready to bind
// as a MATCH argument. An empty term list yields an empty string.
[[nodiscard]] std::string fts_match_expression(const std::vector<std::string>& terms);

// --- smart truncation (contract S5) ----------------------------------------
// Resolve CROW_HINT_MAX_CHARS: default 500, malformed values fall back to the
// default, and the 450 floor always wins.
[[nodiscard]] std::size_t hint_max_chars();
// Cut at the last sentence boundary at or below the resolved cap, appending
// "..." (or " ..." when the cut already ends on a terminator).
[[nodiscard]] std::string smart_truncate(std::string_view text);
// Same, with an explicit limit that is honoured as given (no floor, no env).
[[nodiscard]] std::string smart_truncate(std::string_view text, std::size_t limit);

}  // namespace crow::text
