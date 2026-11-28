// Shared frozen corpus for the multilingual T0 units (fixtures/multilingual/).
//
// The corpus is the single source of truth for the 15-language x 5-memory bank,
// the exact/paraphrase/cross/unrelated expected pairs, the named normalization
// edge cases and the mixed-query winner fixture. It is also the input of the
// independent reference golden generation (generate_goldens.py), so tests and
// goldens can never drift apart. Black-box only: this module drives the real
// binary through the harness and reads fixture JSON through the suite reader.
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "harness.hpp"

namespace ct {

struct MlMemory {
  std::string id;        // e.g. "ml.en.3"
  std::string lang;      // e.g. "en"
  std::string register_name;
  double polarity = 1.0;
  std::string key;
  std::string value;
  std::string exact;       // exact same-word query, expected top-1
  std::string paraphrase;  // zero-overlap same-language query, expected top-3
  std::string cross_query; // zero-overlap cross-language query, expected top-3
  std::string cross_lang;
};

struct MlEdge {
  std::string name;
  std::string note;
  std::string register_name;
  double polarity = 1.0;
  std::string key;
  std::string value;
  std::vector<std::string> match;   // must retrieve the memory
  std::vector<std::string> forbid;  // must never retrieve it
};

struct MlUnrelated {
  std::string query;
  std::string lang;
};

struct MlMixedMem {
  std::string register_name;
  double polarity = 1.0;
  std::string key;
  std::string value;
};

struct MlMixed {
  std::string name;
  std::string query;
  std::string expect_key;
  std::string control_query;
  std::string control_expect_key;
  std::vector<MlMixedMem> memories;
};

struct MlCorpus {
  std::vector<MlMemory> memories;
  std::vector<MlEdge> edges;
  std::vector<MlUnrelated> unrelated;
  MlMixed mixed;

  const MlMemory* by_id(const std::string& id) const;
  std::vector<const MlMemory*> of_lang(const std::string& lang) const;
};

// Parses fixtures/multilingual/corpus.json (CT_FIXTURE_DIR).
MlCorpus load_ml_corpus();

// Ingests every memory through ONE `crow serve-stdio` session (75 crow_ingest
// calls) and asserts every response is "ingested".
void ml_seed_all(Context& ctx, const MlCorpus& corpus, EnvList env = {});

// `recall --query <q> --top-k <k> --no-stats` -> parsed hint array.
json::Value ml_recall(Context& ctx, const std::string& query, int top_k,
                      EnvList env = {});

// 0-based rank of the row whose "key" equals `key`, -1 when absent.
int ml_rank_of(const json::Value& hits, const std::string& key);

// Strict UTF-8: rejects overlong forms, surrogates, >U+10FFFF, truncated
// sequences and U+FFFD anywhere.
bool ml_strict_utf8(std::string_view s);

// Where the pinned blink artifacts live: CROW_TEST_BLINK_MODEL_DIR when set,
// else <repo>/models/blink-multilingual-64M (repo root = CT_FIXTURE_DIR/../..).
// Empty when neither exists; callers fail with a loud "missing fixture" error.
fs::path ml_blink_model_dir();

// Installs the pinned blink artifact into <home>/models/blink-multilingual-64M:
// the 256 MB tensor is hardlinked and the small derived files copied, so a
// test home is a real installed artifact (not a redirect) and no test moves
// 256 MB of pinned bytes.
void ml_install_blink_model(Context& ctx, const fs::path& home);

}  // namespace ct
