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

// ---------------------------------------------------------------------------
// T6: independent token and vector migrations (multilingual recall)
// ---------------------------------------------------------------------------
//
// Both migrations follow the same shape (plan binding decision L19/L20):
// precompute every row's new value OUTSIDE the write lock, then validate the
// database-wide generation (row count + id sum + updated_at sum) inside ONE
// BEGIN IMMEDIATE transaction, write all rows, reset derived state and flip
// the brain_meta version/identity in the same commit. A concurrent insert or
// merge changes the generation and aborts the attempt (rollback, full retry,
// at most 3 attempts, then "pending": the bank keeps serving lexically and
// the next open retries). A crash mid-transaction rolls back through WAL
// recovery, so a bank is never observed half-converted.
//
// brain_meta keys (separately versioned, plan L18):
//   tokenizer_version   "2" = the T1 multilingual lexical tokenizer. Absent
//                       means a legacy/pre-T6 home ("1"); any other value is
//                       treated as foreign and left untouched (never guess).
//   encoder_identity    "potion-base-8M" | "blink-multilingual-64M" | "hash"
//                       | "unknown-model" (pre-T6 model space whose artifact
//                       is missing). Stamped by the first vector write of a
//                       fresh home; only these migrations change it.
//   migration_pending   Diagnostic timestamp left when a migration exhausts
//                       its retries; cleared on the next successful run.
inline constexpr char kBrainMetaTokenizerVersion[] = "tokenizer_version";
inline constexpr char kBrainMetaEncoderIdentity[] = "encoder_identity";
inline constexpr char kBrainMetaMigrationPending[] = "migration_pending";
// The lexical tokenizer generation that writes the v2 token blob (see
// token_blob_v2 in crow_migrate.cpp).
inline constexpr char kTokenizerVersionCurrent[] = "2";
// Marker for a pre-T6 home that stores model-space vectors but opened without
// any usable model: the space is real but unverifiable, so hash projection
// must never write into it and neural reads stay dark until a real model
// returns and the vector migration rewrites the space.
inline constexpr char kVectorIdentityUnknownModel[] = "unknown-model";

// Token migration: model-independent (pure text functions), therefore
// permitted on every open including bounded hook/install/upgrade calls, under
// CROW_BRAIN=0 and with no model installed. Converts 100% of rows or none.
// Idempotent: a home already at kTokenizerVersionCurrent reports "noop" and
// writes nothing (second-open no-op contract).
[[nodiscard]] json migrate_token_blobs(Database& db);

// Vector migration: re-embeds every row's key/value with the process encoder,
// resets centroids/MLP (register_state), synapses, evolve similarity state
// (entry_evolve_hits) and flips encoder_identity, all in one transaction.
// Refuses to run (status "skipped") when the encoder is the hash projection:
// a missing/corrupt model never re-embeds and never writes hash vectors into
// an existing model space. Callers: the open-maintenance reconciliation
// (non-hook opens) and, explicitly, the T7 surfaces/installer.
[[nodiscard]] json migrate_vector_space(Database& db);

}  // namespace crow::db
