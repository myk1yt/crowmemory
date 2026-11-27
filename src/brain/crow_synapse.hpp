#pragma once

// crow_synapse.hpp - SYNAPSE, the spreading-activation half of Crow Brain v2
// (plan Phase 2, unit P2-02).
//
// The Hopfield readout in crow_brain answers "which stored memory does this
// query retrieve". SYNAPSE answers the follow-up question a biological
// associative network asks next: "what does that memory lead to". A retrieved
// row is a seed; its synaptic neighbours are reached by a two-hop leaky
// integrate-and-fire (LIF) diffusion, and the resulting activation is what
// lets a causally related row with no shared words surface at all.
//
// Everything here is deterministic and read-mostly:
//
//  * Write path. `wire_ingest_synapses` runs inside the caller's ingest
//    transaction and upserts the plasticity edges that one new memory row
//    creates: a temporal edge to the row ingested immediately before it in
//    the same project, and STDP causal/LTD edges to opposite-valence rows of
//    the same (register, project) inside the STDP window. Oja homeostasis is
//    applied whenever an edge is re-fired.
//  * Co-recall and post-tool plasticity. `wire_cofire_synapses` (the
//    recall-statistics unit) writes the `hebbian_cofire` edges of one result
//    set with the Oja rule and the outgoing-sum cap; `wire_posttool_error_fix`
//    (the hooks unit) fires the error -> fix causal edge when PostToolUse
//    transitions from a failing to a passing build. Both are inert until a
//    later wiring unit calls them; nothing in the recall output changes.
//  * Read path. `spread_activation` reads the synapse table once per recall,
//    decays each edge by its CfC availability, runs exactly two LIF hops with
//    fan-effect dilution and k-WTA lateral inhibition, and returns one
//    activation per candidate row. It never writes.
//  * Persistence. Edges live in the `synapses` table of crow.db (the v2.1
//    additive schema). There is no second state file, so the SQLite backup
//    API round-trips the graph with the rest of the database.

#include "db/crow_db.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace crow {
namespace brain {

// ---------------------------------------------------------------------------
// Frozen hyperparameters (plan "Frozen hyperparameters" addendum,
// architect-report-step5preview §5.6-§5.8)
// ---------------------------------------------------------------------------

// Weight bounds and learning rates.
inline constexpr double kSynWeightMax = 1.0;
inline constexpr double kSynOjaEta = 0.05;
inline constexpr double kSynTemporalEta = 0.02;
inline constexpr double kSynOutgoingSumCap = 4.0;

// Eligibility trace bounds. The trace is a decaying co-activation signal
// stored in `synapses.eligibility`; it is clamped to [0, 1] like a weight so
// a long-lived edge can never carry an unbounded value.
inline constexpr double kEligibilityMax = 1.0;

// STDP windows.
inline constexpr double kStdpAPlus = 0.35;
inline constexpr double kStdpAMinus = 0.15;
inline constexpr double kStdpTauPlus = 900.0;
inline constexpr double kStdpTauMinus = 1800.0;

// CfC / eligibility time constants (seconds).
inline constexpr double kCfcTauTemporal = 21600.0;
inline constexpr double kCfcTauStdp = 86400.0;

// LIF diffusion.
inline constexpr std::size_t kDiffusionSeeds = 16;
inline constexpr int kDiffusionHops = 2;
inline constexpr double kFanExponent = 0.5;
inline constexpr std::size_t kDiffusionKta = 8;
inline constexpr double kLifLeak = 0.55;
inline constexpr double kLifThetaMin = 0.05;

// Co-recall set cap: `wire_cofire_synapses` writes pairs for at most this
// strongest rows of one result set (the same bound as the diffusion seeds),
// so one recall writes at most kCofireMaxRows * (kCofireMaxRows - 1) directed
// edges and a large --top-k cannot become an O(n^2) write storm.
inline constexpr std::size_t kCofireMaxRows = kDiffusionSeeds;

// Sleep-time pruning thresholds (architect §5.10 step 3).
inline constexpr double kSynPruneWeight = 0.02;
inline constexpr double kSynPruneAgeDays = 30.0;

// A temporal edge starts here: directly time-adjacent rows are associated,
// but the association is weaker than a causal one (kStdpAPlus).
inline constexpr double kTemporalEdgeWeight = 0.25;

// Edge type spellings stored in `synapses.edge_type`. A causal pair always
// uses `kEdgeStdpCausal` and always points error -> fix; STDP depression
// lowers that same weight instead of creating a second edge type.
// `kEdgeHebbianCofire` is the co-recall Oja edge written by
// `wire_cofire_synapses`; the diffusion already reads the type.
inline constexpr std::string_view kEdgeTemporal = "temporal";
inline constexpr std::string_view kEdgeStdpCausal = "stdp_causal";
inline constexpr std::string_view kEdgeHebbianCofire = "hebbian_cofire";

// ---------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------

struct SynapseEdge {
    std::string src_uid;
    std::string dst_uid;
    std::string edge_type;
    double weight = 0.0;
    double eligibility = 0.0;
    double last_fired_at = 0.0;
};

// Per-row result of one diffusion.
struct SpreadResult {
    // Aligned with the candidate vector handed to `spread_activation`.
    std::vector<double> spread;
    // True when at least one edge was traversed (cold start = all zeros).
    bool active = false;
};

// ---------------------------------------------------------------------------
// Write path (ingest)
// ---------------------------------------------------------------------------

// Upserts the plasticity edges created by one newly inserted memory row.
// `reg` is the row's register, `entry_uid` the row just written, `created_at`
// its ingest timestamp, `polarity_net` its signed net polarity and `project`
// its slug (empty when the row carries no project). Must be called inside the
// caller's ingest transaction; every statement is a short autocommit-safe
// upsert.
void wire_ingest_synapses(db::Database& db, std::string_view reg,
                          const std::string& entry_uid, double created_at,
                          double polarity_net, const std::string& project);

// Oja homeostasis applied to one edge: dw = eta * y * (x - y * w).
[[nodiscard]] double oja_update(double weight, double pre, double post,
                                double eta) noexcept;

// STDP causal potentiation for a negative row followed by a positive one.
[[nodiscard]] double stdp_potentiate(double weight, double dt) noexcept;

// STDP depression for the reverse order (fix recorded before the error).
[[nodiscard]] double stdp_depress(double weight, double dt) noexcept;

// CfC availability of an edge last fired `dt` seconds ago, in (0, 1].
[[nodiscard]] double cfc_availability(double dt) noexcept;

// ---------------------------------------------------------------------------
// Write path (co-recall and post-tool plasticity, P2-03 helpers)
// ---------------------------------------------------------------------------
//
// These three writers are precise primitives for later wiring units: the
// recall-statistics unit calls `wire_cofire_synapses` from its stats
// transaction, the hooks unit calls `wire_posttool_error_fix` after a
// post-tool build result is recorded. Nothing in this file calls them, so
// today's recall output and ingest behaviour are byte-identical. Both writers
// must be gated by the caller on `brain::brain_enabled()` so CROW_BRAIN=0
// keeps the exact legacy path (the same contract `observe_ingest` honours).

// Co-recall Hebbian Oja update (plan round-2: "co-fire edges use Oja
// eta=0.05 with outgoing sum cap 4.0"; proposal: "neurons that fire together,
// wire together").
//
// `uids` is one recall's result set and `activations` the aligned strengths
// the caller observed (both must have the same size). Rows with an empty uid
// or a non-finite / non-positive activation did not fire and are skipped.
// The set is reduced deterministically (strongest activation first, uid
// tie-break), deduplicated, and capped at kCofireMaxRows; a uid that is not
// present in `memories` is dropped so no edge ever points at a missing row.
//
// For every surviving pair (a, b) both directed `hebbian_cofire` edges are
// upserted with the frozen Oja rule
//     w <- clamp(w + kSynOjaEta * y * (x - y * w), 0, kSynWeightMax)
// where x is the source activation and y the destination activation, so a
// new edge starts at kSynOjaEta * x * y and repeated co-recalls drive it
// toward min(x / y, kSynWeightMax). On every fire the edge's eligibility trace
// is decayed over kCfcTauStdp seconds and pulsed by the co-activation
// x * y (the classic decaying pre*post trace), clamped to [0, kEligibilityMax],
// and `last_fired_at` becomes `now`.
//
// After the batch, every touched source has its whole outgoing weight sum
// (all edge types) enforced against kSynOutgoingSumCap by proportional
// renormalization - each scale factor is <= 1, so the [0,1] clamp survives.
// `now` is supplied by the caller (track_hits already has its timestamp);
// a non-finite value falls back to platform::now_seconds(). Every statement
// is a short upsert, safe inside the caller's transaction.
void wire_cofire_synapses(db::Database& db,
                          const std::vector<std::string>& uids,
                          const std::vector<double>& activations, double now);

// Stored eligibility trace after `dt` seconds without a fire:
// eligibility * exp(-dt / kCfcTauStdp), clamped to [0, kEligibilityMax].
// A non-finite trace reads as 0 (corruption carries no signal); a negative
// dt reads as 0 elapsed seconds; a +infinity dt wipes the trace to 0; any
// non-finite result reads as 0.
[[nodiscard]] double decay_eligibility(double eligibility,
                                       double dt) noexcept;

// Trace stored by one fire: decay the stored value from `last_fired_at` to
// `now`, then add `pulse`, clamped to [0, kEligibilityMax]. A non-finite
// pulse counts as 0. This is the single maintenance point for
// `synapses.eligibility`; the decay constant is kCfcTauStdp (86400 s), which
// the plan keeps separate from the STDP windows tau+ / tau-.
[[nodiscard]] double update_eligibility(double eligibility,
                                        double last_fired_at, double now,
                                        double pulse) noexcept;

// Outgoing-sum homeostasis (mimov26pro §5.3: "per-source outgoing sum
// capped at 4.0 with proportional renormalization"). Scales every outgoing
// edge of `src_uid` - all edge types - by kSynOutgoingSumCap / current_sum
// when the sum of positive finite weights exceeds the cap. Returns true when
// a scale was applied; an already-capped source is a no-op up to
// floating-point rounding. `wire_cofire_synapses` runs this for every source
// it touches; other writers may call it directly.
[[nodiscard]] bool enforce_outgoing_sum_cap(db::Database& db,
                                            const std::string& src_uid);

// Post-tool error -> fix learning (plan P2-03; research report: "linking
// error traces -> fix traces when PostToolUse transitions from exit != 0 to
// exit = 0").
//
// `error_uid` / `error_at` identify the row that recorded the failing build,
// `fix_uid` / `fix_at` the row that recorded the subsequent success. The
// caller decides which pair is causal - the helper deliberately does not
// require a shared register, because the proposal's chain is error(bug) ->
// fix(arch/context) - and may call once per fix row.
//
// The `stdp_causal` edge always points error -> fix. Forward order
// (fix at or after the error) potentiates the frozen rule
// w = min(kSynWeightMax, w + kStdpAPlus * exp(-dt / kStdpTauPlus)); reverse
// order (the fix predates the error) depresses the same edge by
// kStdpAMinus * exp(-dt / kStdpTauMinus) and deletes it when the weight
// reaches 0, so no zero-signal row is kept. dt = |fix_at - error_at|,
// `last_fired_at` becomes max(error_at, fix_at), and the eligibility trace is
// decayed over kCfcTauStdp then pulsed with the STDP trace
// (+kStdpAPlus * exp(-dt / kStdpTau+) on potentiation,
// -kStdpAMinus * exp(-dt / kStdpTau-) on depression), clamped to
// [0, kEligibilityMax].
//
// Returns true when this call wrote or deleted an edge. No-op (false) when
// either uid is empty, the two uids are equal (a row cannot be its own
// cause), either uid is missing from `memories` (no dangling edge), or a
// timestamp is non-finite.
[[nodiscard]] bool wire_posttool_error_fix(db::Database& db,
                                           const std::string& error_uid,
                                           double error_at,
                                           const std::string& fix_uid,
                                           double fix_at);

// ---------------------------------------------------------------------------
// Read path (recall)
// ---------------------------------------------------------------------------

// Two-hop LIF spreading activation over the synapse graph.
//
// `uids` are the candidate rows of this recall and `seed_potential` their
// membrane potential (the caller supplies the text similarity; an entry of
// 0.0 means "not a seed"). Rows are seeds when their potential is positive,
// ordered by potential descending and capped at kDiffusionSeeds.
//
// Per hop:  I_j  = sum_i W_ij * s_i / max(1, outdeg(i))^kFanExponent
//           V_j  = kLifLeak * V_j + I_j
//           theta = max(kLifThetaMin, 0.5 * median(V over the k-WTA set))
//           s_j  = V_j >= theta ? V_j / theta : 0
// The k-WTA set is the kDiffusionKta highest potentials of the hop; every
// other row is zeroed (lateral inhibition). Exactly kDiffusionHops hops run.
//
// spread_j = clamp(max_over_hops(V_j) / (max seed potential + eps), 0, 1)
[[nodiscard]] SpreadResult spread_activation(
    const db::Database& db, const std::vector<std::string>& uids,
    const std::vector<double>& seed_potential);

// Number of synapse rows, for diagnostics.
[[nodiscard]] std::int64_t synapse_count(const db::Database& db);

}  // namespace brain
}  // namespace crow
