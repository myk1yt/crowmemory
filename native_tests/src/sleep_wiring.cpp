// sleep_wiring.cpp - wiring contract tests for the CLS sleep consolidation.
//
// The clustering/promotion body is pinned by the crow_sleep core unit's own
// 329-check verifier; this tier pins only what the wiring unit owns:
//   * the session-start trigger fires exactly when due (>=32 episodes AND a
//     stamp at least 24 h old), resets the shared counter and stamps
//     last_sleep_at in the same pass, and stays fail-open (hook exit 0);
//   * a not-due session-start writes nothing, for either gate condition;
//   * `crow admin --action evolve` keeps the legacy candidates+thresholds
//     payload and adds only the additive "sleep" object;
//   * consecutive evolves are byte-identical (idempotence through the CLI);
//   * the automatic session-start entry enforces its pre-write compute
//     deadline (CROW_SLEEP_COMPUTE_DEADLINE_MS) and skips the whole write
//     transaction when the read/cluster/plan phase overran it, leaving the
//     due bookkeeping untouched so a later run retries; a malformed knob
//     falls open to the frozen 5 ms default; the manual evolve entry never
//     consults the knob (R3-C1);
//   * recentering writes the exact mean over ALL active vectors of a
//     register, exercised with a 250-row register (R3-C7);
//   * sleep sweeps synapse edges whose endpoint row was deleted, keeps every
//     edge between living rows, and is a no-op on the second pass (R3-C10);
//   * no path ever writes <home>/system_prompt.md;
//   * CROW_BRAIN=0 makes every entry point a no-op.
//
// brain_meta, synapses, register_state and the prompt file are read straight
// from the isolated home/crow.db, the same direct-SQLite technique
// titans_cli.cpp uses.

#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <sqlite3.h>

#include "harness.hpp"

namespace {

using Db = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Stmt = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

Db open_db(ct::Context& ctx) {
  sqlite3* raw = nullptr;
  const int rc = sqlite3_open_v2(ct::p2s(ctx.home_file("crow.db")).c_str(),
                                &raw, SQLITE_OPEN_READWRITE, nullptr);
  Db db(raw, sqlite3_close);
  CT_EQ(rc, SQLITE_OK);
  return db;
}

// brain_meta value, or nullopt when the key was never written. The due
// bookkeeping is exactly the observable difference between "ran" and "not".
std::optional<std::string> meta_value(ct::Context& ctx, const char* key) {
  Db db = open_db(ctx);
  sqlite3_stmt* raw = nullptr;
  const int rc =
      sqlite3_prepare_v2(db.get(),
                         "SELECT value FROM brain_meta WHERE key = ?", -1,
                         &raw, nullptr);
  Stmt stmt(raw, sqlite3_finalize);
  CT_EQ(rc, SQLITE_OK);
  CT_EQ(sqlite3_bind_text(stmt.get(), 1, key, -1, SQLITE_STATIC), SQLITE_OK);
  if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
    const auto* text =
        reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 0));
    if (text != nullptr) {
      return std::string(text);
    }
  }
  return std::nullopt;
}

double meta_seconds(ct::Context& ctx, const char* key) {
  const std::optional<std::string> value = meta_value(ctx, key);
  CT_TRUE(value.has_value());
  return std::stod(*value);
}

// ---- direct brain-table readers (same isolated-DB technique as above) ----

std::uint32_t read_u32_le(const unsigned char* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

float read_f32_le(const unsigned char* p) {
  const std::uint32_t bits = read_u32_le(p);
  float out = 0.0f;
  std::memcpy(&out, &bits, sizeof(out));
  return out;
}

// Parses the self-describing CVEC blob the writer stores in memories.key_vec
// ("CVEC" | u32 version | u32 dim | u32 fmt | f32 scale | u32 crc |
// f32[dim]). An empty vector means "no usable vector", exactly like the
// reader under test.
std::vector<float> parse_cvec(const unsigned char* bytes, int nbytes) {
  std::vector<float> out;
  if (bytes == nullptr || nbytes < 24 || std::memcmp(bytes, "CVEC", 4) != 0) {
    return out;
  }
  const std::uint32_t dim = read_u32_le(bytes + 8);
  if (nbytes < 24 + static_cast<int>(dim) * 4) {
    return out;
  }
  out.reserve(dim);
  for (std::uint32_t d = 0; d < dim; ++d) {
    out.push_back(read_f32_le(bytes + 24 + d * 4));
  }
  return out;
}

// Every usable active key vector of one register, in entry_uid order.
std::vector<std::vector<float>> active_key_vectors(ct::Context& ctx,
                                                   const char* reg) {
  Db db = open_db(ctx);
  sqlite3_stmt* raw = nullptr;
  const int rc = sqlite3_prepare_v2(
      db.get(), "SELECT key_vec FROM memories"
                " WHERE status = 'active' AND register = ?"
                " AND key_vec IS NOT NULL ORDER BY entry_uid ASC",
      -1, &raw, nullptr);
  Stmt stmt(raw, sqlite3_finalize);
  CT_EQ(rc, SQLITE_OK);
  CT_EQ(sqlite3_bind_text(stmt.get(), 1, reg, -1, SQLITE_STATIC), SQLITE_OK);
  std::vector<std::vector<float>> out;
  while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(
        sqlite3_column_blob(stmt.get(), 0));
    const int nbytes = sqlite3_column_bytes(stmt.get(), 0);
    std::vector<float> vec = parse_cvec(bytes, nbytes);
    if (!vec.empty()) {
      out.push_back(std::move(vec));
    }
  }
  return out;
}

struct CentroidRow {
  bool present = false;
  long long samples = 0;
  std::vector<float> mu_k;
};

// The register_state row sleep writes: sample_count plus the CCTR centroid
// blob ("CCTR" | u32 version | u32 dim | u32 count | f32[dim] mu).
CentroidRow centroid_row(ct::Context& ctx, const char* reg) {
  Db db = open_db(ctx);
  sqlite3_stmt* raw = nullptr;
  const int rc = sqlite3_prepare_v2(
      db.get(), "SELECT sample_count, centroid_k FROM register_state"
                " WHERE register = ?",
      -1, &raw, nullptr);
  Stmt stmt(raw, sqlite3_finalize);
  CT_EQ(rc, SQLITE_OK);
  CT_EQ(sqlite3_bind_text(stmt.get(), 1, reg, -1, SQLITE_STATIC), SQLITE_OK);
  CentroidRow out;
  if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
    out.present = true;
    out.samples = sqlite3_column_int64(stmt.get(), 0);
    const auto* bytes = reinterpret_cast<const unsigned char*>(
        sqlite3_column_blob(stmt.get(), 1));
    const int nbytes = sqlite3_column_bytes(stmt.get(), 1);
    if (bytes != nullptr && nbytes >= 16 &&
        std::memcmp(bytes, "CCTR", 4) == 0) {
      const std::uint32_t dim = read_u32_le(bytes + 8);
      if (nbytes >= 16 + static_cast<int>(dim) * 4) {
        out.mu_k.reserve(dim);
        for (std::uint32_t d = 0; d < dim; ++d) {
          out.mu_k.push_back(read_f32_le(bytes + 16 + d * 4));
        }
      }
    }
  }
  return out;
}

struct SynapseEdge {
  std::string src;
  std::string dst;
};

std::vector<SynapseEdge> synapse_rows(ct::Context& ctx) {
  Db db = open_db(ctx);
  sqlite3_stmt* raw = nullptr;
  const int rc = sqlite3_prepare_v2(
      db.get(), "SELECT src_uid, dst_uid FROM synapses"
                " ORDER BY src_uid, dst_uid",
      -1, &raw, nullptr);
  Stmt stmt(raw, sqlite3_finalize);
  CT_EQ(rc, SQLITE_OK);
  std::vector<SynapseEdge> out;
  while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
    SynapseEdge edge;
    const auto* src =
        reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 0));
    const auto* dst =
        reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 1));
    CT_TRUE(src != nullptr && dst != nullptr);
    edge.src = src;
    edge.dst = dst;
    out.push_back(std::move(edge));
  }
  return out;
}

// Bit-exact replica of the production mean (float32 sequential accumulation
// in entry_uid order, then a double scale), so the recenter check compares
// exactly instead of through a tolerance.
std::vector<float> sequential_mean(const std::vector<std::vector<float>>& rows) {
  CT_FALSE(rows.empty());
  const std::size_t dim = rows[0].size();
  std::vector<float> mean(dim, 0.0f);
  for (const std::vector<float>& row : rows) {
    CT_EQ(row.size(), dim);
    for (std::size_t d = 0; d < dim; ++d) {
      mean[d] += row[d];
    }
  }
  const double scale = 1.0 / static_cast<double>(rows.size());
  for (std::size_t d = 0; d < dim; ++d) {
    mean[d] = static_cast<float>(static_cast<double>(mean[d]) * scale);
  }
  return mean;
}

void seed_episodes(ct::Context& ctx, long long base, int count,
                   const std::string& key_prefix) {
  for (int i = 0; i < count; ++i) {
    ctx.set_now(base + i);
    const auto out = ctx.ingest("context", key_prefix + " " + std::to_string(i),
                                "episode body " + std::to_string(i));
    CT_EQ(out.at("status").as_string(), std::string("ingested"));
  }
}

CT_TEST("sleep_wiring.session_start_due_runs_consolidation_once", "sleep_wiring",
        "3",
        "32 episodes plus a 24 h old stamp make session-start consolidate"
        " exactly once and record the shared bookkeeping", {
  const long long base = 1763000000LL;
  ctx.set_now(base);
  const auto anchor = ctx.ingest("arch", "core arch",
                                 "sqlite wal replaces the daemon");
  CT_EQ(anchor.at("status").as_string(), std::string("ingested"));
  seed_episodes(ctx, base, 32, "episode");
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("33"));

  const long long due = base + 25 * 3600;
  ctx.set_now(due);
  ctx.expect_ok(ctx.hook("session-start", "text", "{}"));

  // The body reset the shared counter and stamped last_sleep_at in the same
  // transaction as the consolidation work.
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("0"));
  CT_NEAR(meta_seconds(ctx, "last_sleep_at"), static_cast<double>(due), 1.0);

  // Promotions are DB rows only: the prompt file never appears.
  CT_FALSE(ct::file_exists(ctx.home_file("system_prompt.md")));

  // A second session-start at the same clock is not due (the counter is 0),
  // so the stamp must be byte-identical, not refreshed.
  const std::optional<std::string> stamp = meta_value(ctx, "last_sleep_at");
  ctx.expect_ok(ctx.hook("session-start", "text", "{}"));
  CT_EQ(meta_value(ctx, "last_sleep_at"), stamp);
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("0"));
})

CT_TEST("sleep_wiring.session_start_not_due_writes_nothing", "sleep_wiring",
        "3",
        "below 32 episodes, or inside the 24 h interval, session-start leaves"
        " the due bookkeeping untouched", {
  const long long base = 1763000000LL;
  // Gate 1: episode count below the threshold, stamp missing entirely.
  seed_episodes(ctx, base, 5, "sparse episode");
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("5"));
  ctx.set_now(base + 25 * 3600);
  ctx.expect_ok(ctx.hook("session-start", "text", "{}"));
  CT_FALSE(meta_value(ctx, "last_sleep_at").has_value());
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("5"));

  // A manual evolve stamps last_sleep_at and resets the counter through the
  // same shared bookkeeping.
  const long long evolved = base + 26 * 3600;
  ctx.set_now(evolved);
  ctx.admin("evolve");
  CT_NEAR(meta_seconds(ctx, "last_sleep_at"),
          static_cast<double>(evolved), 1.0);
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("0"));

  // Gate 2: 32 new episodes, but the previous consolidation is one hour old.
  seed_episodes(ctx, evolved + 1800, 32, "burst episode");
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("32"));
  ctx.set_now(evolved + 3600);
  ctx.expect_ok(ctx.hook("session-start", "text", "{}"));
  CT_NEAR(meta_seconds(ctx, "last_sleep_at"),
          static_cast<double>(evolved), 1.0);
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("32"));
  CT_FALSE(ct::file_exists(ctx.home_file("system_prompt.md")));
})

CT_TEST("sleep_wiring.manual_evolve_keeps_legacy_shape_plus_sleep",
        "sleep_wiring", "3",
        "admin evolve returns the legacy candidates and frozen thresholds with"
        " only an additive sleep object, exercised with a populated candidate", {
  const long long base = 1763000000LL;
  ctx.set_now(base);
  const auto out = ctx.ingest(
      "style", "verify link dependencies before blaming the compiler",
      "check that every library on the link line is found before treating"
      " the failure as a code change");
  CT_EQ(out.at("status").as_string(), std::string("ingested"));

  // Three distinct recalls make the row an evolve candidate (hits >= 3, high
  // text similarity in a single-row bank), so the candidates array is
  // exercised populated rather than merely present.
  for (const char* query :
       {"verify link dependencies before blaming compiler",
        "blaming the compiler check link dependencies",
        "link dependencies verify before blaming compiler"}) {
    const auto hits = ctx.crow_json({"recall", "--query", query, "--top-k", "5"});
    CT_EQ(hits.size(), std::size_t(1));
    CT_EQ(hits[0].at("key").as_string(),
          std::string("verify link dependencies before blaming the compiler"));
  }

  const ct::json::Value evolve = ctx.admin("evolve");
  // Top level is exactly the legacy payload plus the one additive key.
  CT_EQ(evolve.size(), std::size_t(4));
  CT_TRUE(evolve.has("candidates"));
  CT_TRUE(evolve.has("threshold_hits"));
  CT_TRUE(evolve.has("threshold_avg_sim"));
  CT_TRUE(evolve.has("sleep"));
  CT_TRUE(evolve.at("candidates").is_array());
  CT_EQ(evolve.at("threshold_hits").as_int(), 3LL);
  CT_NEAR(evolve.at("threshold_avg_sim").as_number(), 0.55, 1e-12);

  CT_GE(evolve.at("candidates").size(), std::size_t(1));
  const ct::json::Value& item = evolve.at("candidates")[0];
  for (const char* field :
       {"entry_uid", "register", "key", "hits", "avg_sim", "rule_line"}) {
    CT_TRUE(item.has(field));
  }
  CT_EQ(item.at("entry_uid").as_string(), out.at("entry_uid").as_string());
  CT_EQ(item.at("register").as_string(), std::string("style"));
  CT_EQ(item.at("key").as_string(),
        std::string("verify link dependencies before blaming the compiler"));
  CT_EQ(item.at("hits").as_int(), 3LL);
  CT_GE(item.at("avg_sim").as_number(), 0.55);
  CT_STARTS_WITH(item.at("rule_line").as_string(), "- (style) ");

  // The additive sleep object reports the run with the frozen stat fields.
  const ct::json::Value& sleep = evolve.at("sleep");
  CT_TRUE(sleep.at("ran").as_bool());
  CT_EQ(sleep.size(), std::size_t(12));
  for (const char* field :
       {"episodes", "clusters", "promotable", "promoted", "pruned_synapses",
        "pruned_orphans", "deadline_skipped", "eligibility_dropped",
        "recentered", "spectral_damped", "rows_visited"}) {
    CT_TRUE(sleep.has(field));
  }
  // The manual entry never skips on the compute deadline.
  CT_FALSE(sleep.at("deadline_skipped").as_bool());
  CT_GE(sleep.at("episodes").as_int(), 1LL);

  // The shared bookkeeping rides the same write transaction.
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("0"));
  CT_NEAR(meta_seconds(ctx, "last_sleep_at"), 1763000000.0, 1.0);

  // Candidates stay DB-only: no system_prompt.md is ever written.
  CT_FALSE(ct::file_exists(ctx.home_file("system_prompt.md")));
})

CT_TEST("sleep_wiring.repeated_evolve_is_byte_identical", "sleep_wiring",
        "3",
        "two consecutive admin evolve payloads are byte-identical and the row"
        " count is stable", {
  const long long base = 1763000000LL;
  seed_episodes(ctx, base, 8, "idem episode");
  const ct::json::Value first = ctx.admin("evolve");
  const ct::json::Value second = ctx.admin("evolve");
  CT_EQ(first.dump(), second.dump());
  CT_TRUE(first.at("sleep").at("ran").as_bool());

  // A repeated run must not insert or delete anything: the bank holds the
  // eight seeded episodes and nothing else.
  const ct::json::Value diagnostics = ctx.admin("diagnostics");
  CT_EQ(diagnostics.at("total_rows").as_int(), 8LL);
  CT_FALSE(ct::file_exists(ctx.home_file("system_prompt.md")));
})

CT_TEST("sleep_wiring.disabled_brain_never_consolidates", "sleep_wiring",
        "3",
        "CROW_BRAIN=0 keeps the trigger and the evolve sleep pass completely"
        " inert while the legacy payload survives", {
  const ct::EnvList disabled = ctx.env_with({{"CROW_BRAIN", "0"}});
  const long long base = 1763000000LL;
  for (int i = 0; i < 3; ++i) {
    ctx.set_now(base + i);
    const auto out = ctx.ingest("context", "quiet episode " + std::to_string(i),
                                "quiet body " + std::to_string(i), {}, disabled);
    CT_EQ(out.at("status").as_string(), std::string("ingested"));
  }

  // Manual evolve still answers with the legacy shape, but the body refuses.
  const ct::json::Value evolve = ctx.admin("evolve", ct::json::Value(), disabled);
  CT_TRUE(evolve.has("candidates"));
  CT_EQ(evolve.at("threshold_hits").as_int(), 3LL);
  CT_TRUE(evolve.has("sleep"));
  CT_FALSE(evolve.at("sleep").at("ran").as_bool());
  CT_EQ(evolve.at("sleep").at("episodes").as_int(), 0LL);

  // The session-start trigger is a no-op too: no stamp, counter untouched.
  ctx.set_now(base + 25 * 3600);
  ctx.expect_ok(ctx.hook("session-start", "text", "{}", disabled));
  CT_FALSE(meta_value(ctx, "last_sleep_at").has_value());
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("3"));
  CT_FALSE(ct::file_exists(ctx.home_file("system_prompt.md")));
})

CT_TEST("sleep_wiring.session_start_overbudget_skips_write_then_retries",
        "sleep_wiring", "3",
        "a 0 ms compute deadline makes the due session-start consolidation"
        " skip its write transaction before BEGIN IMMEDIATE, and a later due"
        " run retries it", {
  const long long base = 1763000000LL;
  seed_episodes(ctx, base, 32, "deadline episode");
  const long long due = base + 25 * 3600;
  ctx.set_now(due);

  // Zero budget: any measurable compute phase is over it. CROW_DEBUG makes
  // the skip observable on stderr; the hook itself still exits 0.
  const ct::EnvList zero = ctx.env_with(
      {{"CROW_SLEEP_COMPUTE_DEADLINE_MS", "0"}, {"CROW_DEBUG", "1"}});
  const ct::ProcResult skipped = ctx.hook("session-start", "text", "{}", zero);
  ctx.expect_ok(skipped);
  CT_CONTAINS(skipped.err, "write skipped");

  // The write transaction never opened: no stamp, counter untouched, no
  // promotion row landed.
  CT_FALSE(meta_value(ctx, "last_sleep_at").has_value());
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("32"));
  CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 32LL);
  CT_FALSE(ct::file_exists(ctx.home_file("system_prompt.md")));

  // The bank is still due, so a later session-start with a workable budget
  // retries and consolidates normally.
  const ct::EnvList roomy =
      ctx.env_with({{"CROW_SLEEP_COMPUTE_DEADLINE_MS", "60000"}});
  ctx.expect_ok(ctx.hook("session-start", "text", "{}", roomy));
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("0"));
  CT_NEAR(meta_seconds(ctx, "last_sleep_at"), static_cast<double>(due), 1.0);
  CT_FALSE(ct::file_exists(ctx.home_file("system_prompt.md")));
})

CT_TEST("sleep_wiring.session_start_malformed_deadline_falls_open",
        "sleep_wiring", "3",
        "a malformed CROW_SLEEP_COMPUTE_DEADLINE_MS falls open to the frozen"
        " 5 ms default instead of breaking or disabling the run", {
  const long long base = 1763000000LL;
  seed_episodes(ctx, base, 32, "knob episode");
  const long long due = base + 25 * 3600;
  ctx.set_now(due);

  const ct::EnvList garbage = ctx.env_with(
      {{"CROW_SLEEP_COMPUTE_DEADLINE_MS", "bogus"}});
  ctx.expect_ok(ctx.hook("session-start", "text", "{}", garbage));

  // The frozen default applied: the sub-millisecond compute phase passed and
  // the consolidation ran to completion.
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("0"));
  CT_NEAR(meta_seconds(ctx, "last_sleep_at"), static_cast<double>(due), 1.0);
  CT_FALSE(ct::file_exists(ctx.home_file("system_prompt.md")));
})

CT_TEST("sleep_wiring.manual_evolve_ignores_compute_deadline", "sleep_wiring",
        "3",
        "the manual evolve entry never consults the deadline knob: even a 0 ms"
        " budget consolidates fully", {
  const long long base = 1763000000LL;
  seed_episodes(ctx, base, 4, "manual episode");

  const ct::EnvList zero =
      ctx.env_with({{"CROW_SLEEP_COMPUTE_DEADLINE_MS", "0"}});
  const ct::json::Value evolve = ctx.admin("evolve", ct::json::Value(), zero);
  CT_TRUE(evolve.at("sleep").at("ran").as_bool());
  CT_FALSE(evolve.at("sleep").at("deadline_skipped").as_bool());

  // The write transaction ran: bookkeeping stamped in the same pass.
  CT_EQ(meta_value(ctx, "episodes_since_sleep"),
        std::optional<std::string>("0"));
  CT_NEAR(meta_seconds(ctx, "last_sleep_at"), 1763000003.0, 1.0);
  CT_FALSE(ct::file_exists(ctx.home_file("system_prompt.md")));
})

CT_TEST("sleep_wiring.recenter_uses_all_rows_beyond_200", "sleep_wiring", "3",
        "a register with 250 active vectors gets a register_state centroid"
        " that is the exact mean of ALL rows, not the first 200 by uid",
        {
  const long long base = 1763000000LL;
  seed_episodes(ctx, base, 250, "wide episode");
  const ct::json::Value evolve = ctx.admin("evolve");
  CT_TRUE(evolve.at("sleep").at("ran").as_bool());

  const std::vector<std::vector<float>> rows = active_key_vectors(ctx, "context");
  CT_EQ(rows.size(), std::size_t(250));
  for (std::size_t i = 1; i < rows.size(); ++i) {
    CT_EQ(rows[i].size(), rows[0].size());
  }

  const CentroidRow centroid = centroid_row(ctx, "context");
  CT_TRUE(centroid.present);
  // The arbitrary 200-row cap would have persisted 200 here.
  CT_EQ(centroid.samples, 250LL);
  CT_EQ(centroid.mu_k.size(), rows[0].size());

  // Bit-exact: same float arithmetic, same entry_uid order as the writer.
  const std::vector<float> mean = sequential_mean(rows);
  CT_EQ(mean.size(), centroid.mu_k.size());
  for (std::size_t d = 0; d < mean.size(); ++d) {
    CT_EQ(mean[d], centroid.mu_k[d]);
  }

  // Guard the guard: a silently re-capped writer (first 200 rows) would land
  // on the prefix mean, which must not equal the stored full mean.
  const std::vector<std::vector<float>> prefix(rows.begin(), rows.begin() + 200);
  const std::vector<float> prefix_mean = sequential_mean(prefix);
  bool prefix_differs = false;
  for (std::size_t d = 0; d < mean.size() && !prefix_differs; ++d) {
    if (prefix_mean[d] != mean[d]) {
      prefix_differs = true;
    }
  }
  CT_TRUE(prefix_differs);
})

CT_TEST("sleep_wiring.sleep_prunes_orphan_synapses", "sleep_wiring", "3",
        "synapse edges whose endpoint row was deleted are swept during sleep"
        " while edges between living rows survive; the second sweep is a"
        " no-op", {
  const long long base = 1763000000LL;
  // Distinct keys on purpose: near-duplicate texts would build a near-rank-1
  // register that the spectral pass keeps rewriting, which (pre-existing,
  // frozen damping math) changes cluster stats between consecutive evolves
  // and would drown the orphan-sweep signal this test pins.
  const char* keys[4] = {"orphan alpha row", "unrelated beta far away",
                         "gamma somewhere else", "delta entirely different"};
  std::vector<std::string> uids;
  for (int i = 0; i < 4; ++i) {
    ctx.set_now(base + i);
    const auto out = ctx.ingest("context", keys[i],
                                "orphan body " + std::to_string(i));
    CT_EQ(out.at("status").as_string(), std::string("ingested"));
    uids.push_back(out.at("entry_uid").as_string());
  }
  // Adjacent same-project rows wire temporal edges: r0->r1, r1->r2, r2->r3.
  CT_EQ(synapse_rows(ctx).size(), std::size_t(3));

  // Deleting r1 leaves r0->r1 (dead dst) and r1->r2 (dead src); the deletion
  // itself does not cascade (that is the R3-C10 gap sleep now sweeps).
  const ct::json::Value del = ctx.admin(
      "delete", ct::obj({{"entry_uid", ct::json::Value::string(uids[1])}}));
  CT_EQ(del.at("status").as_string(), std::string("deleted"));
  CT_EQ(synapse_rows(ctx).size(), std::size_t(3));

  const ct::json::Value evolve = ctx.admin("evolve");
  CT_TRUE(evolve.at("sleep").at("ran").as_bool());
  CT_EQ(evolve.at("sleep").at("pruned_orphans").as_int(), 2LL);
  const std::vector<SynapseEdge> edges = synapse_rows(ctx);
  CT_EQ(edges.size(), std::size_t(1));
  CT_EQ(edges[0].src, uids[2]);
  CT_EQ(edges[0].dst, uids[3]);

  // Idempotent: two further evolves agree byte-for-byte and sweep nothing.
  const ct::json::Value again = ctx.admin("evolve");
  const ct::json::Value third = ctx.admin("evolve");
  CT_EQ(again.at("sleep").at("pruned_orphans").as_int(), 0LL);
  CT_EQ(again.dump(), third.dump());
  CT_FALSE(ct::file_exists(ctx.home_file("system_prompt.md")));
})

}  // namespace
