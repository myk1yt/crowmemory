#include "brain/crow_titans.hpp"

// crow_titans.cpp - Titans surprise gate implementation (unit P3-U1).
//
// Structure follows the header: pure math first (deterministic init, one
// forward/backward/update step, CMLP serialization), then the database
// session (lazy load, centroid centering, 16-event checkpoint, explicit
// flush). Every numeric decision is frozen in the header; nothing here
// reads a tunable from the environment except brain_enabled() (CROW_BRAIN),
// which only short-circuits to the neutral result.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);

#include "brain/crow_brain.hpp"
#include "brain/crow_simd.hpp"
#include "platform/crow_platform.hpp"

namespace crow {
namespace brain {

namespace {

// ---------------------------------------------------------------------------
// Little-endian helpers (memcpy convention shared with crow_brain: every
// supported target is little-endian)
// ---------------------------------------------------------------------------

void put_u32(std::vector<std::uint8_t>& out, std::size_t offset,
             std::uint32_t value) {
    std::memcpy(out.data() + offset, &value, sizeof(value));
}

void put_u64(std::vector<std::uint8_t>& out, std::size_t offset,
             std::uint64_t value) {
    std::memcpy(out.data() + offset, &value, sizeof(value));
}

void put_f32(std::vector<std::uint8_t>& out, std::size_t offset, float value) {
    std::memcpy(out.data() + offset, &value, sizeof(value));
}

std::uint32_t get_u32(const std::uint8_t* data) {
    std::uint32_t value = 0;
    std::memcpy(&value, data, sizeof(value));
    return value;
}

float get_f32(const std::uint8_t* data) {
    float value = 0.0f;
    std::memcpy(&value, data, sizeof(value));
    return value;
}

// ---------------------------------------------------------------------------
// Validation helpers
// ---------------------------------------------------------------------------

void require_vector(const std::vector<float>& v, std::size_t expected,
                    const char* what) {
    if (v.size() != expected) {
        db::raise_value_error(std::string("titans: ") + what + " must be " +
                              std::to_string(expected) + " floats, got " +
                              std::to_string(v.size()));
    }
    for (const float x : v) {
        if (!std::isfinite(x)) {
            db::raise_value_error(std::string("titans: ") + what +
                                  " must be finite");
        }
    }
}

void require_state(const TitansMlp& s) {
    if (s.w1.size() != kTitansHiddenDim * kTitansInDim ||
        s.b1.size() != kTitansHiddenDim ||
        s.w2.size() != kTitansOutDim * kTitansHiddenDim ||
        s.b2.size() != kTitansOutDim ||
        s.s_w1.size() != s.w1.size() || s.s_b1.size() != s.b1.size() ||
        s.s_w2.size() != s.w2.size() || s.s_b2.size() != s.b2.size()) {
        db::raise_value_error("titans: malformed MLP state (tensor sizes)");
    }
}

// Copies `count` floats from a byte buffer into a temporary tensor. A
// non-finite value rejects the entire payload before it reaches the caller.
bool copy_f32_checked(const std::uint8_t* src, std::size_t count,
                      std::vector<float>& dst) {
    dst.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const float v = get_f32(src + i * sizeof(float));
        if (!std::isfinite(v)) {
            return false;
        }
        dst[i] = v;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Pure math
// ---------------------------------------------------------------------------

// Keep the SIMD reduction and its accumulation order on the normal path.
// Rescale only if the sum of squares overflowed; the norm itself may still fit.
template <typename... Tensors>
float checked_norm(float squared, const Tensors&... tensors) {
    if (std::isfinite(squared)) {
        return std::sqrt(squared);
    }
    float peak = 0.0f;
    const auto find_peak = [&peak](const auto& tensor) {
        for (const float x : tensor) {
            if (!std::isfinite(x)) {
                db::raise_value_error("titans: step must produce finite values");
            }
            peak = std::max(peak, std::fabs(x));
        }
    };
    (find_peak(tensors), ...);
    float scaled_sq = 0.0f;
    const auto sum_scaled = [&](const auto& tensor) {
        for (const float x : tensor) {
            const float y = x / peak;
            scaled_sq += y * y;
        }
    };
    (sum_scaled(tensors), ...);
    const float norm = peak * std::sqrt(scaled_sq);
    if (!std::isfinite(norm)) {
        db::raise_value_error("titans: step must produce a finite float32 norm");
    }
    return norm;
}

// Stage next traces in the existing gradient buffers; no tensor is changed
// until every proposed trace and weight is known to be finite.
void stage_update(const std::vector<float>& m, const std::vector<float>& s,
                  std::vector<float>& g, float scale, float keep) {
    for (std::size_t i = 0; i < m.size(); ++i) {
        const float next = kTitansMomentum * s[i] - kTitansLr * scale * g[i];
        if (!std::isfinite(next) || !std::isfinite(keep * m[i] + next)) {
            db::raise_value_error("titans: update must produce finite weights and momentum");
        }
        g[i] = next;
    }
}

void apply_update(std::vector<float>& m, std::vector<float>& s,
                  const std::vector<float>& next, float keep) {
    for (std::size_t i = 0; i < m.size(); ++i) {
        s[i] = next[i];
        m[i] = keep * m[i] + s[i];
    }
}

void center_by(std::vector<float>& v, const db::SqlValue* column, const char* what) {
    // Production CCTR layout written by brain::serialize_centroid:
    // "CCTR" | u32 version | u32 dim | u32 samples | f32[dim] mu. The samples
    // word is opaque to Titans (centering needs only the mean), but the size
    // check must span the full 16-byte header: with a 12-byte expectation every
    // production blob silently falls through to raw, uncentered vectors.
    constexpr std::size_t header = 16;
    const auto* blob = column ? std::get_if<db::Blob>(column) : nullptr;
    if (!blob || blob->size() != header + v.size() * sizeof(float) ||
        std::memcmp(blob->data(), "CCTR", 4) != 0 ||
        get_u32(blob->data() + 4) != kVectorBlobVersion ||
        get_u32(blob->data() + 8) != v.size()) {
        return;
    }
    // Validate the whole half before using any of it. The shared centroid
    // loader is key-first, whereas Titans can use either half independently.
    std::array<float, kTitansInDim> mean{};
    for (std::size_t i = 0; i < v.size(); ++i) {
        mean[i] = get_f32(blob->data() + header + i * sizeof(float));
        if (!std::isfinite(mean[i])) {
            return;
        }
    }
    for (std::size_t i = 0; i < v.size(); ++i) {
        v[i] -= mean[i];
    }
    require_vector(v, v.size(), what);
}

}  // namespace

TitansMlp titans_initial_state() {
    TitansMlp state;
    state.w1.assign(kTitansHiddenDim * kTitansInDim, 0.0f);
    state.b1.assign(kTitansHiddenDim, 0.0f);
    state.w2.assign(kTitansOutDim * kTitansHiddenDim, 0.0f);
    state.b2.assign(kTitansOutDim, 0.0f);
    state.s_w1.assign(state.w1.size(), 0.0f);
    state.s_b1.assign(state.b1.size(), 0.0f);
    state.s_w2.assign(state.w2.size(), 0.0f);
    state.s_b2.assign(state.b2.size(), 0.0f);
    state.step = 0;
    state.last_surprise = 0.0f;

    // Deterministic Glorot-uniform init from the frozen seed: splitmix64
    // (state = 0xC0FFEE), W1 filled row-major first, then W2. Each weight
    // takes the top 24 bits of one stream output as u in [0,1) and maps it
    // to (2u-1)*sqrt(6/(256+256)). Integer ops and the 24-bit float conversion
    // are exact, so every platform reproduces these bytes.
    std::uint64_t rng = kTitansSeed;
    const float limit = std::sqrt(6.0f / (256.0f + 256.0f));
    const float inv_24bit = 1.0f / 16777216.0f;  // 2^-24
    auto next_weight = [&rng, limit, inv_24bit]() -> float {
        rng += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = rng;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        z ^= z >> 31;
        const float u = static_cast<float>(z >> 40) * inv_24bit;
        return (2.0f * u - 1.0f) * limit;
    };
    for (float& w : state.w1) {
        w = next_weight();
    }
    for (float& w : state.w2) {
        w = next_weight();
    }
    return state;
}

TitansGateResult titans_step(TitansMlp& state, const std::vector<float>& key,
                             const std::vector<float>& value) {
    require_state(state);
    require_vector(key, kTitansInDim, "key");
    require_vector(value, kTitansOutDim, "value");

    // Forward: h = tanh(W1*x + b1); out = W2*h + b2. Row dots go through the
    // shared SIMD kernel, whose scalar and AVX2 twins are bit-identical.
    std::array<float, kTitansHiddenDim> h{};
    std::array<float, kTitansOutDim> out{};
    std::array<float, kTitansOutDim> residual{};
    std::array<float, kTitansOutDim> dout{};
    for (std::size_t i = 0; i < kTitansHiddenDim; ++i) {
        const float pre =
            simd::dot(state.w1.data() + i * kTitansInDim, key.data(),
                      kTitansInDim) +
            state.b1[i];
        h[i] = std::tanh(pre);
    }
    for (std::size_t o = 0; o < kTitansOutDim; ++o) {
        out[o] = simd::dot(state.w2.data() + o * kTitansHiddenDim, h.data(),
                           kTitansHiddenDim) +
                 state.b2[o];
        residual[o] = out[o] - value[o];
    }

    // Huber(delta) of the residual L2 norm. Gradient wrt out:
    //   nr <= delta -> dout = r ;  nr > delta -> dout = delta * r / nr
    const float nr = checked_norm(
        simd::squared_norm(residual.data(), residual.size()), residual);
    float loss = 0.0f;
    if (nr <= kTitansHuberDelta) {
        loss = 0.5f * nr * nr;
        dout = residual;
    } else {
        loss = kTitansHuberDelta * (nr - 0.5f * kTitansHuberDelta);
        const float inv = kTitansHuberDelta / nr;
        for (std::size_t o = 0; o < kTitansOutDim; ++o) {
            dout[o] = inv * residual[o];
        }
    }

    // Analytic backward. dh = W2^T * dout accumulated row-contiguously with
    // axpy (dh += dout[o] * W2[o][:]); outer products zero-fill + axpy.
    std::array<float, kTitansHiddenDim> dh{};
    std::array<float, kTitansHiddenDim> dpre{};
    std::vector<float> dw1(state.w1.size(), 0.0f);
    std::vector<float> db1(state.b1.size(), 0.0f);
    std::vector<float> dw2(state.w2.size(), 0.0f);
    std::vector<float> db2(state.b2.size(), 0.0f);
    for (std::size_t o = 0; o < kTitansOutDim; ++o) {
        simd::axpy(dout[o], state.w2.data() + o * kTitansHiddenDim, dh.data(),
                   kTitansHiddenDim);
        db2[o] = dout[o];
        float* row = dw2.data() + o * kTitansHiddenDim;
        std::fill(row, row + kTitansHiddenDim, 0.0f);
        simd::axpy(dout[o], h.data(), row, kTitansHiddenDim);
    }
    for (std::size_t i = 0; i < kTitansHiddenDim; ++i) {
        dpre[i] = dh[i] * (1.0f - h[i] * h[i]);
        db1[i] = dpre[i];
        float* row = dw1.data() + i * kTitansInDim;
        std::fill(row, row + kTitansInDim, 0.0f);
        simd::axpy(dpre[i], key.data(), row, kTitansInDim);
    }

    // Global gradient norm over the four tensors in a fixed order (dw1, db1,
    // dw2, db2) so the scalar and AVX2 builds sum identically.
    const float g2 = simd::squared_norm(dw1.data(), dw1.size()) +
                     simd::squared_norm(db1.data(), db1.size()) +
                     simd::squared_norm(dw2.data(), dw2.size()) +
                     simd::squared_norm(db2.data(), db2.size());
    const float gnorm = checked_norm(g2, dw1, db1, dw2, db2);
    const float surprise_f = std::min(gnorm, static_cast<float>(kTitansSurpriseMax));

    TitansGateResult result;
    result.loss = static_cast<double>(loss);
    result.surprise = static_cast<double>(surprise_f);
    result.noise = result.surprise < kTitansNoiseThreshold;
    result.salient = result.surprise >= kTitansSalienceThreshold;
    result.eligibility_delta = result.salient ? kTitansEligibilityBonus : 0.0;

    // Write gate (proposal: low surprise skips the weight update). The event
    // still counts for the checkpoint cadence and keeps its surprise, but
    // every weight and momentum byte stays untouched - a repeated identical
    // event freezes the MLP exactly.
    if (!result.noise) {
        const float scale =
            gnorm > kTitansGradClip ? (kTitansGradClip / gnorm) : 1.0f;
        const float alpha = std::clamp(
            kTitansForgetBase + kTitansForgetSurpriseScale * surprise_f,
            kTitansForgetBase, kTitansForgetMax);
        const float keep = 1.0f - alpha;
        stage_update(state.w1, state.s_w1, dw1, scale, keep);
        stage_update(state.b1, state.s_b1, db1, scale, keep);
        stage_update(state.w2, state.s_w2, dw2, scale, keep);
        stage_update(state.b2, state.s_b2, db2, scale, keep);
        apply_update(state.w1, state.s_w1, dw1, keep);
        apply_update(state.b1, state.s_b1, db1, keep);
        apply_update(state.w2, state.s_w2, dw2, keep);
        apply_update(state.b2, state.s_b2, db2, keep);
        result.updated = true;
    }
    state.step += 1;
    state.last_surprise = surprise_f;
    return result;
}

db::Blob titans_serialize(const TitansMlp& state) {
    require_state(state);
    if (!std::isfinite(state.last_surprise)) {
        db::raise_value_error("titans: CMLP last_surprise must be finite");
    }
    db::Blob blob(kTitansBlobBytes, 0);
    std::memcpy(blob.data(), "CMLP", 4);
    put_u32(blob, 4, 1);  // version
    put_u32(blob, 8, static_cast<std::uint32_t>(kTitansInDim));
    put_u32(blob, 12, static_cast<std::uint32_t>(kTitansHiddenDim));
    put_u32(blob, 16, static_cast<std::uint32_t>(kTitansOutDim));

    std::size_t off = 20;
    const auto put_tensor = [&blob, &off](const std::vector<float>& t) {
        for (const float v : t) {
            if (!std::isfinite(v)) {
                db::raise_value_error("titans: CMLP tensors must be finite");
            }
            put_f32(blob, off, v);
            off += sizeof(float);
        }
    };
    put_tensor(state.w1);
    put_tensor(state.b1);
    put_tensor(state.w2);
    put_tensor(state.b2);
    put_tensor(state.s_w1);
    put_tensor(state.s_b1);
    put_tensor(state.s_w2);
    put_tensor(state.s_b2);
    put_u64(blob, off, state.step);
    off += sizeof(std::uint64_t);
    put_f32(blob, off, state.last_surprise);
    return blob;
}

bool titans_deserialize(const db::Blob& blob, TitansMlp& out) {
    if (blob.size() != kTitansBlobBytes) {
        return false;
    }
    if (std::memcmp(blob.data(), "CMLP", 4) != 0) {
        return false;
    }
    if (get_u32(blob.data() + 4) != 1 ||
        get_u32(blob.data() + 8) != kTitansInDim ||
        get_u32(blob.data() + 12) != kTitansHiddenDim ||
        get_u32(blob.data() + 16) != kTitansOutDim) {
        return false;
    }

    TitansMlp tmp;
    std::size_t off = 20;
    const auto get_tensor = [&blob, &off](std::size_t count,
                                          std::vector<float>& dst) -> bool {
        if (!copy_f32_checked(blob.data() + off, count, dst)) {
            return false;
        }
        off += count * sizeof(float);
        return true;
    };
    if (!get_tensor(kTitansHiddenDim * kTitansInDim, tmp.w1) ||
        !get_tensor(kTitansHiddenDim, tmp.b1) ||
        !get_tensor(kTitansOutDim * kTitansHiddenDim, tmp.w2) ||
        !get_tensor(kTitansOutDim, tmp.b2) ||
        !get_tensor(tmp.w1.size(), tmp.s_w1) ||
        !get_tensor(tmp.b1.size(), tmp.s_b1) ||
        !get_tensor(tmp.w2.size(), tmp.s_w2) ||
        !get_tensor(tmp.b2.size(), tmp.s_b2)) {
        return false;
    }
    std::memcpy(&tmp.step, blob.data() + off, sizeof(std::uint64_t));
    off += sizeof(std::uint64_t);
    tmp.last_surprise = get_f32(blob.data() + off);
    if (!std::isfinite(tmp.last_surprise)) {
        return false;
    }
    out = std::move(tmp);
    return true;
}

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------

TitansSession::TitansSession(db::Database& db) : db_(db) {}

TitansSession::Entry& TitansSession::load(std::string_view reg) {
    const std::string key(reg);
    auto it = cache_.find(key);
    if (it != cache_.end()) {
        return it->second;
    }
    Entry entry;
    const std::optional<db::SqlRow> row = db_.query_one(
        "SELECT surprise_mlp FROM register_state WHERE register = ?",
        {db::SqlValue(key)});
    bool loaded = false;
    if (row.has_value()) {
        const auto* column = row->find("surprise_mlp");
        const auto* blob = column ? std::get_if<db::Blob>(column) : nullptr;
        loaded = blob && titans_deserialize(*blob, entry.mlp);
    }
    if (!loaded) {
        entry.mlp = titans_initial_state();
    }
    entry.is_dirty = false;
    entry.since_flush = 0;
    return cache_.emplace(key, std::move(entry)).first->second;
}

void TitansSession::persist(std::string_view reg, Entry& entry) {
    db::Blob blob = titans_serialize(entry.mlp);
    // Upsert touches ONLY surprise_mlp and updated_at: centroid_k /
    // centroid_v / sample_count belong to brain::observe_ingest and must
    // survive in both insert and conflict paths, so the two writers can run
    // in either order without clobbering each other.
    (void)db_.execute(
        "INSERT INTO register_state (register, dim, sample_count, centroid_k,"
        " centroid_v, surprise_mlp, updated_at) VALUES (?, ?, 0, NULL, NULL,"
        " ?, ?) ON CONFLICT(register) DO UPDATE SET"
        " surprise_mlp = excluded.surprise_mlp,"
        " updated_at = excluded.updated_at",
        {db::SqlValue(std::string(reg)),
         db::SqlValue(static_cast<std::int64_t>(kTitansInDim)),
         db::SqlValue(std::move(blob)),
         db::SqlValue(platform::now_seconds())});
    entry.is_dirty = false;
    entry.since_flush = 0;
}

TitansGateResult TitansSession::observe(std::string_view reg,
                                        const std::vector<float>& key,
                                        const std::vector<float>& value) {
    // CROW_BRAIN=0: exact legacy behavior - no load, no cache entry, no
    // write, neutral surprise inside the [0.15, 3.0) no-modulation band.
    if (!brain_enabled()) {
        return TitansGateResult{};
    }
    // No signal (a row without vectors, or a caller that has only one side):
    // neutral result, state untouched. A non-empty wrong-sized or non-finite
    // vector is a caller bug and raises, matching brain::observe_ingest -
    // validated before the emptiness fall-through so a malformed vector can
    // never hide behind a missing partner.
    if (!key.empty()) {
        require_vector(key, kTitansInDim, "key");
    }
    if (!value.empty()) {
        require_vector(value, kTitansOutDim, "value");
    }
    if (key.empty() || value.empty()) {
        return TitansGateResult{};
    }

    // Center both sides by the persisted register centroid (k~/v~ of both
    // chosen architect reports), falling back per-vector to the raw input
    // when that centroid half does not exist yet. No renormalization: the
    // difference magnitude IS the novelty signal (see header).
    const auto centroid = db_.query_one(
        "SELECT centroid_k, centroid_v FROM register_state WHERE register = ?",
        {db::SqlValue(std::string(reg))});
    std::vector<float> x = key;
    std::vector<float> v = value;
    if (centroid) {
        center_by(x, centroid->find("centroid_k"), "centered key");
        center_by(v, centroid->find("centroid_v"), "centered value");
    }

    Entry& entry = load(reg);
    TitansGateResult result = titans_step(entry.mlp, x, v);
    entry.is_dirty = true;
    entry.since_flush += 1;
    if (entry.since_flush >= kTitansCheckpointEvery) {
        persist(reg, entry);
    }
    return result;
}

std::size_t TitansSession::flush() {
    if (!brain_enabled()) {
        return 0;
    }
    std::size_t written = 0;
    for (auto& [reg, entry] : cache_) {
        if (entry.is_dirty) {
            persist(reg, entry);
            ++written;
        }
    }
    return written;
}

bool TitansSession::dirty(std::string_view reg) const {
    const auto it = cache_.find(std::string(reg));
    return it != cache_.end() && it->second.is_dirty;
}

int TitansSession::events_since_flush(std::string_view reg) const {
    const auto it = cache_.find(std::string(reg));
    return it == cache_.end() ? 0 : it->second.since_flush;
}

}  // namespace brain
}  // namespace crow
