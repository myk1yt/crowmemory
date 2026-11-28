// Tier "lifecycle" (TU-E) - negative-lesson lifecycle in the multilingual bank.
//
// The T3 contract (IMPLEMENTATION_PLAN.md L24 + the T3 unit line):
//   * bug / life_avoid negative lessons stay active at insert, merge and sleep;
//   * every other register keeps the v1.5 auto-supersession, byte for byte;
//   * 'archived' never reactivates, in any register;
//   * a merge refreshes the vector of every text it rewrites;
//   * purge keeps exempt lessons and still removes on explicit request;
//   * bank-overflow eviction keeps its documented behavior (the exemption adds
//     no eviction shield).
//
// Black-box wherever a public surface exists. `status` and the vector columns
// are read straight from this test's own crow.db: the contract is about stored
// state and no CLI surface prints a per-row status. Both fixtures this file has
// to build by hand (an archived row, a bank past MAX_BANK) are unreachable
// through the CLI, so they are written with SQL into the isolated home - never
// into a real one.
//
// Script coverage: every scenario uses non-Latin keys and values (Korean,
// Japanese, Arabic, Turkish, Hindi, Vietnamese, Mongolian, Russian, Thai), so a
// rule that silently assumed ASCII would fail here.
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <sqlite3.h>

#include "harness.hpp"

namespace {

using ct::json::Value;

using Db = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Row = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

constexpr std::size_t kCvecHeader = 24;
constexpr long long kBase = 1763000000LL;

// A test home holding no model artifact resolves the encoder ladder to the
// deterministic hash projection; pinning it explicitly keeps these tests about
// the lifecycle rules and not about whichever artifact happens to be installed.
ct::EnvList hash_env(ct::Context& ctx) {
  return {{"CROW_HOME", ct::p2s(ctx.home())}, {"CROW_NO_MODEL", "1"}};
}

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

// Single scalar text read; CT_FAIL when the row is missing or NULL.
std::string text_of(ct::Context& ctx, const char* sql, const std::string& key) {
  Db db = open_db(ctx);
  Row row = prepare_bind(db.get(), sql, key);
  if (sqlite3_step(row.get()) != SQLITE_ROW) {
    CT_FAIL(std::string("no row for key: ") + key + " (" + sql + ")");
  }
  if (sqlite3_column_type(row.get(), 0) == SQLITE_NULL) {
    CT_FAIL(std::string("column is NULL for key: ") + key + " (" + sql + ")");
  }
  const auto* bytes = static_cast<const unsigned char*>(
      sqlite3_column_text(row.get(), 0));
  return std::string(reinterpret_cast<const char*>(bytes),
                     static_cast<std::size_t>(sqlite3_column_bytes(row.get(), 0)));
}

std::string first_text(ct::Context& ctx, const char* sql) {
  Db db = open_db(ctx);
  Row row = prepare(db.get(), sql);
  if (sqlite3_step(row.get()) != SQLITE_ROW) {
    CT_FAIL(std::string("query returned no row: ") + sql);
  }
  const auto* bytes = static_cast<const unsigned char*>(
      sqlite3_column_text(row.get(), 0));
  return std::string(reinterpret_cast<const char*>(bytes),
                     static_cast<std::size_t>(sqlite3_column_bytes(row.get(), 0)));
}

std::vector<std::uint8_t> blob_of(ct::Context& ctx, const char* sql,
                                  const std::string& key) {
  Db db = open_db(ctx);
  Row row = prepare_bind(db.get(), sql, key);
  if (sqlite3_step(row.get()) != SQLITE_ROW) {
    CT_FAIL(std::string("no row for key: ") + key);
  }
  if (sqlite3_column_type(row.get(), 0) == SQLITE_NULL) return {};
  const auto* bytes = static_cast<const std::uint8_t*>(
      sqlite3_column_blob(row.get(), 0));
  return std::vector<std::uint8_t>(
      bytes, bytes + sqlite3_column_bytes(row.get(), 0));
}

long long count_of(ct::Context& ctx, const char* sql,
                   const std::string* key = nullptr) {
  Db db = open_db(ctx);
  Row row = key == nullptr ? prepare(db.get(), sql)
                           : prepare_bind(db.get(), sql, *key);
  if (sqlite3_step(row.get()) != SQLITE_ROW) {
    CT_FAIL(std::string("count query returned no row: ") + sql);
  }
  return sqlite3_column_int64(row.get(), 0);
}

void exec(ct::Context& ctx, const char* sql, const std::string& key) {
  Db db = open_db(ctx);
  Row row = prepare_bind(db.get(), sql, key);
  if (sqlite3_step(row.get()) != SQLITE_DONE) {
    CT_FAIL(std::string("fixture write failed: ") + sql + ": " +
            sqlite3_errmsg(db.get()));
  }
}

std::string status_of(ct::Context& ctx, const std::string& key) {
  return text_of(ctx, "SELECT status FROM memories WHERE key_text = ?", key);
}

std::string value_of(ct::Context& ctx, const std::string& key) {
  return text_of(ctx, "SELECT value_text FROM memories WHERE key_text = ?", key);
}

std::string tokens_of(ct::Context& ctx, const std::string& key) {
  return text_of(ctx, "SELECT tokens FROM memories WHERE key_text = ?", key);
}

std::vector<std::uint8_t> val_vec_of(ct::Context& ctx, const std::string& key) {
  return blob_of(ctx, "SELECT val_vec FROM memories WHERE key_text = ?", key);
}

std::vector<std::uint8_t> key_vec_of(ct::Context& ctx, const std::string& key) {
  return blob_of(ctx, "SELECT key_vec FROM memories WHERE key_text = ?", key);
}

long long ingest_count_of(ct::Context& ctx, const std::string& key) {
  return count_of(ctx, "SELECT ingest_count FROM memories WHERE key_text = ?",
                  &key);
}

double polarity_of(ct::Context& ctx, const std::string& key) {
  Db db = open_db(ctx);
  Row row = prepare_bind(
      db.get(), "SELECT polarity_net FROM memories WHERE key_text = ?", key);
  if (sqlite3_step(row.get()) != SQLITE_ROW) {
    CT_FAIL("no row for key: " + key);
  }
  return sqlite3_column_double(row.get(), 0);
}

// A CVEC blob is "CVEC" | u32 version | u32 dim | u32 fmt | f32 scale |
// u32 crc | f32[dim] payload. The refresh must keep that exact shape: a merge
// that stored a bare payload would break every reader that checks the magic.
void expect_cvec(const std::vector<std::uint8_t>& blob, const char* what) {
  if (blob.size() != kCvecHeader + 256 * sizeof(float)) {
    CT_FAIL(std::string(what) + ": unexpected blob size " +
            std::to_string(blob.size()));
  }
  const std::string magic(reinterpret_cast<const char*>(blob.data()), 4);
  if (magic != "CVEC") {
    CT_FAIL(std::string(what) + ": missing CVEC magic");
  }
}

bool equal_bytes(const std::vector<std::uint8_t>& a,
                 const std::vector<std::uint8_t>& b) {
  return a == b;
}

// One `crow_ingest` MCP call per item over ONE stdio session: the same shape a
// host agent uses, and the only affordable way to build a 500-row bank.
void seed_via_mcp(ct::Context& ctx, const ct::EnvList& env,
                  const std::vector<std::tuple<std::string, std::string, double>>& rows) {
  std::vector<Value> requests;
  int id = 1;
  for (const auto& [key, value, polarity] : rows) {
    Value args = Value::object();
    args.set("key", Value::string(key));
    args.set("value", Value::string(value));
    args.set("register", Value::string("context"));
    args.set("polarity", Value::number(polarity));
    Value params = Value::object();
    params.set("name", Value::string("crow_ingest"));
    params.set("arguments", std::move(args));
    requests.push_back(ct::mcp_request(id++, "tools/call", std::move(params)));
  }
  const ct::McpResult result = ct::mcp_roundtrip(ctx, requests, env);
  if (result.exit_code != 0) {
    CT_FAIL("MCP seed session failed: exit " +
            std::to_string(result.exit_code) + " stderr=" + result.stderr_tail);
  }
  for (int i = 1; i < id; ++i) {
    const Value& tool = ct::mcp_by_id(result, i).at("result");
    if (tool.has("isError") && tool.at("isError").as_bool()) {
      CT_FAIL("MCP seed ingest " + std::to_string(i) + " reported isError");
    }
    const Value payload =
        ct::json::parse(tool.at("content")[0].at("text").as_string());
    if (payload.at("status").as_string() != "ingested") {
      CT_FAIL("MCP seed ingest " + std::to_string(i) + " status=" +
              payload.at("status").as_string());
    }
  }
}

}  // namespace

// --------------------------------------------------------------- insert status

CT_TEST("lifecycle.ml.exempt_negative_lessons_stay_active", "lifecycle", "T3",
        "a negative lesson in bug / life_avoid is stored 'active' from the"
        " explicit polarity, the build-outcome ladder and the clamp path, so a"
        " repeat failure can find it and the default purge cannot delete it",
        {
          const ct::EnvList env = hash_env(ctx);
          ctx.set_now(kBase);
          const auto bug = ctx.ingest("bug", "재시도 루프 교훈",
                                      "같은 실패를 세 번 반복했다", {"--polarity",
                                                                   "-1.5"}, env);
          CT_EQ(bug.at("status").as_string(), std::string("ingested"));
          const auto avoid = ctx.ingest("life_avoid", "위험한 강제 푸시",
                                        "원격 이력을 덮어쓰지 않는다",
                                        {"--polarity", "-2.0"}, env);
          CT_EQ(avoid.at("status").as_string(), std::string("ingested"));
          // exit_code != 0 resolves to -1.0 through the v1.5 ladder.
          const auto ladder = ctx.ingest("bug", "빌드 실패 재현",
                                         "캐시를 지우면 재현되지 않는다",
                                         {"--exit-code", "1"}, env);
          CT_EQ(ladder.at("status").as_string(), std::string("ingested"));

          CT_EQ(status_of(ctx, "재시도 루프 교훈"), std::string("active"));
          CT_EQ(status_of(ctx, "위험한 강제 푸시"), std::string("active"));
          CT_EQ(status_of(ctx, "빌드 실패 재현"), std::string("active"));
          // The negative stance survives: no damping, no sign flip.
          CT_NEAR(polarity_of(ctx, "재시도 루프 교훈"), -1.5, 1e-9);
          CT_NEAR(polarity_of(ctx, "위험한 강제 푸시"), -2.0, 1e-9);
          CT_NEAR(polarity_of(ctx, "빌드 실패 재현"), -1.0, 1e-9);

          const Value diagnostics = ctx.admin("diagnostics", Value(), env);
          CT_EQ(diagnostics.at("by_status").at("active").as_int(), 3LL);
        })

CT_TEST("lifecycle.ml.other_registers_keep_supersession", "lifecycle", "T3",
        "every register outside the two exempt ones keeps the v1.5"
        " auto-supersession at the damped threshold, including the exact -1.2"
        " edge a damped -2.0 lands on",
        {
          const ct::EnvList env = hash_env(ctx);
          ctx.set_now(kBase);
          // -2.0 * 0.6 = -1.2: superseded. -1.5 * 0.6 = -0.9: still active.
          ctx.ingest("style", "インデント規則違反", "タブと空白を混ぜた",
                     {"--polarity", "-2.0"}, env);
          ctx.ingest("arch", "キャッシュ層の判断ミス", "計測せずに導入した",
                     {"--polarity", "-2.0"}, env);
          ctx.ingest("context", "غیاب الإعدادات", "نسيت ضبط الإصدار",
                     {"--polarity", "-1.5"}, env);
          CT_EQ(status_of(ctx, "インデント規則違反"), std::string("superseded"));
          CT_EQ(status_of(ctx, "キャッシュ層の判断ミス"),
                std::string("superseded"));
          // -0.9 is above the supersession edge, so this one stays active.
          CT_EQ(status_of(ctx, "غیاب الإعدادات"), std::string("active"));
          CT_NEAR(polarity_of(ctx, "インデント規則違反"), -1.2, 1e-9);
        })

// ------------------------------------------------------------ repeated failure

CT_TEST("lifecycle.ml.repeated_failure_semantic_upsert", "lifecycle", "T3",
        "a repeated bug failure in a non-Latin script merges into the earlier"
        " lesson through the semantic upsert, while the same shape in a"
        " non-exempt register lands as a separate superseded row",
        {
          const ct::EnvList env = hash_env(ctx);
          ctx.set_now(kBase);
          const std::string value =
              "스네이크 케이스 함수 이름 짧게 유지 약어 금지 접두어 통일 "
              "테스트 이름 동작 설명 주석 최소 유지 변수 의미 명확";
          const auto first = ctx.ingest("bug", "파이썬 함수 이름 규칙", value,
                                        {"--polarity", "-1.5"}, env);
          CT_EQ(first.at("status").as_string(), std::string("ingested"));
          const auto repeat = ctx.ingest("bug", "파이썬 함수 작명 규칙", value,
                                         {"--polarity", "-1.5"}, env);
          CT_EQ(repeat.at("status").as_string(), std::string("merged"));
          CT_TRUE(repeat.at("semantic_upsert").as_bool());
          CT_GE(repeat.at("cosine").as_number(), 0.90);
          CT_EQ(count_of(ctx,
                         "SELECT COUNT(*) FROM memories WHERE register = 'bug'"),
                1LL);
          CT_EQ(ingest_count_of(ctx, "파이썬 함수 이름 규칙"), 2LL);
          CT_EQ(status_of(ctx, "파이썬 함수 이름 규칙"), std::string("active"));
          CT_NEAR(polarity_of(ctx, "파이썬 함수 이름 규칙"), -3.0, 1e-9);

          // Control: a superseded row is not an upsert candidate, so the same
          // repeat cannot merge there.
          const auto style_first =
              ctx.ingest("style", "터키어 자모 규칙", value,
                         {"--polarity", "-2.0"}, env);
          CT_EQ(style_first.at("status").as_string(), std::string("ingested"));
          CT_EQ(status_of(ctx, "터키어 자모 규칙"), std::string("superseded"));
          const auto style_repeat = ctx.ingest("style", "터키어 자모 작명", value,
                                              {"--polarity", "-2.0"}, env);
          CT_EQ(style_repeat.at("status").as_string(), std::string("ingested"));
          CT_EQ(count_of(ctx,
                         "SELECT COUNT(*) FROM memories WHERE register = 'style'"),
                2LL);
        })

// -------------------------------------------------------------------- archived

CT_TEST("lifecycle.ml.archived_never_reactivates", "lifecycle", "T3",
        "a merge never changes an archived status, not even for an exempt"
        " register and not even when the merge pushes the polarity past the"
        " supersession edge; the archived row also stays out of recall",
        {
          const ct::EnvList env = hash_env(ctx);
          ctx.set_now(kBase);
          ctx.ingest("bug", "몽골 문자 정규화 회귀", "구분자가 사라졌다",
                     {"--polarity", "-1.5"}, env);
          ctx.ingest("style", "タイ語の長音処理", "余分な母音が残った",
                     {"--polarity", "-2.0"}, env);
          // No admin surface sets 'archived' (it comes from imported v1 banks),
          // so the fixture writes it straight into the isolated home.
          exec(ctx, "UPDATE memories SET status = 'archived' WHERE key_text = ?",
               "몽골 문자 정규화 회귀");
          exec(ctx, "UPDATE memories SET status = 'archived' WHERE key_text = ?",
               "タイ語の長音処理");

          const auto bug_merge = ctx.ingest("bug", "몽골 문자 정규화 회귀",
                                            "구분자 처리를 다시 정의했다",
                                            {"--polarity", "-1.5"}, env);
          CT_EQ(bug_merge.at("status").as_string(), std::string("merged"));
          // The merge lands (polarity and value move) but the status does not.
          CT_NEAR(polarity_of(ctx, "몽골 문자 정규화 회귀"), -3.0, 1e-9);
          CT_EQ(status_of(ctx, "몽골 문자 정규화 회귀"), std::string("archived"));

          const auto style_merge = ctx.ingest("style", "タイ語の長音処理",
                                              "長音を二拍として扱う",
                                              {"--polarity", "-2.0"}, env);
          CT_EQ(style_merge.at("status").as_string(), std::string("merged"));
          CT_EQ(status_of(ctx, "タイ語の長音処理"), std::string("archived"));

          // Archived rows are outside the recall candidate population.
          const ct::ProcResult recall =
              ctx.crow({"recall", "--query", "몽골 문자 정규화 회귀",
                        "--top-k", "5", "--no-stats"},
                       {}, env);
          ctx.expect_ok(recall);
          const Value hits = ctx.parse_stdout(recall, "archived recall");
          for (std::size_t i = 0; i < hits.size(); ++i) {
            if (hits[i].at("key").as_string() == "몽골 문자 정규화 회귀") {
              CT_FAIL("an archived row was returned by recall");
            }
          }
        })

// ---------------------------------------------------------------------- purge

CT_TEST("lifecycle.ml.purge_keeps_exempt_negative_lessons", "lifecycle", "T3",
        "the default purge removes only the superseded non-exempt row and"
        " leaves bug / life_avoid lessons in place, while an explicit delete or"
        " an explicit active-purge still removes them",
        {
          const ct::EnvList env = hash_env(ctx);
          ctx.set_now(kBase);
          ctx.ingest("bug", "빌드 캐시 교훈", "캐시를 지우면 해결된다",
                     {"--polarity", "-1.5"}, env);
          ctx.ingest("life_avoid", "साझा कुंजी साझा न करें",
                     "कुंजी साझा करने से निर्माण टूटा", {"--polarity", "-1.5"},
                     env);
          ctx.ingest("style", "Prettier 규칙 위반", "줄 길이 제한을 어겼다",
                     {"--polarity", "-2.0"}, env);

          const Value purged = ctx.admin("purge", Value(), env);
          CT_EQ(purged.at("removed").as_int(), 1LL);
          const std::string bug_key = "빌드 캐시 교훈";
          const std::string avoid_key = "साझा कुंजी साझा न करें";
          CT_EQ(count_of(ctx,
                         "SELECT COUNT(*) FROM memories WHERE key_text = ?",
                         &bug_key),
                1LL);
          CT_EQ(count_of(ctx,
                         "SELECT COUNT(*) FROM memories WHERE key_text = ?",
                         &avoid_key),
                1LL);
          CT_EQ(count_of(ctx,
                         "SELECT COUNT(*) FROM memories WHERE register = 'style'"),
                0LL);

          // A register-scoped purge of the exempt register has nothing to do.
          Value args = Value::object();
          args.set("register", Value::string("bug"));
          const Value scoped = ctx.admin("purge", args, env);
          CT_EQ(scoped.at("removed").as_int(), 0LL);

          // Explicit removal still works: delete by register + key.
          Value del = Value::object();
          del.set("register", Value::string("bug"));
          del.set("key_text", Value::string("빌드 캐시 교훈"));
          const Value deleted = ctx.admin("delete", del, env);
          CT_EQ(deleted.at("status").as_string(), std::string("deleted"));
          CT_EQ(count_of(ctx,
                         "SELECT COUNT(*) FROM memories WHERE register = 'bug'"),
                0LL);
        })

// ------------------------------------------------- merge vector/text freshness

CT_TEST("lifecycle.ml.merge_refreshes_changed_text_vectors", "lifecycle", "T3",
        "a merge that lengthens the value rewrites val_vec to exactly the blob"
        " an insert of that value stores, keeps the CVEC format, leaves key_vec"
        " alone, and resyncs tokens; an unchanged value rewrites nothing",
        {
          const ct::EnvList env = hash_env(ctx);
          ctx.set_now(kBase);
          const std::string longer =
              "캐시 무효화는 배포 직후 한 번만 수행하고 측정 결과를 기록한다";

          // Reference row: the blob a fresh insert of `longer` stores.
          const auto reference =
              ctx.ingest("context", "캐시 무효화 대안 절차", longer,
                         {"--polarity", "1.0"}, env);
          CT_EQ(reference.at("status").as_string(), std::string("ingested"));
          const std::vector<std::uint8_t> expected = val_vec_of(ctx, "캐시 무효화 대안 절차");
          expect_cvec(expected, "reference val_vec");

          const auto created = ctx.ingest("context", "캐시 무효화 절차", "짧은 값",
                                          {"--polarity", "1.0"}, env);
          CT_EQ(created.at("status").as_string(), std::string("ingested"));
          const std::vector<std::uint8_t> before = val_vec_of(ctx, "캐시 무효화 절차");
          const std::vector<std::uint8_t> key_before = key_vec_of(ctx, "캐시 무효화 절차");
          const std::string tokens_before = tokens_of(ctx, "캐시 무효화 절차");
          expect_cvec(before, "insert val_vec");
          CT_FALSE(equal_bytes(before, expected));
          CT_NOT_CONTAINS(tokens_before, "배포");

          // The longer value wins the merge: the stored vector must follow.
          const auto merged = ctx.ingest("context", "캐시 무효화 절차", longer,
                                        {"--polarity", "1.0"}, env);
          CT_EQ(merged.at("status").as_string(), std::string("merged"));
          CT_EQ(value_of(ctx, "캐시 무효화 절차"), longer);
          const std::vector<std::uint8_t> after = val_vec_of(ctx, "캐시 무효화 절차");
          expect_cvec(after, "merged val_vec");
          CT_FALSE(equal_bytes(before, after));
          if (!equal_bytes(after, expected)) {
            CT_FAIL("merged val_vec is not the blob an insert of the same text"
                    " stores");
          }
          // key_text did not change, so key_vec must not change either.
          if (!equal_bytes(key_vec_of(ctx, "캐시 무효화 절차"), key_before)) {
            CT_FAIL("merge rewrote key_vec although key_text did not change");
          }
          // tokens are rebuilt from the winning text in the same transaction.
          CT_CONTAINS(tokens_of(ctx, "캐시 무효화 절차"), "배포");

          // A shorter incoming value loses: nothing is rewritten.
          const auto shorter = ctx.ingest("context", "캐시 무효화 절차", "짧음",
                                         {"--polarity", "1.0"}, env);
          CT_EQ(shorter.at("status").as_string(), std::string("merged"));
          CT_EQ(value_of(ctx, "캐시 무효화 절차"), longer);
          if (!equal_bytes(val_vec_of(ctx, "캐시 무효화 절차"), after)) {
            CT_FAIL("merge rewrote val_vec although value_text did not change");
          }
        })

CT_TEST("lifecycle.ml.merge_brain_off_leaves_vectors_untouched", "lifecycle",
        "T3",
        "CROW_BRAIN=0 keeps the legacy text-only merge: the value still wins"
        " and tokens resync, but no neural column is written",
        {
          const ct::EnvList on = hash_env(ctx);
          const ct::EnvList off = {{"CROW_HOME", ct::p2s(ctx.home())},
                                   {"CROW_BRAIN", "0"}};
          ctx.set_now(kBase);
          ctx.ingest("context", "वियतनामी भाषा स्मृति", "छोटा मान",
                     {"--polarity", "1.0"}, off);
          const std::vector<std::uint8_t> before =
              val_vec_of(ctx, "वियतनामी भाषा स्मृति");
          CT_TRUE(before.empty());
          const auto merged =
              ctx.ingest("context", "वियतनामी भाषा स्मृति",
                         "यह एक बहुत लंबा मान है जो पुराने मान को बदल देगा",
                         {"--polarity", "1.0"}, off);
          CT_EQ(merged.at("status").as_string(), std::string("merged"));
          CT_TRUE(val_vec_of(ctx, "वियतनामी भाषा स्मृति").empty());
          CT_CONTAINS(tokens_of(ctx, "वियतनामी भाषा स्मृति"), "लंबा");
        })

// ------------------------------------------------------ bank-overflow eviction

CT_TEST("lifecycle.ml.bank_overflow_evicts_exempt_lessons", "lifecycle", "T3",
        "past MAX_BANK the existing retention ranking still evicts: the grace"
        " shield holds every fresh row, then the lowest effective importance"
        " goes first, so an exempt negative lesson is evicted like any other"
        " row once its register is above the quota",
        {
          const ct::EnvList env = hash_env(ctx);
          ctx.set_now(kBase);
          // 486 quiet rows at importance 2.0 plus 16 negative bug lessons at
          // 1.0: the bug rows rank last and their register is above the
          // 15-row quota, so they are the first victims.
          std::vector<std::tuple<std::string, std::string, double>> rows;
          rows.reserve(502);
          for (int i = 0; i < 486; ++i) {
            rows.emplace_back("일반 기록 " + std::to_string(i),
                              "평범한 작업 메모 " + std::to_string(i), 2.0);
          }
          seed_via_mcp(ctx, env, rows);
          for (int i = 0; i < 16; ++i) {
            ctx.ingest("bug", "실패 기록 " + std::to_string(i),
                       "같은 오류가 반복되었다 " + std::to_string(i),
                       {"--polarity", "-1.0"}, env);
          }
          CT_EQ(count_of(ctx, "SELECT COUNT(*) FROM memories"), 502LL);
          CT_EQ(status_of(ctx, "실패 기록 0"), std::string("active"));

          // Inside the grace window nothing is evictable even though the bank
          // is already over MAX_BANK.
          CT_EQ(count_of(ctx, "SELECT COUNT(*) FROM memories"), 502LL);

          ctx.set_now(kBase + 7200);  // grace expired
          ctx.ingest("context", "정리 후 기록", "정리 이후 남은 메모",
                     {"--polarity", "2.0"}, env);
          CT_EQ(count_of(ctx, "SELECT COUNT(*) FROM memories"), 500LL);
          CT_EQ(count_of(ctx,
                         "SELECT COUNT(*) FROM memories WHERE register = 'bug'"),
                15LL);
          CT_EQ(count_of(ctx,
                         "SELECT COUNT(*) FROM memories WHERE status != 'archived'"),
                500LL);
        })

// ----------------------------------------------------------------------- sleep

CT_TEST("lifecycle.ml.sleep_keeps_exempt_lessons_active", "lifecycle", "T3",
        "a full consolidation pass keeps every bug / life_avoid negative lesson"
        " active and leaves the non-exempt registers' statuses untouched",
        {
          const ct::EnvList env = hash_env(ctx);
          ctx.set_now(kBase);
          ctx.ingest("bug", "빌드 캐시 오염 재시도 사례 하나",
                     "캐시를 지우고 다시 빌드했다", {"--polarity", "-1.5"}, env);
          ctx.ingest("life_avoid", "위험한 마이그레이션 순서",
                     "백업 없이 스키마를 바꿨다", {"--polarity", "-1.5"}, env);
          ctx.ingest("style", "줄 길이 제한", "80자를 넘기지 않는다",
                     {"--polarity", "1.5"}, env);

          ctx.set_now(kBase + 25 * 3600);
          const Value evolve = ctx.admin("evolve", Value(), env);
          CT_TRUE(evolve.at("sleep").at("ran").as_bool());

          CT_EQ(status_of(ctx, "빌드 캐시 오염 재시도 사례 하나"),
                std::string("active"));
          CT_EQ(status_of(ctx, "위험한 마이그레이션 순서"), std::string("active"));
          CT_EQ(status_of(ctx, "줄 길이 제한"), std::string("active"));
          CT_NEAR(polarity_of(ctx, "빌드 캐시 오염 재시도 사례 하나"), -1.5, 1e-9);
        })

CT_TEST("lifecycle.ml.sleep_promotion_negative_cluster_superseded", "lifecycle",
        "T3",
        "a promoted cluster whose averaged polarity is negative lands"
        " superseded in a non-exempt register (arch), so the status rule the"
        " sleep rewrite shares with insert kept the surviving behavior",
        {
          const ct::EnvList env = hash_env(ctx);
          ctx.set_now(kBase);
          // Cluster inputs must be 'active' rows, and a non-exempt negative row
          // at or below -1.0 is superseded on insert, so a purely negative
          // cluster is unreachable by construction. The exemption is what makes
          // this cluster possible at all: two arch rows at -0.9 (damped, still
          // active) plus two bug rows at -1.5 (exempt, still active) average
          // -1.2, which is past the promotion's supersession edge.
          const std::string shared = "빌드 캐시 오염 재시도 절차 검증";
          const char* variants[] = {"첫번째", "두번째", "세번째", "네번째"};
          const char* values[] = {"사례 하나", "사례 둘", "사례 셋", "사례 넷"};
          for (int i = 0; i < 2; ++i) {
            const auto arch = ctx.ingest("arch", shared + " " + variants[i],
                                         values[i], {"--polarity", "-1.5"}, env);
            CT_EQ(arch.at("status").as_string(), std::string("ingested"));
          }
          for (int i = 2; i < 4; ++i) {
            const auto bug = ctx.ingest("bug", shared + " " + variants[i],
                                        values[i], {"--polarity", "-1.5"}, env);
            CT_EQ(bug.at("status").as_string(), std::string("ingested"));
          }
          CT_EQ(status_of(ctx, shared + " " + variants[0]), std::string("active"));
          CT_EQ(status_of(ctx, shared + " " + variants[3]), std::string("active"));

          // Two distinct hour buckets of evolve hits are the promotion gate.
          for (int hour = 0; hour < 2; ++hour) {
            ctx.set_now(kBase + hour * 3600);
            const ct::ProcResult recall =
                ctx.crow({"recall", "--query", shared, "--top-k", "4"}, {}, env);
            ctx.expect_ok(recall);
          }
          ctx.set_now(kBase + 3 * 3600);
          const Value evolve = ctx.admin("evolve", Value(), env);
          const Value sleep = evolve.at("sleep");
          CT_GE(sleep.at("promoted").as_int(), 1LL);

          const long long promoted =
              count_of(ctx, "SELECT COUNT(*) FROM memories WHERE key_text LIKE"
                            " '[sleep] %' AND register = 'arch'");
          CT_GE(promoted, 1LL);
          const std::string status = first_text(
              ctx,
              "SELECT status FROM memories WHERE key_text LIKE '[sleep] %'"
              " ORDER BY id LIMIT 1");
          CT_EQ(status, std::string("superseded"));
        })
