// T4 blink encoder through the real surfaces (black-box).
//
// The white-box parity target proves the tokenizer and the readout against the
// pinned reference. This unit proves the two things only a real home can show:
// the ladder discovers <CROW_HOME>/models/blink-multilingual-64M without any
// hint, and the vector that reaches crow.db is that same reference vector
// (cosine >= 0.9999), so a recall never compares two different spaces.
//
// The shared ml_install_blink_model helper hardlinks the 256 MB tensor into
// the private home (copy-once); this file only adds the persisted-vector
// readout on top.
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include <sqlite3.h>

#include "harness.hpp"
#include "multilingual_corpus.hpp"

namespace {

using ct::json::Value;

// key_vec of the row whose key is `key`, decoded from the CVEC blob.
std::vector<float> key_vector_of(const ct::fs::path& home, const std::string& key) {
  std::vector<float> out;
  const std::string path = ct::p2s(home / "crow.db");
  sqlite3* db = nullptr;
  if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
    CT_FAIL("cannot open home database: " + path);
  }
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, "SELECT key_vec FROM memories WHERE key_text = ?1",
                         -1, &stmt, nullptr) != SQLITE_OK) {
    CT_FAIL(std::string("cannot read memories: ") + sqlite3_errmsg(db));
  }
  sqlite3_bind_text(stmt, 1, key.c_str(), -1, SQLITE_TRANSIENT);
  if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_type(stmt, 0) == SQLITE_BLOB) {
    const auto* bytes = static_cast<const char*>(sqlite3_column_blob(stmt, 0));
    const int size = sqlite3_column_bytes(stmt, 0);
    // CVEC: "CVEC" | u32 version | u32 dim | u32 format | f32 scale | u32 crc32,
    // then the 256 f32 payload (24-byte header, see serialize_vector).
    constexpr int kHeaderBytes = 24;
    if (bytes != nullptr &&
        size == kHeaderBytes + 256 * static_cast<int>(sizeof(float)) &&
        std::string(bytes, 4) == "CVEC") {
      out.resize(256);
      std::memcpy(out.data(), bytes + kHeaderBytes, 256 * sizeof(float));
    }
  }
  sqlite3_finalize(stmt);
  sqlite3_close_v2(db);
  return out;
}

double cosine(const std::vector<float>& a, const std::vector<float>& b) {
  if (a.size() != b.size() || a.empty()) return 0.0;
  double dot = 0.0;
  double na = 0.0;
  double nb = 0.0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    dot += static_cast<double>(a[i]) * static_cast<double>(b[i]);
    na += static_cast<double>(a[i]) * static_cast<double>(a[i]);
    nb += static_cast<double>(b[i]) * static_cast<double>(b[i]);
  }
  if (na <= 0.0 || nb <= 0.0) return 0.0;
  return dot / std::sqrt(na * nb);
}

}  // namespace

CT_TEST("tier2.ml.blink_artifact_discovery_and_persisted_vector_parity", "tier2",
        "T4",
        "an installed blink artifact is discovered from the home alone, and the"
        " persisted key_vec of every sample script equals the reference vector"
        " at cosine >= 0.9999",
        {
          const ct::fs::path home = ctx.make_home("blink_persisted");
          ct::ml_install_blink_model(ctx, home);
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};

          // One memory per script family: Latin with diacritics, Hangul, Han,
          // Arabic and Cyrillic. Their keys are whole corpus texts, so the
          // golden vector already exists for each of them.
          const ct::json::Value goldens =
              ct::json::parse(ct::read_file(ct::path_from_utf8(CT_FIXTURE_DIR) /
                                            "multilingual" / "goldens_vectors.json"));
          const ct::json::Value ids =
              ct::json::parse(ct::read_file(ct::path_from_utf8(CT_FIXTURE_DIR) /
                                            "multilingual" / "goldens_token_ids.json"));
          for (const char* label : {"mem:ml.en.1:key", "mem:ml.ko.2:key",
                                    "mem:ml.zh.3:key", "mem:ml.ar.4:key",
                                    "mem:ml.ru.5:key"}) {
            const std::string text = ids.at("texts").at(label).at("text").as_string();
            const Value recorded = ctx.ingest("context", text, "blink parity body",
                                              {"--polarity", "1.0"}, env);
            CT_EQ(recorded.at("status").as_string(), std::string("ingested"));
            const std::vector<float> stored = key_vector_of(home, text);
            CT_EQ(stored.size(), std::size_t(256));
            const Value& reference = goldens.at("vectors").at(label);
            std::vector<float> expected;
            expected.reserve(reference.size());
            for (std::size_t i = 0; i < reference.size(); ++i) {
              expected.push_back(static_cast<float>(reference[i].as_number()));
            }
            const double similarity = cosine(stored, expected);
            ctx.report(std::string("ml.blink ") + label + " cosine " +
                       ct::fmt_num(similarity, 7));
            if (similarity < 0.9999) {
              CT_FAIL(std::string("persisted vector differs for ") + label +
                      ": cosine " + ct::fmt_num(similarity, 7));
            }
          }
        })
