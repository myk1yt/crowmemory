#pragma once

// crow_brain.hpp - the associative core of Crow Brain v2 (contract S2/S3,
// unit P1-16).
//
// This unit is the neural half of recall. It owns four things and nothing
// else:
//
//  1. Vector serialization inside crow.db. A 256-float embedding is stored as
//     a self-describing little-endian blob ("CVEC" magic, version, dim, fmt,
//     scale, CRC-32 of the payload) in the additive `key_vec` / `val_vec`
//     columns. Nothing neural ever lives in a second file: the plan forbids a
//     crow.bin-style sidecar, and the SQLite backup API round-trips the
//     vectors with the rest of the database.
//  2. Online mean centering. Static embeddings sit on an anisotropic cone;
//     the legacy engine collapsed 7 of 8 registers onto one rank-1 direction
//     after repeated ingests. Per register the brain keeps an EMA mean
//     (mu_k, mu_v) in `register_state` and scores centered, renormalized
//     vectors: k~ = L2(k - mu_k). Stored blobs stay the uncentered originals
//     so they remain interpretable and comparable to legacy rows.
//  3. The Sparse Modern Hopfield readout. Attention over the candidate key
//     vectors uses alpha-entmax (alpha = 1.5), which cuts irrelevant memories
//     to exactly 0.0 instead of the metastable mixing a softmax produces.
//     The inverse temperature beta adapts to the spread of the similarities
//     (clamped to [1, 64]) and the retrieval runs at most three iterations,
//     stopping as soon as the energy stops decreasing.
//  4. Additive score fusion. A row's neural contribution is
//     `min(w_anchor * anchor + w_spread * spread, bonus_cap)` and the final
//     ranking key becomes `(text_similarity + activation) * f * pf`. The
//     public text similarity, the confidence formula and the 8-field payload
//     are untouched, and CROW_BRAIN=0 (or a database with no vectors at all)
//     reproduces the legacy text-only ranking exactly.
//
// Phase 2 (SYNAPSE, unit P2-02) adds the 2-hop LIF spreading activation as the
// second term of the fusion. `neural_activation` returns both the fused
// activation and the raw spread, because a row below the text cutoff is
// admitted by either gate (activation >= 0.55 or spread >= 0.45) while the
// ranking key uses only the fused value. The weights, the gates and the cap
// stay frozen here.
//
// Sign discipline (the legacy bug that must never come back): vectors always
// live in the semantic-positive space. Polarity only ever changes stance
// (`use` / `avoid`) and the importance weight, never a vector sign.
//
// Failure policy: encoding degrades (model -> hash projection) and never
// throws on the recall path; a malformed blob is treated as "no vector" so a
// corrupted row cannot break recall. The ingest-side helper `observe_ingest`
// raises DbError only on a dimension mismatch, which is a caller bug.

#include "brain/crow_encoder.hpp"
#include "brain/crow_simd.hpp"
#include "brain/crow_synapse.hpp"
#include "db/crow_db.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace crow {
namespace brain {

// ---------------------------------------------------------------------------
// Frozen hyperparameters (plan "Frozen hyperparameters" addendum)
// ---------------------------------------------------------------------------

// alpha-entmax exponent. 1.5 keeps a sparse support with exact zeros; 2.0
// (sparsemax) is the other published choice.
inline constexpr double kEntmaxAlpha = 1.5;

// Bisection budget and threshold precision for the entmax solver.
inline constexpr int kEntmaxMaxIterations = 64;
inline constexpr double kEntmaxTolerance = 1e-7;

// Retrieval iterations and the energy-decrease guard.
inline constexpr int kHopfieldMaxIterations = 3;
inline constexpr double kHopfieldEnergyEpsilon = 1e-6;

// Adaptive inverse temperature: beta = clamp(kBetaBase / (var(sim) + eps),
// kBetaMin, kBetaMax) recomputed from the current similarity spread.
inline constexpr double kBetaBase = 1.0;
inline constexpr double kBetaVarianceEpsilon = 1e-6;
inline constexpr double kBetaMin = 1.0;
inline constexpr double kBetaMax = 64.0;

// Centering EMA weight (0.02) and the norm floor below which a centered
// vector carries no direction and is treated as "no pattern".
inline constexpr double kCenterEma = 0.02;
inline constexpr double kCenterNormFloor = 1e-12;

// Blob format constants. The payload is `dim` little-endian float32 values.
inline constexpr char kVectorBlobMagic[4] = {'C', 'V', 'E', 'C'};
inline constexpr std::uint32_t kVectorBlobVersion = 1;
inline constexpr std::uint32_t kVectorFormatF32 = 1;

// ---------------------------------------------------------------------------
// Vector blob serialization (crow.db storage)
// ---------------------------------------------------------------------------

// Layout (little-endian, packed):
//   0  char[4] "CVEC"
//   4  u32   version (1)
//   8  u32   dim
//   12 u32   fmt (1 = f32)
//   16 f32   scale (1.0 for f32)
//   20 u32   crc32(payload)
//   24 f32[dim] payload
//
// A bare `dim * 4` float32 blob (what a caller may hand Database::ingest
// straight from the encoder) is also accepted on read; the writer always
// emits the self-describing form.
[[nodiscard]] bool vector_blob_valid(const db::Blob& blob) noexcept;

// Serializes `values` (length must be kEmbeddingDim, all finite) into the
// CVEC form. Returns an empty blob when the input is not a usable vector.
[[nodiscard]] db::Blob serialize_vector(const std::vector<float>& values);

// Parses a CVEC blob (magic, version, dim, CRC-32, finite floats) or a bare
// kEmbeddingDim float32 blob. Returns an empty vector for anything else, so
// a corrupted or foreign column value reads as "no vector" instead of
// breaking recall.
[[nodiscard]] std::vector<float> deserialize_vector(const db::Blob& blob);

// Convenience for ingest callers: encode `text` with the process encoder and
// serialize it. Empty result means "no signal" (nothing to store).
[[nodiscard]] db::Blob encode_text_blob(std::string_view text);

// ---------------------------------------------------------------------------
// Online centering (register_state)
// ---------------------------------------------------------------------------

// Persisted centering state of one register. `samples` is the number of
// vector-producing observations the EMA has seen; 0 means "no state".
struct Centroid {
    std::vector<float> k;
    std::vector<float> v;
    std::int64_t samples = 0;
};

// Reads register_state for `reg`. A missing row or a malformed centroid blob
// yields an empty Centroid (the caller then centers in memory, see
// neural_activation).
[[nodiscard]] Centroid load_centroid(const db::Database& db,
                                     std::string_view reg);

// Folds one vector-producing observation into the register's EMA and upserts
// register_state. mu <- (1 - 0.02) * mu + 0.02 * x, with mu = x on the first
// observation. An empty `key` / `value` leaves that centroid untouched. The
// write is a single autocommit statement, so it is safe both standalone and
// inside a caller's ingest transaction.
void observe_ingest(db::Database& db, std::string_view reg,
                    const std::vector<float>& key,
                    const std::vector<float>& value);

// mu of a set of same-register vectors (the in-memory fallback used when no
// persisted state exists yet). Empty input gives an empty vector.
[[nodiscard]] std::vector<float> mean_vector(
    const std::vector<std::vector<float>>& values);

// ---------------------------------------------------------------------------
// alpha-entmax
// ---------------------------------------------------------------------------

// p_i = [z_i - tau]_+^(1/(alpha-1)) with tau solved so that
// sum_i [z_i - tau]_+^(alpha-1) = 1, by bisection (<= 64 iterations,
// tolerance 1e-7), then renormalized to sum 1. Entries at or below tau come
// out as exactly 0.0f: that is the sparsity property the Hopfield readout
// relies on. `alpha` must be > 1; an empty or single-element input returns
// {} or {1.0}.
[[nodiscard]] std::vector<float> alpha_entmax(const std::vector<float>& z,
                                              double alpha = kEntmaxAlpha);

// ---------------------------------------------------------------------------
// Sparse Modern Hopfield
// ---------------------------------------------------------------------------

// Per-row readout of one Hopfield retrieval. `anchor` is aligned with
// `patterns`; rows whose centered pattern carries no direction (or a register
// whose only row degenerates against its own mean) get 0.0.
struct HopfieldResult {
    std::vector<float> anchor;
    // Attention evaluations actually performed (1..kHopfieldMaxIterations).
    std::size_t iterations = 0;
    // Support size of the final entmax (rows with weight > 0).
    std::size_t support = 0;
};

// Retrieval over `patterns` (each kEmbeddingDim long, uncentered L2-normalized
// originals) against `query`, with every vector centered by `centroid_k`
// (empty = already centered) and renormalized before the dynamics:
//
//   s_i   = <x~_i, xi>                       (xi starts at the query)
//   beta  = clamp(1 / (var(s) + 1e-6), 1, 64)
//   p     = alpha_entmax(beta * s, 1.5)
//   xi    = X^T p                            (sparse convex combination)
//
// repeated at most three times, stopping when the energy
// E(xi) = -Psi_alpha(beta * X^T xi) + 0.5 * ||xi||^2 stops decreasing.
// anchor_i = p_i / max(p).
[[nodiscard]] HopfieldResult hopfield_anchors(
    const std::vector<std::vector<float>>& patterns,
    const std::vector<float>& query,
    const std::vector<float>& centroid_k);

// ---------------------------------------------------------------------------
// Additive fusion
// ---------------------------------------------------------------------------

// neural = min(w_anchor * anchor + w_spread * spread, bonus_cap). The
// `spread` term is supplied by the SYNAPSE unit (P2-02); until it lands every
// caller passes 0.0 and the bonus is anchor-only.
[[nodiscard]] double fused_activation(double anchor,
                                      double spread) noexcept;

// Neural-only admission: the fused activation clears the gate, or the spread
// does on its own. Text-admitted rows never consult this.
[[nodiscard]] bool neural_row_admitted(double activation,
                                       double spread) noexcept;

// T8b semantic admission: additionally admits a row whose ABSOLUTE key/value
// cosine clears the calibrated floor (kSemanticFloor). Kept as a separate
// overload so the two-argument contract the cofire tests pin - a `key_vec` equal
// to the query vector (cosine 1.0) with no spread must NOT be admitted - stays
// byte-identical for every caller that does not pass semantic evidence.
[[nodiscard]] bool neural_row_admitted(double activation, double spread,
                                       double semantic) noexcept;

// ---------------------------------------------------------------------------
// Recall entry point
// ---------------------------------------------------------------------------

// CROW_BRAIN: "0" (also "false"/"no"/"off", any case) selects the exact
// text-only oracle path; anything else, including unset, enables the brain.
[[nodiscard]] bool brain_enabled() noexcept;

// ---------------------------------------------------------------------------
// Vector-space identity (T6)
// ---------------------------------------------------------------------------
//
// Every stored key_vec/val_vec column of one home belongs to exactly one
// encoder space, recorded in brain_meta 'encoder_identity' ("potion-base-8M",
// "blink-multilingual-64M", "hash", or the migration unit's "unknown-model"
// for a pre-T6 model space whose artifact is missing). The identity is
// stamped by the first vector write of a fresh home and is only ever changed
// by the migration unit (crow_migrate.cpp), never overwritten here.
//
// home_vector_identity reads the recorded identity, or nullopt when the home
// predates the ledger (a fresh home, or a pre-T6 model space the migration
// unit has not reconciled yet).
[[nodiscard]] std::optional<std::string> home_vector_identity(
    const db::Database& db) noexcept;

// Writer guard (T7 seam, defined here so every writer shares one decision):
// true only when the process encoder provably produces vectors in the home's
// space - the recorded identity matches the encoder identity, or no identity
// is recorded and the home carries no vector rows yet (fresh home about to be
// stamped). A model-space home seen under a missing/corrupt model (hash
// projection), a hash home under a model encoder, and any cross-model pair
// all return false, so two vector spaces can never mix in one bank. Fails
// closed (false) on any database error.
[[nodiscard]] bool vector_space_writable(const db::Database& db) noexcept;

// Reader guard: neural recall contributions are zeroed when the recorded
// identity and the process encoder disagree (pending migration, missing
// model, artifact swap), so a mismatched space can never distort ranking.
// Lexical recall is unaffected. Identity-less banks are readable only with
// the legacy potion encoder; other encoders stay dark until migration stamps
// a matching identity.
[[nodiscard]] bool neural_reads_active(const db::Database& db) noexcept;

// The process-wide encoder, opened once from the environment (model2vec ->
// hash ladder). Shared by recall and by ingest callers so a resident MCP
// server maps the model exactly once.
[[nodiscard]] const Encoder& shared_encoder();

// Per-row neural state for one recall.
struct NeuralActivation {
    // Fused activation, aligned with the candidate vector: the additive term
    // of the ranking key, in [0, kNeuralBonusCap].
    std::vector<double> activation;
    // Raw SYNAPSE spread, aligned with the candidate vector, in [0, 1]. The
    // ranking key never uses it directly; the neural-only admission gate does.
    std::vector<double> spread;
    // Absolute semantic evidence (T8b), aligned with the candidate vector, in
    // [0, 1]: max(cos(query, val_vec), cos(query, key_vec)) for a row that
    // carries a value vector, 0 otherwise. Not a rank: it is a calibrated
    // similarity, so it can gate admission on its own (kSemanticFloor) where the
    // per-register normalised Hopfield anchor cannot.
    std::vector<double> semantic;
};

// One candidate row as the brain sees it. `key_vec` is empty when the row
// carries no usable vector.
struct NeuralCandidate {
    std::string entry_uid;
    std::string reg;
    std::vector<float> key_vec;
    // Decoded `val_vec` blob (empty when the row has none). Semantic admission
    // is two-sided: only a row whose VALUE vector exists is eligible, so a
    // synthetic or legacy fixture that sets only `key_vec` (the cofire
    // contracts) can never be admitted by embedding similarity.
    std::vector<float> val_vec;
    // Text similarity of this row for the query (0 when the text channel did
    // not admit it). This is the membrane potential the SYNAPSE diffusion
    // starts from, so the diffusion seeds are exactly the text matches.
    double text_similarity = 0.0;
};

// Per-row neural state for one recall, aligned with `candidates`. Runs the
// Hopfield retrieval per register, centering by the persisted register_state
// centroid when present and by the in-memory mean of the register's candidate
// rows otherwise (never written), then the SYNAPSE two-hop LIF diffusion over
// the persisted synapse graph. Returns all zeros - and does no encoding - when
// the brain is disabled, no row carries a vector, or the query has no encoder
// signal.
[[nodiscard]] NeuralActivation neural_activation(
    const db::Database& db, std::string_view query,
    const std::vector<NeuralCandidate>& candidates);

// Diagnostics of the decoded value-vector read cache. The cache itself lives in
// crow_recall.cpp next to the FTS5 bm25 snapshot cache (same R4-C3 authority:
// DB path + ReadState); it is declared here, not in crow_db.hpp, so the recall
// unit and its white-box tests share one accessor without widening the db
// header's write surface. Tests use these counters to prove hit/miss and
// invalidation behaviour; they carry no product semantics.
struct ValueDecodeStats {
    std::atomic<std::uint64_t> hits{0};
    std::atomic<std::uint64_t> misses{0};
};

[[nodiscard]] ValueDecodeStats& value_decode_stats();

}  // namespace brain
}  // namespace crow
