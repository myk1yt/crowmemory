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

constexpr std::size_t kDim = 256;
constexpr std::size_t kHeader = 20;
constexpr std::size_t kBias1 = kHeader + 4 * kDim * kDim;
constexpr std::size_t kTensorBytes = 4 * (2 * kDim * kDim + 2 * kDim);
constexpr std::size_t kStep = kHeader + 2 * kTensorBytes;
constexpr std::size_t kLastSurprise = kStep + 8;
constexpr std::size_t kTraceBias2 = kStep - 4 * kDim;
constexpr std::size_t kCvecHeader = 24;
constexpr char kKey[] = "compiler diagnostics for template deduction";
constexpr char kValue[] = "prefer a narrow type alias with a distinct identifier";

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

Bytes seed_state(ct::Context& ctx) {
  ctx.admin("diagnostics");
  Db db = open_db(ctx);
  // W1 = I, b1 = 0.5, W2 = b2 = 0. This yields salient surprise for the
  // first insert, but zero surprise if observation happens after its EMA.
  Bytes cmlp(kLastSurprise + 4, 0);
  put_u32(cmlp, 0, 0x504c4d43);  // CMLP
  put_u32(cmlp, 4, 1);
  for (std::size_t i = 0; i < 3; ++i) put_u32(cmlp, 8 + 4 * i, 256);
  for (std::size_t i = 0; i < kDim; ++i) {
    put_u32(cmlp, kHeader + 4 * (i * kDim + i), std::bit_cast<std::uint32_t>(1.0f));
    put_u32(cmlp, kBias1 + 4 * i, std::bit_cast<std::uint32_t>(0.5f));
  }
  Row insert = prepare(db.get(), "INSERT INTO register_state"
      " (register, dim, surprise_mlp, updated_at) VALUES ('style', 256, ?, 0)");
  CT_EQ(sqlite3_bind_blob(insert.get(), 1, cmlp.data(),
                         static_cast<int>(cmlp.size()), SQLITE_TRANSIENT), SQLITE_OK);
  CT_EQ(sqlite3_step(insert.get()), SQLITE_DONE);
  exec(db.get(), "CREATE TABLE titans_write_log (register TEXT);"
                 "CREATE TRIGGER log_titans AFTER UPDATE OF surprise_mlp ON register_state"
                 " BEGIN INSERT INTO titans_write_log VALUES (new.register); END;");
  return cmlp;
}

Bytes check_state(ct::Context& ctx, int count, int samples, std::uint64_t step) {
  Db db = open_db(ctx);
  Row log = query(db.get(), "SELECT count(*) FROM titans_write_log WHERE register = 'style'");
  CT_EQ(sqlite3_column_int(log.get(), 0), count);
  Row state = query(db.get(), "SELECT sample_count, surprise_mlp FROM register_state"
                              " WHERE register = 'style'");
  CT_EQ(sqlite3_column_int(state.get(), 0), samples);
  Bytes cmlp = blob(state.get(), 1);
  CT_EQ(cmlp.size(), kLastSurprise + 4);
  CT_EQ(read_le<std::uint32_t>(cmlp, 0), 0x504c4d43u);
  CT_EQ(read_le<std::uint32_t>(cmlp, 4), 1u);
  CT_EQ(read_le<std::uint64_t>(cmlp, kStep), step);
  return cmlp;
}

CT_TEST("titans_cli.surprise_and_normal_exit", "titans_cli", "3",
        "the real ingest scores the exact stored vectors before centering and flushes once", {
  seed_state(ctx);
  const auto out = ctx.ingest("style", kKey, kValue, {"--polarity", "0.75"});
  CT_EQ(out.at("status").as_string(), std::string("ingested"));
  CT_EQ(out.at("importance").as_number(), 1.25);

  const Bytes cmlp = check_state(ctx, 1, 1, 1);
  {
    Db db = open_db(ctx);
    Row memory = query(db.get(), "SELECT surprise, importance, key_vec, val_vec"
                                " FROM memories WHERE register = 'style'");
    const double surprise = sqlite3_column_double(memory.get(), 0);
    CT_EQ(sqlite3_column_double(memory.get(), 1), 1.25);
    CT_EQ(surprise, static_cast<double>(f32(cmlp, kLastSurprise)));
    const Bytes key = blob(memory.get(), 2);
    const Bytes val = blob(memory.get(), 3);
    CT_EQ(key.size(), kCvecHeader + 4 * kDim);
    CT_EQ(val.size(), kCvecHeader + 4 * kDim);

    // Independent reduction from the persisted CVEC payloads: W2 = 0 means
    // only dW2 = dout * h^T and db2 = dout contribute to the norm.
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
    CT_GE(surprise, 3.0);
    CT_LT(surprise, 10.0);
    // The product reduces 65,536 float32 gradient terms before the sqrt, so
    // the achievable agreement with a float64 reduction of the same inputs is
    // float32-relative, not a fixed 1e-5 absolute. This keeps the original
    // 1e-5 absolute floor and adds a 1e-5 relative term; a wrong model (loss
    // instead of ||grad||, a missing huber scale, or a skipped clip) misses by
    // percent, not by 1e-5.
    CT_NEAR(surprise, expected, 1e-5 * (1.0 + std::fabs(expected)));
    for (std::size_t i = 0; i < kDim; ++i) {
      const double v = f32(val, kCvecHeader + 4 * i);
      CT_NEAR(f32(cmlp, kTraceBias2 + 4 * i), 0.01 * v * huber_scale / expected, 1e-7);
    }
  }

  // A separate CLI process reloads step 1. Merge does not update the EMA.
  const auto merged = ctx.ingest("style", kKey, kValue, {"--polarity", "0.75"});
  CT_EQ(merged.at("status").as_string(), std::string("merged"));
  check_state(ctx, 2, 1, 2);
})

CT_TEST("titans_cli.disabled_is_legacy", "titans_cli", "3",
        "disabled CLI keeps legacy values and leaves existing Titans state alone", {
  const Bytes before = seed_state(ctx);
  const auto out = ctx.ingest("style", kKey, kValue, {"--polarity", "0.75"},
                              {{"CROW_BRAIN", "0"}});
  CT_EQ(out.at("status").as_string(), std::string("ingested"));
  CT_EQ(out.at("importance").as_number(), 0.75);
  CT_TRUE(check_state(ctx, 0, 0, 0) == before);

  Db db = open_db(ctx);
  Row memory = query(db.get(), "SELECT surprise, importance, key_vec, val_vec"
                              " FROM memories WHERE register = 'style'");
  CT_EQ(sqlite3_column_double(memory.get(), 0), 1.0);
  CT_EQ(sqlite3_column_double(memory.get(), 1), 0.75);
  CT_EQ(sqlite3_column_type(memory.get(), 2), SQLITE_NULL);
  CT_EQ(sqlite3_column_type(memory.get(), 3), SQLITE_NULL);
})

CT_TEST("titans_cli.unsuccessful_ingest_no_flush", "titans_cli", "3",
        "JSON rejection and a database insert failure leave pending Titans state unwritten", {
  const Bytes before = seed_state(ctx);
  const auto rejected = ctx.ingest("style", std::string(501, 'a'), kValue);
  CT_EQ(rejected.at("status").as_string(), std::string("rejected"));
  CT_EQ(rejected.at("reason").as_string(), std::string("key_too_long"));
  CT_TRUE(check_state(ctx, 0, 0, 0) == before);
  {
    Db db = open_db(ctx);
    exec(db.get(), "CREATE TRIGGER fail_ingest BEFORE INSERT ON memories"
                   " BEGIN SELECT RAISE(ABORT, 'test ingest failure'); END;");
  }
  const auto failed = ctx.crow({"ingest", "--register", "style", "--key", kKey,
                                "--value", kValue});
  ctx.expect_exit(failed, 1);
  CT_CONTAINS(ctx.parse_stdout(failed, "failed ingest").at("error").as_string(),
              "test ingest failure");
  CT_TRUE(check_state(ctx, 0, 0, 0) == before);
  Db db = open_db(ctx);
  Row count = query(db.get(), "SELECT count(*) FROM memories");
  CT_EQ(sqlite3_column_int(count.get(), 0), 0);
})

CT_TEST("titans_cli.cadence_one_write_per_process", "titans_cli", "3",
        "sixteen separate CLI ingests each checkpoint exactly once and the"
        " 16-event auto-checkpoint never fires from a one-shot process", {
  seed_state(ctx);
  for (int i = 0; i < 16; ++i) {
    const auto out = ctx.ingest("style", "cadence key " + std::to_string(i),
                                "cadence value " + std::to_string(i));
    CT_EQ(out.at("status").as_string(), std::string("ingested"));
  }
  // 16 trigger rows = 16 flushes = one write per process. A destructor write
  // or a double flush would give 32; a session that survived across processes
  // would trip kTitansCheckpointEvery inside observe and still leave the
  // count at 16 only if flush then wrote nothing, so step/sample_count pin
  // the per-process session and the EMA side independently.
  check_state(ctx, 16, 16, 16);
})

}  // namespace
