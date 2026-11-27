// ingest_parity.cpp - R4-C9 cross-surface ingest parity pin (fix-list-4).
//
// fix-list-4.md R4-C9 accepted MiMo's alternative remediation: pin
// cross-surface parity with a test instead of extracting the shared
// ingest-neural helper during release week. The encoder + Titans + ingest
// wiring exists in three call sites (src/main.cpp run_ingest,
// src/mcp/mcp_stdio.cpp tool_ingest, src/cli/hooks.cpp
// auto_ingest_build_result). The two explicit surfaces must stay in
// lockstep; the post-tool path keeps its intentional extras (eligibility
// delta + the 0.15 surprise write gate) and this suite pins both halves.
//
// Every scenario spawns the real crow binary on an isolated home through
// the black-box harness: real process calls, no in-process linking of the
// implementation, no production file read or written.
//
//   * ingest_parity.cli_mcp_scrubbed_vectors_and_neural_state - the same
//     explicit ingest through the CLI process and through the MCP stdio
//     process leaves byte-identical scrubbed stored text, encoder vectors,
//     register_state (centroid + Titans CMLP observation) and persisted
//     neural columns;
//   * ingest_parity.explicit_ingest_merges_where_posttool_drops_noise -
//     the surprise write gate is post-tool-only: a verbatim repeat the
//     hook drops still merges on both explicit surfaces;
//   * ingest_parity.eligibility_bonus_is_posttool_only - with an equally
//     salient Titans gate (surprise >= 3.0) proven on every surface, only
//     the hook forwards eligibility_delta (+0.2 on the incoming temporal
//     edge); the CLI and MCP edges keep the 0.0 insert default.
//
// Direct-SQLite reads and the CMLP seed use the same technique as
// posttool_brain.cpp / r4_coverage.cpp: the black-box surfaces stay the
// oracle, and state only production code can write is planted through the
// sqlite3 C API inside the test's own temp home.

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <sqlite3.h>

#include "harness.hpp"

namespace {

using ct::json::Value;
using Db = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Stmt = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

// -- sqlite window ----------------------------------------------------------

Db open_ro(const ct::fs::path& db_path) {
  sqlite3* raw = nullptr;
  const int rc = sqlite3_open_v2(ct::p2s(db_path).c_str(), &raw,
                                 SQLITE_OPEN_READONLY, nullptr);
  Db db(raw, sqlite3_close);
  CT_EQ(rc, SQLITE_OK);
  return db;
}

Db open_rw(const ct::fs::path& db_path) {
  sqlite3* raw = nullptr;
  const int rc = sqlite3_open_v2(ct::p2s(db_path).c_str(), &raw,
                                 SQLITE_OPEN_READWRITE, nullptr);
  Db db(raw, sqlite3_close);
  CT_EQ(rc, SQLITE_OK);
  return db;
}

Stmt prepare(sqlite3* db, const char* sql) {
  sqlite3_stmt* raw = nullptr;
  CT_EQ(sqlite3_prepare_v2(db, sql, -1, &raw, nullptr), SQLITE_OK);
  return Stmt(raw, sqlite3_finalize);
}

std::string blob_at(const Stmt& row, int column) {
  if (sqlite3_column_type(row.get(), column) != SQLITE_BLOB) return {};
  const auto* bytes =
      static_cast<const char*>(sqlite3_column_blob(row.get(), column));
  const int size = sqlite3_column_bytes(row.get(), column);
  if (bytes == nullptr || size <= 0) return {};
  return std::string(bytes, bytes + size);
}

std::string text_at(const Stmt& row, int column) {
  const unsigned char* text = sqlite3_column_text(row.get(), column);
  return text ? reinterpret_cast<const char*>(text) : std::string();
}

std::uint32_t rd_u32le(const std::string& s, std::size_t off) {
  const auto byte = [&](std::size_t i) -> std::uint32_t {
    return static_cast<unsigned char>(s[i]);
  };
  return byte(off) | (byte(off + 1) << 8) | (byte(off + 2) << 16) |
         (byte(off + 3) << 24);
}

float rd_f32le(const std::string& s, std::size_t off) {
  const std::uint32_t bits = rd_u32le(s, off);
  float value = 0.0f;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

// -- persisted-state readers -------------------------------------------------

// The explicit-ingest row (CLI or MCP): stored scrubbed text plus every
// neural column the shared wiring is responsible for.
struct ExplicitRow {
  std::string key_text;
  std::string value_text;
  double polarity_net = 0.0;
  double importance = 0.0;
  double surprise = 0.0;
  long long ingest_count = 0;
  std::string key_vec;
  std::string val_vec;
};

ExplicitRow explicit_row(const ct::fs::path& home, const std::string& reg,
                         const std::string& key) {
  Db db = open_ro(home / "crow.db");
  Stmt row = prepare(
      db.get(),
      "SELECT key_text, value_text, polarity_net, importance, surprise,"
      " ingest_count, key_vec, val_vec FROM memories WHERE register = ? AND"
      " key_text = ? LIMIT 1");
  CT_EQ(sqlite3_bind_text(row.get(), 1, reg.c_str(), -1, SQLITE_STATIC),
        SQLITE_OK);
  CT_EQ(sqlite3_bind_text(row.get(), 2, key.c_str(), -1, SQLITE_STATIC),
        SQLITE_OK);
  CT_EQ(sqlite3_step(row.get()), SQLITE_ROW);
  ExplicitRow out;
  out.key_text = text_at(row, 0);
  out.value_text = text_at(row, 1);
  out.polarity_net = sqlite3_column_double(row.get(), 2);
  out.importance = sqlite3_column_double(row.get(), 3);
  out.surprise = sqlite3_column_double(row.get(), 4);
  out.ingest_count = sqlite3_column_int64(row.get(), 5);
  out.key_vec = blob_at(row, 6);
  out.val_vec = blob_at(row, 7);
  return out;
}

long long memories_count(const ct::fs::path& home) {
  Db db = open_ro(home / "crow.db");
  Stmt row = prepare(db.get(), "SELECT count(*) FROM memories");
  CT_EQ(sqlite3_step(row.get()), SQLITE_ROW);
  return sqlite3_column_int64(row.get(), 0);
}

// The register_state observation: EMA sample count, both centroids and the
// persisted Titans CMLP (written by TitansSession::flush).
struct StateRow {
  bool present = false;
  long long sample_count = 0;
  std::string centroid_k;
  std::string centroid_v;
  std::string cmlp;
};

StateRow state_row(const ct::fs::path& home, const std::string& reg) {
  Db db = open_ro(home / "crow.db");
  Stmt row = prepare(
      db.get(),
      "SELECT sample_count, centroid_k, centroid_v, surprise_mlp FROM"
      " register_state WHERE register = ? LIMIT 1");
  CT_EQ(sqlite3_bind_text(row.get(), 1, reg.c_str(), -1, SQLITE_STATIC),
        SQLITE_OK);
  StateRow out;
  if (sqlite3_step(row.get()) == SQLITE_ROW) {
    out.present = true;
    out.sample_count = sqlite3_column_int64(row.get(), 0);
    out.centroid_k = blob_at(row, 1);
    out.centroid_v = blob_at(row, 2);
    out.cmlp = blob_at(row, 3);
  }
  return out;
}

// The single temporal edge of a two-row home (prior -> incoming). These
// scenarios create exactly one, so a missing or doubled row is a failure.
struct TemporalEdge {
  double weight = 0.0;
  double eligibility = 0.0;
};

TemporalEdge only_temporal_edge(const ct::fs::path& home) {
  Db db = open_ro(home / "crow.db");
  Stmt row = prepare(db.get(),
                     "SELECT weight, eligibility FROM synapses WHERE"
                     " edge_type = 'temporal'");
  CT_EQ(sqlite3_step(row.get()), SQLITE_ROW);
  TemporalEdge out;
  out.weight = sqlite3_column_double(row.get(), 0);
  out.eligibility = sqlite3_column_double(row.get(), 1);
  CT_EQ(sqlite3_step(row.get()), SQLITE_DONE);
  return out;
}

// -- validators --------------------------------------------------------------

// Well-formed CVEC payload: magic, version 1, dim 256, f32, 256 finite
// values with a non-zero norm (tier1's contract for an encoder vector).
bool valid_cvec(const std::string& blob, double* norm) {
  constexpr std::size_t kHeader = 24;
  constexpr std::size_t kDim = 256;
  if (blob.size() != kHeader + kDim * sizeof(float)) return false;
  if (blob.compare(0, 4, "CVEC") != 0) return false;
  if (rd_u32le(blob, 4) != 1 || rd_u32le(blob, 8) != kDim ||
      rd_u32le(blob, 12) != 1) {
    return false;
  }
  double norm2 = 0.0;
  for (std::size_t i = 0; i < kDim; ++i) {
    const float v = rd_f32le(blob, kHeader + i * sizeof(float));
    if (!std::isfinite(v)) return false;
    norm2 += static_cast<double>(v) * v;
  }
  *norm = std::sqrt(norm2);
  return *norm > 0.0;
}

// The lifetime event counter of a persisted CMLP blob (Titans layout).
std::uint64_t cmlp_step(const std::string& cmlp) {
  constexpr std::size_t kHeader = 20;
  constexpr std::size_t kTensorBytes = 4 * (2 * 256 * 256 + 2 * 256);
  constexpr std::size_t kStep = kHeader + 2 * kTensorBytes;
  if (cmlp.size() < kStep + 8 || cmlp.compare(0, 4, "CMLP") != 0) {
    CT_FAIL("persisted surprise_mlp is not a CMLP blob");
  }
  std::uint64_t step = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    step |= static_cast<std::uint64_t>(
                static_cast<unsigned char>(cmlp[kStep + i]))
            << (8 * i);
  }
  return step;
}

// -- fixtures ----------------------------------------------------------------

// Seed the context CMLP with W1 = I, b1 = 0.5, W2 = b2 = 0 so the next
// observed event is scored saliently against the raw (pre-EMA) vectors.
// Same layout and values as posttool_brain.cpp::seed_context_mlp; the
// trigger that counts flushes is not needed here.
constexpr std::size_t kDim = 256;
constexpr std::size_t kHeader = 20;
constexpr std::size_t kBias1 = kHeader + 4 * kDim * kDim;
constexpr std::size_t kTensorBytes = 4 * (2 * kDim * kDim + 2 * kDim);
constexpr std::size_t kStep = kHeader + 2 * kTensorBytes;
constexpr std::size_t kLastSurprise = kStep + 8;

void put_u32(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint32_t value) {
  for (std::size_t i = 0; i < sizeof(value); ++i) {
    bytes.at(offset + i) = static_cast<std::uint8_t>(value >> (8 * i));
  }
}

void seed_context_cmlp(ct::Context& ctx, const ct::fs::path& home) {
  // Create the schema first: the seed only works on an existing crow.db.
  ctx.admin("diagnostics", Value(), {{"CROW_HOME", ct::p2s(home)}});
  Db db = open_rw(home / "crow.db");
  std::vector<std::uint8_t> cmlp(kLastSurprise + 4, 0);
  put_u32(cmlp, 0, 0x504c4d43);  // CMLP
  put_u32(cmlp, 4, 1);
  for (std::size_t i = 0; i < 3; ++i) put_u32(cmlp, 8 + 4 * i, 256);
  for (std::size_t i = 0; i < kDim; ++i) {
    put_u32(cmlp, kHeader + 4 * (i * kDim + i),
            std::bit_cast<std::uint32_t>(1.0f));
    put_u32(cmlp, kBias1 + 4 * i, std::bit_cast<std::uint32_t>(0.5f));
  }
  Stmt insert = prepare(db.get(),
                        "INSERT INTO register_state"
                        " (register, dim, surprise_mlp, updated_at)"
                        " VALUES ('context', 256, ?, 0)");
  CT_EQ(sqlite3_bind_blob(insert.get(), 1, cmlp.data(),
                          static_cast<int>(cmlp.size()), SQLITE_TRANSIENT),
        SQLITE_OK);
  CT_EQ(sqlite3_step(insert.get()), SQLITE_DONE);
}

std::string failure_payload(const std::string& command,
                            const std::string& stderr_text) {
  return ct::obj({{"tool_name", Value::string("Shell")},
                  {"tool_input", ct::obj({{"command", Value::string(command)}})},
                  {"tool_response", ct::obj({{"exit_code", Value::integer(1)},
                                             {"stderr", Value::string(stderr_text)}})}})
      .dump();
}

// One crow_ingest tools/call request over the MCP stdio surface.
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

Value mcp_payload(const ct::McpResult& result, int id) {
  const Value& tool = ct::mcp_by_id(result, id).at("result");
  CT_FALSE(tool.at("isError").as_bool());
  return ct::json::parse(tool.at("content")[0].at("text").as_string());
}

// -- tests -------------------------------------------------------------------

CT_TEST("ingest_parity.cli_mcp_scrubbed_vectors_and_neural_state",
        "ingest_parity", "4",
        "identical CLI and MCP explicit ingest leaves byte-identical scrubbed"
        " text, encoder vectors, register_state observation and neural"
        " columns",
        {
          const std::string key = "cross surface parity probe";
          // Tabs and space runs exercise the scrub pass; the ~2084-char
          // body exceeds kValueMaxChars so both surfaces must run the same
          // smart_truncate (cut at the last space inside the window, then
          // "..."). No sentence terminators (".!?\\n") anywhere, so the cut
          // lands at the cap instead of at an early terminator.
          const std::string value = [&] {
            std::string out = "parity value\twith\ttabs   and spaces ";
            for (int i = 0; i < 410; ++i) out += "abcd ";
            return out;
          }();
          const ct::fs::path cli_home = ctx.make_home("parity_cli");
          const ct::fs::path mcp_home = ctx.make_home("parity_mcp");

          Value cli_payload =
              ctx.ingest("bug", key, value, {"--polarity", "1.0"},
                         {{"CROW_HOME", ct::p2s(cli_home)}});
          CT_EQ(cli_payload.at("status").as_string(), std::string("ingested"));

          ct::McpResult mcp =
              ct::mcp_roundtrip(ctx, {mcp_ingest_request(1, key, value, "bug",
                                                         1.0)},
                                {{"CROW_HOME", ct::p2s(mcp_home)}});
          CT_EQ(mcp.exit_code, 0);
          Value mcp_payload_value = mcp_payload(mcp, 1);
          CT_EQ(mcp_payload_value.at("status").as_string(),
                std::string("ingested"));

          // The tool answers are byte-identical, not merely equivalent.
          CT_EQ(cli_payload.dump(), mcp_payload_value.dump());

          const ExplicitRow cli = explicit_row(cli_home, "bug", key);
          const ExplicitRow mcp_row = explicit_row(mcp_home, "bug", key);

          // Scrub + truncate parity: both homes store the same transformed
          // text — tab runs collapsed to single spaces, the ~2084-char
          // input cut to the 2000-code-point cap with the "..." suffix —
          // and never the raw input.
          CT_EQ(cli.key_text, mcp_row.key_text);
          CT_EQ(cli.value_text, mcp_row.value_text);
          CT_NE(cli.value_text, value);
          CT_NOT_CONTAINS(cli.value_text, "\t");
          CT_NOT_CONTAINS(cli.value_text, "  ");
          CT_LE(cli.value_text.size(), std::size_t(2000));
          CT_GT(cli.value_text.size(), std::size_t(1900));
          CT_TRUE(ct::ends_with(cli.value_text, "..."));

          // Scrubbed-vector parity: byte-identical, well-formed CVECs with
          // a non-zero norm, and key differs from value.
          CT_FALSE(cli.key_vec.empty());
          CT_EQ(cli.key_vec, mcp_row.key_vec);
          CT_EQ(cli.val_vec, mcp_row.val_vec);
          double key_norm = 0.0;
          double value_norm = 0.0;
          CT_TRUE(valid_cvec(cli.key_vec, &key_norm));
          CT_TRUE(valid_cvec(cli.val_vec, &value_norm));
          CT_NE(cli.key_vec, cli.val_vec);

          // Persisted neural state: surprise, salience, polarity and the
          // merge counter all match exactly (same fixed clock, same hash
          // encoder tier, same initial Titans state).
          CT_EQ(cli.surprise, mcp_row.surprise);
          CT_TRUE(std::isfinite(cli.surprise));
          CT_GE(cli.surprise, 0.0);
          CT_LE(cli.surprise, 10.0);
          CT_EQ(cli.importance, mcp_row.importance);
          CT_EQ(cli.polarity_net, mcp_row.polarity_net);
          CT_EQ(cli.ingest_count, 1LL);
          CT_EQ(mcp_row.ingest_count, 1LL);

          // Titans/register_state observation: one centroid observation
          // from the insert and one flushed CMLP event, byte-identical
          // across the two homes.
          const StateRow cli_state = state_row(cli_home, "bug");
          const StateRow mcp_state = state_row(mcp_home, "bug");
          CT_TRUE(cli_state.present);
          CT_TRUE(mcp_state.present);
          CT_EQ(cli_state.sample_count, 1LL);
          CT_EQ(mcp_state.sample_count, 1LL);
          CT_EQ(cli_state.centroid_k, mcp_state.centroid_k);
          CT_EQ(cli_state.centroid_v, mcp_state.centroid_v);
          CT_FALSE(cli_state.cmlp.empty());
          CT_EQ(cli_state.cmlp, mcp_state.cmlp);
          CT_EQ(cmlp_step(cli_state.cmlp), 1ULL);
          CT_EQ(cmlp_step(mcp_state.cmlp), 1ULL);
        })

CT_TEST("ingest_parity.explicit_ingest_merges_where_posttool_drops_noise",
        "ingest_parity", "4",
        "the surprise write gate is post-tool-only: a verbatim repeat merges"
        " on CLI and MCP while the hook drops it",
        {
          const std::string key = "noise gate contrast probe";
          const std::string value = "repeated predictable failure content";

          // Explicit surfaces: the second identical ingest observes the
          // zero-centered (noise) event but has no write gate, so it
          // exact-merges and the counter advances.
          const ct::fs::path cli_home = ctx.make_home("noise_cli");
          Value cli_first =
              ctx.ingest("bug", key, value, {"--polarity", "1.0"},
                         {{"CROW_HOME", ct::p2s(cli_home)}});
          CT_EQ(cli_first.at("status").as_string(), std::string("ingested"));
          Value cli_second =
              ctx.ingest("bug", key, value, {"--polarity", "1.0"},
                         {{"CROW_HOME", ct::p2s(cli_home)}});
          CT_EQ(cli_second.at("status").as_string(), std::string("merged"));
          CT_EQ(explicit_row(cli_home, "bug", key).ingest_count, 2LL);

          const ct::fs::path mcp_home = ctx.make_home("noise_mcp");
          ct::McpResult mcp_first = ct::mcp_roundtrip(
              ctx, {mcp_ingest_request(1, key, value, "bug", 1.0)},
              {{"CROW_HOME", ct::p2s(mcp_home)}});
          CT_EQ(mcp_first.exit_code, 0);
          CT_EQ(mcp_payload(mcp_first, 1).at("status").as_string(),
                std::string("ingested"));
          ct::McpResult mcp_second = ct::mcp_roundtrip(
              ctx, {mcp_ingest_request(2, key, value, "bug", 1.0)},
              {{"CROW_HOME", ct::p2s(mcp_home)}});
          CT_EQ(mcp_second.exit_code, 0);
          CT_EQ(mcp_payload(mcp_second, 2).at("status").as_string(),
                std::string("merged"));
          CT_EQ(explicit_row(mcp_home, "bug", key).ingest_count, 2LL);

          // Post-tool surface: the same verbatim repeat is dropped by the
          // gate before the database sees it (the centered trajectory of
          // posttool_brain.noise_suppression: suppression from event 2).
          ctx.admin("diagnostics");
          const std::string payload =
              failure_payload("zig build test", "error: test failed");
          for (int i = 0; i < 2; ++i) {
            ct::ProcResult posted =
                ctx.hook("post-tool", "text", payload);
            ctx.expect_ok(posted);
            CT_EQ(ct::trim(posted.out), std::string(""));
          }
          Db hook_db = open_ro(ctx.home_file("crow.db"));
          Stmt hook_row = prepare(hook_db.get(),
                                  "SELECT ingest_count FROM memories WHERE"
                                  " key_text = 'zig build test'");
          CT_EQ(sqlite3_step(hook_row.get()), SQLITE_ROW);
          CT_EQ(sqlite3_column_int64(hook_row.get(), 0), 1LL);
          CT_EQ(memories_count(ctx.home()), 1LL);
        })

CT_TEST("ingest_parity.eligibility_bonus_is_posttool_only", "ingest_parity",
        "4",
        "with an equally salient Titans gate on every surface, only the hook"
        " forwards eligibility_delta (+0.2); CLI and MCP edges stay 0.0",
        {
          const std::string prior_key = "docs refresh step";
          const std::string prior_value = "refresh the docs before release";
          const std::string main_key = "ninja release build";
          const std::string main_value =
              "Build/test failed (exit 1): error: LINK fatal";

          // --- CLI: seed the gate, park a legacy prior row (brain off, so
          // it owns the incoming edge without touching register_state),
          // then the explicit failure ingest must score salient yet leave
          // the new temporal edge at the 0.0 insert default.
          const ct::fs::path cli_home = ctx.make_home("elig_cli");
          seed_context_cmlp(ctx, cli_home);
          Value cli_prior =
              ctx.ingest("context", prior_key, prior_value,
                         {"--polarity", "1.0"},
                         {{"CROW_BRAIN", "0"},
                          {"CROW_HOME", ct::p2s(cli_home)}});
          CT_EQ(cli_prior.at("status").as_string(), std::string("ingested"));
          Value cli_main =
              ctx.ingest("context", main_key, main_value,
                         {"--polarity", "-0.5"},
                         {{"CROW_HOME", ct::p2s(cli_home)}});
          CT_EQ(cli_main.at("status").as_string(), std::string("ingested"));
          const ExplicitRow cli_row =
              explicit_row(cli_home, "context", main_key);
          CT_GE(cli_row.surprise, 3.0);  // salient: delta would be 0.2
          const TemporalEdge cli_edge = only_temporal_edge(cli_home);
          CT_NEAR(cli_edge.weight, 0.25, 1e-9);
          CT_EQ(cli_edge.eligibility, 0.0);

          // --- MCP: the same sequence through the stdio surface.
          const ct::fs::path mcp_home = ctx.make_home("elig_mcp");
          seed_context_cmlp(ctx, mcp_home);
          Value mcp_prior =
              ctx.ingest("context", prior_key, prior_value,
                         {"--polarity", "1.0"},
                         {{"CROW_BRAIN", "0"},
                          {"CROW_HOME", ct::p2s(mcp_home)}});
          CT_EQ(mcp_prior.at("status").as_string(), std::string("ingested"));
          ct::McpResult mcp_main = ct::mcp_roundtrip(
              ctx, {mcp_ingest_request(1, main_key, main_value, "context",
                                       -0.5)},
              {{"CROW_HOME", ct::p2s(mcp_home)}});
          CT_EQ(mcp_main.exit_code, 0);
          CT_EQ(mcp_payload(mcp_main, 1).at("status").as_string(),
                std::string("ingested"));
          const ExplicitRow mcp_row =
              explicit_row(mcp_home, "context", main_key);
          CT_GE(mcp_row.surprise, 3.0);
          const TemporalEdge mcp_edge = only_temporal_edge(mcp_home);
          CT_NEAR(mcp_edge.weight, 0.25, 1e-9);
          CT_EQ(mcp_edge.eligibility, 0.0);

          // --- Post-tool hook: identical seed and prior row, then the
          // recorded failure. The gate is equally salient here, but only
          // this path forwards the +0.2 eligibility delta.
          seed_context_cmlp(ctx, ctx.home());
          Value hook_prior = ctx.ingest("context", prior_key, prior_value,
                                        {"--polarity", "1.0"},
                                        {{"CROW_BRAIN", "0"}});
          CT_EQ(hook_prior.at("status").as_string(), std::string("ingested"));
          ct::ProcResult posted = ctx.hook(
              "post-tool", "text",
              failure_payload(main_key, "error: LINK fatal"));
          ctx.expect_ok(posted);
          CT_EQ(ct::trim(posted.out), std::string(""));
          const ExplicitRow hook_row =
              explicit_row(ctx.home(), "context", main_key);
          CT_GE(hook_row.surprise, 3.0);
          const TemporalEdge hook_edge = only_temporal_edge(ctx.home());
          CT_NEAR(hook_edge.weight, 0.25, 1e-9);
          CT_EQ(hook_edge.eligibility, 0.2);
        })

}  // namespace
