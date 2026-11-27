// White-box schema-open contract tests for the one-shot snapshot inventory
// (docs/261125_0001_session_crow-brain-v2-native/
//  coder-report-installed-cold-optimization.md).
//
// The cold-path optimization replaced the per-object ensure_* probe ladder
// (15 wrapper queries per open) with a single sqlite_master + table_info
// snapshot. These tests pin what must not move when the probing changes:
//   * fresh home -> full v2.1+neural schema with the exact upgrade report,
//   * v2.0 fixture -> exactly one documented tokens ALTER, then reads only,
//   * second open of a current file -> zero DDL (empty report).
// Round 3 (coder-report-fix-r3-db.md) adds:
//   * concurrent first opens (v2.0 fixture and fresh home): every open
//     succeeds, exactly one upgrade runs across all racers, no
//     duplicate-column / database-is-locked error,
//   * owner-only permissions on POSIX (dirs 0700, crow.db/-wal/-shm and
//     pre-existing backup files 0600); on Windows the same test pins the
//     no-op contract, so nothing is platform-skipped.
// The runner constructs Database directly against private temp homes; no
// subprocesses, no network, no real home.
#include "db/crow_db.hpp"
#include "support.hpp"
#include "test_framework.hpp"

#include <sqlite3.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#endif

#ifdef _WIN32
#include <windows.h>
#endif

namespace ct {
// Standalone white-box runner: no CLI subject, no subprocess context.
class Context {};
}  // namespace ct

namespace {

using crow::db::Database;
using crow::db::OpenOptions;
using crow::db::SchemaUpgradeReport;

void set_env(const char* name, const std::string& value) {
#ifdef _WIN32
  CT_TRUE(::SetEnvironmentVariableW(ct::to_wide(name).c_str(),
                                    ct::to_wide(value).c_str()) != 0);
#else
  CT_EQ(::setenv(name, value.c_str(), 1), 0);
#endif
}

bool has_name(const std::vector<std::string>& names, std::string_view want) {
  for (const std::string& name : names) {
    if (name == want) {
      return true;
    }
  }
  return false;
}

#ifndef _WIN32
// st_mode & 0777 for an assertion, or false when stat itself fails (the test
// then reports the missing artifact instead of a garbage mode).
bool posix_mode(const ct::fs::path& path, unsigned& mode) {
  struct ::stat st;
  if (::stat(path.c_str(), &st) != 0) {
    return false;
  }
  mode = static_cast<unsigned>(st.st_mode & 0777u);
  return true;
}
#endif

constexpr int kConcurrentOpens = 8;

struct OpenResult {
  bool ok = false;
  std::string error;
  bool tokens_column_added = false;
  int ddl_statements = 0;
};

// One racing opener: upgrade the schema if needed, then prove the opened
// schema is writable with this thread's own row. Result is written into a
// per-thread slot; the main thread joins and asserts.
void open_once(const ct::fs::path& home, int index, OpenResult& out) {
  try {
    Database db(OpenOptions{home});
    out.tokens_column_added = db.last_upgrade().tokens_column_added;
    out.ddl_statements = db.last_upgrade().ddl_statements_executed;
    const std::string uid = "uid-stress-" + std::to_string(index);
    const std::int64_t changes = db.execute(
        "INSERT INTO memories (entry_uid, register, key_text, value_text, "
        "polarity_net, created_at, updated_at) VALUES (?, 'context', ?, "
        "'stress value', 1.0, 1.0, 1.0)",
        {crow::db::SqlValue(uid), crow::db::SqlValue("stress key " + uid)});
    if (changes != 1) {
      out.error = "insert changed " + std::to_string(changes) + " rows";
      return;
    }
    const auto rows = db.query(
        "SELECT value_text FROM memories WHERE entry_uid = ?",
        {crow::db::SqlValue(uid)});
    if (rows.size() != 1) {
      out.error = "read back " + std::to_string(rows.size()) + " rows";
      return;
    }
    out.ok = true;
  } catch (const std::exception& e) {
    out.error = e.what();
  }
}

std::vector<std::thread> spawn_openers(const ct::fs::path& home,
                                       std::vector<OpenResult>& results) {
  std::vector<std::thread> threads;
  threads.reserve(results.size());
  for (std::size_t i = 0; i < results.size(); ++i) {
    threads.emplace_back(
        [&home, &results, i] { open_once(home, static_cast<int>(i), results[i]); });
  }
  return threads;
}

// Row count through a raw read-only handle: unlike Database, this never runs
// the schema upgrade, so the racing opens below still compete for the one
// tokens ALTER.
std::int64_t raw_fixture_rows(const ct::fs::path& db_path) {
  sqlite3* db = nullptr;
  const std::string utf8 = ct::path_to_utf8(db_path);
  CT_EQ(sqlite3_open_v2(utf8.c_str(), &db,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr),
        SQLITE_OK);
  sqlite3_stmt* stmt = nullptr;
  std::int64_t count = -1;
  if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM memories", -1, &stmt,
                         nullptr) == SQLITE_OK &&
      sqlite3_step(stmt) == SQLITE_ROW) {
    count = sqlite3_column_int64(stmt, 0);
  }
  if (stmt != nullptr) {
    sqlite3_finalize(stmt);
  }
  sqlite3_close_v2(db);
  CT_TRUE(count >= 0);
  return count;
}

void join_and_require_ok(std::vector<std::thread>& threads,
                         const std::vector<OpenResult>& results) {
  for (auto& thread : threads) {
    thread.join();
  }
  for (std::size_t i = 0; i < results.size(); ++i) {
    if (!results[i].ok) {
      CT_FAIL("opener " + std::to_string(i) + ": " + results[i].error);
    }
  }
}

// R3-S8 helpers, defined per platform so the test body stays preprocessor-free
// (CT_TEST takes the body as a macro argument, where #if is undefined
// behavior on MSVC). POSIX seeds and asserts real mode bits; Windows has no
// POSIX modes, so the helpers pin the no-op contract instead.
#ifdef _WIN32
void seed_permissive_layout(const ct::fs::path&) {}
void expect_owner_only_layout(const ct::fs::path& home) {
  CT_TRUE(ct::file_exists(home / "crow.db"));
}
#else
void seed_permissive_layout(const ct::fs::path& home) {
  // Seed the backups directory the way an older, world-readable binary
  // would have left it, and a permissive home mode, to prove the open
  // tightens both instead of only guarding newly created files.
  const ct::fs::path backups = home / "backups";
  std::error_code dir_code;
  ct::fs::create_directories(backups, dir_code);
  CT_FALSE(dir_code);
  const ct::fs::path stale = backups / "crow-manual-stale.db";
  ct::write_file(stale, "stale backup bytes");
  CT_EQ(::chmod(stale.c_str(), 0644), 0);
  CT_EQ(::chmod(backups.c_str(), 0755), 0);
  CT_EQ(::chmod(home.c_str(), 0755), 0);
}

void expect_owner_only_layout(const ct::fs::path& home) {
  unsigned mode = 0;
  CT_TRUE(posix_mode(home, mode));
  CT_EQ(mode, 0700u);
  CT_TRUE(posix_mode(home / "backups", mode));
  CT_EQ(mode, 0700u);
  CT_TRUE(posix_mode(home / "crow.db", mode));
  CT_EQ(mode, 0600u);
  CT_TRUE(posix_mode(home / "crow.db-wal", mode));
  CT_EQ(mode, 0600u);
  CT_TRUE(posix_mode(home / "crow.db-shm", mode));
  CT_EQ(mode, 0600u);
  // The pre-existing world-readable backup must be tightened on open too.
  CT_TRUE(posix_mode(home / "backups" / "crow-manual-stale.db", mode));
  CT_EQ(mode, 0600u);
}
#endif
// Every object the recall/ingest/admin surfaces rely on after a full open.
void expect_full_schema(const Database& db) {
  CT_TRUE(db.has_table("memories"));
  CT_TRUE(db.has_table("memories_fts"));
  CT_TRUE(db.has_table("entry_evolve_hits"));
  CT_TRUE(db.has_table("synapses"));
  CT_TRUE(db.has_table("register_state"));
  CT_TRUE(db.has_table("brain_meta"));
  CT_TRUE(db.has_column("memories", "tokens"));
  CT_TRUE(db.has_column("memories", "key_vec"));
  CT_TRUE(db.has_column("memories", "val_vec"));
  CT_TRUE(db.has_column("memories", "surprise"));
  // The companion index keeps register scans fast; index names are not part
  // of has_table, so probe the raw schema.
  CT_TRUE(db.query_int(
              "SELECT COUNT(*) FROM sqlite_master WHERE type = 'index' AND "
              "name = 'idx_memories_register_status'") == 1);
}

// A v2.1-shape write + read roundtrip proves the opened schema is live, not
// just present in sqlite_master.
void expect_roundtrip(Database& db) {
  const std::int64_t changes = db.execute(
      "INSERT INTO memories (entry_uid, register, key_text, value_text, "
      "polarity_net, created_at, updated_at) "
      "VALUES ('uid-open-probe', 'context', 'open probe key', "
      "'open probe value', 1.0, 1.0, 1.0)");
  CT_EQ(changes, static_cast<std::int64_t>(1));
  const auto rows = db.query(
      "SELECT value_text FROM memories WHERE entry_uid = 'uid-open-probe'");
  CT_EQ(rows.size(), std::size_t(1));
  CT_EQ(rows.front().get_text("value_text"), std::string("open probe value"));
}

CT_TEST("db_open.fresh_home_full_schema_report", "db_open", "1",
        "fresh home: base schema carries tokens, neural columns/tables added "
        "once, report counts exactly the DDL that ran", {
          const ct::TempDir home("dbopen-fresh");
          Database db(OpenOptions{home.path()});
          const SchemaUpgradeReport& report = db.last_upgrade();
          CT_FALSE(report.tokens_column_added);  // kBaseSchema is v2.1
          CT_TRUE(report.key_vec_column_added);
          CT_TRUE(report.val_vec_column_added);
          CT_TRUE(report.surprise_column_added);
          CT_EQ(report.tables_created, 3);
          CT_EQ(report.ddl_statements_executed, 10);
          expect_full_schema(db);
          expect_roundtrip(db);
        })

CT_TEST("db_open.second_open_runs_zero_ddl", "db_open", "1",
        "second open of a current file: empty upgrade report, schema intact",
        {
          const ct::TempDir home("dbopen-reopen");
          {
            Database first(OpenOptions{home.path()});
            CT_FALSE(first.last_upgrade().empty());
          }
          Database second(OpenOptions{home.path()});
          const SchemaUpgradeReport& report = second.last_upgrade();
          CT_TRUE(report.empty());
          CT_FALSE(report.tokens_column_added);
          CT_FALSE(report.key_vec_column_added);
          CT_FALSE(report.val_vec_column_added);
          CT_FALSE(report.surprise_column_added);
          CT_EQ(report.tables_created, 0);
          CT_EQ(report.ddl_statements_executed, 0);
          expect_full_schema(second);
          expect_roundtrip(second);
        })

CT_TEST("db_open.v20_fixture_single_tokens_alter", "db_open", "1",
        "v2.0 fixture: exactly one tokens ALTER on first open, read-only "
        "afterwards", {
          const ct::TempDir home("dbopen-v20");
          const ct::fs::path fixture =
              ct::path_from_utf8(CT_FIXTURE_DIR) / "legacy_v20.db";
          CT_TRUE(ct::file_exists(fixture));
          ct::write_file(home.child("crow.db"), ct::read_file(fixture));

          Database upgraded(OpenOptions{home.path()});
          const SchemaUpgradeReport& report = upgraded.last_upgrade();
          // The one documented v2.0 -> v2.1 ALTER ran; nothing else tokens.
          CT_TRUE(report.tokens_column_added);
          CT_TRUE(report.key_vec_column_added);
          CT_TRUE(report.val_vec_column_added);
          CT_TRUE(report.surprise_column_added);
          CT_EQ(report.tables_created, 3);
          expect_full_schema(upgraded);
          expect_roundtrip(upgraded);

          Database again(OpenOptions{home.path()});
          CT_TRUE(again.last_upgrade().empty());
          // The upgraded file must not need another ALTER ever.
          CT_TRUE(again.has_column("memories", "tokens"));
        })

CT_TEST("db_open.table_names_covers_base_and_neural", "db_open", "1",
        "table_names/column_names stats helpers agree with the snapshot view",
        {
          const ct::TempDir home("dbopen-stats");
          Database db(OpenOptions{home.path()});
          const std::vector<std::string> tables = db.table_names();
          CT_TRUE(has_name(tables, "memories"));
          CT_TRUE(has_name(tables, "memories_fts"));
          CT_TRUE(has_name(tables, "entry_evolve_hits"));
          CT_TRUE(has_name(tables, "synapses"));
          CT_TRUE(has_name(tables, "register_state"));
          CT_TRUE(has_name(tables, "brain_meta"));
          const std::vector<std::string> columns = db.column_names("memories");
          CT_TRUE(has_name(columns, "tokens"));
          CT_TRUE(has_name(columns, "key_vec"));
          CT_TRUE(has_name(columns, "val_vec"));
          CT_TRUE(has_name(columns, "surprise"));
        })

CT_TEST("db_open.concurrent_first_open_v20_single_tokens_alter", "db_open",
        "3",
        "R3-C8: 8 threads open one v2.0 file at once; every open succeeds, "
        "exactly one tokens ALTER runs across all of them, final schema is "
        "complete with one row per thread", {
          const ct::TempDir home("dbopen-v20-stress");
          const ct::fs::path fixture =
              ct::path_from_utf8(CT_FIXTURE_DIR) / "legacy_v20.db";
          CT_TRUE(ct::file_exists(fixture));
          // The fixture ships with its own rows; the contract is one NEW row
          // per thread on top of whatever the file already held. Count them
          // read-only so the racing opens still compete for the single ALTER.
          const std::int64_t rows_before = raw_fixture_rows(fixture);
          ct::write_file(home.child("crow.db"), ct::read_file(fixture));

          std::vector<OpenResult> results(kConcurrentOpens);
          auto threads = spawn_openers(home.path(), results);
          join_and_require_ok(threads, results);

          int tokens_alters = 0;
          for (const OpenResult& result : results) {
            if (result.tokens_column_added) {
              ++tokens_alters;
            }
          }
          CT_EQ(tokens_alters, 1);

          Database verify(OpenOptions{home.path()});
          CT_TRUE(verify.last_upgrade().empty());
          expect_full_schema(verify);
          CT_EQ(verify.query_int("SELECT COUNT(*) FROM memories"),
                rows_before +
                    static_cast<std::int64_t>(kConcurrentOpens));
        })

CT_TEST("db_open.concurrent_first_open_fresh_home", "db_open", "3",
        "R3-C8: 8 threads open one fresh home at once; every open succeeds, "
        "exactly one full schema-create report, final schema is complete with "
        "one row per thread", {
          const ct::TempDir home("dbopen-fresh-stress");

          std::vector<OpenResult> results(kConcurrentOpens);
          auto threads = spawn_openers(home.path(), results);
          join_and_require_ok(threads, results);

          int full_creates = 0;
          for (const OpenResult& result : results) {
            if (result.ddl_statements > 0) {
              ++full_creates;
            }
          }
          CT_EQ(full_creates, 1);

          Database verify(OpenOptions{home.path()});
          CT_TRUE(verify.last_upgrade().empty());
          expect_full_schema(verify);
          CT_EQ(verify.query_int("SELECT COUNT(*) FROM memories"),
                static_cast<std::int64_t>(kConcurrentOpens));
        })

CT_TEST("db_open.extension_loading_disabled", "db_open", "1",
        "R4-C2: the database layer disables SQLite extension loading on every "
        "open, as the third_party/README.md compile contract states", {
          const ct::TempDir home("dbopen-ext");
          Database db(OpenOptions{home.path()});
          int enabled = -1;
          CT_EQ(sqlite3_db_config(db.handle(),
                                  SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION, -1,
                                  &enabled),
                SQLITE_OK);
          CT_EQ(enabled, 0);
        })

CT_TEST("db_open.owner_only_permissions", "db_open", "3",
        "R3-S8: POSIX: home/backups dirs are 0700 and crow.db/-wal/-shm plus "
        "a pre-existing world-readable backup are 0600 after open; Windows: "
        "the POSIX-only hardening leaves the open path intact", {
          const ct::TempDir home("dbopen-perms");
          seed_permissive_layout(home.path());
          Database db(OpenOptions{home.path()});
          expect_full_schema(db);
          expect_owner_only_layout(home.path());
          CT_EQ(db.journal_mode(), std::string("wal"));
          expect_roundtrip(db);
        })

}  // namespace

int main() {
  std::error_code error;
  const auto temp = ct::fs::temp_directory_path(error);
  if (error || temp.empty() || !temp.is_absolute()) {
    std::cerr << "No absolute temporary directory; refusing to run db-open "
                 "tests\n";
    return 1;
  }
  const ct::TempDir root("db-open-tests");
  if (!ct::is_within(root.path(), temp) || root.path() == temp) return 1;
  // Sandbox any stray home resolution so the real home is never touched.
  set_env("CROW_HOME", ct::path_to_utf8(root.child("home")));
  set_env("CROW_DEPLOY_HOME", ct::path_to_utf8(root.child("deploy")));

  int passed = 0, failed = 0;
  for (const auto& test : ct::registry()) {
    try {
      ct::Context ctx;
      test.fn(ctx);
      std::cout << "PASS " << test.id << '\n';
      ++passed;
    } catch (const std::exception& e) {
      std::cout << "FAIL " << test.id << ": " << e.what() << '\n';
      ++failed;
    }
  }
  std::cout << "DB open tests: " << passed << " passed, " << failed
            << " failed\n";
  return failed == 0 && passed != 0 ? 0 : 1;
}
