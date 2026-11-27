#pragma once

// crow_migrate.hpp - v1.5 value_bank.json -> v2 crow.db migration API (S10).
//
// Native twin of core/migrate_from_v1.py. The migration is a library, not a
// CLI: flag parsing lives in the CLI unit, which fills MigrateOptions and
// renders the returned report. Nothing here prints, and nothing here raises
// for a per-entry fault (the oracle isolates every entry and reports it).
//
// Contract, preserved entry for entry from the oracle:
//
//   * Non-destructive: the v1 JSON bank is only ever read. Every accepted
//     entry is imported through Database::ingest with its stored register,
//     a signed polarity of sign(polarity_net or polarity) x importance, and
//     its stored project slug; stored timestamps and ingest_count are then
//     restored on the written row.
//   * Filters: junk keys/values are counted into skipped_junk (unless
//     scrub_junk is off), entries with an unknown register or an empty
//     scrubbed key/value into skipped_invalid, and everything else is
//     processed. processed == inserted + merged + rejected whenever
//     errors == 0; the legacy "migrated" key stays equal to processed.
//   * Dry run (apply == false) writes nothing at all: no database is
//     opened, the home directory is not created, the outcome counters stay
//     zero, the prompt block only reports would_copy, and the fingerprint
//     guard is never consulted.
//   * Fingerprint guard: after a clean apply (errors == 0) the migrator
//     records <home>/.migrated_v1.json with the SHA-256 of the source bank
//     CONTENT plus the outcome counts. A later apply whose stored digest
//     still matches and whose <home>/crow.db exists returns at once with
//     skipped_fingerprint_match = true and touches no memory row (re-ingesting
//     a migrated bank would merge every row again and ratchet importance and
//     polarity_net). force_migrate bypasses the guard. The guard never
//     short-circuits prompt seeding, so force_prompt still works on a
//     guarded re-run.
//   * Prompt seeding: <src_prompt> is copied byte-identically to
//     <home>/system_prompt.md only when the target does not exist, unless
//     force_prompt; a forced overwrite backs the live file up to
//     system_prompt.md.bak.<YYYYMMDD_HHMMSS> first. Seeding never raises:
//     failures land in report["prompt"]["error"]. When src_prompt is not
//     engaged no seeding runs and the block reports src = null (the CLI and
//     installer units resolve their own repo-relative default, exactly like
//     the Python CLI's --src-prompt default and the installer's explicit
//     REPO_ROOT/memory/system_prompt.md argument).
//   * Atomic state writes: the fingerprint file and the prompt copy land
//     through the platform atomic-replace state machine (OneDrive-safe),
//     never through a truncate-in-place.
//
// Python semantics this port keeps bit-for-bit where the oracle is
// observable: str()/int()/float() conversions of loosely typed bank fields,
// the truthiness chain that picks "entries" over "items" over [], per-entry
// exception isolation, and the exact report key order (nlohmann ordered_json).
// A malformed or unreadable source bank raises DbError, exactly like the
// oracle raises out of migrate(); the CLI pre-checks existence and answers
// with its own {"status":"error","message":"src not found: ..."} payload.
// That includes a leading UTF-8 byte order mark, which CPython's json.loads
// refuses while nlohmann's parser would silently skip it: a BOM bank raises
// ValueError and a BOM guard file reads back as absent, matching the oracle.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "db/crow_db.hpp"

namespace crow::db {

// The guard file written into <home> after a clean apply. Content is
// {"src_sha256": ..., "src_mtime": ..., "processed": ..., "inserted": ...,
//  "merged": ..., "applied_at": ...}; src_mtime is informational only and is
// never compared, so a restored or cloud-synced bank with the same bytes
// still matches and cannot re-trigger a migration.
inline constexpr char kMigratedV1Name[] = ".migrated_v1.json";

// The prompt file seeded inside <home>. Same literal as
// security::kSystemPromptName; the migration unit deliberately does not
// depend on the security translation unit for one filename.
inline constexpr char kMigratePromptName[] = "system_prompt.md";

// ---------------------------------------------------------------------------
// Options (the CLI flag set of the oracle, minus parsing)
// ---------------------------------------------------------------------------

struct MigrateOptions {
    std::filesystem::path src_json;                  // required source bank
    std::optional<std::filesystem::path> home;       // nullopt -> resolve_home()
    bool apply = false;                              // false -> dry run
    bool scrub_junk = true;                          // false -> --keep-junk
    std::optional<std::filesystem::path> src_prompt; // nullopt -> no seeding
    bool force_prompt = false;                       // overwrite live prompt
    bool force_migrate = false;                      // bypass the guard

    [[nodiscard]] json to_json() const;
    [[nodiscard]] static MigrateOptions from_json(const json& value);
};

// ---------------------------------------------------------------------------
// Migration entry point
// ---------------------------------------------------------------------------

// Runs the migration and returns the oracle report object. Throws DbError
// when the source bank cannot be read, is not valid UTF-8, or is not valid
// JSON (the oracle lets the same failures escape migrate()). A home that
// cannot be opened throws the underlying Database error.
[[nodiscard]] json migrate(const MigrateOptions& options);

// ---------------------------------------------------------------------------
// Fingerprint guard helpers (the installer unit shares these)
// ---------------------------------------------------------------------------

// <home>/.migrated_v1.json. An empty home is resolved from the environment,
// matching the oracle's _resolve_home.
[[nodiscard]] std::filesystem::path fingerprint_path(
    const std::filesystem::path& home);

// SHA-256 over the source bank's file CONTENT (never its metadata). Reads
// the file once and throws DbError when it cannot be read.
[[nodiscard]] std::string source_fingerprint(const std::filesystem::path& src_json);

// The stored guard as a JSON object, or null when absent, unreadable, or not
// a JSON object.
[[nodiscard]] json read_fingerprint(const std::filesystem::path& home);

// Atomically records the applied source plus the outcome counts. Returns the
// written payload, or nullopt with a message in error when the write failed;
// a failed guard write must never fail the migration itself.
[[nodiscard]] std::optional<json> write_fingerprint(
    const std::filesystem::path& home, const std::string& src_sha256,
    const json& report, std::optional<double> src_mtime,
    std::string* error = nullptr);

}  // namespace crow::db
