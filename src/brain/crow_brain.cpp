// crow_brain.cpp - implementation of the Crow Brain v2 associative core
// (src/brain/crow_brain.hpp, unit P1-16).
//
// Everything here is deterministic: same bytes in, same floats out, on every
// process and every SIMD backend. The SIMD kernels accumulate in identical
// lane width and order on the scalar, AVX2 and NEON paths, and the entmax
// bisection has a fixed iteration budget, so the anchor ordering a recall
// produces does not depend on the machine it ran on.

#include "brain/crow_brain.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

#include "platform/crow_platform.hpp"

namespace crow {
namespace brain {

namespace {

// ---------------------------------------------------------------------------
// Little-endian blob helpers (same convention as the safetensors reader:
// memcpy on a little-endian host; every supported target is little-endian)
// ---------------------------------------------------------------------------

// The brain_meta key recording which encoder space the home's vectors live
// in. Same literal as the migration unit's; kept local so this unit does not
// depend on the migration header for one constant.
constexpr std::string_view kBrainMetaEncoderIdentity = "encoder_identity";

// The vendored English model's identity (same literal as the migration
// unit's kLegacyNativeIdentity). Pre-T6 native banks were embedded
// exclusively with it, so a bank with no identity ledger is provable - and
// its vectors readable - only under exactly this encoder.
constexpr std::string_view kLegacyNativeIdentity = "potion-base-8M";

constexpr std::size_t kVectorBlobHeaderBytes = 24;
constexpr std::size_t kCentroidBlobHeaderBytes = 16;

void put_u32(std::vector<std::uint8_t>& out, std::size_t offset, std::uint32_t value) {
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
// CRC-32 (ISO-HDLC, reflected, poly 0xEDB88320): the blob integrity check.
// Slice-by-4: four shifted tables consume one 32-bit little-endian word per
// step, ~3-4x fewer table round trips than the byte loop, same polynomial, so
// the checksum value is bit-identical. (Every supported target is
// little-endian, matching the blob helpers above.)
// ---------------------------------------------------------------------------

struct Crc32Tables {
    std::array<std::uint32_t, 256> t0;
    std::array<std::uint32_t, 256> t1;
    std::array<std::uint32_t, 256> t2;
    std::array<std::uint32_t, 256> t3;
};

const Crc32Tables& crc32_tables() {
    static const Crc32Tables tables = [] {
        Crc32Tables built{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t crc = i;
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc & 1u) != 0u ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
            }
            built.t0[i] = crc;
        }
        for (std::uint32_t i = 0; i < 256; ++i) {
            built.t1[i] = (built.t0[i] >> 8) ^ built.t0[built.t0[i] & 0xFFu];
            built.t2[i] = (built.t1[i] >> 8) ^ built.t0[built.t1[i] & 0xFFu];
            built.t3[i] = (built.t2[i] >> 8) ^ built.t0[built.t2[i] & 0xFFu];
        }
        return built;
    }();
    return tables;
}

std::uint32_t crc32_of(const std::uint8_t* data, std::size_t size) {
    const Crc32Tables& tables = crc32_tables();
    std::uint32_t crc = 0xFFFFFFFFu;
    while (size >= 4) {
        std::uint32_t word = 0;
        std::memcpy(&word, data, sizeof(word));
        crc ^= word;
        crc = tables.t3[crc & 0xFFu] ^ tables.t2[(crc >> 8) & 0xFFu] ^
              tables.t1[(crc >> 16) & 0xFFu] ^ tables.t0[crc >> 24];
        data += 4;
        size -= 4;
    }
    for (std::size_t i = 0; i < size; ++i) {
        crc = tables.t0[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

bool vector_blob_valid(const db::Blob& blob) noexcept;

// ---------------------------------------------------------------------------
// Vector blob format
// ---------------------------------------------------------------------------

bool all_finite(const std::vector<float>& values) {
    for (const float value : values) {
        if (!std::isfinite(value)) {
            return false;
        }
    }
    return true;
}

}  // namespace

// Shared validation core: returns the validated float payload (kEmbeddingDim
// floats, all finite, CRC matched for the CVEC form) or nullptr. One fused
// pass computes the CRC and the finiteness predicate together; the predicate
// is pure and the CRC is an exact integer function, so the accept/reject
// decision is identical to validating in separate passes.
const std::uint8_t* vector_payload_checked(const db::Blob& blob) noexcept {
    const std::uint8_t* payload = nullptr;
    bool check_crc = false;
    std::uint32_t stored_crc = 0;
    if (blob.size() == kEmbeddingDim * sizeof(float)) {
        // Bare float32 payload: every float must be finite.
        payload = blob.data();
    } else {
        if (blob.size() != kVectorBlobHeaderBytes + kEmbeddingDim * sizeof(float)) {
            return nullptr;
        }
        if (std::memcmp(blob.data(), kVectorBlobMagic, sizeof(kVectorBlobMagic)) != 0) {
            return nullptr;
        }
        if (get_u32(blob.data() + 4) != kVectorBlobVersion ||
            get_u32(blob.data() + 8) != static_cast<std::uint32_t>(kEmbeddingDim) ||
            get_u32(blob.data() + 12) != kVectorFormatF32) {
            return nullptr;
        }
        payload = blob.data() + kVectorBlobHeaderBytes;
        stored_crc = get_u32(blob.data() + 20);
        check_crc = true;
    }
    const Crc32Tables& tables = crc32_tables();
    std::uint32_t crc = 0xFFFFFFFFu;
    bool finite = true;
    for (std::size_t i = 0; i < kEmbeddingDim; ++i) {
        const std::uint8_t* at = payload + i * sizeof(float);
        float value = 0.0f;
        std::memcpy(&value, at, sizeof(value));
        if (!std::isfinite(value)) {
            finite = false;
        }
        if (check_crc) {
            std::uint32_t word = 0;
            std::memcpy(&word, at, sizeof(word));
            crc ^= word;
            crc = tables.t3[crc & 0xFFu] ^ tables.t2[(crc >> 8) & 0xFFu] ^
                  tables.t1[(crc >> 16) & 0xFFu] ^ tables.t0[crc >> 24];
        }
    }
    if (!finite) {
        return nullptr;
    }
    if (check_crc && (crc ^ 0xFFFFFFFFu) != stored_crc) {
        return nullptr;
    }
    return payload;
}

bool vector_blob_valid(const db::Blob& blob) noexcept {
    return vector_payload_checked(blob) != nullptr;
}

db::Blob serialize_vector(const std::vector<float>& values) {
    if (values.size() != kEmbeddingDim || !all_finite(values)) {
        return {};
    }
    db::Blob blob(kVectorBlobHeaderBytes + kEmbeddingDim * sizeof(float), 0);
    std::memcpy(blob.data(), kVectorBlobMagic, sizeof(kVectorBlobMagic));
    put_u32(blob, 4, kVectorBlobVersion);
    put_u32(blob, 8, static_cast<std::uint32_t>(kEmbeddingDim));
    put_u32(blob, 12, kVectorFormatF32);
    put_f32(blob, 16, 1.0f);
    const std::size_t payload_bytes = kEmbeddingDim * sizeof(float);
    put_u32(blob, 20, crc32_of(reinterpret_cast<const std::uint8_t*>(values.data()),
                               payload_bytes));
    std::memcpy(blob.data() + kVectorBlobHeaderBytes, values.data(), payload_bytes);
    return blob;
}

std::vector<float> deserialize_vector(const db::Blob& blob) {
    const std::uint8_t* payload = vector_payload_checked(blob);
    if (payload == nullptr) {
        return {};
    }
    std::vector<float> values(kEmbeddingDim, 0.0f);
    std::memcpy(values.data(), payload, kEmbeddingDim * sizeof(float));
    return values;
}

db::Blob encode_text_blob(std::string_view text) {
    const Encoding encoding = shared_encoder().encode(text);
    if (encoding.vector.size() != kEmbeddingDim) {
        return {};
    }
    if (simd::l2_norm(encoding.vector.data(), encoding.vector.size()) <= 0.0f) {
        return {};
    }
    return serialize_vector(encoding.vector);
}

// ---------------------------------------------------------------------------
// Centering (register_state)
// ---------------------------------------------------------------------------

namespace {

// CCTR blob: "CCTR" | u32 version | u32 dim | u32 count | f32[dim] mu.
db::Blob serialize_centroid(const std::vector<float>& mu, std::uint32_t samples) {
    if (mu.size() != kEmbeddingDim || !all_finite(mu)) {
        return {};
    }
    db::Blob blob(kCentroidBlobHeaderBytes + kEmbeddingDim * sizeof(float), 0);
    std::memcpy(blob.data(), "CCTR", 4);
    put_u32(blob, 4, kVectorBlobVersion);
    put_u32(blob, 8, static_cast<std::uint32_t>(kEmbeddingDim));
    put_u32(blob, 12, samples);
    std::memcpy(blob.data() + kCentroidBlobHeaderBytes, mu.data(),
                kEmbeddingDim * sizeof(float));
    return blob;
}

std::vector<float> deserialize_centroid(const db::Blob& blob) {
    if (blob.size() != kCentroidBlobHeaderBytes + kEmbeddingDim * sizeof(float)) {
        return {};
    }
    if (std::memcmp(blob.data(), "CCTR", 4) != 0 ||
        get_u32(blob.data() + 4) != kVectorBlobVersion ||
        get_u32(blob.data() + 8) != static_cast<std::uint32_t>(kEmbeddingDim)) {
        return {};
    }
    std::vector<float> mu(kEmbeddingDim, 0.0f);
    std::memcpy(mu.data(), blob.data() + kCentroidBlobHeaderBytes,
                kEmbeddingDim * sizeof(float));
    if (!all_finite(mu)) {
        return {};
    }
    return mu;
}

// mu <- (1 - ema) * mu + ema * x, accumulated in dimension order so the
// result is bit-identical on every backend.
void ema_into(std::vector<float>& mu, const std::vector<float>& x) {
    for (std::size_t d = 0; d < mu.size(); ++d) {
        mu[d] = static_cast<float>((1.0 - kCenterEma) * static_cast<double>(mu[d]) +
                                   kCenterEma * static_cast<double>(x[d]));
    }
}

}  // namespace

Centroid load_centroid(const db::Database& db, std::string_view reg) {
    Centroid out;
    const std::optional<db::SqlRow> row = db.query_one(
        "SELECT sample_count, centroid_k, centroid_v FROM register_state"
        " WHERE register = ?",
        {db::SqlValue(std::string(reg))});
    if (!row.has_value()) {
        return out;
    }
    // A tampered centroid (wrong storage class, malformed blob) reads as "no
    // state" instead of raising: only this engine writes those rows, and a
    // corrupted row must not be able to break recall.
    std::vector<float> mu_k;
    std::vector<float> mu_v;
    try {
        mu_k = deserialize_centroid(row->get_blob("centroid_k"));
        mu_v = deserialize_centroid(row->get_blob("centroid_v"));
    } catch (const db::DbError&) {
        return out;
    }
    if (mu_k.size() != kEmbeddingDim) {
        return out;
    }
    out.k = mu_k;
    out.v = mu_v;
    out.samples = row->get_int("sample_count");
    return out;
}

// The row the caller just inserted: the newest row of `reg`. observe_ingest is
// called by the ingest unit immediately after a successful insert, inside the
// same transaction, so the newest row of that register is the one under
// observation. SYNAPSE needs its identity, its timestamp, its signed polarity
// and its project slug, none of which the centroid update has any use for.
void wire_synapses_for_last_insert(db::Database& db, std::string_view reg) {
    const std::optional<db::SqlRow> row = db.query_one(
        "SELECT entry_uid, created_at, polarity_net, project FROM memories"
        " WHERE register = ? ORDER BY id DESC LIMIT 1",
        {db::SqlValue(std::string(reg))});
    if (!row.has_value()) {
        return;
    }
    std::string project;
    if (!row->is_null("project")) {
        project = row->get_text("project");
    }
    wire_ingest_synapses(db, reg, row->get_text("entry_uid"),
                         row->get_real("created_at"),
                         row->get_real("polarity_net"), project);
}

void observe_ingest(db::Database& db, std::string_view reg,
                    const std::vector<float>& key,
                    const std::vector<float>& value) {
    for (const std::vector<float>* vector : {&key, &value}) {
        if (!vector->empty() && vector->size() != kEmbeddingDim) {
            db::raise_value_error(
                "brain: vector must be " + std::to_string(kEmbeddingDim) +
                " floats, got " + std::to_string(vector->size()));
        }
        if (!all_finite(*vector)) {
            db::raise_value_error("brain: vector must be finite");
        }
    }
    // SYNAPSE plasticity (P2-01). It runs for every inserted row, including one
    // that carried no usable vector, because a temporal edge needs no vector.
    // CROW_BRAIN=0 keeps the exact legacy write path.
    if (brain_enabled()) {
        wire_synapses_for_last_insert(db, reg);
    }
    const bool has_key = key.size() == kEmbeddingDim;
    const bool has_value = value.size() == kEmbeddingDim;
    if (!has_key && !has_value) {
        return;
    }

    // T6 identity stamp: the first vector write of a fresh home records which
    // encoder space it lives in, so later opens can keep one space per bank.
    // Only a home with no recorded identity and at most this just-inserted
    // vector row qualifies (anything else is the migration unit's job), and
    // ON CONFLICT DO NOTHING makes the stamp race-safe between writers.
    if (brain_enabled()) {
        const std::optional<std::string> existing = home_vector_identity(db);
        if (!existing.has_value() &&
            db.query_int(
                "SELECT COUNT(*) FROM memories WHERE key_vec IS NOT NULL") <= 1) {
            (void)db.execute(
                "INSERT INTO brain_meta(key, value) VALUES(?, ?)"
                " ON CONFLICT(key) DO NOTHING",
                {db::SqlValue(std::string(kBrainMetaEncoderIdentity)),
                 db::SqlValue(std::string(shared_encoder().identity()))});
        }
    }

    const Centroid current = load_centroid(db, reg);
    const std::int64_t samples = current.samples + 1;
    std::vector<float> mu_k = current.k;
    std::vector<float> mu_v = current.v;
    if (has_key) {
        if (mu_k.size() != kEmbeddingDim) {
            mu_k = key;  // first observation of the register
        } else {
            ema_into(mu_k, key);
        }
    }
    if (has_value) {
        if (mu_v.size() != kEmbeddingDim) {
            mu_v = value;
        } else {
            ema_into(mu_v, value);
        }
    }

    // One autocommit statement: safe standalone and inside a caller's ingest
    // transaction (no nested BEGIN).
    (void)db.execute(
        "INSERT INTO register_state (register, dim, sample_count, centroid_k,"
        " centroid_v, updated_at) VALUES (?, ?, ?, ?, ?, ?)"
        " ON CONFLICT(register) DO UPDATE SET"
        " dim = excluded.dim, sample_count = excluded.sample_count,"
        " centroid_k = excluded.centroid_k, centroid_v = excluded.centroid_v,"
        " updated_at = excluded.updated_at",
        {db::SqlValue(std::string(reg)),
         db::SqlValue(static_cast<std::int64_t>(kEmbeddingDim)),
         db::SqlValue(samples),
         db::SqlValue(serialize_centroid(mu_k, static_cast<std::uint32_t>(
                                                    std::min<std::int64_t>(
                                                        samples, 0xFFFFFFFFLL)))),
         db::SqlValue(serialize_centroid(mu_v, static_cast<std::uint32_t>(
                                                    std::min<std::int64_t>(
                                                        samples, 0xFFFFFFFFLL)))),
         db::SqlValue(platform::now_seconds())});
}

namespace {

// Pointer-view implementation shared by the public wrappers below and by
// neural_activation: candidates already own their vectors, so the retrieval
// reads them in place instead of copying a 1 KB row per pattern.
std::vector<float> mean_vector_view(
    const std::vector<const std::vector<float>*>& values) {
    std::vector<float> mean;
    std::size_t count = 0;
    for (const std::vector<float>* value : values) {
        if (value == nullptr || value->size() != kEmbeddingDim ||
            !all_finite(*value)) {
            continue;
        }
        if (mean.empty()) {
            mean.assign(kEmbeddingDim, 0.0f);
        }
        for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
            mean[d] += (*value)[d];
        }
        ++count;
    }
    if (count == 0) {
        return {};
    }
    const double scale = 1.0 / static_cast<double>(count);
    for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
        mean[d] = static_cast<float>(static_cast<double>(mean[d]) * scale);
    }
    return mean;
}

}  // namespace

std::vector<float> mean_vector(const std::vector<std::vector<float>>& values) {
    std::vector<const std::vector<float>*> view;
    view.reserve(values.size());
    for (const std::vector<float>& value : values) {
        view.push_back(&value);
    }
    return mean_vector_view(view);
}

// ---------------------------------------------------------------------------
// alpha-entmax
// ---------------------------------------------------------------------------

std::vector<float> alpha_entmax(const std::vector<float>& z, double alpha) {
    if (alpha <= 1.0 || z.empty()) {
        return {};
    }
    for (const float value : z) {
        if (!std::isfinite(value)) {
            return {};
        }
    }
    if (z.size() == 1) {
        return {1.0f};
    }

    const double power = alpha - 1.0;    // exponent inside the threshold equation
    const double exponent = 1.0 / power;  // exponent of the returned weights
    // The frozen alpha is 1.5, where power is exactly 0.5 and exponent exactly
    // 2: sqrt and a multiply are used instead of std::pow, which is the
    // difference between ~0.2 ms and several ms on a 500-row bank. A
    // non-frozen alpha still works through the general path.
    const bool half_power = power == 0.5;
    const bool square_exponent = exponent == 2.0;
    double zmax = static_cast<double>(z[0]);
    for (const float value : z) {
        zmax = std::max(zmax, static_cast<double>(value));
    }
    // g(tau) = sum_i [z_i - tau]_+^power - 1 is >= 0 at lo (the largest entry
    // alone contributes n^((alpha-1)^2) >= 1) and exactly -1 at hi, so the
    // bracket always contains the root and the bisection cannot diverge.
    double lo = zmax - std::pow(static_cast<double>(z.size()), power);
    double hi = zmax;
    for (int iteration = 0; iteration < kEntmaxMaxIterations; ++iteration) {
        const double mid = 0.5 * (lo + hi);
        double g = -1.0;
        for (const float value : z) {
            const double delta = static_cast<double>(value) - mid;
            if (delta > 0.0) {
                g += half_power ? std::sqrt(delta) : std::pow(delta, power);
            }
        }
        if (g > 0.0) {
            lo = mid;
        } else {
            hi = mid;
        }
        if (hi - lo <= kEntmaxTolerance) {
            break;
        }
    }
    const double tau = 0.5 * (lo + hi);

    std::vector<float> p(z.size(), 0.0f);
    double sum = 0.0;
    for (std::size_t i = 0; i < z.size(); ++i) {
        const double delta = static_cast<double>(z[i]) - tau;
        if (delta > 0.0) {
            const double weight =
                square_exponent ? delta * delta : std::pow(delta, exponent);
            p[i] = static_cast<float>(weight);
            sum += weight;
        }
    }
    if (!(sum > 0.0)) {
        // Unreachable for finite input (the bracket guarantees mass); a
        // deterministic uniform fallback keeps the readout well-defined.
        const float uniform = 1.0f / static_cast<float>(z.size());
        for (float& weight : p) {
            weight = uniform;
        }
        return p;
    }
    for (float& weight : p) {
        weight = static_cast<float>(static_cast<double>(weight) / sum);
    }
    return p;
}

// ---------------------------------------------------------------------------
// Sparse Modern Hopfield
// ---------------------------------------------------------------------------

namespace {

// Psi_alpha(z) at p = entmax_alpha(z): the conjugate of the alpha-entmax
// regularizer, i.e. the attention part of the Hopfield energy.
double entmax_partition(const std::vector<float>& p, const std::vector<float>& z,
                        double alpha) {
    double psi = 0.0;
    for (std::size_t i = 0; i < p.size(); ++i) {
        psi += static_cast<double>(p[i]) * static_cast<double>(z[i]);
        psi -= std::pow(static_cast<double>(p[i]), alpha) / (alpha * (alpha - 1.0));
    }
    return psi;
}

// E(xi) = -Psi_alpha(beta * X^T xi) + 0.5 * ||xi||^2.
double hopfield_energy(const std::vector<float>& xi, const std::vector<float>& p,
                       const std::vector<float>& z, double alpha) {
    return -entmax_partition(p, z, alpha) +
           0.5 * static_cast<double>(simd::dot(xi.data(), xi.data(), xi.size()));
}

// Centers `value` by `mu` (when non-empty) and normalizes in place. A result
// with no direction (norm below the floor) stays zero and is reported as
// "not a pattern" by the caller.
void center_and_normalize(std::vector<float>& value, const std::vector<float>& mu) {
    if (mu.size() == kEmbeddingDim) {
        for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
            value[d] -= mu[d];
        }
    }
    simd::normalize_in_place(value.data(), value.size());
}

}  // namespace

namespace {

// Pointer-view core of the Hopfield retrieval; the public hopfield_anchors
// wrapper below delegates. Patterns are read in place: candidates own their
// vectors, so the centered working copy is the only copy made here.
HopfieldResult hopfield_anchors_view(
    const std::vector<const std::vector<float>*>& patterns,
    const std::vector<float>& query,
    const std::vector<float>& centroid_k) {
    HopfieldResult result;
    result.anchor.assign(patterns.size(), 0.0f);
    if (patterns.empty() || query.size() != kEmbeddingDim) {
        return result;
    }

    // Centered, renormalized pattern matrix in one flat arena: one allocation
    // for the whole retrieval instead of one 1 KB vector per pattern. The
    // finiteness check is fused into the copy pass (a pure predicate);
    // centering, normalization and every kernel call are untouched, so the
    // computed anchors are bit-identical. Rows that lose their direction (a
    // register whose only row degenerates against its own mean) are dropped
    // from the retrieval and keep anchor 0.
    std::vector<float> x;
    x.reserve(patterns.size() * kEmbeddingDim);
    std::vector<std::size_t> source;
    std::vector<float> centered(kEmbeddingDim);
    for (std::size_t i = 0; i < patterns.size(); ++i) {
        if (patterns[i] == nullptr || patterns[i]->size() != kEmbeddingDim) {
            continue;
        }
        const std::vector<float>& pattern = *patterns[i];
        bool finite = true;
        for (std::size_t d = 0; d < kEmbeddingDim; ++d) {
            const float value = pattern[d];
            centered[d] = value;
            if (!std::isfinite(value)) {
                finite = false;
            }
        }
        if (!finite) {
            continue;
        }
        center_and_normalize(centered, centroid_k);
        if (simd::l2_norm(centered.data(), centered.size()) < kCenterNormFloor) {
            continue;
        }
        x.insert(x.end(), centered.begin(), centered.end());
        source.push_back(i);
    }
    const std::size_t kept = source.size();
    if (kept == 0) {
        return result;
    }
    std::vector<float> xi = query;
    if (!all_finite(xi)) {
        return result;
    }
    center_and_normalize(xi, centroid_k);
    if (simd::l2_norm(xi.data(), xi.size()) < kCenterNormFloor) {
        return result;
    }

    std::vector<float> best_p;
    double previous_energy = 0.0;
    std::vector<float> z(kept, 0.0f);
    for (int iteration = 0; iteration < kHopfieldMaxIterations; ++iteration) {
        double mean = 0.0;
        for (std::size_t j = 0; j < kept; ++j) {
            z[j] = simd::dot(x.data() + j * kEmbeddingDim, xi.data(), kEmbeddingDim);
            mean += static_cast<double>(z[j]);
        }
        mean /= static_cast<double>(kept);
        double variance = 0.0;
        for (const float similarity : z) {
            const double delta = static_cast<double>(similarity) - mean;
            variance += delta * delta;
        }
        variance /= static_cast<double>(kept);
        const double beta = std::min(
            std::max(kBetaBase / (variance + kBetaVarianceEpsilon), kBetaMin), kBetaMax);
        for (float& similarity : z) {
            similarity = static_cast<float>(beta * static_cast<double>(similarity));
        }

        const std::vector<float> p = alpha_entmax(z, kEntmaxAlpha);
        if (p.size() != kept) {
            break;  // non-finite similarities: keep the previous readout
        }
        const double energy = hopfield_energy(xi, p, z, kEntmaxAlpha);
        ++result.iterations;
        if (iteration > 0 && energy >= previous_energy - kHopfieldEnergyEpsilon) {
            break;  // energy did not decrease: stop, keep the previous weights
        }
        previous_energy = energy;
        best_p = p;

        // xi <- X^T p (sparse convex combination of the stored patterns).
        std::vector<float> next(kEmbeddingDim, 0.0f);
        for (std::size_t j = 0; j < kept; ++j) {
            if (p[j] != 0.0f) {
                simd::axpy(p[j], x.data() + j * kEmbeddingDim, next.data(),
                           kEmbeddingDim);
            }
        }
        if (simd::l2_norm(next.data(), next.size()) < kCenterNormFloor) {
            break;
        }
        xi = std::move(next);
    }
    if (best_p.empty()) {
        return result;
    }

    float peak = 0.0f;
    for (const float weight : best_p) {
        peak = std::max(peak, weight);
        if (weight > 0.0f) {
            ++result.support;
        }
    }
    if (!(peak > 0.0f)) {
        return result;
    }
    for (std::size_t j = 0; j < kept; ++j) {
        result.anchor[source[j]] = best_p[j] / peak;
    }
    return result;
}

}  // namespace

HopfieldResult hopfield_anchors(const std::vector<std::vector<float>>& patterns,
                                const std::vector<float>& query,
                                const std::vector<float>& centroid_k) {
    std::vector<const std::vector<float>*> view;
    view.reserve(patterns.size());
    for (const std::vector<float>& pattern : patterns) {
        view.push_back(&pattern);
    }
    return hopfield_anchors_view(view, query, centroid_k);
}

// ---------------------------------------------------------------------------
// Fusion, gates, environment
// ---------------------------------------------------------------------------

double fused_activation(double anchor, double spread) noexcept {
    const double activation = db::kWAnchor * anchor + db::kWSpread * spread;
    return std::min(std::max(activation, 0.0), db::kNeuralBonusCap);
}

bool neural_row_admitted(double activation, double spread) noexcept {
    return activation >= db::kNeuralActivationGate || spread >= db::kNeuralSpreadGate;
}

bool neural_row_admitted(double activation, double spread, double semantic) noexcept {
    // The two frozen gates first (identical to the two-argument form), then the
    // calibrated absolute semantic floor. `semantic` is the key/value cosine for
    // a row that carries a value vector and is exactly 0.0 otherwise, so a row
    // without one keeps the legacy outcome.
    return activation >= db::kNeuralActivationGate ||
           spread >= db::kNeuralSpreadGate || semantic >= db::kSemanticFloor;
}

bool brain_enabled() noexcept {
    const std::string raw = platform::getenv_trimmed("CROW_BRAIN");
    if (raw.empty()) {
        return true;
    }
    std::string lower;
    lower.reserve(raw.size());
    for (const char c : raw) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return !(lower == "0" || lower == "false" || lower == "no" || lower == "off");
}

const Encoder& shared_encoder() {
    // Opened once per process from the environment; the model mapping itself
    // is shared (Model2VecModel::open caches by resolved directory).
    static const Encoder encoder = Encoder::open(EncoderOptions::from_environment());
    return encoder;
}

// ---------------------------------------------------------------------------
// Vector-space identity (T6)
// ---------------------------------------------------------------------------

std::optional<std::string> home_vector_identity(const db::Database& db) noexcept {
    try {
        const std::optional<db::SqlRow> row = db.query_one(
            "SELECT value FROM brain_meta WHERE key = ?",
            {db::SqlValue(std::string(kBrainMetaEncoderIdentity))});
        if (!row.has_value() || row->is_null("value")) {
            return std::nullopt;
        }
        return row->get_text("value");
    } catch (...) {
        // A unreadable ledger must never break the guard: "unknown" reads as
        // no identity, which keeps legacy behavior on the read path and fails
        // closed on the write path (no rows <-> no proof is not implied; the
        // write guard re-checks the row count itself).
        return std::nullopt;
    }
}

bool vector_space_writable(const db::Database& db) noexcept {
    if (!brain_enabled() || !db.is_open()) {
        return false;
    }
    try {
        const std::string encoder_id = shared_encoder().identity();
        const std::optional<std::string> home = home_vector_identity(db);
        if (home.has_value()) {
            // Same space: writable. Anything else (model home under a hash
            // encoder, hash home under a model encoder, cross-model swap,
            // unverified pre-T6 space) is refused so two spaces never mix.
            return *home == encoder_id;
        }
        // No identity recorded yet: writable only on a genuinely fresh home.
        // A home that already stores vectors without an identity is a
        // pre-T6 model space; only the migration unit may touch it.
        return db.query_int(
                   "SELECT COUNT(*) FROM memories WHERE key_vec IS NOT NULL") == 0;
    } catch (...) {
        return false;  // fail closed: an unreadable bank gets no neural writes
    }
}

bool neural_reads_active(const db::Database& db) noexcept {
    try {
        const std::optional<std::string> home = home_vector_identity(db);
        if (!home.has_value()) {
            // No identity ledger. The bank's vectors are provable only while
            // the process encoder is the vendored legacy model (pre-T6 banks
            // were written in its space) or while the bank stores no vectors
            // at all (a fresh home, whose first vector write stamps the
            // ledger). Any other encoder over an identity-less vector bank
            // is an unproven space: the neural channel fails closed until an
            // unbounded open runs the vector migration. This also covers the
            // window where a bounded open's meta-only "unknown-model" stamp
            // lost a write race, so no hook can ever score one encoder's
            // query against another encoder's stored vectors.
            if (std::string_view(shared_encoder().identity()) ==
                kLegacyNativeIdentity) {
                return true;
            }
            return db.query_int("SELECT COUNT(*) FROM memories"
                                " WHERE key_vec IS NOT NULL") == 0;
        }
        return *home == shared_encoder().identity();
    } catch (...) {
        return false;  // fail closed on the neural channel only
    }
}

NeuralActivation neural_activation(
    const db::Database& db, std::string_view query,
    const std::vector<NeuralCandidate>& candidates) {
    NeuralActivation out;
    out.activation.assign(candidates.size(), 0.0);
    out.spread.assign(candidates.size(), 0.0);
    out.semantic.assign(candidates.size(), 0.0);
    if (!brain_enabled() || candidates.empty()) {
        return out;
    }
    bool any_vector = false;
    for (const NeuralCandidate& candidate : candidates) {
        if (!candidate.key_vec.empty()) {
            any_vector = true;
            break;
        }
    }
    if (!any_vector) {
        return out;  // no neural state at all: the legacy text path
    }
    // T6 read guard: a home whose recorded encoder identity disagrees with
    // this process's encoder (pending migration, missing model, artifact
    // swap) gets zero neural contribution; the lexical channel is untouched.
    if (!neural_reads_active(db)) {
        return out;
    }
    const Encoding encoding = shared_encoder().encode(query);
    if (encoding.vector.size() != kEmbeddingDim ||
        simd::l2_norm(encoding.vector.data(), encoding.vector.size()) <= 0.0f) {
        return out;  // the query has no encoder signal
    }

    // T8b: absolute semantic evidence per candidate, from the stored vectors.
    // Two-sided by construction - a row is eligible only when it carries a
    // value vector, so a synthetic fixture that sets only `key_vec` (the cofire
    // contracts) can never be admitted by embedding similarity. Vectors are
    // L2-normalized on write, so a dot product is the cosine; a vector of the
    // wrong length (foreign space, corrupt blob) reads as no evidence rather than
    // being read past its end.
    {
        const float* q = encoding.vector.data();
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            const NeuralCandidate& candidate = candidates[i];
            if (candidate.val_vec.size() != kEmbeddingDim) {
                continue;
            }
            double semantic =
                static_cast<double>(simd::dot(q, candidate.val_vec.data(), kEmbeddingDim));
            if (candidate.key_vec.size() == kEmbeddingDim) {
                const double key_semantic = static_cast<double>(
                    simd::dot(q, candidate.key_vec.data(), kEmbeddingDim));
                semantic = std::max(semantic, key_semantic);
            }
            out.semantic[i] = std::min(std::max(semantic, 0.0), 1.0);
        }
    }

    // Group the vector-carrying rows by register (first-seen order). The
    // Hopfield retrieval runs per register: centering is a per-register state,
    // so the query is centered by the same mu as the register's patterns.
    std::vector<std::pair<std::string, std::vector<std::size_t>>> groups;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (candidates[i].key_vec.empty()) {
            continue;
        }
        const auto found =
            std::find_if(groups.begin(), groups.end(),
                         [&candidates, i](const auto& group) {
                             return group.first == candidates[i].reg;
                         });
        if (found == groups.end()) {
            groups.emplace_back(candidates[i].reg, std::vector<std::size_t>{i});
        } else {
            found->second.push_back(i);
        }
    }

    // One round trip for every register's persisted centroid: the per-register
    // load_centroid() shape would prepare and run one query per group, and a
    // recall runs this path every call. A missing or tampered row reads as
    // "no state" for that register exactly like load_centroid, so the
    // in-memory mean fallback below is unchanged.
    std::unordered_map<std::string, std::vector<float>> centroids;
    {
        std::string sql =
            "SELECT register, centroid_k FROM register_state WHERE register IN (";
        std::vector<db::SqlValue> params;
        params.reserve(groups.size());
        for (std::size_t g = 0; g < groups.size(); ++g) {
            if (g != 0) {
                sql += ", ";
            }
            sql += "?";
            params.emplace_back(groups[g].first);
        }
        sql += ")";
        for (const db::SqlRow& row : db.query(sql, params)) {
            std::vector<float> mu;
            try {
                mu = deserialize_centroid(row.get_blob("centroid_k"));
            } catch (const db::DbError&) {
                continue;  // corrupted centroid blob: no state for this register
            }
            centroids[row.get_text("register")] = std::move(mu);
        }
    }

    std::vector<double> anchors(candidates.size(), 0.0);
    for (const auto& group : groups) {
        // Pointer views: candidates own their vectors, so the retrieval reads
        // them in place instead of copying a 1 KB row per pattern.
        std::vector<const std::vector<float>*> patterns;
        patterns.reserve(group.second.size());
        for (const std::size_t index : group.second) {
            patterns.push_back(&candidates[index].key_vec);
        }
        // Persisted EMA centroid when the register has one, otherwise the
        // in-memory mean of this candidate set (never written to the DB).
        std::vector<float> centroid;
        const auto found_centroid = centroids.find(group.first);
        if (found_centroid != centroids.end()) {
            centroid = found_centroid->second;
        }
        if (centroid.size() != kEmbeddingDim) {
            centroid = mean_vector_view(patterns);
        }
        const HopfieldResult readout =
            hopfield_anchors_view(patterns, encoding.vector, centroid);
        for (std::size_t j = 0; j < group.second.size() && j < readout.anchor.size(); ++j) {
            anchors[group.second[j]] = readout.anchor[j];
        }
    }

    // SYNAPSE (P2-02): the two-hop LIF diffusion over the persisted synapse
    // graph, seeded by the rows the text channel admitted. The graph is read
    // once and never written on this path. The frozen cutoff is the SYNAPSE
    // contract, not a recall detail, so it is applied here. Zero-lexical-
    // overlap rows (T8) reach this point as 0.0-similarity candidates; they
    // are admitted only through the frozen gates below (activation >= 0.55 or
    // spread >= 0.45, cap kNeuralExtraRowsCap), never by a new evidence
    // source: raw embedding cosine cannot separate paraphrase from lexical
    // near-twin hard negatives (measured on the frozen corpus - accent-
    // distinct forbids like "cafe" vs "café" are embeddings-close), so a
    // cosine seed would manufacture exactly the matches the precision floor
    // forbids. Semantic association without lexical overlap arrives through
    // usage (co-recall wiring), which seeds this diffusion like any other
    // text-admitted row.
    std::vector<std::string> uids;
    std::vector<double> seeds;
    uids.reserve(candidates.size());
    seeds.reserve(candidates.size());
    for (const NeuralCandidate& candidate : candidates) {
        uids.push_back(candidate.entry_uid);
        seeds.push_back(candidate.text_similarity >= db::kSimCutoff
                            ? candidate.text_similarity
                            : 0.0);
    }
    const SpreadResult diffusion = spread_activation(db, uids, seeds);
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        out.spread[i] = i < diffusion.spread.size() ? diffusion.spread[i] : 0.0;
        out.activation[i] = fused_activation(anchors[i], out.spread[i]);
    }
    return out;
}

}  // namespace brain
}  // namespace crow

namespace crow {
namespace brain {

// Defined here (not in crow_recall.cpp, where the cache lives) so the accessor
// sits in the same library unit as its declaration; the recall unit increments
// these counters around its generation-keyed decode cache.
ValueDecodeStats& value_decode_stats() {
    static ValueDecodeStats stats;
    return stats;
}

}  // namespace brain
}  // namespace crow
