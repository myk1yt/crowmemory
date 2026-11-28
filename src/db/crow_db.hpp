#pragma once

// crow_db.hpp - persistence engine of Crow Brain v2 (contract S3).
//
// Native twin of core/crow_db.py. One SQLite file per CROW_HOME, WAL journal,
// the frozen v2.1 text schema, the additive neural schema of proposal §6.3,
// safe generic statement/query/transaction helpers, and the public API surface
// that the recall / ingest / admin units define in later translation units.
//
// This unit (schema/API) owns only:
//   * open/close, SQLite RAII, pragmas (WAL / NORMAL / busy_timeout)
//   * exact v2.1 DDL + one-time v2.0 `tokens` ALTER + neural columns
//     (key_vec / val_vec / surprise) + synapses / register_state / brain_meta
//     (applied inside one BEGIN IMMEDIATE write transaction, R3-C8)
//   * home/db path resolution, stats helpers, schema upgrade report
//   * owner-only POSIX permissions on the home tree (crow.db, -wal, -shm,
//     rotated backups; no-op on Windows, R3-S8)
//   * declarations of recall / bias_block / ingest / admin / stats / rebuild
//
// Later units define Database::recall, Database::ingest, Database::admin and
// friends out-of-line in their own .cpp files WITHOUT editing this header.
// Declared-but-not-yet-defined members do not break linking as long as no
// translation unit calls them; the scratch test links only the implemented
// surface.
//
// Failure policy: the engine throws [DbError] and never prints. A hook is
// fail-open (catch DbError, exit 0); a CLI prints to_error_json() and exits 1.
//
// Frozen policy constants (oracle core/crow_db.py + plan addenda) live here so
// later units cannot retune them locally.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <atomic>
#include <vector>

#include <nlohmann/json.hpp>

struct sqlite3;
struct sqlite3_stmt;

namespace crow::db {

// Ordered JSON: oracle payloads keep insertion order; nlohmann's default
// `json` sorts keys and would reshuffle every emitted object.
using json = nlohmann::ordered_json;

// ---------------------------------------------------------------------------
// Frozen constants (copy of the Python oracle; never retuned at run time)
// ---------------------------------------------------------------------------

inline constexpr std::string_view kRegisters[8] = {
    "style", "bug", "arch", "context",
    "life_pref", "life_avoid", "life_phil", "life_context"};

inline constexpr double kSimCutoff = 0.35;
inline constexpr int kMaxBank = 500;
inline constexpr int kMinPerRegister = 15;
inline constexpr double kImportanceCap = 25.0;
inline constexpr double kGraceSeconds = 3600.0;
inline constexpr double kUpsertCosine = 0.90;
inline constexpr std::size_t kKeyMaxChars = 500;
inline constexpr std::size_t kValueMaxChars = 2000;
inline constexpr std::size_t kPromptRuleMaxChars = 400;
// Recall query budget (R4-S2): the query reaches the scoring loops
// (tokenize, per-channel admission, df/tf passes over the whole bank), and
// the MCP/hook frame guards admit up to 8 MiB. An unclipped query is a CPU
// denial of service (O(query terms x bank x row terms)), so the core entry
// clips to a fixed generic code-point budget exactly like the key/value
// caps. Normal prompts are far below this; results for in-budget queries are
// unchanged.
inline constexpr std::size_t kQueryMaxChars = 4000;
inline constexpr int kSessionBucketsMax = 50;

// Busy-timeout split (plan addendum): hooks fail open at 250 ms;
// admin/migrate keep the oracle's 5000 ms.
inline constexpr int kBusyTimeoutAdminMs = 5000;
inline constexpr int kBusyTimeoutHookMs = 250;

// Neural admission (plan addendum; enforced by the recall unit, declared here
// so every later unit shares one definition).
inline constexpr double kNeuralActivationGate = 0.55;
inline constexpr double kNeuralSpreadGate = 0.45;
inline constexpr int kNeuralExtraRowsCap = 2;
inline constexpr double kNeuralBonusCap = 0.60;
inline constexpr double kWAnchor = 0.35;
inline constexpr double kWSpread = 0.25;

// Semantic admission (T8b). A calibrated, ABSOLUTE cosine floor on the stored
// key/value vectors: the frozen fusion can never admit a zero-lexical-overlap row
// (kNeuralActivationGate 0.55 > kWAnchor 0.35 with a zero spread), so the
// semantic evidence gets its own gate instead of bending the cofire contract.
//
// kSemanticFloor is PROVISIONAL and artifact-specific: pinned for the blink
// artifact only, derived from the disjoint calibration fixture
// native_tests/fixtures/multilingual/semantic_calibration.json (provenance in
// golden_metadata.json and models/blink-multilingual-64M/blink_manifest.json).
// Measured calibration maximum 0.3069 over 75 probes x 75 memories, rounded UP
// to 0.31. It is NOT fitted to the T0 evaluation negatives (their peak, 0.2747,
// is only a post-hoc validation that this floor also keeps them empty) and must
// be re-derived for any other encoder identity; the limitation is recorded in
// the T8b fix report.
inline constexpr double kSemanticFloor = 0.31;
// Ranking-only contribution of the semantic evidence, in [0, kNeuralBonusCap].
// The public `similarity` of a semantic-only row stays 0.0: the text channel did
// not support it, so the hint must not claim a lexical score.
inline constexpr double kSemanticWeight = 0.60;

// ---------------------------------------------------------------------------
// DbError
// ---------------------------------------------------------------------------

class DbError : public std::runtime_error {
public:
    DbError(std::string kind, const std::string& message)
        : std::runtime_error(message), kind_(std::move(kind)) {}

    // Python exception class name: "ValueError", "OperationalError",
    // "DatabaseError", "IntegrityError", "NotADatabaseError", "TypeError".
    [[nodiscard]] const std::string& kind() const noexcept { return kind_; }

    // `{"status":"error","error":"<kind>: <message>"}` — CLI failure payload.
    [[nodiscard]] json to_error_json() const;

private:
    std::string kind_;
};

[[noreturn]] void raise_value_error(const std::string& message);
[[noreturn]] void raise_database_error(const std::string& message);
[[noreturn]] void raise_integrity_error(const std::string& message);
[[noreturn]] void raise_not_a_database_error(const std::string& message);

// Map a SQLite result code + connection message onto the oracle's exception
// kind. SQLITE_CONSTRAINT -> IntegrityError, SQLITE_NOTADB -> NotADatabaseError,
// SQLITE_CORRUPT -> DatabaseError, everything else -> OperationalError.
[[noreturn]] void raise_sqlite_error(int sqlite_rc, sqlite3* db,
                                     std::string_view context);

// ---------------------------------------------------------------------------
// SQL value model (generic helpers; no engine-specific row type)
// ---------------------------------------------------------------------------

using Blob = std::vector<std::uint8_t>;

// NULL | INTEGER | REAL | TEXT | BLOB — exactly the five SQLite storage
// classes, so a helper can bind and read any column without a second model.
using SqlValue = std::variant<std::nullptr_t, std::int64_t, double, std::string,
                              Blob>;

// One result row: parallel name/value vectors (ordered as the SELECT list).
struct SqlRow {
    std::vector<std::string> names;
    std::vector<SqlValue> values;

    [[nodiscard]] const SqlValue* find(std::string_view name) const noexcept;
    [[nodiscard]] bool has(std::string_view name) const noexcept {
        return find(name) != nullptr;
    }
    // Typed readers; throw TypeError when the column is missing or of the
    // wrong storage class (mirrors sqlite3's strict column API).
    [[nodiscard]] std::int64_t get_int(std::string_view name) const;
    [[nodiscard]] double get_real(std::string_view name) const;
    [[nodiscard]] std::string get_text(std::string_view name) const;
    [[nodiscard]] Blob get_blob(std::string_view name) const;
    [[nodiscard]] bool is_null(std::string_view name) const;
};

// ---------------------------------------------------------------------------
// Statement (RAII sqlite3_stmt)
// ---------------------------------------------------------------------------

// Move-only owner of one prepared statement. Binding uses 1-based indices.
// step() returns true while a row is available; false after SQLITE_DONE.
// Any SQLite error throws DbError (OperationalError by default).
class Statement {
public:
    Statement() noexcept = default;
    explicit Statement(sqlite3_stmt* stmt) noexcept : stmt_(stmt) {}
    ~Statement();

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    Statement(Statement&& other) noexcept;
    Statement& operator=(Statement&& other) noexcept;

    [[nodiscard]] bool valid() const noexcept { return stmt_ != nullptr; }
    [[nodiscard]] sqlite3_stmt* get() const noexcept { return stmt_; }
    // Releases ownership without finalizing (caller takes responsibility).
    [[nodiscard]] sqlite3_stmt* release() noexcept;

    void bind(int index, std::nullptr_t);
    void bind(int index, std::int64_t value);
    void bind(int index, double value);
    void bind(int index, std::string_view value);
    void bind(int index, const Blob& value);
    void bind(int index, const SqlValue& value);
    // Convenience: binds a C string as TEXT (nullptr -> NULL).
    void bind(int index, const char* value);

    // Advances to the next row. True = SQLITE_ROW, false = SQLITE_DONE.
    // Throws on any other result code.
    bool step();
    void reset();
    void clear_bindings();

    [[nodiscard]] int column_count() const;
    [[nodiscard]] std::string column_name(int index) const;
    [[nodiscard]] bool column_is_null(int index) const;
    [[nodiscard]] std::int64_t column_int(int index) const;
    [[nodiscard]] double column_real(int index) const;
    [[nodiscard]] std::string column_text(int index) const;
    [[nodiscard]] Blob column_blob(int index) const;
    [[nodiscard]] SqlValue column_value(int index) const;
    // Materialize the current row with column names attached.
    [[nodiscard]] SqlRow row() const;

private:
    sqlite3_stmt* stmt_ = nullptr;
};

// ---------------------------------------------------------------------------
// Open / option structs (nlohmann JSON at the boundary)
// ---------------------------------------------------------------------------

// How the Database opens. `home` empty means resolve via crow_home()
// (CROW_HOME or ~/.crow-memory). busy_timeout_ms defaults to the admin value;
// hook paths pass kBusyTimeoutHookMs.
struct OpenOptions {
    std::filesystem::path home;
    int busy_timeout_ms = kBusyTimeoutAdminMs;

    [[nodiscard]] json to_json() const;
    [[nodiscard]] static OpenOptions from_json(const json& j);
};

// recall() arguments. Equivalent of the Python signature:
//   recall(query, register="all", domain="all", top_k=2, fmt="hint",
//          project=None, strict_project=False, track_stats=True)
struct RecallOptions {
    std::string query;
    std::string reg = "all";   // "all" or one of kRegisters; field name is
                               // `register` in JSON (C++ keyword-free alias).
    std::string domain = "all";
    int top_k = 2;
    std::string format = "hint";  // "hint" -> json array; "bias_block" -> str
    std::optional<std::string> project;
    bool strict_project = false;
    bool track_stats = true;

    [[nodiscard]] json to_json() const;
    [[nodiscard]] static RecallOptions from_json(const json& j);
};

// ingest() arguments. Neural vector fields are optional so the ingest unit
// can attach encoder output without a second entry point; when absent the
// row stores NULL vectors (legacy behaviour).
struct IngestOptions {
    std::string key;
    std::string value;
    std::string reg;  // required; one of kRegisters
    std::optional<double> polarity;
    std::optional<int> exit_code;
    bool user_edited = false;
    std::optional<std::string> project;
    std::optional<Blob> key_vec;   // L2-normalized float32 LE blob (CVEC)
    std::optional<Blob> val_vec;
    std::optional<double> surprise;
    // Titans salience transport (native write path only): after a successful
    // INSERT, this finite delta is added to the new row's incoming synapses,
    // clamped to [0, kEligibilityMax]. Merges ignore it, exactly like the
    // neural vectors. Not part of the JSON surface; the post-tool hook sets
    // it programmatically from the Titans gate result.
    std::optional<double> eligibility_delta;

    [[nodiscard]] json to_json() const;
    [[nodiscard]] static IngestOptions from_json(const json& j);
};

// bias_block() arguments (two-tier hint block).
struct BiasOptions {
    std::string query;
    std::string domain = "all";
    std::optional<std::string> project;
    bool strict_project = false;
    int top_k = 3;

    [[nodiscard]] json to_json() const;
    [[nodiscard]] static BiasOptions from_json(const json& j);
};

// Report of what open() actually changed. Second open of an already-upgraded
// database must report every flag false and ddl_statements_executed == 0 —
// that is the "no repeated writes" contract the scratch test pins.
struct SchemaUpgradeReport {
    bool tokens_column_added = false;
    bool key_vec_column_added = false;
    bool val_vec_column_added = false;
    bool surprise_column_added = false;
    int tables_created = 0;            // synapses/register_state/brain_meta
    int ddl_statements_executed = 0;   // ALTER/CREATE statements that ran

    [[nodiscard]] json to_json() const;
    [[nodiscard]] bool empty() const noexcept {
        return ddl_statements_executed == 0;
    }
};

// ---------------------------------------------------------------------------
// Transaction (short BEGIN IMMEDIATE … COMMIT / ROLLBACK)
// ---------------------------------------------------------------------------

class Database;

// RAII transaction. Default is BEGIN IMMEDIATE (plan: every write path).
// commit() ends the transaction; destruction without commit rolls back.
// Nested transactions are refused (SQLite has no savepoints here by design —
// later units keep one short write transaction per public operation).
class Transaction {
public:
    explicit Transaction(Database& db, bool immediate = true);
    ~Transaction();

    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    void commit();
    void rollback() noexcept;
    [[nodiscard]] bool active() const noexcept { return active_; }

private:
    Database* db_ = nullptr;
    bool active_ = false;
};

// ---------------------------------------------------------------------------
// Read-state generation (R4-C3)
// ---------------------------------------------------------------------------

// Snapshot identity of every database fact the recall read caches depend on.
//
//   data_version        SQLite's own counter (PRAGMA data_version): it changes
//                       whenever a commit made by ANOTHER connection becomes
//                       visible here, so a second process (CLI ingest, hook,
//                       sleep) can never be served a stale read.
//   rows_generation     this connection's writes to `memories` / `memories_fts`
//                       (insert, merge/update, delete, migrate, consolidation).
//   synapse_generation  this connection's writes to `synapses`.
//
// The two read caches (FTS5 bm25 in crow_recall.cpp, SYNAPSE adjacency in
// crow_synapse.cpp) key their entries on this token and keep exactly one token
// generation at a time, so a write can never leave a servable stale entry.
// A recall's stats/plasticity transaction is deliberately split: it updates the
// `memories` recall counters without bumping `rows_generation` (the text channel
// keeps hitting) while the co-fire writer does bump `synapse_generation` (the
// diffusion must see the edges it just changed).
struct ReadState {
    std::uint64_t data_version = 0;
    std::uint64_t rows_generation = 0;
    std::uint64_t synapse_generation = 0;

    [[nodiscard]] bool same_rows(const ReadState& other) const noexcept {
        return data_version == other.data_version &&
               rows_generation == other.rows_generation;
    }
    [[nodiscard]] bool same_synapses(const ReadState& other) const noexcept {
        return data_version == other.data_version &&
               synapse_generation == other.synapse_generation;
    }
};

// Process-wide diagnostics of the two read caches. Tests use these to prove the
// intended hit/miss behaviour (a stats-only recall keeps hitting, any ingest or
// synapse write misses); they carry no product semantics.
struct ReadCacheStats {
    std::atomic<std::uint64_t> fts_hits{0};
    std::atomic<std::uint64_t> fts_misses{0};
    std::atomic<std::uint64_t> edge_hits{0};
    std::atomic<std::uint64_t> edge_misses{0};
};

[[nodiscard]] ReadCacheStats& read_cache_stats();

// ---------------------------------------------------------------------------
// Open-maintenance hook (T6 seam)
// ---------------------------------------------------------------------------
//
// apply_open calls this exactly once per open, after the schema is complete
// and before the owner-only permission sweep. It carries the cheap,
// fail-open migrations (versioned token backfill, vector-space identity
// reconciliation) so every entry point (CLI, hook, MCP, installer) gets them
// without duplicating wiring. The hook is invoked through a function pointer
// so this translation unit stays linkable standalone (the schema white-box
// tests link crow_db.cpp without the migration unit): when no unit
// registered a hook the open performs no maintenance at all. The hook must
// never throw; apply_open wraps it in a catch-all so a maintenance fault can
// never break a recall or fail-open hook path.
using OpenMaintenanceHook = void (*)(Database&);

// Registers the process-wide maintenance hook. Passing nullptr unregisters.
// The last registration wins; production registers exactly one (the T6
// migration unit, from a static initializer in the full binary only).
void set_open_maintenance_hook(OpenMaintenanceHook hook) noexcept;

// The registered hook, or nullptr when no migration unit is linked.
[[nodiscard]] OpenMaintenanceHook open_maintenance_hook() noexcept;

// ---------------------------------------------------------------------------
// Database
// ---------------------------------------------------------------------------

class Database {
public:
    // Opens (creating if needed) <home>/crow.db, applies pragmas, runs the
    // idempotent schema, and records a SchemaUpgradeReport. Throws DbError.
    explicit Database(const OpenOptions& options = {});
    // Convenience: resolve home from CROW_HOME / ~/.crow-memory.
    explicit Database(std::filesystem::path home,
                      int busy_timeout_ms = kBusyTimeoutAdminMs);

    ~Database();

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;
    Database(Database&& other) noexcept;
    Database& operator=(Database&& other) noexcept;

    void close() noexcept;
    [[nodiscard]] bool is_open() const noexcept { return db_ != nullptr; }

    // -- paths ---------------------------------------------------------------
    [[nodiscard]] const std::filesystem::path& home() const noexcept {
        return home_;
    }
    [[nodiscard]] const std::filesystem::path& db_path() const noexcept {
        return db_path_;
    }
    [[nodiscard]] std::filesystem::path backups_dir() const;
    // CROW_HOME (trimmed, ~-expanded) or ~/.crow-memory. Empty explicit path
    // means "resolve from the environment".
    [[nodiscard]] static std::filesystem::path resolve_home(
        const std::filesystem::path& explicit_home = {});

    // -- pragmas / busy timeout ---------------------------------------------
    // Re-applies PRAGMA busy_timeout. Hook paths call this with
    // kBusyTimeoutHookMs before a fail-open read; admin stays at 5000.
    void set_busy_timeout(int milliseconds);
    [[nodiscard]] int busy_timeout() const noexcept { return busy_timeout_ms_; }
    [[nodiscard]] std::string journal_mode() const;
    [[nodiscard]] std::string synchronous_mode() const;

    // -- generic statement / query helpers ----------------------------------
    // Const: these never mutate Database members; the SQLite handle itself
    // is an opaque connection the API treats as logically const for reads.
    [[nodiscard]] Statement prepare(std::string_view sql) const;
    // Runs a statement that returns no rows (DDL, UPDATE, INSERT, PRAGMA).
    // Returns sqlite3_changes() after execution.
    [[nodiscard]] std::int64_t execute(
        std::string_view sql, const std::vector<SqlValue>& params = {}) const;
    // Runs a SELECT (or any row-returning statement) to completion.
    [[nodiscard]] std::vector<SqlRow> query(
        std::string_view sql, const std::vector<SqlValue>& params = {}) const;
    // First row of query(), or nullopt when the result is empty.
    [[nodiscard]] std::optional<SqlRow> query_one(
        std::string_view sql, const std::vector<SqlValue>& params = {}) const;
    // Scalar helpers used by stats/schema checks.
    [[nodiscard]] std::int64_t query_int(
        std::string_view sql, const std::vector<SqlValue>& params = {}) const;
    [[nodiscard]] std::string query_text(
        std::string_view sql, const std::vector<SqlValue>& params = {}) const;

    // -- schema / stats helpers ---------------------------------------------
    [[nodiscard]] const SchemaUpgradeReport& last_upgrade() const noexcept {
        return last_upgrade_;
    }
    [[nodiscard]] bool has_table(std::string_view name) const;
    [[nodiscard]] bool has_column(std::string_view table,
                                  std::string_view column) const;
    [[nodiscard]] std::vector<std::string> table_names() const;
    [[nodiscard]] std::vector<std::string> column_names(
        std::string_view table) const;
    // SELECT COUNT(*) FROM <table> (table name is validated against
    // table_names() first — never interpolated from user input).
    [[nodiscard]] std::int64_t count_rows(std::string_view table) const;
    // File size of crow.db in bytes (0 when missing).
    [[nodiscard]] std::uint64_t db_size_bytes() const;
    // Compact stats used by diagnostics/tests: row counts, table presence,
    // pragmas, upgrade report. The public stats() action (oracle shape) is
    // defined by the admin unit.
    [[nodiscard]] json schema_stats() const;
    // FTS5 external-content integrity: INSERT … VALUES('integrity-check')
    // returns "ok" when the index matches memories. Any FTS error -> "error".
    [[nodiscard]] std::string fts_integrity_check() const;

    // Raw handle for units that need the SQLite backup API (backup/recover).
    [[nodiscard]] sqlite3* handle() const noexcept { return db_; }

    // -- public engine API (defined by later units; do not edit this header) --
    //
    // recall / bias_block  -> src/db/crow_recall.cpp (or crow_db_recall.cpp)
    // ingest               -> src/db/crow_ingest.cpp
    // admin / stats / rebuild -> src/db/crow_admin.cpp
    //
    // Return shapes match the Python oracle exactly:
    //   recall(hint)         -> json array of 8-key objects
    //   recall(bias_block)   -> json string (same as bias_block())
    //   bias_block()         -> std::string ("" when empty)
    //   ingest()             -> {"status":"ingested"|"merged"|"rejected",...}
    //   admin()              -> action-specific json object
    //   stats()              -> oracle stats() object
    //   rebuild_from_bank()  -> {"status":"ok","memories_rows","fts_rows"}
    //
    // Declared only: no definition lives in crow_db.cpp, so a later unit can
    // define Database::recall/ingest/admin out-of-line without editing this
    // header. The scratch test never calls them, so the linker never needs
    // those symbols.
    [[nodiscard]] json recall(const RecallOptions& options);
    [[nodiscard]] std::string bias_block(const BiasOptions& options = {});
    [[nodiscard]] json ingest(const IngestOptions& options);
    [[nodiscard]] json admin(std::string_view action, const json& args = json::object());
    [[nodiscard]] json stats();
    [[nodiscard]] json rebuild_from_bank();

    // -- read-state generation (R4-C3) ---------------------------------------
    //
    // The token the recall read caches key on. `read_state()` costs one
    // PRAGMA data_version; callers read it once per cache operation.
    [[nodiscard]] ReadState read_state() const;
    // Bumped by every writer that changes what a recall reads. Stats-only
    // writes (recall counters) call neither, so a repeated recall keeps its
    // cached text channel.
    void note_rows_written() noexcept { ++rows_generation_; }
    void note_synapses_written() noexcept { ++synapse_generation_; }
    [[nodiscard]] std::uint64_t rows_generation() const noexcept {
        return rows_generation_;
    }
    [[nodiscard]] std::uint64_t synapse_generation() const noexcept {
        return synapse_generation_;
    }

private:
    friend class Transaction;

    void apply_open(const OpenOptions& options);
    void apply_pragmas();
    void apply_schema();
    // One-shot inventory of tables/indexes/the memories column set taken on
    // open (defined in crow_db.cpp). The ensure_* probes read it instead of
    // re-querying sqlite_master per object, so a fully current file costs two
    // introspection statements, not fifteen.
    struct SchemaSnapshot;
    [[nodiscard]] SchemaSnapshot take_schema_snapshot() const;
    // True when the snapshot already contains every object a full open
    // guarantees, so apply_schema can skip the write transaction entirely.
    [[nodiscard]] static bool schema_complete(const SchemaSnapshot& snapshot);
    // One-time v2.0 -> v2.1 tokens ALTER (guarded by the open snapshot).
    void ensure_tokens_column(const SchemaSnapshot& snapshot);
    // Additive neural columns (key_vec / val_vec / surprise).
    void ensure_neural_columns(const SchemaSnapshot& snapshot);
    // CREATE TABLE IF NOT EXISTS synapses / register_state / brain_meta.
    void ensure_neural_tables(const SchemaSnapshot& snapshot);
    void ensure_base_schema(SchemaSnapshot& snapshot);
    [[nodiscard]] bool table_exists(std::string_view name) const;
    void mark_ddl();

    sqlite3* db_ = nullptr;
    std::filesystem::path home_;
    std::filesystem::path db_path_;
    int busy_timeout_ms_ = kBusyTimeoutAdminMs;
    // This connection's write counters behind ReadState (R4-C3). They are not
    // persisted; the cache they key lives in this process only.
    std::uint64_t rows_generation_ = 0;
    std::uint64_t synapse_generation_ = 0;
    SchemaUpgradeReport last_upgrade_{};
};

}  // namespace crow::db
