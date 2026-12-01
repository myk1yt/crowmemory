// crow_admin.cpp - administrative surface of Crow Brain v2 (contract S3/S8/S9).
//
// This translation unit defines exactly three members declared in
// crow_db.hpp: Database::admin() (the oracle's eight actions plus the
// native-only `coverage` action, U3), the compact Database::stats() report
// and Database::rebuild_from_bank().
//
// recall/bias_block belong to the recall unit and ingest to the ingest unit.
// Nothing here references them, so the scratch harness links this file with
// only the schema/API unit plus the text, sanitize, security and platform
// units.
//
// Failure policy is the header's: every refusal is a DbError, the CLI renders
// to_error_json() and exits 1. Nothing in this file prints. Irreversible
// actions route through crow::security (token gate, audit ledger, path
// confinement, prompt quarantine), never through a locally re-derived rule.
//
// Payloads are nlohmann::ordered_json: the Python oracle emits dicts in
// literal order, so diagnostics/drift/evolve/prompt/backup/delete/purge keep
// their key order instead of being alphabetized.

#include "db/crow_db.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <sqlite3.h>

#include "brain/crow_sleep.hpp"
#include "db/crow_security.hpp"
#include "platform/crow_locale.hpp"
#include "platform/crow_locale_data.hpp"
#include "platform/crow_platform.hpp"
#include "text/crow_sanitize.hpp"
#include "text/crow_text.hpp"

namespace crow::db {
namespace {

// ---------------------------------------------------------------------------
// JSON argument helpers (Python defaults / truthiness)
// ---------------------------------------------------------------------------

// `args = args or {}`: the CLI validates the object, a direct API caller may
// still pass null, so a non-object is treated as an empty argument set rather
// than crashing every field lookup.
json as_object(const json& args) {
    return args.is_object() ? args : json::object();
}

std::optional<std::string> string_field(const json& args, std::string_view key) {
    const auto it = args.find(std::string(key));
    if (it == args.end() || !it->is_string()) {
        return std::nullopt;
    }
    return it->get<std::string>();
}

std::string string_field_or(const json& args, std::string_view key,
                           std::string_view fallback) {
    const std::optional<std::string> value = string_field(args, key);
    return value.has_value() ? *value : std::string(fallback);
}

// Python truthiness for a JSON value: null/""/0/[]/{} are false. `confirm_all`
// and `only_status` are consumed with `or`/`bool()` in the oracle, so a caller
// that sends 0 or "" must get the same branch as one that omits the field.
bool truthy(const json& value) {
    if (value.is_null()) {
        return false;
    }
    if (value.is_boolean()) {
        return value.get<bool>();
    }
    if (value.is_number()) {
        return value.get<double>() != 0.0;
    }
    if (value.is_string()) {
        return !value.get_ref<const std::string&>().empty();
    }
    if (value.is_array()) {
        return !value.empty();
    }
    if (value.is_object()) {
        return !value.empty();
    }
    if (value.is_binary()) {
        return !value.get_binary().empty();
    }
    return false;
}

// `isinstance(x, int)` of the oracle with the bool exclusion: booleans are a
// separate JSON type here, so is_number_integer() already excludes them.
bool integer_field(const json& args, std::string_view key, std::int64_t& out) {
    const auto it = args.find(std::string(key));
    if (it == args.end()) {
        return false;
    }
    if (it->is_number_unsigned()) {
        const std::uint64_t value = it->get<std::uint64_t>();
        const auto cap = static_cast<std::uint64_t>(
            std::numeric_limits<std::int64_t>::max());
        out = value > cap ? std::numeric_limits<std::int64_t>::max()
                          : static_cast<std::int64_t>(value);
        return true;
    }
    if (it->is_number_integer()) {
        out = it->get<std::int64_t>();
        return true;
    }
    return false;
}

// {name!r} of the oracle's "Invalid project name" message. Also used wherever
// the oracle formats a non-string JSON value into an error ("Unknown register:
// False").
std::string python_repr(const json& value) {
    if (value.is_string()) {
        return "'" + value.get<std::string>() + "'";
    }
    if (value.is_null()) {
        return "None";
    }
    if (value.is_boolean()) {
        return value.get<bool>() ? "True" : "False";
    }
    return value.dump();
}

// "Unknown <label> action: <value>" shared by prompt/backup/project_info.
std::string sub_action(const json& args, std::string_view label,
                       std::string_view fallback) {
    const auto it = args.find("action");
    if (it == args.end()) {
        return std::string(fallback);
    }
    if (it->is_string()) {
        return it->get<std::string>();
    }
    raise_value_error("Unknown " + std::string(label) + " action: " +
                      python_repr(*it));
}

// Python str.strip() limited to ASCII whitespace (entry_uids, tags and
// action names are ASCII by construction).
std::string trim_ascii(std::string_view text) {
    constexpr std::string_view kSpace{" \t\n\r\v\f"};
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && kSpace.find(text[begin]) != std::string_view::npos) {
        ++begin;
    }
    while (end > begin && kSpace.find(text[end - 1]) != std::string_view::npos) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

// ---------------------------------------------------------------------------
// Value helpers
// ---------------------------------------------------------------------------

// round(x, 4) of the oracle for the reported averages: nearest, ties to even
// (nearbyint honours the default FE_TONEAREST mode).
double round4(double value) {
    if (!std::isfinite(value)) {
        return value;
    }
    return std::nearbyint(value * 10000.0) / 10000.0;
}

// Length of a JSON array stored in a TEXT column. A hand-edited or truncated
// value is not a JSON array and counts as zero hits instead of failing an
// advisory report.
std::size_t json_array_length(std::string_view text) {
    if (text.empty()) {
        return 0;
    }
    const json parsed = json::parse(std::string(text), nullptr, false);
    if (parsed.is_discarded() || !parsed.is_array()) {
        return 0;
    }
    return parsed.size();
}

json sql_value_json(const SqlValue* value) {
    if (value == nullptr) {
        return nullptr;
    }
    if (const auto* integer = std::get_if<std::int64_t>(value)) {
        return *integer;
    }
    if (const auto* real = std::get_if<double>(value)) {
        return *real;
    }
    if (const auto* text = std::get_if<std::string>(value)) {
        return *text;
    }
    if (const auto* blob = std::get_if<Blob>(value)) {
        return *blob;
    }
    return nullptr;
}

std::string path_utf8(const std::filesystem::path& path) {
    return platform::path_to_utf8(path);
}

// time.strftime("%Y%m%d_%H%M%S") from the local clock (CROW_TEST_NOW aware, so
// backup names stay deterministic under test). A broken clock falls back to a
// fixed stamp instead of producing an empty filename component.
std::string backup_stamp() {
    const std::string iso = platform::now_iso8601_seconds();
    std::string digits;
    digits.reserve(14);
    for (const char character : iso) {
        if (character >= '0' && character <= '9') {
            digits.push_back(character);
        }
    }
    if (digits.size() < 14) {
        return std::string("00000000_000000");
    }
    digits.resize(14);
    digits.insert(8, 1, '_');
    return digits;
}

bool is_register_name(std::string_view name) {
    for (const std::string_view candidate : kRegisters) {
        if (candidate == name) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// FTS / schema self-heal after a page-level restore
// ---------------------------------------------------------------------------
//
// `backup recover` replaces every page of the live file, so the restored image
// can be a pre-v2.1 (no `tokens`) or pre-neural (no `key_vec`) database. The
// public Database surface has no "apply missing schema" entry point and
// crow_db.hpp belongs to the schema unit, so this unit carries the frozen
// CREATE IF NOT EXISTS / guarded ALTER statements that crow_db.cpp owns. Every
// one of them is a no-op on a normal restore of a Crow Brain v2 backup; they
// only run when the restored image is genuinely older, and the next process
// open would otherwise perform exactly the same DDL.
constexpr const char* kFtsDdl =
    "CREATE VIRTUAL TABLE IF NOT EXISTS memories_fts USING fts5("
    "key_text, value_text, content='memories', content_rowid='id', "
    "tokenize='unicode61')";
constexpr const char* kEvolveHitsDdl =
    "CREATE TABLE IF NOT EXISTS entry_evolve_hits ("
    "entry_uid TEXT PRIMARY KEY,"
    "distinct_queries TEXT NOT NULL DEFAULT '[]',"
    "session_buckets TEXT NOT NULL DEFAULT '[]',"
    "sim_sum REAL NOT NULL DEFAULT 0.0,"
    "last_seen REAL NOT NULL)";
constexpr const char* kRegisterIndexDdl =
    "CREATE INDEX IF NOT EXISTS idx_memories_register_status "
    "ON memories(register, status)";
constexpr const char* kSynapsesDdl =
    "CREATE TABLE IF NOT EXISTS synapses ("
    "src_uid TEXT NOT NULL, dst_uid TEXT NOT NULL, edge_type TEXT NOT NULL,"
    "weight REAL NOT NULL DEFAULT 0.1, eligibility REAL NOT NULL DEFAULT 0.0,"
    "last_fired_at REAL NOT NULL, PRIMARY KEY (src_uid, dst_uid, edge_type))";
constexpr const char* kRegisterStateDdl =
    "CREATE TABLE IF NOT EXISTS register_state ("
    "register TEXT PRIMARY KEY, dim INTEGER NOT NULL,"
    "sample_count INTEGER NOT NULL DEFAULT 0, centroid_k BLOB,"
    "centroid_v BLOB, surprise_mlp BLOB, updated_at REAL NOT NULL)";
constexpr const char* kBrainMetaDdl =
    "CREATE TABLE IF NOT EXISTS brain_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL)";

bool schema_object_exists(Database& db, std::string_view type,
                          std::string_view name) {
    const auto row = db.query_one(
        "SELECT 1 FROM sqlite_master WHERE type = ? AND name = ? LIMIT 1",
        {SqlValue(std::string(type)), SqlValue(std::string(name))});
    return row.has_value();
}

// SQLite-side errors on a second connection have to be mapped by hand:
// raise_sqlite_error() reads its message from a live handle, and the source
// handle is closed before the throw.
[[noreturn]] void raise_connection_error(int rc, const char* message,
                                         std::string_view context) {
    const std::string text =
        std::string(context) + ": " +
        (message != nullptr ? std::string(message) : std::string(sqlite3_errstr(rc)));
    if (rc == SQLITE_NOTADB) {
        raise_not_a_database_error(text);
    }
    if (rc == SQLITE_CORRUPT) {
        raise_database_error(text);
    }
    if (rc == SQLITE_CONSTRAINT) {
        raise_integrity_error(text);
    }
    throw DbError("OperationalError", text);
}

void prepare_source(sqlite3* source, const char* sql, std::string_view context,
                    sqlite3_stmt** out) {
    const int rc = sqlite3_prepare_v2(source, sql, -1, out, nullptr);
    if (rc != SQLITE_OK) {
        raise_connection_error(rc, sqlite3_errmsg(source), context);
    }
}

bool source_has_memories(sqlite3* source) {
    sqlite3_stmt* stmt = nullptr;
    prepare_source(source,
                   "SELECT 1 FROM sqlite_master WHERE type = 'table' "
                   "AND name = 'memories' LIMIT 1",
                   "backup recover", &stmt);
    const int rc = sqlite3_step(stmt);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE) {
        const std::string message = sqlite3_errmsg(source);
        sqlite3_finalize(stmt);
        raise_connection_error(rc, message.c_str(), "backup recover");
    }
    const bool found = rc == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return found;
}

std::vector<std::string> source_memories_columns(sqlite3* source) {
    sqlite3_stmt* stmt = nullptr;
    prepare_source(source, "PRAGMA table_info(memories)", "backup recover",
                   &stmt);
    std::vector<std::string> columns;
    for (;;) {
        const int rc = sqlite3_step(stmt);
        if (rc == SQLITE_DONE) {
            break;
        }
        if (rc != SQLITE_ROW) {
            const std::string message = sqlite3_errmsg(source);
            sqlite3_finalize(stmt);
            raise_connection_error(rc, message.c_str(), "backup recover");
        }
        const auto* name = sqlite3_column_text(stmt, 1);
        if (name != nullptr) {
            columns.emplace_back(reinterpret_cast<const char*>(name));
        }
    }
    sqlite3_finalize(stmt);
    return columns;
}

// WAL filesystem checkpoint: the newest pages live in crow.db-wal, so a
// snapshot taken before the copy is the only one that is complete on disk.
void checkpoint(Database& db) {
    (void)db.query("PRAGMA wal_checkpoint(TRUNCATE)");
}

// Page-consistent snapshot through the SQLite backup API. A plain file copy of
// crow.db drops whatever still sits in the WAL (and leaves the destination
// without the source's journal state); sqlite3_backup_* reads through the live
// connection and produces a standalone database.
void write_snapshot(const Database& db, const std::filesystem::path& destination) {
    sqlite3* target = nullptr;
    const std::string path = path_utf8(destination);
    const int open_rc = sqlite3_open_v2(
        path.c_str(), &target,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr);
    if (open_rc != SQLITE_OK) {
        const std::string message =
            target != nullptr ? std::string(sqlite3_errmsg(target))
                              : std::string(sqlite3_errstr(open_rc));
        if (target != nullptr) {
            sqlite3_close_v2(target);
        }
        raise_database_error("backup create: " + message);
    }
    sqlite3_backup* backup =
        sqlite3_backup_init(target, "main", db.handle(), "main");
    if (backup == nullptr) {
        const std::string message = sqlite3_errmsg(target);
        sqlite3_close_v2(target);
        raise_database_error("backup create: " + message);
    }
    const int step_rc = sqlite3_backup_step(backup, -1);
    const int finish_rc = sqlite3_backup_finish(backup);
    sqlite3_close_v2(target);
    if (step_rc != SQLITE_DONE || finish_rc != SQLITE_OK) {
        const int cause = step_rc != SQLITE_DONE ? step_rc : finish_rc;
        raise_database_error("backup create: " + std::string(sqlite3_errstr(cause)));
    }
}

// Restore from a read-only source connection, after validating that it really
// is a Crow Memory database. The destination transaction is implicit in the
// backup API, so this must not run inside a Transaction.
void restore_snapshot(Database& db, const std::filesystem::path& source_path) {
    const std::string path = path_utf8(source_path);
    sqlite3* source = nullptr;
    const int open_rc = sqlite3_open_v2(
        path.c_str(), &source, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX,
        nullptr);
    if (open_rc != SQLITE_OK) {
        const std::string message =
            source != nullptr ? std::string(sqlite3_errmsg(source))
                              : std::string(sqlite3_errstr(open_rc));
        if (source != nullptr) {
            sqlite3_close_v2(source);
        }
        raise_connection_error(open_rc, message.c_str(), "backup recover");
    }
    struct SourceCloser {
        sqlite3* handle = nullptr;
        ~SourceCloser() {
            if (handle != nullptr) {
                sqlite3_close_v2(handle);
            }
        }
    } closer{source};

    const bool has_memories = source_has_memories(source);
    const std::vector<std::string> columns =
        has_memories ? source_memories_columns(source) : std::vector<std::string>{};
    const security::SourceCheck check =
        security::validate_recover_source(has_memories, columns);
    if (!check.ok) {
        raise_value_error(check.error);
    }

    sqlite3_backup* backup =
        sqlite3_backup_init(db.handle(), "main", source, "main");
    if (backup == nullptr) {
        raise_database_error("backup recover: " +
                             std::string(sqlite3_errmsg(db.handle())));
    }
    const int step_rc = sqlite3_backup_step(backup, -1);
    const int finish_rc = sqlite3_backup_finish(backup);
    if (step_rc != SQLITE_DONE || finish_rc != SQLITE_OK) {
        const int cause = step_rc != SQLITE_DONE ? step_rc : finish_rc;
        raise_database_error("backup recover: " + std::string(sqlite3_errstr(cause)));
    }
}

// Re-apply the schema the restored image may predate, then re-index only when
// the FTS table itself was absent (a stale index entry is a recall-quality
// problem, a missing index table is an error every query would raise).
void heal_restored_schema(Database& db) {
    const bool fts_missing = !db.has_table("memories_fts");
    {
        // R4-S12: the whole heal is one all-or-nothing transaction. A
        // mid-heal failure used to keep the ALTERs that had already run,
        // leaving a half-healed bank whose next open would replay a
        // different subset of DDL. The FTS resync is inlined because
        // rebuild_from_bank() opens its own Transaction and nested
        // transactions are refused by design.
        Transaction transaction(db);

        struct ColumnSpec {
            const char* name;
            const char* ddl;
        };
        constexpr ColumnSpec kColumns[] = {
            {"tokens", "ALTER TABLE memories ADD COLUMN tokens TEXT"},
            {"key_vec", "ALTER TABLE memories ADD COLUMN key_vec BLOB"},
            {"val_vec", "ALTER TABLE memories ADD COLUMN val_vec BLOB"},
            {"surprise", "ALTER TABLE memories ADD COLUMN surprise REAL DEFAULT 1.0"},
        };
        for (const ColumnSpec& column : kColumns) {
            if (!db.has_column("memories", column.name)) {
                (void)db.execute(column.ddl);
            }
        }

        struct ObjectSpec {
            const char* type;
            const char* name;
            const char* ddl;
        };
        constexpr ObjectSpec kObjects[] = {
            {"table", "memories_fts", kFtsDdl},
            {"table", "entry_evolve_hits", kEvolveHitsDdl},
            {"table", "synapses", kSynapsesDdl},
            {"table", "register_state", kRegisterStateDdl},
            {"table", "brain_meta", kBrainMetaDdl},
            {"index", "idx_memories_register_status", kRegisterIndexDdl},
        };
        for (const ObjectSpec& object : kObjects) {
            if (!schema_object_exists(db, object.type, object.name)) {
                (void)db.execute(object.ddl);
            }
        }

        if (fts_missing) {
            // 'rebuild' is the FTS5 special command that rescans the content
            // table; a manual DELETE + INSERT can leave the index malformed.
            (void)db.execute(
                "INSERT INTO memories_fts(memories_fts) VALUES('rebuild')");
        }
        transaction.commit();
    }
    if (fts_missing) {
        db.note_rows_written();  // R4-C3: the index was rebuilt
    }
}

// ---------------------------------------------------------------------------
// Row removal (FTS + evolve-hit cascade)
// ---------------------------------------------------------------------------

// External-content FTS5 must be synced with the special 'delete' command
// carrying the OLD column values; a plain DELETE leaves orphaned index entries
// on some SQLite builds (oracle `_remove_row`).
void remove_row(Database& db, const SqlRow& row) {
    const std::int64_t id = row.get_int("id");
    const std::string key_text = row.get_text("key_text");
    const std::string value_text = row.get_text("value_text");
    const std::string entry_uid = row.get_text("entry_uid");
    (void)db.execute(
        "INSERT INTO memories_fts(memories_fts, rowid, key_text, value_text)"
        " VALUES('delete', ?, ?, ?)",
        {SqlValue(id), SqlValue(key_text), SqlValue(value_text)});
    (void)db.execute("DELETE FROM entry_evolve_hits WHERE entry_uid = ?",
                     {SqlValue(entry_uid)});
    (void)db.execute("DELETE FROM memories WHERE id = ?", {SqlValue(id)});
    db.note_rows_written();  // R4-C3: rows and their index entries were removed
    db.note_synapses_written();
}

// The oracle's SELECT-list for a row it is about to delete or report.
constexpr const char* kRowColumns =
    "id, entry_uid, register, key_text, value_text, polarity_net, importance,"
    " ingest_count, status";

constexpr const char* kScoredRowColumns =
    "e.entry_uid AS entry_uid, e.distinct_queries AS distinct_queries,"
    " e.sim_sum AS sim_sum, m.register AS register, m.key_text AS key_text";

// ---------------------------------------------------------------------------
// diagnostics
// ---------------------------------------------------------------------------

json admin_diagnostics(Database& db) {
    json by_register = json::object();
    json by_status = json::object();
    std::int64_t total = 0;
    for (const SqlRow& row : db.query(
             "SELECT register, status, COUNT(*) AS c FROM memories"
             " GROUP BY register, status")) {
        const std::string reg = row.get_text("register");
        const std::string status = row.get_text("status");
        const std::int64_t count = row.get_int("c");
        const std::int64_t seen_register =
            by_register.contains(reg) ? by_register[reg].get<std::int64_t>() : 0;
        by_register[reg] = seen_register + count;
        const std::int64_t seen_status =
            by_status.contains(status) ? by_status[status].get<std::int64_t>() : 0;
        by_status[status] = seen_status + count;
        total += count;
    }

    json out;
    out["home"] = path_utf8(db.home());
    out["db_path"] = path_utf8(db.db_path());
    out["db_size_bytes"] = static_cast<std::int64_t>(db.db_size_bytes());
    out["total_rows"] = total;
    out["by_register"] = by_register;
    out["by_status"] = by_status;
    // MIN/MAX return NULL on an empty bank; the oracle reports None there.
    const auto bounds = db.query_one(
        "SELECT MIN(created_at) AS o, MAX(updated_at) AS n FROM memories");
    out["oldest_created_at"] =
        bounds.has_value() ? sql_value_json(bounds->find("o")) : json(nullptr);
    out["newest_updated_at"] =
        bounds.has_value() ? sql_value_json(bounds->find("n")) : json(nullptr);
    return out;
}

// ---------------------------------------------------------------------------
// drift
// ---------------------------------------------------------------------------

struct DriftEntry {
    std::string entry_uid;
    std::string reg;
    std::string key;
    std::int64_t hits = 0;
    double avg_sim = 0.0;
};

json admin_drift(Database& db) {
    std::vector<DriftEntry> low;
    std::int64_t checked = 0;
    const std::string sql =
        std::string("SELECT ") + kScoredRowColumns +
        " FROM entry_evolve_hits e JOIN memories m ON m.entry_uid = e.entry_uid";
    for (const SqlRow& row : db.query(sql)) {
        const std::size_t hits = json_array_length(row.get_text("distinct_queries"));
        if (hits < 3) {
            continue;
        }
        ++checked;
        const double avg_sim = row.get_real("sim_sum") / static_cast<double>(hits);
        if (avg_sim < kSimCutoff) {
            low.push_back(DriftEntry{row.get_text("entry_uid"),
                                     row.get_text("register"),
                                     row.get_text("key_text"),
                                     static_cast<std::int64_t>(hits), round4(avg_sim)});
        }
    }
    std::stable_sort(low.begin(), low.end(),
                     [](const DriftEntry& a, const DriftEntry& b) {
                         return a.avg_sim < b.avg_sim;
                     });

    json low_quality = json::array();
    for (const DriftEntry& entry : low) {
        json item;
        item["entry_uid"] = entry.entry_uid;
        item["register"] = entry.reg;
        item["key"] = entry.key;
        item["hits"] = entry.hits;
        item["avg_sim"] = entry.avg_sim;
        low_quality.push_back(std::move(item));
    }

    json out;
    out["checked"] = checked;
    out["low_quality"] = low_quality;
    out["threshold_avg_sim"] = kSimCutoff;
    out["threshold_hits"] = 3;
    return out;
}

// ---------------------------------------------------------------------------
// prompt
// ---------------------------------------------------------------------------

std::string read_prompt_file(const std::filesystem::path& path,
                             std::string_view context) {
    std::string content;
    std::string error;
    if (!platform::read_file(path, content, &error)) {
        throw DbError("OperationalError", std::string(context) + ": " + error);
    }
    return content;
}

// Python opens system_prompt.md in text mode, so a CRLF file (one written by
// the Python edition on Windows) reads back with LF endings, and a lone CR is
// a line terminator too. The native reader works on raw bytes, so it applies
// the same universal-newline translation before reporting or counting.
// `append` deliberately skips it: the oracle appends bytes without rewriting
// what is already on disk.
std::string normalize_newlines(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t index = 0; index < text.size(); ++index) {
        if (text[index] != '\r') {
            out.push_back(text[index]);
            continue;
        }
        out.push_back('\n');
        if (index + 1 < text.size() && text[index + 1] == '\n') {
            ++index;
        }
    }
    return out;
}

json admin_prompt(Database& db, const json& args) {
    const std::filesystem::path path =
        db.home() / std::string(security::kSystemPromptName);
    const std::string sub = sub_action(args, "prompt", "read");

    if (sub == "read") {
        const bool exists = platform::file_exists(path);
        json out;
        out["path"] = path_utf8(path);
        out["exists"] = exists;
        out["content"] = exists
                             ? normalize_newlines(read_prompt_file(path, "prompt read"))
                             : std::string();
        return out;
    }

    if (sub == "append") {
        // Model-reachable write: scrub, force one line, cap, reject
        // section-forging markers, tag [model], audit the append (SEC-1).
        const security::PromptRule rule =
            security::validate_prompt_rule(string_field_or(args, "rule", ""));
        if (!rule.ok) {
            raise_value_error(rule.error);
        }
        std::string content;
        if (platform::file_exists(path)) {
            content = read_prompt_file(path, "prompt append");
        }
        const std::string line = security::quarantine_line(rule.rule);
        content.append(line);
        content.push_back('\n');
        std::string error;
        if (!platform::atomic_write_text(path, content, &error)) {
            throw DbError("OperationalError", "prompt append: " + error);
        }
        (void)security::audit_log(db.home(), "prompt.append", rule.rule);

        json out;
        out["path"] = path_utf8(path);
        out["appended"] = line;
        out["pending"] = true;
        return out;
    }

    if (sub == "approve") {
        // Promotion is the one write the model must never perform on its own
        // line: the token gate runs before the file is even inspected.
        const std::optional<std::string> token = string_field(args, "token");
        const security::TokenGate gate = security::require_admin_token(
            "prompt approve", security::token_argument(token));
        if (!gate.allowed) {
            raise_value_error(gate.error);
        }
        if (!platform::file_exists(path)) {
            raise_value_error("prompt approve: system_prompt.md missing");
        }
        const std::string content = read_prompt_file(path, "prompt approve");
        std::vector<std::string> lines = security::split_lines(content);

        std::optional<std::size_t> one_based_line;
        std::int64_t requested = 0;
        if (integer_field(args, "line", requested)) {
            // An explicit line wins and never falls back to `match` (oracle
            // branch); out-of-range means not found, represented by 0.
            one_based_line = requested >= 1
                                 ? static_cast<std::size_t>(requested)
                                 : std::size_t{0};
        }
        const security::QuarantineTarget target =
            security::locate_quarantined_line(lines, one_based_line,
                                              string_field_or(args, "match", ""));
        if (!target.found) {
            raise_value_error("prompt approve: no pending [model] line matched");
        }

        const std::string approved =
            security::release_quarantine(lines[target.index]);
        lines[target.index] = approved;
        std::string rebuilt;
        for (std::size_t index = 0; index < lines.size(); ++index) {
            if (index > 0) {
                rebuilt.push_back('\n');
            }
            rebuilt.append(lines[index]);
        }
        if (!lines.empty()) {
            rebuilt.push_back('\n');
        }
        std::string error;
        if (!platform::atomic_write_text(path, rebuilt, &error)) {
            throw DbError("OperationalError", "prompt approve: " + error);
        }

        // The audit line names the actor and carries the promoted text itself,
        // so a promoted injection is readable in the ledger.
        const std::string audited = text::code_point_slice(
            approved, 0, security::kPromptRuleMaxChars);
        (void)security::audit_log(
            db.home(), "prompt.approve", audited,
            {{"len", std::to_string(text::code_point_count(audited))},
             {"actor", "token-match"},
             {"rule", audited}});

        json out;
        out["path"] = path_utf8(path);
        out["approved"] = approved;
        out["line"] = static_cast<std::int64_t>(target.index + 1);
        return out;
    }

    if (sub == "stats") {
        const bool exists = platform::file_exists(path);
        const std::string content =
            exists ? normalize_newlines(read_prompt_file(path, "prompt stats"))
                   : std::string();
        std::size_t newlines = 0;
        for (const char character : content) {
            if (character == '\n') {
                ++newlines;
            }
        }
        json out;
        out["path"] = path_utf8(path);
        out["bytes"] = static_cast<std::int64_t>(content.size());
        out["lines"] = static_cast<std::int64_t>(newlines + (content.empty() ? 0 : 1));
        return out;
    }

    raise_value_error("Unknown prompt action: " + sub);
}

// ---------------------------------------------------------------------------
// backup
// ---------------------------------------------------------------------------

json backup_list(const std::filesystem::path& directory) {
    std::vector<std::string> names;
    std::error_code code;
    std::filesystem::directory_iterator iterator(directory, code);
    if (!code) {
        for (const auto& entry : iterator) {
            names.push_back(path_utf8(entry.path().filename()));
        }
    }
    std::sort(names.begin(), names.end());
    json files = json::array();
    for (const std::string& name : names) {
        files.push_back(name);
    }
    json out;
    out["files"] = files;
    return out;
}

json admin_backup_create(Database& db, const json& args) {
    const std::string tag =
        security::sanitize_backup_tag(string_field_or(args, "tag", "manual"));
    const std::filesystem::path directory = db.backups_dir();
    (void)platform::create_directories(directory);
    const std::string stamp = backup_stamp();
    checkpoint(db);

    const std::filesystem::path db_destination =
        directory / ("crow-" + tag + "-" + stamp + ".db");
    write_snapshot(db, db_destination);
    json files = json::array();
    files.push_back(path_utf8(db_destination));

    const std::filesystem::path prompt_path =
        db.home() / std::string(security::kSystemPromptName);
    if (platform::file_exists(prompt_path)) {
        const std::filesystem::path prompt_destination =
            directory / ("system_prompt-" + tag + "-" + stamp + ".md");
        std::string content;
        std::string error;
        if (!platform::read_file(prompt_path, content, &error) ||
            !platform::atomic_write_text(prompt_destination, content, &error)) {
            throw DbError("OperationalError", "backup create: " + error);
        }
        files.push_back(path_utf8(prompt_destination));
    }

    json out;
    out["status"] = "created";
    out["files"] = files;
    return out;
}

json admin_backup_rotate(Database& db) {
    struct Entry {
        std::filesystem::path path;
        std::filesystem::file_time_type stamp;
    };
    std::vector<Entry> entries;
    std::error_code code;
    std::filesystem::directory_iterator iterator(db.backups_dir(), code);
    if (!code) {
        for (const auto& entry : iterator) {
            std::error_code time_code;
            const auto stamp = std::filesystem::last_write_time(entry.path(), time_code);
            entries.push_back(Entry{entry.path(), time_code ? std::filesystem::file_time_type{} : stamp});
        }
    }
    std::stable_sort(entries.begin(), entries.end(),
                     [](const Entry& a, const Entry& b) { return a.stamp < b.stamp; });

    std::vector<std::string> removed;
    std::size_t index = 0;
    while (entries.size() - index > 10) {
        const std::filesystem::path victim = entries[index].path;
        ++index;
        std::error_code type_code;
        if (std::filesystem::is_regular_file(victim, type_code)) {
            std::error_code remove_code;
            std::filesystem::remove(victim, remove_code);
            if (!remove_code) {
                removed.push_back(path_utf8(victim));
            }
        }
    }

    json removed_json = json::array();
    for (const std::string& name : removed) {
        removed_json.push_back(name);
    }
    json out;
    out["status"] = "rotated";
    out["kept"] = static_cast<std::int64_t>(entries.size() - index);
    out["removed"] = removed_json;
    return out;
}

json admin_backup_recover(Database& db, const json& args) {
    // The restore replaces every page of the live bank, so it is an
    // irreversible write: the human gate runs first, before the source is
    // even confined (R3-S1). An unauthenticated caller must learn nothing
    // about the source path, so no filesystem check precedes the gate.
    const std::optional<std::string> token = string_field(args, "token");
    const security::TokenGate gate = security::require_admin_token(
        "backup recover", security::token_argument(token));
    if (!gate.allowed) {
        raise_value_error(gate.error);
    }

    const std::optional<std::string> raw_source = string_field(args, "src");
    const security::ConfinedPath source =
        security::confine_backup_source(db.home(), raw_source.value_or(""));
    if (!source.ok) {
        raise_value_error(source.error);
    }

    // Guard copy: a timestamped snapshot of the live bank, taken before the
    // restore replaces it. `.n` suffixes keep same-second recoveries from
    // clobbering each other.
    std::optional<std::filesystem::path> guard;
    if (platform::file_exists(db.db_path())) {
        checkpoint(db);
        const std::string base =
            path_utf8(db.db_path()) + ".bak." + backup_stamp();
        std::filesystem::path candidate = platform::path_from_utf8(base);
        int suffix = 1;
        while (platform::file_exists(candidate)) {
            candidate = platform::path_from_utf8(base + "." + std::to_string(suffix));
            ++suffix;
        }
        std::error_code copy_code;
        std::filesystem::copy_file(db.db_path(), candidate,
                                   std::filesystem::copy_options::overwrite_existing,
                                   copy_code);
        if (copy_code) {
            throw DbError("OperationalError",
                          "backup recover: guard copy failed: " +
                              copy_code.message());
        }
        guard = candidate;
    }

    restore_snapshot(db, source.path);
    // The backup API replaces every page on this connection, so PRAGMA
    // data_version is unchanged by the restore itself and no row/synapse
    // writer ran: invalidate both read caches immediately after the restore
    // succeeds, before heal_restored_schema can throw, or a long-lived
    // session would keep serving pre-restore FTS/synapse snapshots even
    // though the recover reports an error (R4-F1, R5-F1).
    db.note_rows_written();
    db.note_synapses_written();
    heal_restored_schema(db);
    (void)security::audit_log(db.home(), "backup.recover",
                              path_utf8(source.path.filename()));

    json out;
    out["status"] = "recovered";
    out["from"] = path_utf8(source.path);
    out["guard"] = guard.has_value() ? json(path_utf8(*guard)) : json(nullptr);
    return out;
}

json admin_backup(Database& db, const json& args) {
    const std::string sub = sub_action(args, "backup", "create");
    const std::filesystem::path directory = db.backups_dir();
    if (sub == "create") {
        return admin_backup_create(db, args);
    }
    if (sub == "list") {
        (void)platform::create_directories(directory);
        return backup_list(directory);
    }
    if (sub == "rotate") {
        (void)platform::create_directories(directory);
        return admin_backup_rotate(db);
    }
    if (sub == "recover") {
        return admin_backup_recover(db, args);
    }
    raise_value_error("Unknown backup action: " + sub);
}

// ---------------------------------------------------------------------------
// evolve
// ---------------------------------------------------------------------------

json admin_evolve(Database& db) {
    // The CLS sleep unit owns the consolidation body. The manual action keeps
    // the legacy payload (candidates + frozen thresholds) with the additive
    // "sleep" stats object; promotions land in DB registers only. The caller's
    // Database keeps the admin busy_timeout (5000 ms), so the full
    // deterministic pass runs under the same lock policy as every other
    // admin action.
    return brain::run_evolve(db, platform::now_seconds());
}

// ---------------------------------------------------------------------------
// project_info
// ---------------------------------------------------------------------------

json admin_project_info(Database& db, const json& args) {
    const std::string sub = sub_action(args, "project_info", "list");
    if (sub == "list") {
        json projects = json::object();
        for (const SqlRow& row : db.query(
                 "SELECT project, COUNT(*) AS c FROM memories"
                 " WHERE project IS NOT NULL GROUP BY project")) {
            projects[row.get_text("project")] = row.get_int("c");
        }
        json out;
        out["projects"] = projects;
        return out;
    }
    if (sub == "create") {
        const std::optional<std::string> name = string_field(args, "project_name");
        const std::optional<std::string> slug =
            name.has_value() ? text::project_slug(*name) : std::nullopt;
        if (!slug.has_value()) {
            const auto it = args.find("project_name");
            raise_value_error("Invalid project name: " +
                              python_repr(it == args.end() ? json(nullptr) : *it));
        }
        json out;
        out["status"] = "ok";
        out["project"] = *slug;
        return out;
    }
    raise_value_error("Unknown project_info action: " + sub);
}

// ---------------------------------------------------------------------------
// delete / purge
// ---------------------------------------------------------------------------

json admin_delete(Database& db, const json& args) {
    std::optional<SqlRow> row;
    const std::optional<std::string> entry_uid = string_field(args, "entry_uid");
    if (entry_uid.has_value() && !trim_ascii(*entry_uid).empty()) {
        row = db.query_one(std::string("SELECT ") + kRowColumns +
                               " FROM memories WHERE entry_uid = ?",
                           {SqlValue(trim_ascii(*entry_uid))});
    } else {
        const std::optional<std::string> reg = string_field(args, "register");
        const std::optional<std::string> key_text = string_field(args, "key_text");
        if (reg.has_value() && key_text.has_value()) {
            row = db.query_one(std::string("SELECT ") + kRowColumns +
                                   " FROM memories WHERE register = ?"
                                   " AND key_text = ?",
                               {SqlValue(*reg), SqlValue(text::scrub_text(*key_text))});
        }
    }
    if (!row.has_value()) {
        raise_value_error("delete: no matching memory entry found");
    }
    {
        Transaction transaction(db);
        remove_row(db, *row);
        transaction.commit();
    }
    (void)security::audit_log(db.home(), "delete", row->get_text("entry_uid"));

    json out;
    out["status"] = "deleted";
    out["entry_uid"] = row->get_text("entry_uid");
    out["register"] = row->get_text("register");
    out["key"] = row->get_text("key_text");
    out["polarity_net"] = row->get_real("polarity_net");
    out["importance"] = row->get_real("importance");
    out["ingest_count"] = row->get_int("ingest_count");
    return out;
}

json admin_purge(Database& db, const json& args) {
    std::optional<std::string> register_name;
    const auto register_it = args.find("register");
    if (register_it != args.end() && !register_it->is_null()) {
        if (!register_it->is_string()) {
            raise_value_error("Unknown register: " + python_repr(*register_it));
        }
        register_name = register_it->get<std::string>();
        if (!is_register_name(*register_name)) {
            raise_value_error("Unknown register: " + *register_name);
        }    }

    std::string only_status = "superseded";
    const auto only_it = args.find("only_status");
    if (only_it != args.end() && truthy(*only_it)) {
        if (!only_it->is_string()) {
            raise_value_error(
                "purge only_status must be 'superseded', 'archived' or 'active'");
        }
        only_status = only_it->get<std::string>();
    }
    if (only_status != "superseded" && only_status != "archived" &&
        only_status != "active") {
        raise_value_error(
            "purge only_status must be 'superseded', 'archived' or 'active'");
    }

    bool confirm_all = false;
    const auto confirm_it = args.find("confirm_all");
    if (confirm_it != args.end()) {
        confirm_all = truthy(*confirm_it);
    }
    if (only_status == "active" && !confirm_all) {
        raise_value_error("purging active rows requires confirm_all=true");
    }
    if (confirm_all) {
        // confirm_all is just another JSON field the model can set, so the
        // destructive branch needs the human-held token too (R2-3).
        const std::optional<std::string> token = string_field(args, "token");
        const security::TokenGate gate = security::require_admin_token(
            "purge confirm_all", security::token_argument(token));
        if (!gate.allowed) {
            raise_value_error(gate.error);
        }
    }

    std::vector<std::string> registers;
    if (register_name.has_value()) {
        registers.push_back(*register_name);
    } else {
        for (const std::string_view name : kRegisters) {
            registers.emplace_back(name);
        }
    }
    std::string sql =
        std::string("SELECT ") + kRowColumns +
        " FROM memories WHERE register IN (";
    std::vector<SqlValue> params;
    params.reserve(registers.size());
    for (std::size_t index = 0; index < registers.size(); ++index) {
        if (index > 0) {
            sql.push_back(',');
        }
        sql.push_back('?');
        params.emplace_back(registers[index]);
    }
    sql.push_back(')');
    const std::vector<SqlRow> rows = db.query(sql, params);

    std::int64_t removed = 0;
    {
        Transaction transaction(db);
        for (const SqlRow& row : rows) {
            if (row.get_text("status") != only_status && !confirm_all) {
                continue;
            }
            remove_row(db, row);
            ++removed;
        }
        transaction.commit();
    }
    (void)security::audit_log(
        db.home(), "purge",
        std::string(register_name.has_value() && !register_name->empty()
                        ? *register_name
                        : "all") +
            ":" + only_status + ":removed=" + std::to_string(removed));

    json out;
    out["status"] = "purged";
    out["register"] = register_name.has_value() ? json(*register_name) : json(nullptr);
    out["only_status"] = only_status;
    out["removed"] = removed;
    out["confirm_all"] = confirm_all;
    return out;
}

// ---------------------------------------------------------------------------
// coverage action (plan v3 U3): crow-language-coverage/1
// ---------------------------------------------------------------------------

// Admin-only, read-only. The document is assembled per call from the U1
// runtime locale Snapshot (src/platform/crow_locale) merged by canonical tag
// with the U2 compiled evidence registry (src/platform/crow_locale_data.hpp,
// generated, pinned). Nothing is persisted, no DB row is read or written, and
// no recall/hook path ever calls this. Enumerated entries without evidence
// stay `enumerated`; evidence is never invented for a tag the registry does
// not carry, so the base data can never produce `evaluated`/`gate-passing`
// rows (those rungs need eval:/ci:/gate: refs U5/U7 append to the registry,
// never at runtime).

constexpr const char* kCoverageSchema = "crow-language-coverage/1";
constexpr std::size_t kCoverageMaxEntries = 4096;       // plan:61 entries cap
// Single authoritative byte cap (R5-06): kCoverageMaxOutputBytes is THE plan:67
// 1 MiB limit, enforced on the JSON body. The CLI transport appends exactly
// one trailing LF, so the body ceiling is capped one byte lower (R5-05) and
// body + LF stays <= 1 MiB on every transport. No second cap exists anywhere
// else in the action.
constexpr std::size_t kCoverageMaxOutputBytes = 1048576;  // plan:67 1 MiB cap
constexpr std::size_t kCoverageMaxBodyBytes =
    kCoverageMaxOutputBytes - 1;  // leaves the CLI newline inside the cap
constexpr std::size_t kCoverageMaxTagBytes = 64;
constexpr std::size_t kCoverageMaxScriptsBytes = 64;
constexpr std::size_t kCoverageMaxScripts = 8;  // U1 cap, revalidated (R5-04)
constexpr std::size_t kCoverageMaxRefBytes = 63;  // pinned ref grammar
constexpr std::size_t kCoverageMaxSourceBytes = 32;
constexpr std::size_t kCoverageMaxNoteBytes = 4096;
constexpr const char* kCoverageRungs[6] = {
    "enumerated", "encodable", "tokenizable", "model-declared", "evaluated",
    "gate-passing"};

// The complete platform source-label set (crow_locale.hpp tier contract,
// plan:73). Anything else fails the action closed (R5-04).
bool coverage_source_ok(const std::string& source) {
    return source == "test-adapter" || source == "windows-nls" ||
           source == "posix-locale-env" || source == "generated-cldr";
}

// One ISO 15924 alpha-4 in canonical Title Case [A-Z][a-z]{3} (R4-04 script
// case contract, revalidated consumer-side in R5-04).
bool coverage_script_ok(const std::string& script) {
    if (script.size() != 4) return false;
    if (script[0] < 'A' || script[0] > 'Z') return false;
    for (std::size_t i = 1; i < 4; ++i) {
        if (script[i] < 'a' || script[i] > 'z') return false;
    }
    return true;
}

// The one exemplar-set ref U2 pins for a registry row; set index is decimal
// and bounded by kCldrEvidenceSetCount, so the ref always fits the grammar.
std::string coverage_exemplar_ref(std::uint16_t evidence_set) {
    return std::string("exemplar:cldr-49-") + std::to_string(evidence_set);
}

// Locate a canonical tag in the sorted generated registry (read-only).
const crow::platform::locales::CldrLocale* coverage_registry_row(
    const std::string& tag) {
    const crow::platform::locales::CldrLocale* first =
        crow::platform::locales::kCldrLocales;
    const crow::platform::locales::CldrLocale* last =
        first + crow::platform::locales::kCldrLocaleCount;
    const crow::platform::locales::CldrLocale* it = std::lower_bound(
        first, last, tag,
        [](const crow::platform::locales::CldrLocale& row,
           const std::string& wanted) { return std::string(row.tag) < wanted; });
    if (it == last || tag != it->tag) {
        return nullptr;
    }
    return it;
}

// Evidence refs and rung for one entry, derived ONLY from the compiled
// registry bits (ceiling == the cumulative ladder U2 guarantees):
//   mask 0 (no evidence)                  -> enumerated, refs []
//   exemplar(+encodable)                  -> encodable,   exemplar ref
//   + tokenizable                         -> tokenizable, + token ref
//   + model-declared                      -> model-declared, + model ref
// evaluated/gate-passing are unreachable from base data: no eval:/ci:/gate:
// ref exists until U5/U7 evidence lands in the regenerated registry.
void coverage_apply_evidence(
    const crow::platform::locales::CldrLocale* row, std::int64_t& rung_rank,
    json& evidence) {
    rung_rank = 0;  // enumerated
    evidence = json::array();
    if (row == nullptr) {
        return;
    }
    const std::uint8_t mask = row->mask;
    if ((mask & crow::platform::locales::kCldrEvidenceExemplar) == 0) {
        return;  // mask 0: counted, no evidence, stays enumerated
    }
    if (row->evidence_set >= crow::platform::locales::kCldrEvidenceSetCount) {
        return;  // defensive: a row naming no set carries no displayable ref
    }
    evidence.push_back(coverage_exemplar_ref(row->evidence_set));
    rung_rank = 1;  // encodable
    if ((mask & crow::platform::locales::kCldrEvidenceTokenizable) != 0) {
        evidence.push_back(std::string(crow::platform::locales::kCldrTokenEvidence));
        rung_rank = 2;  // tokenizable
    }
    if ((mask & crow::platform::locales::kCldrEvidenceModelDeclared) != 0) {
        evidence.push_back(std::string(crow::platform::locales::kCldrModelRef));
        rung_rank = 3;  // model-declared (a declaration, never "supported")
    }
}

// The exact crow-language-coverage/1 document. Throws DbError (never a
// partial document) when the inputs cannot satisfy the contract.
json admin_coverage() {
    // enumerate() allocates and is not noexcept (plan v3:24); containment of
    // every allocation/parse failure happens at the admin boundary below.
    // R5-07: no error out-parameter is kept  - the fixed refusal paths in
    // this function already name the failure, and enumerate()'s detail adds
    // no path-free information the action would surface.
    crow::platform::locales::Snapshot snapshot =
        crow::platform::locales::enumerate(nullptr);

    // R5-06: ONE authoritative entry-cap policy  - the fail-clean raise here.
    // The emit loop never truncates, so a document is either complete or the
    // action refuses; U1's own 4096 cap (crow_locale finalize) stays the
    // producer-side bound.
    if (snapshot.entries.size() > kCoverageMaxEntries) {
        raise_database_error("coverage: locale snapshot exceeds the entry cap");
    }
    if (snapshot.entries.empty()) {
        // No tier produced a valid entry (and the generated CLDR universe is
        // not linked or produced none). Refuse cleanly instead of printing an
        // empty coverage claim.
        raise_database_error("coverage: locale enumeration unavailable");
    }

    // Strict UTF-8 is a Snapshot contract (R4-01); re-verify before echoing
    // any host-derived string, so a broken contract fails closed rather than
    // leaking malformed bytes. R5-03/R5-04: tags must already BE the
    // canonical form (validate_tag output equals input), the source label is
    // the closed four-tier enum, scripts are revalidated as <=8 Title Case
    // ISO 15924 alpha-4 codes inside the byte bound, and the platform
    // source_note stays bounded, strict UTF-8, printable-ASCII-only.
    auto bounded_utf8 = [](const std::string& text, std::size_t max_bytes) {
        return text.size() <= max_bytes && crow::text::is_valid_utf8(text);
    };
    std::vector<std::string> admitted_tags;
    admitted_tags.reserve(snapshot.entries.size());
    for (const crow::platform::locales::Entry& entry : snapshot.entries) {
        std::string canonical;
        if (!bounded_utf8(entry.tag, kCoverageMaxTagBytes) ||
            !crow::platform::locales::validate_tag(entry.tag, &canonical) ||
            canonical != entry.tag) {
            raise_database_error("coverage: locale entry failed validation");
        }
        if (!coverage_source_ok(entry.source) ||
            entry.source.size() > kCoverageMaxSourceBytes) {
            raise_database_error("coverage: source label outside the tier enum");
        }
        if (entry.scripts.size() > kCoverageMaxScripts) {
            raise_database_error("coverage: locale entry failed validation");
        }
        std::size_t scripts_bytes = 0;
        for (const std::string& script : entry.scripts) {
            if (!coverage_script_ok(script) ||
                !bounded_utf8(script, kCoverageMaxScriptsBytes)) {
                raise_database_error("coverage: script failed validation");
            }
            scripts_bytes += script.size() + 1;
        }
        if (scripts_bytes > kCoverageMaxScriptsBytes) {
            raise_database_error("coverage: locale entry failed validation");
        }
        admitted_tags.push_back(entry.tag);
    }
    std::sort(admitted_tags.begin(), admitted_tags.end());
    for (const std::string& rejected : snapshot.rejected_tags) {
        if (!bounded_utf8(rejected, kCoverageMaxTagBytes)) {
            raise_database_error("coverage: rejected journal failed validation");
        }
        // The journal must stay disjoint from admitted tags (R4-03/R4-22).
        if (std::binary_search(admitted_tags.begin(), admitted_tags.end(),
                               rejected)) {
            raise_database_error("coverage: rejected journal is not disjoint");
        }
    }
    if (!bounded_utf8(snapshot.source_note, kCoverageMaxNoteBytes)) {
        raise_database_error("coverage: source note failed validation");
    }
    for (const char c : snapshot.source_note) {
        // Platform notes are fixed printable-ASCII constants; control bytes
        // or a hostile override that reaches here fail closed instead of
        // embedding a forgeable JSON escape surface.
        if (static_cast<unsigned char>(c) < 0x20 ||
            static_cast<unsigned char>(c) > 0x7E) {
            raise_database_error("coverage: source note failed validation");
        }
    }

    json locales = json::array();
    std::int64_t by_rung[6] = {0, 0, 0, 0, 0, 0};
    std::string previous_tag;
    for (const crow::platform::locales::Entry& entry : snapshot.entries) {
        // R5-06: no second cap policy here. The pre-loop raise is the single
        // authoritative entry cap; this loop emits every snapshot entry.
        if (!entry.tag.empty() && entry.tag == previous_tag) {
            continue;  // snapshot is deduplicated; never double-count a tag
        }
        previous_tag = entry.tag;

        std::int64_t rung_rank = 0;
        json evidence = json::array();
        coverage_apply_evidence(coverage_registry_row(entry.tag), rung_rank,
                                evidence);
        for (const json& ref : evidence) {
            if (ref.get_ref<const std::string&>().size() >
                kCoverageMaxRefBytes) {
                raise_database_error("coverage: evidence ref exceeded bounds");
            }
        }

        json scripts = std::string();
        {
            std::string joined;
            for (std::size_t i = 0; i < entry.scripts.size(); ++i) {
                if (i > 0) joined += ' ';
                joined += entry.scripts[i];
            }
            scripts = json(std::move(joined));
        }

        json locale = json::object();
        locale["tag"] = entry.tag;
        locale["scripts"] = std::move(scripts);
        locale["source"] = entry.source;
        locale["rung"] = std::string(kCoverageRungs[rung_rank]);
        locale["evidence"] = std::move(evidence);
        locales.push_back(std::move(locale));
        ++by_rung[rung_rank];
    }

    json rung_counts = json::object();
    std::int64_t accounted = 0;
    for (int i = 0; i < 6; ++i) {
        rung_counts[std::string(kCoverageRungs[i])] = by_rung[i];
        accounted += by_rung[i];
    }
    json counts = json::object();
    counts["entries"] = static_cast<std::int64_t>(locales.size());
    counts["rejected"] = static_cast<std::int64_t>(snapshot.rejected_tags.size());
    if (accounted != static_cast<std::int64_t>(locales.size())) {
        raise_database_error("coverage: rung accounting does not reconcile");
    }

    json snapshot_node = json::object();
    snapshot_node["source_note"] = snapshot.source_note;
    snapshot_node["counts"] = std::move(counts);
    json rejected = json::array();
    for (const std::string& tag : snapshot.rejected_tags) {
        rejected.push_back(tag);
    }
    snapshot_node["rejected_tags"] = std::move(rejected);

    json summary = json::object();
    summary["by_rung"] = std::move(rung_counts);

    json out = json::object();
    out["schema"] = std::string(kCoverageSchema);
    out["snapshot"] = std::move(snapshot_node);
    out["locales"] = std::move(locales);
    out["summary"] = std::move(summary);

    // R5-05/R5-06: the single authoritative byte cap is the plan:67 1 MiB
    // limit on emitted transport bytes. The CLI transport appends one
    // trailing LF (main.cpp emit_json), so the JSON BODY is capped one byte
    // lower (kCoverageMaxBodyBytes = 1 MiB - 1) and body + LF never exceeds
    // 1 MiB on either transport. On conflict the action fails cleanly with
    // an error JSON; a truncated document is never printed.
    const std::string serialized =
        out.dump(-1, ' ', false, json::error_handler_t::strict);
    if (serialized.size() > kCoverageMaxBodyBytes) {
        raise_database_error("coverage: document exceeded the 1 MiB output cap");
    }
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// Database::admin - dispatch of the eight oracle actions + native coverage
// ---------------------------------------------------------------------------

json Database::admin(std::string_view action, const json& args) {
    const json arguments = as_object(args);
    if (action == "coverage") {
        // Native-only surface (plan v3:69): the retired Python CLI/MCP/admin
        // stays frozen at eight actions and keeps rejecting `coverage` as
        // unknown; this boundary is pinned inside the already-tracked
        // Python suites (tests/test_crow_cli.py, tests/test_crow_db.py,
        // tests/test_crow_mcp_stdio.py, tests/test_tool_schema.py,
        // tests/test_i18n_claims.py; R5-01).
        // Read-only, never persisted, never on the recall/hook hot path.
        // enumerate() and the JSON assembly allocate, so this is the admin
        // boundary that contains every allocation/parse failure into one
        // clean DbError: the CLI renders to_error_json() and exits 1, the MCP
        // answers isError, and a partial document is never emitted.
        try {
            return admin_coverage();
        } catch (const DbError&) {
            throw;
        } catch (const std::exception&) {
            raise_database_error("coverage: locale registry failure");
        } catch (...) {
            raise_database_error("coverage: locale registry failure");
        }
    }
    if (action == "diagnostics") {
        return admin_diagnostics(*this);
    }
    if (action == "drift") {
        return admin_drift(*this);
    }
    if (action == "prompt") {
        return admin_prompt(*this, arguments);
    }
    if (action == "backup") {
        return admin_backup(*this, arguments);
    }
    if (action == "evolve") {
        return admin_evolve(*this);
    }
    if (action == "project_info") {
        return admin_project_info(*this, arguments);
    }
    if (action == "delete") {
        return admin_delete(*this, arguments);
    }
    if (action == "purge") {
        return admin_purge(*this, arguments);
    }
    raise_value_error("Unknown admin action: " + std::string(action));
}

// ---------------------------------------------------------------------------
// Database::stats - compact per-register report
// ---------------------------------------------------------------------------

json Database::stats() {
    json by_register = json::object();
    for (const std::string_view name : kRegisters) {
        json slot;
        slot["total"] = 0;
        slot["active"] = 0;
        by_register[std::string(name)] = std::move(slot);
    }
    for (const SqlRow& row : query(
             "SELECT register, status, COUNT(*) AS c FROM memories"
             " GROUP BY register, status")) {
        const std::string reg = row.get_text("register");
        const std::int64_t count = row.get_int("c");
        if (!by_register.contains(reg)) {
            json slot;
            slot["total"] = 0;
            slot["active"] = 0;
            by_register[reg] = std::move(slot);
        }
        by_register[reg]["total"] =
            by_register[reg]["total"].get<std::int64_t>() + count;
        if (row.get_text("status") != "archived") {
            by_register[reg]["active"] =
                by_register[reg]["active"].get<std::int64_t>() + count;
        }
    }

    std::int64_t total = 0;
    std::int64_t active = 0;
    for (auto it = by_register.begin(); it != by_register.end(); ++it) {
        total += it->at("total").get<std::int64_t>();
        active += it->at("active").get<std::int64_t>();
    }

    json out;
    out["total_rows"] = total;
    out["active_rows"] = active;
    out["by_register"] = by_register;
    out["max_bank"] = kMaxBank;
    out["min_per_register"] = kMinPerRegister;
    return out;
}

// ---------------------------------------------------------------------------
// Database::rebuild_from_bank - non-destructive FTS resync
// ---------------------------------------------------------------------------

json Database::rebuild_from_bank() {
    {
        // 'rebuild' is the FTS5 special command that rescans the content table;
        // a manual DELETE + INSERT can leave the index malformed.
        Transaction transaction(*this);
        (void)execute("INSERT INTO memories_fts(memories_fts) VALUES('rebuild')");
        transaction.commit();
        note_rows_written();  // R4-C3: the index was rebuilt
    }
    json out;
    out["status"] = "ok";
    out["memories_rows"] = query_int("SELECT COUNT(*) FROM memories");
    out["fts_rows"] = query_int("SELECT COUNT(*) FROM memories_fts");
    return out;
}

}  // namespace crow::db
