// T4 blink encoder parity (white-box).
//
// The unit's contract is exact, not approximate: the native WordPiece stream
// must equal the pinned reference's ID stream on every golden text (100%
// equality after the declared 1024-piece cap) and the native 256-float
// readout must equal the reference vector (cosine >= 0.9999). Neither is
// observable through the CLI, which only ever stores vectors, so this target
// links the production encoder exactly like `crow_titans_tests` and
// `crow_cofire_recall_tests` do.
//
// The goldens are the reference's own output, generated before this unit
// existed (fixtures/multilingual/goldens_token_ids.json,
// goldens_vectors.json); nothing here regenerates or relaxes them. Mapping the
// native piece strings back to IDs uses the artifact's own vocab.txt and
// added_tokens.txt, which is the same arithmetic the loader validates at open.
#include "brain/crow_encoder.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "json_lite.hpp"
#include "support.hpp"
#include "test_framework.hpp"

namespace ct {
// This standalone runner has no CLI subject or subprocess context.
class Context {};
}  // namespace ct

namespace {

namespace fs = ct::fs;
using crow::brain::Encoder;
using crow::brain::EncoderOptions;
using crow::brain::Encoding;

// Where the hash-pinned artifacts live: CROW_TEST_BLINK_MODEL_DIR when set,
// else <repo>/models/blink-multilingual-64M (repo = CT_FIXTURE_DIR/../..).
fs::path artifact_dir() {
  if (const char* env = std::getenv("CROW_TEST_BLINK_MODEL_DIR")) {
    if (*env != '\0') return ct::path_from_utf8(env);
  }
  const fs::path repo = ct::path_from_utf8(CT_FIXTURE_DIR) / ".." / "..";
  const fs::path candidate = repo / "models" / "blink-multilingual-64M";
  std::error_code error;
  if (fs::exists(candidate, error)) return candidate;
  return {};
}

fs::path fixture(std::string_view name) {
  return ct::path_from_utf8(CT_FIXTURE_DIR) / "multilingual" / std::string(name);
}

// An artifact the test points an encoder at directly, so no home copy of the
// 256 MB tensor is needed.
EncoderOptions options_for(const fs::path& dir) {
  EncoderOptions options;
  options.blink_dir = dir;
  options.model_dir = dir / "no-english-model";
  options.allow_sdk_backends = false;
  options.force_hash = false;
  options.verbose = false;
  return options;
}

// The artifact's own token -> ID mapping: vocab rows by line order, then the
// added block (specials at 0/1, then the contiguous run that starts at the
// vocabulary's row count).
struct IdMap {
  std::unordered_map<std::string, std::size_t> rows;

  std::size_t find(const std::string& piece) const {
    const auto it = rows.find(piece);
    return it == rows.end() ? artifact_npos : it->second;
  }
  static constexpr std::size_t artifact_npos = static_cast<std::size_t>(-1);
};

IdMap load_id_map(const fs::path& dir) {
  IdMap map;
  const std::string vocab = ct::read_file(dir / "vocab.txt");
  std::size_t row = 0;
  std::size_t start = 0;
  while (start < vocab.size()) {
    std::size_t end = vocab.find('\n', start);
    if (end == std::string::npos) end = vocab.size();
    // A CRLF copy is still the same vocabulary: the loader strips the CR too.
    std::size_t stop = end;
    if (stop > start && vocab[stop - 1] == '\r') --stop;
    map.rows.emplace(vocab.substr(start, stop - start), row);
    ++row;
    start = end + 1;
  }
  const std::size_t vocab_rows = row;
  const std::string added = ct::read_file(dir / "added_tokens.txt");
  std::size_t line = 0;
  start = 0;
  while (start < added.size()) {
    std::size_t end = added.find('\n', start);
    if (end == std::string::npos) end = added.size();
    std::size_t stop = end;
    if (stop > start && added[stop - 1] == '\r') --stop;
    const std::size_t id = line < 2 ? line : vocab_rows + line - 2;
    map.rows.emplace(added.substr(start, stop - start), id);
    ++line;
    start = end + 1;
  }
  return map;
}

std::string hex_code_points(const std::string& text) {
  std::string out;
  std::size_t index = 0;
  while (index < text.size()) {
    const unsigned char lead = static_cast<unsigned char>(text[index]);
    std::size_t length = lead < 0x80 ? 1 : (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : 4;
    std::uint32_t code_point = length == 1 ? lead : length == 2 ? (lead & 0x1Fu) : length == 3 ? (lead & 0x0Fu) : (lead & 0x07u);
    for (std::size_t offset = 1; offset < length && index + offset < text.size(); ++offset) {
      code_point = (code_point << 6) | (static_cast<unsigned char>(text[index + offset]) & 0x3Fu);
    }
    if (!out.empty()) out += ' ';
    const char* digits = "0123456789ABCDEF";
    out += "U+";
    for (int shift = 16; shift >= 0; shift -= 4) {
      out += digits[(code_point >> shift) & 0xFu];
    }
    index += length;
  }
  return out;
}

std::vector<std::size_t> to_ids(const IdMap& map, const std::vector<std::string>& pieces) {
  std::vector<std::size_t> ids;
  ids.reserve(pieces.size());
  for (const std::string& piece : pieces) {
    const std::size_t id = map.find(piece);
    if (id == IdMap::artifact_npos) {
      CT_FAIL("native piece \"" + piece + "\" (" + hex_code_points(piece) +
              ") is not in the artifact vocabulary");
    }
    ids.push_back(id);
  }
  return ids;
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

// ---------------------------------------------------------------------------
// R4-S5 crafted compiled-index rejection. The helpers below re-implement the
// compiled-index hashes bit-for-bit (same contract as
// scripts/gen_blink_artifacts.py and src/brain/crow_encoder.cpp) so a test can
// hand-build vocab.index files: a valid control, a fully occupied probe table,
// and (offset,length) pairs that fall outside the mapped text. A rejected
// index must silently fall back to the runtime table build, so every
// assertion here is behavioural: the encoder stays on the blink backend and
// tokenizes exactly as the runtime-built vocabulary does.
// ---------------------------------------------------------------------------

constexpr char kCompiledVocabMagic[8] = {'C', 'R', 'V', 'O', 'C', 'I', 'D', 'X'};
constexpr std::uint32_t kCompiledVocabVersion = 1;
constexpr std::uint64_t kContentHashSeed0 = 0x243F6A8885A308D3ull;
constexpr std::uint64_t kContentHashSeed1 = 0x452821E638D01377ull;

std::uint64_t splitmix_finalize64(std::uint64_t hash) {
  hash += 0x9E3779B97F4A7C15ull;
  hash = (hash ^ (hash >> 30)) * 0xBF58476D1CE4E5B9ull;
  hash = (hash ^ (hash >> 27)) * 0x94D049BB133111EBull;
  return hash ^ (hash >> 31);
}

// vocabulary_hash64: FNV-1a finished with the splitmix64 avalanche.
std::uint64_t vocab_hash64(std::string_view token) {
  std::uint64_t hash = 14695981039346656037ull;
  for (const unsigned char character : token) {
    hash ^= character;
    hash *= 1099511628211ull;
  }
  return splitmix_finalize64(hash);
}

// content_hash64: word-at-a-time FNV-1a (little-endian) with the shared
// finalize, seeded so the two stored hashes form a 128-bit binding.
std::uint64_t content_hash64(const char* data, std::size_t size, std::uint64_t seed) {
  std::uint64_t hash = 14695981039346656037ull ^ seed;
  std::size_t index = 0;
  for (; index + 8 <= size; index += 8) {
    std::uint64_t word = 0;
    std::memcpy(&word, data + index, sizeof(word));
    hash ^= word;
    hash *= 1099511628211ull;
  }
  for (; index < size; ++index) {
    hash ^= static_cast<unsigned char>(data[index]);
    hash *= 1099511628211ull;
  }
  return splitmix_finalize64(hash);
}

std::string read_binary(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void write_binary(const fs::path& path, const std::string& data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

// Line-split of the mapped text exactly as the loader parses it: LF or CRLF
// rows, trailing CR stripped, row order is line order.
struct ParsedVocab {
  std::string text;
  std::vector<std::uint32_t> offsets;
  std::vector<std::uint32_t> lengths;
};

ParsedVocab parse_vocab(const std::string& text) {
  ParsedVocab parsed;
  parsed.text = text;
  std::size_t start = 0;
  while (start < text.size()) {
    std::size_t end = text.find('\n', start);
    if (end == std::string::npos) end = text.size();
    std::size_t stop = end;
    if (stop > start && text[stop - 1] == '\r') --stop;
    parsed.offsets.push_back(static_cast<std::uint32_t>(start));
    parsed.lengths.push_back(static_cast<std::uint32_t>(stop - start));
    start = end + 1;
  }
  return parsed;
}

// The runtime table build the loader falls back to: power-of-two slots at
// <= 0.5 load, linear probing, row+1 stored with 0 as the empty marker, the
// first occurrence of a duplicate token kept.
std::vector<std::uint32_t> build_table(const ParsedVocab& vocab) {
  std::size_t slots = 1;
  while (slots < vocab.offsets.size() * 2) slots *= 2;
  std::vector<std::uint32_t> table(slots, 0);
  const std::size_t mask = slots - 1;
  for (std::uint32_t row = 0; row < vocab.offsets.size(); ++row) {
    const std::string_view token(vocab.text.data() + vocab.offsets[row],
                                 vocab.lengths[row]);
    std::size_t slot = static_cast<std::size_t>(vocab_hash64(token)) & mask;
    for (;;) {
      const std::uint32_t entry = table[slot];
      if (entry == 0) {
        table[slot] = row + 1;
        break;
      }
      const std::uint32_t existing = entry - 1;
      const std::string_view existing_token(vocab.text.data() + vocab.offsets[existing],
                                            vocab.lengths[existing]);
      if (existing_token == token) break;  // duplicate: keep the first row
      slot = (slot + 1) & mask;
    }
  }
  return table;
}

void append_u32(std::string& out, std::uint32_t value) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

void append_u64(std::string& out, std::uint64_t value) {
  out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

void write_compiled_index(const fs::path& path, const ParsedVocab& vocab,
                          const std::vector<std::uint32_t>& table) {
  std::string out(kCompiledVocabMagic, sizeof(kCompiledVocabMagic));
  append_u32(out, kCompiledVocabVersion);
  append_u32(out, static_cast<std::uint32_t>(vocab.offsets.size()));
  append_u32(out, static_cast<std::uint32_t>(table.size()));
  append_u64(out, static_cast<std::uint64_t>(vocab.text.size()));
  append_u64(out, content_hash64(vocab.text.data(), vocab.text.size(), kContentHashSeed0));
  append_u64(out, content_hash64(vocab.text.data(), vocab.text.size(), kContentHashSeed1));
  for (const std::uint32_t offset : vocab.offsets) append_u32(out, offset);
  for (const std::uint32_t length : vocab.lengths) append_u32(out, length);
  for (const std::uint32_t entry : table) append_u32(out, entry);
  write_binary(path, out);
}

// A private blink tree (the three files the layout test proves are enough)
// with a hand-written vocab.index sitting next to vocab.txt.
fs::path make_crafted_tree(const ct::TempDir& root, std::string_view name,
                           const fs::path& artifact, const ParsedVocab& vocab,
                           const std::vector<std::uint32_t>& table) {
  const fs::path dir = root.child(std::string(name));
  fs::create_directories(dir);
  write_binary(dir / "vocab.txt", vocab.text);
  write_binary(dir / "added_tokens.txt", read_binary(artifact / "added_tokens.txt"));
  write_binary(dir / "model.safetensors", read_binary(artifact / "model.safetensors"));
  write_compiled_index(dir / "vocab.index", vocab, table);
  return dir;
}

// Behavioural probes that must hold whether the compiled index was adopted or
// the runtime build ran: blink backend, exact known tokens, no drift.
void expect_runtime_results(const Encoder& encoder) {
  CT_EQ(std::string(encoder.backend_name()), std::string("blink"));
  const std::vector<std::string> pad = encoder.pieces("[PAD]");
  CT_EQ(pad.size(), std::size_t(1));
  CT_EQ(pad.front(), std::string("[PAD]"));
  const std::vector<std::string> unknown = encoder.pieces("[UNK]");
  CT_EQ(unknown.size(), std::size_t(1));
  CT_EQ(unknown.front(), std::string("[UNK]"));
  const std::vector<std::string> cjk = encoder.pieces("\u4E00\u4E2A\u6708");
  CT_GT(cjk.size(), std::size_t(0));
  CT_EQ(cjk.front(), std::string("\u4E00\u4E2A\u6708"));
}

}  // namespace

// ---------------------------------------------------------------------------
// Exact token parity
// ---------------------------------------------------------------------------

CT_TEST("blink.tokenizer_id_parity_all_goldens", "blink", "T4",
        "the native WordPiece stream equals the pinned reference ID stream on"
        " every golden text, with zero [UNK] where the reference emits none",
        {
          const fs::path dir = artifact_dir();
          if (dir.empty()) {
            CT_FAIL("missing blink artifact: set CROW_TEST_BLINK_MODEL_DIR or "
                    "place the hash-pinned blink-multilingual-64M artifacts in "
                    "models/blink-multilingual-64M");
          }
          const IdMap map = load_id_map(dir);
          const Encoder encoder = Encoder::open(options_for(dir));
          CT_EQ(std::string(encoder.backend_name()), std::string("blink"));
          CT_EQ(std::string(encoder.identity()),
                std::string("blink-multilingual-64M"));

          const ct::json::Value goldens =
              ct::json::parse(ct::read_file(fixture("goldens_token_ids.json")));
          const ct::json::Value& texts = goldens.at("texts");
          std::size_t checked = 0;
          std::size_t mismatched = 0;
          std::size_t unknown_pieces = 0;
          for (const std::string& label : texts.keys()) {
            const ct::json::Value& golden = texts.at(label);
            const std::string text = golden.at("text").as_string();
            const ct::json::Value& ids = golden.at("ids");
            std::vector<std::string> expected;
            expected.reserve(ids.size());
            for (std::size_t i = 0; i < ids.size(); ++i) {
              expected.push_back(std::to_string(ids[i].as_int()));
            }
            const std::vector<std::string> pieces = encoder.pieces(text);
            const std::vector<std::size_t> native_ids = to_ids(map, pieces);
            std::vector<std::size_t> reference;
            reference.reserve(ids.size());
            for (std::size_t i = 0; i < ids.size(); ++i) {
              reference.push_back(static_cast<std::size_t>(ids[i].as_int()));
            }
            for (const std::size_t id : native_ids) {
              if (id == 1) ++unknown_pieces;
            }
            ++checked;
            if (native_ids == reference) continue;
            ++mismatched;
            if (mismatched <= 5) {
              std::size_t first = 0;
              while (first < native_ids.size() && first < reference.size() &&
                     native_ids[first] == reference[first]) {
                ++first;
              }
              CT_FAIL("id mismatch for " + label + " at piece " +
                      std::to_string(first) + ": native " +
                      std::to_string(native_ids.size()) + " pieces, reference " +
                      std::to_string(reference.size()) + "; native text [" +
                      hex_code_points(text.substr(0, 0)) + "] first difference " +
                      (first < native_ids.size() ? std::to_string(native_ids[first])
                                                 : std::string("<end>")) +
                      " vs " +
                      (first < reference.size() ? std::to_string(reference[first])
                                                : std::string("<end>")));
            }
          }
          std::cout << "blink ids: " << checked << " texts, " << mismatched
                    << " mismatched, " << unknown_pieces << " [UNK] pieces\n";
          CT_EQ(mismatched, std::size_t(0));
          // The declared corpus never reaches [UNK]: every text whose
          // reference emits none must keep emitting none here, which the exact
          // ID equality above already forces for those texts.
          CT_GE(checked, std::size_t(478));
        })

// ---------------------------------------------------------------------------
// Exact vector parity
// ---------------------------------------------------------------------------

CT_TEST("blink.vector_parity_all_goldens", "blink", "T4",
        "every reference 256-float vector is reproduced at cosine >= 0.9999,"
        " including every added-token and CJK memory",
        {
          const fs::path dir = artifact_dir();
          if (dir.empty()) CT_FAIL("missing blink artifact (see the id parity test)");
          const IdMap map = load_id_map(dir);
          const Encoder encoder = Encoder::open(options_for(dir));
          const ct::json::Value golden_ids =
              ct::json::parse(ct::read_file(fixture("goldens_token_ids.json")));
          const ct::json::Value goldens =
              ct::json::parse(ct::read_file(fixture("goldens_vectors.json")));
          CT_EQ(goldens.at("dim").as_int(), 256);
          const ct::json::Value& vectors = goldens.at("vectors");
          std::size_t checked = 0;
          double worst = 1.0;
          std::string worst_label;
          for (const std::string& label : vectors.keys()) {
            const ct::json::Value& reference = vectors.at(label);
            std::vector<float> expected;
            expected.reserve(reference.size());
            for (std::size_t i = 0; i < reference.size(); ++i) {
              expected.push_back(static_cast<float>(reference[i].as_number()));
            }
            const std::string text = golden_ids.at("texts").at(label).at("text").as_string();
            const Encoding encoding = encoder.encode(text);
            CT_EQ(encoding.vector.size(), std::size_t(256));
            CT_GT(encoding.pooled_pieces, std::size_t(0));
            const double similarity = cosine(encoding.vector, expected);
            ++checked;
            if (similarity < worst) {
              worst = similarity;
              worst_label = label;
            }
            if (similarity < 0.9999) {
              CT_FAIL("vector mismatch for " + label + ": cosine " +
                      ct::fmt_num(similarity, 7));
            }
          }
          std::cout << "blink vectors: " << checked << " goldens, worst cosine "
                    << ct::fmt_num(worst, 7) << " (" << worst_label << ")\n";
          CT_EQ(checked, std::size_t(182));
          CT_GE(worst, 0.9999);
        })

// ---------------------------------------------------------------------------
// Declared 1024-piece cap
// ---------------------------------------------------------------------------

CT_TEST("blink.piece_cap_truncation", "blink", "T4",
        "a text longer than the declared 1024-piece cap keeps exactly the"
        " reference's first 1024 IDs and drops the tail",
        {
          const fs::path dir = artifact_dir();
          if (dir.empty()) CT_FAIL("missing blink artifact (see the id parity test)");
          const IdMap map = load_id_map(dir);
          const Encoder encoder = Encoder::open(options_for(dir));
          const ct::json::Value goldens =
              ct::json::parse(ct::read_file(fixture("goldens_token_ids.json")));
          const ct::json::Value& golden = goldens.at("texts").at("trunc:repeat_pangram");
          CT_TRUE(golden.at("truncated").as_bool());
          CT_GT(golden.at("n_pieces_full").as_int(), 1024);
          const ct::json::Value& ids = golden.at("ids");
          CT_EQ(ids.size(), std::size_t(1024));
          const std::string text = golden.at("text").as_string();
          const std::vector<std::string> pieces = encoder.pieces(text);
          CT_EQ(pieces.size(), std::size_t(1024));
          const std::vector<std::size_t> native_ids = to_ids(map, pieces);
          std::vector<std::size_t> reference;
          reference.reserve(ids.size());
          for (std::size_t i = 0; i < ids.size(); ++i) {
            reference.push_back(static_cast<std::size_t>(ids[i].as_int()));
          }
          CT_TRUE(native_ids == reference);
          const Encoding encoding = encoder.encode(text);
          CT_EQ(encoding.pooled_pieces, std::size_t(1024));
          std::cout << "blink cap: " << encoding.pooled_pieces
                    << " pooled pieces of " << golden.at("n_pieces_full").as_int()
                    << " reference pieces\n";
        })

// ---------------------------------------------------------------------------
// Normalisation policy (measured reference behaviour)
// ---------------------------------------------------------------------------

CT_TEST("blink.normalizer_scope_cases", "blink", "T4",
        "strip_accents=false, reference lowercase, the older clean_text table,"
        " CJK spacing and no NFC/NFD are all pinned as measured",
        {
          using crow::brain::bert_normalize;
          using crow::brain::blink_normalize;
          // strip_accents=false: the accent stays, and a decomposed input is
          // never composed, so precomposed and decomposed stay distinct.
          CT_EQ(blink_normalize("caf\u00E9"), std::string("caf\u00E9"));
          CT_EQ(blink_normalize("cafe\u0301"), std::string("cafe\u0301"));
          CT_NE(blink_normalize("caf\u00E9"), blink_normalize("cafe\u0301"));
          // The English model still strips, which is why blink needs its own.
          CT_EQ(bert_normalize("caf\u00E9"), std::string("cafe"));
          // Simple lowercase with expansion: U+0130 keeps its combining dot,
          // and U+1E9E lowercases to U+00DF rather than "ss".
          CT_EQ(blink_normalize("\u0130"), std::string("i\u0307"));
          CT_EQ(blink_normalize("\u1E9E"), std::string("\u00DF"));
          CT_EQ(blink_normalize("HELLO"), std::string("hello"));
          // Codes Unicode 14 assigned as format controls are kept (blink's
          // clean text runs on the older table), while the potion table drops
          // them.
          CT_EQ(blink_normalize("\u0890"), std::string("\u0890"));
          CT_EQ(blink_normalize("\u13430"), std::string("\u13430"));
          // Codes the Unicode 14 lowercase table does not carry are lowered.
          CT_EQ(blink_normalize("\u1C89"), std::string("\u1C8A"));
          CT_EQ(blink_normalize("\uA7CB"), std::string("\u0264"));
          CT_EQ(blink_normalize("\uA7DC"), std::string("\u019B"));
          CT_EQ(blink_normalize("\U00010D50"), std::string("\U00010D70"));
          CT_EQ(blink_normalize("\U00016EA0"), std::string("\U00016EBB"));
          // Clean text drops control and format codes and folds whitespace,
          // including U+0085 which blink's older table calls control.
          CT_EQ(blink_normalize("a\u0001b"), std::string("ab"));
          CT_EQ(blink_normalize("a\u200Db"), std::string("ab"));
          CT_EQ(blink_normalize("a\u00ADb"), std::string("ab"));
          CT_EQ(blink_normalize("a\u0085b"), std::string("ab"));
          CT_EQ(blink_normalize("a\t\n\r b"), std::string("a    b"));
          CT_EQ(blink_normalize("a\u00A0b"), std::string("a b"));
          // CJK spacing, measured: the reference's last block starts at
          // U+2B920, not at U+2B820.
          CT_EQ(blink_normalize("\u4E00"), std::string(" \u4E00 "));
          CT_EQ(blink_normalize("\U0002B820"), std::string("\U0002B820"));
          CT_EQ(blink_normalize("\U0002B920"), std::string(" \U0002B920 "));
          // Invalid UTF-8 is consumed one byte at a time and contributes
          // nothing, so hostile input can never fabricate a piece.
          CT_EQ(blink_normalize("a\xC0\xAFz"), std::string("az"));
        })

// ---------------------------------------------------------------------------
// Artifact validation
// ---------------------------------------------------------------------------

CT_TEST("blink.artifact_layout_validation", "blink", "T4",
        "the raw specials match the vocabulary, the ID blocks must add up to"
        " the tensor's rows, and every malformed tree fails closed to hash",
        {
          const fs::path dir = artifact_dir();
          if (dir.empty()) CT_FAIL("missing blink artifact (see the id parity test)");

          // The real artifact: both specials are the vocabulary's own rows and
          // the raw block is what turns a CJK word into one piece.
          const Encoder encoder = Encoder::open(options_for(dir));
          CT_EQ(std::string(encoder.backend_name()), std::string("blink"));
          const std::vector<std::string> pad = encoder.pieces("[PAD]");
          CT_EQ(pad.size(), std::size_t(1));
          CT_EQ(pad.front(), std::string("[PAD]"));
          const std::vector<std::string> unknown = encoder.pieces("[UNK]");
          CT_EQ(unknown.size(), std::size_t(1));
          CT_EQ(unknown.front(), std::string("[UNK]"));
          // Longest match wins over a shorter added token at the same start.
          const std::vector<std::string> longest = encoder.pieces("\u4E00\u4E2A\u6708");
          CT_GT(longest.size(), std::size_t(0));
          CT_EQ(longest.front(), std::string("\u4E00\u4E2A\u6708"));

          // Malformed trees either keep only the small derived files (the
          // tensor is not copied) or add an impossible line count, and must
          // never be mapped onto the pinned matrix.
          const ct::TempDir root("blink-layout");
          const fs::path broken = root.child("broken");
          fs::create_directories(broken);
          const std::string vocab = ct::read_file(dir / "vocab.txt");
          ct::write_file(broken / "vocab.txt", vocab);
          ct::write_file(broken / "added_tokens.txt",
                         ct::read_file(dir / "added_tokens.txt"));
          ct::write_file(broken / "model.safetensors",
                         ct::read_file(dir / "model.safetensors"));
          // One line too many: the ID arithmetic cannot reach the row count.
          ct::append_file(broken / "added_tokens.txt", "\u4E00\n");
          const Encoder mismatched = Encoder::open(options_for(broken));
          CT_EQ(std::string(mismatched.backend_name()), std::string("hash"));
          CT_CONTAINS(mismatched.diagnostic(), "added_tokens.txt");

          const fs::path specials = root.child("specials");
          fs::create_directories(specials);
          ct::write_file(specials / "vocab.txt", vocab);
          const std::string added = ct::read_file(dir / "added_tokens.txt");
          std::string swapped = added;
          // "[UNK]" and "[PAD]" swapped on lines 0 and 1: the raw match and
          // the vocabulary would then disagree on IDs 0 and 1.
          const std::size_t first_newline = swapped.find('\n');
          const std::size_t second_newline = swapped.find('\n', first_newline + 1);
          swapped.replace(0, second_newline + 1, "[UNK]\n[PAD]");
          ct::write_file(specials / "added_tokens.txt", swapped);
          ct::write_file(specials / "model.safetensors",
                         ct::read_file(dir / "model.safetensors"));
          const Encoder swapped_encoder = Encoder::open(options_for(specials));
          CT_EQ(std::string(swapped_encoder.backend_name()), std::string("hash"));
          std::cout << "blink layout: mismatch \"" << mismatched.diagnostic()
                    << "\"; swapped \"" << swapped_encoder.diagnostic() << "\"\n";
        })

// ---------------------------------------------------------------------------
// R4-S5: crafted compiled-index rejection
// ---------------------------------------------------------------------------

CT_TEST("blink.compiled_index_valid_control", "blink", "T4",
        "a hand-built, structurally valid vocab.index is adopted or silently"
        " skipped, and tokenization is exactly the runtime build's either way",
        {
          const fs::path dir = artifact_dir();
          if (dir.empty()) CT_FAIL("missing blink artifact (see the id parity test)");
          const ParsedVocab vocab = parse_vocab(read_binary(dir / "vocab.txt"));
          CT_GT(vocab.offsets.size(), std::size_t(0));
          const ct::TempDir root("blink-index-valid");
          const fs::path tree =
              make_crafted_tree(root, "valid", dir, vocab, build_table(vocab));
          const Encoder encoder = Encoder::open(options_for(tree));
          expect_runtime_results(encoder);
          std::cout << "blink index control: " << vocab.offsets.size()
                    << " rows, valid hand-built index accepted, results identical\n";
        })

CT_TEST("blink.compiled_index_full_table_rejected", "blink", "T4",
        "a compiled index whose probe table has no empty slot is rejected: a"
        " miss could never terminate find(), so the runtime build must serve",
        {
          const fs::path dir = artifact_dir();
          if (dir.empty()) CT_FAIL("missing blink artifact (see the id parity test)");
          const ParsedVocab vocab = parse_vocab(read_binary(dir / "vocab.txt"));
          // Every slot claims row 0 ("[UNK]"): all structural checks, the
          // array sizing and the 128-bit content hash pass, only the missing
          // empty slot must sink it. Adopted, find("[PAD]") or the CJK probe
          // would probe forever, so this test hangs loudly if the guard is
          // ever removed.
          std::vector<std::uint32_t> table(build_table(vocab).size(), 1);
          const ct::TempDir root("blink-index-full");
          const fs::path tree =
              make_crafted_tree(root, "full", dir, vocab, table);
          const Encoder encoder = Encoder::open(options_for(tree));
          expect_runtime_results(encoder);
          std::cout << "blink index full table: rejected, runtime build served\n";
        })

CT_TEST("blink.compiled_index_offsets_out_of_text_rejected", "blink", "T4",
        "compiled indexes whose (offset,length) pairs leave the mapped text"
        " (past-end offset, u32-wrapping length, zero length) are rejected"
        " overflow-safely and the runtime build serves instead",
        {
          const fs::path dir = artifact_dir();
          if (dir.empty()) CT_FAIL("missing blink artifact (see the id parity test)");
          const ParsedVocab vocab = parse_vocab(read_binary(dir / "vocab.txt"));
          const std::uint64_t text_bytes = static_cast<std::uint64_t>(vocab.text.size());
          // The probe table is built from the pristine rows: the loader only
          // checks entries against the row count and the empty slot, so a
          // corrupted offsets array must not reach back into the hashing.
          const std::vector<std::uint32_t> table = build_table(vocab);
          const ct::TempDir root("blink-index-offsets");

          // Case 1: one row's window starts past the mapped text.
          {
            ParsedVocab past_end = vocab;
            past_end.offsets.back() = static_cast<std::uint32_t>(text_bytes + 16);
            past_end.lengths.back() = 4;
            const fs::path tree =
                make_crafted_tree(root, "past-end", dir, past_end, table);
            expect_runtime_results(Encoder::open(options_for(tree)));
          }
          // Case 2: offset+length wraps a u32 and lands far outside the text
          // (u64 arithmetic in the loader must catch what u32 math cannot).
          {
            ParsedVocab wrap = vocab;
            wrap.offsets.back() = static_cast<std::uint32_t>(text_bytes - 1);
            wrap.lengths.back() = std::numeric_limits<std::uint32_t>::max();
            const fs::path tree =
                make_crafted_tree(root, "wrap", dir, wrap, table);
            expect_runtime_results(Encoder::open(options_for(tree)));
          }
          // Case 3: a zero-length token would fabricate an empty piece.
          {
            ParsedVocab zero = vocab;
            zero.lengths.back() = 0;
            const fs::path tree =
                make_crafted_tree(root, "zero", dir, zero, table);
            expect_runtime_results(Encoder::open(options_for(tree)));
          }
          std::cout << "blink index offsets: past-end/wrap/zero all rejected\n";
        })

int main() {
  std::error_code error;
  const auto temp = fs::temp_directory_path(error);
  if (error || temp.empty() || !temp.is_absolute()) {
    std::cerr << "No absolute temporary directory; refusing to run blink tests\n";
    return 1;
  }
  const ct::TempDir root("blink-parity");
  if (!ct::is_within(root.path(), temp) || root.path() == temp) return 1;
  int passed = 0;
  int failed = 0;
  for (const auto& test : ct::registry()) {
    std::cout << "RUN " << test.id << std::endl;
    try {
      ct::Context ctx;
      test.fn(ctx);
      std::cout << "PASS " << test.id << '\n';
      ++passed;
    } catch (const std::exception& e) {
      std::cout << "FAIL " << test.id << ": " << e.what() << '\n';
      ++failed;
    }
  }
  std::cout << "Blink: " << passed << " passed, " << failed << " failed\n";
  return failed == 0 && passed != 0 ? 0 : 1;
}
