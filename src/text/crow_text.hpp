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

// --- tokenizer (contract S3) ------------------------------------------------
// Lowercase first, then: ASCII alphanumeric runs become whole words, scripts
// written without inter-word spaces (Hangul, CJK, kana, Thai, ...) become
// character unigrams plus adjacent bigrams, every other non-ASCII, non-space
// code point that is not punctuation/symbol/separator/other is its own word,
// and punctuation, symbols and whitespace separate tokens. Stopword-free.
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

// --- FTS5 term extraction ---------------------------------------------------
// The unicode61 tokenizer only indexes ASCII alphanumerics (plus underscore),
// so the BM25 half of the score blend needs the query's ASCII words.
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
