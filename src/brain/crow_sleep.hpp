#pragma once

// crow_sleep.hpp - CLS sleep consolidation for Crow Brain v2 (Phase 3, unit
// P3-02).
//
// Awake memory is written by ingest; sleep is the offline pass that turns a
// burst of near-duplicate episodes into a small number of neocortical rules
// and clears plasticity that no longer earns its keep. This unit owns that
// pass and nothing else:
//
//  1. Deterministic replay clustering. Active rows of the last
//     kSleepWindowDays, iterated in entry_uid order, are greedily grouped by
//     key-vector cosine >= kSleepClusterCosine. Work is bounded
//     (kSleepMaxEpisodes / kSleepMaxClusters / kSleepMaxRowVisits) so a
//     session-start hook can never spin.
//  2. Tier-1 promotion. A cluster with at least kSleepClusterMinMembers
//     members spanning at least kSleepMinSessionBuckets distinct hour buckets
//     yields one DB row in `arch` or `style` (never system_prompt.md, never
//     the [model] quarantine). The key is "[sleep] " plus the top-3 shared
//     tokens; the value is the longest member value, scrubbed and truncated
//     to the rule cap. A key that already exists is not inserted twice, so a
//     second consecutive run is a no-op.
//  3. Synaptic pruning. Edges with weight < kSynPruneWeight whose last fire
//     is older than kSynPruneAgeDays are deleted; eligibility traces below
//     1e-3 are dropped; orphan edges whose src_uid or dst_uid no longer
//     exists in memories are deleted (deletion paths outside this unit do
//     not cascade, so sleep is the sweeper). An edge whose endpoints both
//     exist is never touched by the orphan sweep, whatever its weight.
//  4. Recentering. mu_k / mu_v in register_state are recomputed as the exact
//     mean over ALL of the register's active key/value vectors (entry_uid
//     order, no row cap; the replay/cluster window bound in
//     kSleepMaxEpisodes never applies here). The ingest path only ever
//     EMA-updates the centroids, so sleep is the pass that makes them the
//     true sample mean.
//  5. Spectral homeostasis. Ten power iterations over each register's
//     centered key matrix; when s0^2 / ||S||_F^2 exceeds
//     kSleepSpectralCap the dominant direction is scaled so the ratio lands
//     on the cap (step5preview §5.10 step 4 intent) and the stored unit
//     vectors are rewritten. One pass is enough: the next run sees a ratio
//     at the cap and does not re-damp, which keeps consecutive evolve dumps
//     byte-identical.
//
// Entry points (one shared body, `consolidate`):
//   * run_evolve        - manual `crow admin --action evolve`. Returns the
//                         existing evolve payload (candidates + thresholds)
//                         with an additive `sleep` stats object. No compute
//                         deadline is enforced: an explicit admin call owns
//                         its process and always completes the write.
//   * consolidate_if_due - automatic session-start gate
//                         (episodes_since_sleep >= kConsolidationMinEpisodes
//                         AND now - last_sleep_at >=
//                         kConsolidationMinIntervalSeconds). Same body, but
//                         the bounded read/cluster/plan phase is measured
//                         against kSleepComputeDeadlineMs and the write
//                         transaction is skipped entirely when the phase
//                         overran it (the due counters stay put, so a later
//                         session-start retries). The budget is a plan
//                         contract ("5 ms computation before any short write
//                         transaction"); the knob only exists so tests can
//                         force or relax it deterministically:
//                           CROW_SLEEP_COMPUTE_DEADLINE_MS  milliseconds,
//                             unset -> kSleepComputeDeadlineMs;
//                             "0"     -> any compute trips it (tests);
//                             malformed or negative -> the frozen default
//                             (fail-open: the gate can never break the run).
//                         The manual entry ignores this variable.
//
// Failure policy: brain disabled (CROW_BRAIN=0) or an empty database makes
// consolidate a no-op with ran=false. Mutations live in one short
// BEGIN IMMEDIATE transaction after the bounded read/compute phase; the
// automatic entry can additionally skip that transaction entirely when the
// compute phase overran its deadline (ran stays false, nothing is written).
// Nothing in this unit opens, reads, or writes system_prompt.md.

#include "db/crow_db.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace crow {
namespace brain {

// ---------------------------------------------------------------------------
// Frozen hyperparameters (plan "Frozen hyperparameters" + "CLS triggers"
// addenda; architect-report-step5preview §5.10)
// ---------------------------------------------------------------------------

// Greedy leader cosine and cluster gates.
inline constexpr double kSleepClusterCosine = 0.82;
inline constexpr int kSleepClusterMinMembers = 3;
inline constexpr int kSleepMinSessionBuckets = 2;

// Replay window and hard work bounds.
inline constexpr double kSleepWindowDays = 14.0;
inline constexpr int kSleepMaxEpisodes = 200;
inline constexpr int kSleepMaxClusters = 200;
inline constexpr std::int64_t kSleepMaxRowVisits = 5000;

// Spectral homeostasis (legacy Rank-1 fix).
inline constexpr double kSleepSpectralCap = 0.35;
inline constexpr int kSleepPowerIterations = 10;

// Eligibility floor dropped during sleep (step5preview §5.10 step 3).
inline constexpr double kSleepEligibilityFloor = 1e-3;

// Automatic due gate (plan "CLS triggers"; brain_meta keys are shared with
// the ingest writer; the due stamp/reset lives in the consolidation body).
inline constexpr long long kConsolidationMinEpisodes = 32;
inline constexpr double kConsolidationMinIntervalSeconds = 86400.0;

// Pre-write compute budget for the automatic session-start entry (plan:
// "bounded to ... a 5 ms computation budget before any short write
// transaction"). Only the read/cluster/plan phase is measured; the single
// write transaction this guards is bounded by the same constants and is
// never interrupted. The manual evolve entry does not apply this budget.
// Tests override it with CROW_SLEEP_COMPUTE_DEADLINE_MS (see entry-point
// notes above); malformed or negative values fall back to this constant.
inline constexpr double kSleepComputeDeadlineMs = 5.0;

// Prefix of every auto-promoted rule. [sleep] rows are outputs of this unit
// and are excluded from the next clustering pass so a promotion can never
// re-ingest itself.
inline constexpr std::string_view kSleepKeyPrefix = "[sleep] ";

// ---------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------

// Additive report of one consolidation pass. Serialized under the single
// response key "sleep" so the legacy evolve payload keeps its shape.
struct SleepStats {
    // True when the body ran (brain enabled and the call was not a due-miss).
    bool ran = false;
    // Active rows loaded from the 14-day window (capped at kSleepMaxEpisodes).
    std::int64_t episodes = 0;
    // Clusters actually formed (capped at kSleepMaxClusters).
    std::int64_t clusters = 0;
    // Clusters that met members + session-bucket gates.
    std::int64_t promotable = 0;
    // Promotions ensured this run: inserted, or already present under the
    // same (register, key). Counting "ensured" keeps consecutive dumps equal.
    std::int64_t promoted = 0;
    // Synapse rows deleted (weight/age gate). A second run reports 0.
    std::int64_t pruned_synapses = 0;
    // Synapse rows deleted because src_uid or dst_uid is gone from memories
    // (sleep is the orphan sweeper; deletion paths elsewhere do not
    // cascade). Edges with two living endpoints are never counted here.
    // A second run reports 0.
    std::int64_t pruned_orphans = 0;
    // True only for the automatic entry when the compute phase overran the
    // deadline: the write transaction was skipped, ran stays false, and the
    // due counters are left untouched so a later session-start retries.
    // The manual entry never sets this.
    bool deadline_skipped = false;
    // Eligibility traces in (0, kSleepEligibilityFloor) zeroed this run.
    std::int64_t eligibility_dropped = 0;
    // Registers whose mu_k/mu_v were recomputed and written.
    std::int64_t recentered = 0;
    // Registers whose centered key matrix exceeded kSleepSpectralCap before
    // damping (measured pre-damp so a still-over-cap register stays stable
    // across consecutive runs).
    std::int64_t spectral_damped = 0;
    // Pairwise cosine comparisons performed (bounded by kSleepMaxRowVisits).
    std::int64_t rows_visited = 0;

    [[nodiscard]] db::json to_json() const;
};

// ---------------------------------------------------------------------------
// Shared body and entry points
// ---------------------------------------------------------------------------

// Due predicate over brain_meta: episodes_since_sleep >= 32 AND
// now - last_sleep_at >= 86400 s. A missing stamp reads as epoch 0.
[[nodiscard]] bool consolidation_due(const db::Database& db, double now);

// The one consolidation body. Reads first (bounded), then a single short
// write transaction covering promotion, prune (weight/age + orphans),
// recenter, spectral damping and the due-counter reset (episodes_since_sleep
// = 0, last_sleep_at = now). Idempotent: a second call on an unchanged
// window performs no inserts and deletes nothing that is already gone.
// `consolidate` is the manual entry: full behavior, no compute deadline.
// The automatic entry (consolidate_if_due) applies the pre-write deadline
// documented at the top of this file.
[[nodiscard]] SleepStats consolidate(db::Database& db, double now);

// Manual entry (`crow admin --action evolve`). Always runs consolidate and
// returns the existing evolve response shape with additive sleep stats:
//   {candidates, threshold_hits, threshold_avg_sim, sleep:{...}}
// Candidate selection is byte-compatible with the pre-sleep admin_evolve.
// No compute deadline is consulted: an explicit admin call always completes.
[[nodiscard]] db::json run_evolve(db::Database& db, double now);

// Automatic entry (session-start). Runs the same consolidation body only when
// consolidation_due; otherwise returns {ran:false,...} and writes nothing.
// When due, the bounded read/cluster/plan phase is measured against
// kSleepComputeDeadlineMs (CROW_SLEEP_COMPUTE_DEADLINE_MS override) and an
// over-budget phase skips the write transaction: {ran:false,
// deadline_skipped:true,...}, no stamp, no counter reset, retry later.
[[nodiscard]] SleepStats consolidate_if_due(db::Database& db, double now);

// ---------------------------------------------------------------------------
// Pure helpers (exported for the scratch verifier and future unit tests)
// ---------------------------------------------------------------------------

// Cosine of two equal-length finite vectors; 0.0 when either side has no
// direction (zero norm or length mismatch).
[[nodiscard]] double sleep_cosine(const std::vector<float>& a,
                                  const std::vector<float>& b) noexcept;

// s0^2 / ||S||_F^2 over a centered row matrix, using exactly
// kSleepPowerIterations power iterations from a deterministic seed (the first
// non-zero row). Returns 0.0 for an empty/degenerate matrix.
[[nodiscard]] double spectral_energy_ratio(
    const std::vector<std::vector<float>>& centered);

// True when a cluster qualifies for promotion.
[[nodiscard]] bool promotion_eligible(std::size_t members,
                                      std::size_t session_buckets) noexcept;

}  // namespace brain
}  // namespace crow
