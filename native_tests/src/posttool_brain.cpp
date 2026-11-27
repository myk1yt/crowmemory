// posttool_brain.cpp - Phase-3 post-tool brain wiring: Titans surprise on the
// hook write path, noise suppression, causal error -> fix pairing, and the
// eligibility delta, all through the real crow.exe hook processes.
//
// White-box where the contract demands it (stored surprise, synapse rows,
// register_state, the pending state file), black-box everywhere else: every
// scenario spawns the built binary as a separate process with an isolated
// home, exactly like an adapter would.

#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <sqlite3.h>

#include "harness.hpp"

namespace {

using Bytes = std::vector<std::uint8_t>;
using Db = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Row = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

using ct::json::Value;

constexpr std::size_t kDim = 256;
constexpr std::size_t kHeader = 20;
constexpr std::size_t kBias1 = kHeader + 4 * kDim * kDim;
constexpr std::size_t kTensorBytes = 4 * (2 * kDim * kDim + 2 * kDim);
constexpr std::size_t kStep = kHeader + 2 * kTensorBytes;
constexpr std::size_t kLastSurprise = kStep + 8;
constexpr std::size_t kCvecHeader = 24;
constexpr double kFixedNow = 1763000000.0;

Db open_db(ct::Context& ctx) {
  sqlite3* raw = nullptr;
  const int rc = sqlite3_open_v2(ct::p2s(ctx.home_file("crow.db")).c_str(),
                                 &raw, SQLITE_OPEN_READWRITE, nullptr);
  Db db(raw, sqlite3_close);
  CT_EQ(rc, SQLITE_OK);
  return db;
}

Row prepare(sqlite3* db, const char* sql) {
  sqlite3_stmt* raw = nullptr;
  const int rc = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
  Row row(raw, sqlite3_finalize);
  if (rc != SQLITE_OK) CT_FAIL(std::string(sql) + ": " + sqlite3_errmsg(db));
  return row;
}

Row prepare_bind(sqlite3* db, const char* sql, const std::string& text) {
  Row row = prepare(db, sql);
  CT_EQ(sqlite3_bind_text(row.get(), 1, text.c_str(),
                          static_cast<int>(text.size()), SQLITE_TRANSIENT),
        SQLITE_OK);
  return row;
}

Row query(sqlite3* db, const char* sql) {
  Row row = prepare(db, sql);
  CT_EQ(sqlite3_step(row.get()), SQLITE_ROW);
  return row;
}

void exec(sqlite3* db, const char* sql) {
  if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string(sql) + ": " + sqlite3_errmsg(db));
  }
}

Bytes blob(sqlite3_stmt* row, int column) {
  CT_EQ(sqlite3_column_type(row, column), SQLITE_BLOB);
  const auto* bytes = static_cast<const std::uint8_t*>(sqlite3_column_blob(row, column));
  const int size = sqlite3_column_bytes(row, column);
  CT_GT(size, 0);
  CT_TRUE(bytes != nullptr);
  return Bytes(bytes, bytes + size);
}

template <typename UInt>
UInt read_le(const Bytes& bytes, std::size_t offset) {
  UInt value = 0;
  for (std::size_t i = 0; i < sizeof(value); ++i) {
    value |= static_cast<UInt>(bytes.at(offset + i)) << (8 * i);
  }
  return value;
}

float f32(const Bytes& bytes, std::size_t offset) {
  return std::bit_cast<float>(read_le<std::uint32_t>(bytes, offset));
}

void put_u32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
  for (std::size_t i = 0; i < 4; ++i) {
    bytes.at(offset + i) = static_cast<std::uint8_t>(value >> (8 * i));
  }
}

// Seed a context CMLP with W1 = I, b1 = 0.5, W2 = b2 = 0: the first observed
// event is scored saliently against the raw (pre-EMA) vectors, which is what
// makes the stored surprise an ordering proof (mirrors titans_cli.seed_state,
// here for the register the post-tool path writes).
void seed_context_mlp(ct::Context& ctx) {
  ctx.admin("diagnostics");
  Db db = open_db(ctx);
  Bytes cmlp(kLastSurprise + 4, 0);
  put_u32(cmlp, 0, 0x504c4d43);  // CMLP
  put_u32(cmlp, 4, 1);
  for (std::size_t i = 0; i < 3; ++i) put_u32(cmlp, 8 + 4 * i, 256);
  for (std::size_t i = 0; i < kDim; ++i) {
    put_u32(cmlp, kHeader + 4 * (i * kDim + i), std::bit_cast<std::uint32_t>(1.0f));
    put_u32(cmlp, kBias1 + 4 * i, std::bit_cast<std::uint32_t>(0.5f));
  }
  Row insert = prepare(db.get(), "INSERT INTO register_state"
      " (register, dim, surprise_mlp, updated_at) VALUES ('context', 256, ?, 0)");
  CT_EQ(sqlite3_bind_blob(insert.get(), 1, cmlp.data(),
                          static_cast<int>(cmlp.size()), SQLITE_TRANSIENT),
        SQLITE_OK);
  CT_EQ(sqlite3_step(insert.get()), SQLITE_DONE);
  exec(db.get(), "CREATE TABLE titans_write_log (register TEXT);"
                 "CREATE TRIGGER log_titans AFTER UPDATE OF surprise_mlp ON register_state"
                 " BEGIN INSERT INTO titans_write_log VALUES (new.register); END;");
}

std::string pending_ledger_key(const std::string& command) {
  return "context|" + ct::sha256_hex(command).substr(0, 16);
}

std::string failure_payload(const std::string& command, const std::string& stderr_text) {
  return ct::obj({{"tool_name", Value::string("Shell")},
                  {"tool_input", ct::obj({{"command", Value::string(command)}})},
                  {"tool_response", ct::obj({{"exit_code", Value::integer(1)},
                                             {"stderr", Value::string(stderr_text)}})}})
      .dump();
}

std::string success_payload(const std::string& command) {
  return ct::obj({{"tool_name", Value::string("Shell")},
                  {"tool_input", ct::obj({{"command", Value::string(command)}})},
                  {"tool_response", ct::obj({{"exit_code", Value::integer(0)},
                                             {"output", Value::string("100% tests passed")}})}})
      .dump();
}

// The pending state file as a JSON value; {} when absent or malformed.
Value read_pending(ct::Context& ctx) {
  std::string text;
  if (!ct::read_file_ok(ctx.home_file(".posttool_pending.json"), &text)) {
    return Value::object();
  }
  return ct::json::parse(text);
}

CT_TEST("posttool_brain.seeded_gate_salience_and_eligibility", "posttool_brain", "3",
        "hook ingest observes before the centroid update, surprise drives"
        " importance, and the salience bonus lands on the incoming synapse", {
  seed_context_mlp(ctx);
  // A legacy previous row (brain off) so the new row owns one incoming edge.
  const auto prior = ctx.ingest("context", "docs refresh step",
                                "refresh the docs before release",
                                {"--polarity", "1.0"}, {{"CROW_BRAIN", "0"}});
  CT_EQ(prior.at("status").as_string(), std::string("ingested"));
  const std::string prior_uid = prior.at("entry_uid").as_string();

  const std::string command = "ninja release build";
  ct::ProcResult posted = ctx.hook("post-tool", "text",
                                   failure_payload(command, "error: LINK fatal"));
  ctx.expect_ok(posted);
  CT_EQ(ct::trim(posted.out), std::string(""));

  std::string uid;
  double surprise = 0.0;
  Bytes key, val;
  {
    Db db = open_db(ctx);
    Row memory = query(db.get(), "SELECT entry_uid, surprise, importance, key_vec,"
                                 " val_vec FROM memories WHERE key_text ="
                                 " 'ninja release build'");
    uid = reinterpret_cast<const char*>(sqlite3_column_text(memory.get(), 0));
    surprise = sqlite3_column_double(memory.get(), 1);
    // Surprise -> importance: |pol| = 0.3 after the register damping, plus
    // the frozen +0.5 high-band bonus for a salient event.
    CT_NEAR(sqlite3_column_double(memory.get(), 2), 0.8, 1e-9);
    key = blob(memory.get(), 3);
    val = blob(memory.get(), 4);
  }

  CT_GE(surprise, 3.0);
  CT_LT(surprise, 10.0);

  // Independent float64 reduction of clip(||grad||, 0, 10) from the stored
  // CVEC payloads: W2 = 0 means only dW2 = dout * h^T and db2 = dout
  // contribute, h = tanh(0.5 + k). A score taken after this ingest's EMA
  // update would center the vectors to zero and collapse the residual, so
  // matching the raw-input model is the observe-before-EMA proof (same
  // argument as titans_cli.surprise_and_normal_exit).
  double hidden_norm_sq = 0.0;
  double val_norm_sq = 0.0;
  for (std::size_t i = 0; i < kDim; ++i) {
    const double h = std::tanh(0.5 + f32(key, kCvecHeader + 4 * i));
    const double v = f32(val, kCvecHeader + 4 * i);
    hidden_norm_sq += h * h;
    val_norm_sq += v * v;
  }
  const double val_norm = std::sqrt(val_norm_sq);
  const double huber_scale = val_norm > 1.0 ? 1.0 / val_norm : 1.0;
  const double expected = std::sqrt(1.0 + hidden_norm_sq) * val_norm * huber_scale;
  // float32-relative bound, the D1 precedent of the Titans CLI wiring unit.
  CT_NEAR(surprise, expected, 1e-5 * (1.0 + std::fabs(expected)));

  {
    Db db = open_db(ctx);
    // The incoming temporal edge carries the Titans eligibility bonus,
    // applied inside the ingest transaction.
    Row edge = prepare_bind(db.get(), "SELECT src_uid, weight, eligibility,"
                                      " last_fired_at FROM synapses"
                                      " WHERE dst_uid = ? AND edge_type = 'temporal'",
                            uid);
    CT_EQ(sqlite3_step(edge.get()), SQLITE_ROW);
    CT_EQ(reinterpret_cast<const char*>(sqlite3_column_text(edge.get(), 0)),
          prior_uid);
    CT_NEAR(sqlite3_column_double(edge.get(), 1), 0.25, 1e-9);
    CT_NEAR(sqlite3_column_double(edge.get(), 2), 0.2, 1e-9);
    CT_EQ(sqlite3_column_double(edge.get(), 3), kFixedNow);
    CT_EQ(sqlite3_step(edge.get()), SQLITE_DONE);

    // Exactly one explicit flush on the normal exit path.
    Row log = query(db.get(), "SELECT count(*) FROM titans_write_log"
                              " WHERE register = 'context'");
    CT_EQ(sqlite3_column_int(log.get(), 0), 1);
    Row state = query(db.get(), "SELECT sample_count FROM register_state"
                                " WHERE register = 'context'");
    CT_EQ(sqlite3_column_int(state.get(), 0), 1);
  }
})

CT_TEST("posttool_brain.causal_error_fix_edge", "posttool_brain", "3",
        "a recorded failure is tracked, and the next recorded success of the"
        " same command wires the frozen error -> fix edge", {
  ctx.admin("diagnostics");
  const std::string command = "zig build test";
  ct::ProcResult failed = ctx.hook("post-tool", "text",
                                   failure_payload(command, "error: test failed"));
  ctx.expect_ok(failed);

  // The failure row exists and the pending file tracks its uid and time.
  std::string fix_uid;
  {
    Db db = open_db(ctx);
    Row memory = query(db.get(), "SELECT entry_uid FROM memories"
                                 " WHERE key_text = 'zig build test'");
    fix_uid = reinterpret_cast<const char*>(sqlite3_column_text(memory.get(), 0));
  }
  const std::string ledger_key = pending_ledger_key(command);
  Value pending = read_pending(ctx);
  CT_TRUE(pending.has(ledger_key));
  CT_EQ(pending.at(ledger_key).at("uid").as_string(), fix_uid);
  CT_EQ(pending.at(ledger_key).at("at").as_number(), kFixedNow);

  // The pair must be two distinct rows. A success for the same command
  // always exact-merges into the failure row (the key IS the command), so
  // the tracked transition is the single-row case; to exercise the distinct
  // row through the real hook, repoint the pending entry at a real,
  // separately ingested failure row (the helper deliberately accepts any
  // register/key pair; synapse report section 7.9).
  const auto older = ctx.ingest("context", "docs link step",
                                "Build/test failed (exit 2)",
                                {"--polarity", "-0.5"}, {{"CROW_BRAIN", "0"}});
  CT_EQ(older.at("status").as_string(), std::string("ingested"));
  const std::string error_uid = older.at("entry_uid").as_string();
  CT_NE(error_uid, fix_uid);

  Value rewritten = read_pending(ctx);
  rewritten.set(ledger_key, ct::obj({{"uid", Value::string(error_uid)},
                                     {"at", Value::number(kFixedNow)}}));
  ct::write_file(ctx.home_file(".posttool_pending.json"), rewritten.dump());

  ct::ProcResult fixed = ctx.hook("post-tool", "text", success_payload(command));
  ctx.expect_ok(fixed);

  Db db = open_db(ctx);
  Row edge = prepare_bind(db.get(), "SELECT edge_type, weight, eligibility,"
                                    " last_fired_at FROM synapses"
                                    " WHERE src_uid = ? AND dst_uid = ?",
                          error_uid);
  CT_EQ(sqlite3_bind_text(edge.get(), 2, fix_uid.c_str(),
                          static_cast<int>(fix_uid.size()), SQLITE_TRANSIENT),
        SQLITE_OK);
  CT_EQ(sqlite3_step(edge.get()), SQLITE_ROW);
  // Frozen STDP with dt = 0 at the pinned clock: w = 0.35, trace pulse 0.35.
  CT_EQ(std::string(reinterpret_cast<const char*>(sqlite3_column_text(edge.get(), 0))),
        std::string("stdp_causal"));
  CT_NEAR(sqlite3_column_double(edge.get(), 1), 0.35, 1e-9);
  CT_NEAR(sqlite3_column_double(edge.get(), 2), 0.35, 1e-9);
  CT_EQ(sqlite3_column_double(edge.get(), 3), kFixedNow);
  CT_EQ(sqlite3_step(edge.get()), SQLITE_DONE);

  // No temporal or self edge appeared anywhere.
  Row total = query(db.get(), "SELECT count(*) FROM synapses");
  CT_EQ(sqlite3_column_int(total.get(), 0), 1);

  // The merge recorded the transition in the row itself and consumed the
  // pending entry.
  Row merged = query(db.get(), "SELECT ingest_count, polarity_net FROM memories"
                               " WHERE key_text = 'zig build test'");
  CT_EQ(sqlite3_column_int(merged.get(), 0), 2);
  CT_NEAR(sqlite3_column_double(merged.get(), 1), 0.7, 1e-9);
  CT_FALSE(read_pending(ctx).has(ledger_key));
})

CT_TEST("posttool_brain.no_self_merge_safe", "posttool_brain", "3",
        "fail then success of one command merges into one row: no self-link"
        " edge, the transition lives in polarity_net, pending is consumed", {
  ctx.admin("diagnostics");
  const std::string command = "make release package";
  ctx.expect_ok(ctx.hook("post-tool", "text",
                         failure_payload(command, "error: ar failed")));
  ctx.expect_ok(ctx.hook("post-tool", "text", success_payload(command)));

  Db db = open_db(ctx);
  Row row = query(db.get(), "SELECT count(*), ingest_count, polarity_net"
                            " FROM memories WHERE key_text = 'make release package'");
  CT_EQ(sqlite3_column_int(row.get(), 0), 1);
  CT_EQ(sqlite3_column_int(row.get(), 1), 2);
  CT_NEAR(sqlite3_column_double(row.get(), 2), 0.7, 1e-9);

  Row syn = query(db.get(), "SELECT count(*) FROM synapses");
  CT_EQ(sqlite3_column_int(syn.get(), 0), 0);

  // The pending file exists (the success rewrote it) but holds no entry.
  CT_TRUE(ct::file_exists(ctx.home_file(".posttool_pending.json")));
  CT_FALSE(read_pending(ctx).has(pending_ledger_key(command)));
})

CT_TEST("posttool_brain.noise_suppression", "posttool_brain", "3",
        "a repeated failing command is eventually suppressed below the 0.15"
        " surprise gate without changing hook output or exit code", {
  ctx.admin("diagnostics");
  const std::string payload = failure_payload("zig build test", "error: test failed");
  int ingest_count = 0;
  int suppressed_at = 0;
  for (int i = 1; i <= 60; ++i) {
    ct::ProcResult posted = ctx.hook("post-tool", "text", payload);
    ctx.expect_ok(posted);
    CT_EQ(ct::trim(posted.out), std::string(""));
    Db db = open_db(ctx);
    Row row = query(db.get(), "SELECT ingest_count, surprise FROM memories"
                              " WHERE key_text = 'zig build test'");
    const int count = sqlite3_column_int(row.get(), 0);
    if (i > 1 && count == ingest_count) {
      suppressed_at = i;
      ingest_count = count;
      break;
    }
    ingest_count = count;
  }
  // Centered trajectory: after the first event the persisted register mean
  // equals the repeated vector, so the verbatim repeat centers to the exact
  // zero vector, the gradient norm collapses, and the earliest possible
  // suppression is the second occurrence. (Before the 16-byte CCTR alignment
  // the uncentered trajectory stored one more event first.)
  CT_EQ(suppressed_at, 2);
  // The gate stays shut: further repeats add nothing and stay invisible.
  for (int i = 0; i < 3; ++i) {
    ct::ProcResult posted = ctx.hook("post-tool", "text", payload);
    ctx.expect_ok(posted);
    CT_EQ(ct::trim(posted.out), std::string(""));
  }
  Db db = open_db(ctx);
  Row row = query(db.get(), "SELECT ingest_count, surprise FROM memories"
                            " WHERE key_text = 'zig build test'");
  CT_EQ(sqlite3_column_int(row.get(), 0), ingest_count);
  // The stored column keeps the first event's surprise (merges never rewrite
  // neural columns); it stays well above the noise edge.
  CT_GT(sqlite3_column_double(row.get(), 1), 0.15);
  Row total = query(db.get(), "SELECT count(*) FROM memories");
  CT_EQ(sqlite3_column_int(total.get(), 0), 1);
})

CT_TEST("posttool_brain.disabled_is_legacy", "posttool_brain", "3",
        "CROW_BRAIN=0 keeps the exact legacy post-tool path: no vectors, no"
        " surprise, no synapses, no pending file, unchanged envelope", {
  ctx.admin("diagnostics");
  const std::string command = "cargo build release";
  ct::ProcResult failed = ctx.hook("post-tool", "text",
                                   failure_payload(command, "error: rustc failed"),
                                   {{"CROW_BRAIN", "0"}});
  ctx.expect_ok(failed);
  CT_EQ(ct::trim(failed.out), std::string(""));

  Db db = open_db(ctx);
  Row memory = query(db.get(), "SELECT surprise, importance, key_vec, val_vec"
                               " FROM memories WHERE key_text ="
                               " 'cargo build release'");
  CT_EQ(sqlite3_column_double(memory.get(), 0), 1.0);
  CT_NEAR(sqlite3_column_double(memory.get(), 1), 0.3, 1e-9);
  CT_EQ(sqlite3_column_type(memory.get(), 2), SQLITE_NULL);
  CT_EQ(sqlite3_column_type(memory.get(), 3), SQLITE_NULL);

  Row syn = query(db.get(), "SELECT count(*) FROM synapses");
  CT_EQ(sqlite3_column_int(syn.get(), 0), 0);
  Row state = query(db.get(), "SELECT count(*) FROM register_state");
  CT_EQ(sqlite3_column_int(state.get(), 0), 0);
  CT_FALSE(ct::file_exists(ctx.home_file(".posttool_pending.json")));

  ct::ProcResult fixed = ctx.hook("post-tool", "text", success_payload(command),
                                  {{"CROW_BRAIN", "0"}});
  ctx.expect_ok(fixed);
  Row merged = query(db.get(), "SELECT count(*) FROM memories");
  CT_EQ(sqlite3_column_int(merged.get(), 0), 1);
  CT_FALSE(ct::file_exists(ctx.home_file(".posttool_pending.json")));

  ct::ProcResult claude = ctx.hook("post-tool", "claude",
                                   failure_payload(command, "error: rustc failed"),
                                   {{"CROW_BRAIN", "0"}});
  ctx.expect_ok(claude);
  CT_EQ(ct::trim(claude.out), std::string("{}"));
})

}  // namespace
