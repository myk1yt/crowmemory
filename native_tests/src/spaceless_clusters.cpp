// U0 unit: spaceless cluster goldens and the v2->v3 token-migration matrix.
//
// Spec-blind: authored only from
// docs/261128_0002_session_universal-language-semantic/IMPLEMENTATION_PLAN.md
// (v3 amendments bind). Observable surface: the public crow CLI/MCP plus
// byte-level observation of the test's own home database (the same observation
// the earlier migration tests use). Contract pins used here:
//
//   * U4a grapheme-cluster tokenizer: base+combining/format-linked clusters
//     for spaceless scripts; ASCII/spaced scripts byte-identical; no
//     dictionary-segmentation claim. Segmentation itself is internal, so the
//     goldens pin the public behaviour (exact full-run matches, NFC<->NFD
//     cluster integrity, mark-only/zero-overlap non-fabrication, and the
//     R3-02 discriminating cases: sub-runs ending inside a base+combining
//     cluster and torn/kept format-linked Cf clusters, so a no-op U4a is red).
//   * U4b migration matrix (exact): tokenizer_version absent or "2" migrates
//     atomically to "3"; "3" is a no-op; every other present value is foreign:
//     stored bytes untouched and neural/token-version-mismatched reads dark
//     (R3-04: brain-on is uid-set equal to the CROW_BRAIN=0 oracle, no extra
//     rows at any similarity, exact hit at rank 0).
//     Pending v2 homes re-derive with v3 in memory or stay dark; never score
//     v3 queries against v2 blobs. Crash leaves a uniform state, never torn
//     (R3-06: a flipped version carries only canonical twin-home tokens;
//     R3-13: the atomicity pin needs an observed interleaving).
//   * U4c: a lexical-only, CROW_BRAIN=0, no-model v3 fixture (fixtures/
//     universal/lexical_v3_home). The retired Python refusal of v3 native
//     homes is a Python-surface contract; this harness runs no Python by
//     policy, so the fixture shape and the contrasting native shadow are
//     pinned here (see TEST_READY section 11 and the coder report).
#include <algorithm>
#include <chrono>
#include <future>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <sqlite3.h>

#include "harness.hpp"
#include "multilingual_corpus.hpp"

#ifndef CT_FIXTURE_DIR
#error "CT_FIXTURE_DIR must point at native_tests/fixtures"
#endif

namespace {

using ct::json::Value;

// -- strict UTF-8 validation -----------------------------------------------
// R3-11: the suite's shared validator is reused, not forked;
// ct::ml_strict_utf8 also rejects U+FFFD.
bool strict_utf8(const std::string& s) { return ct::ml_strict_utf8(s); }

// -- home database observation ---------------------------------------------
struct RowState {
  std::string key_text;
  std::string tokens;
  std::string key_vec;
  std::string val_vec;
};

std::map<std::string, RowState> snapshot_rows(const ct::fs::path& home) {
  std::map<std::string, RowState> out;
  sqlite3* db = nullptr;
  const std::string path = ct::p2s(home / "crow.db");
  if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) !=
      SQLITE_OK) {
    CT_FAIL("cannot open home database: " + path);
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "SELECT entry_uid, key_text, tokens, key_vec, val_vec"
                         " FROM memories",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("cannot read memories: ") + sqlite3_errmsg(db));
  }
  auto copy_blob = [&](int column, std::string* dst) {
    const int type = sqlite3_column_type(stmt, column);
    if (type != SQLITE_BLOB && type != SQLITE_TEXT) return;
    const auto* bytes =
        static_cast<const char*>(sqlite3_column_blob(stmt, column));
    const int size = sqlite3_column_bytes(stmt, column);
    if (bytes != nullptr && size > 0) dst->assign(bytes, bytes + size);
  };
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    RowState row;
    const auto* uid = sqlite3_column_text(stmt, 0);
    const auto* key = sqlite3_column_text(stmt, 1);
    // R3-18: NULL column pointers must never reach std::string construction
    // (undefined behaviour inside the harness instead of a clean failure).
    if (uid == nullptr) CT_FAIL("memories row with NULL entry_uid");
    if (key == nullptr) CT_FAIL("memories row with NULL key_text");
    row.key_text = reinterpret_cast<const char*>(key);
    copy_blob(2, &row.tokens);
    copy_blob(3, &row.key_vec);
    copy_blob(4, &row.val_vec);
    out[reinterpret_cast<const char*>(uid)] = row;
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return out;
}

std::size_t count_token_changes(const std::map<std::string, RowState>& before,
                                const std::map<std::string, RowState>& after) {
  CT_EQ(after.size(), before.size());
  std::size_t changed = 0;
  for (const auto& [uid, row] : before) {
    auto it = after.find(uid);
    if (it == after.end()) CT_FAIL("row vanished between snapshots: " + uid);
    if (it->second.tokens != row.tokens) ++changed;
  }
  return changed;
}

void expect_vectors_unchanged(const std::map<std::string, RowState>& before,
                              const std::map<std::string, RowState>& after,
                              const char* what) {
  CT_EQ(after.size(), before.size());
  for (const auto& [uid, row] : before) {
    auto it = after.find(uid);
    if (it == after.end()) CT_FAIL(std::string("row vanished (") + what + "): " + uid);
    if (it->second.key_vec != row.key_vec ||
        it->second.val_vec != row.val_vec) {
      CT_FAIL(std::string("vector rewritten (") + what + "): " + uid);
    }
  }
}

// R3-18: a missing key is not an error and reads as "" (the tests pin absent
// markers that way), but "cannot open" and "cannot prepare" fail loudly
// instead of masquerading as a missing marker. The key is a bound parameter,
// like the sibling helpers.
std::string read_meta(const ct::fs::path& home, const char* key) {
  sqlite3* db = nullptr;
  std::string out;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL(std::string("read_meta cannot open home database for key ") + key);
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, "SELECT value FROM brain_meta WHERE key = ?", -1,
                         &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("read_meta prepare failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
  const int rc = sqlite3_step(stmt);
  if (rc == SQLITE_ROW) {
    const auto* text = sqlite3_column_text(stmt, 0);
    if (text != nullptr) out = reinterpret_cast<const char*>(text);
  } else if (rc != SQLITE_DONE) {
    CT_FAIL(std::string("read_meta step failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return out;
}

void set_meta(const ct::fs::path& home, const char* key, const char* value) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("set_meta cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "INSERT OR REPLACE INTO brain_meta(key, value)"
                         " VALUES(?, ?)",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("set_meta prepare failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
  sqlite3_bind_text(stmt, 2, value, -1, SQLITE_STATIC);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    CT_FAIL(std::string("set_meta step failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
}

// R6-02: overwrite one row's stored `tokens` blob directly (simulating an
// older-generation or corrupt blob) and count rows. Like the sibling helpers
// these fail loudly on every SQLite error instead of swallowing a fault.
void set_tokens(const ct::fs::path& home, const std::string& key_text,
                const std::string& tokens) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("set_tokens cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "UPDATE memories SET tokens = ? WHERE key_text = ?",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("set_tokens prepare failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, tokens.c_str(), -1, SQLITE_STATIC);
  sqlite3_bind_text(stmt, 2, key_text.c_str(), -1, SQLITE_STATIC);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    CT_FAIL(std::string("set_tokens step failed: ") + sqlite3_errmsg(db));
  }
  if (sqlite3_changes(db) != 1) {
    CT_FAIL("set_tokens matched no row for key: " + key_text);
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
}

int count_rows(const ct::fs::path& home) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("count_rows cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM memories", -1, &stmt,
                         nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("count_rows prepare failed: ") + sqlite3_errmsg(db));
  }
  if (sqlite3_step(stmt) != SQLITE_ROW) {
    CT_FAIL(std::string("count_rows step failed: ") + sqlite3_errmsg(db));
  }
  const int count = sqlite3_column_int(stmt, 0);
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return count;
}
// R7-03: byte-level snapshot of every column a merge would rewrite, keyed by
// entry_uid, plus a dump of the neural state tables. Fail-loud like the
// sibling helpers.
struct FullRow {
  std::string entry_uid;
  std::string key_text;
  std::string value_text;
  std::string tokens;
  std::string key_vec;
  std::string val_vec;
  std::string status;
  double polarity_net = 0.0;
  double importance = 0.0;
  double created_at = 0.0;
  double updated_at = 0.0;
  long long ingest_count = 0;
};

void copy_text_column(sqlite3_stmt* stmt, int column, std::string* dst) {
  const auto* text = sqlite3_column_text(stmt, column);
  if (text != nullptr) dst->assign(reinterpret_cast<const char*>(text));
}

std::map<std::string, FullRow> snapshot_full_rows(const ct::fs::path& home) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("snapshot_full_rows cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "SELECT entry_uid, key_text, value_text, tokens,"
                         " key_vec, val_vec, status, polarity_net,"
                         " importance, created_at, updated_at, ingest_count"
                         " FROM memories ORDER BY id",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("snapshot_full_rows prepare failed: ") +
            sqlite3_errmsg(db));
  }
  std::map<std::string, FullRow> out;
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    FullRow row;
    const auto* uid = sqlite3_column_text(stmt, 0);
    if (uid == nullptr) CT_FAIL("memories row with NULL entry_uid");
    row.entry_uid = reinterpret_cast<const char*>(uid);
    copy_text_column(stmt, 1, &row.key_text);
    copy_text_column(stmt, 2, &row.value_text);
    copy_text_column(stmt, 3, &row.tokens);
    if (sqlite3_column_type(stmt, 4) == SQLITE_BLOB) {
      const auto* bytes = static_cast<const char*>(sqlite3_column_blob(stmt, 4));
      const int size = sqlite3_column_bytes(stmt, 4);
      if (bytes != nullptr && size > 0) row.key_vec.assign(bytes, size);
    }
    if (sqlite3_column_type(stmt, 5) == SQLITE_BLOB) {
      const auto* bytes = static_cast<const char*>(sqlite3_column_blob(stmt, 5));
      const int size = sqlite3_column_bytes(stmt, 5);
      if (bytes != nullptr && size > 0) row.val_vec.assign(bytes, size);
    }
    copy_text_column(stmt, 6, &row.status);
    row.polarity_net = sqlite3_column_double(stmt, 7);
    row.importance = sqlite3_column_double(stmt, 8);
    row.created_at = sqlite3_column_double(stmt, 9);
    row.updated_at = sqlite3_column_double(stmt, 10);
    row.ingest_count = sqlite3_column_int64(stmt, 11);
    out[row.entry_uid] = row;
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return out;
}

// Whole-table dump of the persisted neural state (register_state EMA rows
// and synapse edges) as opaque bytes; the tests assert these dumps are
// byte-identical across a dark ingest.
std::string dump_neural_state(const ct::fs::path& home) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("dump_neural_state cannot open home database");
  }
  std::string out;
  auto dump_table = [&](const char* sql) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
      CT_FAIL(std::string("dump_neural_state prepare failed: ") +
              sqlite3_errmsg(db));
    }
    const int columns = sqlite3_column_count(stmt);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
      for (int i = 0; i < columns; ++i) {
        const auto* text = sqlite3_column_text(stmt, i);
        out += text != nullptr ? reinterpret_cast<const char*>(text) : "<NULL>";
        out += '\x01';
      }
      out += '\x02';
    }
    sqlite3_finalize(stmt);
  };
  dump_table("SELECT * FROM register_state ORDER BY 1");
  dump_table("SELECT * FROM synapses ORDER BY 1");
  sqlite3_close(db);
  return out;
}

// R3-26: like set_meta/read_meta, this helper fails loudly on every SQLite
// error instead of silently swallowing a failed delete.
void clear_meta(const ct::fs::path& home, const char* key) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("clear_meta cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, "DELETE FROM brain_meta WHERE key = ?", -1, &stmt,
                         nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("clear_meta prepare failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    CT_FAIL(std::string("clear_meta step failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
}

// Holds an open BEGIN IMMEDIATE transaction so child processes hit a
// genuinely contended write lock (the bounded pending path).
struct WriteLock {
  sqlite3* db = nullptr;
  static WriteLock hold(const ct::fs::path& home) {
    WriteLock lock;
    if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &lock.db) !=
        SQLITE_OK) {
      CT_FAIL("write lock cannot open home database");
    }
    if (sqlite3_exec(lock.db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) !=
        SQLITE_OK) {
      CT_FAIL(std::string("write lock BEGIN failed: ") + sqlite3_errmsg(lock.db));
    }
    return lock;
  }
  void release() {
    if (db != nullptr) {
      sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
      sqlite3_close(db);
      db = nullptr;
    }
  }
  ~WriteLock() { release(); }
};

// -- driving helpers -------------------------------------------------------
void seed_row(ct::Context& ctx, const ct::fs::path& home, const std::string& key,
              const std::string& value) {
  ctx.ingest("context", key, value, {"--polarity", "1.0"},
             {{"CROW_HOME", ct::p2s(home)}});
}

ct::ProcResult trigger_v3(ct::Context& ctx, const ct::fs::path& home,
                          const std::string& tag) {
  const std::string payload =
      ct::obj({{"lastUserInput", Value::string("v3 trigger " + tag)},
               {"conversationId", Value::string("v3-" + tag)}})
          .dump();
  return ctx.hook("pre-invocation", "text", payload,
                  {{"CROW_HOME", ct::p2s(home)}});
}

Value recall(ct::Context& ctx, const ct::fs::path& home,
             const std::string& query, ct::EnvList extra = {}) {
  ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
  for (auto& e : extra) env.push_back(std::move(e));
  Value hits =
      ctx.crow_json({"recall", "--query", query, "--top-k", "3", "--no-stats"},
                    std::move(env));
  CT_TRUE(strict_utf8(hits.dump()));
  return hits;
}

// The expected row must be the unique top-1 hit. Multi-row brain-on banks may
// append causal-association rows at their true similarity 0.0 (frozen
// behaviour pinned elsewhere), so "top-1" is a ranking claim, not a count.
void expect_exact_top1(const Value& hits, const std::string& key,
                       const std::string& what) {
  CT_GE(hits.size(), std::size_t(1));
  if (hits[0].at("key").as_string() != key) {
    CT_FAIL(what + ": expected top-1 key [" + key + "], got [" +
            hits[0].at("key").as_string() + "]");
  }
  CT_GE(hits[0].at("similarity").as_number(), 0.35);
}

// Neural reads are dark: the brain-on result never carries a neural score the
// lexical oracle (CROW_BRAIN=0) does not. The frozen zero-overlap admission
// may still append rows, but only at their true similarity 0.0, so those rows
// are allowed here and pinned as scored rows elsewhere.
void expect_neural_dark(const Value& on, const Value& off,
                        const std::string& what) {
  for (const auto& o : off.items()) {
    const std::string uid = o.at("entry_uid").as_string();
    bool found = false;
    for (const auto& n : on.items()) {
      if (n.at("entry_uid").as_string() != uid) continue;
      found = true;
      CT_NEAR(n.at("similarity").as_number(), o.at("similarity").as_number(),
              1e-9);
      CT_NEAR(n.at("confidence").as_number(), o.at("confidence").as_number(),
              1e-9);
    }
    if (!found) {
      CT_FAIL(what + ": brain-on dropped a lexical-oracle row: " + uid);
    }
  }
  for (const auto& n : on.items()) {
    const std::string uid = n.at("entry_uid").as_string();
    bool in_off = false;
    for (const auto& o : off.items())
      if (o.at("entry_uid").as_string() == uid) in_off = true;
    if (!in_off && n.at("similarity").as_number() != 0.0) {
      CT_FAIL(what + ": brain-on scored a row the dark oracle never scored: " +
              uid);
    }
  }
}

// -- R7-04/R7-05 helpers ----------------------------------------------------
// The storage class the ledger row physically carries: "text", "integer",
// "real", "blob", "null", or "" when the key is absent. This is exactly what
// the shared classifier reads (SELECT typeof(value) in read_token_ledger), so
// the tests and the production verdict observe the same fact.
std::string read_meta_typeof(const ct::fs::path& home, const char* key) {
  sqlite3* db = nullptr;
  std::string out;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("read_meta_typeof cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "SELECT typeof(value) FROM brain_meta WHERE key = ?",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("read_meta_typeof prepare failed: ") +
            sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
  const int rc = sqlite3_step(stmt);
  if (rc == SQLITE_ROW) {
    const auto* text = sqlite3_column_text(stmt, 0);
    if (text != nullptr) out = reinterpret_cast<const char*>(text);
  } else if (rc != SQLITE_DONE) {
    CT_FAIL(std::string("read_meta_typeof step failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return out;
}

// Writes one brain_meta row from a raw SQL VALUE expression instead of a bound
// TEXT parameter, so a foreign builder's genuinely non-TEXT ledger
// (INSERT ... VALUES(4) / VALUES(2.5) / VALUES(x'33')) is reproducible here.
// `value_sql` is test-authored literal SQL from a fixed table below, never
// input; every SQLite error fails loudly like the sibling helpers.
void set_meta_literal(const ct::fs::path& home, const char* key,
                      const std::string& value_sql) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("set_meta_literal cannot open home database");
  }
  const std::string sql =
      "INSERT OR REPLACE INTO brain_meta(key, value) VALUES('" +
      std::string(key) + "', " + value_sql + ")";
  char* error = nullptr;
  if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &error) != SQLITE_OK) {
    const std::string message = error != nullptr ? error : "unknown";
    sqlite3_free(error);
    CT_FAIL("set_meta_literal failed for " + sql + ": " + message);
  }
  sqlite3_close(db);
}

// A foreign home is not obliged to use this product's `value TEXT` column
// declaration: SQLite's TEXT affinity converts a bound or literal INTEGER/REAL
// into text, so the non-TEXT storage classes below are physically unreachable
// through that schema. The helper re-expresses brain_meta with BLOB affinity
// (the shape an independent builder produces with `value BLOB`, the same class
// the vector columns use) through PRAGMA writable_schema, the only supported
// way to change a column declaration without dropping the table. This is
// deliberate fixture surgery on the test's OWN private temp home: it never
// touches a real home, and the file stays a valid SQLite database because
// nothing but the stored DDL text changes. Without it the non-TEXT arms of the
// classifier could not be exercised at all.
void declare_ledger_without_text_affinity(const ct::fs::path& home) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("ledger affinity fixture cannot open home database");
  }
  char* error = nullptr;
  if (sqlite3_exec(db, "PRAGMA writable_schema=ON", nullptr, nullptr, &error) !=
      SQLITE_OK) {
    const std::string message = error != nullptr ? error : "unknown";
    sqlite3_free(error);
    sqlite3_close(db);
    CT_FAIL("ledger affinity fixture: writable_schema unavailable: " + message);
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(
          db, "UPDATE sqlite_master SET sql = 'CREATE TABLE brain_meta"
              " (key TEXT PRIMARY KEY, value BLOB)'"
              " WHERE type = 'table' AND name = 'brain_meta'",
          -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("ledger affinity fixture prepare failed: ") +
            sqlite3_errmsg(db));
  }
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    CT_FAIL(std::string("ledger affinity fixture update failed: ") +
            sqlite3_errmsg(db));
  }
  if (sqlite3_changes(db) != 1) {
    CT_FAIL("ledger affinity fixture matched no brain_meta DDL row");
  }
  sqlite3_finalize(stmt);
  if (sqlite3_exec(db, "PRAGMA writable_schema=OFF", nullptr, nullptr,
                   &error) != SQLITE_OK) {
    const std::string message = error != nullptr ? error : "unknown";
    sqlite3_free(error);
    sqlite3_close(db);
    CT_FAIL("ledger affinity fixture: writable_schema off failed: " + message);
  }
  // Re-read the DDL so a silent no-op (or a corrupted catalog) is a loud test
  // failure rather than a vacuous pass.
  sqlite3_stmt* check = nullptr;
  if (sqlite3_prepare_v2(db,
                         "SELECT sql FROM sqlite_master WHERE type = 'table'"
                         " AND name = 'brain_meta'",
                         -1, &check, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("ledger affinity fixture check prepare failed: ") +
            sqlite3_errmsg(db));
  }
  std::string ddl;
  if (sqlite3_step(check) == SQLITE_ROW) {
    const auto* text = sqlite3_column_text(check, 0);
    if (text != nullptr) ddl = reinterpret_cast<const char*>(text);
  }
  sqlite3_finalize(check);
  sqlite3_close(db);
  if (ddl.find("value BLOB") == std::string::npos) {
    CT_FAIL("ledger affinity fixture did not take effect, DDL = " + ddl);
  }
}

// The Python oracle's refusal predicate (core/crow_db.py
// _native_brain_markers) is `row is not None and row[0] is not None and
// row[0] != "2"` on the raw fetched column. Recompute that predicate from the
// SAME stored bytes the native classifier reads, so the C++ verdict and the
// retired Python semantics are pinned to agree rather than merely described:
// the classifier must be Foreign exactly when the oracle would append the
// brain_meta.tokenizer_version marker.
bool python_refuses_ledger(const ct::fs::path& home) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("python predicate probe cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, "SELECT value FROM brain_meta WHERE key = ?", -1,
                         &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("python predicate probe prepare failed: ") +
            sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, "tokenizer_version", -1, SQLITE_STATIC);
  bool refuses = false;
  const int rc = sqlite3_step(stmt);
  if (rc == SQLITE_ROW) {
    // sqlite3_column_type is the storage class Python's row[0] arrives as:
    // TEXT -> str, INTEGER -> int, REAL -> float, BLOB -> bytes. None of
    // int/float/bytes ever equals the str "2", so any non-TEXT class is a
    // refusal; TEXT refuses iff the bytes are not exactly "2".
    const int type = sqlite3_column_type(stmt, 0);
    if (type == SQLITE_NULL) {
      refuses = false;  // row[0] is None
    } else if (type == SQLITE_TEXT) {
      const auto* text = sqlite3_column_text(stmt, 0);
      refuses = std::string(text != nullptr ? reinterpret_cast<const char*>(text)
                                            : "") != "2";
    } else {
      refuses = true;
    }
  } else if (rc != SQLITE_DONE) {
    CT_FAIL(std::string("python predicate probe step failed: ") +
            sqlite3_errmsg(db));
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return refuses;
}

// The entry_uid of the row stored under `key` (the CLI ingest response does
// not carry it for every arm, and the edges need the uid).
std::string uid_of_key(const ct::fs::path& home, const std::string& key) {
  sqlite3* db = nullptr;
  std::string out;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("uid_of_key cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "SELECT entry_uid FROM memories WHERE key_text = ?",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("uid_of_key prepare failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, key.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) == SQLITE_ROW) {
    const auto* text = sqlite3_column_text(stmt, 0);
    if (text != nullptr) out = reinterpret_cast<const char*>(text);
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  if (out.empty()) CT_FAIL("uid_of_key: no row for key " + key);
  return out;
}

// Seed one synapse edge so the vector-derived state the vector migration
// deletes physically exists before the open under test.
void seed_synapse(const ct::fs::path& home, const std::string& src,
                  const std::string& dst) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("seed_synapse cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "INSERT OR REPLACE INTO synapses (src_uid, dst_uid,"
                         " edge_type, weight, eligibility, last_fired_at)"
                         " VALUES (?, ?, 'temporal', 1.0, 0.5, 0.0)",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("seed_synapse prepare failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, src.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, dst.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    CT_FAIL(std::string("seed_synapse insert failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
}

// The strict whole-state dump the freeze claim compares: every table a vector
// migration deletes or rewrites (register_state centroids/MLP, the synapse
// graph, the entry_evolve_hits similarity ledger), every stored vector and token
// blob, and the brain_meta rows. Each cell carries its declared column type,
// its SQLite storage class and its hex bytes, so an INTEGER rewritten as a REAL
// or a BLOB rewritten as TEXT is a difference, not a coercion artefact.
std::string dump_vector_state(const ct::fs::path& home) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("dump_vector_state cannot open home database");
  }
  std::string out;
  static const char* kHex = "0123456789abcdef";
  auto dump = [&](const char* sql) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
      CT_FAIL(std::string("dump_vector_state prepare failed: ") +
              sqlite3_errmsg(db));
    }
    const int columns = sqlite3_column_count(stmt);
    long long rows = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
      ++rows;
      for (int i = 0; i < columns; ++i) {
        const char* declared = sqlite3_column_decltype(stmt, i);
        out += declared != nullptr ? declared : "?";
        out += '/';
        out += std::to_string(sqlite3_column_type(stmt, i));
        out += '/';
        const int size = sqlite3_column_bytes(stmt, i);
        const auto* bytes =
            static_cast<const unsigned char*>(sqlite3_column_blob(stmt, i));
        for (int b = 0; bytes != nullptr && b < size; ++b) {
          out.push_back(kHex[bytes[b] >> 4]);
          out.push_back(kHex[bytes[b] & 0x0f]);
        }
        out += '';
      }
      out += '';
    }
    out += "rows=" + std::to_string(rows);
    out += '';
    sqlite3_finalize(stmt);
  };
  dump("SELECT * FROM register_state ORDER BY 1");
  dump("SELECT * FROM synapses ORDER BY 1,2,3");
  dump("SELECT * FROM entry_evolve_hits ORDER BY 1");
  dump("SELECT entry_uid, tokens, key_vec, val_vec, polarity_net, importance,"
       " ingest_count, status, updated_at FROM memories ORDER BY id");
  dump("SELECT key, typeof(value), value FROM brain_meta ORDER BY 1");
  sqlite3_close(db);
  return out;
}

std::string file_digest(const ct::fs::path& path) {
  return ct::sha256_hex(ct::read_file(path));
}

// The ledger cell exactly as stored: "<typeof>:<hex bytes>", or "" when the key
// is absent. The pair is what the classifier reads, so a REAL rewritten as an
// INTEGER, or a BLOB rewritten as TEXT, is a different cell here.
std::string read_meta_cell(const ct::fs::path& home, const char* key) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("read_meta_cell cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, "SELECT typeof(value), value FROM brain_meta"
                             " WHERE key = ?",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("read_meta_cell prepare failed: ") +
            sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
  std::string out;
  const int rc = sqlite3_step(stmt);
  if (rc == SQLITE_ROW) {
    static const char* kHex = "0123456789abcdef";
    const int size = sqlite3_column_bytes(stmt, 1);
    const auto* bytes =
        static_cast<const unsigned char*>(sqlite3_column_blob(stmt, 1));
    std::string hex;
    for (int b = 0; bytes != nullptr && b < size; ++b) {
      hex.push_back(kHex[bytes[b] >> 4]);
      hex.push_back(kHex[bytes[b] & 0x0f]);
    }
    const auto* kind = sqlite3_column_text(stmt, 0);
    out = (kind != nullptr ? reinterpret_cast<const char*>(kind) : "?") +
          std::string(":") + hex;
  } else if (rc != SQLITE_DONE) {
    CT_FAIL(std::string("read_meta_cell step failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return out;
}

// True when a brain_meta key exists at all. The migration_pending diagnostic
// must stay unwritten on a refused home, and an empty read_meta() value cannot
// tell "absent" from "present but empty", so the tests ask directly.
bool has_meta_key(const ct::fs::path& home, const char* key) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("has_meta_key cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, "SELECT 1 FROM brain_meta WHERE key = ?", -1,
                         &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("has_meta_key prepare failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
  const bool found = sqlite3_step(stmt) == SQLITE_ROW;
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return found;
}

// The evolve similarity ledger as one string. A vector-space reset deletes
// these rows wholesale, so the before/after comparison of this dump (plus the
// monotonic assertion below) is the "evolve state survived" proof.
std::string dump_evolve_state(const ct::fs::path& home) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("dump_evolve_state cannot open home database");
  }
  std::string out;
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "SELECT entry_uid, sim_sum FROM entry_evolve_hits"
                         " ORDER BY entry_uid",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("dump_evolve_state prepare failed: ") +
            sqlite3_errmsg(db));
  }
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    const auto* uid = sqlite3_column_text(stmt, 0);
    out += uid != nullptr ? reinterpret_cast<const char*>(uid) : "?";
    out += '=';
    out += std::to_string(sqlite3_column_double(stmt, 1));
    out += ';';
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return out;
}

// Seed one entry_evolve_hits row directly. The R7-05 freeze claim needs the
// evolve similarity ledger to exist before the opens under test, and it must not
// depend on recall telemetry to create it (R9-07 removed exactly that write on a
// Foreign home), so the fixture writes the row the way a foreign builder would.
void seed_evolve_row(const ct::fs::path& home, const std::string& uid,
                     double sim_sum) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("seed_evolve_row cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "INSERT OR REPLACE INTO entry_evolve_hits"
                         " (entry_uid, distinct_queries, session_buckets,"
                         " sim_sum, last_seen) VALUES (?, '[\"seed\"]',"
                         " '[1000]', ?, 1763000000.0)",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("seed_evolve_row prepare failed: ") +
            sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, uid.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_double(stmt, 2, sim_sum);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    CT_FAIL(std::string("seed_evolve_row insert failed: ") + sqlite3_errmsg(db));
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
}

// R9-07: the recall-side telemetry state exactly - the per-row
// recall_hits/last_recalled_at/importance columns, the entry_evolve_hits
// similarity ledger, the synapse graph, the FTS index and every brain_meta row.
// A stats-enabled recall of a Canonical home moves all of it; the foreign claim
// is that none of it does. Cells carry their storage class and hex bytes so a
// REAL rewritten as an INTEGER cannot pass as unchanged.
std::string dump_recall_telemetry(const ct::fs::path& home) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("dump_recall_telemetry cannot open home database");
  }
  std::string out;
  static const char* kHex = "0123456789abcdef";
  auto dump = [&](const char* sql) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
      CT_FAIL(std::string("dump_recall_telemetry prepare failed: ") +
              sqlite3_errmsg(db));
    }
    const int columns = sqlite3_column_count(stmt);
    long long rows = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
      ++rows;
      for (int i = 0; i < columns; ++i) {
        const char* declared = sqlite3_column_decltype(stmt, i);
        out += declared != nullptr ? declared : "?";
        out += '/';
        out += std::to_string(sqlite3_column_type(stmt, i));
        out += '/';
        const int size = sqlite3_column_bytes(stmt, i);
        const auto* bytes =
            static_cast<const unsigned char*>(sqlite3_column_blob(stmt, i));
        for (int b = 0; bytes != nullptr && b < size; ++b) {
          out.push_back(kHex[bytes[b] >> 4]);
          out.push_back(kHex[bytes[b] & 0x0f]);
        }
        out += '\x01';
      }
      out += '\x02';
    }
    out += "rows=" + std::to_string(rows);
    out += '\x03';
    sqlite3_finalize(stmt);
  };
  dump("SELECT entry_uid, recall_hits, last_recalled_at, importance, tokens,"
       " key_vec, val_vec FROM memories ORDER BY id");
  dump("SELECT * FROM entry_evolve_hits ORDER BY entry_uid");
  dump("SELECT * FROM synapses ORDER BY src_uid, dst_uid, edge_type");
  dump("SELECT * FROM register_state ORDER BY register");
  dump("SELECT rowid, key_text, value_text FROM memories_fts ORDER BY rowid");
  dump("SELECT key, typeof(value), value FROM brain_meta ORDER BY key");
  sqlite3_close(db);
  return out;
}

// The numeric telemetry counters, so a test can also state the DIRECTION the
// canonical control must move (and that the foreign arm moved by nothing).
struct TelemetryCounters {
  long long recall_hits = 0;
  long long evolve_rows = 0;
  long long synapse_rows = 0;
  double evolve_sim_sum = 0.0;
  double synapse_weight_sum = 0.0;
};

TelemetryCounters read_telemetry_counters(const ct::fs::path& home) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("read_telemetry_counters cannot open home database");
  }
  TelemetryCounters out;
  auto scalar = [&](const char* sql, double* dst) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
      CT_FAIL(std::string("read_telemetry_counters prepare failed: ") +
              sqlite3_errmsg(db));
    }
    if (sqlite3_step(stmt) != SQLITE_ROW) {
      CT_FAIL(std::string("read_telemetry_counters step failed: ") +
              sqlite3_errmsg(db));
    }
    *dst = sqlite3_column_double(stmt, 0);
    sqlite3_finalize(stmt);
  };
  double v = 0.0;
  scalar("SELECT COALESCE(SUM(recall_hits),0) FROM memories", &v);
  out.recall_hits = static_cast<long long>(v);
  scalar("SELECT COUNT(*) FROM entry_evolve_hits", &v);
  out.evolve_rows = static_cast<long long>(v);
  scalar("SELECT COALESCE(SUM(sim_sum),0) FROM entry_evolve_hits", &v);
  out.evolve_sim_sum = v;
  scalar("SELECT COUNT(*) FROM synapses", &v);
  out.synapse_rows = static_cast<long long>(v);
  scalar("SELECT COALESCE(SUM(weight),0) FROM synapses", &v);
  out.synapse_weight_sum = v;
  sqlite3_close(db);
  return out;
}

// Count rows carrying a vector payload.
int vector_row_count(const ct::fs::path& home) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("vector_row_count cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "SELECT COUNT(*) FROM memories"
                         " WHERE key_vec IS NOT NULL OR val_vec IS NOT NULL",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("vector_row_count prepare failed: ") +
            sqlite3_errmsg(db));
  }
  if (sqlite3_step(stmt) != SQLITE_ROW) {
    CT_FAIL(std::string("vector_row_count step failed: ") + sqlite3_errmsg(db));
  }
  const int count = sqlite3_column_int(stmt, 0);
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return count;
}

// The read-only open surfaces, bounded hook and unbounded CLI/admin/MCP alike:
// the set that must leave a refused home byte-for-byte identical.
void open_read_only_surfaces(ct::Context& ctx, const ct::fs::path& home,
                             const std::string& tag, ct::EnvList extra = {}) {
  ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
  for (auto& e : extra) env.push_back(std::move(e));
  ctx.expect_ok(ctx.hook("pre-invocation", "text",
                         ct::obj({{"lastUserInput",
                                   Value::string("u4b alpha row")},
                                  {"conversationId", Value::string(tag)}})
                             .dump(),
                         env));
  ctx.expect_ok(ctx.hook("session-start", "text",
                         ct::obj({{"conversationId",
                                   Value::string(tag + "-start")}})
                             .dump(),
                         env));
  ctx.expect_ok(ctx.crow({"recall", "--query", "u4b alpha row", "--top-k", "3",
                          "--no-stats"}, {}, env));
  ctx.expect_ok(ctx.crow({"admin", "--action", "diagnostics"}, {}, env));
  // One MCP frame set: the stdio server opens the home in its constructor and
  // every tool call runs the promotion path, so this exercises the third
  // migrate_vector_space caller without writing statistics of its own.
  std::vector<Value> reqs;
  reqs.push_back(ct::mcp_request(1, "tools/list", Value::object()));
  const ct::McpResult mcp = ct::mcp_roundtrip(ctx, reqs, env);
  CT_EQ(mcp.exit_code, 0);
}

// -- R9-01 sleep-freeze helpers ---------------------------------------------
// Seed one synapse edge with explicit plasticity state, so the three sleep
// prune gates (weight/age, orphan sweep, eligibility floor) are armed
// deterministically instead of depending on the ingest auto-wiring shape.
void seed_synapse_state(const ct::fs::path& home, const std::string& src,
                        const std::string& dst, double weight,
                        double eligibility, double last_fired_at) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("seed_synapse_state cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "INSERT OR REPLACE INTO synapses (src_uid, dst_uid,"
                         " edge_type, weight, eligibility, last_fired_at)"
                         " VALUES (?, ?, 'temporal', ?, ?, ?)",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("seed_synapse_state prepare failed: ") +
            sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, src.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, dst.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_double(stmt, 3, weight);
  sqlite3_bind_double(stmt, 4, eligibility);
  sqlite3_bind_double(stmt, 5, last_fired_at);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    CT_FAIL(std::string("seed_synapse_state insert failed: ") +
            sqlite3_errmsg(db));
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
}

// Edge count, so the prune arms are asserted as deltas instead of absolute
// numbers the ingest auto-wiring could shift.
int synapse_count(const ct::fs::path& home) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("synapse_count cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM synapses", -1, &stmt,
                         nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("synapse_count prepare failed: ") + sqlite3_errmsg(db));
  }
  if (sqlite3_step(stmt) != SQLITE_ROW) {
    CT_FAIL(std::string("synapse_count step failed: ") + sqlite3_errmsg(db));
  }
  const int count = sqlite3_column_int(stmt, 0);
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return count;
}

// The stored eligibility trace of one temporal edge, so the eligibility-floor
// arm of the sleep prune is asserted per value rather than inferred.
double synapse_eligibility(const ct::fs::path& home, const std::string& src,
                           const std::string& dst) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("synapse_eligibility cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "SELECT eligibility FROM synapses WHERE src_uid = ?"
                         " AND dst_uid = ? AND edge_type = 'temporal'",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("synapse_eligibility prepare failed: ") +
            sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, src.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, dst.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_ROW) {
    CT_FAIL("synapse_eligibility: no temporal edge " + src + " -> " + dst);
  }
  const double out = sqlite3_column_double(stmt, 0);
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return out;
}

// One entry_evolve_hits row carrying two distinct session buckets: the input
// the promotion gate reads (>= 2 buckets across the cluster) plus the evolve
// ledger the foreign-freeze claim protects.
void seed_evolve_hits(const ct::fs::path& home, const std::string& uid) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("seed_evolve_hits cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "INSERT OR REPLACE INTO entry_evolve_hits"
                         " (entry_uid, distinct_queries, session_buckets,"
                         " sim_sum, last_seen)"
                         " VALUES (?, '[\"r901\"]', '[1762964000, 1763000000]',"
                         " 1.0, 1763000000.0)",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("seed_evolve_hits prepare failed: ") +
            sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, uid.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    CT_FAIL(std::string("seed_evolve_hits insert failed: ") +
            sqlite3_errmsg(db));
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
}

// Copy one row's key vector onto another, so three rows form one deterministic
// cluster (cosine 1.0) for the promotion arm of the R9-01 fixture.
void share_key_vector(const ct::fs::path& home, const std::string& from_key,
                      const std::string& to_key) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("share_key_vector cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "UPDATE memories SET key_vec = (SELECT key_vec FROM"
                         " memories WHERE key_text = ?) WHERE key_text = ?",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("share_key_vector prepare failed: ") +
            sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, from_key.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, to_key.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    CT_FAIL(std::string("share_key_vector update failed: ") + sqlite3_errmsg(db));
  }
  if (sqlite3_changes(db) != 1) {
    CT_FAIL("share_key_vector matched no row for key: " + to_key);
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
}

}  // namespace

// ==================================================== spaceless cluster goldens

CT_RESEARCH_TEST("tier3.clus.spaceless_cluster_goldens", "tier3", "U4a",
        "spaceless script runs, combining clusters, whitespace runs and "
        "format-linked clusters behave exactly as the pinned goldens demand",
        {
          const Value goldens =
              ct::json::parse(ct::read_file(ct::path_from_utf8(CT_FIXTURE_DIR) /
                                            "universal" /
                                            "cluster_goldens.json"));
          CT_EQ(goldens.at("schema").as_string(),
                std::string("crow-cluster-goldens/1"));
          CT_EQ(goldens.at("cases").size(), std::size_t(21));  // R7-08: exact
          int checked = 0;
          for (const auto& c : goldens.at("cases").items()) {
            const std::string id = c.at("id").as_string();
            const ct::fs::path home = ctx.make_home("gold_" + id);
            ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
            if (c.at("brain").as_string() == "off")
              env.push_back({"CROW_BRAIN", "0"});
            ctx.ingest("context", c.at("row_key").as_string(),
                       c.at("row_value").as_string(), {"--polarity", "1.0"},
                       env);
            const Value hits = ctx.crow_json(
                {"recall", "--query", c.at("query").as_string(), "--top-k", "3",
                 "--no-stats"},
                env);
            CT_TRUE(strict_utf8(hits.dump()));
            const std::string expect = c.at("expect").as_string();
            if (expect == "top1") {
              const std::string want =
                  c.has("expect_key") ? c.at("expect_key").as_string()
                                      : c.at("row_key").as_string();
              // Single-row home: the golden doc promises exactly one hint.
              CT_EQ(hits.size(), std::size_t(1));
              expect_exact_top1(hits, want, id);
            } else if (expect == "empty") {
              if (hits.size() != 0) {
                CT_FAIL(id + ": expected no fabricated rows, got " +
                        std::to_string(hits.size()));
              }
            } else {
              CT_FAIL("unknown golden expectation: " + expect);
            }
            ++checked;
          }
          CT_EQ(checked, static_cast<int>(goldens.at("cases").size()));
        })

CT_RESEARCH_TEST("tier3.clus.ascii_spaced_bytes_invariant_across_v3", "tier3", "U4a",
        "the v2->v3 token migration leaves ASCII/spaced-script token blobs and "
        "all vectors byte-identical and keeps their recall hints unchanged",
        {
          const ct::fs::path home = ctx.make_home("ascii_invariant");
          seed_row(ctx, home, "ascii probe row",
                   "use snake_case for python names");
          seed_row(ctx, home, "кириллица проба", "настройка сборки проекта");
          seed_row(ctx, home, "ไทยทดสอบ", "การพัฒนาระบบคลาวด์ในกรุงเทพมหานคร");
          seed_row(ctx, home, "中文测试行", "上海物流网络的仓储调度优化方案");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};

          const Value before_ascii = recall(ctx, home, "python naming snake_case");
          const Value before_cyr = recall(ctx, home, "настройка сборки");
          expect_exact_top1(before_ascii, "ascii probe row", "ascii pre");
          expect_exact_top1(before_cyr, "кириллица проба", "cyrillic pre");

          const auto rows_before = snapshot_rows(home);
          set_meta(home, "tokenizer_version", "2");
          ctx.expect_ok(trigger_v3(ctx, home, "ascii-invariant"));
          CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));

          const auto rows_after = snapshot_rows(home);
          expect_vectors_unchanged(rows_before, rows_after, "v2->v3 migration");
          for (const auto& [uid, row] : rows_before) {
            const bool spaced = row.key_text == "ascii probe row" ||
                                row.key_text == "кириллица проба";
            if (spaced && rows_after.at(uid).tokens != row.tokens) {
              CT_FAIL("ASCII/spaced token blob changed in v2->v3 migration: " +
                      row.key_text);
            }
          }

          const Value after_ascii = recall(ctx, home, "python naming snake_case");
          const Value after_cyr = recall(ctx, home, "настройка сборки");
          CT_EQ(after_ascii.dump(), before_ascii.dump());
          CT_EQ(after_cyr.dump(), before_cyr.dump());
        })

// ================================================ v2->v3 migration matrix

CT_RESEARCH_TEST("tier3.clus.v3_matrix_absent_and_v2_migrate", "tier3", "U4b",
        "an absent or \"2\" tokenizer_version migrates atomically to \"3\" and "
        "the bank keeps serving exact recall", {
          int case_no = 0;
          for (const std::string marker : {std::string(""), std::string("2")}) {
            const std::string tag =
                marker.empty() ? "absent" : "v2_" + std::to_string(case_no);
            const ct::fs::path home = ctx.make_home("v3_migrate_" + tag);
            seed_row(ctx, home, "migration probe row " + tag,
                     "exact recall must survive the token migration");
            seed_row(ctx, home, "한국어 이행 행",
                     "토큰 버전 이행 뒤에도 어휘 조회가 유지되어야 한다");
            if (marker.empty())
              clear_meta(home, "tokenizer_version");
            else
              set_meta(home, "tokenizer_version", marker.c_str());

            const auto before = snapshot_rows(home);
            ctx.expect_ok(trigger_v3(ctx, home, tag));
            CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
            expect_vectors_unchanged(before, snapshot_rows(home), tag.c_str());

            expect_exact_top1(recall(ctx, home, "migration probe row " + tag),
                              "migration probe row " + tag, tag);
            expect_exact_top1(recall(ctx, home, "한국어 이행 행"), "한국어 이행 행",
                              tag);
            ++case_no;
          }
        })

CT_RESEARCH_TEST("tier3.clus.v3_matrix_v3_noop", "tier3", "U4b",
        "a home already at \"3\" is a byte-identical no-op on the next open",
        {
          const ct::fs::path home = ctx.make_home("v3_noop");
          seed_row(ctx, home, "noop probe row", "a second open must change nothing");
          seed_row(ctx, home, "第二检查行", "再次打开必须是无操作的字节级一致");
          set_meta(home, "tokenizer_version", "3");

          const auto before = snapshot_rows(home);
          const Value hints_before = recall(ctx, home, "noop probe row");
          const std::string digest =
              ct::sha256_hex(ct::read_file(home / "crow.db"));

          ctx.expect_ok(trigger_v3(ctx, home, "noop"));
          CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
          CT_EQ(ct::sha256_hex(ct::read_file(home / "crow.db")), digest);
          CT_EQ(count_token_changes(before, snapshot_rows(home)), std::size_t(0));

          const Value hints_after = recall(ctx, home, "noop probe row");
          CT_EQ(hints_after.dump(), hints_before.dump());
          expect_exact_top1(hints_after, "noop probe row", "noop");
        })

CT_RESEARCH_TEST("tier3.clus.v3_matrix_foreign_neural_dark", "tier3", "U4b",
        "every other present tokenizer_version stays foreign: stored bytes "
        "untouched and neural reads fully dark - brain-on is uid-set equal to "
        "the text-only oracle (no extra rows at any similarity) with the exact "
        "hit at rank 0",
        {
          int case_no = 0;
          for (const std::string marker :
               {std::string("7"), std::string("v9"), std::string("2.0")}) {
            const std::string tag = "foreign_" + std::to_string(case_no);
            const ct::fs::path home = ctx.make_home("v3_" + tag);
            seed_row(ctx, home, "foreign probe row " + tag,
                     "the neural channel must stay dark on a foreign version");
            seed_row(ctx, home, "第二行 " + tag, "另一个主题的完全不同的内容");
            set_meta(home, "tokenizer_version", marker.c_str());

            const auto before = snapshot_rows(home);
            ctx.expect_ok(trigger_v3(ctx, home, tag));
            // Foreign version: stored bytes untouched, marker preserved.
            CT_EQ(read_meta(home, "tokenizer_version"), marker);
            const auto after = snapshot_rows(home);
            CT_EQ(count_token_changes(before, after), std::size_t(0));
            expect_vectors_unchanged(before, after, tag.c_str());

            // Neural/token-version-mismatched reads are dark: brain-on never
            // scores a row the CROW_BRAIN=0 lexical oracle does not score.
            const Value on = recall(ctx, home, "foreign probe row " + tag);
            const Value off = recall(ctx, home, "foreign probe row " + tag,
                                     {{"CROW_BRAIN", "0"}});
            expect_neural_dark(on, off, tag);
            // R3-04: pin the foreign brain-on read to oracle uid-set equality
            // (no extra rows at any similarity - the frozen similarity-0.0
            // admission rows are forbidden on a foreign home) with the exact
            // lexical hit at rank 0: the pending-case standard.
            CT_EQ(on.size(), off.size());
            for (const auto& n : on.items()) {
              bool in_off = false;
              for (const auto& o : off.items())
                if (o.at("entry_uid").as_string() ==
                    n.at("entry_uid").as_string())
                  in_off = true;
              if (!in_off)
                CT_FAIL(tag + ": brain-on returned a row the dark oracle did " +
                        "not: " + n.at("entry_uid").as_string());
            }
            expect_exact_top1(on, "foreign probe row " + tag,
                              tag + " dark uid-set");
            ++case_no;
          }
        })

CT_RESEARCH_TEST("tier3.clus.v3_pending_lock_fail_open", "tier3", "U4b",
        "a contended write lock leaves the v2 home pending and fail-open: no "
        "bytes flip, reads re-derive or stay dark, and the next open completes "
        "the migration", {
          const ct::fs::path home = ctx.make_home("v3_pending");
          seed_row(ctx, home, "pending probe row",
                   "pending migration must never score stale token blobs");
          seed_row(ctx, home, "待機中の行",
                   "迁移待机中不能拿旧词元打分");
          set_meta(home, "tokenizer_version", "2");

          const auto before = snapshot_rows(home);
          const std::string digest =
              ct::sha256_hex(ct::read_file(home / "crow.db"));
          {
            WriteLock lock = WriteLock::hold(home);
            ctx.expect_ok(trigger_v3(ctx, home, "pending"));
            CT_EQ(ct::sha256_hex(ct::read_file(home / "crow.db")), digest);
            CT_EQ(read_meta(home, "tokenizer_version"), std::string("2"));
            CT_EQ(count_token_changes(before, snapshot_rows(home)),
                  std::size_t(0));

            // Pending reads re-derive with v3 in memory or stay dark: the only
            // allowed outcomes are an empty result or the exact hit at rank 0.
            const Value hits = recall(ctx, home, "pending probe row");
            if (hits.size() != 0) {
              expect_exact_top1(hits, "pending probe row", "pending re-derive");
            }
          }  // lock released

          ctx.expect_ok(trigger_v3(ctx, home, "pending-complete"));
          CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
          expect_exact_top1(recall(ctx, home, "pending probe row"),
                            "pending probe row", "post-lock completion");
        })

CT_RESEARCH_TEST("tier3.clus.v3_crash_never_tears_state", "tier3", "U4b",
        "killing the migration trigger mid-flight leaves a uniform state - "
        "never a torn one (a flipped version carries only canonical v3 "
        "tokens) - and the bank keeps serving exact recall", {
          const std::string prompt = "crash probe row";
          const std::string payload =
              ct::obj({{"lastUserInput", Value::string(prompt)},
                       {"conversationId", Value::string("v3-crash")}})
                  .dump();
          bool pre_flip_seen = false;
          for (int delay_ms : {1, 6, 20, 55, 120}) {
            const std::string tag = "v3_crash_" + std::to_string(delay_ms);
            const ct::fs::path home = ctx.make_home(tag);
            seed_row(ctx, home, prompt, "crash atomicity probe row body");
            seed_row(ctx, home, "크래시 점검 행", "원자성이 유지되어야 한다");
            set_meta(home, "tokenizer_version", "2");
            const auto before = snapshot_rows(home);

            ct::ChildSession child(
                ctx.binary(), {"hook", "pre-invocation", "--format", "text"},
                ctx.env_with({{"CROW_HOME", ct::p2s(home)}}), home);
            child.write_line(payload);
            std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
            child.terminate();

            const std::string version = read_meta(home, "tokenizer_version");
            const std::size_t changed =
                count_token_changes(before, snapshot_rows(home));
            ctx.report("clus.v3_crash delay=" + std::to_string(delay_ms) +
                       "ms changed=" + std::to_string(changed) + "/" +
                       std::to_string(before.size()) + " version=" + version);
            CT_TRUE(version == "2" || version == "3");
            if (version == "2") {
              pre_flip_seen = true;
              // The atomic version flip never happened, so no row may have
              // been rewritten: a crash must not tear the token state.
              CT_EQ(changed, std::size_t(0));
            } else {
              // R3-06: the flip happened, so every row must already carry the
              // canonical v3 tokens. Byte-compare against a canonically
              // migrated twin home so both orderings (rewrite-then-flip and
              // flip-then-rewrite) are pinned: a crash that leaves version 3
              // with stale or partial row tokens fails here.
              const ct::fs::path twin = ctx.make_home(tag + "_twin");
              seed_row(ctx, twin, prompt, "crash atomicity probe row body");
              seed_row(ctx, twin, "크래시 점검 행", "원자성이 유지되어야 한다");
              set_meta(twin, "tokenizer_version", "2");
              ctx.expect_ok(trigger_v3(ctx, twin, tag + "_twin"));
              CT_EQ(read_meta(twin, "tokenizer_version"), std::string("3"));
              const auto crashed_rows = snapshot_rows(home);
              const auto twin_rows = snapshot_rows(twin);
              CT_EQ(crashed_rows.size(), twin_rows.size());
              std::map<std::string, std::string> twin_tokens;
              for (const auto& [uid, row] : twin_rows) {
                (void)uid;
                twin_tokens[row.key_text] = row.tokens;
              }
              // R3-26: whole-row detection in both directions with named
              // failures - the raw row count and the key index must agree so
              // a duplicate key_text cannot mask a lost row.
              CT_EQ(twin_tokens.size(), twin_rows.size());
              for (const auto& [uid, row] : crashed_rows) {
                (void)uid;
                auto it = twin_tokens.find(row.key_text);
                if (it == twin_tokens.end())
                  CT_FAIL("crash state holds an unknown row: " + row.key_text);
                if (it->second != row.tokens)
                  CT_FAIL("crash left torn v3 tokens for row: " + row.key_text);
              }
              for (const auto& [key_text, tok] : twin_tokens) {
                (void)tok;
                bool present = false;
                for (const auto& [uid, row] : crashed_rows) {
                  (void)uid;
                  if (row.key_text == key_text) present = true;
                }
                if (!present)
                  CT_FAIL("crash state lost a whole row: " + key_text);
              }
            }

            // Whatever happened, one complete pass finishes the migration and
            // leaves the canonical v3 blobs behind (a verifying pass with the
            // version dropped rewrites zero bytes).
            ctx.expect_ok(trigger_v3(ctx, home, tag));
            CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
            clear_meta(home, "tokenizer_version");
            const auto canon_before = snapshot_rows(home);
            ctx.expect_ok(trigger_v3(ctx, home, tag + "_verify"));
            CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
            CT_EQ(count_token_changes(canon_before, snapshot_rows(home)),
                  std::size_t(0));

            expect_exact_top1(recall(ctx, home, prompt), prompt, tag);
          }
          // R3-13: the atomicity pin is only credited when at least one delay
          // observed the un-flipped version (the zero-rewrite guard actually
          // executed). If every crash landed after the flip, the race window
          // was never hit - fail loudly instead of passing vacuously.
          if (!pre_flip_seen)
            CT_FAIL("no interleaving observed: every crash landed after the "
                    "version flip, so the atomicity pin is not credited");
        })

// ===================================================== U4c lexical v3 fixture

CT_RESEARCH_TEST("tier3.clus.v3_lexical_only_fixture_native_shadow", "tier3", "U4c",
        "the checked-in lexical-only CROW_BRAIN=0 no-model v3 fixture has the "
        "exact adversarial shape and the native surface still serves it", {
          const ct::fs::path fixture =
              ct::path_from_utf8(CT_FIXTURE_DIR) / "universal" /
              "lexical_v3_home" / "crow.db";
          CT_TRUE(ct::file_exists(fixture));
          const ct::fs::path home = ctx.make_home("lexical_v3");
          ct::write_file(home / "crow.db", ct::read_file(fixture));

          // Fixture shape: tokenizer_version "3", zero vector rows, zero
          // encoder identity - the exact case the retired Python reader must
          // refuse for reads AND writes (U4c). This harness runs no Python by
          // policy, so the refusal assertion lives on the Python surface; the
          // fixture is pinned here so that suite consumes one shared artifact.
          CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
          CT_EQ(read_meta(home, "encoder_identity"), std::string(""));
          const auto rows = snapshot_rows(home);
          CT_GE(rows.size(), std::size_t(3));
          for (const auto& [uid, row] : rows) {
            CT_TRUE(row.key_vec.empty());
            CT_TRUE(row.val_vec.empty());
            // R3-19: tokens are the central artifact of the token migration
            // this fixture represents; every row must carry a nonempty token
            // blob (the shared artifact U4c's Python refusal suite consumes).
            CT_FALSE(row.tokens.empty());
            CT_FALSE(row.key_text.empty());
          }

          // Native shadow: the native surface serves the v3 lexical home
          // (contrast boundary proving the fixture is genuinely v3 + live).
          const Value hits = recall(ctx, home, "lexical probe row");
          expect_exact_top1(hits, "lexical probe row", "native v3 shadow");
          const Value off = recall(ctx, home, "lexical probe row",
                                   {{"CROW_BRAIN", "0"}});
          expect_exact_top1(off, "lexical probe row", "native v3 shadow off");
        })

// ============================================== R6-02 ingest pending window

CT_RESEARCH_TEST("tier3.clus.r602_pending_home_ingest_merges_and_self_heals", "tier3",
        "U4b",
        "R6-02 companion: a near-duplicate ingest into a stale-stamped home "
        "(ledger Absent or \"2\", bogus stored blob) merges instead of "
        "duplicating and the next open completes the token migration", {
          int case_no = 0;
          for (const std::string marker : {std::string(""), std::string("2")}) {
            const std::string tag =
                marker.empty() ? "absent" : "v2_" + std::to_string(case_no);
            const ct::fs::path home = ctx.make_home("r602_pending_" + tag);
            const std::string key = "r602 merge probe " + tag;
            const std::string value =
                "near duplicate rows must merge through rederived lexical "
                "tokens during the pending window " +
                tag;
            seed_row(ctx, home, key, value);
            // Simulate the older generation: stamp the ledger pre-v3 and plant
            // a bogus v2-style blob with zero term overlap with the true text.
            if (marker.empty())
              clear_meta(home, "tokenizer_version");
            else
              set_meta(home, "tokenizer_version", marker.c_str());
            const std::string bogus = "zzv2bogus qqv2bogus " + tag;
            set_tokens(home, key, bogus);
            CT_EQ(count_rows(home), 1);

            // Near-duplicate ingest (different key, high text overlap).
            const Value out = ctx.ingest(
                "context", key + " again", value + " cleanly",
                {"--polarity", "1.0"}, {{"CROW_HOME", ct::p2s(home)}});
            // The discriminating claim: the merge found the incumbent via the
            // re-derived vector. The pre-fix code scored the query against the
            // bogus blob (cosine ~0), inserted a duplicate and reported
            // "ingested" here.
            CT_EQ(out.at("status").as_string(), std::string("merged"));
            CT_NEAR(out.at("ingest_count").as_number(), 2.0, 1e-9);
            CT_EQ(count_rows(home), 1);

            // Self-heal: the next open completes the migration and the merged
            // row ends up carrying canonical v3 tokens.
            ctx.expect_ok(trigger_v3(ctx, home, "r602-" + tag));
            CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
            const auto rows = snapshot_rows(home);
            CT_EQ(rows.size(), std::size_t(1));
            CT_FALSE(rows.begin()->second.tokens == bogus);
            CT_FALSE(rows.begin()->second.tokens.empty());
            ++case_no;
          }
        })

// One crow_ingest tools/call request over the MCP stdio surface (same shape
// as the ingest-parity unit's helper).
Value mcp_ingest_request(int id, const std::string& key,
                         const std::string& value, const std::string& reg,
                         double polarity) {
  return ct::mcp_request(
      id, "tools/call",
      ct::obj({{"name", Value::string("crow_ingest")},
               {"arguments",
                ct::obj({{"key", Value::string(key)},
                         {"value", Value::string(value)},
                         {"register", Value::string(reg)},
                         {"polarity", Value::number(polarity)}})}}));
}

Value mcp_tool_payload(const ct::McpResult& result, int id) {
  const Value& tool = ct::mcp_by_id(result, id).at("result");
  CT_FALSE(tool.at("isError").as_bool());
  return ct::json::parse(tool.at("content")[0].at("text").as_string());
}

CT_RESEARCH_TEST("tier3.clus.r602_contended_pending_mcp_ingest_merges_rederived",
        "tier3", "U4b",
        "R6-02: an MCP stdio server opened while the write lock is held goes "
        "pending and stays up; its near-duplicate crow_ingest then merges on "
        "text re-derived through crow::text (never scoring the v3 query "
        "against the stale v2 blob), fails open with no user-facing error, "
        "and the next open completes the migration", {
          const ct::fs::path home = ctx.make_home("r602_mcp_pending");
          const std::string key = "r602 mcp pending merge probe";
          const std::string value =
              "server opened during contention serves pending ingest which "
              "must merge on rederived lexical tokens";
          seed_row(ctx, home, key, value);
          set_meta(home, "tokenizer_version", "2");
          const std::string bogus = "zzv2bogus qqv2bogus mcp";
          set_tokens(home, key, bogus);
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};

          // Hold the write lock across the server's whole open: its bounded
          // token migration exhausts its three attempts (each bounded by the
          // 5 s admin busy timeout) and goes pending, and the server keeps
          // serving. The lock lifts only after the open has given up, so the
          // server connection stays on the pending ledger for its lifetime:
          // the exact stale-blob window R6-02 closes.
          ct::McpResult mcp;
          {
            WriteLock lock = WriteLock::hold(home);
            std::future<ct::McpResult> child = std::async(
                std::launch::async, [&] {
                  return ct::mcp_roundtrip(
                      ctx, {mcp_ingest_request(1, key + " again",
                                               value + " cleanly", "context",
                                               1.0)},
                      env);
                });
            // 17 s > 3 attempts x 5 s busy timeout: the open is provably
            // pending before the lock lifts; the ingest transaction itself
            // begins after the open and blocks until the release.
            std::this_thread::sleep_for(std::chrono::seconds(17));
            lock.release();
            mcp = child.get();
          }
          // Fail open: the server answered normally, no RPC/tool error.
          CT_EQ(mcp.exit_code, 0);
          const Value out = mcp_tool_payload(mcp, 1);
          // The discriminating claim: the merge found the incumbent through
          // the re-derived vector. The pre-fix code scored the query against
          // the bogus v2 blob (cosine ~0), inserted a duplicate row and
          // reported "ingested" here.
          CT_EQ(out.at("status").as_string(), std::string("merged"));
          CT_NEAR(out.at("ingest_count").as_number(), 2.0, 1e-9);
          CT_EQ(count_rows(home), 1);

          // Next open self-heals the pending migration; the merged row ends
          // up carrying canonical v3 tokens.
          ctx.expect_ok(trigger_v3(ctx, home, "r602-mcp"));
          CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
          const auto rows = snapshot_rows(home);
          CT_EQ(rows.size(), std::size_t(1));
          CT_FALSE(rows.begin()->second.tokens == bogus);
          CT_FALSE(rows.begin()->second.tokens.empty());
        })

CT_RESEARCH_TEST("tier3.clus.r602_foreign_ingest_stays_dark", "tier3", "U4b",
        "R6-02/R7-03: on a foreign ledger the near-duplicate scan stays dark - "
        "the ingest stores a fresh row instead of merging against foreign "
        "blobs, the fresh row carries no neural payload, and every incumbent "
        "byte (tokens and vectors) stays untouched", {
          const ct::fs::path home = ctx.make_home("r602_foreign");
          const std::string key = "r602 foreign probe row";
          const std::string value =
              "foreign generation near duplicate ingest must stay dark";
          seed_row(ctx, home, key, value);
          set_meta(home, "tokenizer_version", "7");
          const std::string bogus = "zzforeignbogus qqforeignbogus";
          set_tokens(home, key, bogus);
          const auto before = snapshot_rows(home);
          const std::string neural_before = dump_neural_state(home);
          // Prove the process encoder was live for the seed: without this the
          // fresh row's empty vectors below would prove nothing (a model-less
          // run writes NULL vectors on every insert, dark or not).
          CT_FALSE(before.begin()->second.key_vec.empty());
          CT_FALSE(before.begin()->second.val_vec.empty());

          const Value out = ctx.ingest(
              "context", key + " again", value + " cleanly",
              {"--polarity", "1.0"}, {{"CROW_HOME", ct::p2s(home)}});
          // Dark: no semantic merge against a foreign blob; the fresh row is
          // stored alongside, exactly like the recall foreign policy.
          CT_EQ(out.at("status").as_string(), std::string("ingested"));
          CT_EQ(count_rows(home), 2);

          const auto after = snapshot_rows(home);
          CT_EQ(read_meta(home, "tokenizer_version"), std::string("7"));
          for (const auto& [uid, row] : before) {
            auto it = after.find(uid);
            if (it == after.end())
              CT_FAIL("foreign ingest vanished an incumbent row: " + uid);
            if (it->second.tokens != row.tokens)
              CT_FAIL("foreign ingest rewrote stored tokens: " + uid);
            if (it->second.key_vec != row.key_vec ||
                it->second.val_vec != row.val_vec) {
              CT_FAIL("foreign ingest rewrote stored vectors: " + uid);
            }
          }
          // R7-03 dark write policy for the fresh row itself: no vector
          // payload even though the process encoder owns the home's vector
          // space, and no neural-state movement at all.
          CT_EQ(after.size(), std::size_t(2));
          for (const auto& [uid, row] : after) {
            if (before.count(uid) != 0) continue;
            CT_FALSE(row.tokens.empty());
            CT_TRUE(row.key_vec.empty());
            CT_TRUE(row.val_vec.empty());
          }
          CT_EQ(dump_neural_state(home), neural_before);
        })


CT_RESEARCH_TEST("tier3.clus.r703_foreign_exact_key_refuses_without_rewrite", "tier3",
        "U4b",
        "R7-03: on a foreign ledger an exact-key ingest (longer value, the "
        "input a merge would rewrite) refuses the write without touching the "
        "incumbent - tokens, value and every frozen merge field stay byte-"
        "identical and neural state is untouched - because the schema's "
        "UNIQUE(register, key_text) bars the literal fresh-row fall-through; "
        "the canonical control arm still merges",
        {
          const std::string key = "r703 exact key probe";
          const std::string value_v1 = "the incumbent body stays foreign";
          const std::string value_v2 =
              "the incumbent body stays foreign even when the new value is "
              "longer and a merge would have won it";

          // Foreign arm.
          const ct::fs::path foreign_home = ctx.make_home("r703_foreign_exact");
          seed_row(ctx, foreign_home, key, value_v1);
          set_meta(foreign_home, "tokenizer_version", "9");
          const std::string bogus = "zzforeignbogus exactkey";
          set_tokens(foreign_home, key, bogus);
          const auto before = snapshot_full_rows(foreign_home);
          const std::string neural_before = dump_neural_state(foreign_home);
          CT_EQ(before.size(), std::size_t(1));
          const std::string incumbent_uid = before.begin()->first;

          const Value out = ctx.ingest(
              "context", key, value_v2, {"--polarity", "1.0"},
              {{"CROW_HOME", ct::p2s(foreign_home)}});
          // The discriminating claims: exit 0 with a refusal, not a merge and
          // not an IntegrityError. Pre-fix code took the exact-key merge arm
          // (status "merged") and rewrote value_text, tokens, polarity_net,
          // importance, ingest_count and updated_at of the incumbent; a
          // literal fresh-row fall-through instead dies on the schema's
          // UNIQUE(register, key_text) with a user-facing error - the dark
          // arm is the remediation's "skip the rewrite" branch.
          CT_EQ(out.at("status").as_string(), std::string("rejected"));
          CT_EQ(out.at("reason").as_string(),
                std::string("foreign_token_ledger"));
          CT_EQ(count_rows(foreign_home), 1);

          const auto after = snapshot_full_rows(foreign_home);
          CT_EQ(after.size(), std::size_t(1));
          const FullRow& incumbent = after.at(incumbent_uid);
          const FullRow& was = before.at(incumbent_uid);
          // Every byte/value a merge would have rewritten is frozen.
          if (incumbent.value_text != was.value_text)
            CT_FAIL("foreign exact-key ingest rewrote incumbent value_text");
          if (incumbent.tokens != was.tokens)
            CT_FAIL("foreign exact-key ingest rewrote incumbent tokens");
          if (incumbent.key_vec != was.key_vec ||
              incumbent.val_vec != was.val_vec)
            CT_FAIL("foreign exact-key ingest rewrote incumbent vectors");
          CT_NEAR(incumbent.polarity_net, was.polarity_net, 1e-12);
          CT_NEAR(incumbent.importance, was.importance, 1e-12);
          CT_NEAR(incumbent.created_at, was.created_at, 1e-12);
          CT_NEAR(incumbent.updated_at, was.updated_at, 1e-12);
          CT_EQ(incumbent.ingest_count, was.ingest_count);
          CT_EQ(incumbent.status, was.status);

          // Neural state (register_state EMA, synapses) untouched and the
          // foreign marker preserved.
          CT_EQ(dump_neural_state(foreign_home), neural_before);
          CT_EQ(read_meta(foreign_home, "tokenizer_version"),
                std::string("9"));

          // Canonical control: same input on a "3" home must still take the
          // merge arm, so the foreign result above is arm-discriminated and
          // not an artifact of the input shape.
          const ct::fs::path canon_home = ctx.make_home("r703_canon_exact");
          seed_row(ctx, canon_home, key, value_v1);
          set_meta(canon_home, "tokenizer_version", "3");
          const Value ctl = ctx.ingest("context", key, value_v2,
                                       {"--polarity", "1.0"},
                                       {{"CROW_HOME", ct::p2s(canon_home)}});
          CT_EQ(ctl.at("status").as_string(), std::string("merged"));
          CT_NEAR(ctl.at("polarity_net").as_number(), 2.0, 1e-9);
          CT_NEAR(ctl.at("ingest_count").as_number(), 2.0, 1e-9);
          CT_EQ(count_rows(canon_home), 1);
          const auto ctl_rows = snapshot_full_rows(canon_home);
          CT_EQ(ctl_rows.size(), std::size_t(1));
          CT_EQ(ctl_rows.begin()->second.value_text, value_v2);
        })

// =========================================== R7-04: non-TEXT ledger is Foreign

CT_RESEARCH_TEST("tier3.clus.v3_matrix_non_text_ledger_is_foreign", "tier3", "U4b",
        "R7-04: a PRESENT non-TEXT tokenizer_version is Foreign, never Absent - "
        "INTEGER 2/4, REAL 2.5 and a BLOB holding exactly '2' or '3' keep their "
        "stored bytes and their poisoned token blobs through every open, while "
        "absent/NULL/TEXT-'2' still migrate to TEXT '3' and the verdict agrees "
        "with the retired Python oracle's refusal predicate on the same bytes",
        {
          struct Arm {
            const char* tag;
            bool blob_affinity;   // re-declare brain_meta.value without TEXT
            const char* value_sql;
            const char* expect_typeof;
            bool expect_foreign;
          };
          const Arm arms[] = {
              // The shipped schema: TEXT affinity stores '2' as TEXT, so the
              // byte-exact "2" stays Migratable exactly as before.
              {"text2", false, "'2'", "text", false},
              // The shipped schema plus a NUMERIC-looking value: still TEXT,
              // still not "2", so still Foreign (pre-existing behaviour).
              {"text4", false, "'4'", "text", true},
              // No row at all: Absent, migrates.
              {"absent", false, nullptr, "", false},
              // BLOB affinity, NULL value: the adjudicated Absent policy.
              {"blob_null", true, "NULL", "null", false},
              // The discriminating arms: the SAME payload bytes as a migrating
              // or canonical TEXT ledger, stored as another storage class. A
              // classifier that coerces, parses or swallows a typed-read error
              // calls these Absent/Migratable/Canonical and rewrites the
              // foreign home; the oracle refuses every one of them.
              {"int2", true, "2", "integer", true},
              {"int3", true, "3", "integer", true},
              {"int4", true, "4", "integer", true},
              {"real25", true, "2.5", "real", true},
              {"blob_text2", true, "x'32'", "blob", true},
              {"blob_text3", true, "x'33'", "blob", true},
          };

          int case_no = 0;
          for (const Arm& arm : arms) {
            const std::string tag =
                std::string("r704_") + arm.tag + std::string("_") +
                std::to_string(case_no++);
            const ct::fs::path home = ctx.make_home(tag);
            const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
            ctx.ingest("context", "r704 probe row " + tag,
                       "a foreign storage class must never be coerced",
                       {"--polarity", "1.0"}, env);
            // Poison the stored blob: a migration pass rewrites it to the
            // canonical form, so "the blob is still the poison afterwards" is
            // a direct read of "no migration ran".
            const std::string poison = "zzr704poison qqzr704poison";
            set_tokens(home, "r704 probe row " + tag, poison);

            if (arm.blob_affinity) {
              declare_ledger_without_text_affinity(home);
            }
            clear_meta(home, "tokenizer_version");
            if (arm.value_sql != nullptr) {
              set_meta_literal(home, "tokenizer_version", arm.value_sql);
            }

            // The fixture actually produced the storage class under test: an
            // affinity that silently coerced would make the whole arm vacuous.
            CT_EQ(read_meta_typeof(home, "tokenizer_version"),
                  std::string(arm.expect_typeof));
            // The agreement test with the retired Python semantics, computed
            // from the same stored bytes before anything can change them:
            // CrowDB refuses a home whose raw ledger is neither absent, NULL
            // nor the str "2", and this classifier must be Foreign on exactly
            // that set.
            CT_EQ(python_refuses_ledger(home), arm.expect_foreign);

            const std::string cell_before =
                read_meta_cell(home, "tokenizer_version");
            const std::string digest_before = file_digest(home / "crow.db");

            // Bounded open (the hook) and an unbounded read open: both consult
            // the one classifier.
            ctx.expect_ok(trigger_v3(ctx, home, tag));
            const Value hits = recall(ctx, home, "r704 probe row " + tag);

            const std::string cell_after =
                read_meta_cell(home, "tokenizer_version");
            if (arm.expect_foreign) {
              CT_EQ(cell_after, cell_before);
              CT_EQ(file_digest(home / "crow.db"), digest_before);
              const auto rows = snapshot_rows(home);
              CT_EQ(rows.size(), std::size_t(1));
              if (rows.begin()->second.tokens != poison) {
                CT_FAIL(tag + ": a present " + arm.expect_typeof +
                        " ledger was coerced into a migration - the stored "
                        "token blob was rewritten");
              }
              // Still foreign on the next open, and still read as a foreign
              // home: dark neural service with the exact lexical hit at rank 0.
              ctx.expect_ok(trigger_v3(ctx, home, tag + "_again"));
              CT_EQ(read_meta_cell(home, "tokenizer_version"), cell_before);
              const Value off = recall(ctx, home, "r704 probe row " + tag,
                                       {{"CROW_BRAIN", "0"}});
              expect_neural_dark(hits, off, tag);
            } else {
              // Absent / NULL / byte-exact TEXT "2": the preserved matrix arm.
              CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
              const auto rows = snapshot_rows(home);
              CT_EQ(rows.size(), std::size_t(1));
              if (rows.begin()->second.tokens == poison) {
                CT_FAIL(tag + ": legacy ledger " + arm.expect_typeof +
                        " was not migrated (poisoned blob survives)");
              }
              expect_exact_top1(hits, "r704 probe row " + tag, tag);
            }
          }
        })


// ========================== R7-05: Foreign verdict blocks vector maintenance

CT_RESEARCH_TEST("tier3.clus.r705_foreign_ledger_blocks_vector_maintenance", "tier3",
        "U4b",
        "R7-05: a Foreign token verdict skips open-maintenance vector migration"
        " and reset entirely - on a home a REAL model encoded whose recorded"
        " identity is another real model's space (the exact re-embed trigger),"
        " the bounded hook, session-start, CLI recall, admin and MCP opens leave"
        " the vectors, register centroids, synapses, evolve ledger, both"
        " brain_meta rows and the whole file byte-identical across repeated"
        " opens, writes still fail open without touching the incumbent state,"
        " and the identical home with a legacy TEXT '2' ledger DOES reconcile",
        {
          // ---- arm 1 (the claim): foreign non-TEXT ledger, real blink model,
          // recorded identity of a DIFFERENT real model. Pre-fix this home was
          // re-embedded into blink and its register_state/synapses/
          // entry_evolve_hits rows were deleted on the first unbounded open.
          const ct::fs::path home = ctx.make_home("r705_foreign_frozen");
          ct::ml_install_blink_model(ctx, home);
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
          ctx.ingest("context", "u4b alpha row", "first probe body vectors",
                     {"--polarity", "1.0"}, env);
          ctx.ingest("context", "u4b beta row", "두 번째_probe 본문 한국어",
                     {"--polarity", "-1.0"}, env);
          ctx.ingest("context", "u4b gamma row", "third probe body topic",
                     {"--polarity", "1.0"}, env);
          const std::string uid_a = uid_of_key(home, "u4b alpha row");
          const std::string uid_b = uid_of_key(home, "u4b beta row");
          const std::string uid_c = uid_of_key(home, "u4b gamma row");
          seed_synapse(home, uid_a, uid_b);
          seed_synapse(home, uid_b, uid_c);
          // The foreign builder's own evolve rows, written directly: the freeze
          // claim cannot lean on recall telemetry to create them, because under
          // R9-07 a Foreign home records no telemetry at all.
          seed_evolve_row(home, uid_a, 1.5);
          seed_evolve_row(home, uid_b, 0.25);
          seed_evolve_row(home, uid_c, 0.75);
          // Non-vacuity BEFORE any open: the state the claim protects exists.
          // (Pre-fix, the first open after the ledger is poisoned deletes these
          // edges and rows wholesale, so the freeze assertions below fail.)
          CT_EQ(vector_row_count(home), 3);
          CT_TRUE(dump_neural_state(home).find(uid_a) != std::string::npos);
          CT_TRUE(dump_neural_state(home).find(uid_c) != std::string::npos);
          CT_EQ(count_rows(home), 3);

          // The trigger shape, asserted BEFORE any open so the freeze below is
          // a claim about the gate and not about an inert home.
          declare_ledger_without_text_affinity(home);
          clear_meta(home, "tokenizer_version");
          set_meta_literal(home, "tokenizer_version", "4");
          set_meta_literal(home, "encoder_identity", "'potion-base-8M'");
          CT_EQ(read_meta_typeof(home, "tokenizer_version"),
                std::string("integer"));
          CT_EQ(read_meta(home, "encoder_identity"),
                std::string("potion-base-8M"));
          CT_EQ(python_refuses_ledger(home), true);
          CT_FALSE(has_meta_key(home, "migration_pending"));

          // Warm the derived neural state a vector reset deletes.
          ctx.expect_ok(ctx.hook("pre-invocation", "text",
                                 ct::obj({{"lastUserInput",
                                           Value::string("u4b alpha row")},
                                          {"conversationId",
                                           Value::string("r705-warm")}})
                                     .dump(),
                                 env));
          ctx.crow_json({"recall", "--query", "u4b alpha row", "--top-k", "3"},
                        env);

          const std::string vector_before = dump_vector_state(home);
          const std::string neural_before = dump_neural_state(home);
          const std::string evolve_before = dump_evolve_state(home);
          const std::string cell_before =
              read_meta_cell(home, "tokenizer_version");
          const std::string digest_before = file_digest(home / "crow.db");
          // Non-vacuity, stated as the claim it proves: pre-fix the ledger was
          // mis-read as Absent, so the first unbounded open above re-embedded
          // the space and deleted the synapse graph and the evolve ledger here.
          if (neural_before.find(uid_a) == std::string::npos) {
            CT_FAIL("R7-05: a Foreign token verdict did not stop open-maintenance"
                    " vector migration - the non-TEXT ledger was read as Absent"
                    " and the open deleted the home's synapse graph");
          }
          if (evolve_before.find('=') == std::string::npos) {
            CT_FAIL("R7-05: a Foreign token verdict did not stop open-maintenance"
                    " vector migration - the entry_evolve_hits similarity ledger"
                    " was emptied");
          }

          // Read-style opens, three rounds: not one page may move, so no build
          // can ping-pong the home back and forth.
          //
          // Scope of this test: Database::apply_open's maintenance
          // reconciliation and the explicit hash->model promotion. The other
          // foreign-home writers are pinned elsewhere - recall telemetry by
          // tier3.clus.r907_foreign_recall_telemetry_frozen (R9-07) and the
          // CLS/sleep pass by tier3.clus.r901_foreign_ledger_freezes_session_start_cls
          // (R9-01, crow_sleep.cpp). This fixture keeps episodes_since_sleep
          // below kConsolidationMinEpisodes, so no sleep pass is due here and
          // the digests below stay exact.
          for (const char* round : {"r705-a1", "r705-a2", "r705-a3"}) {
            open_read_only_surfaces(ctx, home, round);
            CT_EQ(file_digest(home / "crow.db"), digest_before);
            CT_EQ(read_meta_cell(home, "tokenizer_version"), cell_before);
            CT_EQ(read_meta(home, "encoder_identity"),
                  std::string("potion-base-8M"));
            CT_FALSE(has_meta_key(home, "migration_pending"));
          }
          CT_EQ(dump_vector_state(home), vector_before);
          CT_EQ(dump_neural_state(home), neural_before);
          CT_EQ(dump_evolve_state(home), evolve_before);
          CT_EQ(vector_row_count(home), 3);

          // ---- arm 1b: the write surfaces still serve (hooks fail open) and
          // still never rewrite the foreign home's incumbent state. The
          // post-tool hook stores its own row, so the claim is per-uid byte
          // equality of the incumbent rows, not a row count.
          const auto incumbents_before = snapshot_full_rows(home);
          ctx.expect_ok(ctx.hook("post-tool", "text",
                                 ct::obj({{"command",
                                           Value::string("cmake --build build")},
                                          {"exit_code", Value::integer(0)}})
                                     .dump(),
                                 env));
          const std::string digest_before_write = file_digest(home / "crow.db");
          const Value ingested = ctx.ingest(
              "context", "u4b delta row", "a foreign home still accepts writes",
              {"--polarity", "1.0"}, env);
          CT_EQ(ingested.at("status").as_string(), std::string("ingested"));
          CT_TRUE(file_digest(home / "crow.db") != digest_before_write);
          const auto incumbents_after = snapshot_full_rows(home);
          for (const auto& [uid, was] : incumbents_before) {
            auto it = incumbents_after.find(uid);
            if (it == incumbents_after.end()) {
              CT_FAIL("R7-05: a foreign home lost an incumbent row: " + uid);
            }
            const FullRow& current = it->second;
            if (current.key_vec != was.key_vec ||
                current.val_vec != was.val_vec) {
              CT_FAIL("R7-05: a foreign home rewrote an incumbent vector: " +
                      uid);
            }
            if (current.tokens != was.tokens) {
              CT_FAIL("R7-05: a foreign home rewrote incumbent tokens: " + uid);
            }
          }
          for (const auto& [uid, row] : incumbents_after) {
            if (incumbents_before.count(uid) != 0) continue;
            // R7-03 dark write policy: a row this build adds to a foreign home
            // carries text only, never a vector of its own.
            CT_TRUE(row.key_vec.empty());
            CT_TRUE(row.val_vec.empty());
          }
          CT_EQ(read_meta(home, "encoder_identity"),
                std::string("potion-base-8M"));
          CT_EQ(read_meta_cell(home, "tokenizer_version"), cell_before);
          // The seeded edges survived (a vector migration deletes the table).
          CT_TRUE(dump_neural_state(home).find(uid_a) != std::string::npos);
          CT_TRUE(dump_neural_state(home).find(uid_c) != std::string::npos);

          // ---- arm 1c (the second gate): an explicit hash-only home under a
          // real model, i.e. the exact state the hash->model promotion exists
          // for. Open maintenance never re-embeds a "hash" home (it returns
          // before the rewrite), so this state reaches migrate_vector_space
          // only through the explicit promotion call in the CLI's and the stdio
          // server's prepare_neural_space. With a Foreign verdict that call must
          // refuse on its own: the identity stays "hash", every stored vector
          // byte and every synapse survives, and the file stays frozen. Pre-fix
          // the ledger mis-read let the promotion rewrite the space here.
          const ct::fs::path hash_home = ctx.make_home("r705_hash_identity");
          ct::ml_install_blink_model(ctx, hash_home);
          const ct::EnvList hash_env = {{"CROW_HOME", ct::p2s(hash_home)},
                                        {"CROW_NO_MODEL", "1"}};
          ctx.ingest("context", "u4b alpha row", "first probe body vectors",
                     {"--polarity", "1.0"}, hash_env);
          ctx.ingest("context", "u4b beta row", "두 번째_probe 본문 한국어",
                     {"--polarity", "-1.0"}, hash_env);
          const std::string h_uid_a = uid_of_key(hash_home, "u4b alpha row");
          const std::string h_uid_b = uid_of_key(hash_home, "u4b beta row");
          seed_synapse(hash_home, h_uid_a, h_uid_b);
          // A genuine hash-only home: the projection stamped its own identity.
          CT_EQ(read_meta(hash_home, "encoder_identity"), std::string("hash"));
          CT_EQ(vector_row_count(hash_home), 2);
          declare_ledger_without_text_affinity(hash_home);
          clear_meta(hash_home, "tokenizer_version");
          set_meta_literal(hash_home, "tokenizer_version", "4");
          CT_EQ(read_meta_typeof(hash_home, "tokenizer_version"),
                std::string("integer"));
          const std::string hash_state = dump_vector_state(hash_home);
          const std::string hash_neural = dump_neural_state(hash_home);
          const std::string hash_digest = file_digest(hash_home / "crow.db");
          // Non-vacuity: the state the promotion rewrites really exists - the
          // synapse edge and both rows' hash vector payloads.
          CT_TRUE(hash_neural.find(h_uid_a) != std::string::npos);
          {
            const auto hrows = snapshot_rows(hash_home);
            CT_EQ(hrows.size(), std::size_t(2));
            for (const auto& [uid, row] : hrows) {
              CT_FALSE(row.key_vec.empty());
              CT_FALSE(row.val_vec.empty());
            }
          }
          // Opens with the real model ACTIVE: this is the promotion condition.
          for (const char* round : {"r705-hash", "r705-hash2"}) {
            open_read_only_surfaces(ctx, hash_home, round);
            CT_EQ(file_digest(hash_home / "crow.db"), hash_digest);
            CT_EQ(dump_vector_state(hash_home), hash_state);
            CT_EQ(dump_neural_state(hash_home), hash_neural);
            CT_EQ(read_meta(hash_home, "encoder_identity"),
                  std::string("hash"));
            CT_EQ(read_meta_cell(hash_home, "tokenizer_version"),
                  std::string("integer:34"));
            CT_FALSE(has_meta_key(hash_home, "migration_pending"));
          }

          // ---- arm 2 (the discriminator): the identical home shape with a
          // legacy TEXT '2' ledger DOES reconcile. Without this the freeze
          // above could be any home's behaviour.
          const ct::fs::path ctl = ctx.make_home("r705_legacy_control");
          ct::ml_install_blink_model(ctx, ctl);
          const ct::EnvList cenv = {{"CROW_HOME", ct::p2s(ctl)}};
          ctx.ingest("context", "u4b alpha row", "first probe body vectors",
                     {"--polarity", "1.0"}, cenv);
          ctx.ingest("context", "u4b beta row", "두 번째_probe 본문 한국어",
                     {"--polarity", "-1.0"}, cenv);
          ctx.ingest("context", "u4b gamma row", "third probe body topic",
                     {"--polarity", "1.0"}, cenv);
          seed_synapse(ctl, uid_of_key(ctl, "u4b alpha row"),
                       uid_of_key(ctl, "u4b beta row"));
          set_meta(ctl, "tokenizer_version", "2");
          set_meta(ctl, "encoder_identity", "potion-base-8M");
          CT_EQ(vector_row_count(ctl), 3);
          ctx.expect_ok(ctx.hook("pre-invocation", "text",
                                 ct::obj({{"lastUserInput",
                                           Value::string("u4b alpha row")},
                                          {"conversationId",
                                           Value::string("r705-ctl-warm")}})
                                     .dump(),
                                 cenv));
          const std::string ctl_vector_before = dump_vector_state(ctl);
          CT_TRUE(dump_neural_state(ctl).find(
                      uid_of_key(ctl, "u4b beta row")) != std::string::npos);
          open_read_only_surfaces(ctx, ctl, "r705-ctl");
          CT_EQ(read_meta(ctl, "tokenizer_version"), std::string("3"));
          CT_EQ(read_meta(ctl, "encoder_identity"),
                std::string("blink-multilingual-64M"));
          if (dump_vector_state(ctl) == ctl_vector_before) {
            CT_FAIL("R7-05 control: the legacy TEXT '2' home did not reconcile"
                    " its vector space, so the foreign freeze proves nothing");
          }
          CT_EQ(vector_row_count(ctl), 3);  // rewritten, not emptied

          // ---- arm 3: a plain TEXT foreign marker ("9") freezes the same
          // state, so the R7-05 gate does not depend on the R7-04 storage-class
          // fix. Same trigger shape: identity potion, encoder blink.
          const ct::fs::path t9 = ctx.make_home("r705_text_foreign");
          ct::ml_install_blink_model(ctx, t9);
          const ct::EnvList tenv = {{"CROW_HOME", ct::p2s(t9)}};
          ctx.ingest("context", "u4b alpha row", "first probe body vectors",
                     {"--polarity", "1.0"}, tenv);
          ctx.ingest("context", "u4b beta row", "두 번째_probe 본문 한국어",
                     {"--polarity", "-1.0"}, tenv);
          seed_synapse(t9, uid_of_key(t9, "u4b alpha row"),
                       uid_of_key(t9, "u4b beta row"));
          set_meta(t9, "tokenizer_version", "9");
          set_meta(t9, "encoder_identity", "potion-base-8M");
          const std::string t9_vector = dump_vector_state(t9);
          const std::string t9_neural = dump_neural_state(t9);
          const std::string t9_evolve = dump_evolve_state(t9);
          const std::string t9_digest = file_digest(t9 / "crow.db");
          open_read_only_surfaces(ctx, t9, "r705-t9a");
          open_read_only_surfaces(ctx, t9, "r705-t9b");
          CT_EQ(file_digest(t9 / "crow.db"), t9_digest);
          CT_EQ(dump_vector_state(t9), t9_vector);
          CT_EQ(dump_neural_state(t9), t9_neural);
          CT_EQ(dump_evolve_state(t9), t9_evolve);
          CT_EQ(read_meta(t9, "tokenizer_version"), std::string("9"));
          CT_EQ(read_meta(t9, "encoder_identity"),
                std::string("potion-base-8M"));
          CT_FALSE(has_meta_key(t9, "migration_pending"));

          // ---- arm 4: the refusal is fail-open service, not a broken bank.
          // A foreign home still answers with its exact lexical hit, identically
          // to the text-only oracle, on every surface exercised above.
          const Value on = recall(ctx, home, "u4b alpha row");
          const Value off = recall(ctx, home, "u4b alpha row",
                                   {{"CROW_BRAIN", "0"}});
          expect_neural_dark(on, off, "r705-frozen");
          expect_exact_top1(on, "u4b alpha row", "r705-frozen service");
          ctx.report("clus.r705 foreign verdict blocks open-maintenance vector"
                     " state (integer + TEXT arms), writes fail open, the"
                     " legacy TEXT '2' arm reconciles and settles");
        })

// ==================================================== R9-01 sleep freeze

CT_RESEARCH_TEST("tier3.clus.r901_foreign_ledger_freezes_session_start_cls", "tier3",
        "R9-01",
        "R9-01: a Foreign token ledger freezes the CLS sleep pass on a home"
        " whose encoder identity MATCHES the process encoder - a due"
        " session-start (twice) and a manual admin evolve leave the whole"
        " crow.db byte-identical (synapses, register_state, entry_evolve_hits"
        " and brain_meta value-identical) while the identical canonical home"
        " consolidates for real (weak edge pruned, orphan swept, eligibility"
        " trace zeroed, [sleep] row promoted, register recentered, due"
        " counters stamped) and a migratable '2' home still migrates to '3'"
        " and sleeps per the existing authority",
        {
          const char* kKeys[3] = {"r901 shared topic alpha",
                                  "r901 shared topic beta",
                                  "r901 shared topic gamma"};

          // One fixture shape, three token ledgers: real blink vectors on a
          // home whose recorded identity is this process's own encoder space,
          // so vector_space_writable passes and the CLS body is reachable -
          // the token ledger is the only gate under test. The extra "arch"
          // anchor row is outside the cluster (never homogenized) and only
          // feeds tier-1 of the bias block, so the session-start hook renders
          // a real payload while the gate refuses.
          auto build_home = [&](const char* name) {
            const ct::fs::path home = ctx.make_home(name);
            ct::ml_install_blink_model(ctx, home);
            const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
            for (const char* key : kKeys) {
              const Value out =
                  ctx.ingest("context", key, std::string("r901 body ") + key,
                             {"--polarity", "1.0"}, env);
              CT_EQ(out.at("status").as_string(), std::string("ingested"));
            }
            const Value anchor =
                ctx.ingest("arch", "r901 bias anchor",
                           "the hook still renders this core row",
                           {"--polarity", "1.0"}, env);
            CT_EQ(anchor.at("status").as_string(), std::string("ingested"));
            return std::make_pair(home, env);
          };

          // Arm every CLS mutation the freeze claim covers: one promotable
          // cluster (identical key vectors -> cosine 1.0, plus two session
          // buckets per row) and all three synapse prune gates (weight/age,
          // orphan sweep, eligibility floor), then make the pass due.
          auto arm_cls_triggers = [&](const ct::fs::path& home) {
            const std::string uid_a = uid_of_key(home, kKeys[0]);
            const std::string uid_b = uid_of_key(home, kKeys[1]);
            const std::string uid_c = uid_of_key(home, kKeys[2]);
            share_key_vector(home, kKeys[0], kKeys[1]);
            share_key_vector(home, kKeys[0], kKeys[2]);
            for (const std::string& uid : {uid_a, uid_b, uid_c}) {
              seed_evolve_hits(home, uid);
            }
            seed_synapse_state(home, uid_a, uid_b, 0.01, 0.0, 1.0);
            seed_synapse_state(home, "r901-ghost-src", uid_c, 1.0, 0.0, 1.0);
            seed_synapse_state(home, uid_b, uid_c, 1.0, 1e-4, 1.0);
            set_meta(home, "episodes_since_sleep", "32");
            set_meta(home, "last_sleep_at", "1");
          };

          auto due_session_start = [&](const ct::EnvList& env,
                                       const char* tag) {
            const ct::ProcResult run = ctx.hook(
                "session-start", "text",
                ct::obj({{"conversationId", Value::string(tag)}}).dump(), env);
            // Hooks fail open: the gate is a refusal inside the body, never a
            // failing hook.
            ctx.expect_ok(run);
            CT_CONTAINS(run.out, "User Bias");
          };

          auto sleep_row_count = [&](const ct::fs::path& home) {
            int count = 0;
            for (const auto& [uid, row] : snapshot_full_rows(home)) {
              if (row.key_text.rfind("[sleep] ", 0) == 0) ++count;
            }
            return count;
          };

          // ---- arm 1: matching-identity FOREIGN home (the claim) --------
          // Built with real blink vectors while the ledger is canonical, then
          // flipped to a Foreign verdict: the recorded identity
          // "blink-multilingual-64M" EQUALS the process encoder, so the
          // vector_space_writable identity gate passes and the token ledger is
          // the only thing standing between this home and the CLS rewrite
          // (the pre-fix binary mutates this exact fixture).
          const std::pair<ct::fs::path, ct::EnvList> foreign =
              build_home("r901_foreign_cls");
          const ct::fs::path& home = foreign.first;
          const ct::EnvList& env = foreign.second;
          arm_cls_triggers(home);
          set_meta(home, "tokenizer_version", "9");
          CT_EQ(read_meta(home, "encoder_identity"),
                std::string("blink-multilingual-64M"));
          CT_EQ(read_meta(home, "tokenizer_version"), std::string("9"));
          CT_EQ(read_meta_typeof(home, "tokenizer_version"),
                std::string("text"));
          CT_TRUE(python_refuses_ledger(home));
          CT_EQ(vector_row_count(home), 4);  // 3 cluster rows + the anchor

          // Non-vacuity BEFORE any run: the state the claim protects exists
          // and every prune/promote trigger is armed.
          const std::string state_before = dump_vector_state(home);
          const std::string neural_before = dump_neural_state(home);
          const std::string evolve_before = dump_evolve_state(home);
          const std::string digest_before = file_digest(home / "crow.db");
          const int edges_before = synapse_count(home);
          const int rows_before = count_rows(home);
          const std::string uid_a = uid_of_key(home, kKeys[0]);
          const std::string uid_b = uid_of_key(home, kKeys[1]);
          const std::string uid_c = uid_of_key(home, kKeys[2]);
          CT_TRUE(evolve_before.find('=') != std::string::npos);
          CT_TRUE(neural_before.find(uid_a) != std::string::npos);
          CT_TRUE(neural_before.find(uid_c) != std::string::npos);
          CT_NEAR(synapse_eligibility(home, uid_b, uid_c), 1e-4, 1e-12);
          CT_GE(edges_before, 3);
          CT_EQ(sleep_row_count(home), 0);

          due_session_start(env, "r901-foreign");
          // Byte-identical whole file: nothing promoted, pruned, recentered,
          // dropped or stamped. The per-class dumps make the four protected
          // state classes legible; dump_vector_state is the strict form (each
          // cell with its declared type and hex bytes).
          CT_EQ(file_digest(home / "crow.db"), digest_before);
          CT_EQ(dump_vector_state(home), state_before);
          CT_EQ(dump_neural_state(home), neural_before);
          CT_EQ(dump_evolve_state(home), evolve_before);
          CT_EQ(synapse_count(home), edges_before);
          CT_NEAR(synapse_eligibility(home, uid_b, uid_c), 1e-4, 1e-12);
          CT_EQ(count_rows(home), rows_before);
          CT_EQ(sleep_row_count(home), 0);
          CT_EQ(read_meta(home, "episodes_since_sleep"), std::string("32"));
          CT_EQ(read_meta(home, "last_sleep_at"), std::string("1"));

          // Every automatic lifecycle path: a second due session-start is
          // just as frozen (no delayed write, no ping-pong), and the due
          // bookkeeping stays armed for a future owner of the home.
          due_session_start(env, "r901-foreign-2");
          CT_EQ(file_digest(home / "crow.db"), digest_before);
          CT_EQ(read_meta(home, "episodes_since_sleep"), std::string("32"));

          // The manual admin evolve entry refuses through the same gate.
          const Value evolve = ctx.admin("evolve", ct::json::Value(), env);
          CT_FALSE(evolve.at("sleep").at("ran").as_bool());
          CT_EQ(file_digest(home / "crow.db"), digest_before);
          CT_EQ(read_meta(home, "episodes_since_sleep"), std::string("32"));

          // A non-TEXT Foreign ledger (the R7-04 storage-class arm of the same
          // classifier) freezes the pass identically.
          declare_ledger_without_text_affinity(home);
          clear_meta(home, "tokenizer_version");
          set_meta_literal(home, "tokenizer_version", "4");
          CT_EQ(read_meta_typeof(home, "tokenizer_version"),
                std::string("integer"));
          CT_TRUE(python_refuses_ledger(home));
          const std::string digest_nontext = file_digest(home / "crow.db");
          // Snapshot AFTER the ledger surgery: the classifier cell changed
          // from TEXT '9' to INTEGER 4 by design, so the freeze claim compares
          // the post-surgery state, not the TEXT-arm capture above.
          const std::string state_nontext = dump_vector_state(home);
          due_session_start(env, "r901-foreign-nontext");
          CT_EQ(file_digest(home / "crow.db"), digest_nontext);
          CT_EQ(dump_vector_state(home), state_nontext);
          CT_EQ(read_meta(home, "episodes_since_sleep"), std::string("32"));

          // ---- arm 2: CANONICAL discriminating control ------------------
          // The byte-identical fixture with this build's own "3" ledger: the
          // same due session-start must consolidate for real, or the freeze
          // above proves nothing.
          const std::pair<ct::fs::path, ct::EnvList> control =
              build_home("r901_canonical_cls");
          const ct::fs::path& ctl = control.first;
          const ct::EnvList& cenv = control.second;
          arm_cls_triggers(ctl);
          CT_EQ(read_meta(ctl, "tokenizer_version"), std::string("3"));
          CT_EQ(read_meta(ctl, "encoder_identity"),
                std::string("blink-multilingual-64M"));
          const std::string ctl_digest = file_digest(ctl / "crow.db");
          const int ctl_edges = synapse_count(ctl);
          const int ctl_rows = count_rows(ctl);
          const std::string ctl_uid_b = uid_of_key(ctl, kKeys[1]);
          const std::string ctl_uid_c = uid_of_key(ctl, kKeys[2]);

          due_session_start(cenv, "r901-canonical");
          CT_TRUE(file_digest(ctl / "crow.db") != ctl_digest);
          // pruning: the weak/aged edge and the orphan are gone, the
          // surviving edge's eligibility trace is zeroed, nothing else died.
          CT_EQ(synapse_count(ctl), ctl_edges - 2);
          CT_NEAR(synapse_eligibility(ctl, ctl_uid_b, ctl_uid_c), 0.0, 1e-12);
          // promotion: exactly one [sleep] rule over the three-episode
          // cluster, so the foreign "no promotion" claim is armed.
          CT_EQ(count_rows(ctl), ctl_rows + 1);
          CT_EQ(sleep_row_count(ctl), 1);
          // state mutation: the due bookkeeping is reset and stamped.
          CT_EQ(read_meta(ctl, "episodes_since_sleep"), std::string("0"));
          CT_NEAR(std::stod(read_meta(ctl, "last_sleep_at")),
                  std::stod(ct::kDefaultNow), 1.0);

          // ---- arm 3: MIGRATABLE home keeps its existing authority ------
          // A TEXT "2" ledger is not Foreign: the open migrates it to "3" (the
          // migration unit's authority) and the due CLS pass runs as always,
          // so the gate is Foreign-only rather than "anything but 3".
          const std::pair<ct::fs::path, ct::EnvList> migratable =
              build_home("r901_migratable_cls");
          const ct::fs::path& mhome = migratable.first;
          const ct::EnvList& menv = migratable.second;
          seed_synapse_state(mhome, uid_of_key(mhome, kKeys[0]),
                             uid_of_key(mhome, kKeys[1]), 0.01, 0.0, 1.0);
          set_meta(mhome, "tokenizer_version", "2");
          set_meta(mhome, "episodes_since_sleep", "32");
          set_meta(mhome, "last_sleep_at", "1");
          const int m_edges = synapse_count(mhome);

          due_session_start(menv, "r901-migratable");
          CT_EQ(read_meta(mhome, "tokenizer_version"), std::string("3"));
          CT_EQ(read_meta(mhome, "episodes_since_sleep"), std::string("0"));
          CT_EQ(synapse_count(mhome), m_edges - 1);
          CT_NEAR(std::stod(read_meta(mhome, "last_sleep_at")),
                  std::stod(ct::kDefaultNow), 1.0);

          ctx.report(
              "clus.r901 foreign token ledger (TEXT + non-TEXT) freezes the"
              " session-start CLS pass and manual evolve byte-identically on a"
              " matching-identity home, the canonical control consolidates and"
              " the migratable arm migrates then sleeps");
        })

// ================= R9-07: a stats-enabled foreign recall writes nothing at all

CT_RESEARCH_TEST("tier3.clus.r907_foreign_recall_telemetry_frozen", "tier3", "U4b",
        "R9-07: a STATS-ENABLED recall (no --no-stats) of a Foreign home writes"
        " nothing - the foreign marker, every memories row and vector, all"
        " brain_meta rows, the entry_evolve_hits telemetry, the synapse graph,"
        " register_state, the FTS index and the whole file stay byte-identical"
        " across repeated CLI and MCP reads while the hints keep serving"
        " identically to the dark oracle; the canonical control DOES record"
        " telemetry and co-recall, and the migratable arm still tracks",
        {
          // ---- arm 1: real blink model, foreign non-TEXT ledger, identity
          // matching the process encoder (so vector_space_writable is true and
          // nothing but the token verdict can refuse the write).
          const ct::fs::path home = ctx.make_home("r907_foreign_telemetry");
          ct::ml_install_blink_model(ctx, home);
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
          ctx.ingest("context", "r907 alpha row", "first probe body vectors",
                     {"--polarity", "1.0"}, env);
          ctx.ingest("context", "r907 beta row", "두 번째_probe 본문 한국어",
                     {"--polarity", "-1.0"}, env);
          ctx.ingest("context", "r907 gamma row", "third probe body topic",
                     {"--polarity", "1.0"}, env);
          const std::string uid_a = uid_of_key(home, "r907 alpha row");
          const std::string uid_b = uid_of_key(home, "r907 beta row");
          const std::string uid_c = uid_of_key(home, "r907 gamma row");
          seed_synapse(home, uid_a, uid_b);
          seed_synapse(home, uid_b, uid_c);

          declare_ledger_without_text_affinity(home);
          clear_meta(home, "tokenizer_version");
          set_meta_literal(home, "tokenizer_version", "4");
          CT_EQ(read_meta_typeof(home, "tokenizer_version"),
                std::string("integer"));
          CT_EQ(python_refuses_ledger(home), true);
          CT_EQ(read_meta(home, "encoder_identity"),
                std::string("blink-multilingual-64M"));

          // Non-vacuity: the counters start at zero, so "unchanged" below is a
          // real claim about a write that would otherwise happen.
          const auto counters0 = read_telemetry_counters(home);
          CT_EQ(counters0.recall_hits, 0LL);
          CT_EQ(counters0.evolve_rows, 0LL);
          CT_GE(counters0.synapse_rows, 2LL);  // the two seeded edges
          const std::string telemetry0 = dump_recall_telemetry(home);
          const std::string neural0 = dump_neural_state(home);
          const std::string cell0 = read_meta_cell(home, "tokenizer_version");
          const std::string digest0 = file_digest(home / "crow.db");

          // The read itself still works and stays dark-equal to the oracle.
          const Value on = recall(ctx, home, "r907 alpha row");  // stats ON
          expect_exact_top1(on, "r907 alpha row", "r907 foreign read");
          const Value dark = recall(ctx, home, "r907 alpha row",
                                    {{"CROW_BRAIN", "0"}});
          expect_neural_dark(on, dark, "r907-frozen");

          // Repeated stats-enabled reads through BOTH surfaces that default to
          // track_stats = true: the CLI recall and the MCP crow_recall tool.
          for (int round = 0; round < 3; ++round) {
            ctx.expect_ok(ctx.crow({"recall", "--query", "r907 alpha row",
                                    "--top-k", "3"}, {}, env));
            ctx.expect_ok(ctx.crow({"recall", "--query", "r907 beta row",
                                    "--top-k", "3"}, {}, env));
            std::vector<Value> reqs;
            Value args = Value::object();
            args.set("query", Value::string("r907 gamma row"));
            args.set("top_k", Value::integer(3));
            Value params = Value::object();
            params.set("name", Value::string("crow_recall"));
            params.set("arguments", std::move(args));
            reqs.push_back(ct::mcp_request(1, "tools/call", std::move(params)));
            const ct::McpResult mcp = ct::mcp_roundtrip(ctx, reqs, env);
            CT_EQ(mcp.exit_code, 0);
            CT_FALSE(ct::mcp_by_id(mcp, 1).at("result").at("isError").as_bool());
            CT_EQ(read_meta_cell(home, "tokenizer_version"), cell0);
          }

          // The whole-home claim: telemetry, vectors, meta, synapses, register
          // state and FTS are all byte-identical, and not one page of the file
          // moved (WAL checkpoints on close, so the digest is a real claim).
          // Short failure messages: a telemetry dump is megabytes and would
          // bury the claim, so the equality is stated, not printed.
          if (dump_recall_telemetry(home) != telemetry0) {
            CT_FAIL("R9-07: a stats-enabled recall of a Foreign home wrote"
                    " telemetry (memories counters / entry_evolve_hits /"
                    " synapses / register_state / FTS / brain_meta changed)");
          }
          if (dump_neural_state(home) != neural0) {
            CT_FAIL("R9-07: a stats-enabled recall of a Foreign home rewrote"
                    " register_state or the synapse graph");
          }
          const auto counters1 = read_telemetry_counters(home);
          CT_EQ(counters1.recall_hits, counters0.recall_hits);
          CT_EQ(counters1.evolve_rows, counters0.evolve_rows);
          CT_EQ(counters1.synapse_rows, counters0.synapse_rows);
          CT_NEAR(counters1.evolve_sim_sum, counters0.evolve_sim_sum, 0.0);
          CT_NEAR(counters1.synapse_weight_sum, counters0.synapse_weight_sum,
                  0.0);
          CT_EQ(read_meta_cell(home, "tokenizer_version"), cell0);
          CT_EQ(read_meta(home, "encoder_identity"),
                std::string("blink-multilingual-64M"));
          CT_FALSE(has_meta_key(home, "migration_pending"));
          CT_EQ(file_digest(home / "crow.db"), digest0);
          CT_EQ(vector_row_count(home), 3);

          // Refusing to record changes nothing about the ANSWER: the same
          // stats-enabled query, re-run after the freeze, is byte-identical to
          // the text-only oracle, and repeats identically (no drift from the
          // telemetry the home did not receive).
          const Value stats_on = ctx.crow_json(
              {"recall", "--query", "r907 alpha row", "--top-k", "3"}, env);
          const Value stats_oracle = ctx.crow_json(
              {"recall", "--query", "r907 alpha row", "--top-k", "3"},
              {{std::string("CROW_HOME"), ct::p2s(home)},
               {std::string("CROW_BRAIN"), std::string("0")}});
          CT_EQ(stats_on.dump(), stats_oracle.dump());
          expect_exact_top1(stats_on, "r907 alpha row", "r907 foreign stats-on");
          const Value again = ctx.crow_json(
              {"recall", "--query", "r907 alpha row", "--top-k", "3"}, env);
          CT_EQ(again.dump(), stats_on.dump());
          CT_EQ(file_digest(home / "crow.db"), digest0);

          // ---- arm 2 (the discriminator): the identical Canonical home DOES
          // record telemetry and wire co-recall edges, so the freeze above is
          // the Foreign verdict and normal behaviour is preserved.
          const ct::fs::path ctl = ctx.make_home("r907_canonical_control");
          ct::ml_install_blink_model(ctx, ctl);
          const ct::EnvList cenv = {{"CROW_HOME", ct::p2s(ctl)}};
          ctx.ingest("context", "r907 alpha row", "first probe body vectors",
                     {"--polarity", "1.0"}, cenv);
          ctx.ingest("context", "r907 beta row", "두 번째_probe 본문 한국어",
                     {"--polarity", "-1.0"}, cenv);
          ctx.ingest("context", "r907 gamma row", "third probe body topic",
                     {"--polarity", "1.0"}, cenv);
          set_meta(ctl, "tokenizer_version", "3");
          CT_EQ(read_meta(ctl, "encoder_identity"),
                std::string("blink-multilingual-64M"));
          const auto c0 = read_telemetry_counters(ctl);
          CT_EQ(c0.recall_hits, 0LL);
          CT_EQ(c0.evolve_rows, 0LL);
          const std::string c_state0 = dump_recall_telemetry(ctl);
          for (int round = 0; round < 3; ++round) {
            ctx.expect_ok(ctx.crow({"recall", "--query", "r907 alpha row",
                                    "--top-k", "3"}, {}, cenv));
            ctx.expect_ok(ctx.crow({"recall", "--query", "r907 beta row",
                                    "--top-k", "3"}, {}, cenv));
          }
          if (dump_recall_telemetry(ctl) == c_state0) {
            CT_FAIL("R9-07 control: a Canonical home recorded no telemetry, so"
                    " the foreign freeze above would prove nothing");
          }
          const auto c1 = read_telemetry_counters(ctl);
          CT_GT(c1.recall_hits, c0.recall_hits);    // recall_hits ratcheted
          CT_GT(c1.evolve_rows, c0.evolve_rows);    // similarity ledger grew
          CT_GT(c1.evolve_sim_sum, 0.0);
          CT_GT(c1.synapse_rows, c0.synapse_rows);  // co-recall wired edges
          expect_exact_top1(recall(ctx, ctl, "r907 alpha row"),
                            "r907 alpha row", "r907 canonical read");

          // ---- arm 3: a plain TEXT foreign marker freezes the same state, so
          // the gate does not depend on the R7-04 storage-class fix.
          const ct::fs::path t9 = ctx.make_home("r907_text_foreign");
          ct::ml_install_blink_model(ctx, t9);
          const ct::EnvList tenv = {{"CROW_HOME", ct::p2s(t9)}};
          ctx.ingest("context", "r907 alpha row", "first probe body vectors",
                     {"--polarity", "1.0"}, tenv);
          ctx.ingest("context", "r907 beta row", "두 번째_probe 본문 한국어",
                     {"--polarity", "-1.0"}, tenv);
          set_meta(t9, "tokenizer_version", "9");
          const std::string t9_state = dump_recall_telemetry(t9);
          const std::string t9_digest = file_digest(t9 / "crow.db");
          for (int round = 0; round < 2; ++round) {
            ctx.expect_ok(ctx.crow({"recall", "--query", "r907 alpha row",
                                    "--top-k", "3"}, {}, tenv));
          }
          if (dump_recall_telemetry(t9) != t9_state) {
            CT_FAIL("R9-07: a stats-enabled recall of a TEXT-'9' Foreign home"
                    " wrote telemetry");
          }
          CT_EQ(file_digest(t9 / "crow.db"), t9_digest);
          CT_EQ(read_meta(t9, "tokenizer_version"), std::string("9"));

          // ---- arm 4: the migratable ("2") arm still migrates AND still
          // tracks telemetry: the gate is Foreign-only, not pending/legacy.
          const ct::fs::path mig = ctx.make_home("r907_migratable_tracks");
          ct::ml_install_blink_model(ctx, mig);
          const ct::EnvList menv = {{"CROW_HOME", ct::p2s(mig)}};
          ctx.ingest("context", "r907 alpha row", "first probe body vectors",
                     {"--polarity", "1.0"}, menv);
          ctx.ingest("context", "r907 beta row", "두 번째_probe 본문 한국어",
                     {"--polarity", "-1.0"}, menv);
          set_meta(mig, "tokenizer_version", "2");
          ctx.expect_ok(ctx.crow({"recall", "--query", "r907 alpha row",
                                  "--top-k", "3"}, {}, menv));
          CT_EQ(read_meta(mig, "tokenizer_version"), std::string("3"));
          CT_GT(read_telemetry_counters(mig).recall_hits, 0LL);
          expect_exact_top1(recall(ctx, mig, "r907 alpha row"),
                            "r907 alpha row", "r907 migratable");
          ctx.report("clus.r907 stats-enabled foreign recall is byte-frozen"
                     " (INTEGER + TEXT arms) while canonical telemetry and"
                     " co-recall still record and the migratable arm tracks");
        })
