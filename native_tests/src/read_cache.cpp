// read_cache.cpp - white-box tests for the R4-C3 generation-keyed read caches.
//
// The two caches (FTS5 bm25 in crow_recall.cpp, SYNAPSE adjacency in
// crow_synapse.cpp) must be invisible in behaviour and provably bounded in
// lifetime:
//   * parity      - a cached read returns exactly what an uncached read returns
//                   (the same JSON, the same activation, the same ordering);
//   * same-connection invalidation - an ingest/delete on this connection makes
//                   the next recall see the new state (rows_generation);
//   * cross-process invalidation - a commit from ANOTHER connection (a second
//                   Database object on the same file, exactly what a CLI ingest
//                   or hook is) makes the next recall see it (data_version);
//   * stats-only writes do not defeat the cache - a recall whose stats
//                   transaction only bumps recall counters keeps the text
//                   channel cached (fts_hits grows, no permanent miss);
//   * the co-fire write inside that same transaction DOES invalidate the
//                   diffusion (synapse_generation), because it changes the edge
//                   weights the next diffusion reads.
//
// Deterministic: CROW_TEST_NOW freezes the clock and the encoder is the hash
// fallback of an isolated home (no model installed), so vectors and scores are
// stable across runs.
#include "brain/crow_brain.hpp"
#include "brain/crow_synapse.hpp"
#include "db/crow_db.hpp"
#include "platform/crow_platform.hpp"
#include "support.hpp"
#include "test_framework.hpp"

#include <sqlite3.h>

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace ct {
// This standalone runner has no CLI subject or subprocess context.
class Context {};
}  // namespace ct

namespace {

using crow::db::Database;
using crow::db::IngestOptions;
using crow::db::json;
using crow::db::ReadCacheStats;
using crow::db::RecallOptions;

constexpr std::string_view kQuery = "alpha beta gamma delta";
constexpr std::string_view kBody = "alpha beta gamma delta epsilon";

void set_env(const char* name, const std::string& value) {
#ifdef _WIN32
  CT_TRUE(::SetEnvironmentVariableW(ct::to_wide(name).c_str(),
                                    ct::to_wide(value).c_str()) != 0);
#else
  CT_EQ(::setenv(name, value.c_str(), 1), 0);
#endif
}

// ReadCacheStats holds atomics (diagnostics are lock-free counters), so the
// tests snapshot the four values into a plain struct.
struct Counters {
  std::uint64_t fts_hits = 0;
  std::uint64_t fts_misses = 0;
  std::uint64_t edge_hits = 0;
  std::uint64_t edge_misses = 0;
};

Counters snapshot_stats() {
  const ReadCacheStats& live = crow::db::read_cache_stats();
  Counters copy;
  copy.fts_hits = live.fts_hits.load();
  copy.fts_misses = live.fts_misses.load();
  copy.edge_hits = live.edge_hits.load();
  copy.edge_misses = live.edge_misses.load();
  return copy;
}

// Every row carries a distinct body so the ingest never merges into an
// existing row (the merge path keys on the stored text); the shared query terms
// stay in every body so all rows are candidates of the same FTS match.
std::string ingest_row(Database& db, std::string_view key,
                       std::string_view value) {
  static int sequence = 0;
  IngestOptions options;
  options.key = std::string(key);
  options.value = std::string(value) + " row" + std::to_string(++sequence);
  options.reg = "context";
  options.polarity = 1.0;
  const json result = db.ingest(options);
  CT_EQ(result.at("status"), "ingested");
  return result.at("entry_uid").get<std::string>();
}

// Each test owns its own home: the runner shares CROW_HOME across tests, and
// `ingest` merges on (register, key_text), so a shared home would turn the
// second test's insert into a merge.
Database open_home(std::string_view name) {
  crow::db::OpenOptions options;
  options.home = crow::platform::crow_home() / std::string(name);
  return Database(options);
}

std::string ingest_with_vector(Database& db, std::string_view key,
                               std::string_view value,
                               const std::vector<float>& key_vec) {
  static int sequence = 0;
  IngestOptions options;
  options.key = std::string(key);
  options.value = std::string(value) + " vec" + std::to_string(++sequence);
  options.reg = "context";
  options.polarity = 1.0;
  options.key_vec = crow::brain::serialize_vector(key_vec);
  const json result = db.ingest(options);
  CT_EQ(result.at("status"), "ingested");
  return result.at("entry_uid").get<std::string>();
}

// Same fixture shape with an explicit value vector: the T8-cache decoded
// value-vector cache only has entries to manage when rows carry val_vec.
std::string ingest_with_vectors(Database& db, std::string_view key,
                                std::string_view value,
                                const std::vector<float>& key_vec,
                                const std::vector<float>& val_vec) {
  static int sequence = 0;
  IngestOptions options;
  options.key = std::string(key);
  options.value = std::string(value) + " vvec" + std::to_string(++sequence);
  options.reg = "context";
  options.polarity = 1.0;
  options.key_vec = crow::brain::serialize_vector(key_vec);
  options.val_vec = crow::brain::serialize_vector(val_vec);
  const json result = db.ingest(options);
  CT_EQ(result.at("status"), "ingested");
  return result.at("entry_uid").get<std::string>();
}

// The decoded value-vector cache reports its own counter pair; snapshot them
// the same way as the FTS/edge counters above.
struct ValCounters {
  std::uint64_t hits = 0;
  std::uint64_t misses = 0;
};

ValCounters snapshot_val_stats() {
  const crow::brain::ValueDecodeStats& live = crow::brain::value_decode_stats();
  ValCounters copy;
  copy.hits = live.hits.load();
  copy.misses = live.misses.load();
  return copy;
}

// The co-recall fixture's 1.0 temporal edge: it makes both rows fire on the
// first recall, which is the precondition for the co-fire writer.
void seed_edge(Database& db, const std::string& src, const std::string& dst) {
  (void)db.execute(
      "INSERT INTO synapses (src_uid, dst_uid, edge_type, weight,"
      " eligibility, last_fired_at) VALUES (?, ?, ?, ?, 0.0, ?)"
      " ON CONFLICT(src_uid, dst_uid, edge_type) DO UPDATE SET"
      " weight = excluded.weight, last_fired_at = excluded.last_fired_at",
      {crow::db::SqlValue(src), crow::db::SqlValue(dst),
       crow::db::SqlValue(std::string(crow::brain::kEdgeTemporal)),
       crow::db::SqlValue(1.0),
       crow::db::SqlValue(crow::platform::now_seconds())});
}

RecallOptions recall_options(bool track_stats) {
  RecallOptions options;
  options.query = std::string(kQuery);
  options.reg = "all";
  options.domain = "all";
  options.top_k = 3;
  options.format = "hint";
  options.track_stats = track_stats;
  return options;
}

std::string dump(const json& value) { return value.dump(); }

bool contains_uid(const json& hints, const std::string& uid) {
  for (const auto& hint : hints) {
    if (hint.at("entry_uid").get<std::string>() == uid) {
      return true;
    }
  }
  return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// Parity: cache on, cache off, identical bytes.
// ---------------------------------------------------------------------------

CT_TEST("read_cache.repeat_recall_is_byte_identical",
        "read_cache", "1",
        "two identical stats-off recalls return the same JSON (cached path == "
        "uncached path)", {
          Database db = open_home("t1_parity");
          (void)ingest_row(db, "alpha row", kBody);
          (void)ingest_row(db, "beta row", kBody);
          const json first = db.recall(recall_options(false));
          CT_GE(first.size(), std::size_t(1));
          const json second = db.recall(recall_options(false));
          CT_EQ(dump(first), dump(second));

          // A third recall with a different top_k must not be served from a
          // stale candidate window: the cache is the FTS scan, not the ranking.
          RecallOptions wider = recall_options(false);
          wider.top_k = 1;
          const json narrow = db.recall(wider);
          CT_EQ(narrow.size(), std::size_t(1));
          CT_EQ(dump(narrow[0]), dump(first[0]));
        })

// ---------------------------------------------------------------------------
// Same-connection invalidation (rows_generation).
// ---------------------------------------------------------------------------

CT_TEST("read_cache.same_connection_ingest_is_visible",
        "read_cache", "1",
        "an ingest on the same connection is seen by the next recall, and the "
        "cached text channel is rebuilt rather than reused", {
          Database db = open_home("t2_same_conn");
          (void)ingest_row(db, "alpha row", kBody);
          const json before = db.recall(recall_options(false));
          CT_EQ(before.size(), std::size_t(1));

          // Warm the cache for this query, then ingest a second matching row.
          (void)db.recall(recall_options(false));
          const Counters warm = snapshot_stats();
          const std::string fresh = ingest_row(db, "gamma row", kBody);
          const json after = db.recall(recall_options(false));
          CT_EQ(after.size(), std::size_t(2));
          CT_TRUE(contains_uid(after, fresh));

          // The new row can only be ranked if the FTS scan was rebuilt: the
          // miss counter must have advanced past the warm snapshot.
          const Counters cold = snapshot_stats();
          CT_GT(cold.fts_misses, warm.fts_misses);
        })

// ---------------------------------------------------------------------------
// Cross-process invalidation (PRAGMA data_version).
// ---------------------------------------------------------------------------

CT_TEST("read_cache.cross_connection_ingest_is_visible",
        "read_cache", "1",
        "a write committed by a second connection on the same file is seen by "
        "the next recall of the first connection", {
          const std::string home =
              ct::path_to_utf8(crow::platform::crow_home());
          // The test home is isolated by main(); open two connections to it.
          Database reader = open_home("t3_cross_conn");
          (void)ingest_row(reader, "alpha row", kBody);
          const json before = reader.recall(recall_options(false));
          CT_EQ(before.size(), std::size_t(1));
          (void)reader.recall(recall_options(false));  // warm the cache
          const Counters warm = snapshot_stats();

          // Second connection = what a CLI ingest / hook process is.
          {
            crow::db::OpenOptions second;
            second.home = crow::platform::crow_home() / "t3_cross_conn";
            Database writer(second);
            (void)ingest_row(writer, "delta row", kBody);
          }

          const json after = reader.recall(recall_options(false));
          CT_EQ(after.size(), std::size_t(2));
          const Counters cold = snapshot_stats();
          CT_GT(cold.fts_misses, warm.fts_misses);
          (void)home;
        })

// ---------------------------------------------------------------------------
// Stats-only writes must not defeat the text cache.
// ---------------------------------------------------------------------------

CT_TEST("read_cache.stats_transaction_keeps_text_cache_hot",
        "read_cache", "1",
        "a stats-on recall bumps only recall counters, so repeated stats-on "
        "recalls keep hitting the FTS cache instead of missing forever", {
          Database db = open_home("t4_stats_hot");
          (void)ingest_row(db, "alpha row", kBody);
          (void)ingest_row(db, "beta row", kBody);

          // First stats-on recall populates the cache (one miss at most).
          const json first = db.recall(recall_options(true));
          CT_GE(first.size(), std::size_t(1));
          const Counters after_first = snapshot_stats();

          const json second = db.recall(recall_options(true));
          const Counters after_second = snapshot_stats();
          CT_EQ(dump(first), dump(second));
          // Every additional stats-on recall hits: no miss was added.
          CT_EQ(after_second.fts_misses, after_first.fts_misses);
          CT_GT(after_second.fts_hits, after_first.fts_hits);

          const json third = db.recall(recall_options(true));
          const Counters after_third = snapshot_stats();
          CT_EQ(after_third.fts_misses, after_first.fts_misses);
          CT_GT(after_third.fts_hits, after_second.fts_hits);
        })

// ---------------------------------------------------------------------------
// Synapse graph: parity, same-connection invalidation, and the co-fire rule.
// ---------------------------------------------------------------------------

CT_TEST("read_cache.spread_parity_and_edge_invalidation",
        "read_cache", "1",
        "spread_activation is identical from the cache and invalidates on a "
        "synapse write, flipping an unreachable pair into an active diffusion",
        {
          Database db = open_home("t5_spread");
          const std::string a = ingest_row(db, "alpha row", kBody);
          const std::string b = ingest_row(db, "beta row", kBody);
          // Ingest wires temporal edges between consecutive rows; drop them so
          // the pair starts unreachable and the first diffusion is inert.
          (void)db.execute("DELETE FROM synapses", {});
          db.note_synapses_written();

          const std::vector<std::string> uids = {a, b};
          const std::vector<double> seeds = {0.8, 0.0};

          const crow::brain::SpreadResult cold =
              crow::brain::spread_activation(db, uids, seeds);
          CT_TRUE(!cold.active);
          const Counters after_cold = snapshot_stats();

          // Second call is a hit and must return exactly the same potentials.
          const crow::brain::SpreadResult cached =
              crow::brain::spread_activation(db, uids, seeds);
          const Counters after_hit = snapshot_stats();
          CT_GT(after_hit.edge_hits, after_cold.edge_hits);
          CT_EQ(cached.spread.size(), cold.spread.size());
          for (std::size_t i = 0; i < cold.spread.size(); ++i) {
            CT_EQ(cached.spread[i], cold.spread[i]);
          }
          CT_EQ(cached.active, cold.active);

          // A post-tool STDP write adds an edge: the next diffusion must not be
          // served from the pre-write graph.
          const double now = crow::platform::now_seconds();
          CT_TRUE(crow::brain::wire_posttool_error_fix(db, a, now - 1.0, b, now));
          const crow::brain::SpreadResult after_write =
              crow::brain::spread_activation(db, uids, seeds);
          const Counters after_invalidate = snapshot_stats();
          CT_GT(after_invalidate.edge_misses, after_hit.edge_misses);
          CT_TRUE(after_write.active);
          CT_GT(after_write.spread[1], 0.0);
        })

CT_TEST("read_cache.cofire_write_invalidates_diffusion",
        "read_cache", "1",
        "the co-fire write inside a stats-on recall changes the graph, so the "
        "next diffusion re-reads it instead of reusing stale weights", {
          // Same fixture as the co-recall suite: row A stores the query vector
          // and row B its negation, so the register's centered directions are
          // +q / -q and both rows fire (act_A = 0.60, act_B = 0.25) once their
          // temporal edge exists. Two fired rows are what makes track_hits call
          // the co-fire writer at all.
          Database db = open_home("t6_cofire");
          const std::vector<float> q = crow::brain::deserialize_vector(
              crow::brain::encode_text_blob(kQuery));
          CT_EQ(q.size(), crow::brain::kEmbeddingDim);
          std::vector<float> neg(q.size());
          for (std::size_t i = 0; i < q.size(); ++i) neg[i] = -q[i];

          const std::string a = ingest_with_vector(db, "alpha row", kBody, q);
          const std::string b = ingest_with_vector(db, "beta row", kBody, neg);
          seed_edge(db, a, b);
          db.note_synapses_written();

          const std::uint64_t gen_before = db.synapse_generation();
          (void)db.recall(recall_options(true));
          // The stats transaction is not allowed to touch rows_generation (the
          // text channel must keep hitting) but must touch the graph.
          const Counters after_first = snapshot_stats();
          const std::uint64_t gen_after = db.synapse_generation();
          CT_GT(gen_after, gen_before);

          (void)db.recall(recall_options(true));
          const Counters after_second = snapshot_stats();
          CT_GT(after_second.edge_misses, after_first.edge_misses);

          // With stats off nothing writes the graph, so the second read hits.
          (void)db.recall(recall_options(false));
          const Counters off_first = snapshot_stats();
          (void)db.recall(recall_options(false));
          const Counters off_second = snapshot_stats();
          CT_GT(off_second.edge_hits, off_first.edge_hits);
          CT_EQ(off_second.edge_misses, off_first.edge_misses);
        })

// ---------------------------------------------------------------------------
// R4-C1: the open/read path must never wait on a held write lock.
// ---------------------------------------------------------------------------

CT_TEST("read_cache.held_writer_recall_still_serves",
        "read_cache", "1",
        "R4-C1: a second connection holding BEGIN IMMEDIATE must not block a "
        "recall open/read: a complete schema is inventoried without any "
        "transaction and recall --no-stats stays read-only", {
          {
            Database setup = open_home("t7_held_writer");
            (void)ingest_row(setup, "alpha row", kBody);
          }
          // A stuck writer process is a raw connection holding the write lock
          // with no busy waiting; the recall path must not touch it.
          sqlite3* writer = nullptr;
          const std::string utf8 = ct::path_to_utf8(
              crow::platform::crow_home() / "t7_held_writer" / "crow.db");
          CT_EQ(sqlite3_open_v2(utf8.c_str(), &writer,
                                SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX,
                                nullptr),
                SQLITE_OK);
          CT_EQ(sqlite3_busy_timeout(writer, 0), SQLITE_OK);
          CT_EQ(sqlite3_exec(writer, "BEGIN IMMEDIATE", nullptr, nullptr,
                             nullptr),
                SQLITE_OK);
          {
            Database db = open_home("t7_held_writer");
            const json result = db.recall(recall_options(false));
            CT_GE(result.size(), std::size_t(1));
          }
          CT_EQ(sqlite3_exec(writer, "ROLLBACK", nullptr, nullptr, nullptr),
                SQLITE_OK);
          sqlite3_close_v2(writer);
        })

// ---------------------------------------------------------------------------
// R4-F1: backup recover invalidates both read caches.
// ---------------------------------------------------------------------------

CT_TEST("read_cache.recover_invalidates_warm_cache",
        "read_cache", "1",
        "R4-F1: backup recover replaces every page without changing "
        "data_version, so both generations are bumped and the next recall "
        "reflects the restored bank instead of the cached FTS scan", {
          set_env("CROW_ADMIN_TOKEN", "read-cache-recover-token");
          Database db = open_home("t8_recover");
          (void)ingest_row(db, "alpha row", kBody);
          const json created =
              db.admin("backup", {{"action", "create"}, {"tag", "rc"}});
          CT_EQ(created.at("status"), "created");
          const std::string backup_path =
              created.at("files").at(0).get<std::string>();
          (void)ingest_row(db, "beta row", kBody);
          const json before = db.recall(recall_options(false));
          CT_EQ(before.size(), std::size_t(2));
          (void)db.recall(recall_options(false));  // warm the FTS cache
          const Counters warm = snapshot_stats();
          const std::uint64_t rows_gen_before = db.rows_generation();
          const std::uint64_t syn_gen_before = db.synapse_generation();

          const json recovered =
              db.admin("backup", {{"action", "recover"},
                                  {"src", backup_path},
                                  {"token", "read-cache-recover-token"}});
          CT_EQ(recovered.at("status"), "recovered");
          CT_GT(db.rows_generation(), rows_gen_before);
          CT_GT(db.synapse_generation(), syn_gen_before);

          const json after = db.recall(recall_options(false));
          CT_EQ(after.size(), std::size_t(1));  // the beta row is gone again
          const Counters cold = snapshot_stats();
          CT_GT(cold.fts_misses, warm.fts_misses);
        })

// ---------------------------------------------------------------------------
// R5-F1: cache invalidation is unconditional once the page restore happened,
// even when heal_restored_schema throws and the recover reports an error.
// ---------------------------------------------------------------------------

CT_TEST("read_cache.recover_heal_failure_still_invalidates",
        "read_cache", "1",
        "R5-F1: restore succeeds but heal throws (recover errors), and the "
        "next recall must still serve the restored bank, not the pre-restore "
        "cache, because both generations were bumped before the heal", {
          set_env("CROW_ADMIN_TOKEN", "read-cache-recover-token");
          Database db = open_home("t9_recover_heal_fail");
          (void)ingest_row(db, "alpha row", kBody);
          const json created =
              db.admin("backup", {{"action", "create"}, {"tag", "rc"}});
          CT_EQ(created.at("status"), "created");
          const std::string backup_path =
              created.at("files").at(0).get<std::string>();
          const std::string beta = ingest_row(db, "beta row", kBody);
          const json before = db.recall(recall_options(false));
          CT_EQ(before.size(), std::size_t(2));
          (void)db.recall(recall_options(false));  // warm the FTS cache
          const Counters warm = snapshot_stats();
          const std::uint64_t rows_gen_before = db.rows_generation();
          const std::uint64_t syn_gen_before = db.synapse_generation();

          // A source that passes the recover-source validation but makes
          // heal_restored_schema throw: a current-schema snapshot whose
          // idx_memories_register_status index is replaced by a plain table
          // of the same name. Index and table names share the SQLite schema
          // namespace, so the heal's CREATE INDEX IF NOT EXISTS raises a
          // name-collision error.
          const std::string bad_path = backup_path + ".heal_fail";
          std::error_code copy_code;
          ct::fs::copy_file(crow::platform::path_from_utf8(backup_path),
                            crow::platform::path_from_utf8(bad_path),
                            ct::fs::copy_options::overwrite_existing,
                            copy_code);
          CT_TRUE(!copy_code);
          {
            sqlite3* raw = nullptr;
            CT_EQ(sqlite3_open(bad_path.c_str(), &raw), SQLITE_OK);
            CT_EQ(sqlite3_exec(raw,
                               "DROP INDEX idx_memories_register_status;"
                               " CREATE TABLE idx_memories_register_status"
                               " (junk INTEGER)",
                               nullptr, nullptr, nullptr),
                  SQLITE_OK);
            sqlite3_close_v2(raw);
          }

          bool threw = false;
          try {
            (void)db.admin("backup",
                           {{"action", "recover"},
                            {"src", bad_path},
                            {"token", "read-cache-recover-token"}});
          } catch (const crow::db::DbError& error) {
            threw = true;
            CT_TRUE(std::string(error.what()).find("idx_memories_register_status") !=
                    std::string::npos);
          }
          CT_TRUE(threw);  // the heal name collision surfaced as the error

          // The bumps ran immediately after the restore, before the heal, so
          // they are already in effect even though recover reported an error.
          CT_GT(db.rows_generation(), rows_gen_before);
          CT_GT(db.synapse_generation(), syn_gen_before);

          // The restored bank holds only the alpha row. The next recall must
          // not be served from the pre-restore (alpha+beta) cache: it misses
          // and returns exactly the restored content.
          const json after = db.recall(recall_options(false));
          CT_EQ(after.size(), std::size_t(1));
          CT_TRUE(!contains_uid(after, beta));
          const Counters cold = snapshot_stats();
          CT_GT(cold.fts_misses, warm.fts_misses);
        })

// ---------------------------------------------------------------------------
// Decoded value-vector cache (T8-cache): parity, hit, invalidation.
// ---------------------------------------------------------------------------

CT_TEST("read_cache.value_decode_parity_and_hit",
        "read_cache", "1",
        "the decoded val_vec evidence is cached per (db path, read state, blob):"
        " the first recall decodes (miss), identical recalls hit, and a "
        "zero-text-overlap query is served from the same entries",
        {
          Database db = open_home("v1_value_decode");
          const std::vector<float> kv = crow::brain::deserialize_vector(
              crow::brain::encode_text_blob("anchor one"));
          const std::vector<float> vv = crow::brain::deserialize_vector(
              crow::brain::encode_text_blob("value one"));
          (void)ingest_with_vectors(db, "alpha row", kBody, kv, vv);
          (void)ingest_with_vectors(db, "beta row", kBody, kv, vv);

          const ValCounters zero = snapshot_val_stats();
          const json first = db.recall(recall_options(false));
          CT_GE(first.size(), std::size_t(1));
          const ValCounters after_first = snapshot_val_stats();
          CT_EQ(after_first.misses, zero.misses + 1);

          // An identical recall is served entirely from the cache: one hit,
          // no new miss, byte-identical output (cached path == decoded path).
          const json second = db.recall(recall_options(false));
          CT_EQ(dump(first), dump(second));
          const ValCounters after_second = snapshot_val_stats();
          CT_EQ(after_second.hits, after_first.hits + 1);
          CT_EQ(after_second.misses, after_first.misses);

          // The decoded evidence is a pure function of the stored blobs, not
          // of the query: a zero-text-overlap query hits the same entries.
          RecallOptions disjoint = recall_options(false);
          disjoint.query = "omega psi chi";
          const json third = db.recall(disjoint);
          const ValCounters after_third = snapshot_val_stats();
          CT_EQ(after_third.hits, after_second.hits + 1);
          CT_EQ(after_third.misses, after_second.misses);
          (void)third;
        })

CT_TEST("read_cache.value_decode_stats_and_synapse_writes_keep_cache_hot",
        "read_cache", "1",
        "a stats-on recall (recall counters + co-fire synapse write) bumps "
        "neither data_version nor rows_generation, so the decoded value cache "
        "keeps hitting",
        {
          Database db = open_home("v2_value_stats_hot");
          const std::vector<float> q = crow::brain::deserialize_vector(
              crow::brain::encode_text_blob(kQuery));
          std::vector<float> neg(q.size());
          for (std::size_t i = 0; i < q.size(); ++i) neg[i] = -q[i];
          const std::vector<float> vv = crow::brain::deserialize_vector(
              crow::brain::encode_text_blob("value side"));

          // Same cofire fixture shape: both rows fire on the query, so the
          // stats transaction performs the co-fire synapse write.
          const std::string a = ingest_with_vectors(db, "alpha row", kBody, q, vv);
          const std::string b =
              ingest_with_vectors(db, "beta row", kBody, neg, vv);
          seed_edge(db, a, b);
          db.note_synapses_written();

          (void)db.recall(recall_options(true));  // cold: decodes, miss
          const ValCounters after_first = snapshot_val_stats();
          (void)db.recall(recall_options(true));
          const ValCounters after_second = snapshot_val_stats();
          CT_EQ(after_second.hits, after_first.hits + 1);
          CT_EQ(after_second.misses, after_first.misses);
          (void)db.recall(recall_options(true));
          const ValCounters after_third = snapshot_val_stats();
          CT_EQ(after_third.hits, after_second.hits + 1);
          CT_EQ(after_third.misses, after_first.misses);
        })

CT_TEST("read_cache.value_decode_same_connection_merge_invalidates",
        "read_cache", "1",
        "a merge on this connection rewrites the row's val_vec and bumps "
        "rows_generation, so the next recall re-decodes instead of serving the "
        "stale vector",
        {
          Database db = open_home("v3_value_merge");
          const std::vector<float> kv = crow::brain::deserialize_vector(
              crow::brain::encode_text_blob("anchor one"));
          const std::vector<float> vv = crow::brain::deserialize_vector(
              crow::brain::encode_text_blob("value one"));
          (void)ingest_with_vectors(db, "alpha row", kBody, kv, vv);

          (void)db.recall(recall_options(false));  // warm
          const ValCounters warm = snapshot_val_stats();

          // Merge on the same (register, key_text) with a NEW value vector:
          // the stored blob changes, so the cached decode is unusable.
          const std::vector<float> kv2 = crow::brain::deserialize_vector(
              crow::brain::encode_text_blob("anchor two"));
          const std::vector<float> vv2 = crow::brain::deserialize_vector(
              crow::brain::encode_text_blob("value two"));
          IngestOptions merge;
          merge.key = "alpha row";
          merge.value = std::string(kBody) + " merged";
          merge.reg = "context";
          merge.polarity = 1.0;
          merge.key_vec = crow::brain::serialize_vector(kv2);
          merge.val_vec = crow::brain::serialize_vector(vv2);
          const json merged = db.ingest(merge);
          CT_EQ(merged.at("status"), "merged");

          const json after = db.recall(recall_options(false));
          const ValCounters cold = snapshot_val_stats();
          CT_GT(cold.misses, warm.misses);
          CT_GE(after.size(), std::size_t(1));

          // The re-decoded vector is cached under the new generation: the next
          // identical recall hits again.
          (void)db.recall(recall_options(false));
          const ValCounters rewarm = snapshot_val_stats();
          CT_EQ(rewarm.hits, cold.hits + 1);
          CT_EQ(rewarm.misses, cold.misses);
        })

CT_TEST("read_cache.value_decode_cross_connection_ingest_invalidates",
        "read_cache", "1",
        "a commit by a second connection on the same file bumps data_version, "
        "so the next recall of the first connection re-decodes the bank",
        {
          Database reader = open_home("v4_value_cross");
          const std::vector<float> kv = crow::brain::deserialize_vector(
              crow::brain::encode_text_blob("anchor one"));
          const std::vector<float> vv = crow::brain::deserialize_vector(
              crow::brain::encode_text_blob("value one"));
          (void)ingest_with_vectors(reader, "alpha row", kBody, kv, vv);

          (void)reader.recall(recall_options(false));  // warm
          const ValCounters warm = snapshot_val_stats();

          // Second connection = what a CLI ingest / hook process is.
          {
            crow::db::OpenOptions second;
            second.home = crow::platform::crow_home() / "v4_value_cross";
            Database writer(second);
            (void)ingest_with_vectors(writer, "beta row", kBody, kv, vv);
          }

          (void)reader.recall(recall_options(false));
          const ValCounters cold = snapshot_val_stats();
          CT_GT(cold.misses, warm.misses);

          // Re-warmed under the new read state: the next identical recall hits.
          (void)reader.recall(recall_options(false));
          const ValCounters rewarm = snapshot_val_stats();
          CT_EQ(rewarm.hits, cold.hits + 1);
          CT_EQ(rewarm.misses, cold.misses);
        })

int main() {
  const ct::fs::path temp = ct::fs::temp_directory_path();  if (!ct::is_within(temp, temp)) {
    std::cout << "read-cache tests: no usable temp root\n";
    return 1;
  }
  const ct::TempDir root("read-cache");
  if (!ct::is_within(root.path(), temp) || root.path() == temp) return 1;
  set_env("CROW_HOME", ct::path_to_utf8(root.child("home")));
  set_env("CROW_DEPLOY_HOME", ct::path_to_utf8(root.child("deploy")));
  set_env("CROW_TEST_NOW", "1893456000");
  int passed = 0, failed = 0;
  for (const auto& test : ct::registry()) {
    try {
      set_env("CROW_BRAIN", "1");
      ct::Context ctx;
      test.fn(ctx);
      std::cout << "PASS " << test.id << '\n';
      ++passed;
    } catch (const std::exception& e) {
      std::cout << "FAIL " << test.id << ": " << e.what() << '\n';
      ++failed;
    }
  }
  std::cout << "Read cache: " << passed << " passed, " << failed
            << " failed\n";
  return failed == 0 && passed != 0 ? 0 : 1;
}
