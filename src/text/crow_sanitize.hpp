#pragma once

// Conservative text sanitizer, a native port of core/crow_sanitize.py (AD-1).
// Only unambiguous noise is removed; prose, identifiers and non-Latin scripts
// are never restructured. The ingest gate treats an empty scrub result as the
// "empty_after_sanitize" reject signal.

#include <optional>
#include <string>
#include <string_view>

namespace crow::text {

// Ordered rules: emoji -> jamo/tilde/caret runs -> kaomoji (4 sub-rules) ->
// repeated punctuation -> whitespace, then a Python-compatible strip.
// Returns "" for input that is pure noise.
std::string scrub_text(std::string_view text);

// Display-time alias of scrub_text (SANITIZE/scrub_display/000, REQ-006):
// legacy entries are scrubbed at render time so hint output never shows
// kaomoji or symbol garbage.
inline std::string scrub_display(std::string_view text) { return scrub_text(text); }

// Derive a kebab-case project slug from a workspace path (REQ-008): the
// basename of the platform-normalized path, lowercased and mapped onto
// [a-z0-9_-]. Returns nullopt for an empty path and for a basename that
// contains no slug character (non-ASCII names, symbol-only names).
std::optional<std::string> project_slug(std::string_view workspace_path);

}  // namespace crow::text
