// simd_parity.cpp - R4-C4 forced-scalar execution/parity evidence.
//
// The binding plan requires "forced-scalar tests, <=1e-5 relative tolerance
// and identical top-k ordering" (implementation-plan.md, Build and
// third-party provenance). The dispatcher selects exactly one backend per
// process, and the scalar reference lives in the same translation unit as
// the SIMD kernels, so one binary cannot exercise both paths. This unit is
// therefore built TWICE from the same sources:
//
//   crow_parity_simd    - the project's dispatch (widest available kernel)
//   crow_parity_scalar  - CROW_FORCE_SCALAR=1, pinned to the scalar reference
//
// The CTest entry runs the first with `--compare <path-to-the-second>`:
// both processes execute an identical seeded scenario (dot, squared norm,
// L2 norm, cosine, axpy, in-place normalize over lengths covering every
// tail size, plus three top-k rankings with deliberate ties), then
//
//   * every kernel value must agree within 1e-5 relative tolerance,
//   * every top-k index sequence must be byte-identical,
//   * the pinned build must report the Scalar backend (evidence that the
//     forced-scalar path actually executed).
//
// Standalone main(): no CROW_HOME, no network, no fixtures - pure seeded
// float32 arithmetic in an isolated process. Exit 0 = parity holds,
// 1 = parity violated, 2 = usage/spawn failure.
#ifndef CROW_ENABLE_AVX2
#define CROW_ENABLE_AVX2 0
#endif
#ifndef CROW_FORCE_SCALAR
#define CROW_FORCE_SCALAR 0
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "brain/crow_simd.hpp"
#include "process.hpp"
#include "support.hpp"

namespace {

namespace sm = crow::simd;

struct Scenario {
  std::string backend;
  std::string flags;
  std::vector<std::pair<std::string, double>> nums;
  std::vector<std::pair<std::string, std::vector<std::size_t>>> topks;
};

// splitmix64: identical sequence in both builds, so both processes consume
// bit-identical inputs before any kernel runs.
class Rng {
 public:
  explicit Rng(std::uint64_t seed) : state_(seed) {}
  std::uint64_t next() {
    state_ += 0x9E3779B97F4A7C15ull;
    std::uint64_t z = state_;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
  // Uniform-ish float32 in [-1, 1). 24 random bits -> exactly representable.
  float unit() {
    const std::uint32_t bits =
        static_cast<std::uint32_t>(next() >> 40) & 0x00FFFFFFu;
    return static_cast<float>(bits) / 8388608.0f * 2.0f - 1.0f;
  }

 private:
  std::uint64_t state_;
};

std::string backend_name(sm::Backend b) {
  switch (b) {
    case sm::Backend::Scalar:
      return "scalar";
    case sm::Backend::Avx2:
      return "avx2";
    case sm::Backend::Neon:
      return "neon";
  }
  return "unknown";
}

void record(Scenario& s, const std::string& label, double value) {
  s.nums.emplace_back(label, value);
}

double checksum(const std::vector<float>& v) {
  // Weighted sum so element-wise differences cannot cancel out.
  double acc = 0.0;
  for (std::size_t i = 0; i < v.size(); ++i) {
    acc += static_cast<double>(v[i]) * static_cast<double>(1 + (i % 7));
  }
  return acc;
}

Scenario build_scenario() {
  Scenario s;
  s.backend = backend_name(sm::active_backend());
  s.flags = std::string("avx2=") + (CROW_ENABLE_AVX2 ? "1" : "0") +
            ";force_scalar=" + (CROW_FORCE_SCALAR ? "1" : "0");
  // Execution evidence: a CROW_FORCE_SCALAR=1 build must dispatch scalar.
#if CROW_FORCE_SCALAR
  if (s.backend != "scalar") {
    std::fprintf(stderr,
                 "simd_parity: CROW_FORCE_SCALAR=1 but active_backend=%s\n",
                 s.backend.c_str());
    std::exit(1);
  }
#endif

  // Lengths cover every AVX2 (8-lane) and NEON (4-lane) tail shape plus
  // the 256-dim model row and small degenerate cases.
  static const std::size_t kLengths[] = {1,   3,   7,   8,   9,   15,  16,
                                         17,  31,  32,  33,  63,  64,  65,
                                         127, 255, 256, 257, 383, 512, 1024};

  Rng rng(0xC0FFEEULL);
  for (const std::size_t n : kLengths) {
    std::vector<float> a(n);
    std::vector<float> b(n);
    for (std::size_t i = 0; i < n; ++i) {
      a[i] = rng.unit();
      b[i] = rng.unit();
    }
    const std::string ns = std::to_string(n);
    record(s, "dot." + ns,
           static_cast<double>(sm::dot(a.data(), b.data(), n)));
    record(s, "sqnorm." + ns,
           static_cast<double>(sm::squared_norm(a.data(), n)));
    record(s, "l2." + ns, static_cast<double>(sm::l2_norm(a.data(), n)));
    record(s, "cosine." + ns, static_cast<double>(sm::cosine(a.data(), b.data(), n)));

    std::vector<float> y = a;
    sm::axpy(0.5f, b.data(), y.data(), n);
    record(s, "axpy_sqnorm." + ns,
           static_cast<double>(sm::squared_norm(y.data(), n)));
    record(s, "axpy_checksum." + ns, checksum(y));

    std::vector<float> c = a;
    sm::normalize_in_place(c.data(), n, 1e-32f);
    record(s, "normalize_sqnorm." + ns,
           static_cast<double>(sm::squared_norm(c.data(), n)));
    record(s, "normalize_checksum." + ns, checksum(c));
  }

  // Degenerate inputs: zero vector and a denormal-scale vector.
  {
    std::vector<float> zero(64, 0.0f);
    std::vector<float> ones(64, 1.0f);
    record(s, "zero_dot", static_cast<double>(sm::dot(zero.data(), ones.data(), 64)));
    record(s, "zero_l2", static_cast<double>(sm::l2_norm(zero.data(), 64)));
    record(s, "zero_cosine",
           static_cast<double>(sm::cosine(zero.data(), ones.data(), 64)));
    std::vector<float> tiny(64, 1e-38f);
    record(s, "tiny_sqnorm",
           static_cast<double>(sm::squared_norm(tiny.data(), 64)));
  }

  // Top-k with heavy ties: quantized scores make the tie-break path the
  // one under test; identical ordering is the contract, not just equal sets.
  {
    std::vector<float> ties(48);
    for (std::size_t i = 0; i < ties.size(); ++i) {
      const float raw = rng.unit();
      ties[i] = std::round(raw * 10.0f) / 10.0f;
    }
    const auto k5 = sm::topk_indices(ties.data(), ties.size(), 5);
    s.topks.emplace_back("ties48_k5", k5);
    const auto k1 = sm::topk_indices(ties.data(), ties.size(), 1);
    s.topks.emplace_back("ties48_k1", k1);
    const auto kall = sm::topk_indices(ties.data(), ties.size(), ties.size());
    s.topks.emplace_back("ties48_kall", kall);
  }

  // Distinct scores and a recall-shaped ranking: one query against 16
  // candidates scored by dot product, top-5 order is the ranking evidence.
  {
    std::vector<float> distinct(64);
    for (std::size_t i = 0; i < distinct.size(); ++i) distinct[i] = rng.unit();
    s.topks.emplace_back("distinct64_k10",
                         sm::topk_indices(distinct.data(), distinct.size(), 10));

    std::vector<float> query(256);
    for (std::size_t i = 0; i < query.size(); ++i) query[i] = rng.unit();
    std::vector<float> scores(16);
    for (std::size_t c = 0; c < scores.size(); ++c) {
      std::vector<float> cand(256);
      for (std::size_t i = 0; i < cand.size(); ++i) cand[i] = rng.unit();
      scores[c] = sm::dot(query.data(), cand.data(), 256);
      record(s, "rank_score." + std::to_string(c),
             static_cast<double>(scores[c]));
    }
    s.topks.emplace_back("rank16_k5",
                         sm::topk_indices(scores.data(), scores.size(), 5));
  }
  return s;
}

void print_scenario(const Scenario& s) {
  std::printf("backend %s\n", s.backend.c_str());
  std::printf("flags %s\n", s.flags.c_str());
  for (const auto& kv : s.nums) {
    std::printf("num %s %.17g\n", kv.first.c_str(), kv.second);
  }
  for (const auto& kv : s.topks) {
    std::string line = "topk " + kv.first;
    for (const std::size_t idx : kv.second) {
      line += " " + std::to_string(idx);
    }
    std::printf("%s\n", line.c_str());
  }
  std::fflush(stdout);
}

struct Parsed {
  std::string backend;
  std::string flags;
  std::vector<std::pair<std::string, double>> nums;
  std::vector<std::pair<std::string, std::vector<std::size_t>>> topks;
};

std::vector<std::string> split_ws(const std::string& line) {
  std::vector<std::string> out;
  std::size_t i = 0;
  while (i < line.size()) {
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    std::size_t start = i;
    while (i < line.size() && line[i] != ' ' && line[i] != '\t') ++i;
    if (i > start) out.push_back(line.substr(start, i - start));
  }
  return out;
}

bool parse_dump(const std::string& text, Parsed* out, std::string* err) {
  std::size_t pos = 0;
  while (pos < text.size()) {
    std::size_t nl = text.find('\n', pos);
    if (nl == std::string::npos) nl = text.size();
    const std::string line_raw = text.substr(pos, nl - pos);
    pos = nl + 1;
    // stdout is a Windows text-mode pipe, so every line arrives as CRLF.
    std::string line = line_raw;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    const std::vector<std::string> tok = split_ws(line);
    if (tok.empty()) continue;
    if (tok[0] == "backend" && tok.size() == 2) {
      out->backend = tok[1];
    } else if (tok[0] == "flags" && tok.size() == 2) {
      out->flags = tok[1];
    } else if (tok[0] == "num" && tok.size() == 3) {
      char* end = nullptr;
      const double v = std::strtod(tok[2].c_str(), &end);
      if (end == tok[2].c_str() || !std::isfinite(v)) {
        *err = "bad num value for " + tok[1];
        return false;
      }
      out->nums.emplace_back(tok[1], v);
    } else if (tok[0] == "topk" && tok.size() >= 2) {
      std::vector<std::size_t> idx;
      for (std::size_t i = 2; i < tok.size(); ++i) {
        char* end = nullptr;
        const unsigned long v = std::strtoul(tok[i].c_str(), &end, 10);
        if (end == tok[i].c_str()) {
          *err = "bad topk index in " + tok[1];
          return false;
        }
        idx.push_back(static_cast<std::size_t>(v));
      }
      out->topks.emplace_back(tok[1], std::move(idx));
    } else {
      *err = "unrecognized dump line: " + line;
      return false;
    }
  }
  if (out->backend.empty()) {
    *err = "dump has no backend line";
    return false;
  }
  return true;
}

bool within_tolerance(double a, double b) {
  const double scale = std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
  return std::fabs(a - b) <= 1e-5 * scale;
}

std::string topk_string(const std::vector<std::size_t>& v) {
  std::string out;
  for (const std::size_t i : v) {
    if (!out.empty()) out += ",";
    out += std::to_string(i);
  }
  return out;
}

int run_compare(const std::string& sibling_path) {
  const Scenario mine = build_scenario();
  ct::ProcSpec spec;
  spec.exe = ct::path_from_utf8(sibling_path);
  spec.args = {"--dump"};
  spec.timeout_ms = 60000;
  // On Windows run_process starts the child with exactly this block, so
  // seed the minimum every CRT lookup expects (PATH/TEMP/SystemRoot)
  // instead of an empty environment. POSIX ignores it: run_process only
  // applies listed variables there.
#ifdef _WIN32
  spec.env = {{"SystemRoot", "C:\\Windows"},
              {"windir", "C:\\Windows"},
              {"SystemDrive", "C:"},
              {"TEMP", "C:\\Windows\\Temp"},
              {"TMP", "C:\\Windows\\Temp"},
              {"PATH", "C:\\Windows\\System32"}};
#endif
  const ct::ProcResult sibling = ct::run_process(spec);
  if (sibling.spawn_failed) {
    std::fprintf(stderr, "simd_parity: cannot spawn %s: %s\n",
                 sibling_path.c_str(), sibling.err.c_str());
    return 2;
  }
  if (sibling.exit_code != 0) {
    std::fprintf(stderr,
                 "simd_parity: sibling --dump exited %d\nstderr=%s\n",
                 sibling.exit_code, sibling.err.c_str());
    return 2;
  }
  Parsed other;
  std::string err;
  if (!parse_dump(sibling.out, &other, &err)) {
    std::fprintf(stderr,
                 "simd_parity: cannot parse sibling dump: %s\n"
                 "out_bytes=%zu out_head=%.200s\nerr=%s\n",
                 err.c_str(), sibling.out.size(), sibling.out.c_str(),
                 sibling.err.c_str());
    return 2;
  }

  int failures = 0;
  // Execution evidence: the CROW_FORCE_SCALAR=1 sibling must have run the
  // scalar kernel; this build must have run a real dispatch.
  if (other.backend != "scalar") {
    std::printf("FAIL sibling backend is '%s', expected 'scalar'\n",
                other.backend.c_str());
    ++failures;
  }
  if (mine.backend.empty() || mine.backend == "unknown") {
    std::printf("FAIL this build reported no usable backend\n");
    ++failures;
  }

  // Numeric parity: every label present on both sides, 1e-5 relative.
  std::size_t compared_values = 0;
  std::size_t bit_identical = 0;
  std::vector<std::string> mine_labels;
  for (const auto& kv : mine.nums) mine_labels.push_back(kv.first);
  std::vector<std::string> other_labels;
  for (const auto& kv : other.nums) other_labels.push_back(kv.first);
  std::sort(mine_labels.begin(), mine_labels.end());
  std::sort(other_labels.begin(), other_labels.end());
  if (mine_labels != other_labels) {
    std::printf("FAIL numeric label sets differ (mine=%zu other=%zu)\n",
                mine_labels.size(), other_labels.size());
    ++failures;
  }
  for (const auto& kv : mine.nums) {
    const auto it = std::find_if(
        other.nums.begin(), other.nums.end(),
        [&](const std::pair<std::string, double>& o) {
          return o.first == kv.first;
        });
    if (it == other.nums.end()) continue;
    ++compared_values;
    if (kv.second == it->second) ++bit_identical;
    if (!within_tolerance(kv.second, it->second)) {
      std::printf("FAIL value %s: simd=%.17g scalar=%.17g rel_limit=1e-5\n",
                  kv.first.c_str(), kv.second, it->second);
      ++failures;
    }
  }

  // Top-k ordering: exact sequence equality, not just the same set.
  std::size_t compared_topk = 0;
  for (const auto& kv : mine.topks) {
    const auto it = std::find_if(
        other.topks.begin(), other.topks.end(),
        [&](const std::pair<std::string, std::vector<std::size_t>>& o) {
          return o.first == kv.first;
        });
    if (it == other.topks.end()) {
      std::printf("FAIL topk %s missing from scalar dump\n", kv.first.c_str());
      ++failures;
      continue;
    }
    ++compared_topk;
    if (kv.second != it->second) {
      std::printf("FAIL topk %s: simd=[%s] scalar=[%s]\n", kv.first.c_str(),
                  topk_string(kv.second).c_str(),
                  topk_string(it->second).c_str());
      ++failures;
    }
  }
  if (mine.topks.size() != other.topks.size()) {
    std::printf("FAIL topk label counts differ (mine=%zu other=%zu)\n",
                mine.topks.size(), other.topks.size());
    ++failures;
  }

  std::printf("SIMD_PARITY_RESULT %s simd_backend=%s scalar_backend=%s "
              "values=%zu bit_identical=%zu topk=%zu tolerance=1e-5\n",
              failures == 0 ? "PASS" : "FAIL", mine.backend.c_str(),
              other.backend.c_str(), compared_values, bit_identical,
              compared_topk);
  return failures == 0 ? 0 : 1;
}

int usage() {
  std::fprintf(stderr,
               "usage: simd_parity --dump\n"
               "       simd_parity --compare <path-to-crow_parity_scalar>\n");
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::strcmp(argv[1], "--dump") == 0) {
    print_scenario(build_scenario());
    return 0;
  }
  if (argc == 3 && std::strcmp(argv[1], "--compare") == 0) {
    return run_compare(argv[2]);
  }
  return usage();
}
