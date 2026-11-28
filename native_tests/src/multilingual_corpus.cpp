// Loader and shared drivers for the frozen multilingual corpus.
#include "multilingual_corpus.hpp"

#include <cstdlib>

#ifndef CT_FIXTURE_DIR
#error "CT_FIXTURE_DIR must point at native_tests/fixtures"
#endif

namespace ct {

namespace {

using json::Value;

std::string fixture_path(const char* rel) {
  return path_to_utf8(path_from_utf8(CT_FIXTURE_DIR) / "multilingual" / rel);
}

Value load_fixture_json(const char* rel) {
  const std::string text = read_file(path_from_utf8(fixture_path(rel)));
  return json::parse(text);
}

std::string sfield(const Value& v, const char* k) {
  return v.has(k) ? v.at(k).as_string() : std::string();
}

}  // namespace

const MlMemory* MlCorpus::by_id(const std::string& id) const {
  for (const auto& m : memories) {
    if (m.id == id) return &m;
  }
  return nullptr;
}

std::vector<const MlMemory*> MlCorpus::of_lang(const std::string& lang) const {
  std::vector<const MlMemory*> out;
  for (const auto& m : memories) {
    if (m.lang == lang) out.push_back(&m);
  }
  return out;
}

MlCorpus load_ml_corpus() {
  const Value root = load_fixture_json("corpus.json");
  MlCorpus c;
  for (const auto& m : root.at("memories").items()) {
    MlMemory mem;
    mem.id = sfield(m, "id");
    mem.lang = sfield(m, "lang");
    mem.register_name = sfield(m, "register");
    mem.polarity = m.at("polarity").as_number();
    mem.key = sfield(m, "key");
    mem.value = sfield(m, "value");
    mem.exact = sfield(m, "exact");
    mem.paraphrase = sfield(m, "paraphrase");
    mem.cross_query = sfield(m.at("cross"), "query");
    mem.cross_lang = sfield(m.at("cross"), "query_lang");
    c.memories.push_back(std::move(mem));
  }
  for (const auto& e : root.at("edge_cases").items()) {
    MlEdge edge;
    edge.name = sfield(e, "name");
    edge.note = sfield(e, "note");
    edge.register_name = sfield(e, "register");
    edge.polarity = e.at("polarity").as_number();
    edge.key = sfield(e, "key");
    edge.value = sfield(e, "value");
    for (const auto& q : e.at("match").items()) edge.match.push_back(q.as_string());
    for (const auto& q : e.at("forbid").items()) edge.forbid.push_back(q.as_string());
    c.edges.push_back(std::move(edge));
  }
  for (const auto& u : root.at("unrelated").items()) {
    c.unrelated.push_back(MlUnrelated{sfield(u, "query"), sfield(u, "lang")});
  }
  // "mixed" is an array of winner fixtures; the corpus freezes exactly one.
  for (const auto& mx : root.at("mixed").items()) {
    c.mixed.name = sfield(mx, "name");
    c.mixed.query = sfield(mx, "query");
    c.mixed.expect_key = sfield(mx, "expect_key");
    c.mixed.control_query = sfield(mx, "control_query");
    c.mixed.control_expect_key = sfield(mx, "control_expect_key");
    c.mixed.memories.clear();
    for (const auto& mm : mx.at("memories").items()) {
      MlMixedMem mem;
      mem.register_name = sfield(mm, "register");
      mem.polarity = mm.at("polarity").as_number();
      mem.key = sfield(mm, "key");
      mem.value = sfield(mm, "value");
      c.mixed.memories.push_back(std::move(mem));
    }
  }
  return c;
}

void ml_seed_all(Context& ctx, const MlCorpus& corpus, EnvList env) {
  std::vector<Value> reqs;
  int id = 1;
  for (const auto& m : corpus.memories) {
    Value args = Value::object();
    args.set("key", Value::string(m.key));
    args.set("value", Value::string(m.value));
    args.set("register", Value::string(m.register_name));
    args.set("polarity", Value::number(m.polarity));
    Value params = Value::object();
    params.set("name", Value::string("crow_ingest"));
    params.set("arguments", std::move(args));
    reqs.push_back(mcp_request(id++, "tools/call", std::move(params)));
  }
  McpResult r = mcp_roundtrip(ctx, reqs, std::move(env));
  if (r.exit_code != 0) {
    CT_FAIL("corpus seed session failed: exit " + std::to_string(r.exit_code) +
            " stderr=" + r.stderr_tail);
  }
  int parsed = 0;
  for (int i = 1; i < id; ++i) {
    const Value& tool = mcp_by_id(r, i).at("result");
    if (tool.has("isError") && tool.at("isError").as_bool()) {
      CT_FAIL("corpus seed ingest " + std::to_string(i) + " reported isError");
    }
    Value payload = json::parse(tool.at("content")[0].at("text").as_string());
    const std::string status = payload.at("status").as_string();
    if (status != "ingested") {
      CT_FAIL("corpus seed ingest " + std::to_string(i) + " status=" + status);
    }
    ++parsed;
  }
  if (parsed != static_cast<int>(corpus.memories.size())) {
    CT_FAIL("corpus seed: unexpected response count");
  }
}

json::Value ml_recall(Context& ctx, const std::string& query, int top_k,
                      EnvList env) {
  return ctx.crow_json({"recall", "--query", query, "--top-k",
                        std::to_string(top_k), "--no-stats"},
                       std::move(env));
}

int ml_rank_of(const json::Value& hits, const std::string& key) {
  if (!hits.is_array()) return -1;
  for (std::size_t i = 0; i < hits.size(); ++i) {
    if (hits[i].has("key") && hits[i].at("key").is_string() &&
        hits[i].at("key").as_string() == key) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

bool ml_strict_utf8(std::string_view s) {
  std::size_t i = 0;
  while (i < s.size()) {
    const auto b = static_cast<unsigned char>(s[i]);
    std::size_t need = 0;
    unsigned cp = 0;
    if (b < 0x80) {
      ++i;
      continue;
    }
    if ((b & 0xE0) == 0xC0) {
      need = 1;
      cp = b & 0x1Fu;
    } else if ((b & 0xF0) == 0xE0) {
      need = 2;
      cp = b & 0x0Fu;
    } else if ((b & 0xF8) == 0xF0) {
      need = 3;
      cp = b & 0x07u;
    } else {
      return false;  // continuation or 5/6-byte form
    }
    if (i + need >= s.size()) return false;  // truncated sequence
    for (std::size_t k = 1; k <= need; ++k) {
      const auto c = static_cast<unsigned char>(s[i + k]);
      if ((c & 0xC0) != 0x80) return false;
      cp = (cp << 6) | (c & 0x3Fu);
    }
    // overlong / surrogate / out-of-range
    if (need == 1 && cp < 0x80) return false;
    if (need == 2 && cp < 0x800) return false;
    if (need == 3 && cp < 0x10000) return false;
    if (cp >= 0xD800 && cp <= 0xDFFF) return false;
    if (cp > 0x10FFFF) return false;
    if (cp == 0xFFFD) return false;  // replacement char never appears
    i += need + 1;
  }
  return true;
}

fs::path ml_blink_model_dir() {
  if (const char* env = std::getenv("CROW_TEST_BLINK_MODEL_DIR")) {
    if (*env != '\0') return path_from_utf8(env);
  }
  const fs::path repo = path_from_utf8(CT_FIXTURE_DIR) / ".." / "..";
  const fs::path candidate = repo / "models" / "blink-multilingual-64M";
  std::error_code ec;
  if (fs::exists(candidate, ec)) return candidate;
  return fs::path();
}

void ml_install_blink_model(Context& ctx, const fs::path& home) {
  const fs::path src = ml_blink_model_dir();
  if (src.empty()) {
    CT_FAIL("missing blink artifact: set CROW_TEST_BLINK_MODEL_DIR or place "
            "the hash-pinned blink-multilingual-64M artifacts in "
            "models/blink-multilingual-64M");
  }
  const fs::path out = home / "models" / "blink-multilingual-64M";
  fs::create_directories(out);
  std::size_t linked = 0;
  for (const fs::path& in : walk_files(src)) {
    const fs::path dst = out / in.lexically_relative(src);
    fs::create_directories(dst.parent_path());
    std::error_code error;
    // Copy-once: the 256 MB tensor is hash-pinned and read-only, so every
    // test hardlinks it instead of moving 256 MB per case. Only a hardlink
    // failure (e.g. a cross-volume CROW_TEST_BLINK_MODEL_DIR) falls back to
    // a byte copy.
    if (in.filename() == "model.safetensors") {
      fs::create_hard_link(in, dst, error);
      if (!error) {
        ++linked;
        continue;
      }
    }
    write_file(dst, read_file(in));
  }
  ctx.report("ml.blink artifact installed at " + path_to_utf8(out) +
             " (hardlinked tensor: " + std::to_string(linked) + ")");
}

}  // namespace ct
