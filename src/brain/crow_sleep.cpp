// crow_sleep.cpp - implementation of src/brain/crow_sleep.hpp (unit P3-02).
//
// Deterministic by construction: episodes are loaded in entry_uid order,
// clusters keep leader order, token ranking breaks ties lexicographically,
// power iteration uses a fixed iteration count and a fixed seed row, and every
// bound is a frozen constant from the header. Same database bytes in, same
// stats and same writes out.

#include "brain/crow_sleep.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <sqlite3.h>

#include "brain/crow_brain.hpp"
#include "brain/crow_encoder.hpp"
#include "brain/crow_synapse.hpp"
#include "db/crow_migrate.hpp"
#include "platform/crow_platform.hpp"
#include "text/crow_sanitize.hpp"
#include "text/crow_text.hpp"

namespace crow {
namespace db {
// Defined in src/db/crow_ingest.cpp (the T3 active-space guard seam). Declared
// here because T3 may not add a header: the ingest merge path and the promotion
// write below must share ONE decision about whether this process may write
// neural columns into this home. T6/T7 move the definition into a header next to
// the persisted encoder identity and extend it with the identity comparison; the
// signature must then stay identical or both call sites change together.
[[nodiscard]] bool vector_space_writable(const Database& db) noexcept;
}  // namespace db

namespace brain {

namespace {

using db::Database;
using db::SqlValue;
using db::Transaction;

// ---------------------------------------------------------------------------
// Small numeric / JSON helpers
// ---------------------------------------------------------------------------

double round4(double value) {
    if (!std::isfinite(value)) {
        return value;
    }
    return std::nearbyint(value * 10000.0) / 10000.0;
}

std::size_t json_array_length(std::string_view text) {
    if (text.empty()) {
        return 0;
    }
    const db::json parsed = db::json::parse(std::string(text), nullptr, false);
    if (parsed.is_discarded() || !parsed.is_array()) {
        return 0;
    }
    return parsed.size();
}

std::vector<std::int64_t> parse_int_array(std::string_view text) {
    std::vector<std::int64_t> out;
    if (text.empty()) {
        return out;
    }
    const db::json parsed = db::json::parse(std::string(text), nullptr, false);
    if (parsed.is_discarded() || !parsed.is_array()) {
        return out;
    }
    for (const auto& item : parsed) {
        if (item.is_number_integer()) {
            out.push_back(item.get<std::int64_t>());
        } else if (item.is_number_unsigned()) {
            out.push_back(static_cast<std::int64_t>(item.get<std::uint64_t>()));
        }
    }
    return out;
}

double clamp(double value, double low, double high) {
    return std::min(std::max(value, low), high);
}

// Pre-write compute deadline for the automatic session-start entry, in
// milliseconds. Unset -> the frozen kSleepComputeDeadlineMs plan budget; a
// well-formed value >= 0 (including 0, which trips on any measurable work,
// and is how tests force the skip) wins; anything else -> the frozen
// default, so a malformed knob can never disable the gate or break the run
// (fail-open in both directions). The manual evolve entry never calls this.
std::optional<double> compute_deadline_ms() {
    const std::string raw =
        platform::getenv_trimmed("CROW_SLEEP_COMPUTE_DEADLINE_MS");
    if (raw.empty()) {
        return kSleepComputeDeadlineMs;
    }
    try {
        std::size_t used = 0;
        const double value = std::stod(raw, &used);
        if (used == raw.size() && value >= 0.0 && std::isfinite(value)) {
            return value;
        }
    } catch (...) {
        // Fall through to the frozen default.
    }
    return kSleepComputeDeadlineMs;
}

// CROW_DEBUG-only diagnostics, the same convention crow_encoder uses: the
// library never talks to stderr unless the operator asked for it.
void debug_line(const std::string& message) {
    const std::string debug = platform::getenv_trimmed("CROW_DEBUG");
    if (!debug.empty() && debug != "0") {
        std::fprintf(stderr, "crow: %s\n", message.c_str());
    }
}

// CCTR blob: "CCTR" | u32 version | u32 dim | u32 count | f32[dim] mu.
// Mirrors the private serializer in crow_brain.cpp (same layout, same CRC-free
// plain floats) so sleep can rewrite centroids without editing that unit.
constexpr std::size_t kCentroidHeaderBytes = 16;

db::Blob serialize_centroid(const std::vector<float>& mu,
                            std::uint32_t samples) {
    if (mu.size() != kEmbeddingDim) {
        return {};
    }
    for (const float value : mu) {
        if (!std::isfinite(value)) {
            return {};
        }
    }
    db::Blob blob(kCentroidHeaderBytes + kEmbeddingDim * sizeof(float), 0);
    std::memcpy(blob.data(), "CCTR", 4);
    const auto put_u32 = [&blob](std::size_t offset, std::uint32_t word) {
        blob[offset + 0] = static_cast<std::uint8_t>(word & 0xFFu);
        blob[offset + 1] = static_cast<std::uint8_t>((word >> 8) & 0xFFu);
        blob[offset + 2] = static_cast<std::uint8_t>((word >> 16) & 0xFFu);
        blob[offset + 3] = static_cast<std::uint8_t>((word >> 24) & 0xFFu);
    };
    put_u32(4, kVectorBlobVersion);
    put_u32(8, static_cast<std::uint32_t>(kEmbeddingDim));
    put_u32(12, samples);
    std::memcpy(blob.data() + kCentroidHeaderBytes, mu.data(),
                kEmbeddingDim * sizeof(float));
    return blob;
}

// ---------------------------------------------------------------------------
// Episode model
// ---------------------------------------------------------------------------

struct Episode {
    std::string entry_uid;
    std::string reg;
    std::string key_text;
    std::string value_text;
    std::string project;  // empty when the row carries no project
    double polarity_net = 0.0;
    double importance = 1.0;
    double created_at = 0.0;
    std::vector<float> key_vec;  // empty when the row has no usable vector
    std::vector<std::int64_t> buckets;
};

struct Cluster {
    std::size_t leader = 0;
    std::vector<std::size_t> members;
};

struct PlannedPromotion {
    std::string reg;
    std::string key_text;
    std::string value_text;
    std::string project;  // empty -> NULL
    double polarity_net = 0.0;
    double importance = 1.0;
};

constexpr double kSupersededPolarity = -1.0;

// Registers whose negative lessons must stay active (plan L24). Byte-identical
// copy of kNegativeLessonRegisters in src/db/crow_ingest.cpp; the two lists and
// the guard forward-declared above are one contract split across two TUs only
// because T3 may not add a header.
constexpr std::string_view kNegativeLessonRegisters[] = {"bug", "life_avoid"};

[[nodiscard]] bool keeps_negative_lesson_active(std::string_view reg) {
    for (const std::string_view exempt : kNegativeLessonRegisters) {
        if (exempt == reg) {
            return true;
        }
    }
    return false;
}

// Promotion status, the sleep half of the ingest insert_status rule: a cluster
// whose averaged polarity already weighs negative is stored superseded so the
// default purge can clear a rejected conclusion, unless its register is one
// whose negative lessons must stay usable. Cluster promotion targets only
// style/arch today, so the exemption is unreachable here today; it is stated
// anyway so this write cannot drift away from insert/merge if the target rule
// ever changes. Exempt negatives are now `active`, so they also participate in
// episode clustering as inputs - the intended consequence, not a side effect.
[[nodiscard]] std::string promotion_status(std::string_view reg,
                                           double polarity_net) {
    if (polarity_net <= kSupersededPolarity &&
        !keeps_negative_lesson_active(reg)) {
        return "superseded";
    }
    return "active";
}

bool is_sleep_key(std::string_view key) {
    return key.size() >= kSleepKeyPrefix.size() &&
           key.compare(0, kSleepKeyPrefix.size(), kSleepKeyPrefix) == 0;
}

std::vector<Episode> load_episodes(const Database& db, double now) {
    const double cutoff = now - kSleepWindowDays * 86400.0;
    std::vector<Episode> out;
    const std::string sql =
        "SELECT m.entry_uid AS entry_uid, m.register AS register,"
        " m.key_text AS key_text, m.value_text AS value_text,"
        " m.project AS project, m.polarity_net AS polarity_net,"
        " m.importance AS importance, m.created_at AS created_at,"
        " m.key_vec AS key_vec, e.session_buckets AS session_buckets"
        " FROM memories m"
        " LEFT JOIN entry_evolve_hits e ON e.entry_uid = m.entry_uid"
        " WHERE m.status = 'active' AND m.created_at >= ?"
        " ORDER BY m.entry_uid ASC LIMIT " +
        std::to_string(kSleepMaxEpisodes);
    for (const db::SqlRow& row :
         db.query(sql, {SqlValue(cutoff)})) {
        Episode ep;
        ep.entry_uid = row.get_text("entry_uid");
        ep.reg = row.get_text("register");
        ep.key_text = row.get_text("key_text");
        ep.value_text = row.get_text("value_text");
        if (!row.is_null("project")) {
            ep.project = row.get_text("project");
        }
        ep.polarity_net = row.get_real("polarity_net");
        ep.importance = row.get_real("importance");
        ep.created_at = row.get_real("created_at");
        if (!row.is_null("key_vec")) {
            ep.key_vec = deserialize_vector(row.get_blob("key_vec"));
        }
        if (!row.is_null("session_buckets")) {
            ep.buckets = parse_int_array(row.get_text("session_buckets"));
        }
        if (is_sleep_key(ep.key_text)) {
            continue;  // promotions are outputs, never replay inputs
        }
        out.push_back(std::move(ep));
        if (out.size() >= static_cast<std::size_t>(kSleepMaxEpisodes)) {
            break;
        }
    }
    return out;
}

// Greedy leader clustering in entry_uid order. A row joins the first leader
// whose cosine clears the gate; otherwise it becomes the next leader. Rows
// without a usable vector never join and never lead.
std::vector<Cluster> cluster_episodes(const std::vector<Episode>& episodes,
                                      SleepStats& stats) {
    std::vector<Cluster> clusters;
    std::int64_t visits = 0;
    for (std::size_t i = 0; i < episodes.size(); ++i) {
        const Episode& ep = episodes[i];
        if (ep.key_vec.empty()) {
            continue;
        }
        if (clusters.size() >= static_cast<std::size_t>(kSleepMaxClusters)) {
            break;
        }
        bool joined = false;
        for (Cluster& cluster : clusters) {
            if (visits >= kSleepMaxRowVisits) {
                break;
            }
            ++visits;
            const double sim =
                sleep_cosine(ep.key_vec, episodes[cluster.leader].key_vec);
            if (sim >= kSleepClusterCosine) {
                cluster.members.push_back(i);
                joined = true;
                break;
            }
        }
        if (visits >= kSleepMaxRowVisits && !joined) {
            break;
        }
        if (!joined) {
            Cluster fresh;
            fresh.leader = i;
            fresh.members.push_back(i);
            clusters.push_back(std::move(fresh));
        }
    }
    stats.rows_visited = visits;
    stats.clusters = static_cast<std::int64_t>(clusters.size());
    return clusters;
}

std::size_t union_bucket_count(const std::vector<Episode>& episodes,
                               const Cluster& cluster) {
    std::unordered_set<std::int64_t> buckets;
    for (const std::size_t index : cluster.members) {
        for (const std::int64_t bucket : episodes[index].buckets) {
            buckets.insert(bucket);
        }
    }
    return buckets.size();
}

// Top-3 shared tokens of the cluster keys: document frequency descending,
// then token ascending (total order, no hash iteration).
std::string top_shared_tokens(const std::vector<Episode>& episodes,
                              const Cluster& cluster) {
    std::map<std::string, int> df;
    for (const std::size_t index : cluster.members) {
        std::unordered_set<std::string> seen;
        for (const std::string& token : text::tokenize(episodes[index].key_text)) {
            if (seen.insert(token).second) {
                ++df[token];
            }
        }
    }
    std::vector<std::pair<std::string, int>> ranked(df.begin(), df.end());
    std::sort(ranked.begin(), ranked.end(),
              [](const std::pair<std::string, int>& a,
                 const std::pair<std::string, int>& b) {
                  if (a.second != b.second) {
                      return a.second > b.second;
                  }
                  return a.first < b.first;
              });
    std::string out;
    for (std::size_t i = 0; i < ranked.size() && i < 3; ++i) {
        if (i != 0) {
            out.push_back(' ');
        }
        out += ranked[i].first;
    }
    if (out.empty()) {
        out = "cluster";
    }
    return out;
}

std::string longest_member_value(const std::vector<Episode>& episodes,
                                 const Cluster& cluster) {
    std::string best;
    std::size_t best_len = 0;
    for (const std::size_t index : cluster.members) {
        const std::string& candidate = episodes[index].value_text;
        const std::size_t len = text::code_point_count(candidate);
        if (len > best_len || (len == best_len && candidate < best)) {
            best = candidate;
            best_len = len;
        }
    }
    return best;
}

std::string majority_project(const std::vector<Episode>& episodes,
                             const Cluster& cluster) {
    std::map<std::string, int> counts;
    for (const std::size_t index : cluster.members) {
        const std::string& project = episodes[index].project;
        if (!project.empty()) {
            ++counts[project];
        }
    }
    std::string best;
    int best_count = 0;
    for (const auto& [project, count] : counts) {
        if (count > best_count || (count == best_count && project < best)) {
            best = project;
            best_count = count;
        }
    }
    return best;
}

// Target register: style when style is the strict majority of members,
// otherwise arch (step5preview §5.10 step 2 "arch/style").
std::string target_register(const std::vector<Episode>& episodes,
                            const Cluster& cluster) {
    int style = 0;
    for (const std::size_t index : cluster.members) {
        if (episodes[index].reg == "style") {
            ++style;
        }
    }
    const int total = static_cast<int>(cluster.members.size());
    return (style * 2 > total) ? std::string("style") : std::string("arch");
}

std::optional<PlannedPromotion> plan_promotion(const std::vector<Episode>& episodes,
                                                const Cluster& cluster) {
    if (!promotion_eligible(cluster.members.size(),
                            union_bucket_count(episodes, cluster))) {
        return std::nullopt;
    }
    PlannedPromotion plan;
    plan.reg = target_register(episodes, cluster);
    plan.key_text =
        std::string(kSleepKeyPrefix) + top_shared_tokens(episodes, cluster);
    plan.value_text = text::smart_truncate(
        text::scrub_text(longest_member_value(episodes, cluster)),
        db::kPromptRuleMaxChars);
    if (plan.value_text.empty()) {
        plan.value_text = text::smart_truncate(
            text::scrub_text(episodes[cluster.leader].key_text),
            db::kPromptRuleMaxChars);
    }
    plan.project = majority_project(episodes, cluster);
    double pol_sum = 0.0;
    double imp_sum = 0.0;
    for (const std::size_t index : cluster.members) {
        pol_sum += episodes[index].polarity_net;
        imp_sum += episodes[index].importance;
    }
    const double n = static_cast<double>(cluster.members.size());
    plan.polarity_net = clamp(pol_sum / n, -2.0, 2.0);
    plan.importance =
        std::min(db::kImportanceCap, imp_sum / n + 1.0);
    return plan;
}

// ---------------------------------------------------------------------------
// Recenter + spectral
// ---------------------------------------------------------------------------

struct RegisterVectors {
    std::string reg;
    // Parallel arrays over active rows with a usable key_vec, entry_uid order.
    std::vector<std::string> uids;
    std::vector<std::vector<float>> keys;
    std::vector<std::vector<float>> values;  // aligned; empty entry = no val_vec
};

std::vector<RegisterVectors> load_register_vectors(const Database& db) {
    std::vector<RegisterVectors> out;
    for (const db::SqlRow& reg_row :
         db.query("SELECT DISTINCT register FROM memories"
                  " WHERE status = 'active' ORDER BY register")) {
        const std::string reg = reg_row.get_text("register");
        RegisterVectors block;
        block.reg = reg;
        // No row cap: recentering is the exact-mean contract over ALL active
        // vectors of the register, so a >200-row register must contribute
        // every row, not a uid prefix (kSleepMaxEpisodes bounds only the
        // replay/cluster window above).
        const std::vector<db::SqlRow> rows = db.query(
            "SELECT entry_uid, key_vec, val_vec FROM memories"
            " WHERE status = 'active' AND register = ?"
            " ORDER BY entry_uid ASC",
            {SqlValue(reg)});
        for (const db::SqlRow& row : rows) {
            if (row.is_null("key_vec")) {
                continue;
            }
            std::vector<float> key = deserialize_vector(row.get_blob("key_vec"));
            if (key.size() != kEmbeddingDim) {
                continue;
            }
            std::vector<float> value;
            if (!row.is_null("val_vec")) {
                value = deserialize_vector(row.get_blob("val_vec"));
                if (value.size() != kEmbeddingDim) {
                    value.clear();
                }
            }
            block.uids.push_back(row.get_text("entry_uid"));
            block.keys.push_back(std::move(key));
            block.values.push_back(std::move(value));
        }
        if (!block.uids.empty()) {
            out.push_back(std::move(block));
        }
    }
    return out;
}

std::vector<float> exact_mean(const std::vector<std::vector<float>>& rows) {
    std::vector<float> mean = mean_vector(rows);
    return mean;
}

// Damp the dominant direction of the centered key matrix when the rank-1
// energy ratio exceeds the cap. Returns true when damping was applied and
// `keys` holds the rewritten unit vectors (centered damp, mean re-added,
// L2-renormalized).
bool damp_dominant(std::vector<std::vector<float>>& keys,
                   const std::vector<float>& mu) {
    if (keys.empty()) {
        return false;
    }
    std::vector<std::vector<float>> centered;
    centered.reserve(keys.size());
    for (const std::vector<float>& key : keys) {
        std::vector<float> row(kEmbeddingDim, 0.0f);
        for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
            row[d] = key[d] - mu[d];
        }
        centered.push_back(std::move(row));
    }

    // Frobenius norm of the centered matrix.
    double frob_sq = 0.0;
    for (const std::vector<float>& row : centered) {
        for (const float value : row) {
            frob_sq += static_cast<double>(value) * static_cast<double>(value);
        }
    }
    if (!(frob_sq > 0.0)) {
        return false;
    }

    // Deterministic seed: first row with any direction, else uniform.
    std::vector<double> v(kEmbeddingDim, 1.0 / std::sqrt(
                                             static_cast<double>(kEmbeddingDim)));
    for (const std::vector<float>& row : centered) {
        double norm_sq = 0.0;
        for (const float value : row) {
            norm_sq += static_cast<double>(value) * static_cast<double>(value);
        }
        if (norm_sq > 0.0) {
            for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
                v[d] = static_cast<double>(row[d]) / std::sqrt(norm_sq);
            }
            break;
        }
    }

    // Exactly kSleepPowerIterations of v <- normalize(S^T (S v)).
    std::vector<double> u(centered.size(), 0.0);
    for (int iter = 0; iter < kSleepPowerIterations; ++iter) {
        for (std::size_t i = 0; i < centered.size(); ++i) {
            double dot = 0.0;
            for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
                dot += static_cast<double>(centered[i][d]) * v[d];
            }
            u[i] = dot;
        }
        std::vector<double> v_new(kEmbeddingDim, 0.0);
        for (std::size_t i = 0; i < centered.size(); ++i) {
            for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
                v_new[d] += u[i] * static_cast<double>(centered[i][d]);
            }
        }
        double norm = 0.0;
        for (const double value : v_new) {
            norm += value * value;
        }
        norm = std::sqrt(norm);
        if (!(norm > 0.0)) {
            return false;
        }
        for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
            v[d] = v_new[d] / norm;
        }
    }

    // s0 = ||S v|| after the final v; u0_i = (S_i · v) / s0.
    double s0_sq = 0.0;
    for (std::size_t i = 0; i < centered.size(); ++i) {
        double dot = 0.0;
        for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
            dot += static_cast<double>(centered[i][d]) * v[d];
        }
        u[i] = dot;
        s0_sq += dot * dot;
    }
    if (!(s0_sq > 0.0)) {
        return false;
    }
    const double ratio = s0_sq / frob_sq;
    if (!(ratio > kSleepSpectralCap)) {
        return false;
    }

    // Scale the v0 component so the post-damp energy ratio lands exactly on
    // the cap (and a hair under it, so the next run does not re-damp):
    //   beta^2 = cap * (1 - r) / (r * (1 - cap)),  r = s0^2 / F^2
    // with s0_new = beta * s0, F_new^2 = beta^2 s0^2 + (F^2 - s0^2).
    const double r = ratio;
    const double beta_sq =
        kSleepSpectralCap * (1.0 - r) / (r * (1.0 - kSleepSpectralCap));
    const double beta = std::sqrt(std::max(0.0, beta_sq)) * (1.0 - 1e-9);
    const double keep = beta;  // fraction of the component retained
    for (std::size_t i = 0; i < centered.size(); ++i) {
        double component = u[i];  // already S_i · v
        for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
            centered[i][d] = static_cast<float>(
                static_cast<double>(centered[i][d]) -
                (1.0 - keep) * component * v[d]);
        }
    }

    // Re-add the mean and renormalize to the stored unit form.
    for (std::size_t i = 0; i < keys.size(); ++i) {
        double norm_sq = 0.0;
        for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
            const double value =
                static_cast<double>(centered[i][d]) + static_cast<double>(mu[d]);
            keys[i][d] = static_cast<float>(value);
            norm_sq += value * value;
        }
        if (norm_sq > 0.0) {
            const double inv = 1.0 / std::sqrt(norm_sq);
            for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
                keys[i][d] = static_cast<float>(
                    static_cast<double>(keys[i][d]) * inv);
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Evolve candidates (byte-compatible with the pre-sleep admin_evolve)
// ---------------------------------------------------------------------------

struct EvolveEntry {
    std::string entry_uid;
    std::string reg;
    std::string key;
    std::int64_t hits = 0;
    double avg_sim = 0.0;
    std::string rule_line;
};

constexpr const char* kScoredRowColumns =
    "e.entry_uid AS entry_uid, e.distinct_queries AS distinct_queries,"
    " e.sim_sum AS sim_sum, m.register AS register, m.key_text AS key_text";

db::json collect_candidates(const Database& db) {
    std::vector<EvolveEntry> candidates;
    const std::string sql =
        std::string("SELECT ") + kScoredRowColumns +
        ", m.value_text AS value_text"
        " FROM entry_evolve_hits e JOIN memories m ON m.entry_uid = e.entry_uid";
    for (const db::SqlRow& row : db.query(sql)) {
        const std::size_t hits = json_array_length(row.get_text("distinct_queries"));
        if (hits < 3) {
            continue;
        }
        const double avg_sim = row.get_real("sim_sum") / static_cast<double>(hits);
        if (avg_sim < 0.55) {
            continue;
        }
        const std::string value_text = row.get_text("value_text");
        const std::string body =
            value_text.empty() ? row.get_text("key_text") : value_text;
        const std::string reg = row.get_text("register");
        EvolveEntry entry;
        entry.entry_uid = row.get_text("entry_uid");
        entry.reg = reg;
        entry.key = row.get_text("key_text");
        entry.hits = static_cast<std::int64_t>(hits);
        entry.avg_sim = round4(avg_sim);
        entry.rule_line = text::flatten_whitespace(
            "- (" + reg + ") " + text::smart_truncate(body, 200));
        candidates.push_back(std::move(entry));
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const EvolveEntry& a, const EvolveEntry& b) {
                         if (a.hits != b.hits) {
                             return a.hits > b.hits;
                         }
                         return a.avg_sim > b.avg_sim;
                     });

    db::json list = db::json::array();
    for (std::size_t index = 0; index < candidates.size() && index < 3; ++index) {
        const EvolveEntry& entry = candidates[index];
        db::json item;
        item["entry_uid"] = entry.entry_uid;
        item["register"] = entry.reg;
        item["key"] = entry.key;
        item["hits"] = entry.hits;
        item["avg_sim"] = entry.avg_sim;
        item["rule_line"] = entry.rule_line;
        list.push_back(std::move(item));
    }
    return list;
}

bool key_exists(const Database& db, const std::string& reg,
                const std::string& key) {
    const std::optional<db::SqlRow> row = db.query_one(
        "SELECT 1 FROM memories WHERE register = ? AND key_text = ? LIMIT 1",
        {SqlValue(reg), SqlValue(key)});
    return row.has_value();
}

std::string new_promotion_uid(const std::string& reg, const std::string& key,
                              double now) {
    const std::string material =
        reg + "|" + key + "|" + std::to_string(static_cast<long long>(now * 1e9));
    return platform::sha256_hex(material).substr(0, 12);
}

void write_promotion(Database& db, const PlannedPromotion& plan, double now) {
    const std::string uid = new_promotion_uid(plan.reg, plan.key_text, now);
    const std::string tokens = text::tokens_blob(plan.key_text, plan.value_text);
    // Neural columns go through the shared active-space guard (see the
    // forward declaration above): a consolidation that may not write this
    // home's vector space still promotes the text, it just stores no vectors.
    crow::db::Blob key_vec;
    crow::db::Blob val_vec;
    if (crow::db::vector_space_writable(db)) {
        key_vec = encode_text_blob(plan.key_text);
        val_vec = encode_text_blob(plan.value_text);
    }
    const std::string status = promotion_status(plan.reg, plan.polarity_net);
    std::vector<SqlValue> params;
    params.reserve(15);
    params.emplace_back(uid);
    params.emplace_back(plan.reg);
    params.emplace_back(plan.key_text);
    params.emplace_back(plan.value_text);
    params.emplace_back(plan.project.empty() ? SqlValue(nullptr)
                                             : SqlValue(plan.project));
    params.emplace_back(plan.polarity_net);
    params.emplace_back(plan.importance);
    params.emplace_back(std::int64_t{1});
    params.emplace_back(status);
    params.emplace_back(now);
    params.emplace_back(now);
    params.emplace_back(tokens);
    params.emplace_back(key_vec.empty() ? SqlValue(nullptr)
                                        : SqlValue(key_vec));
    params.emplace_back(val_vec.empty() ? SqlValue(nullptr)
                                        : SqlValue(val_vec));
    params.emplace_back(SqlValue(nullptr));  // surprise: schema default
    (void)db.execute(
        "INSERT INTO memories (entry_uid, register, key_text, value_text,"
        " project, polarity_net, importance, ingest_count, status, created_at,"
        " updated_at, tokens, key_vec, val_vec, surprise)"
        " VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        params);
    const std::int64_t rowid = sqlite3_last_insert_rowid(db.handle());
    (void)db.execute(
        "INSERT INTO memories_fts(rowid, key_text, value_text) VALUES (?,?,?)",
        {SqlValue(rowid), SqlValue(plan.key_text), SqlValue(plan.value_text)});
    db.note_rows_written();  // R4-C3: a promoted row entered the bank
}

void reset_due_counters(Database& db, double now) {
    char stamp[64];
    std::snprintf(stamp, sizeof(stamp), "%.17g", now);
    (void)db.execute(
        "INSERT INTO brain_meta(key, value) VALUES('last_sleep_at', ?)"
        " ON CONFLICT(key) DO UPDATE SET value = excluded.value",
        {SqlValue(std::string(stamp))});
    (void)db.execute(
        "INSERT INTO brain_meta(key, value) VALUES('episodes_since_sleep', '0')"
        " ON CONFLICT(key) DO UPDATE SET value = '0'");
}

}  // namespace

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------

double sleep_cosine(const std::vector<float>& a,
                    const std::vector<float>& b) noexcept {
    if (a.size() != b.size() || a.empty()) {
        return 0.0;
    }
    double dot = 0.0;
    double na = 0.0;
    double nb = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const double x = static_cast<double>(a[i]);
        const double y = static_cast<double>(b[i]);
        if (!std::isfinite(x) || !std::isfinite(y)) {
            return 0.0;
        }
        dot += x * y;
        na += x * x;
        nb += y * y;
    }
    if (!(na > 0.0) || !(nb > 0.0)) {
        return 0.0;
    }
    return dot / (std::sqrt(na) * std::sqrt(nb));
}

double spectral_energy_ratio(
    const std::vector<std::vector<float>>& centered) {
    if (centered.empty() || centered[0].empty()) {
        return 0.0;
    }
    double frob_sq = 0.0;
    for (const std::vector<float>& row : centered) {
        for (const float value : row) {
            if (!std::isfinite(value)) {
                return 0.0;
            }
            frob_sq += static_cast<double>(value) * static_cast<double>(value);
        }
    }
    if (!(frob_sq > 0.0)) {
        return 0.0;
    }
    const std::size_t dim = centered[0].size();
    std::vector<double> v(dim, 1.0 / std::sqrt(static_cast<double>(dim)));
    for (const std::vector<float>& row : centered) {
        if (row.size() != dim) {
            return 0.0;
        }
        double norm_sq = 0.0;
        for (const float value : row) {
            norm_sq += static_cast<double>(value) * static_cast<double>(value);
        }
        if (norm_sq > 0.0) {
            for (std::size_t d = 0; d < dim; ++d) {
                v[d] = static_cast<double>(row[d]) / std::sqrt(norm_sq);
            }
            break;
        }
    }
    std::vector<double> u(centered.size(), 0.0);
    for (int iter = 0; iter < kSleepPowerIterations; ++iter) {
        for (std::size_t i = 0; i < centered.size(); ++i) {
            double dot = 0.0;
            for (std::size_t d = 0; d < dim; ++d) {
                dot += static_cast<double>(centered[i][d]) * v[d];
            }
            u[i] = dot;
        }
        std::vector<double> v_new(dim, 0.0);
        for (std::size_t i = 0; i < centered.size(); ++i) {
            for (std::size_t d = 0; d < dim; ++d) {
                v_new[d] += u[i] * static_cast<double>(centered[i][d]);
            }
        }
        double norm = 0.0;
        for (const double value : v_new) {
            norm += value * value;
        }
        norm = std::sqrt(norm);
        if (!(norm > 0.0)) {
            return 0.0;
        }
        for (std::size_t d = 0; d < dim; ++d) {
            v[d] = v_new[d] / norm;
        }
    }
    double s0_sq = 0.0;
    for (std::size_t i = 0; i < centered.size(); ++i) {
        double dot = 0.0;
        for (std::size_t d = 0; d < dim; ++d) {
            dot += static_cast<double>(centered[i][d]) * v[d];
        }
        s0_sq += dot * dot;
    }
    return s0_sq / frob_sq;
}

bool promotion_eligible(std::size_t members,
                        std::size_t session_buckets) noexcept {
    return members >= static_cast<std::size_t>(kSleepClusterMinMembers) &&
           session_buckets >=
               static_cast<std::size_t>(kSleepMinSessionBuckets);
}

// ---------------------------------------------------------------------------
// Entry points
// ---------------------------------------------------------------------------

db::json SleepStats::to_json() const {
    db::json out;
    out["ran"] = ran;
    out["episodes"] = episodes;
    out["clusters"] = clusters;
    out["promotable"] = promotable;
    out["promoted"] = promoted;
    out["pruned_synapses"] = pruned_synapses;
    out["pruned_orphans"] = pruned_orphans;
    out["deadline_skipped"] = deadline_skipped;
    out["eligibility_dropped"] = eligibility_dropped;
    out["recentered"] = recentered;
    out["spectral_damped"] = spectral_damped;
    out["rows_visited"] = rows_visited;
    return out;
}

bool consolidation_due(const db::Database& db, double now) {
    long long episodes = 0;
    const std::optional<db::SqlRow> episode_row = db.query_one(
        "SELECT value FROM brain_meta WHERE key = 'episodes_since_sleep'");
    if (episode_row.has_value() && !episode_row->is_null("value")) {
        const std::string text_value = episode_row->get_text("value");
        try {
            episodes = std::stoll(text_value);
        } catch (...) {
            episodes = 0;
        }
    }
    if (episodes < kConsolidationMinEpisodes) {
        return false;
    }
    double last_sleep_at = 0.0;
    const std::optional<db::SqlRow> sleep_row = db.query_one(
        "SELECT value FROM brain_meta WHERE key = 'last_sleep_at'");
    if (sleep_row.has_value() && !sleep_row->is_null("value")) {
        const std::string text_value = sleep_row->get_text("value");
        try {
            last_sleep_at = std::stod(text_value);
        } catch (...) {
            last_sleep_at = 0.0;
        }
    }
    return (now - last_sleep_at) >= kConsolidationMinIntervalSeconds;
}

namespace {
SleepStats consolidate_impl(Database& db, double now,
                            const std::optional<double> deadline_ms) {
    SleepStats stats;
    // One decision point for "may this process write neural state in this
    // home?" (the T3 guard seam in crow_ingest.cpp). Brain-off keeps the exact
    // zero-write behavior it had; T6/T7 will close the identity half here too,
    // which also covers the spectral rewrite and the centroid upserts below.
    if (!crow::db::vector_space_writable(db)) {
        return stats;
    }
    // R9-01: a Foreign token ledger freezes this home's CLS pass entirely,
    // even when the encoder identity above matches. read_token_ledger
    // (db/crow_migrate.hpp) is the one classifier every writer and reader of
    // the tokens column shares, and its Foreign verdict means the bank
    // belongs to a different or newer build: recall keeps its vectors dark,
    // ingest never merges into its rows, and open maintenance never migrates
    // or re-embeds it. Pruning its synapses, promoting rows over its
    // episodes, recentering its register_state or stamping its due counters
    // would be this build rewriting state it does not own, so the whole body
    // refuses here (ran=false, no write transaction) exactly like the
    // brain-off arm above. The check lives on the shared body, so the
    // automatic session-start entry (hook session-start) and the manual
    // admin evolve entry are covered together - the same shape as the vector
    // maintenance gate, which refuses its explicit promotion surface too.
    // Absent, Migratable and Canonical ledgers are untouched here: a
    // migratable home migrates to "3" at open and then sleeps as before, and
    // a canonical home keeps its due-based sleep unchanged.
    if (db::read_token_ledger(db) == db::TokenLedger::Foreign) {
        debug_line("foreign token ledger: consolidation refused");
        return stats;
    }

    // ---- bounded read/compute (no writes yet) ----------------------------
    const auto compute_started = std::chrono::steady_clock::now();
    const std::vector<Episode> episodes = load_episodes(db, now);
    stats.episodes = static_cast<std::int64_t>(episodes.size());
    const std::vector<Cluster> clusters = cluster_episodes(episodes, stats);

    std::vector<PlannedPromotion> promotions;
    for (const Cluster& cluster : clusters) {
        std::optional<PlannedPromotion> plan =
            plan_promotion(episodes, cluster);
        if (!plan.has_value()) {
            continue;
        }
        ++stats.promotable;
        promotions.push_back(std::move(*plan));
    }

    // Pre-write gate (automatic session-start only): the plan's "5 ms
    // computation before any short write transaction" is enforced here, on
    // the read/cluster/plan phase, BEFORE the write transaction opens. An
    // over-budget phase skips the write entirely: nothing is promoted,
    // pruned, recentered, or stamped, so the hook cannot be held past its
    // budget by a slow host, and the untouched due counters make the next
    // session-start retry the consolidation.
    if (deadline_ms.has_value()) {
        const double elapsed_ms =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - compute_started)
                .count();
        if (elapsed_ms > *deadline_ms) {
            stats.deadline_skipped = true;
            debug_line("session-start consolidation compute phase exceeded " +
                       std::to_string(static_cast<long long>(*deadline_ms)) +
                       " ms; write skipped");
            return stats;
        }
    }

    // ---- one short write transaction -------------------------------------
    // Promotions land first so the recenter/spectral pass that follows sees
    // the same register set on every consecutive run (idempotent stats), and
    // so the orphan sweep below never deletes an edge whose endpoint was
    // just promoted into existence.
    Transaction txn(db);

    for (const PlannedPromotion& plan : promotions) {
        if (key_exists(db, plan.reg, plan.key_text)) {
            ++stats.promoted;  // already present: still "ensured"
            continue;
        }
        write_promotion(db, plan, now);
        ++stats.promoted;
    }

    // Prune weak/idle edges (architect §5.10 step 3).
    const double prune_before = now - kSynPruneAgeDays * 86400.0;
    stats.pruned_synapses = db.execute(
        "DELETE FROM synapses WHERE weight < ? AND last_fired_at < ?",
        {SqlValue(kSynPruneWeight), SqlValue(prune_before)});

    // Prune orphan edges: row deletion (admin delete/purge, bank eviction)
    // removes memories rows without cascading, so sleep sweeps the graph.
    // An edge survives exactly when BOTH endpoints still exist, whatever its
    // weight or age, so no valid edge is ever deleted here. Runs after the
    // promotion inserts above, so a just-promoted endpoint is visible. A
    // second pass finds nothing: idempotent by construction.
    stats.pruned_orphans = db.execute(
        "DELETE FROM synapses"
        " WHERE NOT EXISTS (SELECT 1 FROM memories m"
        "                   WHERE m.entry_uid = synapses.src_uid)"
        "    OR NOT EXISTS (SELECT 1 FROM memories m"
        "                   WHERE m.entry_uid = synapses.dst_uid)");

    // Drop residual eligibility traces below the floor (non-zero only, so a
    // second run does not re-count rows that are already exactly 0).
    stats.eligibility_dropped = db.execute(
        "UPDATE synapses SET eligibility = 0.0"
        " WHERE eligibility != 0.0 AND eligibility < ?",
        {SqlValue(kSleepEligibilityFloor)});
    // R4-C3: the three passes above changed the graph a diffusion reads.
    if (stats.pruned_synapses > 0 || stats.pruned_orphans > 0 ||
        stats.eligibility_dropped > 0) {
        db.note_synapses_written();
    }

    // Recenter + spectral over the post-promotion vector set.
    const std::vector<RegisterVectors> blocks = load_register_vectors(db);
    for (const RegisterVectors& block : blocks) {
        const std::vector<float> mu_k = exact_mean(block.keys);
        std::uint32_t samples = static_cast<std::uint32_t>(
            std::min<std::size_t>(block.keys.size(), 0xFFFFFFFFu));
        const bool has_v = std::any_of(
            block.values.begin(), block.values.end(),
            [](const std::vector<float>& value) { return !value.empty(); });
        std::vector<float> mu_v;
        if (has_v) {
            std::vector<std::vector<float>> val_rows;
            val_rows.reserve(block.values.size());
            for (const std::vector<float>& value : block.values) {
                if (!value.empty()) {
                    val_rows.push_back(value);
                }
            }
            mu_v = exact_mean(val_rows);
        }
        const db::Blob blob_k = serialize_centroid(mu_k, samples);
        const db::Blob blob_v =
            has_v ? serialize_centroid(mu_v, samples) : db::Blob{};
        (void)db.execute(
            "INSERT INTO register_state (register, dim, sample_count,"
            " centroid_k, centroid_v, updated_at) VALUES (?, ?, ?, ?, ?, ?)"
            " ON CONFLICT(register) DO UPDATE SET"
            " dim = excluded.dim, sample_count = excluded.sample_count,"
            " centroid_k = excluded.centroid_k,"
            " centroid_v = COALESCE(excluded.centroid_v,"
            " register_state.centroid_v),"
            " updated_at = excluded.updated_at",
            {SqlValue(block.reg),
             SqlValue(static_cast<std::int64_t>(kEmbeddingDim)),
             SqlValue(static_cast<std::int64_t>(samples)),
             blob_k.empty() ? SqlValue(nullptr) : SqlValue(blob_k),
             blob_v.empty() ? SqlValue(nullptr) : SqlValue(blob_v),
             SqlValue(now)});
        ++stats.recentered;

        // Spectral homeostasis on the same block (centered by the fresh mean).
        if (block.uids.empty()) {
            continue;
        }
        std::vector<std::vector<float>> centered;
        centered.reserve(block.keys.size());
        for (const std::vector<float>& key : block.keys) {
            std::vector<float> row(kEmbeddingDim, 0.0f);
            for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
                row[d] = key[d] - mu_k[d];
            }
            centered.push_back(std::move(row));
        }
        if (!(spectral_energy_ratio(centered) > kSleepSpectralCap)) {
            continue;
        }
        std::vector<std::vector<float>> keys = block.keys;
        if (!damp_dominant(keys, mu_k)) {
            continue;
        }
        ++stats.spectral_damped;
        for (std::size_t i = 0; i < block.uids.size(); ++i) {
            const db::Blob blob = serialize_vector(keys[i]);
            if (blob.empty()) {
                continue;
            }
            (void)db.execute(
                "UPDATE memories SET key_vec = ? WHERE entry_uid = ?",
                {SqlValue(blob), SqlValue(block.uids[i])});
            db.note_rows_written();  // R4-C3: a stored vector changed
        }
    }

    // Due-counter reset lives in the same transaction so a failed promotion
    // rollbacks the schedule too (plan: successful consolidation resets).
    reset_due_counters(db, now);

    txn.commit();
    stats.ran = true;
    return stats;
}
}  // namespace

SleepStats consolidate(db::Database& db, double now) {
    // Manual entry: full behavior, no compute deadline.
    return consolidate_impl(db, now, std::nullopt);
}

db::json run_evolve(db::Database& db, double now) {
    db::json out;
    out["candidates"] = collect_candidates(db);
    out["threshold_hits"] = 3;
    out["threshold_avg_sim"] = 0.55;
    const SleepStats stats = consolidate(db, now);
    out["sleep"] = stats.to_json();
    return out;
}

SleepStats consolidate_if_due(db::Database& db, double now) {
    if (!crow::db::vector_space_writable(db)) {
        return SleepStats{};
    }
    if (!consolidation_due(db, now)) {
        return SleepStats{};  // ran = false, no writes
    }
    // Automatic entry: same body, but the pre-write compute deadline applies.
    // The knob is read here, never in the manual path, so an explicit
    // `admin evolve` always runs to completion however the variable is set.
    return consolidate_impl(db, now, compute_deadline_ms());
}

}  // namespace brain
}  // namespace crow
