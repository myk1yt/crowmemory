#pragma once

// Crow Brain v2 - float32 SIMD math kernels (src/brain/crow_simd.hpp).
//
// Low-level numeric primitives for the neural units (encoder, Hopfield, SYNAPSE
// spread, Titans MLP). Every reduction kernel has three implementations:
//   * a scalar reference,
//   * an AVX2 path chosen at run time on x86,
//   * a NEON path on ARM64.
// The dispatcher picks the widest path the current CPU supports. CROW_FORCE_SCALAR
// pins it to the scalar reference for parity testing; a CPU without the wider path
// falls back to scalar automatically, so the scalar path is always available.
//
// Determinism contract: the scalar reference accumulates in the same lane width and
// the same summation order as the SIMD kernels, so scalar, AVX2 and NEON return
// bit-identical results for identical input. A forced-scalar build and a SIMD build
// therefore agree exactly (relative difference 0, well inside the <=1e-5 parity
// budget) and produce identical top-k ordering. Do not "simplify" the scalar loops
// into one running sum: that diverges from the SIMD reduction order and breaks the
// ordering guarantee.
//
// Floating-point semantics follow the project flags (/fp:precise on MSVC,
// -ffp-contract=off -fno-fast-math elsewhere): a*b+c is a rounded multiply then a
// rounded add, never a fused multiply-add. Every load from caller memory is
// unaligned (_mm256_loadu_ps / vld1q_f32), because callers hand us bytes straight
// out of an mmap'd model file or a std::vector with no alignment promise.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace crow {
namespace simd {

// Which kernel the dispatcher uses in this process. Constant after the first call
// (the CPU probe runs once). Reported by tests and diagnostics.
enum class Backend : std::uint8_t { Scalar, Avx2, Neon };

Backend active_backend();

// dot(a, b) = sum_i a[i] * b[i].
float dot(const float* a, const float* b, std::size_t n);

// sum_i a[i] * a[i]. Cheaper than l2_norm when the square root is not needed.
float squared_norm(const float* a, std::size_t n);

// Euclidean length, sqrt(squared_norm(a)).
float l2_norm(const float* a, std::size_t n);

// Scale a in place to unit length: a[i] /= (l2_norm(a) + eps). A zero or non-finite
// norm leaves the vector untouched. Pass eps > 0 to match a reference that pads the
// divisor (Model2Vec pools with +1e-32).
void normalize_in_place(float* a, std::size_t n, float eps = 0.0f);

// y[i] = alpha * x[i] + y[i], in place. No fused multiply-add.
void axpy(float alpha, const float* x, float* y, std::size_t n);

// Cosine similarity clamped to [-1, 1]; 0 when either vector has zero length.
float cosine(const float* a, const float* b, std::size_t n);

// Indices of the k highest scores, sorted by score descending then index ascending.
// The tie-break makes the order total, so the result is deterministic and identical
// on every backend. k >= n returns every index sorted; k == 0 returns empty.
std::vector<std::size_t> topk_indices(const float* scores, std::size_t n, std::size_t k);

}  // namespace simd
}  // namespace crow
