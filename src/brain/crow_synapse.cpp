// crow_synapse.cpp - implementation of src/brain/crow_synapse.hpp (unit P2-02;
// the co-recall / post-tool plasticity helpers are the P2-03 primitives).
//
// Deterministic by construction: every constant is frozen in the header, the
// diffusion visits rows in candidate order, the k-WTA cut uses a total order
// over (potential, uid), and the median is taken over a sorted copy. Same
// database bytes in, same floats out, on every process and every SIMD backend
// (no vector kernel is used here at all). The plasticity writers clamp every
// value they store (weight, eligibility, outgoing sum) and refuse to create
// an edge whose row is not in `memories`.

#include "brain/crow_synapse.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "platform/crow_platform.hpp"

namespace crow {
namespace brain {

namespace {

constexpr double kSpreadEpsilon = 1e-12;

double clamp01(double value) noexcept {
    return std::min(std::max(value, 0.0), 1.0);
}

// Median of a sorted-ascending copy. An even count averages the two middle
// values, which is the standard definition and the one the frozen threshold
// formula assumes.
double median_of(std::vector<double> values) {
    if (values.empty()) {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    const std::size_t n = values.size();
    return (n % 2 == 1) ? values[n / 2]
                        : 0.5 * (values[n / 2 - 1] + values[n / 2]);
}

double clamp_eligibility(double value) noexcept {
    return std::min(std::max(value, 0.0), kEligibilityMax);
}

// Membership test for the plasticity writers: an edge whose row is not in
// `memories` would carry no signal in the diffusion (row_of drops it), so
// the writers refuse to create one in the first place.
bool uid_present(const db::Database& db, const std::string& uid) {
    if (uid.empty()) {
        return false;
    }
    return db.query_one("SELECT entry_uid FROM memories WHERE entry_uid = ?",
                        {db::SqlValue(uid)})
        .has_value();
}

// One `IN` probe for a whole candidate set (kCofireMaxRows at most).
std::unordered_set<std::string> present_uids(
    const db::Database& db, const std::vector<std::string>& uids) {
    std::unordered_set<std::string> out;
    if (uids.empty()) {
        return out;
    }
    std::string sql = "SELECT entry_uid FROM memories WHERE entry_uid IN (?";
    std::vector<db::SqlValue> params;
    params.reserve(uids.size());
    params.emplace_back(uids.front());
    for (std::size_t i = 1; i < uids.size(); ++i) {
        sql.push_back(',');
        sql.push_back('?');
        params.emplace_back(uids[i]);
    }
    sql.push_back(')');
    out.reserve(uids.size() * 2);
    for (const db::SqlRow& row : db.query(sql, params)) {
        out.insert(row.get_text("entry_uid"));
    }
    return out;
}

// One directed `hebbian_cofire` edge: Oja update on the weight, eligibility
// decay + co-activation pulse on the trace, last_fired_at := now. A weight
// Oja drives to 0 deletes the row instead of storing a silent edge (the same
// rule the STDP writer uses).
void upsert_cofire_edge(db::Database& db, const std::string& src,
                        const std::string& dst, double pre, double post,
                        double now) {
    double weight = 0.0;
    double eligibility = 0.0;
    double last_fired = now;
    const std::optional<db::SqlRow> existing = db.query_one(
        "SELECT weight, eligibility, last_fired_at FROM synapses"
        " WHERE src_uid = ? AND dst_uid = ? AND edge_type = ?",
        {db::SqlValue(src), db::SqlValue(dst),
         db::SqlValue(std::string(kEdgeHebbianCofire))});
    if (existing.has_value()) {
        weight = existing->get_real("weight");
        eligibility = existing->get_real("eligibility");
        last_fired = existing->get_real("last_fired_at");
        if (!std::isfinite(weight)) {
            weight = 0.0;
        }
        if (!std::isfinite(eligibility)) {
            eligibility = 0.0;
        }
        if (!std::isfinite(last_fired)) {
            last_fired = now;
        }
    }
    const double new_weight = oja_update(weight, pre, post, kSynOjaEta);
    if (!(new_weight > 0.0)) {
        if (existing.has_value()) {
            (void)db.execute(
                "DELETE FROM synapses WHERE src_uid = ? AND dst_uid = ?"
                " AND edge_type = ?",
                {db::SqlValue(src), db::SqlValue(dst),
                 db::SqlValue(std::string(kEdgeHebbianCofire))});
        }
        return;
    }
    const double new_eligibility =
        update_eligibility(eligibility, last_fired, now, pre * post);
    (void)db.execute(
        "INSERT INTO synapses (src_uid, dst_uid, edge_type, weight,"
        " eligibility, last_fired_at) VALUES (?, ?, ?, ?, ?, ?)"
        " ON CONFLICT(src_uid, dst_uid, edge_type) DO UPDATE SET"
        " weight = excluded.weight, eligibility = excluded.eligibility,"
        " last_fired_at = excluded.last_fired_at",
        {db::SqlValue(src), db::SqlValue(dst),
         db::SqlValue(std::string(kEdgeHebbianCofire)), db::SqlValue(new_weight),
         db::SqlValue(new_eligibility), db::SqlValue(now)});
}

}  // namespace

double oja_update(double weight, double pre, double post, double eta) noexcept {
    const double delta = eta * post * (pre - post * weight);
    if (!std::isfinite(delta)) {
        return weight;
    }
    return std::min(std::max(weight + delta, 0.0), kSynWeightMax);
}

double stdp_potentiate(double weight, double dt) noexcept {
    const double decay = std::exp(-std::max(0.0, dt) / kStdpTauPlus);
    return std::min(weight + kStdpAPlus * decay, kSynWeightMax);
}

double stdp_depress(double weight, double dt) noexcept {
    const double decay = std::exp(-std::max(0.0, dt) / kStdpTauMinus);
    return std::max(weight - kStdpAMinus * decay, 0.0);
}

double cfc_availability(double dt) noexcept {
    const double age = std::max(0.0, dt);
    if (!std::isfinite(age)) {
        return 0.0;
    }
    return std::exp(-age / kCfcTauTemporal);
}

// ---------------------------------------------------------------------------
// Write path
// ---------------------------------------------------------------------------

void wire_ingest_synapses(db::Database& db, std::string_view reg,
                          const std::string& entry_uid, double created_at,
                          double polarity_net, const std::string& project) {
    // --- temporal edge: the row ingested immediately before this one, when
    // both share a project (an empty slug on both sides means "no project",
    // which matches). Oja homeostasis is applied when the edge already
    // exists, so repeated adjacency drives the weight to its fixed point
    // instead of growing without bound.
    {
        const std::optional<db::SqlRow> previous = db.query_one(
            "SELECT entry_uid, project FROM memories"
            " WHERE entry_uid != ? ORDER BY id DESC LIMIT 1",
            {db::SqlValue(entry_uid)});
        if (previous.has_value()) {
            std::string previous_project;
            if (!previous->is_null("project")) {
                previous_project = previous->get_text("project");
            }
            if (previous_project == project) {
                const std::string previous_uid = previous->get_text("entry_uid");
                const std::optional<db::SqlRow> existing = db.query_one(
                    "SELECT weight FROM synapses WHERE src_uid = ? AND"
                    " dst_uid = ? AND edge_type = ?",
                    {db::SqlValue(previous_uid), db::SqlValue(entry_uid),
                     db::SqlValue(std::string(kEdgeTemporal))});
                double weight = kTemporalEdgeWeight;
                if (existing.has_value()) {
                    weight = oja_update(existing->get_real("weight"), 1.0, 1.0,
                                        kSynTemporalEta);
                }
                (void)db.execute(
                    "INSERT INTO synapses (src_uid, dst_uid, edge_type, weight,"
                    " eligibility, last_fired_at) VALUES (?, ?, ?, ?, 0.0, ?)"
                    " ON CONFLICT(src_uid, dst_uid, edge_type) DO UPDATE SET"
                    " weight = excluded.weight,"
                    " last_fired_at = excluded.last_fired_at",
                    {db::SqlValue(previous_uid), db::SqlValue(entry_uid),
                     db::SqlValue(std::string(kEdgeTemporal)),
                     db::SqlValue(weight), db::SqlValue(created_at)});
            }
        }
    }

    // --- STDP: opposite-valence rows of the same (register, project) inside
    // the causal window. A positive row ingested within tau+ of a negative
    // one is the "error then fix" order and potentiates; the reverse order
    // (the fix was recorded before the error) depresses the same edge. The
    // edge always points error -> fix, so direction lives in the edge, valence
    // stays in polarity_net, and a weight is never negative.
    if (polarity_net == 0.0) {
        return;
    }
    const bool new_is_negative = polarity_net < 0.0;
    const bool potentiate = !new_is_negative;
    std::string sql =
        "SELECT entry_uid, polarity_net, updated_at FROM memories"
        " WHERE register = ? AND entry_uid != ? AND status != 'archived'";
    std::vector<db::SqlValue> params;
    params.emplace_back(std::string(reg));
    params.emplace_back(entry_uid);
    if (project.empty()) {
        sql += " AND project IS NULL";
    } else {
        sql += " AND project = ?";
        params.emplace_back(project);
    }
    const std::vector<db::SqlRow> partners = db.query(sql, params);
    for (const db::SqlRow& partner : partners) {
        const double partner_polarity = partner.get_real("polarity_net");
        if (partner_polarity == 0.0 ||
            (partner_polarity < 0.0) == new_is_negative) {
            continue;  // same valence: no STDP direction
        }
        const double partner_at = partner.get_real("updated_at");
        const double dt = std::fabs(created_at - partner_at);
        if (dt > (potentiate ? kStdpTauPlus : kStdpTauMinus)) {
            continue;  // outside the STDP window
        }
        // error -> fix, whichever of the two was ingested second.
        const std::string& error_uid =
            new_is_negative ? entry_uid : partner.get_text("entry_uid");
        const std::string& fix_uid =
            new_is_negative ? partner.get_text("entry_uid") : entry_uid;
        const std::optional<db::SqlRow> existing = db.query_one(
            "SELECT weight FROM synapses WHERE src_uid = ? AND dst_uid = ?"
            " AND edge_type = ?",
            {db::SqlValue(error_uid), db::SqlValue(fix_uid),
             db::SqlValue(std::string(kEdgeStdpCausal))});
        double weight = existing.has_value() ? existing->get_real("weight")
                                             : 0.0;
        weight = potentiate ? stdp_potentiate(weight, dt)
                            : stdp_depress(weight, dt);
        if (!(weight > 0.0)) {
            // A fully depressed edge carries no signal; drop it rather than
            // keep a zero-weight row in the graph.
            (void)db.execute(
                "DELETE FROM synapses WHERE src_uid = ? AND dst_uid = ?"
                " AND edge_type = ?",
                {db::SqlValue(error_uid), db::SqlValue(fix_uid),
                 db::SqlValue(std::string(kEdgeStdpCausal))});
            continue;
        }
        (void)db.execute(
            "INSERT INTO synapses (src_uid, dst_uid, edge_type, weight,"
            " eligibility, last_fired_at) VALUES (?, ?, ?, ?, 0.0, ?)"
            " ON CONFLICT(src_uid, dst_uid, edge_type) DO UPDATE SET"
            " weight = excluded.weight, last_fired_at = excluded.last_fired_at",
            {db::SqlValue(error_uid), db::SqlValue(fix_uid),
             db::SqlValue(std::string(kEdgeStdpCausal)), db::SqlValue(weight),
             db::SqlValue(created_at)});
    }
    // R4-C3: an ingest can add, potentiate or drop edges, so the adjacency a
    // diffusion reads is stale from here on.
    db.note_synapses_written();
}

// ---------------------------------------------------------------------------
// Write path (co-recall and post-tool plasticity)
// ---------------------------------------------------------------------------

double decay_eligibility(double eligibility, double dt) noexcept {
    if (!std::isfinite(eligibility)) {
        return 0.0;
    }
    const double trace = clamp_eligibility(eligibility);
    const double age = std::max(0.0, dt);
    if (!std::isfinite(age)) {
        return 0.0;
    }
    const double out = trace * std::exp(-age / kCfcTauStdp);
    if (!std::isfinite(out)) {
        return 0.0;
    }
    return clamp_eligibility(out);
}

double update_eligibility(double eligibility, double last_fired_at,
                          double now, double pulse) noexcept {
    double age = now - last_fired_at;
    if (!std::isfinite(age)) {
        age = 0.0;
    }
    const double decayed = decay_eligibility(eligibility, age);
    const double add = std::isfinite(pulse) ? pulse : 0.0;
    const double out = decayed + add;
    if (!std::isfinite(out)) {
        return decayed;
    }
    return clamp_eligibility(out);
}

bool enforce_outgoing_sum_cap(db::Database& db, const std::string& src_uid) {
    if (src_uid.empty()) {
        return false;
    }
    double sum = 0.0;
    const std::vector<db::SqlRow> rows =
        db.query("SELECT weight FROM synapses WHERE src_uid = ?",
                 {db::SqlValue(src_uid)});
    for (const db::SqlRow& row : rows) {
        const double weight = row.get_real("weight");
        if (std::isfinite(weight) && weight > 0.0) {
            sum += weight;
        }
    }
    if (!std::isfinite(sum) || !(sum > kSynOutgoingSumCap)) {
        return false;
    }
    const double scale = kSynOutgoingSumCap / sum;
    if (!std::isfinite(scale) || !(scale > 0.0)) {
        return false;
    }
    (void)db.execute("UPDATE synapses SET weight = weight * ? WHERE src_uid = ?",
                     {db::SqlValue(scale), db::SqlValue(src_uid)});
    db.note_synapses_written();  // R4-C3: the graph a diffusion reads changed
    return true;
}

void wire_cofire_synapses(db::Database& db,
                          const std::vector<std::string>& uids,
                          const std::vector<double>& activations,
                          double now) {
    if (uids.empty() || uids.size() != activations.size()) {
        return;
    }
    if (!std::isfinite(now)) {
        now = platform::now_seconds();
    }

    // Rows that fired: finite activation > 0 and a non-empty uid.
    struct Fired {
        std::string uid;
        double activation;
    };
    std::vector<Fired> fired;
    fired.reserve(uids.size());
    for (std::size_t i = 0; i < uids.size(); ++i) {
        const double activation = activations[i];
        if (uids[i].empty() || !std::isfinite(activation) ||
            !(activation > 0.0)) {
            continue;
        }
        fired.push_back({uids[i], activation});
    }
    if (fired.size() < 2) {
        return;
    }

    // Deterministic reduction: strongest first with a uid tie-break (the same
    // total order the diffusion uses for seeds), then deduplicate (the
    // strongest occurrence of a repeated uid wins), then cap the set.
    std::sort(fired.begin(), fired.end(),
              [](const Fired& a, const Fired& b) {
                  if (a.activation != b.activation) {
                      return a.activation > b.activation;
                  }
                  return a.uid < b.uid;
              });
    std::vector<Fired> unique;
    unique.reserve(fired.size());
    std::unordered_set<std::string> seen;
    seen.reserve(fired.size() * 2);
    for (const Fired& entry : fired) {
        if (seen.insert(entry.uid).second) {
            unique.push_back(entry);
        }
    }
    if (unique.size() > kCofireMaxRows) {
        unique.resize(kCofireMaxRows);
    }
    if (unique.size() < 2) {
        return;
    }

    // Existence filter: a uid that is not in `memories` (purged, or a caller
    // bug) never receives or sources an edge.
    std::vector<std::string> candidates;
    candidates.reserve(unique.size());
    for (const Fired& entry : unique) {
        candidates.push_back(entry.uid);
    }
    const std::unordered_set<std::string> present = present_uids(db, candidates);
    std::vector<Fired> alive;
    alive.reserve(unique.size());
    for (const Fired& entry : unique) {
        if (present.count(entry.uid) != 0) {
            alive.push_back(entry);
        }
    }
    if (alive.size() < 2) {
        return;
    }

    // Every unordered pair, both directions: co-recall is a symmetric
    // association, so either row can seed the other in a later diffusion.
    // Each directed row is touched at most once per call, so the Oja results
    // do not depend on the enumeration order.
    for (std::size_t i = 0; i + 1 < alive.size(); ++i) {
        for (std::size_t j = i + 1; j < alive.size(); ++j) {
            upsert_cofire_edge(db, alive[i].uid, alive[j].uid,
                               alive[i].activation, alive[j].activation, now);
            upsert_cofire_edge(db, alive[j].uid, alive[i].uid,
                               alive[j].activation, alive[i].activation, now);
        }
    }

    // Outgoing-sum homeostasis over every source the batch touched, in a
    // deterministic (sorted) order. Sources are independent - scaling A's
    // outgoing rows never changes B's sum - so the order cannot change the
    // stored graph.
    std::vector<std::string> touched;
    touched.reserve(alive.size());
    for (const Fired& entry : alive) {
        touched.push_back(entry.uid);
    }
    std::sort(touched.begin(), touched.end());
    for (const std::string& src : touched) {
        (void)enforce_outgoing_sum_cap(db, src);
    }
    // R4-C3: this writer runs inside the recall stats transaction and is the
    // one part of it that changes the diffusion input, so the SYNAPSE cache is
    // invalidated while the text channel (rows_generation) stays valid.
    db.note_synapses_written();
}

bool wire_posttool_error_fix(db::Database& db, const std::string& error_uid,
                             double error_at, const std::string& fix_uid,
                             double fix_at) {
    if (error_uid.empty() || fix_uid.empty() || error_uid == fix_uid) {
        return false;
    }
    if (!std::isfinite(error_at) || !std::isfinite(fix_at)) {
        return false;
    }
    if (!uid_present(db, error_uid) || !uid_present(db, fix_uid)) {
        return false;
    }

    const double dt = std::fabs(fix_at - error_at);
    // error recorded first (or in the same second) -> LTP; a fix that
    // predates the error is the reverse order and depresses the same edge.
    const bool forward = fix_at >= error_at;
    const double fire_at = std::max(error_at, fix_at);

    double weight = 0.0;
    double eligibility = 0.0;
    double last_fired = fire_at;
    const std::optional<db::SqlRow> existing = db.query_one(
        "SELECT weight, eligibility, last_fired_at FROM synapses"
        " WHERE src_uid = ? AND dst_uid = ? AND edge_type = ?",
        {db::SqlValue(error_uid), db::SqlValue(fix_uid),
         db::SqlValue(std::string(kEdgeStdpCausal))});
    if (existing.has_value()) {
        weight = existing->get_real("weight");
        eligibility = existing->get_real("eligibility");
        last_fired = existing->get_real("last_fired_at");
        if (!std::isfinite(weight)) {
            weight = 0.0;
        }
        if (!std::isfinite(eligibility)) {
            eligibility = 0.0;
        }
        if (!std::isfinite(last_fired)) {
            last_fired = fire_at;
        }
    }

    double pulse = 0.0;
    if (forward) {
        weight = stdp_potentiate(weight, dt);
        pulse = kStdpAPlus * std::exp(-dt / kStdpTauPlus);
    } else {
        weight = stdp_depress(weight, dt);
        pulse = -kStdpAMinus * std::exp(-dt / kStdpTauMinus);
    }
    const double new_eligibility =
        update_eligibility(eligibility, last_fired, fire_at, pulse);

    if (!(weight > 0.0)) {
        if (existing.has_value()) {
            (void)db.execute(
                "DELETE FROM synapses WHERE src_uid = ? AND dst_uid = ?"
                " AND edge_type = ?",
                {db::SqlValue(error_uid), db::SqlValue(fix_uid),
                 db::SqlValue(std::string(kEdgeStdpCausal))});
            db.note_synapses_written();  // R4-C3: edge removed
            return true;
        }
        return false;
    }
    (void)db.execute(
        "INSERT INTO synapses (src_uid, dst_uid, edge_type, weight,"
        " eligibility, last_fired_at) VALUES (?, ?, ?, ?, ?, ?)"
        " ON CONFLICT(src_uid, dst_uid, edge_type) DO UPDATE SET"
        " weight = excluded.weight, eligibility = excluded.eligibility,"
        " last_fired_at = excluded.last_fired_at",
        {db::SqlValue(error_uid), db::SqlValue(fix_uid),
         db::SqlValue(std::string(kEdgeStdpCausal)), db::SqlValue(weight),
         db::SqlValue(new_eligibility), db::SqlValue(fire_at)});
    db.note_synapses_written();  // R4-C3: edge weight/timing changed
    return true;
}

std::int64_t synapse_count(const db::Database& db) {
    const std::optional<db::SqlRow> row =
        db.query_one("SELECT COUNT(*) AS n FROM synapses", {});
    return row.has_value() ? row->get_int("n") : 0;
}

// ---------------------------------------------------------------------------
// Read path
// ---------------------------------------------------------------------------

// R4-C3: the whole-graph scan a diffusion starts from, cached per read state.
// The stored rows are exactly what the SQL returns, in scan order, so the
// first-seen-max pairing and its `last_fired_at` rule below still run per call
// over the same sequence. Validity is the ReadState token: a synapse write on
// this connection (every writer in this file and the sleep prune) bumps
// `synapse_generation`, and a commit by another process changes SQLite's
// `data_version`, so a cached graph can never outlive an edge change.
struct SynapseEdgeRow {
    std::string src_uid;
    std::string dst_uid;
    double weight = 0.0;
    double last_fired_at = 0.0;
};

struct SynapseSnapshot {
    std::string path;
    db::ReadState state;
    std::vector<SynapseEdgeRow> rows;
};

std::mutex& synapse_cache_mutex() {
    static std::mutex mutex;
    return mutex;
}

// One graph generation at a time: a new token clears the previous entry, so no
// stale graph is kept around to be hit by a second connection that happens to
// share a generation value.
std::optional<SynapseSnapshot>& synapse_cache() {
    static std::optional<SynapseSnapshot> cache;
    return cache;
}

// Cached graph rows for the current read state. Propagates DbError unchanged,
// so a damaged table still fails the same way it did before the cache.
// A failed data_version probe reads as UINT64_MAX; the token is then unknown,
// so the snapshot must neither be served nor stored under it (R4-F4).
constexpr std::uint64_t kUnknownDataVersion =
    std::numeric_limits<std::uint64_t>::max();

std::vector<SynapseEdgeRow> synapse_rows_for(const db::Database& db) {
    const std::string path = platform::path_to_utf8(db.db_path());
    const db::ReadState state = db.read_state();  // one PRAGMA data_version
    if (state.data_version != kUnknownDataVersion) {
        std::lock_guard<std::mutex> guard(synapse_cache_mutex());
        const std::optional<SynapseSnapshot>& cache = synapse_cache();
        if (cache.has_value() && cache->path == path &&
            cache->state.same_synapses(state)) {
            ++db::read_cache_stats().edge_hits;
            return cache->rows;
        }
    }
    {
        std::lock_guard<std::mutex> guard(synapse_cache_mutex());
        ++db::read_cache_stats().edge_misses;
    }
    std::vector<SynapseEdgeRow> rows;
    for (const db::SqlRow& row :
         db.query("SELECT src_uid, dst_uid, weight, last_fired_at FROM"
                  " synapses",
                  {})) {
        SynapseEdgeRow edge;
        edge.src_uid = row.get_text("src_uid");
        edge.dst_uid = row.get_text("dst_uid");
        edge.weight = row.get_real("weight");
        edge.last_fired_at = row.get_real("last_fired_at");
        rows.push_back(std::move(edge));
    }
    // A write that landed during the scan makes this snapshot unusable; the
    // second token read is the only signal available without a snapshot
    // handle. A failed probe on either side leaves the version unknown, and
    // the graph is dropped rather than stored under UINT64_MAX (R4-F4).
    const db::ReadState after = db.read_state();
    if (state.data_version != kUnknownDataVersion &&
        after.data_version != kUnknownDataVersion &&
        after.same_synapses(state)) {
        std::lock_guard<std::mutex> guard(synapse_cache_mutex());
        SynapseSnapshot snapshot;
        snapshot.path = path;
        snapshot.state = state;
        snapshot.rows = rows;
        synapse_cache() = std::move(snapshot);
    }
    return rows;
}

SpreadResult spread_activation(const db::Database& db,
                               const std::vector<std::string>& uids,
                               const std::vector<double>& seed_potential) {
    SpreadResult result;
    result.spread.assign(uids.size(), 0.0);
    if (uids.empty() || seed_potential.size() != uids.size()) {
        return result;
    }

    // Seeds: positive potential, strongest first, capped at kDiffusionSeeds.
    // A recall whose query matches no row has no seed, so the graph is never
    // read at all: a query that scores nothing costs exactly what it cost
    // before SYNAPSE existed.
    std::vector<std::size_t> seeds;
    for (std::size_t i = 0; i < seed_potential.size(); ++i) {
        if (seed_potential[i] > 0.0) {
            seeds.push_back(i);
        }
    }
    if (seeds.empty()) {
        return result;
    }
    std::sort(seeds.begin(), seeds.end(), [&](std::size_t a, std::size_t b) {
        if (seed_potential[a] != seed_potential[b]) {
            return seed_potential[a] > seed_potential[b];
        }
        return uids[a] < uids[b];
    });
    if (seeds.size() > kDiffusionSeeds) {
        seeds.resize(kDiffusionSeeds);
    }
    double seed_peak = 0.0;
    for (const std::size_t seed : seeds) {
        seed_peak = std::max(seed_peak, seed_potential[seed]);
    }
    if (!(seed_peak > 0.0)) {
        return result;
    }

    // Row index of every uid. A uid outside the candidate set is dropped, so a
    // synapse pointing at an evicted row simply carries no signal.
    std::unordered_map<std::string, std::size_t> index;
    index.reserve(uids.size() * 2);
    for (std::size_t i = 0; i < uids.size(); ++i) {
        index.emplace(uids[i], i);
    }
    auto row_of = [&index](const std::string& uid) -> std::size_t {
        const auto found = index.find(uid);
        return found == index.end() ? static_cast<std::size_t>(-1)
                                    : found->second;
    };

    // One read of the whole graph: a 500-row bank holds at most a few hundred
    // edges, so a single scan beats a per-hop query. Several edge types may
    // connect the same pair of rows; the diffusion uses the strongest
    // association instead of double-counting it, and the fan-effect degree
    // counts distinct destinations. Edges are keyed by (src, dst) candidate
    // index and filtered to the candidate set as they are scanned, so no
    // per-edge key strings are ever built; a pair keeps the first-seen max
    // weight and its last_fired_at, exactly like the uid-keyed map did.
    std::unordered_map<std::uint64_t, double> strongest;
    std::unordered_map<std::uint64_t, double> fired_at;
    {
        // R4-C3: the graph scan is cached per read state; the pairing below is
        // not, it still runs over the same row sequence on every call.
        const std::vector<SynapseEdgeRow> rows = synapse_rows_for(db);
        strongest.reserve(rows.size() * 2);
        fired_at.reserve(rows.size() * 2);
        for (const SynapseEdgeRow& row : rows) {
            const std::size_t src = row_of(row.src_uid);
            if (src == static_cast<std::size_t>(-1)) {
                continue;  // source outside the candidate set: carries no signal
            }
            const std::size_t dst = row_of(row.dst_uid);
            if (dst == static_cast<std::size_t>(-1) || dst == src) {
                continue;
            }
            const std::uint64_t key =
                (static_cast<std::uint64_t>(src) << 32) |
                static_cast<std::uint32_t>(dst);
            const double weight = row.weight;
            const auto found = strongest.find(key);
            if (found == strongest.end() || weight > found->second) {
                strongest[key] = weight;
                fired_at[key] = row.last_fired_at;
            }
        }
    }
    if (strongest.empty()) {
        return result;  // cold start: exactly the frozen text engine
    }

    const double now = platform::now_seconds();

    // Adjacency over candidate rows only, links visited in a canonical
    // (dst, src) order so the per-row input-current sums associate in a fixed,
    // hash-implementation-independent order. The stored weight is scaled by
    // the CfC availability of the edge, so a stale association stops spreading
    // without having to be pruned first.
    struct SpreadLink {
        std::size_t src;
        std::size_t dst;
        double available;
    };
    std::vector<SpreadLink> edge_links;
    edge_links.reserve(strongest.size());
    for (const auto& link : strongest) {
        const std::size_t src = static_cast<std::size_t>(link.first >> 32);
        const std::size_t dst = static_cast<std::size_t>(link.first & 0xFFFFFFFFu);
        const double available =
            link.second * cfc_availability(now - fired_at[link.first]);
        if (!(available > 0.0)) {
            continue;
        }
        edge_links.push_back({src, dst, available});
    }
    std::sort(edge_links.begin(), edge_links.end(), [](const SpreadLink& a, const SpreadLink& b) {
        if (a.dst != b.dst) {
            return a.dst < b.dst;
        }
        return a.src < b.src;
    });
    std::vector<std::vector<std::pair<std::size_t, double>>> incoming(uids.size());
    std::vector<std::size_t> out_degree(uids.size(), 0);
    for (const SpreadLink& link : edge_links) {
        const std::size_t src = link.src;
        const std::size_t dst = link.dst;
        if (incoming[dst].empty() ||
            incoming[dst].back().first != src) {
            ++out_degree[src];
        }
        incoming[dst].emplace_back(src, link.available);
    }
    bool any_edge = false;
    for (const auto& links : incoming) {
        if (!links.empty()) {
            any_edge = true;
            break;
        }
    }
    if (!any_edge) {
        return result;  // the graph holds no edge between candidate rows
    }

    std::vector<double> potential(uids.size(), 0.0);
    std::vector<double> peak(uids.size(), 0.0);
    std::vector<double> activation(uids.size(), 0.0);
    for (const std::size_t seed : seeds) {
        potential[seed] = seed_potential[seed];
        activation[seed] = seed_potential[seed];
        peak[seed] = seed_potential[seed];
    }

    // k-WTA ranking base: uid ascending, computed once. Each hop stable-sorts
    // this base by potential descending, which yields exactly the frozen
    // (potential desc, uid asc) total order while every comparison stays a
    // double compare (the zero-potential majority never triggers a string
    // compare).
    std::vector<std::size_t> uid_asc_order(uids.size());
    for (std::size_t j = 0; j < uids.size(); ++j) {
        uid_asc_order[j] = j;
    }
    std::sort(uid_asc_order.begin(), uid_asc_order.end(),
              [&uids](std::size_t a, std::size_t b) {
                  return uids[a] < uids[b];
              });

    for (int hop = 0; hop < kDiffusionHops; ++hop) {
        // Input current, diluted by the source's fan effect.
        std::vector<double> current(uids.size(), 0.0);
        for (std::size_t j = 0; j < uids.size(); ++j) {
            double sum = 0.0;
            for (const auto& link : incoming[j]) {
                const double fan =
                    std::pow(static_cast<double>(std::max<std::size_t>(
                                 out_degree[link.first], 1)),
                             kFanExponent);
                sum += link.second * activation[link.first] / fan;
            }
            current[j] = sum;
        }
        // Leaky integration.
        for (std::size_t j = 0; j < uids.size(); ++j) {
            potential[j] = kLifLeak * potential[j] + current[j];
        }
        // k-WTA lateral inhibition: only the strongest kDiffusionKta rows keep
        // propagating. The threshold of this hop is half the median potential
        // of that survivor set, floored at kLifThetaMin.
        std::vector<std::size_t> order = uid_asc_order;
        std::stable_sort(order.begin(), order.end(),
                         [&potential](std::size_t a, std::size_t b) {
                             return potential[a] > potential[b];
                         });
        std::vector<char> keep(uids.size(), 0);
        std::vector<double> survivors;
        survivors.reserve(kDiffusionKta);
        for (std::size_t k = 0; k < order.size() && k < kDiffusionKta; ++k) {
            if (potential[order[k]] > 0.0) {
                keep[order[k]] = 1;
                survivors.push_back(potential[order[k]]);
            }
        }
        const double theta = std::max(kLifThetaMin, 0.5 * median_of(survivors));
        // Fire.
        for (std::size_t j = 0; j < uids.size(); ++j) {
            if (keep[j] == 0 || !(potential[j] >= theta)) {
                activation[j] = 0.0;
                continue;
            }
            activation[j] = potential[j] / theta;
            peak[j] = std::max(peak[j], potential[j]);
        }
        result.active = true;
    }

    for (std::size_t j = 0; j < uids.size(); ++j) {
        result.spread[j] = clamp01(peak[j] / (seed_peak + kSpreadEpsilon));
    }
    return result;
}

}  // namespace brain
}  // namespace crow
