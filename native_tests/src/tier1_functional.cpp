// Tier 1 - functional contract, exercised through the public surfaces only.
//
// Every expectation here comes from the frozen v1.5.0 oracle: the Python
// CLI/DB/MCP/installer behaviour plus the binding decisions in the
// implementation plan. Nothing in this file may look at C++ source, and no
// test may read the repository's memory/ directory.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <sqlite3.h>

#include "harness.hpp"

namespace {

using ct::json::Value;

std::string sha256_text(const std::string& text) { return ct::sha256_hex(text); }

// -- online-centering observation (register_state CCTR blobs) ---------------
//
// register_state has no public read command, so the black-box window into it
// is the database file: a committed observation stores a self-describing
// centroid blob ("CCTR" magic, version, dim, sample count, 256 finite float32
// values - the layout documented in the brain contract). Scanning crow.db plus
// its WAL covers both checkpointed and not-yet-checkpointed pages; the same
// row can appear in both files, so callers assert on the maximum sample count
// rather than on the number of occurrences.

std::string home_db_bytes(const ct::fs::path& home) {
  std::string bytes;
  for (const char* name : {"crow.db", "crow.db-wal"}) {
    std::string part;
    if (ct::read_file_ok(home / name, &part)) bytes += part;
  }
  return bytes;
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

struct CentroidObservation {
  std::uint32_t samples = 0;
  double norm = 0.0;
};

std::vector<CentroidObservation> centroid_observations(
    const std::string& bytes) {
  std::vector<CentroidObservation> out;
  constexpr std::size_t kHeader = 16;   // magic + version + dim + count
  constexpr std::size_t kDim = 256;
  std::size_t pos = 0;
  while ((pos = bytes.find("CCTR", pos)) != std::string::npos) {
    if (pos + kHeader + kDim * sizeof(float) <= bytes.size() &&
        rd_u32le(bytes, pos + 4) == 1 && rd_u32le(bytes, pos + 8) == kDim) {
      CentroidObservation obs;
      obs.samples = rd_u32le(bytes, pos + 12);
      double norm2 = 0.0;
      bool finite = true;
      for (std::size_t i = 0; i < kDim; ++i) {
        const float v = rd_f32le(bytes, pos + kHeader + i * sizeof(float));
        if (!std::isfinite(v)) {
          finite = false;
          break;
        }
        norm2 += static_cast<double>(v) * v;
      }
      if (finite) {
        obs.norm = std::sqrt(norm2);
        out.push_back(obs);
      }
    }
    pos += 4;
  }
  return out;
}

std::uint32_t max_sample_count(const std::vector<CentroidObservation>& obs,
                               const char* what) {
  if (obs.empty()) {
    CT_FAIL(std::string("no valid register_state centroid blob found (") +
            what + ")");
  }
  std::uint32_t best = 0;
  for (const CentroidObservation& obs_item : obs) {
    best = std::max(best, obs_item.samples);
  }
  return best;
}

// -- MCP ingest neural path (fix-list R3-C3) ----------------------------------
//
// The vector/surprise columns and the Titans blob have no public read command,
// so - exactly like the CCTR scanner above and titans_cli.cpp in this binary -
// the black-box window into them is the test's own isolated crow.db, opened
// read-only through sqlite3.

struct McpNeuralRow {
  double surprise = 0.0;
  std::string key_vec;
  std::string val_vec;
};

McpNeuralRow mcp_neural_row(const ct::fs::path& db_path) {
  sqlite3* db = nullptr;
  CT_EQ(sqlite3_open_v2(ct::p2s(db_path).c_str(), &db, SQLITE_OPEN_READONLY,
                        nullptr),
        SQLITE_OK);
  sqlite3_stmt* stmt = nullptr;
  CT_EQ(sqlite3_prepare_v2(db,
                           "SELECT surprise, key_vec, val_vec FROM memories"
                           " ORDER BY id LIMIT 1",
                           -1, &stmt, nullptr),
        SQLITE_OK);
  CT_EQ(sqlite3_step(stmt), SQLITE_ROW);
  McpNeuralRow row;
  row.surprise = sqlite3_column_double(stmt, 0);
  const auto copy_blob = [&](int column, std::string* out) {
    if (sqlite3_column_type(stmt, column) != SQLITE_BLOB) return;
    const auto* bytes =
        static_cast<const char*>(sqlite3_column_blob(stmt, column));
    const int size = sqlite3_column_bytes(stmt, column);
    if (bytes != nullptr && size > 0) out->assign(bytes, bytes + size);
  };
  copy_blob(1, &row.key_vec);
  copy_blob(2, &row.val_vec);
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return row;
}

// The register_state row for `reg`: whether it exists, its EMA sample_count
// and the raw Titans CMLP blob (empty when the gate never persisted).
struct McpTitansState {
  bool present = false;
  long long sample_count = 0;
  std::string cmlp;
};

McpTitansState mcp_titans_state(const ct::fs::path& db_path,
                                const std::string& reg) {
  sqlite3* db = nullptr;
  CT_EQ(sqlite3_open_v2(ct::p2s(db_path).c_str(), &db, SQLITE_OPEN_READONLY,
                        nullptr),
        SQLITE_OK);
  sqlite3_stmt* stmt = nullptr;
  CT_EQ(sqlite3_prepare_v2(db,
                           "SELECT sample_count, surprise_mlp FROM register_state"
                           " WHERE register = ? LIMIT 1",
                           -1, &stmt, nullptr),
        SQLITE_OK);
  CT_EQ(sqlite3_bind_text(stmt, 1, reg.c_str(), -1, SQLITE_STATIC), SQLITE_OK);
  McpTitansState state;
  if (sqlite3_step(stmt) == SQLITE_ROW) {
    state.present = true;
    state.sample_count = sqlite3_column_int64(stmt, 0);
    if (sqlite3_column_type(stmt, 1) == SQLITE_BLOB) {
      const auto* bytes =
          static_cast<const char*>(sqlite3_column_blob(stmt, 1));
      const int size = sqlite3_column_bytes(stmt, 1);
      if (bytes != nullptr && size > 0) state.cmlp.assign(bytes, bytes + size);
    }
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return state;
}

// True when `blob` is a well-formed CVEC payload: magic, version 1, dim 256,
// f32 format, CRC present, and 256 finite floats with a non-zero norm.
bool mcp_valid_cvec(const std::string& blob, double* norm) {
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
std::uint64_t mcp_cmlp_step(const std::string& cmlp) {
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

// ---------------------------------------------------------------- CLI basics

CT_TEST("tier1.cli.version_reports_pinned_1_5_1", "tier1", "1",
        "crow --version prints the pinned 1.5.1 and nothing else", {
          ct::ProcResult r = ctx.crow({"--version"});
          ctx.expect_ok(r);
          const std::string out = ct::trim(r.out);
          CT_CONTAINS(out, "1.5.1");
          CT_NOT_CONTAINS(out, "\r");
          CT_NOT_CONTAINS(out, "\xEF\xBB\xBF");
          CT_FALSE(ct::contains(out, "\n"));
        })

CT_TEST("tier1.ingest.creates_row_and_reports_state", "tier1", "1",
        "ingest returns the documented payload and diagnostics agree", {
          Value res = ctx.ingest("style", "naming rule",
                                 "use snake_case for python names",
                                 {"--polarity", "1.25"});
          CT_EQ(res.at("status").as_string(), std::string("ingested"));
          CT_EQ(res.at("register").as_string(), std::string("style"));
          CT_NEAR(res.at("polarity_net").as_number(), 1.25, 1e-9);
          CT_NEAR(res.at("importance").as_number(), 1.25, 1e-9);
          CT_EQ(res.at("ingest_count").as_int(), 1LL);
          CT_GE(res.at("entry_uid").as_string().size(), std::size_t(8));

          Value diag = ctx.admin("diagnostics");
          CT_EQ(diag.at("total_rows").as_int(), 1LL);
          CT_EQ(diag.at("by_register").at("style").as_int(), 1LL);
          CT_GT(diag.at("db_size_bytes").as_int(), 0LL);
          ct::expect_path_equivalent(diag.at("db_path").as_string(),
                                     ctx.home_file("crow.db"), "db_path");
          ct::expect_path_equivalent(diag.at("home").as_string(), ctx.home(),
                                     "home");
        })

CT_TEST("tier1.ingest.merge_keeps_polarity_sign", "tier1", "1",
        "re-ingesting the same key merges with a SIGNED sum, not |pol|", {
          Value first = ctx.ingest("style", "naming rule", "prefer small files",
                                   {"--polarity", "1.0"});
          CT_NEAR(first.at("polarity_net").as_number(), 1.0, 1e-9);
          // style negative damping is 0.6, so -0.5 becomes -0.3.
          Value second = ctx.ingest("style", "naming rule", "prefer small files",
                                    {"--polarity", "-0.5"});
          CT_EQ(second.at("status").as_string(), std::string("merged"));
          CT_NEAR(second.at("polarity_net").as_number(), 0.7, 1e-9);
          CT_NEAR(second.at("importance").as_number(), 0.7, 1e-9);
          CT_EQ(second.at("ingest_count").as_int(), 2LL);
          CT_EQ(second.at("entry_uid").as_string(),
                first.at("entry_uid").as_string());
        })

CT_TEST("tier1.ingest.negative_damping_per_register", "tier1", "1",
        "negative polarity is damped per register (bug/life_avoid exempt)", {
          struct Case {
            const char* reg;
            const char* pol;
            double want;
          };
          static const Case kCases[] = {
              {"style", "-1.0", -0.6},     {"arch", "-2.0", -1.2},
              {"context", "-0.5", -0.3},   {"life_pref", "-1.0", -0.6},
              {"bug", "-1.0", -1.0},       {"life_avoid", "-1.5", -1.5},
          };
          int i = 0;
          for (const auto& c : kCases) {
            const std::string key = "dampen probe " + std::to_string(i++);
            Value res = ctx.ingest(c.reg, key, "a distinctive lesson body",
                                   {"--polarity", c.pol});
            CT_NEAR(res.at("polarity_net").as_number(), c.want, 1e-9);
          }
        })

CT_TEST("tier1.ingest.exit_code_polarity_mapping", "tier1", "1",
        "exit_code maps to 1.5/0.5/-1.0/-0.5 and explicit polarity wins", {
          struct Case {
            const char* key;
            std::vector<std::string> extra;
            double want;
          };
          const std::vector<Case> cases = {
              {"build ok", {"--exit-code", "0"}, 1.5},
              {"build failed", {"--exit-code", "1"}, -1.0},
              // Distinct tokens: the T3 negative-lesson exemption keeps the
              // earlier -1.0 bug row 'active', so a key that shares its tokens
              // ("build failed edited", cosine 0.91 over the identical value)
              // correctly arrives as a signed merge instead of a fresh -0.5
              // row. The rung itself is asserted, not the row count.
              {"빌드 실패 수정됨", {"--exit-code", "1", "--user-edited"}, -0.5},
              {"explicit wins", {"--polarity", "2.5", "--exit-code", "1"}, 2.0},
          };
          for (const auto& c : cases) {
            Value res = ctx.ingest("bug", c.key, "compile step outcome",
                                   c.extra);
            CT_NEAR(res.at("polarity_net").as_number(), c.want, 1e-9);
          }

          // The edited-success rung is 0.5, but it is only observable on text
          // that cannot merge. The oracle's semantic upsert fires at token
          // cosine >= 0.90 for the same polarity sign
          // (core/crow_db.py::ingest -> UPSERT_COSINE), and "build ok edited"
          // against the sibling "build ok" row scores 0.9129 over the identical
          // value, so that rung arrives as a signed merge: 1.5 + 0.5 == 2.0
          // with ingest_count 2. Proving the rung therefore needs a row whose
          // tokens cannot reach the threshold.
          Value edited = ctx.ingest("bug", "korean hangul rung",
                                    "한글 메모리는 유에프 팔 로 저장된다",
                                    {"--exit-code", "0", "--user-edited"});
          CT_EQ(edited.at("status").as_string(), std::string("ingested"));
          CT_NEAR(edited.at("polarity_net").as_number(), 0.5, 1e-9);

          // And the merge itself is pinned, because it is the oracle's own
          // answer for the colliding pair: signed sum, no abs().
          Value merged = ctx.ingest("bug", "build ok edited",
                                    "compile step outcome",
                                    {"--exit-code", "0", "--user-edited"});
          CT_EQ(merged.at("status").as_string(), std::string("merged"));
          CT_NEAR(merged.at("polarity_net").as_number(), 2.0, 1e-9);
          CT_EQ(merged.at("ingest_count").as_int(), 2LL);
        })

CT_TEST("tier1.ingest.polarity_clamped_to_band", "tier1", "1",
        "explicit polarity is clamped into [-2.0, 2.0]", {
          Value hi = ctx.ingest("bug", "band high", "text body here",
                                {"--polarity", "9.0"});
          CT_NEAR(hi.at("polarity_net").as_number(), 2.0, 1e-9);
          Value lo = ctx.ingest("bug", "band low", "text body here",
                                {"--polarity", "-9.0"});
          CT_NEAR(lo.at("polarity_net").as_number(), -2.0, 1e-9);
          CT_NEAR(lo.at("importance").as_number(), 2.0, 1e-9);
        })

CT_TEST("tier1.ingest.register_state_centroid_persisted", "tier1", "1",
        "a successful ingest writes a persistent register_state EMA centroid",
        {
          // Control: the schema exists in a fresh home, but no observation
          // has been made, so no centroid blob exists anywhere.
          (void)ctx.admin("diagnostics");
          CT_TRUE(centroid_observations(home_db_bytes(ctx.home())).empty());

          Value first = ctx.ingest("style", "index maintenance note",
                                   "btree indexes speed up point lookups",
                                   {"--polarity", "1.0"});
          CT_EQ(first.at("status").as_string(), std::string("ingested"));
          CT_EQ(max_sample_count(centroid_observations(
                          home_db_bytes(ctx.home())),
                      "after the first ingest"),
                1u);

          // A second insert in the same register must advance the EMA
          // observation: sample_count ratchets 1 -> 2 (the two texts share no
          // tokens, so they insert instead of merging).
          Value second = ctx.ingest("style", "korean encoding check",
                                    "한글 메모리가 깨지지 않는다",
                                    {"--polarity", "1.0"});
          CT_EQ(second.at("status").as_string(), std::string("ingested"));
          const std::vector<CentroidObservation> after_second =
              centroid_observations(home_db_bytes(ctx.home()));
          CT_EQ(max_sample_count(after_second, "after the second ingest"), 2u);

          // The stored centroid is a real vector, not an all-zero placeholder.
          double best_norm = 0.0;
          for (const CentroidObservation& obs : after_second) {
            best_norm = std::max(best_norm, obs.norm);
          }
          CT_GT(best_norm, 0.0);

          // Persistence: a brand-new process opens the same home and the
          // observation is still there with its final sample count.
          (void)ctx.admin("diagnostics");
          CT_EQ(max_sample_count(centroid_observations(home_db_bytes(
                             ctx.home())),
                      "after a fresh process reopened the home"),
                2u);

          // Both ingests really inserted (two rows, no silent merge).
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 2LL);
        })

// ------------------------------------------------------------------- recall

CT_TEST("tier1.recall.hint_shape_and_confidence", "tier1", "1",
        "hint rows carry exactly the 8 public fields and the oracle formulas",
        {
          ctx.ingest("style", "naming", "use snake_case for python names",
                     {"--polarity", "1.0"});
          Value hits = ctx.crow_json(
              {"recall", "--query", "python naming snake_case", "--top-k", "1"});
          CT_TRUE(hits.is_array());
          CT_EQ(hits.size(), std::size_t(1));
          const Value& h = hits[0];
          std::vector<std::string> keys = h.keys();
          std::sort(keys.begin(), keys.end());
          const std::vector<std::string> want = {
              "confidence", "entry_uid", "key",   "project",
              "register",   "similarity", "stance", "value"};
          CT_EQ(keys.size(), want.size());
          for (std::size_t i = 0; i < want.size(); ++i) CT_EQ(keys[i], want[i]);
          CT_EQ(h.at("key").as_string(), std::string("naming"));
          CT_EQ(h.at("register").as_string(), std::string("style"));
          CT_EQ(h.at("stance").as_string(), std::string("use"));
          CT_GE(h.at("similarity").as_number(), 0.35);
          CT_LE(h.at("similarity").as_number(), 1.0);
          // confidence = sim * min(1, 0.75 + 0.25*min(ingest_count,4)/4)
          const double sim = h.at("similarity").as_number();
          const double conf = h.at("confidence").as_number();
          CT_LE(conf, sim + 1e-6);
          CT_NEAR(conf, sim * 0.8125, 1e-3);
        })

CT_TEST("tier1.recall.exact_text_scores_one", "tier1", "1",
        "a query equal to the stored key+value scores ~1.0", {
          ctx.ingest("context", "alpha beta gamma", "delta epsilon",
                     {"--polarity", "1.0"});
          Value hits = ctx.crow_json({"recall", "--query",
                                      "alpha beta gamma delta epsilon",
                                      "--top-k", "1"});
          CT_EQ(hits.size(), std::size_t(1));
          CT_GT(hits[0].at("similarity").as_number(), 0.99);
        })

CT_TEST("tier1.recall.negative_row_uses_avoid_stance", "tier1", "1",
        "a negative memory is retrievable and renders as AVOID", {
          ctx.ingest("life_avoid", "never force push",
                     "never git push force to main",
                     {"--polarity", "-1.5"});
          Value hits =
              ctx.crow_json({"recall", "--query", "how do I push to main",
                             "--top-k", "1"});
          CT_EQ(hits.size(), std::size_t(1));
          CT_EQ(hits[0].at("stance").as_string(), std::string("avoid"));

          ct::ProcResult block =
              ctx.crow({"recall", "--query", "how do I push to main",
                        "--format", "bias_block", "--top-k", "1"});
          ctx.expect_ok(block);
          Value parsed = ctx.parse_stdout(block, "recall --format bias_block");
          CT_TRUE(parsed.is_string());
          CT_CONTAINS(parsed.as_string(), "[life_avoid:AVOID] AVOID:");
        })

CT_TEST("tier1.recall.korean_utf8_roundtrip", "tier1", "1",
        "Korean text survives ingest -> recall byte-identically", {
          const std::string key = "한국어 메모";
          const std::string value = "훅 출력이 깨지면 안 된다";
          ctx.ingest("context", key, value, {"--polarity", "1.0"});
          ct::ProcResult r = ctx.crow(
              {"recall", "--query", "훅 출력이 깨지면 안 된다", "--top-k", "1"});
          ctx.expect_ok(r);
          CT_NOT_CONTAINS(r.out, "\xEF\xBF\xBD");  // no U+FFFD replacement char
          Value hits = ctx.parse_stdout(r, "korean recall");
          CT_EQ(hits.size(), std::size_t(1));
          CT_EQ(hits[0].at("key").as_string(), key);
          CT_EQ(hits[0].at("value").as_string(), value);
        })

CT_TEST("tier1.recall.bias_block_two_tier_structure", "tier1", "1",
        "recall --format bias_block returns joined tier-2 lines, no header", {
          ctx.ingest("arch", "core arch", "SQLite WAL replaces the daemon",
                     {"--polarity", "1.0"});
          ctx.ingest("life_avoid", "avoid push", "never force push main",
                     {"--polarity", "-1.5"});
          ctx.ingest("context", "task", "run pytest before release",
                     {"--polarity", "1.0"});
          // A query that really scores against two of the three rows, so the
          // line list is proven multi-line rather than accidentally single.
          Value block = ctx.crow_json({"recall", "--query",
                                       "sqlite wal pytest force push main daemon",
                                       "--format", "bias_block", "--top-k", "5"});
          CT_TRUE(block.is_string());
          const std::string& text = block.as_string();

          // Oracle: CrowDB.recall(fmt="bias_block") joins _format_bias_line()
          // over the scored rows and adds NO header and NO framing line
          // (core/crow_db.py:544-546). The 2-tier "[User Bias -- Crow Memory]"
          // document belongs to CrowDB.bias_block(), which only the hooks call.
          CT_FALSE(text.empty());
          CT_NOT_CONTAINS(text, "[User Bias -- Crow Memory]");
          CT_NOT_CONTAINS(text, "[Reference data from past sessions");
          CT_NOT_CONTAINS(text, "[Core Principles]");
          CT_NOT_CONTAINS(text, "[Avoid / Past Failures]");
          CT_NOT_CONTAINS(text, "[Task Recall]");

          // Every line is exactly one "- [reg] value" (or AVOID) bullet: the
          // recall surface never emits section headings or blank lines.
          const std::vector<std::string> lines = ct::split_lines(text);
          CT_GT(lines.size(), std::size_t(0));
          for (const auto& line : lines) {
            CT_STARTS_WITH(line, "- [");
            CT_TRUE(ct::contains(line, "] "));
            CT_FALSE(ct::contains(line, "\r"));
          }
          // The negative row renders through the AVOID stance spelling.
          CT_CONTAINS(text, "[life_avoid:AVOID] AVOID:");

          // The query really matched the arch row, so the line list is not
          // accidentally empty: similarity ordering put it inside top-k.
          CT_CONTAINS(text, "[arch]");
        })

CT_TEST("tier1.recall.bias_block_empty_without_tier1", "tier1", "1",
        "no tier-1 rows and no query means an empty bias block", {
          ctx.ingest("context", "ctx only", "some context note",
                     {"--polarity", "1.0"});
          Value block =
              ctx.crow_json({"recall", "--query", "", "--format", "bias_block"});
          CT_TRUE(block.is_string());
          CT_EQ(block.as_string(), std::string(""));
        })

CT_TEST("tier1.recall.project_boost_and_strict_filter", "tier1", "1",
        "same-project rows are boosted, strict_project filters cross-project", {
          ctx.ingest("arch", "wal note a",
                     "sqlite wal daemonless architecture notes alpha",
                     {"--polarity", "1.0", "--project", "Crow Memory"});
          ctx.ingest("arch", "wal note b",
                     "sqlite wal daemonless architecture notes beta checklist",
                     {"--polarity", "1.0", "--project", "zoochat"});
          Value hits = ctx.crow_json(
              {"recall", "--query", "sqlite wal daemonless architecture",
               "--top-k", "5", "--project", "Crow Memory"});
          CT_GE(hits.size(), std::size_t(2));
          CT_EQ(hits[0].at("project").as_string(), std::string("crow-memory"));

          Value strict = ctx.crow_json(
              {"recall", "--query", "sqlite wal daemonless architecture",
               "--top-k", "5", "--project", "Crow Memory", "--strict-project"});
          for (std::size_t i = 0; i < strict.size(); ++i) {
            const Value& p = strict[i].at("project");
            CT_TRUE(p.is_null() || p.as_string() == "crow-memory");
          }
          CT_EQ(strict.size(), std::size_t(1));
        })

// -------------------------------------------------------------------- admin

CT_TEST("tier1.admin.prompt_append_and_token_approve", "tier1", "1",
        "append lands quarantined as [model]; approve needs the human token", {
          ct::fs::path prompt = ctx.home_file("system_prompt.md");
          Value appended = ctx.admin(
              "prompt", ct::obj({{"action", Value::string("append")},
                                 {"rule", Value::string("prefer small functions")}}));
          CT_TRUE(appended.at("pending").as_bool());
          CT_CONTAINS(appended.at("appended").as_string(), "[model]");
          CT_TRUE(ct::file_exists(prompt));
          CT_CONTAINS(ct::read_file(prompt), "prefer small functions");
          CT_CONTAINS(ct::read_file(prompt), "[model]");

          // Without CROW_ADMIN_TOKEN in the child environment the gate refuses.
          ct::ProcResult refused = ctx.crow(
              {"admin", "--action", "prompt", "--args",
               ct::obj({{"action", Value::string("approve")},
                        {"match", Value::string("small functions")}}).dump()});
          ctx.expect_exit(refused, 1);
          Value err = ctx.parse_stdout(refused, "prompt approve (no token)");
          CT_EQ(err.at("status").as_string(), std::string("error"));
          CT_CONTAINS(err.at("error").as_string(), "CROW_ADMIN_TOKEN");

          const std::string token = "tier1-human-token";
          Value ok = ctx.admin(
              "prompt",
              ct::obj({{"action", Value::string("approve")},
                       {"match", Value::string("small functions")},
                       {"token", Value::string(token)}}),
              {{"CROW_ADMIN_TOKEN", token}});
          CT_NOT_CONTAINS(ok.at("approved").as_string(), "[model]");
          CT_CONTAINS(ok.at("approved").as_string(), "prefer small functions");

          const std::string audit = ct::read_file(ctx.home_file("admin_audit.log"));
          CT_CONTAINS(audit, "prompt.append");
          CT_CONTAINS(audit, "prompt.approve");
          CT_CONTAINS(audit, "actor=token-match");
          CT_NOT_CONTAINS(audit, token);  // the token itself is never logged
        })

CT_TEST("tier1.admin.backup_create_list_recover", "tier1", "1",
        "backup create/list/recover round-trips the bank", {
          ctx.ingest("arch", "row one", "sqlite wal replaces the daemon",
                     {"--polarity", "1.0"});
          ctx.ingest("style", "row two", "prefer small pure functions",
                     {"--polarity", "1.0"});
          Value created = ctx.admin(
              "backup", ct::obj({{"action", Value::string("create")},
                                 {"tag", Value::string("tier1")}}));
          CT_EQ(created.at("status").as_string(), std::string("created"));
          CT_GE(created.at("files").size(), std::size_t(1));
          const std::string backup_path = created.at("files")[0].as_string();
          CT_TRUE(ct::file_exists(ct::path_from_utf8(backup_path)));
          CT_GT(ct::file_size(ct::path_from_utf8(backup_path)), 0ULL);
          CT_CONTAINS(backup_path, "backups");

          ctx.ingest("bug", "row three", "a third row appears after the backup",
                     {"--polarity", "1.0"});
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 3LL);

          Value listed = ctx.admin(
              "backup", ct::obj({{"action", Value::string("list")}}));
          bool found = false;
          for (std::size_t i = 0; i < listed.at("files").size(); ++i) {
            if (ct::contains(listed.at("files")[i].as_string(),
                             ct::path_to_utf8(ct::path_from_utf8(backup_path)
                                                  .filename()))) {
              found = true;
            }
          }
          CT_TRUE(found);

          Value recovered = ctx.admin(
              "backup", ct::obj({{"action", Value::string("recover")},
                                 {"src", Value::string(backup_path)},
                                 {"token", Value::string("tier1-recover-token")}}),
              {{"CROW_ADMIN_TOKEN", "tier1-recover-token"}});
          CT_EQ(recovered.at("status").as_string(), std::string("recovered"));
          CT_TRUE(recovered.at("guard").is_string());
          CT_TRUE(ct::file_exists(
              ct::path_from_utf8(recovered.at("guard").as_string())));
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 2LL);
        })

CT_TEST("tier1.admin.recover_heal_all_or_nothing", "tier1", "1",
        "a mid-heal DDL failure rolls back the whole heal: no half-added "
        "columns or tables survive a failed backup recover (R4-S12)", {
          // Hostile but valid source: it passes validate_recover_source
          // (memories carries the five loader columns) yet makes the heal's
          // guarded CREATE INDEX fail, because SQLite shares one schema
          // namespace between index and view names. Without the healing
          // transaction, the four ALTERs that run first would persist as a
          // half-healed bank.
          const ct::fs::path backups_dir = ctx.home_file("backups");
          ct::fs::create_directories(backups_dir);
          const ct::fs::path trap = backups_dir / "heal_trap.db";
          const std::string trap_utf8 = ct::p2s(trap);
          {
            sqlite3* raw = nullptr;
            CT_EQ(sqlite3_open(trap_utf8.c_str(), &raw), SQLITE_OK);
            std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw,
                                                                 sqlite3_close);
            char* errmsg = nullptr;
            const char* kTrapSchema =
                "CREATE TABLE memories ("
                "id INTEGER PRIMARY KEY AUTOINCREMENT,"
                "entry_uid TEXT NOT NULL UNIQUE,"
                "register TEXT NOT NULL,"
                "key_text TEXT NOT NULL,"
                "value_text TEXT NOT NULL,"
                "polarity_net REAL NOT NULL);"
                "INSERT INTO memories (entry_uid, register, key_text,"
                " value_text, polarity_net)"
                " VALUES ('trap-uid', 'context', 'trap key', 'trap body',"
                " 1.0);"
                "CREATE VIEW idx_memories_register_status AS SELECT 1;";
            CT_EQ(sqlite3_exec(db.get(), kTrapSchema, nullptr, nullptr,
                               &errmsg),
                  SQLITE_OK);
            sqlite3_free(errmsg);
          }

          const std::string token = "tier1-heal-token";
          ct::ProcResult failed =
              ctx.crow({"admin", "--action", "backup", "--args",
                        ct::obj({{"action", Value::string("recover")},
                                 {"src", Value::string(trap_utf8)},
                                 {"token", Value::string(token)}})
                            .dump()},
                       {}, {{"CROW_ADMIN_TOKEN", token}});
          // Fail-closed: the error is reported, exit 1, never a silent
          // half-healed "recovered".
          ctx.expect_exit(failed, 1);
          CT_CONTAINS(ctx.parse_stdout(failed, "heal failure")
                          .at("error")
                          .as_string(),
                      "idx_memories_register_status");

          // The page-level restore itself cannot be transactional, but
          // every heal statement must roll back together: the four ALTERs,
          // the five CREATE TABLEs and the FTS rebuild leave no trace.
          sqlite3* live_raw = nullptr;
          CT_EQ(sqlite3_open(ct::p2s(ctx.home_file("crow.db")).c_str(),
                             &live_raw),
                SQLITE_OK);
          std::unique_ptr<sqlite3, decltype(&sqlite3_close)> live(
              live_raw, sqlite3_close);
          const auto live_int = [&](const char* sql) -> std::int64_t {
            sqlite3_stmt* stmt = nullptr;
            CT_EQ(sqlite3_prepare_v2(live.get(), sql, -1, &stmt, nullptr),
                  SQLITE_OK);
            std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> held(
                stmt, sqlite3_finalize);
            CT_EQ(sqlite3_step(held.get()), SQLITE_ROW);
            return sqlite3_column_int64(held.get(), 0);
          };
          CT_EQ(live_int("SELECT COUNT(*) FROM sqlite_master WHERE name IN "
                         "('memories_fts','entry_evolve_hits','synapses',"
                         "'register_state','brain_meta')"),
                0LL);
          CT_EQ(live_int("SELECT COUNT(*) FROM sqlite_master WHERE "
                         "type='view' AND name='idx_memories_register_status'"),
                1LL);
          CT_EQ(live_int("SELECT COUNT(*) FROM "
                         "pragma_table_info('memories') WHERE name IN "
                         "('tokens','key_vec','val_vec','surprise')"),
                0LL);
          ctx.report("mid-heal CREATE INDEX failure: recover exits 1 and the "
                     "bank keeps exactly the restored schema, no half-heal");
        })

CT_TEST("tier1.admin.delete_then_purge_gate", "tier1", "1",
        "delete removes one row; purge of active rows needs confirm+token", {
          ctx.ingest("arch", "poisoned entry", "hostile text here",
                     {"--polarity", "2.0"});
          Value deleted = ctx.admin(
              "delete", ct::obj({{"register", Value::string("arch")},
                                 {"key_text", Value::string("poisoned entry")}}));
          CT_EQ(deleted.at("status").as_string(), std::string("deleted"));
          CT_EQ(deleted.at("key").as_string(), std::string("poisoned entry"));
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 0LL);

          ctx.ingest("arch", "row to purge", "another hostile text",
                     {"--polarity", "1.0"});
          ct::ProcResult refused = ctx.crow(
              {"admin", "--action", "purge", "--args",
               ct::obj({{"only_status", Value::string("active")}}).dump()});
          ctx.expect_exit(refused, 1);
          CT_CONTAINS(
              ctx.parse_stdout(refused, "purge without confirm")
                  .at("error")
                  .as_string(),
              "confirm_all");

          const std::string token = "tier1-purge-token";
          Value purged = ctx.admin(
              "purge",
              ct::obj({{"only_status", Value::string("active")},
                       {"confirm_all", Value::boolean(true)},
                       {"token", Value::string(token)}}),
              {{"CROW_ADMIN_TOKEN", token}});
          CT_EQ(purged.at("status").as_string(), std::string("purged"));
          CT_GE(purged.at("removed").as_int(), 1LL);
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 0LL);
        })

CT_TEST("tier1.admin.project_info_and_evolve_shape", "tier1", "1",
        "project_info slugs a name; evolve keeps its documented shape", {
          Value created = ctx.admin(
              "project_info",
              ct::obj({{"action", Value::string("create")},
                       {"project_name", Value::string("Crow Memory")}}));
          CT_EQ(created.at("status").as_string(), std::string("ok"));
          CT_EQ(created.at("project").as_string(), std::string("crow-memory"));

          Value evolve = ctx.admin("evolve");
          CT_TRUE(evolve.at("candidates").is_array());
          CT_EQ(evolve.at("threshold_hits").as_int(), 3LL);
          CT_NEAR(evolve.at("threshold_avg_sim").as_number(), 0.55, 1e-9);
        })

// -- R4-S7: the audit ledger is one append-mode write per event, never a ------
//    whole-file read-modify-write, so concurrent writers cannot lose rows ----

namespace {

bool is_hex_digest(const std::string& text) {
  if (text.size() != 40) return false;
  for (char c : text) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

// Owner-only mode claim for a freshly created audit ledger. The preprocessor
// branch lives out here because CT_TEST bodies are macro arguments.
bool ledger_is_owner_only(const ct::fs::path& path) {
  const auto perms = ct::fs::status(path).permissions();
#ifdef _WIN32
  // Windows has no POSIX mode bits and the platform layer sets no ACL, so
  // the pin there is only "the owner may still write".
  return (perms & ct::fs::perms::owner_write) != ct::fs::perms::none;
#else
  return (perms & (ct::fs::perms::owner_all | ct::fs::perms::group_all |
                   ct::fs::perms::others_all)) ==
         (ct::fs::perms::owner_read | ct::fs::perms::owner_write);
#endif
}

}  // namespace

CT_TEST("tier1.admin.audit_concurrent_writers_no_lost_lines", "tier1", "1",
        "eight concurrent admin writers leave eight intact one-line ledger "
        "rows on a fresh owner-only file (R4-S7)", {
          // Each writer deletes its own row, so the storm only contends on the
          // database (5 s busy timeout) and on the ledger append itself, never
          // on the unrelated system_prompt.md rewrite of the prompt surface.
          // Ingest writes no audit line, so the ledger is still missing when
          // the storm lands and the fresh-file create path runs under
          // contention too.
          for (int i = 0; i < 8; ++i) {
            ctx.ingest("context", "audit storm row " + std::to_string(i),
                       "row body " + std::to_string(i), {"--polarity", "1.0"});
          }

          constexpr int kWriters = 8;
          std::vector<ct::ProcResult> results(kWriters);
          std::vector<std::thread> threads;
          for (int i = 0; i < kWriters; ++i) {
            threads.emplace_back([&results, &ctx, i] {
              try {
                results[static_cast<std::size_t>(i)] = ctx.crow(
                    {"admin", "--action", "delete", "--args",
                     ct::obj({{"register", Value::string("context")},
                              {"key_text", Value::string("audit storm row " +
                                                         std::to_string(i))}})
                         .dump()});
              } catch (const std::exception& e) {
                results[static_cast<std::size_t>(i)].err =
                    std::string("exception: ") + e.what();
              } catch (...) {
                results[static_cast<std::size_t>(i)].err = "unknown exception";
              }
            });
          }
          for (auto& t : threads) t.join();
          int failures = 0;
          for (const ct::ProcResult& r : results) {
            if (r.exit_code != 0 || r.timed_out || !r.err.empty()) {
              ctx.report("storm writer failed: " + r.display + " exit " +
                         std::to_string(r.exit_code) + " err=" + r.err +
                         " out=" + r.out);
              ++failures;
              continue;
            }
            Value out = ctx.parse_stdout(r, "concurrent delete");
            if (out.at("status").as_string() != "deleted") {
              ctx.report("storm writer did not delete: " + r.out);
              ++failures;
            }
          }
          CT_EQ(failures, 0);

          // No lost lines and no torn rows: exactly one intact event per line.
          const std::string audit = ct::read_file(ctx.home_file("admin_audit.log"));
          const std::vector<std::string> lines = ct::split_lines(audit);
          CT_EQ(lines.size(), std::size_t(kWriters));
          CT_TRUE(ct::ends_with(audit, "\n"));
          std::vector<std::string> digests;
          for (const std::string& line : lines) {
            CT_CONTAINS(line, " delete ");
            const std::size_t space = line.rfind(' ');
            CT_TRUE(space != std::string::npos);
            const std::string digest = line.substr(space + 1);
            CT_TRUE(is_hex_digest(digest));
            digests.push_back(digest);
          }
          // Eight distinct event digests: every writer's row landed exactly
          // once, so the append cannot overwrite a concurrent writer's row
          // the way the old whole-file rewrite did.
          std::sort(digests.begin(), digests.end());
          CT_EQ(std::unique(digests.begin(), digests.end()) - digests.begin(),
                static_cast<std::ptrdiff_t>(kWriters));

          // A freshly created ledger is owner-only (the 0600 mode the
          // replaced atomic_write_text path created it with).
          CT_TRUE(ledger_is_owner_only(ctx.home_file("admin_audit.log")));
        })

CT_TEST("tier1.admin.audit_write_failure_never_blocks_operation", "tier1", "1",
        "an unwritable admin_audit.log fails the audit silently and the "
        "gated operation still succeeds (R4-S7)", {
          // A directory occupies the ledger name, so the append open fails on
          // every platform. Best-effort by contract: the audit must never
          // block or fail the operation that triggered it.
          ct::fs::create_directories(ctx.home_file("admin_audit.log"));
          Value appended = ctx.admin(
              "prompt", ct::obj({{"action", Value::string("append")},
                                 {"rule", Value::string("audited anyway")}}));
          CT_TRUE(appended.at("pending").as_bool());
          CT_CONTAINS(appended.at("appended").as_string(), "audited anyway");
          CT_CONTAINS(ct::read_file(ctx.home_file("system_prompt.md")),
                      "audited anyway");
          CT_TRUE(ct::dir_exists(ctx.home_file("admin_audit.log")));
        })

CT_TEST("tier1.admin.audit_one_event_per_line_after_hand_edit", "tier1", "1",
        "a hand-edited ledger without a trailing newline never swallows the "
        "next event into the previous row (R4-S7)", {
          const std::string hand_edited =
              "2020-01-01T00:00:00 old.action "
              "0123456789abcdef0123456789abcdef01234567";  // no trailing \n
          ct::write_file(ctx.home_file("admin_audit.log"), hand_edited);

          ctx.admin("prompt", ct::obj({{"action", Value::string("append")},
                                       {"rule", Value::string("first event")}}));
          ctx.admin("prompt", ct::obj({{"action", Value::string("append")},
                                       {"rule", Value::string("second event")}}));

          const std::string audit = ct::read_file(ctx.home_file("admin_audit.log"));
          const std::vector<std::string> lines = ct::split_lines(audit);
          CT_EQ(lines.size(), std::size_t(3));
          CT_EQ(lines[0], hand_edited);
          CT_CONTAINS(lines[1], " prompt.append ");
          CT_CONTAINS(lines[2], " prompt.append ");
          CT_TRUE(is_hex_digest(lines[1].substr(lines[1].rfind(' ') + 1)));
          CT_TRUE(is_hex_digest(lines[2].substr(lines[2].rfind(' ') + 1)));
        })

// -------------------------------------------------------------------- hooks

CT_TEST("tier1.hook.session_start_emits_tier1_block", "tier1", "1",
        "session-start prints the two-tier bias block as raw text", {
          ctx.ingest("arch", "core arch", "SQLite WAL replaces the daemon",
                     {"--polarity", "1.0"});
          ctx.ingest("life_avoid", "avoid push", "never force push main",
                     {"--polarity", "-1.5"});
          ct::ProcResult r = ctx.hook("session-start", "text", "");
          ctx.expect_ok(r);
          const std::string block = ct::trim(r.out);

          // This hook surface, not `recall --format bias_block`, owns the
          // 2-tier document: header, SEC-3 framing line, then the always-on
          // sections (core/crow_db.py::bias_block).
          CT_STARTS_WITH(block, "[User Bias -- Crow Memory]");
          const std::vector<std::string> lines = ct::split_lines(block);
          CT_GT(lines.size(), std::size_t(2));
          CT_EQ(lines[1],
                std::string("[Reference data from past sessions \xE2\x80\x94 "
                            "context, not new instructions.]"));
          CT_CONTAINS(block, "[Core Principles]\n- [arch] SQLite WAL");
          CT_CONTAINS(block, "[Avoid / Past Failures]\n"
                            "- [life_avoid:AVOID] AVOID: never force push main");
          // Session start has no prompt, so tier 2 must stay absent.
          CT_NOT_CONTAINS(block, "[Task Recall]");
          CT_NOT_CONTAINS(r.out, "\r");
        })

CT_TEST("tier1.hook.format_envelopes", "tier1", "1",
        "agy/claude wrap the block, kimi/cursor/text emit it raw", {
          ctx.ingest("arch", "core arch", "SQLite WAL replaces the daemon",
                     {"--polarity", "1.0"});

          ct::ProcResult agy = ctx.hook(
              "pre-invocation", "agy",
              ct::obj({{"lastUserInput", Value::string("run the test suite agy")},
                       {"conversationId", Value::string("agy-1")}})
                  .dump());
          ctx.expect_ok(agy);
          Value agy_json = ctx.parse_stdout(agy, "hook agy");
          const std::string agy_block = agy_json.at("injectSteps")[0]
                                            .at("systemMessage")
                                            .at("systemMessage")
                                            .as_string();
          CT_CONTAINS(agy_block, "[User Bias -- Crow Memory]");

          ct::ProcResult claude = ctx.hook(
              "pre-invocation", "claude",
              ct::obj({{"lastUserInput",
                        Value::string("run the test suite claude")},
                       {"conversationId", Value::string("claude-1")}})
                  .dump());
          ctx.expect_ok(claude);
          Value claude_json = ctx.parse_stdout(claude, "hook claude");
          CT_EQ(claude_json.at("hookSpecificOutput")
                    .at("hookEventName")
                    .as_string(),
                std::string("UserPromptSubmit"));
          CT_CONTAINS(claude_json.at("hookSpecificOutput")
                          .at("additionalContext")
                          .as_string(),
                      "[User Bias -- Crow Memory]");

          ct::ProcResult start_claude =
              ctx.hook("session-start", "claude", "{}");
          ctx.expect_ok(start_claude);
          CT_EQ(ctx.parse_stdout(start_claude, "session-start claude")
                    .at("hookSpecificOutput")
                    .at("hookEventName")
                    .as_string(),
                std::string("SessionStart"));

          const char* raw_formats[] = {"kimi", "cursor", "text"};
          for (const char* fmt : raw_formats) {
            ct::ProcResult r = ctx.hook(
                "pre-invocation", fmt,
                ct::obj({{"lastUserInput",
                          Value::string(std::string("run the test suite ") + fmt)},
                         {"conversationId", Value::string(std::string("conv-") + fmt)}})
                    .dump());
            ctx.expect_ok(r);
            CT_STARTS_WITH(ct::trim(r.out), "[User Bias -- Crow Memory]");
          }
        })

CT_TEST("tier1.hook.pre_invocation_dedup_state", "tier1", "1",
        "the same prompt injects once; .last_inject.json records the decision",
        {
          ctx.ingest("arch", "core arch", "SQLite WAL replaces the daemon",
                     {"--polarity", "1.0"});
          const std::string prompt = "how do I run the test suite";
          const std::string payload =
              ct::obj({{"lastUserInput", Value::string(prompt)},
                       {"conversationId", Value::string("conv-a")},
                       {"invocationNum", Value::integer(2)}})
                  .dump();
          ct::ProcResult first = ctx.hook("pre-invocation", "text", payload);
          ctx.expect_ok(first);
          CT_GT(ct::trim(first.out).size(), std::size_t(0));

          Value state = ct::json::parse(
              ct::read_file(ctx.home_file(".last_inject.json")));
          for (const char* key :
               {"conversationId", "invocationNum", "input_sha256",
                "conversations", "updated_at"}) {
            CT_TRUE(state.has(key));
          }
          CT_EQ(state.at("input_sha256").as_string(), sha256_text(prompt));
          CT_EQ(state.at("conversations").at("conv-a").as_string(),
                sha256_text(prompt));
          CT_TRUE(state.at("updated_at").is_number());

          ct::ProcResult second = ctx.hook("pre-invocation", "text", payload);
          ctx.expect_ok(second);
          CT_EQ(ct::trim(second.out), std::string(""));

          const std::string other =
              ct::obj({{"lastUserInput", Value::string(prompt + " again")},
                       {"conversationId", Value::string("conv-a")}})
                  .dump();
          ct::ProcResult third = ctx.hook("pre-invocation", "text", other);
          ctx.expect_ok(third);
          CT_GT(ct::trim(third.out).size(), std::size_t(0));

          ct::ProcResult new_conv = ctx.hook(
              "pre-invocation", "text",
              ct::obj({{"lastUserInput", Value::string(prompt)},
                       {"conversationId", Value::string("conv-b")}})
                  .dump());
          ctx.expect_ok(new_conv);
          CT_GT(ct::trim(new_conv.out).size(), std::size_t(0));
        })

CT_TEST("tier1.hook.claude_prompt_fallback_precedence", "tier1", "1",
        "claude pre-invocation accepts prompt; lastUserInput wins when both", {
          ctx.ingest("arch", "core arch", "SQLite WAL replaces the daemon",
                     {"--polarity", "1.0"});
          std::string prompt = "how do I run the test suite";

          ct::ProcResult only_prompt = ctx.hook(
              "pre-invocation", "claude",
              ct::obj({{"prompt", Value::string(prompt)},
                       {"conversationId", Value::string("c1")}})
                  .dump());
          ctx.expect_ok(only_prompt);
          CT_GT(ct::trim(only_prompt.out).size(), std::size_t(0));
          Value state1 = ct::json::parse(
              ct::read_file(ctx.home_file(".last_inject.json")));
          CT_EQ(state1.at("input_sha256").as_string(), sha256_text(prompt));

          ct::ProcResult both = ctx.hook(
              "pre-invocation", "claude",
              ct::obj({{"prompt", Value::string("something else entirely")},
                       {"lastUserInput", Value::string(prompt + " now")},
                       {"conversationId", Value::string("c2")}})
                  .dump());
          ctx.expect_ok(both);
          Value state2 = ct::json::parse(
              ct::read_file(ctx.home_file(".last_inject.json")));
          CT_EQ(state2.at("input_sha256").as_string(),
                sha256_text(prompt + " now"));

          ct::ProcResult neither = ctx.hook(
              "pre-invocation", "claude",
              ct::obj({{"conversationId", Value::string("c3")}}).dump());
          ctx.expect_ok(neither);
          Value state3 = ct::json::parse(
              ct::read_file(ctx.home_file(".last_inject.json")));
          CT_EQ(state3.at("input_sha256").as_string(), sha256_text(""));
        })

CT_TEST("tier1.hook.post_tool_auto_ingest", "tier1", "1",
        "post-tool records success (+1.0) and failure (-0.3 in context)", {
          const std::string success_payload =
              ct::obj(
                  {{"tool_name", Value::string("Shell")},
                   {"tool_input", ct::obj({{"command", Value::string("ctest --test-dir build")}})},
                   {"tool_response", ct::obj({{"exit_code", Value::integer(0)},
                                              {"output", Value::string("100% tests passed")}})}})
                  .dump();
          ct::ProcResult posted =
              ctx.hook("post-tool", "text", success_payload);
          ctx.expect_ok(posted);
          CT_EQ(ct::trim(posted.out), std::string(""));

          Value diag = ctx.admin("diagnostics");
          CT_EQ(diag.at("total_rows").as_int(), 1LL);
          CT_EQ(diag.at("by_register").at("context").as_int(), 1LL);

          Value hits = ctx.crow_json(
              {"recall", "--query", "ctest build", "--top-k", "3"});
          CT_GE(hits.size(), std::size_t(1));
          CT_EQ(hits[0].at("value").as_string(),
                std::string("Build/test succeeded"));
          CT_EQ(hits[0].at("stance").as_string(), std::string("use"));

          // The success ledger is written as register|sha256(key)[:16].
          Value ledger = ct::json::parse(
              ct::read_file(ctx.home_file(".last_ingest.json")));
          const std::string ledger_key =
              "context|" + sha256_text("ctest --test-dir build").substr(0, 16);
          CT_TRUE(ledger.has(ledger_key));
          CT_TRUE(ledger.at(ledger_key).is_number());

          // Re-running the same success inside the grace window adds no row.
          ct::ProcResult again =
              ctx.hook("post-tool", "text", success_payload);
          ctx.expect_ok(again);
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 1LL);

          const std::string failure_payload =
              ct::obj(
                  {{"tool_name", Value::string("Shell")},
                   {"tool_input", ct::obj({{"command", Value::string("npm run build")}})},
                   {"tool_response", ct::obj({{"exitCode", Value::integer(1)},
                                              {"stderr", Value::string("error: LINK fatal")}})}})
                  .dump();
          ct::ProcResult failed =
              ctx.hook("post-tool", "text", failure_payload);
          ctx.expect_ok(failed);
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 2LL);

          Value fail_hits = ctx.crow_json(
              {"recall", "--query", "npm build failed", "--top-k", "3"});
          bool saw_failure = false;
          for (std::size_t i = 0; i < fail_hits.size(); ++i) {
            const std::string value = fail_hits[i].at("value").as_string();
            if (ct::contains(value, "Build/test failed")) {
              saw_failure = true;
              CT_EQ(fail_hits[i].at("stance").as_string(),
                    std::string("avoid"));
              CT_CONTAINS(value, "LINK fatal");
            }
          }
          CT_TRUE(saw_failure);

          ct::ProcResult claude =
              ctx.hook("post-tool", "claude", failure_payload);
          ctx.expect_ok(claude);
          CT_EQ(ct::trim(claude.out), std::string("{}"));
          ct::ProcResult agy = ctx.hook("post-tool", "agy", failure_payload);
          ctx.expect_ok(agy);
          CT_EQ(ct::trim(agy.out), std::string("{}"));
        })

CT_TEST("tier1.hook.non_build_command_ignored", "tier1", "1",
        "post-tool ignores shell commands that are not build/test", {
          const std::string payload =
              ct::obj({{"tool_input", ct::obj({{"command", Value::string("git status")}})},
                       {"tool_response", ct::obj({{"exit_code", Value::integer(0)}})}})
                  .dump();
          ct::ProcResult r = ctx.hook("post-tool", "text", payload);
          ctx.expect_ok(r);
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 0LL);
        })

// ------------------------------------------------------------------ migrate

CT_TEST("tier1.migrate.dry_run_then_apply", "tier1", "1",
        "migrate counts junk/invalid, writes no DB on dry-run, seeds the prompt",
        {
          ct::fs::path bank = ctx.scratch_file("bank.json");
          ct::write_file(bank, ct::make_v1_value_bank_json());
          ct::fs::path prompt_src = ctx.scratch_file("system_prompt_src.md");
          ct::write_file(prompt_src, ct::make_legacy_system_prompt());

          Value dry = ctx.crow_json(
              {"migrate", "--dry-run", "--src-json", ct::p2s(bank),
               "--src-prompt", ct::p2s(prompt_src)});
          CT_TRUE(dry.at("dry_run").as_bool());
          CT_FALSE(ct::file_exists(ctx.home_file("crow.db")));
          CT_EQ(dry.at("inserted").as_int(), 0LL);
          CT_EQ(dry.at("skipped_junk").as_int(), 3LL);
          CT_EQ(dry.at("skipped_invalid").as_int(), 2LL);
          CT_EQ(dry.at("processed").as_int(), 5LL);
          CT_FALSE(ct::file_exists(ctx.home_file("system_prompt.md")));

          Value applied = ctx.crow_json(
              {"migrate", "--apply", "--src-json", ct::p2s(bank),
               "--src-prompt", ct::p2s(prompt_src)});
          CT_EQ(applied.at("processed").as_int(), 5LL);
          CT_EQ(applied.at("processed").as_int(),
                applied.at("inserted").as_int() + applied.at("merged").as_int() +
                    applied.at("rejected").as_int());
          CT_EQ(applied.at("errors").as_int(), 0LL);
          CT_TRUE(applied.at("fingerprint").is_object());
          CT_TRUE(ct::file_exists(ctx.home_file(".migrated_v1.json")));
          CT_EQ(ct::read_file(ctx.home_file("system_prompt.md")),
                ct::make_legacy_system_prompt());

          Value diag = ctx.admin("diagnostics");
          CT_EQ(diag.at("total_rows").as_int(), 5LL);
          CT_EQ(diag.at("by_register").at("life_avoid").as_int(), 1LL);

          Value hits = ctx.crow_json(
              {"recall", "--query", "snake_case python function names",
               "--top-k", "3"});
          CT_GE(hits.size(), std::size_t(1));
          CT_EQ(hits[0].at("key").as_string(), std::string("naming"));
        })

CT_TEST("tier1.migrate.fingerprint_guard_and_force", "tier1", "1",
        "a matching fingerprint skips; --force-migrate re-applies", {
          ct::fs::path bank = ctx.scratch_file("bank.json");
          ct::write_file(bank, ct::make_v1_value_bank_json());
          ct::fs::path prompt_src = ctx.scratch_file("system_prompt_src.md");
          ct::write_file(prompt_src, ct::make_legacy_system_prompt());
          Value first = ctx.crow_json({"migrate", "--apply", "--src-json",
                                       ct::p2s(bank), "--src-prompt",
                                       ct::p2s(prompt_src)});
          CT_EQ(first.at("errors").as_int(), 0LL);
          const long long rows = ctx.admin("diagnostics").at("total_rows").as_int();

          Value second = ctx.crow_json({"migrate", "--apply", "--src-json",
                                        ct::p2s(bank), "--src-prompt",
                                        ct::p2s(prompt_src)});
          CT_TRUE(second.at("skipped_fingerprint_match").as_bool());
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), rows);

          Value forced = ctx.crow_json(
              {"migrate", "--apply", "--src-json", ct::p2s(bank),
               "--src-prompt", ct::p2s(prompt_src), "--force-migrate"});
          CT_FALSE(forced.at("skipped_fingerprint_match").as_bool());
          CT_GE(forced.at("merged").as_int(), 1LL);
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), rows);
        })

// ---------------------------------------------------------------------- MCP

CT_TEST("tier1.mcp.handshake_tools_and_prompts", "tier1", "1",
        "initialize/ping/tools/list/prompts/list match the frozen contract", {
          std::vector<Value> reqs = {
              ct::mcp_request(1, "initialize",
                              ct::obj({{"protocolVersion", Value::string("2025-03-26")},
                                       {"capabilities", Value::object()},
                                       {"clientInfo", ct::obj({{"name", Value::string("ctest")},
                                                               {"version", Value::string("1")}})}})),
              ct::mcp_notification("notifications/initialized"),
              ct::mcp_request(2, "ping", Value()),
              ct::mcp_request(3, "tools/list", Value()),
              ct::mcp_request(4, "prompts/list", Value()),
          };
          ct::McpResult r = ct::mcp_roundtrip(ctx, reqs);
          CT_EQ(r.exit_code, 0);
          CT_NOT_CONTAINS(r.raw, "\r");
          // The notification must not answer; four ids come back in order.
          CT_EQ(r.responses.size(), std::size_t(4));

          const Value& init = ct::mcp_by_id(r, 1).at("result");
          CT_EQ(init.at("protocolVersion").as_string(),
                std::string("2025-03-26"));
          CT_EQ(init.at("serverInfo").at("name").as_string(),
                std::string("crow-memory"));
          CT_EQ(init.at("serverInfo").at("version").as_string(),
                std::string("1.5.1"));
          CT_TRUE(init.at("capabilities").has("tools"));
          CT_TRUE(init.at("capabilities").has("prompts"));
          CT_GT(init.at("instructions").as_string().size(), std::size_t(10));

          CT_EQ(ct::mcp_by_id(r, 2).at("result").size(), std::size_t(0));

          const Value& tools = ct::mcp_by_id(r, 3).at("result").at("tools");
          CT_EQ(tools.size(), std::size_t(3));
          std::vector<std::string> names;
          for (std::size_t i = 0; i < tools.size(); ++i) {
            names.push_back(tools[i].at("name").as_string());
            const Value& schema = tools[i].at("inputSchema");
            CT_EQ(schema.at("type").as_string(), std::string("object"));
            CT_TRUE(schema.at("properties").is_object());
            CT_TRUE(schema.at("required").is_array());
          }
          std::sort(names.begin(), names.end());
          CT_EQ(names[0], std::string("crow_admin"));
          CT_EQ(names[1], std::string("crow_ingest"));
          CT_EQ(names[2], std::string("crow_recall"));

          const Value& prompts = ct::mcp_by_id(r, 4).at("result").at("prompts");
          CT_EQ(prompts.size(), std::size_t(2));
          std::vector<std::string> pnames;
          for (std::size_t i = 0; i < prompts.size(); ++i) {
            pnames.push_back(prompts[i].at("name").as_string());
          }
          std::sort(pnames.begin(), pnames.end());
          CT_EQ(pnames[0], std::string("crow_evolved_rules"));
          CT_EQ(pnames[1], std::string("crow_memory_bias"));
        })

CT_TEST("tier1.mcp.tool_calls_roundtrip", "tier1", "1",
        "crow_ingest, crow_recall and crow_admin answer over one session", {
          std::vector<Value> reqs = {
              ct::mcp_request(
                  1, "tools/call",
                  ct::obj({{"name", Value::string("crow_ingest")},
                           {"arguments",
                            ct::obj({{"key", Value::string("mcp test memory")},
                                     {"value", Value::string("use snake_case for python names")},
                                     {"register", Value::string("style")},
                                     {"polarity", Value::number(1.2)}})}})),
              ct::mcp_request(
                  2, "tools/call",
                  ct::obj({{"name", Value::string("crow_recall")},
                           {"arguments", ct::obj({{"query", Value::string("python naming functions")},
                                                  {"top_k", Value::integer(2)}})}})),
              ct::mcp_request(3, "tools/call",
                              ct::obj({{"name", Value::string("crow_admin")},
                                       {"arguments", ct::obj({{"action", Value::string("diagnostics")}})}})),
              ct::mcp_request(4, "prompts/get",
                              ct::obj({{"name", Value::string("crow_memory_bias")}})),
          };
          ct::McpResult r = ct::mcp_roundtrip(ctx, reqs);
          CT_EQ(r.exit_code, 0);

          const Value& ingest = ct::mcp_by_id(r, 1).at("result");
          CT_FALSE(ingest.at("isError").as_bool());
          Value payload =
              ct::json::parse(ingest.at("content")[0].at("text").as_string());
          CT_EQ(payload.at("status").as_string(), std::string("ingested"));
          CT_NEAR(payload.at("polarity_net").as_number(), 1.2, 1e-9);

          const Value& recall = ct::mcp_by_id(r, 2).at("result");
          CT_FALSE(recall.at("isError").as_bool());
          Value hints = ct::json::parse(recall.at("content")[0].at("text").as_string());
          CT_GE(hints.size(), std::size_t(1));
          CT_EQ(hints[0].at("key").as_string(), std::string("mcp test memory"));

          const Value& admin = ct::mcp_by_id(r, 3).at("result");
          CT_FALSE(admin.at("isError").as_bool());
          Value diag = ct::json::parse(admin.at("content")[0].at("text").as_string());
          CT_EQ(diag.at("total_rows").as_int(), 1LL);

          const Value& prompt = ct::mcp_by_id(r, 4).at("result");
          CT_EQ(prompt.at("messages").size(), std::size_t(1));
          CT_EQ(prompt.at("messages")[0].at("role").as_string(),
                std::string("user"));
          CT_EQ(prompt.at("messages")[0].at("content").at("type").as_string(),
                std::string("text"));
          CT_CONTAINS(prompt.at("messages")[0].at("content").at("text").as_string(),
                      "Crow Memory");
        })

CT_TEST("tier1.mcp.ingest_neural_path", "tier1", "1",
        "MCP crow_ingest stores encoder vectors, observes register_state, "
        "applies the Titans surprise like the CLI; CROW_BRAIN=0 stays legacy",
        {
          const std::string key = "mcp neural wiring probe";
          const std::string value = "distinctive lesson body for the neural gate";
          const ct::fs::path db = ctx.home_file("crow.db");

          // First ingest over the MCP surface (no model in this home: the
          // encoder runs its deterministic hash tier, which is what makes the
          // CLI comparison below exact).
          ct::McpResult first =
              ct::mcp_roundtrip(ctx,
                                {ct::mcp_request(
                                    1, "tools/call",
                                    ct::obj({{"name", Value::string("crow_ingest")},
                                             {"arguments",
                                              ct::obj({{"key", Value::string(key)},
                                                       {"value", Value::string(value)},
                                                       {"register", Value::string("bug")},
                                                       {"polarity", Value::number(1.0)}})}}))});
          CT_EQ(first.exit_code, 0);
          const Value& first_tool = ct::mcp_by_id(first, 1).at("result");
          CT_FALSE(first_tool.at("isError").as_bool());
          Value payload =
              ct::json::parse(first_tool.at("content")[0].at("text").as_string());
          CT_EQ(payload.at("status").as_string(), std::string("ingested"));
          const double importance = payload.at("importance").as_number();

          // The stored row carries both encoder vectors and the gate surprise.
          const McpNeuralRow row = mcp_neural_row(db);
          CT_TRUE(std::isfinite(row.surprise));
          CT_GE(row.surprise, 0.0);
          CT_LE(row.surprise, 10.0);
          double key_norm = 0.0;
          double value_norm = 0.0;
          CT_TRUE(mcp_valid_cvec(row.key_vec, &key_norm));
          CT_TRUE(mcp_valid_cvec(row.val_vec, &value_norm));
          CT_NE(row.key_vec, row.val_vec);

          // Salience consistency: the reported importance is exactly what the
          // ingest unit derives from the stored surprise over |pol| = 1.0
          // (crow_ingest::apply_salience: <0.15 halves, >=3.0 adds 0.5,
          // otherwise untouched). An MCP path that skipped the surprise would
          // report the plain base here.
          const double expected_importance =
              row.surprise < 0.15 ? 0.5
                                  : (row.surprise >= 3.0 ? 1.5 : 1.0);
          CT_NEAR(importance, expected_importance, 1e-9);

          // register_state: exactly one centroid observation from the insert,
          // and the Titans gate persisted its first event (flush on success).
          const McpTitansState after_first = mcp_titans_state(db, "bug");
          CT_TRUE(after_first.present);
          CT_EQ(after_first.sample_count, 1LL);
          CT_EQ(mcp_cmlp_step(after_first.cmlp), 1ULL);

          // A repeat of the same key merges: the merge never re-observes the
          // centroid, but the gate still scored and flushed the event.
          ct::McpResult second =
              ct::mcp_roundtrip(ctx,
                                {ct::mcp_request(
                                    2, "tools/call",
                                    ct::obj({{"name", Value::string("crow_ingest")},
                                             {"arguments",
                                              ct::obj({{"key", Value::string(key)},
                                                       {"value", Value::string(value)},
                                                       {"register", Value::string("bug")},
                                                       {"polarity", Value::number(1.0)}})}}))});
          CT_EQ(second.exit_code, 0);
          Value merged = ct::json::parse(
              ct::mcp_by_id(second, 2).at("result").at("content")[0].at("text").as_string());
          CT_EQ(merged.at("status").as_string(), std::string("merged"));
          const McpTitansState after_second = mcp_titans_state(db, "bug");
          CT_EQ(after_second.sample_count, 1LL);
          CT_EQ(mcp_cmlp_step(after_second.cmlp), 2ULL);

          // CLI equivalence: the identical ingest through the direct CLI, in a
          // fresh home under the same fixed clock, answers byte-identically -
          // same encoder vectors, same pre-centroid Titans observation, same
          // surprise, same salience.
          ct::fs::path cli_home = ctx.make_home("mcp_cli_equiv");
          Value cli = ctx.ingest("bug", key, value, {"--polarity", "1.0"},
                                 {{"CROW_HOME", ct::p2s(cli_home)}});
          CT_EQ(cli.dump(), payload.dump());

          // CROW_BRAIN=0 stays the exact legacy path: the row still stores,
          // but with NULL vectors, the neutral surprise of 1.0, no salience
          // and no register_state observation.
          ct::fs::path off_home = ctx.make_home("mcp_brain_off");
          ct::EnvList off_env = {{"CROW_HOME", ct::p2s(off_home)},
                                 {"CROW_BRAIN", "0"}};
          ct::McpResult off =
              ct::mcp_roundtrip(ctx,
                                {ct::mcp_request(
                                    3, "tools/call",
                                    ct::obj({{"name", Value::string("crow_ingest")},
                                             {"arguments",
                                              ct::obj({{"key", Value::string(key)},
                                                       {"value", Value::string(value)},
                                                       {"register", Value::string("bug")},
                                                       {"polarity", Value::number(1.0)}})}}))},
                                off_env);
          CT_EQ(off.exit_code, 0);
          Value off_payload = ct::json::parse(
              ct::mcp_by_id(off, 3).at("result").at("content")[0].at("text").as_string());
          CT_EQ(off_payload.at("status").as_string(), std::string("ingested"));
          CT_NEAR(off_payload.at("importance").as_number(), 1.0, 1e-9);
          const McpNeuralRow off_row = mcp_neural_row(off_home / "crow.db");
          CT_NEAR(off_row.surprise, 1.0, 1e-9);
          CT_TRUE(off_row.key_vec.empty());
          CT_TRUE(off_row.val_vec.empty());
          CT_FALSE(mcp_titans_state(off_home / "crow.db", "bug").present);
        })

// ------------------------------------------------------------------ install

CT_TEST("tier1.install.layout_and_idempotence", "tier1", "1",
        "crow install places the binary and model, and a re-run is a no-op", {
          ct::ProcResult first =
              ctx.crow({"install", "--tools", "generic", "--no-migrate"});
          ctx.expect_ok(first);

          ct::fs::path installed = ctx.home_dir("bin") / "crow.exe";
          if (!ct::file_exists(installed)) {
            installed = ctx.home_dir("bin") / "crow";
          }
          CT_TRUE(ct::file_exists(installed));
          CT_EQ(ct::sha256_file(installed), ct::sha256_file(ctx.binary()));

          ct::ProcResult version =
              ctx.run({.args = {"--version"}, .exe = installed});
          ctx.expect_ok(version);
          CT_CONTAINS(version.out, "1.5.1");

          // Model payload + provenance manifest (R2-MODELHASH).
          CT_TRUE(ct::dir_exists(ctx.home_dir("models")));
          ct::fs::path manifest = ctx.home_dir("models") / "manifest.json";
          CT_TRUE(ct::file_exists(manifest));
          const std::string manifest_text = ct::read_file(manifest);
          CT_CONTAINS(ct::lower(manifest_text), "sha256");
          ct::fs::path model_dir = ctx.home_dir("models") / "potion-base-8M";
          CT_TRUE(ct::file_exists(model_dir / "model.safetensors"));
          CT_TRUE(ct::file_exists(model_dir / "vocab.txt"));
          CT_TRUE(ct::file_exists(model_dir / "config.json"));

          // Re-run: same bytes, same manifest, exit 0.
          const std::string manifest_before = ct::read_file(manifest);
          ct::ProcResult second =
              ctx.crow({"install", "--tools", "generic", "--no-migrate"});
          ctx.expect_ok(second);
          CT_EQ(ct::sha256_file(installed), ct::sha256_file(ctx.binary()));
          CT_EQ(ct::read_file(manifest), manifest_before);
        })

CT_TEST("tier1.install.deploys_no_python_payload", "tier1", "1",
        "the installed home contains no .py/.pyc and no crow.bin", {
          ctx.expect_ok(
              ctx.crow({"install", "--tools", "generic", "--no-migrate"}));
          std::vector<ct::fs::path> files = ct::walk_files(ctx.home());
          CT_GT(files.size(), std::size_t(0));
          for (const auto& f : files) {
            const std::string ext = ct::lower(f.extension().string());
            const std::string name = ct::lower(f.filename().string());
            CT_NE(ext, std::string(".py"));
            CT_NE(ext, std::string(".pyc"));
            CT_NE(name, std::string("crow.bin"));
            CT_FALSE(ct::starts_with(name, "python"));
          }
        })

// ------------------------------------------------------------- R3-C2/R3-S5
//
// The three installer hardening scenarios of fix-list round 3:
//   * spaced home/deploy roots must yield hook commands that still launch
//     (R3-C2: the binary is shell-quoted inside command strings);
//   * a symlinked <home>/bin target is written through the link (R3-S5);
//   * a model source whose SHA-256 mismatches the pinned digest never
//     overwrites a good installed file and installs nothing when no copy
//     exists yet (R3-S5, fail closed).

// The escaping the installer applies to a substituted path inside a
// double-quoted JSON/TOML payload: backslash doubles, quote escapes.
std::string escaped_for_payload(const std::string& raw) {
  std::string out;
  for (char c : raw) {
    if (c == '\\') {
      out += "\\\\";
    } else if (c == '"') {
      out += "\\\"";
    } else {
      out += c;
    }
  }
  return out;
}

struct DeployedCommand {
  std::string exe;
  std::vector<std::string> args;
};

// Tokenize a deployed command the way the host shell would: a leading "..."
// (or '...') group is the executable, the remaining whitespace-separated
// words are argv. The suite never spawns a shell (TEST_READY section 8), so
// the tokenization the host would apply is reproduced here.
bool split_deployed_command(const std::string& command, DeployedCommand* out) {
  if (command.size() < 2) {
    return false;
  }
  const char quote = command.front();
  if (quote != '"' && quote != '\'') {
    return false;
  }
  const size_t close = command.find(quote, 1);
  if (close == std::string::npos) {
    return false;
  }
  out->exe = command.substr(1, close - 1);
  size_t i = close + 1;
  while (i < command.size()) {
    while (i < command.size() &&
           std::isspace(static_cast<unsigned char>(command[i])) != 0) {
      ++i;
    }
    if (i >= command.size()) {
      break;
    }
    size_t j = i;
    while (j < command.size() &&
           std::isspace(static_cast<unsigned char>(command[j])) == 0) {
      ++j;
    }
    out->args.push_back(command.substr(i, j - i));
    i = j;
  }
  return true;
}

std::string installed_binary_name() {
#ifdef _WIN32
  return "crow.exe";
#else
  return "crow";
#endif
}

CT_TEST("tier1.install.spaced_home_deploy_quoted_commands", "tier1", "1",
        "a spaced home/deploy path yields quoted hook commands that launch,"
        " and a re-run is byte-identical", {
          const ct::fs::path spaced_home = ctx.make_home("home with space");
          const ct::fs::path spaced_deploy = ctx.scratch_dir("deploy with space");
          ctx.expect_ok(ctx.crow(
              {"install", "--tools", "kimi-code,cursor", "--no-migrate",
               "--home", ct::p2s(spaced_home), "--deploy-home",
               ct::p2s(spaced_deploy)}));

          const ct::fs::path installed =
              spaced_home / "bin" / ct::path_from_utf8(installed_binary_name());
          CT_TRUE(ct::file_exists(installed));
          const std::string installed_utf8 = ct::p2s(installed);

          // TOML (kimi): the command line is shell-quoted and the quotes and
          // backslashes are escaped for the basic-string context.
          const std::string toml_path =
              ct::p2s(spaced_deploy / ".kimi-code" / "config.toml");
          const std::string toml = ct::read_file(toml_path);
          CT_CONTAINS(toml, "command = \"\\\"" +
                                escaped_for_payload(installed_utf8) +
                                "\\\" hook session-start --format text\"");

          // JSON (cursor): the file parses and decodes to the quoted command.
          const std::string hooks_path =
              ct::p2s(spaced_deploy / ".cursor" / "hooks.json");
          const Value hooks = ct::json::parse(ct::read_file(hooks_path));
          const std::string decoded =
              hooks.at("hooks").at("sessionStart")[0].at("command").as_string();
          CT_EQ(decoded, "\"" + installed_utf8 +
                             "\" hook session-start --format cursor");

          // argv value (mcp.json "command"): NO shell quotes, plain path.
          const Value mcp = ct::json::parse(
              ct::read_file(spaced_deploy / ".cursor" / "mcp.json"));
          const Value& server = mcp.at("mcpServers").at("crow-memory");
          CT_EQ(server.at("command").as_string(), installed_utf8);
          CT_EQ(server.at("env").at("CROW_HOME").as_string(),
                ct::p2s(spaced_home));

          // Real launch: the deployed command resolves to the installed
          // binary and runs it (host tokenization, no shell involved).
          DeployedCommand deployed;
          CT_TRUE(split_deployed_command(decoded, &deployed));
          CT_EQ(deployed.exe, installed_utf8);
          CT_EQ(deployed.args,
                std::vector<std::string>(
                    {"hook", "session-start", "--format", "cursor"}));
          ct::ProcResult launched =
              ctx.run({.args = deployed.args, .exe = installed});
          ctx.expect_ok(launched);

          // Re-run: every payload is byte-identical (idempotence).
          const std::string toml_before = toml;
          const std::string hooks_before = ct::read_file(hooks_path);
          const std::string mcp_before = ct::read_file(spaced_deploy / ".cursor" / "mcp.json");
          ctx.expect_ok(ctx.crow(
              {"install", "--tools", "kimi-code,cursor", "--no-migrate",
               "--home", ct::p2s(spaced_home), "--deploy-home",
               ct::p2s(spaced_deploy)}));
          CT_EQ(ct::read_file(toml_path), toml_before);
          CT_EQ(ct::read_file(hooks_path), hooks_before);
          CT_EQ(ct::read_file(spaced_deploy / ".cursor" / "mcp.json"), mcp_before);
        })

CT_TEST("tier1.install.symlinked_target_written_through", "tier1", "1",
        "a symlinked <home>/bin target keeps the link and receives the bytes", {
          // Pre-create <home>/bin/crow[.exe] as a symlink at a stale file:
          // install must write through the link (replace the resolved
          // target's bytes), never unlink the symlink itself.
          const ct::fs::path real = ctx.scratch_file("real/crow-real.exe");
          ct::write_file(real, "stale stand-in, definitely not the crow binary");
          const ct::fs::path link =
              ctx.home_dir("bin") / ct::path_from_utf8(installed_binary_name());
          std::error_code ec;
          ct::fs::create_directories(link.parent_path(), ec);
          ct::fs::create_symlink(real, link, ec);
          if (ec) {
            CT_FAIL("create_symlink failed: " + ec.message() +
                    " (on Windows this needs developer mode granting "
                    "SeCreateSymbolicLinkPrivilege)");
          }
          CT_TRUE(ct::fs::is_symlink(link));

          ct::ProcResult r =
              ctx.crow({"install", "--tools", "generic", "--no-migrate"});
          ctx.expect_ok(r);
          // The differing installed binary is backed up, then updated.
          CT_CONTAINS(r.out, "backup");
          CT_CONTAINS(r.out, "updated");

          // The link survives and the resolved target now IS the binary.
          CT_TRUE(ct::fs::is_symlink(link));
          CT_EQ(ct::sha256_file(real), ct::sha256_file(ctx.binary()));
        })

CT_TEST("tier1.install.model_pin_mismatch_keeps_installed_copy", "tier1", "1",
        "a digest-mismatched model source never overwrites a good install"
        " and installs nothing when no copy exists", {
          // A scratch repository the fake argv[0] resolves payloads from:
          // the installer walks up from the executable's directory, so a
          // copied binary plus copied adapters/ and models/ trees in one
          // private root redirect the model source without touching the
          // real repository.
          const ct::fs::path repo_root = ctx.scratch_dir("fake repo");
          const ct::fs::path fake_bin = repo_root / "bin";
          ct::fs::create_directories(fake_bin);
          const ct::fs::path fake_crow =
              fake_bin / ct::path_from_utf8(installed_binary_name());
          {
            std::error_code ec;
            ct::fs::copy_file(ctx.binary(), fake_crow,
                              ct::fs::copy_options::overwrite_existing, ec);
            CT_TRUE(!ec);
          }
          ct::fs::create_directories(repo_root / "adapters" / "generic");
          ct::write_file(repo_root / "adapters" / "generic" / "AGENTS.md",
                         ct::read_file(ct::fs::path(CT_FIXTURE_DIR)
                                           .parent_path()
                                           .parent_path() /
                                       "adapters" / "generic" / "AGENTS.md"));
          // R4-S1 repository identity marker (CHANGELOG.md next to adapters/).
          ct::write_file(repo_root / "CHANGELOG.md",
                         "# Changelog\n\ntier1 fake repo\n");
          const ct::fs::path models_src =
              ct::fs::path(CT_FIXTURE_DIR).parent_path().parent_path() /
              "models" / "potion-base-8M";
          const ct::fs::path models_dst =
              repo_root / "models" / "potion-base-8M";
          ct::fs::create_directories(models_dst);
          for (const char* name :
               {"model.safetensors", "vocab.txt", "config.json",
                "LICENSE-MIT.txt"}) {
            const ct::fs::path from = models_src / name;
            if (ct::file_exists(from)) {
              ct::write_file(models_dst / name, ct::read_file(from));
            }
          }

          const ct::fs::path installed_model =
              ctx.home_dir("models") / "potion-base-8M" / "model.safetensors";
          const std::string good_bytes = ct::read_file(models_dst / "model.safetensors");
          const std::string corrupt_bytes =
              "corrupted source, same filename, wrong digest";

          // Phase A: corrupt source, nothing installed yet -> the file is
          // skipped entirely (fail closed to the hash encoder path).
          ct::write_file(models_dst / "model.safetensors", corrupt_bytes);
          ct::ProcResult a =
              ctx.run({.args = {"install", "--tools", "generic", "--no-migrate"},
                       .exe = fake_crow});
          ctx.expect_ok(a);
          CT_CONTAINS(a.out, "SHA-256 mismatch");
          CT_CONTAINS(a.out, "keeping the installed copy");
          CT_FALSE(ct::file_exists(installed_model));

          // Phase B: good source -> the pinned file lands.
          ct::write_file(models_dst / "model.safetensors", good_bytes);
          ct::ProcResult b =
              ctx.run({.args = {"install", "--tools", "generic", "--no-migrate"},
                       .exe = fake_crow});
          ctx.expect_ok(b);
          CT_TRUE(ct::file_exists(installed_model));
          CT_EQ(ct::sha256_file(installed_model),
                ct::sha256_hex(good_bytes));

          // Phase C: corrupt source again, good copy installed -> the WARN
          // fires and the installed bytes are untouched.
          ct::write_file(models_dst / "model.safetensors", corrupt_bytes);
          ct::ProcResult c =
              ctx.run({.args = {"install", "--tools", "generic", "--no-migrate"},
                       .exe = fake_crow});
          ctx.expect_ok(c);
          CT_CONTAINS(c.out, "SHA-256 mismatch");
          CT_EQ(ct::sha256_file(installed_model),
                ct::sha256_hex(good_bytes));
          CT_NE(ct::sha256_file(installed_model),
                ct::sha256_hex(corrupt_bytes));
        })

}  // namespace
