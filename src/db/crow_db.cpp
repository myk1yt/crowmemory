// crow_db.cpp - schema, open/close, pragmas, generic SQL helpers (contract S3).
//
// This translation unit implements ONLY the schema/API surface declared in
// crow_db.hpp: open/close, SQLite RAII, pragmas (WAL / NORMAL / busy_timeout),
// the exact v2.1 DDL, the one-time v2.0 tokens ALTER, the additive neural
// columns and tables, generic statement/query/transaction helpers, home/db
// paths and stats helpers.
//
// Database::recall / bias_block / ingest / admin / stats / rebuild_from_bank
// are declared in the header and defined by later units. Leaving them
// undefined here is intentional: nothing in this TU calls them, so the
// linker never needs those symbols.

#include "db/crow_db.hpp"

#include <algorithm>
#include <limits>
#include <set>
#include <system_error>
#include <type_traits>

#include <sqlite3.h>

#ifndef _WIN32
#include <sys/stat.h>
#endif

#include "platform/crow_platform.hpp"

namespace crow::db {

// ---------------------------------------------------------------------------
// Errors
// ---------------------------------------------------------------------------

json DbError::to_error_json() const {
    json out;
    out["status"] = "error";
    out["error"] = kind_ + ": " + what();
    return out;
}

[[noreturn]] void raise_value_error(const std::string& message) {
    throw DbError("ValueError", message);
}

[[noreturn]] void raise_database_error(const std::string& message) {
    throw DbError("DatabaseError", message);
}

[[noreturn]] void raise_integrity_error(const std::string& message) {
    throw DbError("IntegrityError", message);
}

[[noreturn]] void raise_not_a_database_error(const std::string& message) {
    throw DbError("NotADatabaseError", message);
}

[[noreturn]] void raise_sqlite_error(int sqlite_rc, sqlite3* db,
                                     std::string_view context) {
    const char* raw = db != nullptr ? sqlite3_errmsg(db) : sqlite3_errstr(sqlite_rc);
    const std::string message =
        std::string(context) + ": " + (raw != nullptr ? raw : "unknown SQLite error");
    switch (sqlite_rc) {
        case SQLITE_CONSTRAINT:
        case SQLITE_CONSTRAINT_UNIQUE:
        case SQLITE_CONSTRAINT_PRIMARYKEY:
            raise_integrity_error(message);
        case SQLITE_NOTADB:
            raise_not_a_database_error(message);
        case SQLITE_CORRUPT:
        case SQLITE_INTERNAL:
            raise_database_error(message);
        default:
            throw DbError("OperationalError", message);
    }
}

// ---------------------------------------------------------------------------
// SqlRow
// ---------------------------------------------------------------------------

const SqlValue* SqlRow::find(std::string_view name) const noexcept {
    for (std::size_t i = 0; i < names.size() && i < values.size(); ++i) {
        if (names[i] == name) {
            return &values[i];
        }
    }
    return nullptr;
}

namespace {

const SqlValue& require_column(const SqlRow& row, std::string_view name) {
    const SqlValue* v = row.find(name);
    if (v == nullptr) {
        raise_value_error("no column named '" + std::string(name) + "'");
    }
    return *v;
}

}  // namespace

std::int64_t SqlRow::get_int(std::string_view name) const {
    const SqlValue& v = require_column(*this, name);
    if (const auto* i = std::get_if<std::int64_t>(&v)) {
        return *i;
    }
    if (const auto* d = std::get_if<double>(&v)) {
        return static_cast<std::int64_t>(*d);
    }
    if (std::holds_alternative<std::nullptr_t>(v)) {
        return 0;
    }
    raise_value_error("column '" + std::string(name) + "' is not INTEGER");
}

double SqlRow::get_real(std::string_view name) const {
    const SqlValue& v = require_column(*this, name);
    if (const auto* d = std::get_if<double>(&v)) {
        return *d;
    }
    if (const auto* i = std::get_if<std::int64_t>(&v)) {
        return static_cast<double>(*i);
    }
    if (std::holds_alternative<std::nullptr_t>(v)) {
        return 0.0;
    }
    raise_value_error("column '" + std::string(name) + "' is not REAL");
}

std::string SqlRow::get_text(std::string_view name) const {
    const SqlValue& v = require_column(*this, name);
    if (const auto* s = std::get_if<std::string>(&v)) {
        return *s;
    }
    if (std::holds_alternative<std::nullptr_t>(v)) {
        return {};
    }
    raise_value_error("column '" + std::string(name) + "' is not TEXT");
}

Blob SqlRow::get_blob(std::string_view name) const {
    const SqlValue& v = require_column(*this, name);
    if (const auto* b = std::get_if<Blob>(&v)) {
        return *b;
    }
    if (std::holds_alternative<std::nullptr_t>(v)) {
        return {};
    }
    raise_value_error("column '" + std::string(name) + "' is not BLOB");
}

bool SqlRow::is_null(std::string_view name) const {
    const SqlValue* v = find(name);
    return v == nullptr || std::holds_alternative<std::nullptr_t>(*v);
}

// ---------------------------------------------------------------------------
// Statement
// ---------------------------------------------------------------------------

Statement::~Statement() {
    if (stmt_ != nullptr) {
        sqlite3_finalize(stmt_);
        stmt_ = nullptr;
    }
}

Statement::Statement(Statement&& other) noexcept : stmt_(other.stmt_) {
    other.stmt_ = nullptr;
}

Statement& Statement::operator=(Statement&& other) noexcept {
    if (this != &other) {
        if (stmt_ != nullptr) {
            sqlite3_finalize(stmt_);
        }
        stmt_ = other.stmt_;
        other.stmt_ = nullptr;
    }
    return *this;
}

sqlite3_stmt* Statement::release() noexcept {
    sqlite3_stmt* out = stmt_;
    stmt_ = nullptr;
    return out;
}

void Statement::bind(int index, std::nullptr_t) {
    if (stmt_ == nullptr) {
        raise_database_error("bind on empty statement");
    }
    const int rc = sqlite3_bind_null(stmt_, index);
    if (rc != SQLITE_OK) {
        raise_sqlite_error(rc, sqlite3_db_handle(stmt_), "sqlite3_bind_null");
    }
}

void Statement::bind(int index, std::int64_t value) {
    if (stmt_ == nullptr) {
        raise_database_error("bind on empty statement");
    }
    const int rc = sqlite3_bind_int64(stmt_, index, value);
    if (rc != SQLITE_OK) {
        raise_sqlite_error(rc, sqlite3_db_handle(stmt_), "sqlite3_bind_int64");
    }
}

void Statement::bind(int index, double value) {
    if (stmt_ == nullptr) {
        raise_database_error("bind on empty statement");
    }
    const int rc = sqlite3_bind_double(stmt_, index, value);
    if (rc != SQLITE_OK) {
        raise_sqlite_error(rc, sqlite3_db_handle(stmt_), "sqlite3_bind_double");
    }
}

void Statement::bind(int index, std::string_view value) {
    if (stmt_ == nullptr) {
        raise_database_error("bind on empty statement");
    }
    const int rc = sqlite3_bind_text(stmt_, index, value.data(),
                                     static_cast<int>(value.size()),
                                     SQLITE_TRANSIENT);
    if (rc != SQLITE_OK) {
        raise_sqlite_error(rc, sqlite3_db_handle(stmt_), "sqlite3_bind_text");
    }
}

void Statement::bind(int index, const char* value) {
    if (value == nullptr) {
        bind(index, nullptr);
        return;
    }
    bind(index, std::string_view(value));
}

void Statement::bind(int index, const Blob& value) {
    if (stmt_ == nullptr) {
        raise_database_error("bind on empty statement");
    }
    const int rc = sqlite3_bind_blob(
        stmt_, index, value.empty() ? nullptr : value.data(),
        static_cast<int>(value.size()), SQLITE_TRANSIENT);
    if (rc != SQLITE_OK) {
        raise_sqlite_error(rc, sqlite3_db_handle(stmt_), "sqlite3_bind_blob");
    }
}

void Statement::bind(int index, const SqlValue& value) {
    std::visit(
        [this, index](const auto& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, std::nullptr_t>) {
                bind(index, nullptr);
            } else if constexpr (std::is_same_v<T, std::int64_t>) {
                bind(index, v);
            } else if constexpr (std::is_same_v<T, double>) {
                bind(index, v);
            } else if constexpr (std::is_same_v<T, std::string>) {
                bind(index, std::string_view(v));
            } else {
                bind(index, v);
            }
        },
        value);
}

bool Statement::step() {
    if (stmt_ == nullptr) {
        raise_database_error("step on empty statement");
    }
    const int rc = sqlite3_step(stmt_);
    if (rc == SQLITE_ROW) {
        return true;
    }
    if (rc == SQLITE_DONE) {
        return false;
    }
    raise_sqlite_error(rc, sqlite3_db_handle(stmt_), "sqlite3_step");
}

void Statement::reset() {
    if (stmt_ == nullptr) {
        return;
    }
    const int rc = sqlite3_reset(stmt_);
    if (rc != SQLITE_OK) {
        raise_sqlite_error(rc, sqlite3_db_handle(stmt_), "sqlite3_reset");
    }
}

void Statement::clear_bindings() {
    if (stmt_ == nullptr) {
        return;
    }
    const int rc = sqlite3_clear_bindings(stmt_);
    if (rc != SQLITE_OK) {
        raise_sqlite_error(rc, sqlite3_db_handle(stmt_), "sqlite3_clear_bindings");
    }
}

int Statement::column_count() const {
    if (stmt_ == nullptr) {
        raise_database_error("column_count on empty statement");
    }
    return sqlite3_column_count(stmt_);
}

std::string Statement::column_name(int index) const {
    if (stmt_ == nullptr) {
        raise_database_error("column_name on empty statement");
    }
    const char* name = sqlite3_column_name(stmt_, index);
    return name != nullptr ? std::string(name) : std::string{};
}

bool Statement::column_is_null(int index) const {
    if (stmt_ == nullptr) {
        raise_database_error("column_is_null on empty statement");
    }
    return sqlite3_column_type(stmt_, index) == SQLITE_NULL;
}

std::int64_t Statement::column_int(int index) const {
    if (stmt_ == nullptr) {
        raise_database_error("column_int on empty statement");
    }
    return sqlite3_column_int64(stmt_, index);
}

double Statement::column_real(int index) const {
    if (stmt_ == nullptr) {
        raise_database_error("column_real on empty statement");
    }
    return sqlite3_column_double(stmt_, index);
}

std::string Statement::column_text(int index) const {
    if (stmt_ == nullptr) {
        raise_database_error("column_text on empty statement");
    }
    const auto* text = sqlite3_column_text(stmt_, index);
    const int bytes = sqlite3_column_bytes(stmt_, index);
    if (text == nullptr || bytes <= 0) {
        return {};
    }
    return std::string(reinterpret_cast<const char*>(text),
                       static_cast<std::size_t>(bytes));
}

Blob Statement::column_blob(int index) const {
    if (stmt_ == nullptr) {
        raise_database_error("column_blob on empty statement");
    }
    const void* data = sqlite3_column_blob(stmt_, index);
    const int bytes = sqlite3_column_bytes(stmt_, index);
    if (data == nullptr || bytes <= 0) {
        return {};
    }
    const auto* begin = static_cast<const std::uint8_t*>(data);
    return Blob(begin, begin + bytes);
}

SqlValue Statement::column_value(int index) const {
    if (stmt_ == nullptr) {
        raise_database_error("column_value on empty statement");
    }
    switch (sqlite3_column_type(stmt_, index)) {
        case SQLITE_NULL:
            return nullptr;
        case SQLITE_INTEGER:
            return static_cast<std::int64_t>(sqlite3_column_int64(stmt_, index));
        case SQLITE_FLOAT:
            return sqlite3_column_double(stmt_, index);
        case SQLITE_TEXT:
            return column_text(index);
        case SQLITE_BLOB:
            return column_blob(index);
        default:
            return column_text(index);
    }
}

SqlRow Statement::row() const {
    SqlRow out;
    const int n = column_count();
    out.names.reserve(static_cast<std::size_t>(n));
    out.values.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        out.names.push_back(column_name(i));
        out.values.push_back(column_value(i));
    }
    return out;
}

// ---------------------------------------------------------------------------
// Option / report JSON (nlohmann boundary)
// ---------------------------------------------------------------------------

namespace {

void copy_if_present(const json& j, std::string_view key, auto& field) {
    const auto it = j.find(std::string(key));
    if (it != j.end() && !it->is_null()) {
        field = it->get<std::decay_t<decltype(field)>>();
    }
}

}  // namespace

json OpenOptions::to_json() const {
    json out;
    out["home"] = platform::path_to_utf8(home);
    out["busy_timeout_ms"] = busy_timeout_ms;
    return out;
}

OpenOptions OpenOptions::from_json(const json& j) {
    OpenOptions out;
    if (j.contains("home") && j["home"].is_string()) {
        out.home = platform::path_from_utf8(j["home"].get<std::string>());
    }
    if (j.contains("busy_timeout_ms") && j["busy_timeout_ms"].is_number_integer()) {
        out.busy_timeout_ms = j["busy_timeout_ms"].get<int>();
    }
    return out;
}

json RecallOptions::to_json() const {
    json out;
    out["query"] = query;
    out["register"] = reg;
    out["domain"] = domain;
    out["top_k"] = top_k;
    out["format"] = format;
    if (project.has_value()) {
        out["project"] = *project;
    } else {
        out["project"] = nullptr;
    }
    out["strict_project"] = strict_project;
    out["track_stats"] = track_stats;
    return out;
}

RecallOptions RecallOptions::from_json(const json& j) {
    RecallOptions out;
    copy_if_present(j, "query", out.query);
    if (j.contains("register") && j["register"].is_string()) {
        out.reg = j["register"].get<std::string>();
    }
    copy_if_present(j, "domain", out.domain);
    if (j.contains("top_k") && j["top_k"].is_number()) {
        out.top_k = j["top_k"].get<int>();
    }
    copy_if_present(j, "format", out.format);
    if (j.contains("project") && j["project"].is_string()) {
        out.project = j["project"].get<std::string>();
    }
    if (j.contains("strict_project") && j["strict_project"].is_boolean()) {
        out.strict_project = j["strict_project"].get<bool>();
    }
    if (j.contains("track_stats") && j["track_stats"].is_boolean()) {
        out.track_stats = j["track_stats"].get<bool>();
    }
    return out;
}

json IngestOptions::to_json() const {
    json out;
    out["key"] = key;
    out["value"] = value;
    out["register"] = reg;
    if (polarity.has_value()) {
        out["polarity"] = *polarity;
    } else {
        out["polarity"] = nullptr;
    }
    if (exit_code.has_value()) {
        out["exit_code"] = *exit_code;
    } else {
        out["exit_code"] = nullptr;
    }
    out["user_edited"] = user_edited;
    if (project.has_value()) {
        out["project"] = *project;
    } else {
        out["project"] = nullptr;
    }
    // Vector blobs cross the boundary as arrays of bytes (JSON has no binary).
    if (key_vec.has_value()) {
        out["key_vec"] = *key_vec;
    }
    if (val_vec.has_value()) {
        out["val_vec"] = *val_vec;
    }
    if (surprise.has_value()) {
        out["surprise"] = *surprise;
    }
    return out;
}

IngestOptions IngestOptions::from_json(const json& j) {
    IngestOptions out;
    copy_if_present(j, "key", out.key);
    copy_if_present(j, "value", out.value);
    if (j.contains("register") && j["register"].is_string()) {
        out.reg = j["register"].get<std::string>();
    }
    if (j.contains("polarity") && j["polarity"].is_number()) {
        out.polarity = j["polarity"].get<double>();
    }
    if (j.contains("exit_code") && j["exit_code"].is_number_integer()) {
        out.exit_code = j["exit_code"].get<int>();
    }
    if (j.contains("user_edited") && j["user_edited"].is_boolean()) {
        out.user_edited = j["user_edited"].get<bool>();
    }
    if (j.contains("project") && j["project"].is_string()) {
        out.project = j["project"].get<std::string>();
    }
    if (j.contains("key_vec") && j["key_vec"].is_array()) {
        out.key_vec = j["key_vec"].get<Blob>();
    }
    if (j.contains("val_vec") && j["val_vec"].is_array()) {
        out.val_vec = j["val_vec"].get<Blob>();
    }
    if (j.contains("surprise") && j["surprise"].is_number()) {
        out.surprise = j["surprise"].get<double>();
    }
    return out;
}

json BiasOptions::to_json() const {
    json out;
    out["query"] = query;
    out["domain"] = domain;
    if (project.has_value()) {
        out["project"] = *project;
    } else {
        out["project"] = nullptr;
    }
    out["strict_project"] = strict_project;
    out["top_k"] = top_k;
    return out;
}

BiasOptions BiasOptions::from_json(const json& j) {
    BiasOptions out;
    copy_if_present(j, "query", out.query);
    copy_if_present(j, "domain", out.domain);
    if (j.contains("project") && j["project"].is_string()) {
        out.project = j["project"].get<std::string>();
    }
    if (j.contains("strict_project") && j["strict_project"].is_boolean()) {
        out.strict_project = j["strict_project"].get<bool>();
    }
    if (j.contains("top_k") && j["top_k"].is_number()) {
        out.top_k = j["top_k"].get<int>();
    }
    return out;
}

json SchemaUpgradeReport::to_json() const {
    json out;
    out["tokens_column_added"] = tokens_column_added;
    out["key_vec_column_added"] = key_vec_column_added;
    out["val_vec_column_added"] = val_vec_column_added;
    out["surprise_column_added"] = surprise_column_added;
    out["tables_created"] = tables_created;
    out["ddl_statements_executed"] = ddl_statements_executed;
    return out;
}

// ---------------------------------------------------------------------------
// Transaction
// ---------------------------------------------------------------------------

Transaction::Transaction(Database& db, bool immediate) : db_(&db) {
    if (!db.is_open()) {
        raise_database_error("transaction on closed database");
    }
    (void)db.execute(immediate ? "BEGIN IMMEDIATE" : "BEGIN");
    active_ = true;
}

Transaction::~Transaction() {
    rollback();
}

void Transaction::commit() {
    if (!active_ || db_ == nullptr) {
        return;
    }
    (void)db_->execute("COMMIT");
    active_ = false;
}

void Transaction::rollback() noexcept {
    if (!active_ || db_ == nullptr) {
        return;
    }
    active_ = false;
    try {
        (void)db_->execute("ROLLBACK");
    } catch (...) {
        // Destructor must not throw; the connection is still usable for the
        // next short transaction (SQLite auto-rolls-back on close).
    }
}

// ---------------------------------------------------------------------------
// Schema DDL (exact v2.1 + proposal §6.3 neural additions)
// ---------------------------------------------------------------------------

namespace {

// Python oracle core/crow_db.py `_SCHEMA`, verbatim structure. `tokens TEXT`
// is the v2.1 marker; databases created before v2.1 gain it via ALTER.
constexpr const char* kBaseSchema = R"SQL(
CREATE TABLE IF NOT EXISTS memories (
    id               INTEGER PRIMARY KEY AUTOINCREMENT,
    entry_uid        TEXT NOT NULL UNIQUE,
    register         TEXT NOT NULL,
    key_text         TEXT NOT NULL,
    value_text       TEXT NOT NULL,
    project          TEXT,
    polarity_net     REAL NOT NULL,
    importance       REAL NOT NULL DEFAULT 1.0,
    ingest_count     INTEGER NOT NULL DEFAULT 1,
    recall_hits      INTEGER NOT NULL DEFAULT 0,
    status           TEXT NOT NULL DEFAULT 'active',
    supersedes_uid   TEXT,
    created_at       REAL NOT NULL,
    updated_at       REAL NOT NULL,
    last_recalled_at REAL NOT NULL DEFAULT 0.0,
    tokens           TEXT,
    UNIQUE(register, key_text)
);
CREATE VIRTUAL TABLE IF NOT EXISTS memories_fts USING fts5(
    key_text,
    value_text,
    content='memories',
    content_rowid='id',
    tokenize='unicode61'
);
CREATE TABLE IF NOT EXISTS entry_evolve_hits (
    entry_uid        TEXT PRIMARY KEY,
    distinct_queries TEXT NOT NULL DEFAULT '[]',
    session_buckets  TEXT NOT NULL DEFAULT '[]',
    sim_sum          REAL NOT NULL DEFAULT 0.0,
    last_seen        REAL NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_memories_register_status
    ON memories(register, status);
)SQL";

// Proposal §6.3 + architect-report step5preview §5.1. Idempotent CREATE IF
// NOT EXISTS; columns are added by separate guarded ALTERs.
constexpr const char* kSynapsesSchema = R"SQL(
CREATE TABLE IF NOT EXISTS synapses (
    src_uid       TEXT NOT NULL,
    dst_uid       TEXT NOT NULL,
    edge_type     TEXT NOT NULL,
    weight        REAL NOT NULL DEFAULT 0.1,
    eligibility   REAL NOT NULL DEFAULT 0.0,
    last_fired_at REAL NOT NULL,
    PRIMARY KEY (src_uid, dst_uid, edge_type)
);
CREATE INDEX IF NOT EXISTS idx_synapses_src ON synapses(src_uid, weight DESC);
CREATE INDEX IF NOT EXISTS idx_synapses_dst ON synapses(dst_uid);
)SQL";

constexpr const char* kRegisterStateSchema = R"SQL(
CREATE TABLE IF NOT EXISTS register_state (
    register      TEXT PRIMARY KEY,
    dim           INTEGER NOT NULL,
    sample_count  INTEGER NOT NULL DEFAULT 0,
    centroid_k    BLOB,
    centroid_v    BLOB,
    surprise_mlp  BLOB,
    updated_at    REAL NOT NULL
);
)SQL";

constexpr const char* kBrainMetaSchema = R"SQL(
CREATE TABLE IF NOT EXISTS brain_meta (
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
);
)SQL";

}  // namespace

// ---------------------------------------------------------------------------
// Owner-only permissions (R3-S8)
// ---------------------------------------------------------------------------

namespace {

// The bank stores personal context, but SQLite creates crow.db and its
// -wal/-shm companions itself and the admin backup path (SQLite backup API)
// creates rotated backup files, all with the process umask — 0644 under the
// usual umask 022, readable by any local POSIX account. Restrict every
// artifact to the owner. Best-effort by design: a failed chmod must never
// fail an open. Windows ACLs are profile-scoped, so the restriction is
// POSIX-only and this is a no-op there.
#ifdef _WIN32
void restrict_owner_only(const std::filesystem::path&, bool) {}
#else
void restrict_owner_only(const std::filesystem::path& path, bool directory) {
    const std::string utf8 = platform::path_to_utf8(path);
    (void)::chmod(utf8.c_str(), directory ? 0700 : 0600);
}
#endif

void restrict_home_tree_owner_only(const std::filesystem::path& home,
                                   const std::filesystem::path& db_path) {
#ifdef _WIN32
    (void)home;
    (void)db_path;
#else
    restrict_owner_only(db_path, /*directory=*/false);
    std::filesystem::path wal = db_path;
    wal += "-wal";
    restrict_owner_only(wal, /*directory=*/false);
    std::filesystem::path shm = db_path;
    shm += "-shm";
    restrict_owner_only(shm, /*directory=*/false);

    // Backups are written by the admin unit through the SQLite backup API,
    // which never takes a mode, so restrict whatever the backups directory
    // holds on every open — including files an older build left world-readable.
    // Symlinks are skipped: a planted link must not redirect the chmod onto a
    // file outside the home. Every step uses error_code overloads so a
    // permissions sweep can never throw into apply_open.
    std::error_code code;
    std::filesystem::directory_iterator it(home / "backups", code);
    const std::filesystem::directory_iterator end;
    while (!code && it != end) {
        std::error_code type_code;
        const bool symlink = it->is_symlink(type_code);
        const bool regular = !type_code && it->is_regular_file(type_code);
        if (!symlink && !type_code && regular) {
            restrict_owner_only(it->path(), /*directory=*/false);
        }
        it.increment(code);
    }
#endif
}

// Switching to WAL takes an exclusive lock that SQLite's busy handler does
// not retry (observed as an immediate SQLITE_BUSY on "PRAGMA journal_mode =
// WAL" when several connections make their first open at once), so the retry
// has to live here. Only BUSY/LOCKED is retried — a failed mode change either
// raises one of those or returns the old mode as the row — every other error
// rethrows immediately. The budget matches kBusyTimeoutAdminMs.
void switch_to_wal(Database& db) {
    for (int attempt = 0; attempt < 500; ++attempt) {
        sqlite3_stmt* stmt = nullptr;
        const int rc = sqlite3_prepare_v2(db.handle(), "PRAGMA journal_mode = WAL",
                                          -1, &stmt, nullptr);
        if (rc == SQLITE_OK) {
            const int step_rc = sqlite3_step(stmt);
            const auto* text =
                step_rc == SQLITE_ROW ? sqlite3_column_text(stmt, 0) : nullptr;
            const std::string mode = text != nullptr
                                         ? reinterpret_cast<const char*>(text)
                                         : "";
            sqlite3_finalize(stmt);
            if (step_rc == SQLITE_ROW && mode == "wal") {
                return;
            }
            if (step_rc == SQLITE_BUSY || step_rc == SQLITE_LOCKED ||
                step_rc == SQLITE_ROW) {
                platform::sleep_ms(10);
                continue;
            }
            raise_sqlite_error(step_rc, db.handle(), "PRAGMA journal_mode = WAL");
        }
        const int state = sqlite3_errcode(db.handle());
        if (stmt != nullptr) {
            sqlite3_finalize(stmt);
        }
        if (state == SQLITE_BUSY || state == SQLITE_LOCKED) {
            platform::sleep_ms(10);
            continue;
        }
        raise_sqlite_error(state, db.handle(), "PRAGMA journal_mode = WAL");
    }
    raise_database_error(
        "PRAGMA journal_mode = WAL: still contended after the retry budget");
}

}  // namespace

// ---------------------------------------------------------------------------
// Database: open / close / pragmas
// ---------------------------------------------------------------------------

Database::Database(const OpenOptions& options) { apply_open(options); }

Database::Database(std::filesystem::path home, int busy_timeout_ms) {
    OpenOptions options;
    options.home = std::move(home);
    options.busy_timeout_ms = busy_timeout_ms;
    apply_open(options);
}

Database::~Database() { close(); }

Database::Database(Database&& other) noexcept
    : db_(other.db_),
      home_(std::move(other.home_)),
      db_path_(std::move(other.db_path_)),
      busy_timeout_ms_(other.busy_timeout_ms_),
      rows_generation_(other.rows_generation_),
      synapse_generation_(other.synapse_generation_),
      last_upgrade_(other.last_upgrade_) {
    other.db_ = nullptr;
}

Database& Database::operator=(Database&& other) noexcept {
    if (this != &other) {
        close();
        db_ = other.db_;
        home_ = std::move(other.home_);
        db_path_ = std::move(other.db_path_);
        busy_timeout_ms_ = other.busy_timeout_ms_;
        rows_generation_ = other.rows_generation_;
        synapse_generation_ = other.synapse_generation_;
        last_upgrade_ = other.last_upgrade_;
        other.db_ = nullptr;
    }
    return *this;
}

// R4-C3: the token the recall read caches key on. PRAGMA data_version is the
// only cross-process signal SQLite exposes: it increments whenever a commit by
// another connection becomes visible on this one, so a CLI ingest, a hook or a
// sleep run in a second process invalidates the cache without any IPC. The two
// generations are this connection's own counters, bumped by the writers that
// change recall-visible rows or the synapse graph.
ReadState Database::read_state() const {
    ReadState state;
    state.rows_generation = rows_generation_;
    state.synapse_generation = synapse_generation_;
    if (db_ != nullptr) {
        try {
            state.data_version =
                static_cast<std::uint64_t>(query_int("PRAGMA data_version"));
        } catch (const DbError&) {
            // A failed probe must never break a read: an unknown version keeps
            // the token distinct from every cached entry (the cache clears).
            state.data_version = std::numeric_limits<std::uint64_t>::max();
        }
    }
    return state;
}

ReadCacheStats& read_cache_stats() {
    static ReadCacheStats stats;
    return stats;
}

namespace {

// Process-wide storage the setter/getter share. A function-local static keeps
// initialization order irrelevant for the registration unit's constructor.
OpenMaintenanceHook& maintenance_hook_slot() noexcept {
    static OpenMaintenanceHook hook = nullptr;
    return hook;
}

}  // namespace

void set_open_maintenance_hook(OpenMaintenanceHook hook) noexcept {
    maintenance_hook_slot() = hook;
}

OpenMaintenanceHook open_maintenance_hook() noexcept {
    return maintenance_hook_slot();
}

void Database::close() noexcept {
    if (db_ != nullptr) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
    }
}

std::filesystem::path Database::resolve_home(
    const std::filesystem::path& explicit_home) {
    if (!explicit_home.empty()) {
        return explicit_home;
    }
    return platform::crow_home();
}

std::filesystem::path Database::backups_dir() const {
    return home_ / "backups";
}

void Database::set_busy_timeout(int milliseconds) {
    if (db_ == nullptr) {
        raise_database_error("set_busy_timeout on closed database");
    }
    if (milliseconds < 0) {
        milliseconds = 0;
    }
    busy_timeout_ms_ = milliseconds;
    (void)execute("PRAGMA busy_timeout = " + std::to_string(milliseconds));
}

std::string Database::journal_mode() const {
    if (db_ == nullptr) {
        raise_database_error("journal_mode on closed database");
    }
    return query_text("PRAGMA journal_mode");
}

std::string Database::synchronous_mode() const {
    if (db_ == nullptr) {
        raise_database_error("synchronous_mode on closed database");
    }
    return query_text("PRAGMA synchronous");
}

void Database::apply_open(const OpenOptions& options) {
    close();
    last_upgrade_ = SchemaUpgradeReport{};

    home_ = resolve_home(options.home);
    platform::create_directories(home_);
    platform::create_directories(home_ / "backups");
    // Without the owner-only directory mode, group/other file bits inside the
    // home would stay reachable; a failed chmod never fails the open.
    restrict_owner_only(home_, /*directory=*/true);
    restrict_owner_only(home_ / "backups", /*directory=*/true);
    if (!platform::file_exists(home_)) {
        raise_database_error("cannot create CROW_HOME: " +
                             platform::path_to_utf8(home_));
    }
    db_path_ = home_ / "crow.db";

    const std::string utf8_path = platform::path_to_utf8(db_path_);
    const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                      SQLITE_OPEN_FULLMUTEX;
    const int rc = sqlite3_open_v2(utf8_path.c_str(), &db_, flags, nullptr);
    if (rc != SQLITE_OK) {
        const std::string msg =
            db_ != nullptr ? sqlite3_errmsg(db_) : sqlite3_errstr(rc);
        if (db_ != nullptr) {
            sqlite3_close_v2(db_);
            db_ = nullptr;
        }
        if (rc == SQLITE_NOTADB || rc == SQLITE_CORRUPT) {
            raise_not_a_database_error("open " + utf8_path + ": " + msg);
        }
        throw DbError("OperationalError",
                      "open " + utf8_path + ": " + msg);
    }
    // Defense in depth (R4-C2): SQLite keeps load_extension disabled by
    // default, but the compile contract in third_party/README.md requires the
    // database layer to disable it explicitly on every open. SQLITE_OMIT_*
    // stays undefined because this call is the control.
    (void)sqlite3_enable_load_extension(db_, 0);

    busy_timeout_ms_ =
        options.busy_timeout_ms > 0 ? options.busy_timeout_ms
                                    : kBusyTimeoutAdminMs;
    // Busy handler before the WAL conversion: the Python oracle gets the
    // same guarantee from sqlite3.connect(timeout=...), and without it two
    // concurrent first opens race on "PRAGMA journal_mode = WAL" with no
    // wait and one fails with SQLITE_BUSY. apply_pragmas re-applies the
    // same value after WAL/NORMAL, so the pinned pragma order is unchanged.
    (void)execute("PRAGMA busy_timeout = " + std::to_string(busy_timeout_ms_));
    apply_pragmas();
    apply_schema();
    // T6 open maintenance (versioned token backfill / vector-space identity
    // reconciliation) runs before the permission sweep so files the
    // maintenance creates (-wal/-shm companions on POSIX) get swept too. It
    // is fail-open by contract: a maintenance fault must never break an open.
    if (const OpenMaintenanceHook hook = open_maintenance_hook();
        hook != nullptr) {
        try {
            hook(*this);
        } catch (...) {
            // Swallowed deliberately: the next open retries. CROW_DEBUG
            // callers see nothing here by design; the migration unit records
            // the concrete failure reason in its own report path.
        }
    }
    // SQLite created/converted the db and its WAL companions by now; sweep the
    // modes before any caller data touches the files.
    restrict_home_tree_owner_only(home_, db_path_);
}

void Database::apply_pragmas() {
    // Oracle order: WAL, NORMAL, busy_timeout. WAL is persistent; re-applying
    // on an already-WAL file is a no-op that does not dirty pages. The mode
    // change itself is not covered by the busy handler (see switch_to_wal).
    switch_to_wal(*this);
    (void)execute("PRAGMA synchronous = NORMAL");
    (void)execute("PRAGMA busy_timeout = " + std::to_string(busy_timeout_ms_));
}

// Single inventory of the objects apply_schema probes. Membership checks are
// exact-name lookups, so one sqlite_master scan plus one table_info replaces
// the old ladder of per-object queries (15 wrapper statements per open).
struct Database::SchemaSnapshot {
    std::set<std::string> tables;
    std::set<std::string> indexes;
    // memories column names in table order; empty when the table is missing.
    std::vector<std::string> memories_columns;

    [[nodiscard]] bool has_table(std::string_view name) const {
        return tables.find(std::string(name)) != tables.end();
    }
    [[nodiscard]] bool has_index(std::string_view name) const {
        return indexes.find(std::string(name)) != indexes.end();
    }
    [[nodiscard]] bool has_column(std::string_view name) const {
        return std::find(memories_columns.begin(), memories_columns.end(),
                         name) != memories_columns.end();
    }
};

Database::SchemaSnapshot Database::take_schema_snapshot() const {
    SchemaSnapshot snapshot;
    for (const SqlRow& row : query(
             "SELECT name, type FROM sqlite_master WHERE type IN ('table','index')")) {
        if (row.get_text("type") == "table") {
            snapshot.tables.insert(row.get_text("name"));
        } else {
            snapshot.indexes.insert(row.get_text("name"));
        }
    }
    // PRAGMA table_info on a missing table yields zero rows, so the column
    // set doubles as the memories-exists signal.
    for (const SqlRow& row : query("PRAGMA table_info(memories)")) {
        snapshot.memories_columns.push_back(row.get_text("name"));
    }
    return snapshot;
}

// Every object a full open guarantees, exactly what the ensure_* ladder would
// create. Read-only opens (recall hooks) must return from apply_schema without
// touching the write lock when this inventory is complete.
bool Database::schema_complete(const Database::SchemaSnapshot& snapshot) {
    return snapshot.has_table("memories") &&
           snapshot.has_table("memories_fts") &&
           snapshot.has_table("entry_evolve_hits") &&
           snapshot.has_index("idx_memories_register_status") &&
           snapshot.has_table("synapses") &&
           snapshot.has_table("register_state") &&
           snapshot.has_table("brain_meta") &&
           snapshot.has_column("tokens") && snapshot.has_column("key_vec") &&
           snapshot.has_column("val_vec") && snapshot.has_column("surprise");
}

void Database::apply_schema() {
    // R4-C1: the open path is recall-visible, so it must stay read-only when
    // the schema is complete (binding plan: read-only recall never opens a
    // write transaction). Inventory WITHOUT any transaction first; only when
    // something is missing take BEGIN IMMEDIATE and re-snapshot under the
    // lock, so every ensure_* decision still sees the locked state: at most
    // one connection performs each ALTER, and a second open of an upgraded
    // file still reports zero DDL.
    SchemaSnapshot snapshot = take_schema_snapshot();
    if (schema_complete(snapshot)) {
        return;
    }
    Transaction txn(*this);
    snapshot = take_schema_snapshot();
    ensure_base_schema(snapshot);
    ensure_tokens_column(snapshot);
    ensure_neural_columns(snapshot);
    ensure_neural_tables(snapshot);
    txn.commit();
}

void Database::mark_ddl() {
    ++last_upgrade_.ddl_statements_executed;
    // A schema change (fresh create, v2.0 tokens ALTER, neural columns/tables)
    // can change what a recall reads, so it invalidates both read caches the
    // same way a row write does (R4-C3).
    note_rows_written();
    note_synapses_written();
}

bool Database::table_exists(std::string_view name) const {
    if (db_ == nullptr) {
        raise_database_error("table_exists on closed database");
    }
    auto rows = query(
        "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ? LIMIT 1",
        {SqlValue(std::string(name))});
    return !rows.empty();
}

bool Database::has_table(std::string_view name) const {
    return table_exists(name);
}

bool Database::has_column(std::string_view table,
                          std::string_view column) const {
    if (db_ == nullptr) {
        raise_database_error("has_column on closed database");
    }
    // PRAGMA table_info does not accept bound parameters; the table name is
    // validated against sqlite_master first so it is never raw user input.
    if (!table_exists(table)) {
        return false;
    }
    auto rows = query("PRAGMA table_info(" + std::string(table) + ")");
    for (const auto& row : rows) {
        if (row.get_text("name") == column) {
            return true;
        }
    }
    return false;
}

void Database::ensure_base_schema(SchemaSnapshot& snapshot) {
    // CREATE IF NOT EXISTS runs only when the object is missing, so a second
    // open of an already-upgraded file performs zero DDL statements.
    if (!snapshot.has_table("memories")) {
        // Fresh database (or a foreign file with no memories table): create
        // the full v2.1 base schema in one go, then re-inventory so the
        // column/table probes below see the new objects.
        (void)execute(kBaseSchema);
        // memories, memories_fts, entry_evolve_hits, idx_memories_register_status
        last_upgrade_.ddl_statements_executed += 4;
        snapshot = take_schema_snapshot();
        return;
    }
    // Existing memories table: ensure the companion objects one by one.
    if (!snapshot.has_table("memories_fts")) {
        (void)execute(            "CREATE VIRTUAL TABLE IF NOT EXISTS memories_fts USING fts5("
            "key_text, value_text, content='memories', content_rowid='id', "
            "tokenize='unicode61')");
        mark_ddl();
        snapshot.tables.insert("memories_fts");
    }
    if (!snapshot.has_table("entry_evolve_hits")) {
        (void)execute(            "CREATE TABLE IF NOT EXISTS entry_evolve_hits ("
            "entry_uid TEXT PRIMARY KEY,"
            "distinct_queries TEXT NOT NULL DEFAULT '[]',"
            "session_buckets TEXT NOT NULL DEFAULT '[]',"
            "sim_sum REAL NOT NULL DEFAULT 0.0,"
            "last_seen REAL NOT NULL)");
        mark_ddl();
        snapshot.tables.insert("entry_evolve_hits");
    }
    if (!snapshot.has_index("idx_memories_register_status")) {
        (void)execute(            "CREATE INDEX IF NOT EXISTS idx_memories_register_status "
            "ON memories(register, status)");
        mark_ddl();
        snapshot.indexes.insert("idx_memories_register_status");
    }
}

void Database::ensure_tokens_column(const SchemaSnapshot& snapshot) {
    if (snapshot.has_column("tokens")) {
        return;
    }
    // One-time v2.0 -> v2.1 upgrade (plan addendum: exactly one documented
    // ALTER TABLE for tokens on open; never re-run).
    (void)execute("ALTER TABLE memories ADD COLUMN tokens TEXT");
    last_upgrade_.tokens_column_added = true;
    mark_ddl();
}

void Database::ensure_neural_columns(const SchemaSnapshot& snapshot) {
    struct ColumnSpec {
        const char* name;
        const char* ddl;
        bool* flag;
    };
    const ColumnSpec specs[] = {
        {"key_vec", "ALTER TABLE memories ADD COLUMN key_vec BLOB",
         &last_upgrade_.key_vec_column_added},
        {"val_vec", "ALTER TABLE memories ADD COLUMN val_vec BLOB",
         &last_upgrade_.val_vec_column_added},
        {"surprise", "ALTER TABLE memories ADD COLUMN surprise REAL DEFAULT 1.0",
         &last_upgrade_.surprise_column_added},
    };
    for (const auto& spec : specs) {
        if (snapshot.has_column(spec.name)) {
            continue;
        }
        (void)execute(spec.ddl);
        *spec.flag = true;
        mark_ddl();
    }
}

void Database::ensure_neural_tables(const SchemaSnapshot& snapshot) {
    struct TableSpec {
        const char* name;
        const char* ddl;
    };
    const TableSpec specs[] = {
        {"synapses", kSynapsesSchema},
        {"register_state", kRegisterStateSchema},
        {"brain_meta", kBrainMetaSchema},
    };
    for (const auto& spec : specs) {
        if (snapshot.has_table(spec.name)) {
            continue;
        }
        (void)execute(spec.ddl);
        ++last_upgrade_.tables_created;
        mark_ddl();
    }
}

// ---------------------------------------------------------------------------
// Generic statement / query helpers
// ---------------------------------------------------------------------------

Statement Database::prepare(std::string_view sql) const {
    if (db_ == nullptr) {
        raise_database_error("prepare on closed database");
    }
    sqlite3_stmt* stmt = nullptr;
    const int rc = sqlite3_prepare_v2(
        db_, sql.data(), static_cast<int>(sql.size()), &stmt, nullptr);
    if (rc != SQLITE_OK) {
        raise_sqlite_error(rc, db_, "sqlite3_prepare_v2");
    }
    return Statement(stmt);
}

namespace {

void bind_all(Statement& stmt, const std::vector<SqlValue>& params) {
    int index = 1;
    for (const auto& value : params) {
        stmt.bind(index++, value);
    }
}

}  // namespace

std::int64_t Database::execute(std::string_view sql,
                               const std::vector<SqlValue>& params) const {
    if (db_ == nullptr) {
        raise_database_error("execute on closed database");
    }
    if (params.empty()) {
        // Parameterless statements, including multi-statement DDL scripts:
        // sqlite3_exec advances past every ';'-terminated statement, while
        // prepare() alone would run only the first one.
        char* err = nullptr;
        const std::string script(sql);
        const int rc = sqlite3_exec(db_, script.c_str(), nullptr, nullptr, &err);
        if (rc != SQLITE_OK) {
            const std::string message = std::string("sqlite3_exec: ") +
                                        (err != nullptr ? err : "failed");
            sqlite3_free(err);
            if (rc == SQLITE_NOTADB || rc == SQLITE_CORRUPT) {
                raise_not_a_database_error(message);
            }
            if (rc == SQLITE_CONSTRAINT) {
                raise_integrity_error(message);
            }
            throw DbError("OperationalError", message);
        }
        sqlite3_free(err);
        return sqlite3_changes(db_);
    }
    Statement stmt = prepare(sql);
    bind_all(stmt, params);
    while (stmt.step()) {
        // Drain any rows (RETURNING / PRAGMA results); caller ignores them.
    }
    return sqlite3_changes(db_);
}

std::vector<SqlRow> Database::query(std::string_view sql,
                                    const std::vector<SqlValue>& params) const {
    Statement stmt = prepare(sql);
    bind_all(stmt, params);
    std::vector<SqlRow> out;
    while (stmt.step()) {
        out.push_back(stmt.row());
    }
    return out;
}

std::optional<SqlRow> Database::query_one(
    std::string_view sql, const std::vector<SqlValue>& params) const {
    auto rows = query(sql, params);
    if (rows.empty()) {
        return std::nullopt;
    }
    return std::move(rows.front());
}

std::int64_t Database::query_int(std::string_view sql,
                                 const std::vector<SqlValue>& params) const {
    auto row = query_one(sql, params);
    if (!row.has_value()) {
        raise_value_error("query_int: empty result for statement");
    }
    // First column regardless of name (COUNT(*), PRAGMA integers, ...).
    const SqlValue& v = row->values.front();
    if (const auto* i = std::get_if<std::int64_t>(&v)) {
        return *i;
    }
    if (const auto* d = std::get_if<double>(&v)) {
        return static_cast<std::int64_t>(*d);
    }
    if (std::holds_alternative<std::nullptr_t>(v)) {
        return 0;
    }
    raise_value_error("query_int: first column is not numeric");
}

std::string Database::query_text(std::string_view sql,
                                 const std::vector<SqlValue>& params) const {
    auto row = query_one(sql, params);
    if (!row.has_value() || row->values.empty()) {
        return {};
    }
    const SqlValue& v = row->values.front();
    if (const auto* s = std::get_if<std::string>(&v)) {
        return *s;
    }
    if (const auto* i = std::get_if<std::int64_t>(&v)) {
        return std::to_string(*i);
    }
    if (const auto* d = std::get_if<double>(&v)) {
        return std::to_string(*d);
    }
    if (std::holds_alternative<std::nullptr_t>(v)) {
        return {};
    }
    raise_value_error("query_text: first column is not text");
}

// ---------------------------------------------------------------------------
// Stats helpers
// ---------------------------------------------------------------------------

std::vector<std::string> Database::table_names() const {
    auto rows = query(
        "SELECT name FROM sqlite_master WHERE type = 'table' "
        "AND name NOT LIKE 'sqlite_%' ORDER BY name");
    std::vector<std::string> out;
    out.reserve(rows.size());
    for (const auto& row : rows) {
        out.push_back(row.get_text("name"));
    }
    return out;
}

std::vector<std::string> Database::column_names(std::string_view table) const {
    if (!table_exists(table)) {
        raise_value_error("unknown table: " + std::string(table));
    }
    auto rows = query("PRAGMA table_info(" + std::string(table) + ")");
    std::vector<std::string> out;
    out.reserve(rows.size());
    for (const auto& row : rows) {
        out.push_back(row.get_text("name"));
    }
    return out;
}

std::int64_t Database::count_rows(std::string_view table) const {
    const auto tables = table_names();
    if (std::find(tables.begin(), tables.end(), table) == tables.end()) {
        raise_value_error("unknown table: " + std::string(table));
    }
    return query_int("SELECT COUNT(*) FROM " + std::string(table));
}

std::uint64_t Database::db_size_bytes() const {
    if (!platform::file_exists(db_path_)) {
        return 0;
    }
    std::error_code ec;
    const auto size = std::filesystem::file_size(db_path_, ec);
    if (ec) {
        return 0;
    }
    return static_cast<std::uint64_t>(size);
}

json Database::schema_stats() const {
    json out;
    out["home"] = platform::path_to_utf8(home_);
    out["db_path"] = platform::path_to_utf8(db_path_);
    out["db_size_bytes"] = db_size_bytes();
    out["journal_mode"] = journal_mode();
    out["synchronous"] = synchronous_mode();
    out["busy_timeout_ms"] = busy_timeout_ms_;

    json tables = json::object();
    for (const auto& name : table_names()) {
        tables[name] = count_rows(name);
    }
    out["tables"] = tables;

    out["memories_columns"] = column_names("memories");
    out["has_tokens"] = has_column("memories", "tokens");
    out["has_key_vec"] = has_column("memories", "key_vec");
    out["has_val_vec"] = has_column("memories", "val_vec");
    out["has_surprise"] = has_column("memories", "surprise");
    out["fts_integrity"] = fts_integrity_check();
    out["last_upgrade"] = last_upgrade_.to_json();
    return out;
}

std::string Database::fts_integrity_check() const {
    if (!table_exists("memories_fts")) {
        return "missing";
    }
    // FTS5 special INSERT runs the check and reports failure by raising;
    // on success it returns no result row (fts5SpecialInsert -> sqlite3Fts5StorageIntegrity).
    // rank=1 enables the content-table checksum for external-content tables.
    try {
        (void)execute(            "INSERT INTO memories_fts(memories_fts, rank)"
            " VALUES('integrity-check', 1)");
        return "ok";
    } catch (const DbError&) {
        return "error";
    }
}

}  // namespace crow::db
