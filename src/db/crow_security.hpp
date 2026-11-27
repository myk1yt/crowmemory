#pragma once

// crow_security.hpp - the human gate, audit trail and quarantine rules of Crow
// Brain v2 (contract S8/S9, SEC-1..SEC-3).
//
// The database layer is reachable by a model through the `crow admin` CLI and
// the `crow_admin` MCP tool, so every irreversible write needs proof of a
// human, and every write that can change what a future session is told must be
// staged instead of applied. This header is the single place those rules live.
// `crow_db.cpp` calls these helpers and never re-derives a rule of its own.
//
// Three guarantees, all of them fail-closed:
//
//  1. Token gate. `CROW_ADMIN_TOKEN` is held by the human, exported once, and
//     passed as `args["token"]`. A model restricted to the MCP/CLI tool
//     surface cannot read the host environment, so it cannot mint one; an
//     agent with shell access can read the variable (R3-X1 design
//     limitation), so this gate is a workflow control, not a sandbox. Unset,
//     blank, and wrong all refuse; "unconfigured therefore open" never
//     happens. The comparison hashes both sides first, so neither the length
//     nor a shared prefix of the secret leaks through the comparison time,
//     and the refusal message names the variable but never its value.
//
//  2. Prompt quarantine. A model may append a rule, but the append is scrubbed,
//     forced onto one line, capped, stripped of section-forging markers and
//     tagged "[model]". Only a token-authorised approve can drop the tag, and
//     that promotion is audited with the promoted text so a future reader can
//     see exactly what was injected.
//
//  3. Confinement. `backup recover` copies a file over the live database, so
//     its source must resolve inside `<home>/backups`; `..`, another drive, a
//     symlink that leaves the directory, and a relative path from an unrelated
//     working directory all refuse. The source must also really be a Crow
//     Memory database, which the caller proves by handing over the schema
//     names it read from SQLite.
//
// Nothing here throws: hooks are fail-open and must never die on a filesystem
// surprise. The audit log is best-effort for the same reason, and it redacts
// the token even if a caller passes it in a field.

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace crow::security {

// --- environment / layout contract -----------------------------------------

inline constexpr char kAdminTokenEnv[] = "CROW_ADMIN_TOKEN";
inline constexpr char kAuditLogName[] = "admin_audit.log";
inline constexpr char kBackupsDirName[] = "backups";
inline constexpr char kSystemPromptName[] = "system_prompt.md";

// RULE_MAX_CHARS of the oracle: a staged rule longer than this is refused
// rather than truncated, because a truncated rule changes its meaning.
inline constexpr std::size_t kPromptRuleMaxChars = 400;

// The quarantine tag. A line carrying it is model-written and unreviewed.
inline constexpr char kQuarantineTag[] = "[model]";

// --- constant-time comparison ----------------------------------------------

// True when both byte strings are equal, visiting every byte of the longer
// side regardless of where the first difference is. The length difference is
// folded into the accumulator instead of short-circuiting, so a caller cannot
// learn a prefix match from the running time. Not a substitute for a MAC; it
// exists so `require_admin_token` never branches on secret content.
[[nodiscard]] bool constant_time_equals(std::string_view a, std::string_view b);

// --- admin token gate -------------------------------------------------------

// Outcome of the human gate. `error` is the message the CLI/MCP layer renders;
// it names `CROW_ADMIN_TOKEN` and never contains the supplied or expected
// value.
struct TokenGate {
    bool allowed = false;
    std::string error;

    [[nodiscard]] explicit operator bool() const noexcept { return allowed; }
};

// Tags the caller's `token` argument. `std::nullopt` means the field was
// absent, which is different from an empty string only in wording, not in
// outcome: both refuse.
[[nodiscard]] std::optional<std::string_view> token_argument(const std::optional<std::string>& token);

// Fail-closed verification for an irreversible admin action. `action` is the
// human-readable gate name ("prompt approve", "purge confirm_all") and appears
// verbatim in the refusal text.
[[nodiscard]] TokenGate require_admin_token(std::string_view action,
                                            std::optional<std::string_view> supplied_token);

// --- audit log --------------------------------------------------------------

// One trailing `key=value` field. Order is preserved: the oracle appends the
// fields in insertion order and the audit line is compared with goldens.
struct AuditField {
    std::string key;
    std::string value;
};

// Appends `ISO-ts action sha1(detail) key=value ...` to `<home>/admin_audit.log`
// and returns false when the file could not be written. Best-effort by design:
// a failed audit never blocks or fails the operation that triggered it. Every
// value is flattened to a single line, the token value is redacted, and a field
// whose name looks like a token is dropped entirely.
[[nodiscard]] bool audit_log(const std::filesystem::path& home, std::string_view action,
                             std::string_view detail,
                             const std::vector<AuditField>& extra = {});

// Replaces every occurrence of `secret` in `text` with "[redacted]". An empty
// secret leaves the text untouched (an empty needle would match everywhere).
[[nodiscard]] std::string redact_secret(std::string_view text, std::string_view secret);

// --- path confinement -------------------------------------------------------

// A confined path: `ok` is false with a refusal message when the candidate
// escapes the root. `path` is the resolved absolute path on success.
struct ConfinedPath {
    bool ok = false;
    std::filesystem::path path;
    std::string error;

    [[nodiscard]] explicit operator bool() const noexcept { return ok; }
};

// Resolves `candidate` (realpath semantics: symlinks followed, `..` collapsed,
// relative paths anchored at the working directory) and requires it to sit at
// or below `root`. Component boundaries are respected, so `/a/backups` does not
// contain `/a/backups-evil`. On Windows the comparison folds ASCII case, which
// matches the platform; a non-ASCII component that differs only by case is
// compared case-sensitively, which rejects rather than escaping.
[[nodiscard]] ConfinedPath confine_to_directory(const std::filesystem::path& root,
                                                std::string_view candidate);

// `confine_to_directory(home/"backups", candidate)` plus the two presence
// checks the oracle performs, in oracle order: a missing argument and a
// missing file both report "requires existing 'src'".
[[nodiscard]] ConfinedPath confine_backup_source(const std::filesystem::path& home,
                                                 std::string_view candidate);

// Kebab-cases a backup tag so it can only ever be one filename component:
// lowercased, every run of characters outside [a-z0-9_-] collapsed to "-",
// leading and trailing dashes stripped, empty result replaced by "manual".
[[nodiscard]] std::string sanitize_backup_tag(std::string_view raw);

// --- prompt quarantine ------------------------------------------------------

// Outcome of validating one staged rule.
struct PromptRule {
    bool ok = false;
    std::string rule;  // scrubbed, single-line, trimmed, within the cap
    std::string error;

    [[nodiscard]] explicit operator bool() const noexcept { return ok; }
};

// Scrub -> one line -> reject empty -> reject over-long -> reject the three
// section-forging markers the oracle names ("rule:", "[permanent", "===").
[[nodiscard]] PromptRule validate_prompt_rule(std::string_view raw_rule);

// The quarantine line for a rule, without the trailing newline:
// `- YYYY-MM-DD [model] <rule>`. The date comes from the platform clock so
// CROW_TEST_NOW keeps it deterministic.
[[nodiscard]] std::string quarantine_line(std::string_view rule);
// Same, with an explicit ISO-8601 stamp (its first ten characters are the date).
[[nodiscard]] std::string quarantine_line(std::string_view rule, std::string_view iso8601);

// True when the line carries the quarantine tag.
[[nodiscard]] bool is_quarantined(std::string_view line);

// Splits on "\n", "\r\n" and a lone "\r" like str.splitlines, without the
// empty element a trailing newline would otherwise produce.
[[nodiscard]] std::vector<std::string> split_lines(std::string_view content);

// Where a promotion would land. `index` is a zero-based line index.
struct QuarantineTarget {
    bool found = false;
    std::size_t index = 0;

    [[nodiscard]] explicit operator bool() const noexcept { return found; }
};

// Mirrors the oracle's precedence: when `one_based_line` is present only that
// line is considered (out of range or untagged means not found); otherwise the
// first tagged line containing `match` wins. `match` is trimmed; a blank match
// never matches.
[[nodiscard]] QuarantineTarget locate_quarantined_line(const std::vector<std::string>& lines,
                                                      std::optional<std::size_t> one_based_line,
                                                      std::string_view match);

// Drops the first quarantine tag and flattens the result, producing the line a
// promotion would inject at every session start.
[[nodiscard]] std::string release_quarantine(std::string_view line);

// --- recover source validation ---------------------------------------------

// Schema check for a restore source. `memories_columns` are the column names
// the caller read from `PRAGMA table_info(memories)`; a source with no
// `memories` table, or one missing a column the row loader depends on, is not a
// Crow Memory database and must not be restored over the live one.
struct SourceCheck {
    bool ok = false;
    std::string error;

    [[nodiscard]] explicit operator bool() const noexcept { return ok; }
};

[[nodiscard]] SourceCheck validate_recover_source(bool has_memories_table,
                                                  const std::vector<std::string>& memories_columns);

}  // namespace crow::security
