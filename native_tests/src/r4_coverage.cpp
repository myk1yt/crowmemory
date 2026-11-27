// r4_coverage.cpp - R4-C5 coverage gaps in the DoD claims.
//
// Three contract surfaces the round-4 review found untested
// (fix-list-4.md R4-C5, code-reviewer-report-r4-deepseekv41flash.md P2-3):
//
//   * tier1.registers.all_eight_roundtrip - every one of the eight public
//     registers, explicitly including life_phil and life_context, must
//     ingest, recall and show up in diagnostics;
//   * tier2.admin.drift_seeded_entry_evolve_hits - `admin --action drift`
//     reads entry_evolve_hits directly, so the test seeds that table with
//     known distinct_queries/sim_sum rows and asserts the exact
//     checked/low_quality/threshold output;
//   * tier3.legacy.fts_integrity_and_memories_consistency - after a real
//     recall opens the legacy v2.0 fixture, PRAGMA integrity_check, the
//     FTS5 external-content integrity-check and the
//     memories/memories_fts/memories_fts_docsize counts must all hold.
//
// Direct-SQLite seeding uses the same technique as sleep_wiring.cpp and
// titans_cli.cpp: the black-box surfaces stay the oracle, the write that
// only production code can perform is planted through the sqlite3 C API.
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <sqlite3.h>

#include "harness.hpp"

namespace {

using ct::json::Value;
using Db = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Stmt = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

Db open_home_db(ct::Context& ctx, int flags) {
  sqlite3* raw = nullptr;
  const int rc = sqlite3_open_v2(ct::p2s(ctx.home_file("crow.db")).c_str(), &raw,
                                 flags, nullptr);
  Db db(raw, sqlite3_close);
  CT_EQ(rc, SQLITE_OK);
  return db;
}

void exec_sql(sqlite3* db, const char* sql) {
  char* errmsg = nullptr;
  const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &errmsg);
  if (rc != SQLITE_OK) {
    const std::string msg =
        std::string(sql) + ": " + (errmsg ? errmsg : "unknown error");
    sqlite3_free(errmsg);
    CT_FAIL(msg);
  }
}

std::int64_t query_int(sqlite3* db, const char* sql) {
  sqlite3_stmt* raw = nullptr;
  CT_EQ(sqlite3_prepare_v2(db, sql, -1, &raw, nullptr), SQLITE_OK);
  Stmt stmt(raw, sqlite3_finalize);
  CT_EQ(sqlite3_step(stmt.get()), SQLITE_ROW);
  return sqlite3_column_int64(stmt.get(), 0);
}

std::string query_text(sqlite3* db, const char* sql) {
  sqlite3_stmt* raw = nullptr;
  CT_EQ(sqlite3_prepare_v2(db, sql, -1, &raw, nullptr), SQLITE_OK);
  Stmt stmt(raw, sqlite3_finalize);
  CT_EQ(sqlite3_step(stmt.get()), SQLITE_ROW);
  const unsigned char* text = sqlite3_column_text(stmt.get(), 0);
  return text ? reinterpret_cast<const char*>(text) : std::string();
}

void insert_evolve_hits(sqlite3* db, const std::string& uid,
                        const std::string& queries_json, double sim_sum) {
  sqlite3_stmt* raw = nullptr;
  CT_EQ(sqlite3_prepare_v2(db,
                           "INSERT INTO entry_evolve_hits "
                           "(entry_uid, distinct_queries, sim_sum, last_seen) "
                           "VALUES (?, ?, ?, 1763000000.0)",
                           -1, &raw, nullptr),
        SQLITE_OK);
  Stmt stmt(raw, sqlite3_finalize);
  CT_EQ(sqlite3_bind_text(stmt.get(), 1, uid.c_str(), -1, SQLITE_STATIC),
        SQLITE_OK);
  CT_EQ(sqlite3_bind_text(stmt.get(), 2, queries_json.c_str(), -1,
                          SQLITE_STATIC),
        SQLITE_OK);
  CT_EQ(sqlite3_bind_double(stmt.get(), 3, sim_sum), SQLITE_OK);
  CT_EQ(sqlite3_step(stmt.get()), SQLITE_DONE);
}

// entry_uid of the single row a unique query matches, via the public recall.
std::string uid_for(ct::Context& ctx, const std::string& query) {
  const Value hits =
      ctx.crow_json({"recall", "--query", query, "--top-k", "1", "--no-stats"});
  CT_EQ(hits.size(), std::size_t(1));
  return hits[0].at("entry_uid").as_string();
}

// ---------------------------------------------------------------- registers

CT_TEST("tier1.registers.all_eight_roundtrip", "tier1", "1",
        "all eight registers ingest, recall with the right register/stance, "
        "and appear in diagnostics (includes life_phil and life_context)",
        {
          const std::vector<std::string> kRegisters = {
              "style",  "bug",       "arch",       "context",
              "life_pref", "life_avoid", "life_phil", "life_context"};
          CT_EQ(kRegisters.size(), std::size_t(8));
          for (std::size_t i = 0; i < kRegisters.size(); ++i) {
            const std::string& reg = kRegisters[i];
            const std::string key =
                "regloop marker " + reg + " slot " + std::to_string(i);
            const std::string value = "regloop body for " + reg;
            // life_avoid carries a negative stance; the other seven are
            // positive. Polarity changes stance only, never vector signs.
            const std::string polarity = (reg == "life_avoid") ? "-1.0" : "1.0";
            const Value res =
                ctx.ingest(reg, key, value, {"--polarity", polarity});
            CT_EQ(res.at("status").as_string(), std::string("ingested"));
            CT_EQ(res.at("register").as_string(), reg);

            const Value hits = ctx.crow_json(
                {"recall", "--query", key, "--top-k", "3", "--no-stats"});
            CT_GE(hits.size(), std::size_t(1));
            CT_EQ(hits[0].at("key").as_string(), key);
            CT_EQ(hits[0].at("register").as_string(), reg);
            const std::string expected_stance =
                (reg == "life_avoid") ? "avoid" : "use";
            CT_EQ(hits[0].at("stance").as_string(), expected_stance);
            CT_TRUE(std::isfinite(hits[0].at("similarity").as_number()));
          }

          const Value diag = ctx.admin("diagnostics");
          const Value& by_reg = diag.at("by_register");
          for (const std::string& reg : kRegisters) {
            CT_TRUE(by_reg.has(reg));
            CT_GE(by_reg.at(reg).as_int(), 1LL);
          }
          ctx.report("8/8 registers round-tripped; by_register covers all "
                     "eight including life_phil and life_context");
        })

// ------------------------------------------------------------------- drift

CT_TEST("tier2.admin.drift_seeded_entry_evolve_hits", "tier2", "1",
        "admin drift reads seeded entry_evolve_hits rows: hits>=3 checked, "
        "avg_sim<0.35 low-quality, below-3-hits rows skipped",
        {
          ctx.ingest("context", "drift target alpha note",
                     "drift seeding body alpha", {"--polarity", "1.0"});
          ctx.ingest("context", "drift control beta note",
                     "drift seeding body beta", {"--polarity", "1.0"});
          ctx.ingest("context", "drift short gamma note",
                     "drift seeding body gamma", {"--polarity", "1.0"});
          const std::string uid_a = uid_for(ctx, "drift target alpha note");
          const std::string uid_b = uid_for(ctx, "drift control beta note");
          const std::string uid_c = uid_for(ctx, "drift short gamma note");
          CT_NE(uid_a, uid_b);
          CT_NE(uid_a, uid_c);

          {
            Db db = open_home_db(ctx, SQLITE_OPEN_READWRITE);
            // A: 3 distinct queries, avg 0.60/3 = 0.20 < 0.35 -> low quality.
            insert_evolve_hits(db.get(), uid_a,
                               R"(["qa one","qa two","qa three"])", 0.6);
            // B: 3 distinct queries, avg 1.50/3 = 0.50 -> checked, not low.
            insert_evolve_hits(db.get(), uid_b,
                               R"(["qb one","qb two","qb three"])", 1.5);
            // C: only 2 distinct queries -> never checked.
            insert_evolve_hits(db.get(), uid_c, R"(["qc one","qc two"])", 0.1);
          }

          const Value drift = ctx.admin("drift");
          CT_EQ(drift.at("checked").as_int(), 2LL);
          CT_NEAR(drift.at("threshold_avg_sim").as_number(), 0.35, 1e-12);
          CT_EQ(drift.at("threshold_hits").as_int(), 3LL);

          const Value& low = drift.at("low_quality");
          CT_EQ(low.size(), std::size_t(1));
          CT_EQ(low[0].at("entry_uid").as_string(), uid_a);
          CT_EQ(low[0].at("register").as_string(), std::string("context"));
          CT_EQ(low[0].at("key").as_string(),
                std::string("drift target alpha note"));
          CT_EQ(low[0].at("hits").as_int(), 3LL);
          CT_NEAR(low[0].at("avg_sim").as_number(), 0.2, 1e-9);
          ctx.report("drift: checked=2, low_quality=[alpha@0.20], "
                     "gamma(2 hits) skipped, beta(0.50) checked only");
        })

// ----------------------------------------------------- legacy FTS integrity

CT_TEST("tier3.legacy.fts_integrity_and_memories_consistency", "tier3", "1",
        "after a real recall opens the legacy v2.0 fixture: PRAGMA "
        "integrity_check, FTS5 external-content integrity-check and "
        "memories/FTS/docsize row counts all agree",
        {
          const ct::fs::path fixture =
              ct::path_from_utf8(CT_FIXTURE_DIR) / "legacy_v20.db";
          ct::write_file(ctx.home_file("crow.db"), ct::read_file(fixture));

          // Open the DB through the public surface a user actually takes.
          const Value hits = ctx.crow_json(
              {"recall", "--query", "snake_case python function names",
               "--top-k", "3", "--no-stats"});
          CT_GE(hits.size(), std::size_t(1));
          CT_EQ(hits[0].at("key").as_string(),
                std::string("legacy naming rule"));

          Db db = open_home_db(ctx, SQLITE_OPEN_READWRITE);
          // Whole-file integrity (b-tree, indices).
          CT_EQ(query_text(db.get(), "PRAGMA integrity_check"),
                std::string("ok"));
          // FTS5 external-content check: verifies memories_fts matches the
          // content table row by row and token by token. A mismatch makes
          // sqlite3_step return an error code, which CT_EQ below rejects.
          {
            sqlite3_stmt* raw = nullptr;
            CT_EQ(sqlite3_prepare_v2(
                      db.get(),
                      "INSERT INTO memories_fts(memories_fts) "
                      "VALUES('integrity-check')",
                      -1, &raw, nullptr),
                  SQLITE_OK);
            Stmt stmt(raw, sqlite3_finalize);
            const int rc = sqlite3_step(stmt.get());
            CT_TRUE(rc == SQLITE_ROW || rc == SQLITE_DONE);
          }
          // memories/FTS consistency: one indexed docsize row per content
          // row, and the FTS row count mirrors the content table.
          const std::int64_t memories = query_int(db.get(),
                                                  "SELECT COUNT(*) FROM memories");
          const std::int64_t fts = query_int(
              db.get(), "SELECT COUNT(*) FROM memories_fts");
          const std::int64_t docsize = query_int(
              db.get(), "SELECT COUNT(*) FROM memories_fts_docsize");
          CT_EQ(memories, 5LL);
          CT_EQ(fts, memories);
          CT_EQ(docsize, memories);
          ctx.report("legacy v2.0 fixture: integrity ok, FTS integrity-check "
                     "clean, memories==fts==docsize==5");
        })

}  // namespace
