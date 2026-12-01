// Tier 3 multilingual migration and artifact-governance contract.
//
// Pre-state = the frozen pre-multilingual user home
// (fixtures/multilingual/legacy_native_v15/crow.db, produced by the v1.5.0
// binary with the vendored potion model; see make_legacy_fixture.py). The
// binding decisions: token migration is model-independent and runs in bounded
// hook/install/upgrade paths, all rows convert in ONE transaction, a crash
// rolls back (never a mixed state), missing models never re-embed and never
// write hash vectors into an existing model space, and hash projection only
// has identity on a fresh/explicit hash-only home.
#include <algorithm>
#include <chrono>
#include <cmath>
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
using ct::MlCorpus;

const char* kPotionFiles[3][2] = {
    {"model.safetensors",
     "f65d0f325faadc1e121c319e2faa41170d3fa07d8c89abd48ca5358d9a223de2"},
    {"vocab.txt",
     "1394523a67ddd404a825428018c0582a6998bcfa044ecbcbf1f4d71adb94c61c"},
    {"config.json",
     "2a6ac0e9aaa356a68a5688070db78fc3a464fefe85d2f06a1905ce3718687553"},
};

ct::fs::path repo_models_dir() {
  return ct::path_from_utf8(CT_FIXTURE_DIR).parent_path().parent_path() /
         "models" / "potion-base-8M";
}

void install_potion_model(const ct::fs::path& home) {
  const ct::fs::path src = repo_models_dir();
  for (const auto& file : kPotionFiles) {
    const ct::fs::path in = src / file[0];
    if (!ct::file_exists(in)) {
      CT_FAIL(std::string("vendored model file missing: ") +
              ct::path_to_utf8(in));
    }
    const std::string bytes = ct::read_file(in);
    CT_EQ(ct::sha256_hex(bytes), std::string(file[1]));
    ct::write_file(home / "models" / "potion-base-8M" / file[0], bytes);
  }
}

ct::fs::path legacy_fixture_db() {
  return ct::path_from_utf8(CT_FIXTURE_DIR) / "multilingual" /
         "legacy_native_v15" / "crow.db";
}

void install_legacy_fixture(const ct::fs::path& home) {
  const ct::fs::path fixture = legacy_fixture_db();
  CT_TRUE(ct::file_exists(fixture));
  ct::write_file(home / "crow.db", ct::read_file(fixture));
}

// Per-row neural/token state of a home database: the migration claims are
// proved by comparing these byte-for-byte before and after a trigger.
struct RowState {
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
                         "SELECT entry_uid, tokens, key_vec, val_vec"
                         " FROM memories",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("cannot read memories: ") + sqlite3_errmsg(db));
  }
  auto copy_blob = [&](int column, std::string* dst) {
    // The tokens column is TEXT (schema `tokens TEXT`) and the vector
    // columns are BLOB; both expose their raw bytes through column_blob,
    // so accept either storage class or a converted row never registers.
    const int type = sqlite3_column_type(stmt, column);
    if (type != SQLITE_BLOB && type != SQLITE_TEXT) return;
    const auto* bytes =
        static_cast<const char*>(sqlite3_column_blob(stmt, column));
    const int size = sqlite3_column_bytes(stmt, column);
    if (bytes != nullptr && size > 0) dst->assign(bytes, bytes + size);
  };
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    RowState row;
    copy_blob(1, &row.tokens);
    copy_blob(2, &row.key_vec);
    copy_blob(3, &row.val_vec);
    out[reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0))] = row;
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return out;
}

// Returns the number of rows whose bytes changed. Fails on a torn state: rows
// must convert uniformly (all old or all new), never half and half.
std::size_t expect_uniform_change(const std::map<std::string, RowState>& before,
                                  const std::map<std::string, RowState>& after,
                                  const char* what) {
  CT_EQ(after.size(), before.size());
  std::size_t changed = 0;
  for (const auto& [uid, row] : before) {
    auto it = after.find(uid);
    if (it == after.end()) CT_FAIL("row vanished during migration: " + uid);
    if (it->second.tokens != row.tokens) ++changed;
  }
  if (changed != 0 && changed != before.size()) {
    CT_FAIL(std::string("torn token migration (") + what + "): " +
            std::to_string(changed) + "/" + std::to_string(before.size()) +
            " rows converted - atomicity broken");
  }
  return changed;
}

// Same per-row comparison as expect_uniform_change, without its uniformity
// verdict: under the canonical-blob contract (R4-C4) a legacy row whose
// token blob already equals the canonical form legitimately keeps its bytes,
// so "which rows changed" is no longer a state marker.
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
    if (it == after.end()) {
      CT_FAIL(std::string("row vanished (") + what + "): " + uid);
    }
    if (it->second.key_vec != row.key_vec ||
        it->second.val_vec != row.val_vec) {
      CT_FAIL(std::string("vector rewritten (") + what + "): " + uid);
    }
  }
}

std::string read_meta(const ct::fs::path& home, const char* key) {
  sqlite3* db = nullptr;
  std::string out;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) == SQLITE_OK) {
    sqlite3_stmt* stmt = nullptr;
    const std::string sql = std::string("SELECT value FROM brain_meta WHERE"
                                        " key = '") + key + "'";
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) == SQLITE_OK &&
        sqlite3_step(stmt) == SQLITE_ROW) {
      const auto* text = sqlite3_column_text(stmt, 0);
      if (text != nullptr) out = reinterpret_cast<const char*>(text);
    }
    sqlite3_finalize(stmt);
    sqlite3_close(db);
  }
  return out;
}

void clear_meta(const ct::fs::path& home, const char* key) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("clear_meta cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, "DELETE FROM brain_meta WHERE key = ?", -1,
                         &stmt, nullptr) == SQLITE_OK) {
    sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
    (void)sqlite3_step(stmt);
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
}

// R4-C4 proof that a migration left the canonical token blob on EVERY row:
// drop the persisted tokenizer version, run one more migration pass, and
// require that pass to rewrite zero token bytes. A single non-canonical row
// left behind would change bytes here. Per-row byte deltas are deliberately
// not the proof any more: a legacy blob that already equals
// text::tokens_blob keeps its bytes.
void expect_canonical_conversion(ct::Context& ctx, const ct::fs::path& home,
                                 const ct::EnvList& env,
                                 const std::string& tag) {
  CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
  clear_meta(home, "tokenizer_version");
  const auto before = snapshot_rows(home);
  const std::string payload =
      ct::obj({{"lastUserInput", ct::json::Value::string("canon " + tag)},
               {"conversationId", ct::json::Value::string("canon-" + tag)}})
          .dump();
  ct::ProcResult hook = ctx.hook("pre-invocation", "text", payload, env);
  ctx.expect_ok(hook);
  CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
  const auto after = snapshot_rows(home);
  const std::size_t rewritten = count_token_changes(before, after);
  if (rewritten != 0) {
    CT_FAIL("non-canonical token blob after " + tag + ": " +
            std::to_string(rewritten) +
            " rows rewritten by the verifying migration pass");
  }
}

}  // namespace

// ------------------------------------------------------ golden fixture checks

CT_TEST("tier3.ml.golden_fixture_integrity", "tier3", "1",
        "goldens cover the frozen corpus, respect the 1024-piece cap, pin zero"
        " [UNK] on the recall corpus and carry 182 unit 256-f32 vectors",
        {
          const ct::fs::path dir =
              ct::path_from_utf8(CT_FIXTURE_DIR) / "multilingual";
          const MlCorpus c = ct::load_ml_corpus();
          const Value ids =
              ct::json::parse(ct::read_file(dir / "goldens_token_ids.json"));
          const Value vecs =
              ct::json::parse(ct::read_file(dir / "goldens_vectors.json"));
          const Value meta =
              ct::json::parse(ct::read_file(dir / "golden_metadata.json"));

          // Provenance pins must match the frozen reference exactly.
          CT_EQ(ids.at("tokenizer_sha256").as_string(),
                std::string("169193dd66d750ee493719971bb325ecd35347fe2145d1e7e"
                            "b4b863f7b5a19c0"));
          CT_EQ(ids.at("tokenizer_sha256").as_string(),
                meta.at("reference").at("tokenizer_sha256").as_string());
          CT_EQ(vecs.at("model_sha256").as_string(),
                std::string("e5709f744dde2ccdff6799e608308765cb55f7ca9287f33f3"
                            "8bfe2d4a965b3d0"));
          CT_EQ(meta.at("reference").at("model_sha256").as_string(),
                vecs.at("model_sha256").as_string());

          const Value& texts = ids.at("texts");
          for (const auto& m : c.memories) {
            for (const char* field : {"key", "value"}) {
              const std::string label = "mem:" + m.id + ":" + field;
              CT_TRUE(texts.has(label));
              const Value& g = texts.at(label);
              const std::string want =
                  (std::string(field) == "key") ? m.key : m.value;
              if (g.at("text").as_string() != want) {
                CT_FAIL("golden text drifted from corpus for " + label);
              }
              CT_EQ(g.at("unk_count").as_int(), 0LL);
            }
            for (const char* kind : {"exact", "paraphrase", "cross"}) {
              const std::string label = "q:" + m.id + ":" + kind;
              CT_TRUE(texts.has(label));
              CT_EQ(texts.at(label).at("unk_count").as_int(), 0LL);
            }
          }
          // Truncation case: exactly the declared cap, tail dropped.
          const Value& trunc = texts.at("trunc:repeat_pangram");
          CT_TRUE(trunc.at("truncated").as_bool());
          CT_GT(trunc.at("n_pieces_full").as_int(), 1024LL);
          CT_EQ(trunc.at("ids").size(), std::size_t(1024));
          // Reference [UNK] is confined to declared normalization probes.
          for (const auto& label : ids.at("texts_with_reference_unk").items()) {
            CT_STARTS_WITH(label.as_string(), "edge:");
          }
          // Vector goldens: 256 finite unit vectors (memories + edges + mixed).
          const Value& vectors = vecs.at("vectors");
          CT_EQ(vectors.size(), std::size_t(182));
          for (const auto& [label, v] : vectors.members()) {
            CT_EQ(v.size(), std::size_t(256));
            double norm2 = 0.0;
            for (std::size_t i = 0; i < 256; ++i) {
              const double x = v[i].as_number();
              CT_TRUE(std::isfinite(x));
              norm2 += x * x;
            }
            CT_NEAR(std::sqrt(norm2), 1.0, 1e-3);
          }
        })

// --------------------------------------------------- legacy home recall path

CT_TEST("tier3.ml.legacy_home_exact_recall_all_languages", "tier3", "T6",
        "a frozen pre-multilingual home serves all 75 exact queries top-1 in"
        " every language after conversion or pending re-derivation",
        {
          const MlCorpus c = ct::load_ml_corpus();
          const ct::fs::path home = ctx.make_home("legacy_recall");
          install_legacy_fixture(home);
          install_potion_model(home);
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
          for (const auto& m : c.memories) {
            Value hits = ct::ml_recall(ctx, m.exact, 3, env);
            const int rank = ct::ml_rank_of(hits, m.key);
            if (rank != 0) {
              CT_FAIL("legacy home exact recall " + m.id + " (" + m.lang +
                      ") rank=" + std::to_string(rank));
            }
          }
          ctx.report("legacy home exact 75/75");
        })

CT_TEST("tier3.ml.hook_only_token_upgrade_atomic", "tier3", "T6",
        "a hook alone converts 100% of legacy row tokens in one atomic step,"
        " then opens are stable no-ops",
        {
          const MlCorpus c = ct::load_ml_corpus();
          const ct::fs::path home = ctx.make_home("legacy_hook_upgrade");
          install_legacy_fixture(home);
          install_potion_model(home);
          const auto before = snapshot_rows(home);
          CT_EQ(before.size(), std::size_t(75));

          // The Thai prompt forces changed-script tokenization on the hook path.
          const std::string prompt = c.memories[63].exact;  // ml.ru.4
          const ct::EnvList env = ctx.env_with({{"CROW_HOME", ct::p2s(home)}});
          const std::string payload =
              ct::obj({{"lastUserInput", ct::json::Value::string(prompt)},
                       {"conversationId", ct::json::Value::string("mig-1")}})
                  .dump();
          ct::ProcResult hook = ctx.hook("pre-invocation", "text", payload, env);
          ctx.expect_ok(hook);
          ctx.report("ml.hook mig-1 out_len=" + std::to_string(hook.out.size()) +
                     " payload_len=" + std::to_string(payload.size()));
          CT_CONTAINS(hook.out, c.memories[63].value);

          const auto after = snapshot_rows(home);
          const std::size_t changed = count_token_changes(before, after);
          CT_GT(changed, 0);  // the frozen pre-T6 blobs are pre-canonical
          CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
          // R4-C4: "100% converted" means every row carries the canonical
          // token blob (text::tokens_blob). A legacy blob that already
          // equals it keeps its bytes, so the proof is a verifying
          // migration pass rewriting zero bytes, not a per-row byte delta.
          expect_canonical_conversion(ctx, home, env, "hook-only upgrade");

          // A repeat run is a no-op on the persisted database.
          const std::uint64_t size1 = ct::file_size(home / "crow.db");
          const std::int64_t mtime1 = ct::file_mtime_ticks(home / "crow.db");
          ct::ProcResult again = ctx.hook(
              "pre-invocation", "text",
              ct::obj({{"lastUserInput", ct::json::Value::string(prompt)},
                       {"conversationId", ct::json::Value::string("mig-2")}})
                  .dump(),
              env);
          ctx.expect_ok(again);
          CT_EQ(ct::file_size(home / "crow.db"), size1);
          CT_EQ(ct::file_mtime_ticks(home / "crow.db"), mtime1);

          // Changed-script exact recall passes on the converted home.
          for (int i : {63, 30, 15}) {
            Value hits = ct::ml_recall(ctx, c.memories[i].exact, 3,
                                       {{"CROW_HOME", ct::p2s(home)}});
            CT_EQ(ct::ml_rank_of(hits, c.memories[i].key), 0);
          }
        })

CT_TEST("tier3.ml.migration_crash_never_tears_state", "tier3", "T6",
        "killing the migration trigger at any point leaves all rows uniformly"
        " old or uniformly new - never a mixed state",
        {
          const MlCorpus c = ct::load_ml_corpus();
          const std::string prompt = c.memories[30].exact;  // ja
          const std::string payload =
              ct::obj({{"lastUserInput", ct::json::Value::string(prompt)},
                       {"conversationId", ct::json::Value::string("crash")}})
                  .dump();
          for (int delay_ms : {1, 6, 20, 55, 120}) {
            const std::string tag = "crash_" + std::to_string(delay_ms);
            const ct::fs::path home = ctx.make_home(tag);
            install_legacy_fixture(home);
            install_potion_model(home);
            const auto before = snapshot_rows(home);

            ct::ChildSession child(
                ctx.binary(), {"hook", "pre-invocation", "--format", "text"},
                ctx.env_with({{"CROW_HOME", ct::p2s(home)}}), home);
            child.write_line(payload);
            std::this_thread::sleep_for(
                std::chrono::milliseconds(delay_ms));
            child.terminate();

            const auto after = snapshot_rows(home);
            const std::size_t changed = count_token_changes(before, after);
            const std::string version = read_meta(home, "tokenizer_version");
            ctx.report("ml.crash delay=" + std::to_string(delay_ms) +
                       "ms changed=" + std::to_string(changed) + "/" +
                       std::to_string(before.size()) + " version=" +
                       (version.empty() ? std::string("absent") : version));
            // Torn-state contract under the canonical-blob migration
            // (R4-C4): a partial byte change may only ever accompany the
            // atomic version flip to the canonical generation, and a
            // committed flip must leave every row canonical - a verifying
            // migration pass rewrites zero bytes. Rows whose legacy blob
            // already equals the canonical form keep their bytes in both
            // states.
            if (changed != 0) {
              CT_EQ(version, std::string("3"));
            }
            if (version == "3") {
              expect_canonical_conversion(
                  ctx, home, ctx.env_with({{"CROW_HOME", ct::p2s(home)}}), tag);
            }

            // Whatever happened, the bank still serves exact recall.
            Value hits = ct::ml_recall(ctx, c.memories[30].exact, 3,
                                       {{"CROW_HOME", ct::p2s(home)}});
            CT_EQ(ct::ml_rank_of(hits, c.memories[30].key), 0);
          }
        })

// ------------------------------------------------------- hash-space guarding

CT_TEST("tier3.ml.missing_model_no_hash_contamination", "tier3", "T7",
        "without the model, existing rows keep their vectors byte-identically"
        " and new ingests store text only - never hash vectors in a model space",
        {
          const MlCorpus c = ct::load_ml_corpus();
          for (const char* tag : {"missing_model", "missing_model_crow_no_model"}) {
            const ct::fs::path home = ctx.make_home(tag);
            install_legacy_fixture(home);
            // No models/ directory on purpose.
            const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                     {"CROW_NO_MODEL", "1"}};
            const auto before = snapshot_rows(home);
            CT_EQ(before.size(), std::size_t(75));

            // Lexical service survives the missing model.
            for (int i : {0, 20, 45, 63}) {
              Value hits = ct::ml_recall(ctx, c.memories[i].exact, 3, env);
              CT_EQ(ct::ml_rank_of(hits, c.memories[i].key), 0);
            }

            // Text storage survives; neural writes must not happen.
            ctx.ingest("context", std::string("fresh row ") + tag,
                       "한국어와 English 혼합 저장", {"--polarity", "1.0"}, env);

            const auto after = snapshot_rows(home);
            for (const auto& [uid, row] : before) {
              auto it = after.find(uid);
              CT_TRUE(it != after.end());
              if (it->second.key_vec != row.key_vec ||
                  it->second.val_vec != row.val_vec) {
                CT_FAIL(std::string(tag) +
                        ": existing vector rewritten without a model");
              }
            }
            bool found = false;
            for (const auto& [uid, row] : after) {
              if (before.count(uid) != 0) continue;
              found = true;
              CT_TRUE(row.key_vec.empty());
              CT_TRUE(row.val_vec.empty());
            }
            CT_TRUE(found);
            ctx.report(std::string("ml.no_hash_contamination ") + tag + " ok");
          }
        })

CT_TEST("tier3.ml.hash_projection_only_fresh_home", "tier3", "T7",
        "the deterministic hash tier writes vectors only on a fresh"
        " hash-only home, never inside an existing model space",
        {
          // Fresh home: hash projection has explicit identity here.
          for (const char* tag : {"fresh_hash", "fresh_hash_no_model_env"}) {
            const ct::fs::path home = ctx.make_home(tag);
            ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
            if (std::string(tag).find("no_model_env") != std::string::npos) {
              env.emplace_back("CROW_NO_MODEL", "1");
            }
            ctx.ingest("context", "hash probe", "distinct hash probe body",
                       {"--polarity", "1.0"}, env);
            const auto rows = snapshot_rows(home);
            CT_EQ(rows.size(), std::size_t(1));
            CT_FALSE(rows.begin()->second.key_vec.empty());
            CT_FALSE(rows.begin()->second.val_vec.empty());
            CT_NE(rows.begin()->second.key_vec,
                  rows.begin()->second.val_vec);
          }
        })


// ---------------------------------------------------- T6 added coverage

namespace {

// Bulk-seeds `extra` additional legacy-shaped rows (single-space token blob,
// no vector columns) straight through sqlite3, so a 500-row migration
// wall-clock can be measured without spawning hundreds of CLI processes.
void bulk_seed_legacy_rows(const ct::fs::path& home, int extra) {
  sqlite3* db = nullptr;
  const std::string path = ct::p2s(home / "crow.db");
  if (sqlite3_open(path.c_str(), &db) != SQLITE_OK) {
    CT_FAIL("bulk seed cannot open home database: " + path);
  }
  sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(
          db,
          "INSERT INTO memories (entry_uid, register, key_text, value_text,"
          " polarity_net, importance, ingest_count, status, created_at,"
          " updated_at, tokens) VALUES (?, ?, ?, ?, 1.0, 1.0, 1, 'active',"
          " 1763000000.0, 1763000000.0, ?)",
          -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("bulk seed prepare failed: ") + sqlite3_errmsg(db));
  }
  static const char* kRegs[5] = {"style", "bug", "arch", "context",
                                 "life_pref"};
  for (int i = 0; i < extra; ++i) {
    const std::string uid = "bulkseed" + std::to_string(100000 + i);
    const std::string key = "bulk seed key " + std::to_string(i);
    const std::string value = "bulk seed value " + std::to_string(i);
    const std::string tokens = "bulk seed key " + std::to_string(i) +
                               " bulk seed value " + std::to_string(i);
    sqlite3_bind_text(stmt, 1, uid.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, kRegs[i % 5], -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 3, key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, value.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 5, tokens.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) != SQLITE_DONE) {
      CT_FAIL(std::string("bulk seed insert failed: ") + sqlite3_errmsg(db));
    }
    sqlite3_reset(stmt);
    sqlite3_clear_bindings(stmt);
  }
  sqlite3_finalize(stmt);
  sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
  sqlite3_close(db);
}

// Holds an open BEGIN IMMEDIATE transaction on the home database until the
// returned handle is closed, so child processes hit a genuinely contended
// write lock (the retry/pending path, exercised through the bounded hook).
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
      CT_FAIL(std::string("write lock BEGIN failed: ") +
              sqlite3_errmsg(lock.db));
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

}  // namespace

CT_TEST("tier3.ml.token_migration_wall_clock_500_rows", "tier3", "T6",
        "converting a 500-row legacy bank completes within the 5 s old-bank"
        " migration budget and flips the persisted version for every row",
        {
          const MlCorpus c = ct::load_ml_corpus();
          const ct::fs::path home = ctx.make_home("legacy_500");
          install_legacy_fixture(home);
          install_potion_model(home);
          bulk_seed_legacy_rows(home, 425);

          const auto before = snapshot_rows(home);
          CT_EQ(before.size(), std::size_t(500));

          const auto started = std::chrono::steady_clock::now();
          Value hits = ct::ml_recall(ctx, c.memories[0].exact, 3,
                                     {{"CROW_HOME", ct::p2s(home)}});
          const double elapsed_ms =
              std::chrono::duration<double, std::milli>(
                  std::chrono::steady_clock::now() - started)
                  .count();
          CT_EQ(ct::ml_rank_of(hits, c.memories[0].key), 0);
          CT_TRUE(elapsed_ms <= 5000.0);
          ctx.report("ml.500row migration " +
                     std::to_string(static_cast<int>(elapsed_ms)) + "ms");

          CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
          const auto after = snapshot_rows(home);
          CT_GT(count_token_changes(before, after), 0);
          // R4-C4: all 500 rows carry the canonical token blob after the
          // first open - a verifying migration pass rewrites zero bytes.
          expect_canonical_conversion(ctx, home, {{"CROW_HOME", ct::p2s(home)}},
                                      "500-row upgrade");
        })

CT_TEST("tier3.ml.token_migration_pending_under_lock", "tier3", "T6",
        "a hook facing a contended write lock stays fail-open, leaves the"
        " legacy rows untouched, and the next open completes the conversion",
        {
          const MlCorpus c = ct::load_ml_corpus();
          const ct::fs::path home = ctx.make_home("legacy_locked");
          install_legacy_fixture(home);
          install_potion_model(home);
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
          const auto before = snapshot_rows(home);

          {
            WriteLock lock = WriteLock::hold(home);
            const std::string payload =
                ct::obj({{"lastUserInput",
                          ct::json::Value::string(c.memories[30].exact)},
                         {"conversationId", ct::json::Value::string("lock-1")}})
                    .dump();
            ct::ProcResult hook = ctx.hook("pre-invocation", "text", payload, env);
            ctx.expect_ok(hook);  // bounded retries exhausted: fail-open
            const auto during = snapshot_rows(home);
            const std::size_t changed =
                expect_uniform_change(before, during, "locked upgrade");
            if (changed != 0) {
              CT_FAIL("contended migration wrote a partial state (" +
                      std::to_string(changed) + " rows)");
            }
            if (!read_meta(home, "tokenizer_version").empty()) {
              CT_FAIL("contended migration flipped the version");
            }
          }  // lock released

          Value hits = ct::ml_recall(ctx, c.memories[30].exact, 3, env);
          CT_EQ(ct::ml_rank_of(hits, c.memories[30].key), 0);
          CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
          const auto after = snapshot_rows(home);
          CT_GT(count_token_changes(before, after), 0);
          // R4-C4: the post-lock completion converted every row to the
          // canonical blob (verifying pass rewrites zero bytes).
          expect_canonical_conversion(ctx, home, env, "post-lock upgrade");
          ctx.report("ml.locked-open pending then converted ok");
        })

CT_TEST("tier3.ml.second_open_noop_persisted_bytes", "tier3", "T6",
        "after the first open converts the bank, a second open changes no"
        " byte of crow.db and keeps both identities recorded",
        {
          const MlCorpus c = ct::load_ml_corpus();
          const ct::fs::path home = ctx.make_home("legacy_noop");
          install_legacy_fixture(home);
          install_potion_model(home);
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};

          Value hits = ct::ml_recall(ctx, c.memories[10].exact, 3, env);
          CT_EQ(ct::ml_rank_of(hits, c.memories[10].key), 0);
          const std::string digest1 =
              ct::sha256_hex(ct::read_file(home / "crow.db"));

          for (int i = 0; i < 2; ++i) {
            hits = ct::ml_recall(ctx, c.memories[20].exact, 3, env);
            CT_EQ(ct::ml_rank_of(hits, c.memories[20].key), 0);
          }
          const std::string digest2 =
              ct::sha256_hex(ct::read_file(home / "crow.db"));
          CT_EQ(digest2, digest1);
          CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
          CT_EQ(read_meta(home, "encoder_identity"),
                std::string("potion-base-8M"));
          ctx.report("ml.second-open byte-identical no-op ok");
        })

// ---------------------------------------------------- T7 surface guards
//
// The T7 contract at the three surfaces: hooks are bounded opens (token
// migration only, never a vector re-embedding) and stay fail-open; CLI and
// MCP prepare the active space before neural use (the explicit hash -> model
// promotion open-maintenance leaves to a surface); pending/mismatch stores
// text only while every existing vector stays byte-identical.

CT_TEST("tier3.ml.hook_bounded_cli_promotes_hash_home", "tier3", "T7",
        "a hook leaves an explicit hash-identity home byte-untouched while"
        " the next CLI neural use promotes it into the installed model space",
        {
          const MlCorpus c = ct::load_ml_corpus();
          const ct::fs::path home = ctx.make_home("t7_hash_promotion");
          install_potion_model(home);

          // Phase 1: a fresh hash-only home. CROW_NO_MODEL pins the hash
          // projection even with the model present; the first vector write
          // stamps the explicit "hash" identity.
          const ct::EnvList hash_env = {
              {"CROW_HOME", ct::p2s(home)}, {"CROW_NO_MODEL", "1"}};
          ctx.ingest("context", "다국어 정확 회상", "한국어 exact probe value",
                     {"--polarity", "1.0"}, hash_env);
          CT_EQ(read_meta(home, "encoder_identity"), std::string("hash"));
          const auto before = snapshot_rows(home);
          CT_EQ(before.size(), std::size_t(1));

          // Phase 2: the hook runs with the model active (mismatch state).
          // The bounded open must keep the identity and every vector byte.
          const ct::EnvList model_env = {{"CROW_HOME", ct::p2s(home)}};
          const std::string payload =
              ct::obj({{"lastUserInput", ct::json::Value::string("메모리 조회")},
                       {"conversationId", ct::json::Value::string("t7-1")}})
                  .dump();
          ct::ProcResult hook =
              ctx.hook("pre-invocation", "text", payload, model_env);
          ctx.expect_ok(hook);
          CT_EQ(read_meta(home, "encoder_identity"), std::string("hash"));
          const auto after_hook = snapshot_rows(home);
          CT_EQ(after_hook.size(), before.size());
          for (const auto& [uid, row] : before) {
            auto it = after_hook.find(uid);
            CT_TRUE(it != after_hook.end());
            CT_EQ(it->second.key_vec, row.key_vec);
            CT_EQ(it->second.val_vec, row.val_vec);
          }

          // Phase 3: the next CLI neural use promotes the space, then serves
          // exact recall on the promoted home.
          Value hits = ct::ml_recall(ctx, "다국어 정확 회상", 3, model_env);
          CT_EQ(ct::ml_rank_of(hits, "다국어 정확 회상"), 0);
          CT_EQ(read_meta(home, "encoder_identity"),
                std::string("potion-base-8M"));
          CT_TRUE(read_meta(home, "migration_pending").empty());
          const auto after_cli = snapshot_rows(home);
          CT_EQ(after_cli.size(), before.size());
          bool rewritten = false;
          for (const auto& [uid, row] : before) {
            auto it = after_cli.find(uid);
            CT_TRUE(it != after_cli.end());
            if (it->second.key_vec != row.key_vec) rewritten = true;
            CT_FALSE(it->second.key_vec.empty());
            CT_FALSE(it->second.val_vec.empty());
          }
          CT_TRUE(rewritten);
          ctx.report("ml.t7 hook bounded, CLI promoted hash home ok");
        })

CT_TEST("tier3.ml.hook_post_tool_pending_stores_text_only", "tier3", "T7",
        "post-tool ingest in a hash/model mismatch stores the text row, keeps"
        " every existing vector byte-identical, never flips the identity and"
        " exits 0",
        {
          const ct::fs::path home = ctx.make_home("t7_posttool_guard");
          install_potion_model(home);
          const ct::EnvList hash_env = {
              {"CROW_HOME", ct::p2s(home)}, {"CROW_NO_MODEL", "1"}};
          ctx.ingest("context", "기존 해시 행", "원본 저장 값",
                     {"--polarity", "1.0"}, hash_env);
          CT_EQ(read_meta(home, "encoder_identity"), std::string("hash"));
          const auto before = snapshot_rows(home);
          CT_EQ(before.size(), std::size_t(1));

          // Mismatch state: the model is active, the identity still says
          // "hash". The hook must store text only and stay fail-open.
          const ct::EnvList model_env = {{"CROW_HOME", ct::p2s(home)}};
          const std::string payload =
              ct::obj(
                  {{"command", ct::json::Value::string("cmake --build build")},
                   {"exit_code", ct::json::Value::integer(0)}})
                  .dump();
          ct::ProcResult hook = ctx.hook("post-tool", "text", payload, model_env);
          ctx.expect_ok(hook);

          const auto after = snapshot_rows(home);
          CT_EQ(after.size(), before.size() + 1);
          for (const auto& [uid, row] : before) {
            auto it = after.find(uid);
            CT_TRUE(it != after.end());
            CT_EQ(it->second.key_vec, row.key_vec);
            CT_EQ(it->second.val_vec, row.val_vec);
          }
          std::size_t new_rows = 0;
          for (const auto& [uid, row] : after) {
            if (before.count(uid) != 0) continue;
            ++new_rows;
            CT_TRUE(row.key_vec.empty());
            CT_TRUE(row.val_vec.empty());
          }
          CT_EQ(new_rows, std::size_t(1));
          CT_EQ(read_meta(home, "encoder_identity"), std::string("hash"));
          ctx.report("ml.t7 post-tool pending stores text only ok");
        })

CT_TEST("tier3.ml.mcp_missing_model_guard", "tier3", "T7",
        "an MCP session without a model stores text-only ingests, keeps the"
        " legacy vectors byte-identical and serves exact multilingual recall",
        {
          const MlCorpus c = ct::load_ml_corpus();
          const ct::fs::path home = ctx.make_home("t7_mcp_missing");
          install_legacy_fixture(home);
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_NO_MODEL", "1"}};
          const auto before = snapshot_rows(home);
          CT_EQ(before.size(), std::size_t(75));

          std::vector<ct::json::Value> reqs;
          {
            Value args = Value::object();
            args.set("key", Value::string("mcp 보호 행"));
            args.set("value", Value::string("텍스트만 저장되는 값"));
            args.set("register", Value::string("context"));
            args.set("polarity", Value::number(1.0));
            Value params = Value::object();
            params.set("name", Value::string("crow_ingest"));
            params.set("arguments", std::move(args));
            reqs.push_back(ct::mcp_request(1, "tools/call", std::move(params)));
          }
          for (int id : {2, 3}) {
            const auto& m = c.memories[id == 2 ? 0 : 63];
            Value args = Value::object();
            args.set("query", Value::string(m.exact));
            args.set("top_k", Value::integer(3));
            Value params = Value::object();
            params.set("name", Value::string("crow_recall"));
            params.set("arguments", std::move(args));
            reqs.push_back(
                ct::mcp_request(id, "tools/call", std::move(params)));
          }
          ct::McpResult r = ct::mcp_roundtrip(ctx, reqs, env);
          CT_EQ(r.exit_code, 0);

          // The MCP open ran the token migration and marked the unverifiable
          // model space; it never wrote a hash vector into it.
          CT_EQ(read_meta(home, "tokenizer_version"), std::string("3"));
          CT_EQ(read_meta(home, "encoder_identity"),
                std::string("unknown-model"));

          const Value& ingest_tool = ct::mcp_by_id(r, 1).at("result");
          CT_FALSE(ingest_tool.at("isError").as_bool());

          const auto after = snapshot_rows(home);
          CT_EQ(after.size(), before.size() + 1);
          for (const auto& [uid, row] : before) {
            auto it = after.find(uid);
            CT_TRUE(it != after.end());
            CT_EQ(it->second.key_vec, row.key_vec);
            CT_EQ(it->second.val_vec, row.val_vec);
          }
          std::size_t new_rows = 0;
          for (const auto& [uid, row] : after) {
            if (before.count(uid) != 0) continue;
            ++new_rows;
            CT_TRUE(row.key_vec.empty());
            CT_TRUE(row.val_vec.empty());
          }
          CT_EQ(new_rows, std::size_t(1));

          for (int id : {2, 3}) {
            const auto& m = c.memories[id == 2 ? 0 : 63];
            const Value& tool = ct::mcp_by_id(r, id).at("result");
            CT_FALSE(tool.at("isError").as_bool());
            Value hints =
                ct::json::parse(tool.at("content")[0].at("text").as_string());
            if (ct::ml_rank_of(hints, m.key) != 0) {
              CT_FAIL("MCP missing-model exact recall " + m.id + " rank!=0");
            }
          }
          ctx.report("ml.t7 MCP missing-model text-only + lexical ok");
        })

// ---------------------------------------------------- T8 added coverage

namespace {

// The entry_uid of the row stored under `key`, read straight from the
// database (uids are not part of the CLI ingest stdout contract).
std::string uid_of_key(const ct::fs::path& home, const std::string& key) {
  sqlite3* db = nullptr;
  std::string out;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) == SQLITE_OK) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db,
                           "SELECT entry_uid FROM memories WHERE key_text = ?",
                           -1, &stmt, nullptr) == SQLITE_OK) {
      sqlite3_bind_text(stmt, 1, key.c_str(), -1, SQLITE_TRANSIENT);
      if (sqlite3_step(stmt) == SQLITE_ROW) {
        const auto* text = sqlite3_column_text(stmt, 0);
        if (text != nullptr) out = reinterpret_cast<const char*>(text);
      }
    }
    sqlite3_finalize(stmt);
    sqlite3_close(db);
  }
  if (out.empty()) {
    CT_FAIL("uid_of_key: no row for key " + key);
  }
  return out;
}

// Upserts one synapse edge so the diffusion strength is pinned independently
// of the wiring writers (same shape as the cofire fixture's seed_edge).
// `fired_at` is the edge's last-firing clock: an INSERT carries it (the CfC
// availability of a freshly wired edge is what makes it spread), while the
// ON CONFLICT arm deliberately keeps the row's stored firing time, matching
// the wiring writers' homeostasis.
void upsert_synapse_edge(const ct::fs::path& home, const std::string& src,
                         const std::string& dst, const char* type,
                         double weight, double fired_at = 0.0) {
  sqlite3* db = nullptr;
  if (sqlite3_open(ct::p2s(home / "crow.db").c_str(), &db) != SQLITE_OK) {
    CT_FAIL("upsert_synapse_edge cannot open home database");
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "INSERT INTO synapses (src_uid, dst_uid, edge_type,"
                         " weight, eligibility, last_fired_at)"
                         " VALUES (?, ?, ?, ?, 0.0, ?)"
                         " ON CONFLICT(src_uid, dst_uid, edge_type) DO UPDATE"
                         " SET weight = excluded.weight",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("upsert_synapse_edge prepare failed: ") +
            sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, src.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, dst.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 3, type, -1, SQLITE_TRANSIENT);
  sqlite3_bind_double(stmt, 4, weight);
  sqlite3_bind_double(stmt, 5, fired_at);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    CT_FAIL(std::string("upsert_synapse_edge insert failed: ") +
            sqlite3_errmsg(db));
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
}

const Value* hint_of_key(const Value& hits, const std::string& key) {
  if (!hits.is_array()) return nullptr;
  for (std::size_t i = 0; i < hits.size(); ++i) {
    if (hits[i].has("key") && hits[i].at("key").is_string() &&
        hits[i].at("key").as_string() == key) {
      return &hits[i];
    }
  }
  return nullptr;
}

}  // namespace

CT_TEST("tier3.ml.pending_recall_rederives_stored_tokens", "tier3", "T8",
        "while the token migration is pending under a contended write lock, "
        "recall re-derives stored row tokens in memory with the current "
        "tokenizer: changed-script exact recalls hit rank 0, no byte is "
        "written and the tokenizer version stays absent",
        {
          const MlCorpus c = ct::load_ml_corpus();
          const ct::fs::path home = ctx.make_home("legacy_pending_recall");
          install_legacy_fixture(home);
          install_potion_model(home);
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
          const auto before = snapshot_rows(home);
          {
            WriteLock lock = WriteLock::hold(home);
            // A bounded hook open exhausts its retries and stays pending,
            // proving the contended state.
            const std::string payload =
                ct::obj({{"lastUserInput",
                          ct::json::Value::string(c.memories[63].exact)},
                         {"conversationId", ct::json::Value::string("pend-1")}})
                    .dump();
            ct::ProcResult hook =
                ctx.hook("pre-invocation", "text", payload, env);
            ctx.expect_ok(hook);
            const auto during = snapshot_rows(home);
            const std::size_t hook_changed =
                expect_uniform_change(before, during, "pending hook");
            if (hook_changed != 0) {
              CT_FAIL("pending hook wrote a partial state (" +
                      std::to_string(hook_changed) + " rows)");
            }
            if (!read_meta(home, "tokenizer_version").empty()) {
              CT_FAIL("pending hook flipped the tokenizer version");
            }
            // The recalls run while the lock is still held: open maintenance
            // cannot convert, so the recall path itself must re-derive the
            // stale stored tokens in memory. These three rows re-tokenize
            // differently under the current tokenizer, so rank 0 is only
            // reachable through the in-memory re-derivation.
            for (int i : {63, 30, 15}) {
              Value hits = ct::ml_recall(ctx, c.memories[i].exact, 3, env);
              const int rank = ct::ml_rank_of(hits, c.memories[i].key);
              if (rank != 0) {
                CT_FAIL("pending recall " + c.memories[i].id +
                        " rank=" + std::to_string(rank));
              }
            }
            if (!read_meta(home, "tokenizer_version").empty()) {
              CT_FAIL("pending recall flipped the tokenizer version");
            }
            const auto after = snapshot_rows(home);
            const std::size_t recall_changed =
                expect_uniform_change(before, after, "pending recall");
            if (recall_changed != 0) {
              CT_FAIL("pending recall wrote tokens (" +
                      std::to_string(recall_changed) + " rows)");
            }
          }
          ctx.report("ml.pending recall re-derived tokens in memory, no writes");
        })

CT_TEST("tier3.ml.spaceless_zero_overlap_neural_candidate", "tier3", "T8",
        "a Korean query with zero shared bigrams keeps the vector-carrying row "
        "as a 0.0 candidate: the seeded spread admits it and the hint reports "
        "similarity 0.0; CROW_BRAIN=0 keeps the legacy drop",
        {
          const ct::fs::path home = ctx.make_home("spaceless_candidate");
          ct::ml_install_blink_model(ctx, home);
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
          // Row A: the query matches its value exactly on the spaceless
          // bigram channel. Row B: Korean text sharing no word and no
          // bigram with the query, so the spaceless channel has zero
          // overlap and (pre-T8) dropped it to a non-candidate.
          const std::string key_a = "장애 복구 절차";
          const std::string value_a =
              "장애 발생시 먼저 시스템 로그를 확인하고 서비스를 재시작한다";
          const std::string key_b = "커피 추출 온도";
          const std::string value_b =
              "원두를 갈아서 구십 도의 물을 천천히 부어 내린다";
          ctx.ingest("context", key_a, value_a, {"--polarity", "1.0"}, env);
          ctx.ingest("context", key_b, value_b, {"--polarity", "1.0"}, env);
          const std::string uid_a = uid_of_key(home, key_a);
          const std::string uid_b = uid_of_key(home, key_b);
          upsert_synapse_edge(home, uid_a, uid_b, "temporal", 1.0);

          // Brain on: A is text-admitted and seeds the diffusion; B rides
          // the neural-only gate with its true zero text similarity.
          Value hits = ct::ml_recall(ctx, value_a, 5, env);
          CT_EQ(ct::ml_rank_of(hits, key_a), 0);
          const Value* hint_b = hint_of_key(hits, key_b);
          CT_TRUE(hint_b != nullptr);
          CT_EQ(hint_b->at("similarity").as_number(), 0.0);
          CT_EQ(hint_b->at("entry_uid").as_string(), uid_b);

          // Brain off (CROW_BRAIN=0): the exact legacy path - A matches, B
          // is dropped, no fabricated fallback appears.
          ct::EnvList off_env = env;
          off_env.emplace_back("CROW_BRAIN", "0");
          Value off = ct::ml_recall(ctx, value_a, 5, off_env);
          CT_EQ(ct::ml_rank_of(off, key_a), 0);
          CT_EQ(ct::ml_rank_of(off, key_b), -1);
          ctx.report("ml.spaceless zero-overlap candidate admitted, sim 0.0");
        })

// ------------------------------------------------- R4-C2/C4 added coverage
//
// R4-C2 (review-verify-final.md claim 1): an identity-less legacy vector
// bank opened through a bounded hook under a non-legacy model goes
// neural-dark ("unknown-model") until an unbounded open migrates the space,
// and no hook ever writes vectors.
// R4-C4: the migrated token blob is byte-identical to a fresh ingest's blob
// for the same texts - one canonical text::tokens_blob for both.

namespace {

// The zero-overlap probe pair of
// tier3.ml.spaceless_zero_overlap_neural_candidate: row A is admitted by
// text and seeds the synapse diffusion, row B shares no word and no bigram
// with the probe query and can reach results only through the neural
// channel (the seeded A->B edge and the frozen spread gate).
const char* kProbeKeyA = "장애 복구 절차";
const char* kProbeValueA =
    "장애 발생시 먼저 시스템 로그를 확인하고 서비스를 재시작한다";
const char* kProbeKeyB = "커피 추출 온도";
const char* kProbeValueB = "원두를 갈아서 구십 도의 물을 천천히 부어 내린다";

// The mixed-space state the claim is about: two rows carrying real
// potion-model vectors in a bank whose identity ledger is gone (the pre-T6
// shape), then the blink artifact installed so the process encoder is a
// different, non-legacy model. The A->B edge is what the neural channel
// would ride.
struct MixedHome {
  ct::fs::path home;
  std::string uid_a;
  std::string uid_b;
};

MixedHome make_mixed_home(ct::Context& ctx, const std::string& tag) {
  MixedHome out;
  out.home = ctx.make_home(tag);
  install_potion_model(out.home);
  const ct::EnvList env = {{"CROW_HOME", ct::p2s(out.home)}};
  ctx.ingest("context", kProbeKeyA, kProbeValueA, {"--polarity", "1.0"}, env);
  ctx.ingest("context", kProbeKeyB, kProbeValueB, {"--polarity", "1.0"}, env);
  out.uid_a = uid_of_key(out.home, kProbeKeyA);
  out.uid_b = uid_of_key(out.home, kProbeKeyB);
  clear_meta(out.home, "encoder_identity");  // pre-T6: vectors, no ledger
  ct::ml_install_blink_model(ctx, out.home);
  upsert_synapse_edge(out.home, out.uid_a, out.uid_b, "temporal", 1.0);
  return out;
}

struct FullRow {
  std::string key_text;
  std::string value_text;
  std::string reg;
  std::string tokens;
};

std::vector<FullRow> read_full_rows(const ct::fs::path& home) {
  std::vector<FullRow> out;
  sqlite3* db = nullptr;
  const std::string path = ct::p2s(home / "crow.db");
  if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) !=
      SQLITE_OK) {
    CT_FAIL("cannot open home database: " + path);
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db,
                         "SELECT key_text, value_text, register, tokens"
                         " FROM memories ORDER BY id",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("cannot read memories: ") + sqlite3_errmsg(db));
  }
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    FullRow row;
    std::string* fields[4] = {&row.key_text, &row.value_text, &row.reg,
                              &row.tokens};
    for (int column = 0; column < 4; ++column) {
      const auto* text = sqlite3_column_text(stmt, column);
      if (text != nullptr) {
        *fields[column] = reinterpret_cast<const char*>(text);
      }
    }
    out.push_back(std::move(row));
  }
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  return out;
}

// Stores the same texts through the canonical writer (crow ingest ->
// text::tokens_blob) in ONE serve-stdio session, the ml_seed_all shape.
void seed_rows_via_mcp(ct::Context& ctx, const std::vector<FullRow>& rows,
                       const ct::EnvList& env) {
  std::vector<Value> reqs;
  int id = 1;
  for (const auto& row : rows) {
    Value args = Value::object();
    args.set("key", Value::string(row.key_text));
    args.set("value", Value::string(row.value_text));
    args.set("register", Value::string(row.reg));
    args.set("polarity", Value::number(1.0));
    Value params = Value::object();
    params.set("name", Value::string("crow_ingest"));
    params.set("arguments", std::move(args));
    reqs.push_back(ct::mcp_request(id++, "tools/call", std::move(params)));
  }
  ct::McpResult r = ct::mcp_roundtrip(ctx, reqs, env);
  if (r.exit_code != 0) {
    CT_FAIL("parity seed session failed: exit " + std::to_string(r.exit_code) +
            " stderr=" + r.stderr_tail);
  }
  for (int i = 1; i < id; ++i) {
    const Value& tool = ct::mcp_by_id(r, i).at("result");
    if (tool.has("isError") && tool.at("isError").as_bool()) {
      CT_FAIL("parity seed ingest " + std::to_string(i) + " reported isError");
    }
    Value payload =
        ct::json::parse(tool.at("content")[0].at("text").as_string());
    if (payload.at("status").as_string() != "ingested") {
      CT_FAIL("parity seed ingest " + std::to_string(i) + " not ingested");
    }
  }
}

}  // namespace

CT_TEST("tier3.ml.migrated_fresh_token_byte_parity", "tier3", "T6",
        "every migrated row's token blob is byte-identical to the blob a"
        " fresh ingest writes for the same texts - one canonical"
        " text::tokens_blob for migration and writers",
        {
          const MlCorpus c = ct::load_ml_corpus();
          const ct::fs::path home_a = ctx.make_home("parity_migrated");
          install_legacy_fixture(home_a);
          install_potion_model(home_a);
          const ct::EnvList env_a = {{"CROW_HOME", ct::p2s(home_a)}};

          // One unbounded CLI open runs the token migration over the frozen
          // pre-T6 bank (potion is the provable legacy space).
          Value hits = ct::ml_recall(ctx, c.memories[0].exact, 3, env_a);
          CT_EQ(ct::ml_rank_of(hits, c.memories[0].key), 0);
          CT_EQ(read_meta(home_a, "tokenizer_version"), std::string("3"));

          const std::vector<FullRow> migrated = read_full_rows(home_a);
          CT_EQ(migrated.size(), std::size_t(75));

          // The fresh twin stores the same texts through the canonical
          // writer path (crow ingest stores text::tokens_blob).
          const ct::fs::path home_b = ctx.make_home("parity_fresh");
          install_potion_model(home_b);
          const ct::EnvList env_b = {{"CROW_HOME", ct::p2s(home_b)}};
          seed_rows_via_mcp(ctx, migrated, env_b);

          const std::vector<FullRow> fresh = read_full_rows(home_b);
          CT_EQ(fresh.size(), migrated.size());
          std::map<std::string, std::string> fresh_tokens;
          for (const auto& row : fresh) {
            fresh_tokens.emplace(row.key_text, row.tokens);
          }
          CT_EQ(fresh_tokens.size(), std::size_t(75));
          for (const auto& row : migrated) {
            const auto it = fresh_tokens.find(row.key_text);
            if (it == fresh_tokens.end()) {
              CT_FAIL("fresh twin is missing key " + row.key_text);
            }
            if (it->second != row.tokens) {
              CT_FAIL("migrated/fresh token blob diverged for key " +
                      row.key_text);
            }
          }
          ctx.report("ml.migrated/fresh token byte equality 75/75");
        })

CT_TEST("tier3.ml.hook_first_no_mixed_space", "tier3", "T6",
        "hook-first bounded opens on an identity-less legacy vector bank"
        " under a non-legacy model go neural-dark until an unbounded open"
        " migrates the space, and no hook ever writes vectors",
        {
          const MixedHome mixed = make_mixed_home(ctx, "hook_first_mixed");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(mixed.home)}};
          const auto before = snapshot_rows(mixed.home);

          // Phase 1: the hook is the FIRST open of the bank. It must leave
          // the unproven space dark (meta-only stamp), keep every vector
          // byte, serve the lexical match and contribute nothing neural -
          // the zero-overlap row stays out of the block.
          const std::string payload =
              ct::obj({{"lastUserInput", ct::json::Value::string(kProbeValueA)},
                       {"conversationId", ct::json::Value::string("mix-1")}})
                  .dump();
          ct::ProcResult hook =
              ctx.hook("pre-invocation", "text", payload, env);
          ctx.expect_ok(hook);
          CT_EQ(read_meta(mixed.home, "encoder_identity"),
                std::string("unknown-model"));
          expect_vectors_unchanged(before, snapshot_rows(mixed.home),
                                   "hook-first");
          CT_CONTAINS(hook.out, kProbeValueA);
          CT_NOT_CONTAINS(hook.out, kProbeValueB);

          // Phase 2: the same bank with the write lock held - the meta-only
          // stamp cannot land and the identity stays absent, so this phase
          // pins the structural fail-closed guard itself. The hook stays
          // fail-open and still serves the lexical match.
          const MixedHome locked = make_mixed_home(ctx, "hook_first_locked");
          const ct::EnvList locked_env = {{"CROW_HOME", ct::p2s(locked.home)}};
          {
            WriteLock lock = WriteLock::hold(locked.home);
            ct::ProcResult held = ctx.hook(
                "pre-invocation", "text",
                ct::obj({{"lastUserInput",
                          ct::json::Value::string(kProbeValueA)},
                         {"conversationId",
                          ct::json::Value::string("mix-lock")}})
                    .dump(),
                locked_env);
            ctx.expect_ok(held);
            CT_TRUE(read_meta(locked.home, "encoder_identity").empty());
            CT_CONTAINS(held.out, kProbeValueA);
            CT_NOT_CONTAINS(held.out, kProbeValueB);
          }

          // Phase 3: the first unbounded open migrates the whole space into
          // the process encoder and records the identity.
          Value hits = ct::ml_recall(ctx, kProbeValueA, 3, env);
          CT_EQ(ct::ml_rank_of(hits, kProbeKeyA), 0);
          CT_EQ(read_meta(mixed.home, "encoder_identity"),
                std::string("blink-multilingual-64M"));
          const auto after_cli = snapshot_rows(mixed.home);
          bool rewritten = false;
          for (const auto& [uid, row] : before) {
            auto it = after_cli.find(uid);
            CT_TRUE(it != after_cli.end());
            if (it->second.key_vec != row.key_vec) rewritten = true;
            CT_FALSE(it->second.key_vec.empty());
          }
          CT_TRUE(rewritten);

          // Phase 4: positive control on the migrated home - with the space
          // proven and the A->B edge re-seeded (the migration resets
          // synapses), the same hook shape DOES surface the zero-overlap row
          // through the neural channel, so phase 1's absence is observable.
          // The re-wired edge fires at the suite's fixed clock: an edge whose
          // last_fired_at is 0 is CfC-dead (kCfcTauTemporal is 6 h) and
          // spreads nothing.
          upsert_synapse_edge(mixed.home, mixed.uid_a, mixed.uid_b, "temporal",
                              1.0, std::stod(ct::kDefaultNow));
          ct::ProcResult again = ctx.hook(
              "pre-invocation", "text",
              ct::obj({{"lastUserInput", ct::json::Value::string(kProbeValueA)},
                       {"conversationId", ct::json::Value::string("mix-3")}})
                  .dump(),
              env);
          ctx.expect_ok(again);
          CT_CONTAINS(again.out, kProbeValueB);
          ctx.report("ml.hook-first no-mixed-space ok");
        })

CT_TEST("tier3.ml.bounded_open_identity_stamp_contract", "tier3", "T6",
        "bounded opens stamp the identity ledger truthfully without touching"
        " vectors: the provable legacy encoder records itself, a non-legacy"
        " encoder records unknown-model, fresh homes stamp on first write",
        {
          const MlCorpus c = ct::load_ml_corpus();

          // (a) Frozen pre-T6 bank under the provable legacy encoder: the
          // bounded open records the legacy identity, meta-only.
          const ct::fs::path home_legacy = ctx.make_home("stamp_legacy");
          install_legacy_fixture(home_legacy);
          install_potion_model(home_legacy);
          const ct::EnvList env_legacy = {{"CROW_HOME", ct::p2s(home_legacy)}};
          const auto legacy_before = snapshot_rows(home_legacy);
          ct::ProcResult hook_a = ctx.hook(
              "pre-invocation", "text",
              ct::obj({{"lastUserInput",
                        ct::json::Value::string("stamp legacy probe")},
                       {"conversationId", ct::json::Value::string("stamp-1")}})
                  .dump(),
              env_legacy);
          ctx.expect_ok(hook_a);
          CT_EQ(read_meta(home_legacy, "encoder_identity"),
                std::string("potion-base-8M"));
          CT_EQ(read_meta(home_legacy, "tokenizer_version"), std::string("3"));
          expect_vectors_unchanged(legacy_before,
                                   snapshot_rows(home_legacy), "legacy stamp");

          // (b) The same frozen bank under a non-legacy encoder: the bounded
          // open darkens it (unknown-model), keeps every vector byte, and
          // the first unbounded open then migrates the space and records it.
          const ct::fs::path home_blink = ctx.make_home("stamp_blink");
          install_legacy_fixture(home_blink);
          ct::ml_install_blink_model(ctx, home_blink);
          const ct::EnvList env_blink = {{"CROW_HOME", ct::p2s(home_blink)}};
          const auto blink_before = snapshot_rows(home_blink);
          ct::ProcResult hook_b = ctx.hook(
              "pre-invocation", "text",
              ct::obj({{"lastUserInput",
                        ct::json::Value::string("stamp blink probe")},
                       {"conversationId", ct::json::Value::string("stamp-2")}})
                  .dump(),
              env_blink);
          ctx.expect_ok(hook_b);
          CT_EQ(read_meta(home_blink, "encoder_identity"),
                std::string("unknown-model"));
          expect_vectors_unchanged(blink_before,
                                   snapshot_rows(home_blink), "blink stamp");
          Value hits = ct::ml_recall(ctx, c.memories[0].exact, 3, env_blink);
          CT_EQ(ct::ml_rank_of(hits, c.memories[0].key), 0);
          CT_EQ(read_meta(home_blink, "encoder_identity"),
                std::string("blink-multilingual-64M"));
          const auto blink_after = snapshot_rows(home_blink);
          bool rewritten = false;
          for (const auto& [uid, row] : blink_before) {
            auto it = blink_after.find(uid);
            CT_TRUE(it != blink_after.end());
            if (it->second.key_vec != row.key_vec) rewritten = true;
          }
          CT_TRUE(rewritten);

          // (c) A fresh home stamps the process identity on first write.
          const ct::fs::path home_fresh = ctx.make_home("stamp_fresh");
          ct::ml_install_blink_model(ctx, home_fresh);
          const ct::EnvList env_fresh = {{"CROW_HOME", ct::p2s(home_fresh)}};
          ctx.ingest("context", "fresh stamp row", "fresh stamp value",
                     {"--polarity", "1.0"}, env_fresh);
          CT_EQ(read_meta(home_fresh, "encoder_identity"),
                std::string("blink-multilingual-64M"));
          ctx.report("ml.bounded-open identity stamp contract ok");
        })
