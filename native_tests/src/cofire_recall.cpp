// cofire_recall.cpp - white-box tests for the co-recall wiring
// (track_hits -> brain::wire_cofire_synapses, plan P2-03 / synapse-core §6.2).
//
// Deterministic by construction: CROW_TEST_NOW freezes the clock; the query
// vector q (from the process encoder) is reused as row A's key_vec and row B
// stores exactly -q, so the register's centered directions are +q and -q and
// the Hopfield support collapses to {A}: anchor_A = 1.0, anchor_B = 0.0.
// Ingest itself wires a temporal edge from the previously inserted row to the
// new one (observe_ingest -> wire_ingest_synapses), so inserting A then B
// already yields A->B; the fixture upserts that edge to weight 1.0, which
// drives the two-hop diffusion spread to its 1.0 clamp for both rows. The
// fused activations are therefore exactly act_A = 0.60 and act_B = 0.25 for
// every recall, pinning the Oja arithmetic to fixed expected values. Row B
// shares no token with the query (similarity 0.0), so every assertion
// involving B also proves the fused activation vector - not entry.sim - is
// what track_hits threads into the writer.
#include "brain/crow_brain.hpp"
#include "brain/crow_synapse.hpp"
#include "db/crow_db.hpp"
#include "platform/crow_platform.hpp"
#include "support.hpp"
#include "test_framework.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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
using crow::db::RecallOptions;

constexpr std::string_view kQuery = "alpha beta gamma delta epsilon zeta";
constexpr std::string_view kNoOverlapKey = "quux waldo frobnicate corge";
constexpr std::string_view kNoOverlapValue = "thud garply xyzzy plugh";

void set_env(const char* name, const std::string& value) {
#ifdef _WIN32
  CT_TRUE(::SetEnvironmentVariableW(ct::to_wide(name).c_str(),
                                    ct::to_wide(value).c_str()) != 0);
#else
  CT_EQ(::setenv(name, value.c_str(), 1), 0);
#endif
}

// The process encoder maps the query to its vector; row A stores exactly this
// vector and row B stores exactly its negation.
std::vector<float> query_vector() {
  const std::vector<float> q =
      crow::brain::deserialize_vector(crow::brain::encode_text_blob(kQuery));
  CT_EQ(q.size(), crow::brain::kEmbeddingDim);
  return q;
}

std::vector<float> negated(const std::vector<float>& v) {
  std::vector<float> out(v.size());
  std::transform(v.begin(), v.end(), out.begin(), [](float x) { return -x; });
  return out;
}

std::string ingest_row(Database& db, std::string_view key,
                       std::string_view value,
                       const std::vector<float>& key_vec) {
  IngestOptions options;
  options.key = std::string(key);
  options.value = std::string(value);
  options.reg = "context";
  options.polarity = 1.0;
  if (!key_vec.empty()) {
    options.key_vec = crow::brain::serialize_vector(key_vec);
  }
  const auto result = db.ingest(options);
  CT_EQ(result.at("status"), "ingested");
  return result.at("entry_uid").get<std::string>();
}

// Upsert the pair's temporal edge to weight 1.0 with full availability. Ingest
// already created A->B at kTemporalEdgeWeight (0.25) when A was inserted
// before B; the upsert keeps one row per (src, dst, type) and only retunes
// the diffusion strength. The eligibility column stays 0.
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

std::int64_t synapses_total(const Database& db) {
  return db.query_int("SELECT COUNT(*) FROM synapses");
}

std::int64_t cofire_total(const Database& db) {
  return db.query_int("SELECT COUNT(*) FROM synapses WHERE edge_type = ?",
                      {crow::db::SqlValue(
                          std::string(crow::brain::kEdgeHebbianCofire))});
}

std::optional<crow::db::SqlRow> cofire_edge(const Database& db,
                                            const std::string& src,
                                            const std::string& dst) {
  return db.query_one(
      "SELECT weight, eligibility, last_fired_at FROM synapses"
      " WHERE src_uid = ? AND dst_uid = ? AND edge_type = ?",
      {crow::db::SqlValue(src), crow::db::SqlValue(dst),
       crow::db::SqlValue(std::string(crow::brain::kEdgeHebbianCofire))});
}

const json* find_hint(const json& payload, const std::string& uid) {
  for (const auto& hint : payload) {
    if (hint.at("entry_uid").get<std::string>() == uid) {
      return &hint;
    }
  }
  return nullptr;
}

RecallOptions recall_options(bool track_stats) {
  RecallOptions options;
  options.query = std::string(kQuery);
  options.reg = "all";
  options.top_k = 3;
  options.format = "hint";
  options.track_stats = track_stats;
  return options;
}

// The exact fused activations the frozen fixture must produce with the 1.0
// seed edge: anchor_A = 1 (Hopfield support is {A} alone), anchor_B = 0,
// spread clamped at 1 for both rows, bonus cap 0.60.
// act_A = min(0.35*1 + 0.25*1, 0.60) = 0.60, act_B = min(0.35*0 + 0.25*1,
// 0.60) = 0.25.
constexpr double kActA = 0.60;
constexpr double kActB = 0.25;
constexpr double kOjaEta = crow::brain::kSynOjaEta;  // 0.05
constexpr double kFirstWeight = kOjaEta * kActA * kActB;  // 0.0075
constexpr double kFirstEligibility = kActA * kActB;       // 0.15
constexpr double kSecondWeightAB =  // A->B: pre = act_A, post = act_B
    kFirstWeight + kOjaEta * kActB * (kActA - kActB * kFirstWeight);
constexpr double kSecondWeightBA =  // B->A: pre = act_B, post = act_A
    kFirstWeight + kOjaEta * kActA * (kActB - kActA * kFirstWeight);

// A (text-admitted, key_vec = +q) and B (zero lexical overlap). Inserting A
// before B makes ingest wire the temporal edge A->B; `with_edge` upserts it
// to weight 1.0. Returns the two entry uids.
std::pair<std::string, std::string> seed_pair(Database& db, bool with_edge) {
  const std::vector<float> q = query_vector();
  const std::string uid_a = ingest_row(db, kQuery, kQuery, q);
  const std::string uid_b =
      ingest_row(db, kNoOverlapKey, kNoOverlapValue, negated(q));
  if (with_edge) {
    seed_edge(db, uid_a, uid_b);
  }
  return {uid_a, uid_b};
}

CT_TEST("cofire.wiring_strengthens", "cofire", "P2",
        "Second recall of the same set strengthens both hebbian_cofire edges "
        "by the exact Oja recurrence inside the stats transaction", {
  ct::TempDir dir("cofire-strengthen");
  Database db(dir.path());
  const auto [uid_a, uid_b] = seed_pair(db, /*with_edge=*/true);
  CT_EQ(synapses_total(db), 1);

  const json first = db.recall(recall_options(/*track_stats=*/true));
  CT_EQ(first.size(), 2);
  const json* hint_a = find_hint(first, uid_a);
  const json* hint_b = find_hint(first, uid_b);
  CT_TRUE(hint_a != nullptr);
  CT_TRUE(hint_b != nullptr);
  CT_GE(hint_a->at("similarity").get<double>(), 0.5);
  // B rides the neural-only gate: it is in the result set with similarity 0.
  CT_EQ(hint_b->at("similarity").get<double>(), 0.0);

  // Both directed edges exist: B fired at act_B = 0.25 despite sim == 0, which
  // entry.sim alone could never produce.
  const auto eab = cofire_edge(db, uid_a, uid_b);
  const auto eba = cofire_edge(db, uid_b, uid_a);
  CT_TRUE(eab.has_value());
  CT_TRUE(eba.has_value());
  CT_NEAR(eab->get_real("weight"), kFirstWeight, 1e-9);
  CT_NEAR(eba->get_real("weight"), kFirstWeight, 1e-9);
  CT_NEAR(eab->get_real("eligibility"), kFirstEligibility, 1e-9);
  CT_NEAR(eba->get_real("eligibility"), kFirstEligibility, 1e-9);
  // Same transaction, same ts: the evolve-hits write of the same recall must
  // carry the identical timestamp.
  const double fired = eab->get_real("last_fired_at");
  CT_EQ(fired, crow::platform::now_seconds());
  const auto evolve = db.query_one(
      "SELECT last_seen FROM entry_evolve_hits WHERE entry_uid = ?",
      {crow::db::SqlValue(uid_b)});
  CT_TRUE(evolve.has_value());
  CT_EQ(evolve->get_real("last_seen"), fired);

  const json second = db.recall(recall_options(/*track_stats=*/true));
  CT_EQ(second.size(), 2);
  const auto eab2 = cofire_edge(db, uid_a, uid_b);
  const auto eba2 = cofire_edge(db, uid_b, uid_a);
  CT_TRUE(eab2.has_value());
  CT_TRUE(eba2.has_value());
  // Strengthening by the frozen Oja rule, in both directions.
  CT_GT(eab2->get_real("weight"), eab->get_real("weight"));
  CT_GT(eba2->get_real("weight"), eba->get_real("weight"));
  CT_NEAR(eab2->get_real("weight"), kSecondWeightAB, 1e-9);
  CT_NEAR(eba2->get_real("weight"), kSecondWeightBA, 1e-9);
  // Eligibility trace accumulates the co-activation pulse x*y = 0.15.
  CT_NEAR(eab2->get_real("eligibility"), 2 * kFirstEligibility, 1e-9);
  // No edge multiplicity: still exactly one row per direction.
  CT_EQ(cofire_total(db), 2);
})

CT_TEST("cofire.neural_only_activation", "cofire", "P2",
        "Firing is decided by the fused activation, not by entry.sim: with no "
        "incoming edge B never fires even at anchor 1.0, and only the seeded "
        "spread admits B and wires it at its fused 0.25", {
  // Case 1: B inserted FIRST, so ingest wires B->A and B has no incoming edge
  // at all. anchor_B = 0 (key_vec -q), spread_B = 0, fused 0.0: B does not
  // fire and is not even returned.
  {
    ct::TempDir dir("cofire-nofire-neg");
    Database db(dir.path());
    const std::vector<float> q = query_vector();
    const std::string uid_b =
        ingest_row(db, kNoOverlapKey, kNoOverlapValue, negated(q));
    const std::string uid_a = ingest_row(db, kQuery, kQuery, q);
    const json payload = db.recall(recall_options(/*track_stats=*/true));
    CT_EQ(payload.size(), 1);
    CT_TRUE(find_hint(payload, uid_b) == nullptr);
    CT_EQ(cofire_total(db), 0);
    // The legacy stats write still ran for A: activation 0 correctly means
    // "did not fire" while the stats path itself is untouched.
    const auto evolve = db.query_one(
        "SELECT last_seen FROM entry_evolve_hits WHERE entry_uid = ?",
        {crow::db::SqlValue(uid_a)});
    CT_TRUE(evolve.has_value());
  }
  // Case 2: same order, but B's key_vec is +q, the strongest possible anchor.
  // fused act_B = 0.35*1.0 = 0.35 still loses to the 0.55 gate with spread 0,
  // so B is neither returned nor wired.
  {
    ct::TempDir dir("cofire-nofire-pos");
    Database db(dir.path());
    const std::vector<float> q = query_vector();
    const std::string uid_b = ingest_row(db, kNoOverlapKey, kNoOverlapValue, q);
    const std::string uid_a = ingest_row(db, kQuery, kQuery, q);
    const json payload = db.recall(recall_options(/*track_stats=*/true));
    CT_EQ(payload.size(), 1);
    CT_TRUE(find_hint(payload, uid_b) == nullptr);
    CT_EQ(cofire_total(db), 0);
  }
  // Case 3: A inserted first (ingest wires A->B), the seed upserts that edge
  // to 1.0, and the spread gate admits B with similarity 0.0; the wiring
  // records its fused activation 0.25, visibly not its similarity 0.
  {
    ct::TempDir dir("cofire-neuralonly");
    Database db(dir.path());
    const auto [uid_a, uid_b] = seed_pair(db, /*with_edge=*/true);
    const json payload = db.recall(recall_options(/*track_stats=*/true));
    CT_EQ(payload.size(), 2);
    const json* hint_b = find_hint(payload, uid_b);
    CT_TRUE(hint_b != nullptr);
    CT_EQ(hint_b->at("similarity").get<double>(), 0.0);
    const auto eab = cofire_edge(db, uid_a, uid_b);
    CT_TRUE(eab.has_value());
    CT_NEAR(eab->get_real("weight"), kFirstWeight, 1e-9);
    CT_NEAR(eab->get_real("eligibility"), kFirstEligibility, 1e-9);
  }
})

CT_TEST("cofire.cap_no_dangling_self", "cofire", "P2",
        "The writer caps the co-recall set at kCofireMaxRows, never writes an "
        "edge to a missing row or to itself, deduplicates its input, and "
        "enforces the per-source outgoing-sum cap 4.0", {
  // Ingest under CROW_BRAIN=0: observe_ingest skips wire_ingest_synapses, so
  // no temporal chain edges pollute the exact graph counts.
  set_env("CROW_BRAIN", "0");

  // Part 1: set cap, existence filter, self/dup refusal.
  ct::TempDir dir("cofire-cap");
  Database db(dir.path());
  std::vector<std::string> uids;
  uids.reserve(20);
  for (int i = 0; i < 20; ++i) {
    const std::string tag = (i < 10 ? "cap row 0" : "cap row 1") +
                            std::to_string(i % 10) + " unique tokens";
    uids.push_back(ingest_row(db, tag, tag + " payload", {}));
  }
  const double now = crow::platform::now_seconds();
  std::vector<double> acts(20, 1.0);
  crow::brain::wire_cofire_synapses(db, uids, acts, now);

  // All activations tie, so the kept set is the lexicographically first 16
  // uids: 16 * 15 = 240 directed edges, nothing touching the 4 dropped rows.
  std::vector<std::string> sorted = uids;
  std::sort(sorted.begin(), sorted.end());
  CT_EQ(cofire_total(db), 240);
  CT_EQ(synapses_total(db), 240);
  CT_EQ(db.query_int("SELECT COUNT(*) FROM synapses WHERE src_uid = dst_uid"),
        0);
  for (int i = 16; i < 20; ++i) {
    CT_EQ(db.query_int("SELECT COUNT(*) FROM synapses WHERE src_uid = ?"
                       " OR dst_uid = ?",
                       {crow::db::SqlValue(sorted[i]),
                        crow::db::SqlValue(sorted[i])}),
          0);
  }
  // A dangling uid in the input is dropped without blocking the real pair.
  crow::brain::wire_cofire_synapses(
      db, {sorted[0], sorted[1], "ghost-uid-not-in-memories"}, {1.0, 1.0, 1.0},
      now);
  CT_EQ(db.query_int("SELECT COUNT(*) FROM synapses WHERE src_uid = ?"
                     " OR dst_uid = ?",
                     {crow::db::SqlValue(std::string("ghost-uid-not-in-memories")),
                      crow::db::SqlValue(std::string("ghost-uid-not-in-memories"))}),
        0);
  CT_EQ(cofire_total(db), 240);
  // Duplicate input uids: no self-edge appears and the pair stays single.
  crow::brain::wire_cofire_synapses(db, {sorted[0], sorted[0], sorted[1]},
                                    {1.0, 1.0, 1.0}, now);
  CT_EQ(db.query_int("SELECT COUNT(*) FROM synapses WHERE src_uid = dst_uid"),
        0);
  CT_EQ(db.query_int("SELECT COUNT(*) FROM synapses WHERE src_uid = ?"
                     " AND dst_uid = ?",
                     {crow::db::SqlValue(sorted[0]),
                      crow::db::SqlValue(sorted[1])}),
        1);
  CT_EQ(cofire_total(db), 240);
  // A single fired row has no pair to write.
  crow::brain::wire_cofire_synapses(db, {sorted[0]}, {1.0}, now);
  CT_EQ(cofire_total(db), 240);

  // Part 2: outgoing-sum cap. Fresh 16-row set, ten uniform rounds drive
  // every edge to the shared fixed point 4/15 with each source summing to
  // exactly the frozen cap 4.0.
  ct::TempDir dir2("cofire-sumcap");
  Database db2(dir2.path());
  std::vector<std::string> cap_uids;
  cap_uids.reserve(crow::brain::kCofireMaxRows);
  for (std::size_t i = 0; i < crow::brain::kCofireMaxRows; ++i) {
    const std::string tag = "sumcap row " + std::to_string(i) + " only";
    cap_uids.push_back(ingest_row(db2, tag, tag + " payload", {}));
  }
  const std::vector<double> cap_acts(crow::brain::kCofireMaxRows, 1.0);
  for (int round = 0; round < 10; ++round) {
    crow::brain::wire_cofire_synapses(db2, cap_uids, cap_acts, now);
  }
  CT_EQ(cofire_total(db2),
        static_cast<std::int64_t>(crow::brain::kCofireMaxRows) *
            static_cast<std::int64_t>(crow::brain::kCofireMaxRows - 1));
  for (const std::string& src : cap_uids) {
    const auto sum = db2.query_one(
        "SELECT SUM(weight) AS s FROM synapses WHERE src_uid = ?",
        {crow::db::SqlValue(src)});
    CT_TRUE(sum.has_value());
    CT_NEAR(sum->get_real("s"), crow::brain::kSynOutgoingSumCap, 1e-9);
  }
  const auto sample = cofire_edge(db2, cap_uids[0], cap_uids[1]);
  CT_TRUE(sample.has_value());
  CT_NEAR(sample->get_real("weight"),
          crow::brain::kSynOutgoingSumCap /
              static_cast<double>(crow::brain::kCofireMaxRows - 1),
          1e-9);
  CT_LE(sample->get_real("weight"), crow::brain::kSynWeightMax);
  set_env("CROW_BRAIN", "1");
})

CT_TEST("cofire.disabled_no_stats", "cofire", "P2",
        "CROW_BRAIN=0, track_stats=false and bias_block never write a "
        "synapse, while the enabled stats recall wires the pair", {
  ct::TempDir dir("cofire-neutral");
  Database db(dir.path());
  const auto [uid_a, uid_b] = seed_pair(db, /*with_edge=*/true);
  CT_EQ(synapses_total(db), 1);
  CT_EQ(cofire_total(db), 0);
  CT_EQ(db.query_int("SELECT COUNT(*) FROM entry_evolve_hits"), 0);

  // track_stats=false: no stats transaction at all, nothing neural either.
  const json no_stats = db.recall(recall_options(/*track_stats=*/false));
  CT_EQ(no_stats.size(), 2);
  CT_EQ(synapses_total(db), 1);
  CT_EQ(cofire_total(db), 0);
  CT_EQ(db.query_int("SELECT COUNT(*) FROM entry_evolve_hits"), 0);

  // bias_block renders tier 2 with track_stats=false: equally write-neutral.
  crow::db::BiasOptions bias;
  bias.query = std::string(kQuery);
  const std::string block = db.bias_block(bias);
  CT_CONTAINS(block, "alpha beta");
  CT_EQ(synapses_total(db), 1);
  CT_EQ(cofire_total(db), 0);
  CT_EQ(db.query_int("SELECT COUNT(*) FROM entry_evolve_hits"), 0);

  // CROW_BRAIN=0: the exact legacy path. B (a neural-only row) is not
  // returned and no synapse is written; the legacy evolve-hits write for A
  // still happens.
  set_env("CROW_BRAIN", "0");
  const json disabled = db.recall(recall_options(/*track_stats=*/true));
  CT_EQ(disabled.size(), 1);
  CT_TRUE(find_hint(disabled, uid_b) == nullptr);
  CT_EQ(synapses_total(db), 1);
  CT_EQ(cofire_total(db), 0);
  CT_EQ(db.query_int("SELECT COUNT(*) FROM entry_evolve_hits"), 1);
  set_env("CROW_BRAIN", "1");

  // Enabled stats recall: the pair wires now, and both rows are tracked.
  const json enabled = db.recall(recall_options(/*track_stats=*/true));
  CT_EQ(enabled.size(), 2);
  CT_TRUE(cofire_edge(db, uid_a, uid_b).has_value());
  CT_TRUE(cofire_edge(db, uid_b, uid_a).has_value());
  CT_EQ(cofire_total(db), 2);
  CT_EQ(db.query_int("SELECT COUNT(*) FROM entry_evolve_hits"), 2);
})

}  // namespace

int main() {
  std::error_code error;
  const auto temp = ct::fs::temp_directory_path(error);
  if (error || temp.empty() || !temp.is_absolute()) {
    std::cerr << "No absolute temporary directory; refusing to run co-fire "
                 "recall tests\n";
    return 1;
  }
  const ct::TempDir root("cofire-recall");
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
  std::cout << "Co-fire recall: " << passed << " passed, " << failed
            << " failed\n";
  return failed == 0 && passed != 0 ? 0 : 1;
}
