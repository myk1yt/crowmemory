#include "brain/crow_brain.hpp"
#include "brain/crow_simd.hpp"
#include "brain/crow_titans.hpp"
#include "support.hpp"
#include "test_framework.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

#ifdef _WIN32
#include <windows.h>
#endif

namespace ct {
// This standalone runner has no CLI subject or subprocess context.
class Context {};
}

namespace {
using namespace crow::brain;
using namespace crow::db;
using Vec = std::vector<float>;
constexpr std::size_t dim = 256;
constexpr std::size_t blob_bytes = 1052704;
constexpr std::array<std::size_t, 8> tensor_sizes{65536, 256, 65536, 256,
                                                  65536, 256, 65536, 256};

auto tensors(const TitansMlp& s) {
  return std::array{&s.w1, &s.b1, &s.w2, &s.b2, &s.s_w1, &s.s_b1, &s.s_w2, &s.s_b2};
}
auto tensors(TitansMlp& s) {
  return std::array{&s.w1, &s.b1, &s.w2, &s.b2, &s.s_w1, &s.s_b1, &s.s_w2, &s.s_b2};
}

TitansMlp zero_state() {
  auto s = titans_initial_state();
  for (auto* t : tensors(s)) std::fill(t->begin(), t->end(), 0.0f);
  return s;
}

void set_env(const char* name, const std::string& value) {
#ifdef _WIN32
  CT_TRUE(::SetEnvironmentVariableW(ct::to_wide(name).c_str(), ct::to_wide(value).c_str()) != 0);
#else
  CT_EQ(::setenv(name, value.c_str(), 1), 0);
#endif
}

template <class F>
void expect_value_error(F fn, std::string_view text) {
  try {
    fn();
  } catch (const DbError& e) {
    CT_EQ(e.kind(), "ValueError");
    CT_CONTAINS(e.what(), text);
    return;
  }
  CT_FAIL("expected ValueError: " + std::string(text));
}

void neutral(const TitansGateResult& r) {
  CT_EQ(r.loss, 0.0);
  CT_EQ(r.surprise, 1.0);
  CT_FALSE(r.updated || r.noise || r.salient);
  CT_EQ(r.eligibility_delta, 0.0);
}

void put_le(Blob& b, std::size_t offset, std::uint64_t n, std::size_t bytes = 4) {
  for (std::size_t i = 0; i < bytes; ++i) {
    b[offset + i] = static_cast<std::uint8_t>(n & 255u);
    n >>= 8;
  }
}

// Production CCTR v1 layout written by brain::serialize_centroid:
// "CCTR" | u32 version | u32 dim | u32 samples | f32[dim] mu (16-byte header).
Blob centroid(const Vec& v, std::uint32_t samples = 1) {
  Blob b(16 + 4 * dim);
  b[0] = 'C'; b[1] = 'C'; b[2] = 'T'; b[3] = 'R';
  put_le(b, 4, kVectorBlobVersion);
  put_le(b, 8, dim);
  put_le(b, 12, samples);
  for (std::size_t i = 0; i < dim; ++i) put_le(b, 16 + 4 * i, std::bit_cast<std::uint32_t>(v[i]));
  return b;
}

void seed(Database& db, const char* reg, SqlValue k, SqlValue v, SqlValue state = nullptr) {
  (void)db.execute("INSERT INTO register_state VALUES (?,256,7,?,?,?,0)",
                   {std::string(reg), std::move(k), std::move(v), std::move(state)});
}

std::optional<SqlRow> row(Database& db, const char* reg) {
  return db.query_one("SELECT * FROM register_state WHERE register=?", {std::string(reg)});
}

Blob persisted(Database& db, const char* reg) {
  const auto r = row(db, reg);
  CT_TRUE(r.has_value());
  return r->get_blob("surprise_mlp");
}

CT_TEST("titans.init", "titans", "P3", "Frozen float32 topology and complete seed stream", {
  const auto s = titans_initial_state();
  const auto ts = tensors(s);
  CT_EQ(kTitansParamCount, 131584u);
  CT_EQ(kTitansBlobBytes, blob_bytes);
  CT_EQ(s.step, 0u);
  CT_EQ(s.last_surprise, 0.0f);
  for (std::size_t i = 0; i < ts.size(); ++i) CT_EQ(ts[i]->size(), tensor_sizes[i]);
  for (const auto i : {1, 3, 4, 5, 6, 7}) {
    for (const float x : *ts[i]) CT_EQ(std::bit_cast<std::uint32_t>(x), 0u);
  }
  const float limit = std::sqrt(6.0f / 512.0f);
  std::uint64_t n = 0;
  for (const auto i : {0, 2}) {
    for (const float w : *ts[i]) {
      // Index-based reference, independent of a mutable generator stream.
      auto z = 0xC0FFEEULL + (++n) * 0x9E3779B97F4A7C15ULL;
      z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
      z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
      const auto sample = static_cast<std::int32_t>((z ^ (z >> 31)) >> 40) - 8388608;
      const float expected = (static_cast<float>(sample) / 8388608.0f) * limit;
      CT_EQ(std::bit_cast<std::uint32_t>(w), std::bit_cast<std::uint32_t>(expected));
    }
  }
  CT_EQ(titans_serialize(s), titans_serialize(titans_initial_state()));
})

CT_TEST("titans.math", "titans", "P3", "Huber residual norm, all gradient tensors, and momentum/forgetting", {
  for (const bool linear : {false, true}) {
    auto s = zero_state();
    // A sparse network with two active outputs. Compute gradients independently
    // by central differences on its four live parameters and second output.
    const std::array<double, 6> p{0.25, -0.0625, 0.375, 0.125, -0.25, -0.0625};
    const double x = 0.5;
    const double v0 = linear ? -2.0 : -0.25;
    const double v1 = linear ? 1.5 : 0.25;
    const auto ref_loss = [&](const std::array<double, 6>& a) {
      const double h = std::tanh(a[0] * x + a[1]);
      const double nr = std::hypot(a[2] * h + a[3] - v0, a[4] * h + a[5] - v1);
      return nr <= 1.0 ? nr * nr / 2.0 : nr - 0.5;
    };
    const std::array<float*, 6> m{&s.w1[0], &s.b1[0], &s.w2[0], &s.b2[0], &s.w2[dim], &s.b2[1]};
    const std::array<float*, 6> trace{&s.s_w1[0], &s.s_b1[0], &s.s_w2[0], &s.s_b2[0],
                                       &s.s_w2[dim], &s.s_b2[1]};
    std::array<double, 6> g{};
    double norm_sq = 0;
    for (std::size_t i = 0; i < p.size(); ++i) {
      *m[i] = static_cast<float>(p[i]);
      *trace[i] = 0.03125f;
      auto hi = p, lo = p;
      hi[i] += 1e-5; lo[i] -= 1e-5;
      g[i] = (ref_loss(hi) - ref_loss(lo)) / 2e-5;
      norm_sq += g[i] * g[i];
    }
    Vec key(dim), value(dim);
    key[0] = static_cast<float>(x);
    value[0] = static_cast<float>(v0); value[1] = static_cast<float>(v1);
    const auto r = titans_step(s, key, value);
    const double norm = std::sqrt(norm_sq);
    const double keep = 1.0 - (0.0002 + 0.1 * norm);
    CT_NEAR(r.loss, ref_loss(p), 5e-7);
    CT_NEAR(r.surprise, norm, 5e-7);
    CT_TRUE(r.updated);
    CT_FALSE(r.noise || r.salient);
    CT_EQ(r.eligibility_delta, 0.0);
    CT_EQ(s.step, 1u);
    CT_EQ(static_cast<double>(s.last_surprise), r.surprise);
    for (std::size_t i = 0; i < p.size(); ++i) {
      const double next = 0.9 * 0.03125 - 0.01 * g[i] / std::max(1.0, norm);
      CT_NEAR(*trace[i], next, 2e-8);
      CT_NEAR(*m[i], keep * p[i] + next, 5e-8);
    }
  }
})

CT_TEST("titans.gates", "titans", "P3", "Global clip, hard surprise cap, salience, and bitwise noise freeze", {
  for (const float x : {1.0f, 4.0f, 100.0f}) {
    auto s = zero_state();
    s.w2[0] = 1;
    Vec key(dim), value(dim);
    key[0] = x; value[0] = 2;
    const auto r = titans_step(s, key, value);
    const auto norm = std::sqrt(static_cast<double>(x) * x + 2.0);
    CT_EQ(r.loss, 1.5);
    CT_NEAR(r.surprise, std::min(10.0, norm), 5e-7);
    CT_EQ(r.salient, x >= 4);
    CT_EQ(r.eligibility_delta, x >= 4 ? 0.2 : 0.0);
    CT_TRUE(r.updated);
    CT_FALSE(r.noise);
    CT_NEAR(s.s_w1[0], 0.01 * x / norm, 2e-9);
    CT_NEAR(s.s_b1[0], 0.01 / norm, 2e-9);
    CT_NEAR(s.s_b2[0], 0.01 / norm, 2e-9);
    CT_NEAR(std::hypot(s.s_w1[0], s.s_b1[0], s.s_b2[0]), 0.01, 2e-9);
    CT_EQ(s.s_w2[0], 0.0f);
    CT_NEAR(s.w2[0], 1.0 - std::min(0.2, 0.0002 + 0.1 * norm), 5e-8);
  }
  auto s = zero_state();
  s.w1[0] = -0.0f; s.b2[0] = 0.125f; s.s_b2[0] = 0.375f;
  const auto before = titans_serialize(s);
  const Vec zero(dim);
  for (int i = 0; i < 3; ++i) {
    const auto r = titans_step(s, zero, zero);
    CT_EQ(r.surprise, 0.125);
    CT_EQ(r.loss, 0.0078125);
    CT_TRUE(r.noise);
    CT_FALSE(r.updated || r.salient);
    CT_EQ(r.eligibility_delta, 0.0);
  }
  CT_EQ(s.step, 3u);
  CT_EQ(s.last_surprise, 0.125f);
  const auto after = titans_serialize(s);
  CT_TRUE(std::equal(before.begin(), before.end() - 12, after.begin()));
  auto edge = zero_state();
  Vec target(dim);
  target[0] = std::nextafter(0.15f, 0.0f);
  CT_TRUE(titans_step(edge, zero, target).noise);
  target[0] = 0.15f;
  CT_TRUE(titans_step(edge, zero, target).updated);
  edge = zero_state();
  Vec key(dim);
  key[0] = 2; key[1] = 1; key[2] = 1; key[3] = 1;
  edge.w2[0] = 1;
  target[0] = 1;
  const auto high = titans_step(edge, key, target);
  CT_EQ(high.surprise, 3.0);
  CT_TRUE(high.salient);
  CT_EQ(high.eligibility_delta, 0.2);
  auto trajectory = titans_initial_state();
  for (std::size_t i = 0; i < dim; ++i) {
    key[i] = static_cast<float>(static_cast<int>(i % 17) - 8) / 64.0f;
    target[i] = static_cast<float>(static_cast<int>(i % 13) - 6) / 32.0f;
  }
  for (int i = 0; i < 5; ++i) CT_TRUE(titans_step(trajectory, key, target).updated);
  const auto blob = titans_serialize(trajectory);
  const std::string_view bytes(reinterpret_cast<const char*>(blob.data()), blob.size());
  std::cout << "CMLP trajectory SHA-256: " << ct::sha256_hex(bytes) << '\n';
})

CT_TEST("titans.numeric_range", "titans", "P3", "Finite wide residual and no mutation on float32 overflow", {
  auto s = zero_state();
  const Vec zero(dim);
  Vec target(dim);
  target[0] = 1e20f; target[1] = 1e20f;
  const auto r = titans_step(s, zero, target);
  CT_NEAR(r.loss / 1e20, std::sqrt(2.0), 5e-7);
  CT_NEAR(r.surprise, 1.0, 5e-7);
  CT_TRUE(r.updated);
  s = zero_state();
  s.w2[0] = 1.0f;
  Vec wide_key(dim), small_target(dim);
  wide_key[0] = 1e20f; small_target[0] = 2.0f;
  const auto clipped = titans_step(s, wide_key, small_target);
  CT_EQ(clipped.surprise, 10.0);
  CT_NEAR(s.s_w1[0], 0.01, 2e-9);
  s = zero_state();
  s.b2[0] = std::numeric_limits<float>::max();
  s.s_b2[0] = s.b2[0];
  const auto before = titans_serialize(s);
  expect_value_error([&] { (void)titans_step(s, zero, zero); }, "finite");
  CT_EQ(titans_serialize(s), before);
  target[0] = -s.b2[0];
  expect_value_error([&] { (void)titans_step(s, zero, target); }, "finite");
  CT_EQ(titans_serialize(s), before);
})

CT_TEST("titans.cmlp", "titans", "P3", "Exact CMLP v1 and rejection without modifying output", {
  auto source = zero_state();
  auto ts = tensors(source);
  for (std::size_t i = 0; i < ts.size(); ++i) (*ts[i])[0] = static_cast<float>(i + 1);
  source.step = 0x1020304050607080ULL;
  source.last_surprise = 0.75f;
  const auto good = titans_serialize(source);
  Blob expected(blob_bytes);
  expected[0] = 'C'; expected[1] = 'M'; expected[2] = 'L'; expected[3] = 'P';
  put_le(expected, 4, 1);
  for (auto off : {8, 12, 16}) put_le(expected, off, dim);
  std::array<std::size_t, 8> offsets{};
  std::size_t off = 20;
  for (std::size_t i = 0; i < ts.size(); ++i) {
    offsets[i] = off;
    put_le(expected, off, std::bit_cast<std::uint32_t>(static_cast<float>(i + 1)));
    off += 4 * tensor_sizes[i];
  }
  put_le(expected, off, source.step, 8);
  put_le(expected, off + 8, 0x3f400000u);
  CT_EQ(good, expected);
  auto out = titans_initial_state();
  CT_TRUE(titans_deserialize(good, out));
  CT_EQ(titans_serialize(out), expected);
  const auto rejects = [&](const Blob& mutant) {
    CT_FALSE(titans_deserialize(mutant, out));
    CT_EQ(titans_serialize(out), good);
  };
  rejects({});
  auto bad = good; bad.pop_back(); rejects(bad);
  bad = good; bad.push_back(0); rejects(bad);
  for (auto p : {0, 4, 8, 12, 16}) { bad = good; bad[p] ^= 2; rejects(bad); }
  for (const auto p : offsets) {
    bad = good; put_le(bad, p, 0x7fc00000u); rejects(bad);
    bad = good; put_le(bad, p, 0xff800000u); rejects(bad);
  }
  bad = good; put_le(bad, off + 8, 0x7f800000u); rejects(bad);
  auto malformed = source;
  malformed.s_b2.pop_back();
  expect_value_error([&] { (void)titans_serialize(malformed); }, "tensor sizes");
})

CT_TEST("titans.nonfinite_serialize", "titans", "P3", "Serialize rejects every non-finite state slot", {
  auto source = zero_state();
  for (auto* t : tensors(source)) {
    (*t)[0] = std::numeric_limits<float>::quiet_NaN();
    expect_value_error([&] { (void)titans_serialize(source); }, "finite");
    (*t)[0] = 0.0f;
  }
  source.last_surprise = std::numeric_limits<float>::infinity();
  expect_value_error([&] { (void)titans_serialize(source); }, "finite");
})

CT_TEST("titans.centroids", "titans", "P3", "Production 16-byte CCTR halves, independent centering, corrupt fallback", {
  ct::TempDir dir("titans-c");
  Database db(dir.path());
  Vec k(dim), v(dim), kc(dim), vc(dim);
  k[0] = 0.75f; kc[0] = 0.625f;
  v[1] = -0.5f; vc[1] = -0.4375f;
  // Persist the style centroids through the production write path
  // (brain::observe_ingest -> serialize_centroid); the first observation
  // makes mu = x exactly, sample_count 1. The documented 16-byte fixture
  // below must stay byte-identical to those production bytes, so a fixture
  // drift can no longer hide a layout mismatch the way the old 12-byte
  // fixture hid this bug.
  observe_ingest(db, "style", kc, vc);
  const auto kb = centroid(kc), vb = centroid(vc);
  const auto written = row(db, "style");
  CT_TRUE(written.has_value());
  CT_EQ(written->get_int("sample_count"), 1);
  CT_EQ(written->get_blob("centroid_k"), kb);
  CT_EQ(written->get_blob("centroid_v"), vb);
  auto malformed = kb;
  put_le(malformed, 16, 0x7fc00000u);
  // A legacy 12-byte CCTR (no samples word) must read as corrupt: the strict
  // size check rejects it, never half-parses the 16-byte production layout.
  Blob legacy(12 + 4 * dim);
  legacy[0] = 'C'; legacy[1] = 'C'; legacy[2] = 'T'; legacy[3] = 'R';
  put_le(legacy, 4, kVectorBlobVersion);
  put_le(legacy, 8, dim);
  for (std::size_t i = 0; i < dim; ++i) {
    put_le(legacy, 12 + 4 * i, std::bit_cast<std::uint32_t>(kc[i]));
  }
  seed(db, "bug", nullptr, vb);
  seed(db, "arch", kb, std::string("not a blob"));
  seed(db, "context", malformed, vb);
  seed(db, "legacy", legacy, vb);
  for (const auto* reg : {"style", "bug", "arch", "context", "legacy", "life_pref"}) {
    TitansSession session(db);
    auto ref = titans_initial_state();
    auto x = k, y = v;
    const auto name = std::string_view(reg);
    if (name == "style" || name == "arch") x[0] -= kc[0];
    if (name != "arch" && name != "life_pref") y[1] -= vc[1];
    const auto expected = titans_step(ref, x, y);
    const auto actual = session.observe(reg, k, v);
    CT_EQ(actual.surprise, expected.surprise);
    CT_EQ(actual.loss, expected.loss);
    CT_EQ(session.flush(), 1u);
    CT_EQ(persisted(db, reg), titans_serialize(ref));
  }
  const auto same = row(db, "style");
  CT_EQ(same->get_int("sample_count"), 1);
  CT_EQ(same->get_int("dim"), 256);
  CT_EQ(same->get_blob("centroid_k"), kb);
  CT_EQ(same->get_blob("centroid_v"), vb);
})

CT_TEST("titans.centering_e2e", "titans", "P3", "EMA centroid persisted by observe_ingest is the exact mean Titans subtracts", {
  ct::TempDir dir("titans-e2e");
  Database db(dir.path());
  Vec k1(dim), v1(dim), k2(dim), v2(dim), k(dim), v(dim);
  k1[0] = 0.5f; v1[1] = -0.25f;
  k2[2] = 1.5f; v2[3] = 0.75f;
  observe_ingest(db, "style", k1, v1);  // mu = (k1, v1), samples 1
  observe_ingest(db, "style", k2, v2);  // EMA fold, samples 2
  // Replicate ema_into (double accumulate, float store) so the expected mean
  // is derived from the frozen contract, not from a second production call.
  Vec mk = k1, mv = v1;
  for (std::size_t d = 0; d < dim; ++d) {
    mk[d] = static_cast<float>((1.0 - kCenterEma) * static_cast<double>(mk[d]) +
                               kCenterEma * static_cast<double>(k2[d]));
    mv[d] = static_cast<float>((1.0 - kCenterEma) * static_cast<double>(mv[d]) +
                               kCenterEma * static_cast<double>(v2[d]));
  }
  const auto persisted_row = row(db, "style");
  CT_TRUE(persisted_row.has_value());
  CT_EQ(persisted_row->get_int("sample_count"), 2);
  CT_EQ(persisted_row->get_blob("centroid_k"), centroid(mk, 2));
  CT_EQ(persisted_row->get_blob("centroid_v"), centroid(mv, 2));
  // A novel event, nonzero exactly where the persisted mean is nonzero: the
  // gate must consume (k - mu_k, v - mu_v), not the raw pair. The uncentered
  // result must differ, or this assertion set would pass even if centering
  // silently no-oped again.
  k[0] = 0.875f; v[1] = -1.25f;
  Vec x = k, y = v;
  for (std::size_t d = 0; d < dim; ++d) {
    x[d] -= mk[d];  // full-vector subtract, exactly what center_by applies
    y[d] -= mv[d];
  }
  auto ref = titans_initial_state();
  const auto expected = titans_step(ref, x, y);
  auto raw_ref = titans_initial_state();
  const auto uncentered = titans_step(raw_ref, k, v);
  CT_NE(expected.surprise, uncentered.surprise);
  CT_NE(expected.loss, uncentered.loss);
  TitansSession session(db);
  const auto actual = session.observe("style", k, v);
  CT_EQ(actual.surprise, expected.surprise);
  CT_EQ(actual.loss, expected.loss);
  CT_EQ(session.flush(), 1u);
  CT_EQ(persisted(db, "style"), titans_serialize(ref));
  // A Titans checkpoint must leave the production centroid columns intact.
  const auto after = row(db, "style");
  CT_EQ(after->get_int("sample_count"), 2);
  CT_EQ(after->get_blob("centroid_k"), centroid(mk, 2));
  CT_EQ(after->get_blob("centroid_v"), centroid(mv, 2));
})

CT_TEST("titans.corrupt_db", "titans", "P3", "Corrupt or non-BLOB MLPs restart from the seed", {
  ct::TempDir dir("titans-b");
  Database db(dir.path());
  seed(db, "style", nullptr, nullptr, Blob{0, 1, 2});
  seed(db, "bug", nullptr, nullptr, std::string("not a blob"));
  Vec key(dim), val(dim);
  key[7] = 1; val[18] = 1;
  auto ref = titans_initial_state();
  const auto expected = titans_step(ref, key, val);
  TitansSession session(db);
  for (const auto* reg : {"style", "bug"}) {
    const auto actual = session.observe(reg, key, val);
    CT_EQ(actual.surprise, expected.surprise);
    CT_EQ(actual.loss, expected.loss);
  }
  CT_EQ(session.flush(), 2u);
  for (const auto* reg : {"style", "bug"}) CT_EQ(persisted(db, reg), titans_serialize(ref));
})

CT_TEST("titans.checkpoint", "titans", "P3", "16 each since flush, reload continuity, no destructor write", {
  ct::TempDir dir("titans-p");
  const Vec zero(dim);
  auto ref = titans_initial_state();
  {
    Database db(dir.path());
    Database reader(dir.path());
    TitansSession session(db);
    for (int i = 1; i <= 32; ++i) {
      CT_TRUE(session.observe("style", zero, zero).noise);
      (void)titans_step(ref, zero, zero);
      if (i <= 15) CT_TRUE(session.observe("bug", zero, zero).noise);
      CT_EQ(session.events_since_flush("style"), i % 16);
      CT_EQ(session.dirty("style"), i % 16 != 0);
      if (i < 16) CT_FALSE(row(reader, "style").has_value());
      if (i % 16 == 0) CT_EQ(persisted(reader, "style"), titans_serialize(ref));
    }
    CT_TRUE(session.dirty("bug"));
    CT_EQ(session.events_since_flush("bug"), 15);
    CT_FALSE(row(reader, "bug").has_value());
    const auto wal = dir.path() / "crow.db-wal";
    CT_TRUE(ct::file_exists(wal));
    const auto bytes = ct::file_size(wal);
    CT_GT(bytes, 0u);
    CT_LE(bytes, 32u * 1024u * 1024u);
    std::cout << "WAL after 32 style + 15 pending bug: " << bytes << " bytes\n";
    CT_EQ(session.flush(), 1u);
    CT_EQ(session.flush(), 0u);
    auto bug = zero_state();
    CT_TRUE(titans_deserialize(persisted(reader, "bug"), bug));
    CT_EQ(bug.step, 15u);
    (void)session.observe("style", zero, zero);
    CT_TRUE(session.dirty("style"));
  }
  Database db(dir.path());
  CT_EQ(persisted(db, "style"), titans_serialize(ref));
  TitansSession resumed(db);
  (void)resumed.observe("style", zero, zero);
  CT_EQ(resumed.events_since_flush("style"), 1);
  (void)titans_step(ref, zero, zero);
  CT_EQ(resumed.flush(), 1u);
  CT_EQ(persisted(db, "style"), titans_serialize(ref));
  for (const auto& p : ct::walk_files(dir.path())) {
    const auto name = ct::path_to_utf8(p.filename());
    CT_TRUE(name == "crow.db" || name == "crow.db-wal" || name == "crow.db-shm");
  }
})

CT_TEST("titans.validation", "titans", "P3", "Malformed nonempty halves are validated before missing-input return or DB access", {
  ct::TempDir dir("titans-v");
  Database db(dir.path());
  db.close(); // Any attempted SQL now fails instead of hiding an unintended read.
  TitansSession session(db);
  const Vec zero(dim);
  const Vec wrong(255);
  Vec nonfinite(dim); nonfinite[10] = std::numeric_limits<float>::infinity();
  neutral(session.observe("style", {}, {}));
  neutral(session.observe("style", zero, {}));
  neutral(session.observe("style", {}, zero));
  expect_value_error([&] { (void)session.observe("style", wrong, {}); }, "key must be 256");
  expect_value_error([&] { (void)session.observe("style", {}, wrong); }, "value must be 256");
  expect_value_error([&] { (void)session.observe("style", nonfinite, {}); }, "key must be finite");
  expect_value_error([&] { (void)session.observe("style", {}, nonfinite); }, "value must be finite");
  CT_FALSE(session.dirty("style"));
  CT_EQ(session.events_since_flush("style"), 0);
  CT_EQ(session.flush(), 0u);
  auto s = titans_initial_state();
  const auto before = titans_serialize(s);
  expect_value_error([&] { (void)titans_step(s, wrong, zero); }, "key must be 256");
  expect_value_error([&] { (void)titans_step(s, zero, nonfinite); }, "value must be finite");
  CT_EQ(titans_serialize(s), before);
})

CT_TEST("titans.disabled", "titans", "P3", "Disabled observe bypasses validation/SQL; flush does not write", {
  ct::TempDir dir("titans-d");
  Database db(dir.path());
  TitansSession session(db);
  const Vec zero(dim);
  (void)session.observe("style", zero, zero);
  db.close();
  set_env("CROW_BRAIN", "0");
  neutral(session.observe("style", zero, zero));
  neutral(session.observe("bug", {std::numeric_limits<float>::quiet_NaN()}, {}));
  CT_TRUE(session.dirty("style"));
  CT_EQ(session.events_since_flush("style"), 1);
  CT_FALSE(session.dirty("bug"));
  CT_EQ(session.events_since_flush("bug"), 0);
  CT_EQ(session.flush(), 0u);
  Database check(dir.path());
  CT_FALSE(row(check, "style").has_value());
  CT_FALSE(row(check, "bug").has_value());
})

}  // namespace

int main() {
  std::error_code error;
  const auto temp = ct::fs::temp_directory_path(error);
  if (error || temp.empty() || !temp.is_absolute()) {
    std::cerr << "No absolute temporary directory; refusing to run Titans tests\n";
    return 1;
  }
  const ct::TempDir root("titans");
  if (!ct::is_within(root.path(), temp) || root.path() == temp) return 1;
  set_env("CROW_HOME", ct::path_to_utf8(root.child("home")));
  set_env("CROW_DEPLOY_HOME", ct::path_to_utf8(root.child("deploy")));
  const auto backend = crow::simd::active_backend();
  std::cout << "Titans backend: " << (backend == crow::simd::Backend::Avx2 ? "AVX2" :
      backend == crow::simd::Backend::Neon ? "NEON" : "scalar") << '\n';
  int passed = 0, failed = 0;
  for (const auto& test : ct::registry()) {
    try {
      set_env("CROW_BRAIN", "1");
      ct::Context ctx;
      test.fn(ctx);
      std::cout << "PASS " << test.id << '\n';
      ++passed;
    } catch (const std::exception& e) {
      std::cout << "FAIL " << test.id << ": " << e.what() << '\n';
      ++failed;
    }
  }
  std::cout << "Titans: " << passed << " passed, " << failed << " failed\n";
  return failed == 0 && passed != 0 ? 0 : 1;
}
