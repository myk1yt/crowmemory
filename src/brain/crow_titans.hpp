#pragma once

// crow_titans.hpp - Titans surprise gate, the Phase-3 micro-MLP of Crow Brain
// v2 (plan unit P3-U1, src/brain/crow_titans.{hpp,cpp}).
//
// What it is: one 256 -> 256 -> 256 tanh MLP per register that predicts the
// register's value vector from its key vector and turns the prediction error
// into a surprise score. It exists for one job only - separating "this
// happened again" from "this never happened before" - and it never decodes
// text: the lossless episode store (memories) remains the only source of
// recallable content (proposal MAC pattern).
//
// Frozen hyperparameters (implementation-plan.md, "Frozen hyperparameters"
// addendum L93 and the round-2 addendum L139):
//
//   topology    256 -> 256 -> 256, hidden tanh, linear output
//   loss        Huber of the residual L2 norm, delta = 1.0
//   lr          0.01           (theta in S_t = eta*S_{t-1} - theta*grad)
//   momentum    0.9            (eta)
//   grad clip   1.0            (global L2 norm of all four gradient tensors)
//   forgetting  alpha_t = clamp(0.0002 + 0.1*surprise, 0.0002, 0.2)
//   seed        0xC0FFEE       (splitmix64 stream, documented below)
//   checkpoint  every 16 events per register, plus explicit flush at exit
//
// Update rule (architect-report-step5preview.md 5.9, merged with
// architect-report-mimov26pro.md 5.5):
//
//   h     = tanh(W1*x + b1);  out = W2*h + b2
//   r     = out - v;  nr = ||r||_2
//   loss  = 0.5*nr^2 if nr <= delta, else delta*(nr - 0.5*delta)
//   g     = d(loss)/d(theta), global-norm clipped to 1.0
//   S_t   = 0.9 * S_{t-1} - 0.01 * g          (momentum / eligibility trace)
//   M_t   = (1 - alpha_t) * M_{t-1} + S_t     (active forgetting)
//   surprise = clip(||g_raw||_2, 0, 10)       (mimov26pro 5.5 write gate)
//
// Write gate (proposal mermaid "low surprise -> skip weight update"; plan L94
// noise band): surprise < 0.15 skips the weight/momentum update entirely -
// a repeated identical event leaves the weights bit-identical - while the
// event still counts for the checkpoint cadence and still returns its
// surprise. 0.15 / 3.0 are the same edges crow_ingest.cpp already applies to
// importance (kSurpriseLow / kSurpriseHigh), so one threshold governs both
// the MLP and the salience band. surprise >= 3.0 reports an eligibility
// delta of +0.2 for the SYNAPSE wiring (mimov26pro 5.5).
//
// Centering: observe() feeds the MLP k_tilde = key - mu_k and
// v_tilde = value - mu_v (the k~/v~ of both chosen architect reports), using
// the persisted register centroid, and falls back to the raw vector when that
// centroid does not exist yet. Unlike crow_brain's center_and_normalize the
// difference is NOT renormalized: renormalizing a ~1e-8 float residue would
// amplify rounding noise into a unit input and destroy exactly the repetition
// signal this gate exists to catch, so an exact repeat collapses to a
// near-zero input (no new information relative to the register mean).
// Call observe() BEFORE brain::observe_ingest for the same event so the
// centroid is the pre-event mean.
//
// Persistence: state lives only in register_state.surprise_mlp of crow.db
// (CMLP blob, layout below). No sidecar file, no crow.bin, no Python.
//
//   0  char[4] "CMLP"
//   4  u32 version = 1
//   8  u32 in_dim = 256
//  12  u32 hid_dim = 256
//  16  u32 out_dim = 256
//  20  f32 W1[256*256]   row-major [hid][in]
//      f32 b1[256]
//      f32 W2[256*256]   row-major [out][hid]
//      f32 b2[256]
//      f32 S_W1[256*256], f32 S_b1[256], f32 S_W2[256*256], f32 S_b2[256]
//      u64 step          lifetime event counter
//      f32 last_surprise most recent surprise (the slot step5preview sketched
//                       as surprise_ema; kept as last-surprise because the
//                       frozen surprise definition is a gradient norm and
//                       needs no EMA)
//   total = 1,052,704 bytes (~1.00 MiB) per register
//
// The layout follows architect-report-step5preview.md 5.1 (CMLP). A malformed
// blob (wrong magic / version / dims / size, non-finite payload) reads as
// "no state" and reinitializes deterministically, exactly like a tampered
// centroid in crow_brain - a corrupted column must never break ingest.
//
// Crash / exit semantics (plan round-2 addendum L139): checkpoints fire every
// 16 events per register inside the session and flush() persists any remaining
// dirty register. flush() is EXPLICIT - the destructor never writes - so a
// normal exit path calls it once before returning. With a single writer,
// a crash can lose the events not yet checkpointed (1 on the dominant
// cold-hook path, at most 15 between successful cadence writes). Sessions
// do not merge concurrent same-register updates.
//
// CROW_BRAIN=0: observe() returns a neutral result (surprise = 1.0, the
// kDefaultSurprise band) without loading or writing anything. flush() makes
// no writes while disabled.
//
// Determinism: float32 throughout; forward and backward run on the crow_simd
// kernels whose scalar and AVX2 twins accumulate in identical lane order, so
// a CROW_FORCE_SCALAR build and an AVX2 build produce bit-identical blobs.
// titans_initial_state() is a documented splitmix64 stream from 0xC0FFEE -
// recomputable from this header alone, no hidden generator state.

#include "db/crow_db.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace crow {
namespace brain {

// ---------------------------------------------------------------------------
// Frozen constants (implementation-plan.md addendum L93; thresholds L94 /
// mimov26pro 5.5; checkpoint cadence L139)
// ---------------------------------------------------------------------------

inline constexpr std::size_t kTitansInDim = 256;
inline constexpr std::size_t kTitansHiddenDim = 256;
inline constexpr std::size_t kTitansOutDim = 256;

inline constexpr float kTitansHuberDelta = 1.0f;
inline constexpr float kTitansLr = 0.01f;
inline constexpr float kTitansMomentum = 0.9f;
inline constexpr float kTitansGradClip = 1.0f;
inline constexpr float kTitansForgetBase = 0.0002f;
inline constexpr float kTitansForgetMax = 0.2f;
// surprise drives forgetting as alpha = base + 0.1 * surprise (step5preview
// 5.9); the addendum pins the clamp range [0.0002, 0.2].
inline constexpr float kTitansForgetSurpriseScale = 0.1f;

inline constexpr std::uint64_t kTitansSeed = 0xC0FFEE;

inline constexpr int kTitansCheckpointEvery = 16;

inline constexpr double kTitansSurpriseMax = 10.0;
inline constexpr double kTitansNoiseThreshold = 0.15;
inline constexpr double kTitansSalienceThreshold = 3.0;
inline constexpr double kTitansEligibilityBonus = 0.2;

// Neutral surprise for "no signal" results (empty vectors, CROW_BRAIN=0):
// inside the [0.15, 3.0) band, so crow_ingest::apply_salience leaves the
// importance untouched - exactly what kDefaultSurprise already means.
inline constexpr double kTitansNeutralSurprise = 1.0;

// 2*(256*256 + 256 + 256*256 + 256) floats of payload, 20-byte header,
// u64 step, f32 last_surprise.
inline constexpr std::size_t kTitansParamCount =
    kTitansHiddenDim * kTitansInDim + kTitansHiddenDim +
    kTitansOutDim * kTitansHiddenDim + kTitansOutDim;  // 131,584
inline constexpr std::size_t kTitansBlobBytes =
    20 + 2 * kTitansParamCount * sizeof(float) + sizeof(std::uint64_t) +
    sizeof(float);  // 1,052,704

// ---------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------

// Full in-memory MLP state of one register (weights + momentum buffers).
struct TitansMlp {
    std::vector<float> w1;    // [hid][in]
    std::vector<float> b1;    // [hid]
    std::vector<float> w2;    // [out][hid]
    std::vector<float> b2;    // [out]
    std::vector<float> s_w1;  // momentum mirrors, same shapes
    std::vector<float> s_b1;
    std::vector<float> s_w2;
    std::vector<float> s_b2;
    std::uint64_t step = 0;       // lifetime events applied to this MLP
    float last_surprise = 0.0f;   // surprise of the most recent event
};

// One event's verdict. The wiring unit passes `surprise` straight into
// IngestOptions.surprise (crow_ingest applies the 0.15 / 3.0 importance band)
// and adds `eligibility_delta` to the ingested row's incoming synapses.
struct TitansGateResult {
    double loss = 0.0;                  // Huber(delta=1) of ||out - v||
    double surprise = kTitansNeutralSurprise;  // clip(||grad||, 0, 10)
    bool updated = false;               // weight update applied this event
    bool noise = false;                 // surprise < 0.15 (repetition)
    bool salient = false;               // surprise >= 3.0 (novel)
    double eligibility_delta = 0.0;     // kTitansEligibilityBonus when salient
};

// ---------------------------------------------------------------------------
// Pure math (no database): deterministic, unit-testable in isolation
// ---------------------------------------------------------------------------

// Fresh state from kTitansSeed: Glorot-uniform W1/W2 in
// +/-sqrt(6/(256+256)), zero biases and momentum, step 0. The stream is
// splitmix64 seeded with kTitansSeed; W1 is filled first (row-major), then
// W2, using the top 24 bits of each output as u in [0,1) mapped to
// (2u-1)*limit. Two calls return byte-identical states on any platform.
[[nodiscard]] TitansMlp titans_initial_state();

// One forward + analytic backward + update on the ALREADY-CENTERED vectors
// (observe() does the centering; tests may call this directly with any
// 256-finite-float vectors). Applies the write gate: surprise < 0.15 leaves
// every weight and momentum byte unchanged (`updated == false`) but still
// advances `step` and `last_surprise`. Raises db::DbError on a wrong-sized
// or non-finite vector (caller bug, same contract as brain::observe_ingest),
// or if the math cannot produce a finite float32 step.
[[nodiscard]] TitansGateResult titans_step(TitansMlp& state,
                                           const std::vector<float>& key,
                                           const std::vector<float>& value);

// CMLP blob (layout in the file header). serialize() raises on wrong tensor
// sizes or non-finite state; deserialize() returns false and leaves `out`
// untouched for anything that is not an exact, finite CMLP v1 payload.
[[nodiscard]] db::Blob titans_serialize(const TitansMlp& state);
[[nodiscard]] bool titans_deserialize(const db::Blob& blob, TitansMlp& out);

// ---------------------------------------------------------------------------
// Session: per-register load / checkpoint / explicit flush
// ---------------------------------------------------------------------------

// One session per Database. observe() lazily loads (or deterministically
// initializes) the register's MLP, centers both vectors by the persisted
// register centroid, runs titans_step, and auto-checkpoints to
// register_state.surprise_mlp on every 16th event of that register. flush()
// persists every dirty register and returns how many writes it performed.
// The destructor never writes: normal-exit wiring calls flush() explicitly.
//
// The upsert touches only surprise_mlp and updated_at, so it can run before
// or after brain::observe_ingest without either clobbering the other's
// columns (centroid_k / centroid_v / sample_count vs surprise_mlp).
class TitansSession {
public:
    explicit TitansSession(db::Database& db);
    ~TitansSession() = default;
    TitansSession(const TitansSession&) = delete;
    TitansSession& operator=(const TitansSession&) = delete;

    [[nodiscard]] TitansGateResult observe(std::string_view reg,
                                           const std::vector<float>& key,
                                           const std::vector<float>& value);

    // Explicit normal-exit checkpoint. Returns the number of registers
    // written (0 when everything is already persisted).
    std::size_t flush();

    // Diagnostics for tests: whether `reg` holds unpersisted state and how
    // many events it has seen since its last write.
    [[nodiscard]] bool dirty(std::string_view reg) const;
    [[nodiscard]] int events_since_flush(std::string_view reg) const;

private:
    struct Entry {
        TitansMlp mlp;
        bool is_dirty = false;
        int since_flush = 0;
    };

    [[nodiscard]] Entry& load(std::string_view reg);
    void persist(std::string_view reg, Entry& entry);

    db::Database& db_;
    std::map<std::string, Entry> cache_;
};

}  // namespace brain
}  // namespace crow
