#include "brain/crow_simd.hpp"

#include <algorithm>
#include <cmath>

// Defaults so the unit also compiles standalone. The project CMake always defines
// both macros to 0 or 1 (see CMakeLists.txt target_compile_definitions).
#ifndef CROW_ENABLE_AVX2
#define CROW_ENABLE_AVX2 0
#endif
#ifndef CROW_FORCE_SCALAR
#define CROW_FORCE_SCALAR 0
#endif

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
#define CROW_SIMD_X86 1
#include <immintrin.h>
#if !defined(_MSC_VER)
#include <cpuid.h>
#endif
#else
#define CROW_SIMD_X86 0
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
#define CROW_SIMD_ARM64 1
#include <arm_neon.h>
#else
#define CROW_SIMD_ARM64 0
#endif

// Compile the AVX2 kernels only on x86 with the option on.
#if CROW_SIMD_X86 && CROW_ENABLE_AVX2
#define CROW_HAVE_AVX2_CODE 1
#else
#define CROW_HAVE_AVX2_CODE 0
#endif

// GCC/Clang need a per-function target attribute to emit AVX2 in an otherwise
// baseline translation unit; MSVC emits the intrinsics directly, no attribute.
#if CROW_HAVE_AVX2_CODE && !defined(_MSC_VER)
#define CROW_AVX2_FN __attribute__((target("avx2")))
#else
#define CROW_AVX2_FN
#endif

namespace crow {
namespace simd {

namespace {

// Lane width of the scalar reference. It must equal the SIMD width so the scalar and
// SIMD paths accumulate identically: 8 float lanes for AVX2, 4 for NEON.
#if CROW_SIMD_ARM64
constexpr std::size_t kLanes = 4;
#else
constexpr std::size_t kLanes = 8;
#endif

// --- scalar reference: bit-identical twin of the SIMD kernels --------------------

float dot_scalar(const float* a, const float* b, std::size_t n) {
    float lane[kLanes];
    for (std::size_t j = 0; j < kLanes; ++j) lane[j] = 0.0f;
    std::size_t i = 0;
    for (; i + kLanes <= n; i += kLanes) {
        for (std::size_t j = 0; j < kLanes; ++j) lane[j] += a[i + j] * b[i + j];
    }
    for (std::size_t r = 0; i + r < n; ++r) lane[r] += a[i + r] * b[i + r];
    float s = 0.0f;
    for (std::size_t j = 0; j < kLanes; ++j) s += lane[j];
    return s;
}

float squared_norm_scalar(const float* a, std::size_t n) {
    float lane[kLanes];
    for (std::size_t j = 0; j < kLanes; ++j) lane[j] = 0.0f;
    std::size_t i = 0;
    for (; i + kLanes <= n; i += kLanes) {
        for (std::size_t j = 0; j < kLanes; ++j) lane[j] += a[i + j] * a[i + j];
    }
    for (std::size_t r = 0; i + r < n; ++r) lane[r] += a[i + r] * a[i + r];
    float s = 0.0f;
    for (std::size_t j = 0; j < kLanes; ++j) s += lane[j];
    return s;
}

void normalize_scalar(float* a, std::size_t n, float denom) {
    for (std::size_t i = 0; i < n; ++i) a[i] = a[i] / denom;
}

void axpy_scalar(float alpha, const float* x, float* y, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) y[i] = alpha * x[i] + y[i];
}

// --- AVX2 (x86) ------------------------------------------------------------------

#if CROW_HAVE_AVX2_CODE

CROW_AVX2_FN float dot_avx2(const float* a, const float* b, std::size_t n) {
    __m256 acc = _mm256_setzero_ps();
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256 va = _mm256_loadu_ps(a + i);
        const __m256 vb = _mm256_loadu_ps(b + i);
        acc = _mm256_add_ps(acc, _mm256_mul_ps(va, vb));
    }
    if (i < n) {
        // Gather the tail into a zero-padded temp so no read runs past the buffer and
        // the padded lanes contribute exactly 0.0, matching the scalar tail.
        float ta[8];
        float tb[8];
        std::size_t r = 0;
        for (; i + r < n; ++r) {
            ta[r] = a[i + r];
            tb[r] = b[i + r];
        }
        for (; r < 8; ++r) {
            ta[r] = 0.0f;
            tb[r] = 0.0f;
        }
        acc = _mm256_add_ps(acc, _mm256_mul_ps(_mm256_loadu_ps(ta), _mm256_loadu_ps(tb)));
    }
    float lane[8];
    _mm256_storeu_ps(lane, acc);
    // Sequential lane sum (not a tree) so the order matches the scalar reference.
    float s = 0.0f;
    for (int j = 0; j < 8; ++j) s += lane[j];
    return s;
}

CROW_AVX2_FN float squared_norm_avx2(const float* a, std::size_t n) {
    __m256 acc = _mm256_setzero_ps();
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256 va = _mm256_loadu_ps(a + i);
        acc = _mm256_add_ps(acc, _mm256_mul_ps(va, va));
    }
    if (i < n) {
        float ta[8];
        std::size_t r = 0;
        for (; i + r < n; ++r) ta[r] = a[i + r];
        for (; r < 8; ++r) ta[r] = 0.0f;
        const __m256 va = _mm256_loadu_ps(ta);
        acc = _mm256_add_ps(acc, _mm256_mul_ps(va, va));
    }
    float lane[8];
    _mm256_storeu_ps(lane, acc);
    float s = 0.0f;
    for (int j = 0; j < 8; ++j) s += lane[j];
    return s;
}

CROW_AVX2_FN void normalize_avx2(float* a, std::size_t n, float denom) {
    const __m256 vd = _mm256_set1_ps(denom);
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256 va = _mm256_loadu_ps(a + i);
        _mm256_storeu_ps(a + i, _mm256_div_ps(va, vd));
    }
    for (; i < n; ++i) a[i] = a[i] / denom;
}

CROW_AVX2_FN void axpy_avx2(float alpha, const float* x, float* y, std::size_t n) {
    const __m256 va0 = _mm256_set1_ps(alpha);
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256 vx = _mm256_loadu_ps(x + i);
        const __m256 vy = _mm256_loadu_ps(y + i);
        // Separate multiply then add: no fused multiply-add, matching the scalar path.
        _mm256_storeu_ps(y + i, _mm256_add_ps(_mm256_mul_ps(va0, vx), vy));
    }
    for (; i < n; ++i) y[i] = alpha * x[i] + y[i];
}

bool cpu_has_avx2() {
#if defined(_MSC_VER)
    int info[4];
    __cpuid(info, 0);
    if (info[0] < 7) return false;
    __cpuid(info, 1);
    const bool osxsave = (info[2] & (1 << 27)) != 0;
    const bool avx = (info[2] & (1 << 28)) != 0;
    if (!osxsave || !avx) return false;
    const unsigned long long xcr0 = _xgetbv(0);
    if ((xcr0 & 0x6ULL) != 0x6ULL) return false;  // XMM and YMM state enabled by OS
    __cpuidex(info, 7, 0);
    return (info[1] & (1 << 5)) != 0;  // leaf 7, EBX bit 5 = AVX2
#else
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx)) return false;
    const bool osxsave = (ecx & (1u << 27)) != 0;
    const bool avx = (ecx & (1u << 28)) != 0;
    if (!osxsave || !avx) return false;
    unsigned int xeax = 0, xedx = 0;
    __asm__ volatile("xgetbv" : "=a"(xeax), "=d"(xedx) : "c"(0));
    const unsigned long long xcr0 = (static_cast<unsigned long long>(xedx) << 32) | xeax;
    if ((xcr0 & 0x6ULL) != 0x6ULL) return false;
    if (!__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx)) return false;
    return (ebx & (1u << 5)) != 0;
#endif
}

#endif  // CROW_HAVE_AVX2_CODE

// --- NEON (ARM64, always available on the target) --------------------------------

#if CROW_SIMD_ARM64

float dot_neon(const float* a, const float* b, std::size_t n) {
    float32x4_t acc = vdupq_n_f32(0.0f);
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const float32x4_t va = vld1q_f32(a + i);
        const float32x4_t vb = vld1q_f32(b + i);
        acc = vaddq_f32(acc, vmulq_f32(va, vb));
    }
    if (i < n) {
        float ta[4];
        float tb[4];
        std::size_t r = 0;
        for (; i + r < n; ++r) {
            ta[r] = a[i + r];
            tb[r] = b[i + r];
        }
        for (; r < 4; ++r) {
            ta[r] = 0.0f;
            tb[r] = 0.0f;
        }
        acc = vaddq_f32(acc, vmulq_f32(vld1q_f32(ta), vld1q_f32(tb)));
    }
    float lane[4];
    vst1q_f32(lane, acc);
    float s = 0.0f;
    for (int j = 0; j < 4; ++j) s += lane[j];
    return s;
}

float squared_norm_neon(const float* a, std::size_t n) {
    float32x4_t acc = vdupq_n_f32(0.0f);
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const float32x4_t va = vld1q_f32(a + i);
        acc = vaddq_f32(acc, vmulq_f32(va, va));
    }
    if (i < n) {
        float ta[4];
        std::size_t r = 0;
        for (; i + r < n; ++r) ta[r] = a[i + r];
        for (; r < 4; ++r) ta[r] = 0.0f;
        const float32x4_t va = vld1q_f32(ta);
        acc = vaddq_f32(acc, vmulq_f32(va, va));
    }
    float lane[4];
    vst1q_f32(lane, acc);
    float s = 0.0f;
    for (int j = 0; j < 4; ++j) s += lane[j];
    return s;
}

void normalize_neon(float* a, std::size_t n, float denom) {
    const float32x4_t vd = vdupq_n_f32(denom);
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const float32x4_t va = vld1q_f32(a + i);
        vst1q_f32(a + i, vdivq_f32(va, vd));
    }
    for (; i < n; ++i) a[i] = a[i] / denom;
}

void axpy_neon(float alpha, const float* x, float* y, std::size_t n) {
    const float32x4_t va0 = vdupq_n_f32(alpha);
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const float32x4_t vx = vld1q_f32(x + i);
        const float32x4_t vy = vld1q_f32(y + i);
        // Separate multiply then add: never vmlaq, which may fuse into an FMA.
        vst1q_f32(y + i, vaddq_f32(vy, vmulq_f32(va0, vx)));
    }
    for (; i < n; ++i) y[i] = alpha * x[i] + y[i];
}

#endif  // CROW_SIMD_ARM64

Backend detect_backend() {
#if CROW_FORCE_SCALAR
    return Backend::Scalar;
#elif CROW_SIMD_ARM64
    return Backend::Neon;
#elif CROW_HAVE_AVX2_CODE
    return cpu_has_avx2() ? Backend::Avx2 : Backend::Scalar;
#else
    return Backend::Scalar;
#endif
}

Backend backend() {
    static const Backend cached = detect_backend();
    return cached;
}

}  // namespace

Backend active_backend() { return backend(); }

float dot(const float* a, const float* b, std::size_t n) {
    switch (backend()) {
#if CROW_HAVE_AVX2_CODE
        case Backend::Avx2:
            return dot_avx2(a, b, n);
#endif
#if CROW_SIMD_ARM64
        case Backend::Neon:
            return dot_neon(a, b, n);
#endif
        case Backend::Scalar:
        default:
            return dot_scalar(a, b, n);
    }
}

float squared_norm(const float* a, std::size_t n) {
    switch (backend()) {
#if CROW_HAVE_AVX2_CODE
        case Backend::Avx2:
            return squared_norm_avx2(a, n);
#endif
#if CROW_SIMD_ARM64
        case Backend::Neon:
            return squared_norm_neon(a, n);
#endif
        case Backend::Scalar:
        default:
            return squared_norm_scalar(a, n);
    }
}

float l2_norm(const float* a, std::size_t n) { return std::sqrt(squared_norm(a, n)); }

void normalize_in_place(float* a, std::size_t n, float eps) {
    const float denom = l2_norm(a, n) + eps;
    if (!(denom > 0.0f)) return;  // zero or non-finite norm: leave the vector as is
    switch (backend()) {
#if CROW_HAVE_AVX2_CODE
        case Backend::Avx2:
            normalize_avx2(a, n, denom);
            return;
#endif
#if CROW_SIMD_ARM64
        case Backend::Neon:
            normalize_neon(a, n, denom);
            return;
#endif
        case Backend::Scalar:
        default:
            normalize_scalar(a, n, denom);
            return;
    }
}

void axpy(float alpha, const float* x, float* y, std::size_t n) {
    switch (backend()) {
#if CROW_HAVE_AVX2_CODE
        case Backend::Avx2:
            axpy_avx2(alpha, x, y, n);
            return;
#endif
#if CROW_SIMD_ARM64
        case Backend::Neon:
            axpy_neon(alpha, x, y, n);
            return;
#endif
        case Backend::Scalar:
        default:
            axpy_scalar(alpha, x, y, n);
            return;
    }
}

float cosine(const float* a, const float* b, std::size_t n) {
    const float na = l2_norm(a, n);
    const float nb = l2_norm(b, n);
    if (!(na > 0.0f) || !(nb > 0.0f)) return 0.0f;
    float c = dot(a, b, n) / (na * nb);
    if (c > 1.0f) c = 1.0f;
    if (c < -1.0f) c = -1.0f;
    return c;
}

std::vector<std::size_t> topk_indices(const float* scores, std::size_t n, std::size_t k) {
    std::vector<std::size_t> idx(n);
    for (std::size_t i = 0; i < n; ++i) idx[i] = i;
    const std::size_t kk = (k < n) ? k : n;
    const auto cmp = [scores](std::size_t i, std::size_t j) {
        const float si = scores[i];
        const float sj = scores[j];
        if (si != sj) return si > sj;  // score descending
        return i < j;                  // tie-break: index ascending
    };
    std::partial_sort(idx.begin(), idx.begin() + static_cast<std::ptrdiff_t>(kk), idx.end(),
                      cmp);
    idx.resize(kk);
    return idx;
}

}  // namespace simd
}  // namespace crow
