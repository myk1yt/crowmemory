// Tier 4 - stress and the fixed performance protocol.
//
// The protocol is frozen by the plan and must not be tuned at run time:
//   cold CLI  : 5 warmups, then 30 samples of a fresh `crow recall` process;
//               median < 25 ms, p95 < 40 ms.
//   warm      : 5 warmups, then 200 recalls inside ONE long-lived process
//               (the MCP stdio session, the only long-lived surface the
//               contract defines); p95 < 5 ms.
// Every raw sample is printed to the CTest log, so a miss can be diagnosed
// instead of argued about. There is no retry and no relaxed threshold.
//
// The performance banks are production neural (fix-list R3-C6): the vendored
// Model2Vec artifact is installed into the isolated perf home before the bank
// build, so both gates recall against the installed model over a bank whose
// rows carry real encoder vectors, Titans surprise state and register
// centroids - the same shape a production home holds.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "harness.hpp"

namespace {

using ct::json::Value;

std::string repeat(const std::string& unit, std::size_t times) {
  std::string out;
  out.reserve(unit.size() * times);
  for (std::size_t i = 0; i < times; ++i) out += unit;
  return out;
}

Value ingest_request(int id, const std::string& key, const std::string& value,
                     const std::string& reg, double polarity) {
  return ct::mcp_request(
      id, "tools/call",
      ct::obj({{"name", Value::string("crow_ingest")},
               {"arguments", ct::obj({{"key", Value::string(key)},
                                      {"value", Value::string(value)},
                                      {"register", Value::string(reg)},
                                      {"polarity", Value::number(polarity)}})}}));
}

// Builds a bank big enough that a re-tokenization or full-scan regression shows
// up in wall time, using one long-lived process (fast) instead of one process
// per row.
void build_bank(ct::Context& ctx, int rows) {
  std::vector<Value> reqs;
  reqs.reserve(static_cast<std::size_t>(rows));
  for (int i = 0; i < rows; ++i) {
    const std::string key = "warm bank row " + std::to_string(i);
    const std::string value = "sqlite wal daemon memory body topic " +
                              std::to_string(i % 23) + " entry " +
                              std::to_string(i);
    reqs.push_back(ingest_request(i + 1, key, value,
                                  (i % 2 == 0) ? "context" : "arch", 1.0));
  }
  ct::McpResult r = ct::mcp_roundtrip(ctx, reqs, {}, 300000);
  if (r.exit_code != 0) {
    CT_FAIL("bank build session exited " + std::to_string(r.exit_code) +
            " stderr=" + r.stderr_tail);
  }
  const long long total = ctx.admin("diagnostics").at("total_rows").as_int();
  CT_GE(total, static_cast<long long>(rows) / 2);
}

// -- installed-model performance gate (R3-C6) ---------------------------------
//
// Mirrors tier3_cross.cpp's install_vendored_model (the suite's authority for
// model-gated tests; it lives in that file's anonymous namespace, so the small
// copy-and-verify block is repeated here rather than shared). The three
// digests pin the real potion-base-8M release; the encoder ladder resolves
// <CROW_HOME>/models/potion-base-8M at open.
void install_perf_model(ct::Context& ctx) {
  static const struct {
    const char* name;
    const char* sha;
  } kFiles[] = {
      {"model.safetensors",
       "f65d0f325faadc1e121c319e2faa41170d3fa07d8c89abd48ca5358d9a223de2"},
      {"vocab.txt",
       "1394523a67ddd404a825428018c0582a6998bcfa044ecbcbf1f4d71adb94c61c"},
      {"config.json",
       "2a6ac0e9aaa356a68a5688070db78fc3a464fefe85d2f06a1905ce3718687553"},
  };
  const ct::fs::path src =
      ct::fs::path(CT_FIXTURE_DIR).parent_path().parent_path() / "models" /
      "potion-base-8M";
  const ct::fs::path dst = ctx.home_dir("models") / "potion-base-8M";
  for (const auto& file : kFiles) {
    const ct::fs::path in = src / file.name;
    CT_TRUE(ct::file_exists(in));
    const std::string bytes = ct::read_file(in);
    CT_EQ(ct::sha256_hex(bytes), std::string(file.sha));
    ct::write_file(dst / file.name, bytes);
    CT_EQ(ct::sha256_file(dst / file.name), std::string(file.sha));
  }
}

std::string perf_home_db_bytes(const ct::fs::path& home) {
  std::string bytes;
  for (const char* name : {"crow.db", "crow.db-wal"}) {
    std::string part;
    if (ct::read_file_ok(home / name, &part)) bytes += part;
  }
  return bytes;
}

std::uint32_t perf_rd_u32le(const std::string& s, std::size_t off) {
  const auto byte = [&](std::size_t i) -> std::uint32_t {
    return static_cast<unsigned char>(s[i]);
  };
  return byte(off) | (byte(off + 1) << 8) | (byte(off + 2) << 16) |
         (byte(off + 3) << 24);
}

float perf_rd_f32le(const std::string& s, std::size_t off) {
  const std::uint32_t bits = perf_rd_u32le(s, off);
  float value = 0.0f;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

// Distinct well-formed CVEC payloads in the bank, i.e. proof that the MCP
// ingest neural path stored real encoder vectors (same scanner shape as
// tier3_cross.cpp's distinct_vector_payloads).
std::vector<std::string> perf_vector_payloads(const std::string& bytes) {
  std::vector<std::string> payloads;
  constexpr std::size_t kHeader = 24;
  constexpr std::size_t kDim = 256;
  std::size_t pos = 0;
  while ((pos = bytes.find("CVEC", pos)) != std::string::npos) {
    if (pos + kHeader + kDim * sizeof(float) <= bytes.size() &&
        perf_rd_u32le(bytes, pos + 4) == 1 &&
        perf_rd_u32le(bytes, pos + 8) == kDim &&
        perf_rd_u32le(bytes, pos + 12) == 1) {
      const std::string payload =
          bytes.substr(pos + kHeader, kDim * sizeof(float));
      bool finite = true;
      double norm2 = 0.0;
      for (std::size_t i = 0; i < kDim; ++i) {
        const float v = perf_rd_f32le(payload, i * sizeof(float));
        if (!std::isfinite(v)) {
          finite = false;
          break;
        }
        norm2 += static_cast<double>(v) * v;
      }
      if (finite && norm2 > 0.0) payloads.push_back(payload);
    }
    pos += 4;
  }
  std::sort(payloads.begin(), payloads.end());
  payloads.erase(std::unique(payloads.begin(), payloads.end()),
                 payloads.end());
  return payloads;
}

// Builds the perf bank inside a session that has CROW_DEBUG on, then pins the
// two premises the frozen thresholds are claimed against: the installed model
// produced the vectors (a hash fallback would print its degradation line to
// stderr) and the bank really carries encoder vectors.
void build_perf_bank(ct::Context& ctx, int rows) {
  std::vector<Value> reqs;
  reqs.reserve(static_cast<std::size_t>(rows));
  for (int i = 0; i < rows; ++i) {
    const std::string key = "warm bank row " + std::to_string(i);
    const std::string value = "sqlite wal daemon memory body topic " +
                              std::to_string(i % 23) + " entry " +
                              std::to_string(i);
    reqs.push_back(ingest_request(i + 1, key, value,
                                  (i % 2 == 0) ? "context" : "arch", 1.0));
  }
  ct::McpResult r = ct::mcp_roundtrip(ctx, reqs, {{"CROW_DEBUG", "1"}}, 300000);
  if (r.exit_code != 0) {
    CT_FAIL("bank build session exited " + std::to_string(r.exit_code) +
            " stderr=" + r.stderr_tail);
  }
  // Installed-model gate: the encoder ladder must have resolved the real
  // artifact, not the hash projection.
  CT_NOT_CONTAINS(r.stderr_tail, "hash projection");
  const long long total = ctx.admin("diagnostics").at("total_rows").as_int();
  CT_GE(total, static_cast<long long>(rows) / 2);
  const std::vector<std::string> vectors =
      perf_vector_payloads(perf_home_db_bytes(ctx.home()));
  ctx.report("perf-bank vectors=" + std::to_string(vectors.size()) +
             " rows=" + std::to_string(total) + " stderr=\"" +
             ct::trim(r.stderr_tail) + "\"");
  CT_GE(vectors.size(), std::size_t(2));
}

// Reads one MCP response and returns the parsed hint array from crow_recall.
Value recall_over_session(ct::ChildSession& session, int id,
                          const std::string& query) {
  Value request = ct::mcp_request(
      id, "tools/call",
      ct::obj({{"name", Value::string("crow_recall")},
               {"arguments", ct::obj({{"query", Value::string(query)},
                                      {"top_k", Value::integer(3)}})}}));
  session.write_line(request.dump());
  std::string line;
  if (!session.read_line(&line, 60000)) {
    CT_FAIL("warm recall: no response for id " + std::to_string(id));
  }
  Value resp = ct::json::parse(line);
  if (resp.has("error")) {
    CT_FAIL("warm recall returned an error: " + resp.at("error").dump());
  }
  const Value& result = resp.at("result");
  if (result.at("isError").as_bool()) {
    CT_FAIL("warm recall raised a tool error: " +
            result.at("content")[0].at("text").as_string());
  }
  return ct::json::parse(result.at("content")[0].at("text").as_string());
}

// ------------------------------------------------------- cold CLI protocol

CT_TEST("tier4.perf.cold_cli_recall_budget", "tier4", "1",
        "cold recall: 5 warmups + 30 samples, median < 25 ms and p95 < 40 ms", {
          install_perf_model(ctx);
          build_perf_bank(ctx, 240);
          // Check the WAL the build left behind, the way the oracle settles it
          // before measuring: a backup create checkpoints first.
          ctx.expect_ok(ctx.crow(
              {"admin", "--action", "backup", "--args",
               ct::obj({{"action", Value::string("create")},
                        {"tag", Value::string("perf")}})
                   .dump()}));

          const std::vector<std::string> args = {
              "recall", "--query", "how do I run the test suite", "--top-k",
              "3", "--no-stats"};

          const int kWarmups = 5;
          for (int i = 0; i < kWarmups; ++i) {
            ct::ProcResult warm = ctx.crow(args);
            ctx.expect_ok(warm);
          }

          const int kSamples = 30;
          std::vector<double> samples;
          samples.reserve(kSamples);
          for (int i = 0; i < kSamples; ++i) {
            ct::ProcResult r = ctx.crow(args);
            ctx.expect_ok(r);
            Value hits = ctx.parse_stdout(r, "cold recall");
            CT_TRUE(hits.is_array());
            samples.push_back(r.elapsed_ms);
          }

          const double med = ct::median(samples);
          const double p95 = ct::percentile(samples, 0.95);
          ctx.report("cold-cli samples_ms=" + ct::format_samples(samples, 2));
          ctx.report("cold-cli median_ms=" + ct::fmt_num(med, 2) +
                     " p95_ms=" + ct::fmt_num(p95, 2) + " n=" +
                     std::to_string(samples.size()) +
                     " budget=median<25,p95<40");
          CT_LT(med, 25.0);
          CT_LT(p95, 40.0);
        })

// ------------------------------------------------------- warm session protocol

CT_TEST("tier4.perf.warm_inprocess_recall_budget", "tier4", "1",
        "200 recalls in one process: p95 < 5 ms", {
          install_perf_model(ctx);
          build_perf_bank(ctx, 240);
          auto session = ctx.mcp_session();
          // Handshake first: a server that needs initialize is the real shape.
          session->write_line(
              ct::mcp_request(1, "initialize",
                              ct::obj({{"protocolVersion",
                                        Value::string("2025-03-26")}}))
                  .dump());
          std::string hello;
          CT_TRUE(session->read_line(&hello, 60000));

          const std::string query = "sqlite wal daemon memory body";
          const int kWarmups = 5;
          for (int i = 0; i < kWarmups; ++i) {
            Value hints = recall_over_session(*session, 100 + i, query);
            CT_TRUE(hints.is_array());
          }

          const int kSamples = 200;
          std::vector<double> samples;
          samples.reserve(kSamples);
          for (int i = 0; i < kSamples; ++i) {
            const double started = ct::monotonic_ms();
            Value hints = recall_over_session(*session, 1000 + i, query);
            samples.push_back(ct::monotonic_ms() - started);
            if (!hints.is_array() || hints.size() == 0) {
              CT_FAIL("warm recall returned no hints at sample " +
                      std::to_string(i));
            }
          }
          session->close_stdin();
          int exit_code = -1;
          CT_TRUE(session->wait(60000, &exit_code));
          CT_EQ(exit_code, 0);

          const double p95 = ct::percentile(samples, 0.95);
          const double med = ct::median(samples);
          ctx.report("warm-session samples_ms=" +
                     ct::format_samples(samples, 3));
          ctx.report("warm-session median_ms=" + ct::fmt_num(med, 3) +
                     " p95_ms=" + ct::fmt_num(p95, 3) + " n=" +
                     std::to_string(samples.size()) + " budget=p95<5");
          CT_LT(p95, 5.0);
        })

// -------------------------------------------------------------------- stress

CT_TEST("tier4.stress.bank_overflow_evicts_by_clock", "tier4", "1",
        "a bank over MAX_BANK evicts the oldest rows once the clock advances", {
          const long long base = 1763000000LL;
          ctx.set_now(base);
          build_bank(ctx, 505);
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 505LL);

          // Two days later the earlier rows are outside the 1h grace shield,
          // so each further insert must evict instead of growing the bank.
          ctx.set_now(base + 2 * 86400);
          std::vector<Value> extra;
          for (int i = 0; i < 3; ++i) {
            extra.push_back(ingest_request(
                9000 + i, "late row " + std::to_string(i),
                "a late arrival forces eviction " + std::to_string(i), "context",
                1.0));
          }
          ct::McpResult r = ct::mcp_roundtrip(ctx, extra);
          CT_EQ(r.exit_code, 0);

          const long long total = ctx.admin("diagnostics").at("total_rows").as_int();
          ctx.report("bank-overflow total_rows=" + std::to_string(total) +
                     " max_bank=500");
          CT_LE(total, 500LL);

          // The bank is still healthy after eviction.
          Value hits = ctx.crow_json({"recall", "--query", "late arrival",
                                      "--top-k", "3"});
          CT_GE(hits.size(), std::size_t(1));
        })

CT_TEST("tier4.stress.wal_growth_is_bounded", "tier4", "1",
        "16 same-register events keep the WAL under 32 MiB", {
          ct::fs::path wal = ctx.home_file("crow.db-wal");
          std::vector<Value> reqs;
          for (int i = 0; i < 16; ++i) {
            reqs.push_back(ingest_request(
                i + 1, "wal row " + std::to_string(i),
                "wal growth probe body " + std::to_string(i), "context", 1.0));
          }
          ct::McpResult r = ct::mcp_roundtrip(ctx, reqs);
          CT_EQ(r.exit_code, 0);

          const std::uint64_t wal_bytes = ct::file_size(wal);
          ctx.report("wal-after-16-events bytes=" +
                     std::to_string(wal_bytes) +
                     " db_bytes=" +
                     std::to_string(ct::file_size(ctx.home_file("crow.db"))));
          CT_LE(wal_bytes, 32ULL * 1024 * 1024);

          // The bank is readable and consistent after the burst.
          Value diag = ctx.admin("diagnostics");
          CT_EQ(diag.at("total_rows").as_int(), 16LL);
          Value hits = ctx.crow_json(
              {"recall", "--query", "wal growth probe body", "--top-k", "3"});
          CT_GE(hits.size(), std::size_t(1));
        })

CT_TEST("tier4.stress.hostile_burst_keeps_server_serving", "tier4", "1",
        "three hostile frames are refused with -32700 and a null id while "
        "every ping is still answered",
        {
          std::vector<std::string> frames;
          frames.push_back("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}");
          frames.push_back("garbage {{{ not json");
          frames.push_back(
              "{\"jsonrpc\":\"2.0\",\"id\":2,\"params\":" + repeat("[", 100000) +
              repeat("]", 100000) + "}");
          // 9 MiB of padding pushes this ping past the 8 MiB frame budget,
          // so SEC-4 refuses it by size before the id is ever read.
          frames.push_back("{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"ping\"}" +
                           repeat(" ", 9 * 1024 * 1024));
          int id = 10;
          for (int i = 0; i < 50; ++i) {
            frames.push_back(ct::mcp_request(id++, "ping", Value()).dump());
          }
          // One ping after the burst: the final frame must not be
          // special-cased, the server has to still be serving at stdin EOF.
          frames.push_back(ct::mcp_request(id++, "ping", Value()).dump());
          ct::McpResult r = ct::mcp_roundtrip_raw(ctx, frames, {}, 240000);
          CT_EQ(r.exit_code, 0);

          // SEC-4: the garbage line, the 100k-deep frame and the 9 MiB frame
          // are each refused with -32700 and a null id (JSON-RPC 2.0 requires
          // a null id when the id is not detectable, and the size refusal
          // happens before parsing), so no id 2 or id 3 reply can exist. The
          // oversized frame is the one reported as "message too large".
          int null_id_errors = 0;
          int too_large = 0;
          for (const auto& resp : r.responses) {
            CT_EQ(resp.at("jsonrpc").as_string(), std::string("2.0"));
            if (!resp.has("error")) continue;
            CT_EQ(resp.at("error").at("code").as_int(), -32700LL);
            CT_TRUE(resp.at("id").is_null());
            ++null_id_errors;
            if (resp.at("error").at("message").as_string() ==
                "Parse error: message too large") {
              ++too_large;
            }
          }
          ctx.report("hostile-burst responses=" +
                     std::to_string(r.responses.size()) +
                     " null_id_errors=" + std::to_string(null_id_errors) +
                     " too_large=" + std::to_string(too_large));
          CT_EQ(null_id_errors, 3);
          CT_EQ(too_large, 1);

          // Every valid ping is still answered, before and after the burst,
          // each with the empty result object ping defines.
          CT_EQ(ct::mcp_by_id(r, 1).at("result").size(), std::size_t(0));
          for (int i = 0; i < 50; ++i) {
            CT_EQ(ct::mcp_by_id(r, 10 + i).at("result").size(), std::size_t(0));
          }
          CT_EQ(ct::mcp_by_id(r, 60).at("result").size(), std::size_t(0));
          // 1 opening ping + 3 refusals + 50 burst pings + 1 closing ping.
          CT_EQ(r.responses.size(), std::size_t(55));
        })

}  // namespace
