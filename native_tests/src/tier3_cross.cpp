// Tier 3 - cross-scenario integration.
//
// One behaviour per test is not enough for a memory system: the failures that
// matter happen between surfaces (migrate -> recall, install -> run only the
// installed binary, backup -> recover -> recall, a Python-written state file ->
// a native dedup decision). These tests chain the real surfaces in one process
// tree each and assert the end state.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "harness.hpp"

#ifndef CT_FIXTURE_DIR
#error "CT_FIXTURE_DIR must point at native_tests/fixtures"
#endif

namespace {

using ct::json::Value;

std::string repeat(const std::string& unit, std::size_t times) {
  std::string out;
  out.reserve(unit.size() * times);
  for (std::size_t i = 0; i < times; ++i) out += unit;
  return out;
}

std::size_t count_of(const std::string& hay, const std::string& needle) {
  if (needle.empty()) return 0;
  std::size_t count = 0;
  std::size_t pos = 0;
  while ((pos = hay.find(needle, pos)) != std::string::npos) {
    ++count;
    pos += needle.size();
  }
  return count;
}

Value ingest_request(int id, const std::string& key, const std::string& value,
                     const std::string& reg, double polarity) {
  return ct::mcp_request(
      id, "tools/call",
      ct::obj({{"name", Value::string("crow_ingest")},
               {"arguments", ct::obj({{"key", Value::string(key)},
                                      {"value", Value::string(value)},
                                      {"register", Value::string(reg)},
                                      {"polarity", Value::number(polarity)}})}}));
}

void ingest_many(ct::Context& ctx, int count, int id_base) {
  std::vector<Value> reqs;
  reqs.reserve(static_cast<std::size_t>(count));
  for (int i = 0; i < count; ++i) {
    const std::string key = "bulk row " + std::to_string(i);
    const std::string value = "topic " + std::to_string(i % 17) +
                              " bulk memory body number " + std::to_string(i);
    reqs.push_back(ingest_request(id_base + i, key, value, "context", 1.0));
  }
  ct::McpResult r = ct::mcp_roundtrip(ctx, reqs);
  if (r.exit_code != 0) {
    CT_FAIL("bulk ingest session exited " + std::to_string(r.exit_code) +
            " stderr=" + r.stderr_tail);
  }
}

// -- fixtures --------------------------------------------------------------

CT_TEST("tier3.fixtures.manifest_matches", "tier3", "1",
        "every shipped fixture matches the SHA-256 recorded in MANIFEST.sha256",
        {
          const ct::fs::path dir = ct::path_from_utf8(CT_FIXTURE_DIR);
          ct::fs::path manifest = dir / "MANIFEST.sha256";
          CT_TRUE(ct::file_exists(manifest));
          const std::vector<std::string> lines =
              ct::split_lines(ct::read_file(manifest));
          CT_GT(lines.size(), std::size_t(0));
          for (const auto& line : lines) {
            if (ct::trim(line).empty() || ct::starts_with(line, "#")) continue;
            // sha256sum format separates the digest from the name with two
            // spaces, so split on any whitespace run.
            const std::vector<std::string> parts = ct::split_whitespace(line);
            CT_EQ(parts.size(), std::size_t(2));
            ct::fs::path target = dir / ct::path_from_utf8(parts[1]);
            CT_TRUE(ct::file_exists(target));
            CT_EQ(ct::sha256_file(target), parts[0]);
          }
        })

// -- generated C++ coverage artifacts (U2, R4-07 / R4-23) ------------------
//
// MANIFEST.sha256 can only reach files under native_tests/fixtures/, so the two
// generated C++ artifacts that live in src/platform carry their digests in the
// fixture-side record coverage_inputs/generated-artifacts.json. This test closes
// that gap natively: no Python and no network, only the suite's own SHA-256.
//
// R4-23: the record is trusted with a repository path, so the path is matched
// against the two exact expected repo-relative strings and every other spelling
// - traversal, absolute (POSIX, drive-letter, UNC), backslash, `.`/`//`/trailing
// segment variants, control characters, and substitution to another real
// repository file - is refused BEFORE the repo root is joined. Substring
// filename checks are not sufficient: they let `../../src/...`,
// `src/platform/../platform/...` and `C:\...` all "contain" the expected name.
// The tamper legs prove the comparison and the path gate are both live, which is
// the part a generator cannot certify about its own output.

namespace {

// Repo root, derived the same way multilingual_migration.cpp derives it.
ct::fs::path u2_repo_root() {
  return ct::path_from_utf8(CT_FIXTURE_DIR).parent_path().parent_path();
}

// The only paths the record may name, exactly and in this order. The first two
// are this unit's own generated coverage artifacts; the last two are the U4a-data
// Unicode authority pair that the coverage evidence is now measured against
// (R4-10), recorded in coder-report-u4a-data-mimov26pro.md section 15. They live
// outside native_tests/fixtures/, so MANIFEST.sha256 cannot reach them and this
// fixture-side record is their established home.
constexpr std::size_t kU2PinCount = 4;
constexpr const char* kU2ExpectedPins[kU2PinCount] = {
    "src/platform/crow_locale_data.hpp",
    "src/platform/generated/crow_cldr_locales.inc",
    "src/text/crow_unicode_data.hpp",
    "core/crow_unicode_data.py"};

bool u2_is_hex64(const std::string& s) {
  if (s.size() != 64) return false;
  for (char c : s) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    if (!ok) return false;
  }
  return true;
}

// Exact repo-relative path gate. Returns nullptr only for one of the two
// expected strings; otherwise a reason carrying a "path/" prefix. Every check
// here is pure string work: nothing touches the filesystem, which is what
// "reject absolute paths and `..` before joining to repo root" means.
const char* u2_pin_path_reject(const std::string& p) {
  if (p.empty()) return "path/empty";
  for (const char c : p) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u < 0x21 || u == 0x7f) return "path/control-or-space";
  }
  if (p.find('\\') != std::string::npos) return "path/backslash";
  if (p.front() == '/') return "path/absolute-posix";
  if (p.size() >= 2 && p[1] == ':' && ((p[0] >= 'A' && p[0] <= 'Z') ||
                                       (p[0] >= 'a' && p[0] <= 'z')))
    return "path/drive-letter";
  if (p.find(':') != std::string::npos) return "path/colon";
  std::size_t start = 0;
  while (start <= p.size()) {
    const std::size_t slash = p.find('/', start);
    const std::size_t end = slash == std::string::npos ? p.size() : slash;
    const std::size_t len = end - start;
    if (len == 0) return "path/empty-segment";
    if (len == 1 && p[start] == '.') return "path/dot-segment";
    if (len == 2 && p[start] == '.' && p[start + 1] == '.')
      return "path/dotdot-segment";
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  for (const char* want : kU2ExpectedPins)
    if (p == want) return nullptr;
  return "path/unexpected-path";
}

struct U2ArtifactPin {
  std::string path;
  std::string sha256;
  long long bytes = -1;
};

// Defined below with the other string helpers; declared here so the record
// builder can use it.
std::string u2_json_escape(const std::string& s);

// Build a record naming exactly kU2PinCount entries, taking each entry's path
// from `paths` (a null or short vector falls back to the expected path for
// that slot) and its digest and size from the accepted gate. Controls use
// this so the pin-count shape check is always satisfied and an assertion
// really exercises the path gate rather than the shape check.
std::string u2_build_record(const std::string& registry_sha,
                            const std::vector<U2ArtifactPin>& pins,
                            const std::vector<std::string>* paths = nullptr);

struct U2Gate {
  bool ok = false;
  std::string reason;
  std::vector<U2ArtifactPin> pins;
  std::vector<std::string> bodies;
  std::string registry_sha;
};

// The single gate used by the production assertions and by the R4-23 negative
// controls, so a control can never pass by testing a weaker copy of the logic.
// All path validation happens in the first loop; the repo-root join only occurs
// once every pin path is accepted.
std::string u2_build_record(const std::string& registry_sha,
                            const std::vector<U2ArtifactPin>& pins,
                            const std::vector<std::string>* paths) {
  std::string rec = "{\n";
  rec += "  \"schema\": \"crow-coverage-input/1\",\n";
  rec += "  \"generator\": \"scripts/gen_language_coverage.py\",\n";
  rec += "  \"registry_sha256\": \"" + registry_sha + "\",\n";
  rec += "  \"artifacts\": [\n";
  for (std::size_t i = 0; i < kU2PinCount; ++i) {
    const std::string path = (paths != nullptr && i < paths->size())
                                 ? (*paths)[i]
                                 : (i < pins.size() ? pins[i].path
                                                    : kU2ExpectedPins[i]);
    const std::string sha = i < pins.size() ? pins[i].sha256
                                            : std::string(64, 'a');
    const long long bytes = i < pins.size() ? pins[i].bytes : 1;
    rec += "    {\"path\": \"" + u2_json_escape(path) + "\", \"sha256\": \"" +
           sha + "\", \"bytes\": " + std::to_string(bytes) + "}";
    rec += (i + 1 < kU2PinCount) ? ",\n" : "\n";
  }
  return rec + "  ]\n}";
}

U2Gate u2_gate_record(const std::string& json_text, const std::string& root_str,
                      bool read_bodies) {
  U2Gate g;
  Value doc;
  try {
    doc = ct::json::parse(json_text);
  } catch (const std::exception& e) {
    g.reason = std::string("record/unparseable: ") + e.what();
    return g;
  }
  if (!doc.is_object()) {
    g.reason = "record/not-an-object";
    return g;
  }
  if (!doc.has("schema") || !doc.at("schema").is_string() ||
      doc.at("schema").as_string() != "crow-coverage-input/1") {
    g.reason = "record/schema";
    return g;
  }
  if (!doc.has("generator") || !doc.at("generator").is_string() ||
      doc.at("generator").as_string() != "scripts/gen_language_coverage.py") {
    g.reason = "record/generator";
    return g;
  }
  if (!doc.has("registry_sha256") ||
      !doc.at("registry_sha256").is_string() ||
      !u2_is_hex64(doc.at("registry_sha256").as_string())) {
    g.reason = "record/registry_sha256";
    return g;
  }
  g.registry_sha = doc.at("registry_sha256").as_string();
  if (!doc.has("artifacts") || !doc.at("artifacts").is_array()) {
    g.reason = "record/artifacts";
    return g;
  }
  const Value& arr = doc.at("artifacts");
  if (arr.size() != kU2PinCount) {
    g.reason = "record/pin-count";
    return g;
  }

  for (std::size_t i = 0; i < kU2PinCount; ++i) {
    const Value& entry = arr[i];
    if (!entry.is_object() || !entry.has("path") ||
        !entry.at("path").is_string()) {
      g.reason = "record/entry-shape";
      return g;
    }
    const std::string path = entry.at("path").as_string();
    const char* why = u2_pin_path_reject(path);
    if (why != nullptr) {
      g.reason = why;  // path reason wins, and no file has been touched yet
      return g;
    }
    if (path != kU2ExpectedPins[i]) {
      g.reason = "path/pin-order";
      return g;
    }
    if (!entry.has("sha256") || !entry.at("sha256").is_string() ||
        !u2_is_hex64(entry.at("sha256").as_string())) {
      g.reason = "record/sha256";
      return g;
    }
    if (!entry.has("bytes") || !entry.at("bytes").is_number() ||
        entry.at("bytes").as_int() <= 0) {
      g.reason = "record/bytes";
      return g;
    }
    g.pins.push_back({path, entry.at("sha256").as_string(),
                      entry.at("bytes").as_int()});
  }

  const ct::fs::path root = ct::path_from_utf8(root_str);
  for (std::size_t i = 0; i < g.pins.size(); ++i) {
    const ct::fs::path file = root / ct::path_from_utf8(g.pins[i].path);
    if (!ct::file_exists(file)) {
      g.reason = "file/missing:" + g.pins[i].path;
      g.pins.clear();
      return g;
    }
    if (!read_bodies) continue;
    std::string body;
    try {
      body = ct::read_file(file);
    } catch (const std::exception& e) {
      g.reason = std::string("file/read: ") + e.what();
      g.pins.clear();
      return g;
    }
    if (ct::sha256_hex(body) != g.pins[i].sha256) {
      g.reason = "digest/mismatch:" + g.pins[i].path;
      g.pins.clear();
      return g;
    }
    if (static_cast<long long>(body.size()) != g.pins[i].bytes) {
      g.reason = "digest/size:" + g.pins[i].path;
      g.pins.clear();
      return g;
    }
    // R4-11: the -text pin makes the checkout form byte-exact LF.
    if (body.find('\r') != std::string::npos) {
      g.reason = "digest/crlf:" + g.pins[i].path;
      g.pins.clear();
      return g;
    }
    g.bodies.push_back(std::move(body));
  }
  g.ok = true;
  return g;
}

// JSON string escaping, so a backslash case survives re-parsing of the tampered
// record and reaches the path gate instead of failing the JSON parser.
std::string u2_json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 4);
  for (char c : s) {
    if (c == '\\') out += "\\\\";
    else if (c == '"') out += "\\\"";
    else out += c;
  }
  return out;
}

}  // namespace

CT_TEST("tier3.u2.generated_artifact_hashes_match", "tier3", "U2",
        "the generated C++ coverage artifacts re-hash to the digests recorded "
        "in coverage_inputs/generated-artifacts.json, the record itself is "
        "manifest-pinned, and a tampered byte is detected", {
          const ct::fs::path fixtures = ct::path_from_utf8(CT_FIXTURE_DIR);
          const ct::fs::path record =
              fixtures / "universal" / "coverage_inputs" /
              "generated-artifacts.json";
          CT_TRUE(ct::file_exists(record));

          // The record must be one of the manifest's own pins, or a swapped
          // record could vouch for tampered artifacts.
          {
            const std::vector<std::string> lines =
                ct::split_lines(ct::read_file(fixtures / "MANIFEST.sha256"));
            const std::string rel = "universal/coverage_inputs/generated-"
                                    "artifacts.json";
            bool pinned = false;
            for (const auto& line : lines) {
              if (ct::starts_with(ct::trim(line), "#") ||
                  ct::trim(line).empty())
                continue;
              const std::vector<std::string> parts = ct::split_whitespace(line);
              CT_EQ(parts.size(), std::size_t(2));
              if (parts[1] == rel) {
                pinned = true;
                CT_EQ(ct::sha256_file(record), parts[0]);
              }
            }
            CT_TRUE(pinned);
          }

          {
            std::string listed;
            for (const char* pin : kU2ExpectedPins)
              listed += (listed.empty() ? "" : " | ") + std::string(pin);
            ctx.report("u2 expected pins (" +
                       std::to_string(kU2PinCount) + "): " + listed);
          }

          // ---- production gate on the shipped record ----
          const std::string record_text = ct::read_file(record);
          const std::string root_str = ct::path_to_utf8(u2_repo_root());
          const U2Gate gate = u2_gate_record(record_text, root_str, true);
          if (!gate.ok) CT_FAIL("record rejected: " + gate.reason);
          CT_EQ(gate.pins.size(), kU2PinCount);
          // Exact expected repo-relative paths, in order, not substrings.
          for (std::size_t i = 0; i < gate.pins.size(); ++i)
            CT_EQ(gate.pins[i].path, std::string(kU2ExpectedPins[i]));

          // The bound registry digest must equal the fixture registry's own
          // hash, so a header cannot be pinned while the JSON is swapped.
          CT_EQ(ct::sha256_file(fixtures / "universal" /
                                "coverage_evidence.json"),
                gate.registry_sha);

          // R4-10/R7-01: the authority pair must be in the record, in order,
          // with the digests U4a-data's current emission produces. R7-01
          // rotated both (singleton canonical decompositions became real
          // tuples), so these literals are the post-rotation values re-read by
          // `python scripts/gen_language_coverage.py --record-authority-pins`
          // and printed by `python scripts/gen_crow_unicode_data.py --verify`.
          // The header is the classifier the coverage evidence is measured
          // against, so a silent swap here would change what "shipped" means
          // without any other file moving; a stale literal here fails this
          // CT_EQ rather than passing on a self-consistent but wrong pair.
          {
            CT_EQ(gate.pins[2].path,
                  std::string("src/text/crow_unicode_data.hpp"));
            CT_EQ(gate.pins[3].path, std::string("core/crow_unicode_data.py"));
            CT_EQ(gate.pins[2].sha256,
                  std::string("40b707cd8be10443b976ecaee675c09bc13db727017f38"
                              "d87f89a03de2ffc01c"));
            CT_EQ(gate.pins[3].sha256,
                  std::string("3d4778eef93173840e5951b94563e8fde21c79deb08a4c"
                              "b1ab1da6a02d9919fb"));
            CT_EQ(gate.pins[2].bytes, 225973LL);
            CT_EQ(gate.pins[3].bytes, 192194LL);
            // The authority header must actually be the one the tokenizer
            // reads: it declares its Unicode version and its R4-10 anchor.
            const std::string authority = gate.bodies[2];
            CT_TRUE(ct::contains(authority, "// unicode-version: 18.0.0"));
            CT_TRUE(ct::contains(authority, "crow-unicode-data/1"));
            CT_TRUE(ct::contains(authority, "sunuwar_letters_assigned"));
            CT_TRUE(ct::contains(authority,
                                 "static_assert(sunuwar_letters_assigned())"));
            // and the python twin carries the same version marker
            CT_TRUE(ct::contains(gate.bodies[3], "18.0.0"));
            // R7-01 signature: the twin emits real tuple bodies, so a singleton
            // canonical decomposition reads as `(0xCP, (0xSEQ,))` with the inner
            // trailing comma. A regression to `(0x02B9)` (a parenthesised int)
            // breaks the Python NFC path with a TypeError, and is caught here as
            // well as by the generator's parity gate.
            CT_TRUE(ct::contains(gate.bodies[3], "(0x0374, (0x02B9,))"));
            CT_TRUE(ct::contains(gate.bodies[3], "(0x2126, (0x03A9,))"));
          }

          // ---- digest tamper controls (unchanged intent, now via the gate) ----
          for (std::size_t i = 0; i < gate.pins.size(); ++i) {
            std::string tampered = gate.bodies[i];
            CT_TRUE(!tampered.empty());
            tampered[tampered.size() / 2] =
                static_cast<char>(tampered[tampered.size() / 2] ^ 0x20);
            CT_NE(ct::sha256_hex(tampered), gate.pins[i].sha256);
            const ct::fs::path tmp =
                ctx.scratch_file("u2_artifact_tampered_" + std::to_string(i));
            ct::write_file(tmp, tampered);
            CT_EQ(ct::file_size(tmp), tampered.size());
            CT_NE(ct::sha256_file(tmp), gate.pins[i].sha256);
            std::string crlf = ct::replace_all(gate.bodies[i], "\n", "\r\n");
            if (crlf != gate.bodies[i])
              CT_NE(ct::sha256_hex(crlf), gate.pins[i].sha256);
            // The gate must also refuse a record that vouches for tampered
            // bytes, not merely expose the mismatch to the caller.
            std::string bogus = ct::replace_all(
                record_text, gate.pins[i].sha256,
                std::string(64, 'a'));
            const U2Gate bad = u2_gate_record(bogus, root_str, true);
            CT_FALSE(bad.ok);
            CT_TRUE(ct::starts_with(bad.reason, "digest/"));
          }

          // ---- R4-23: path negative controls, asserted on the reason ----
          struct PathCase {
            const char* path;
            const char* reason;
          };
          std::vector<PathCase> cases;
          cases.push_back({"../src/platform/crow_locale_data.hpp",
                           "path/dotdot-segment"});
          cases.push_back({"src/platform/../../evil.hpp",
                           "path/dotdot-segment"});
          cases.push_back({"src/platform/../platform/crow_locale_data.hpp",
                           "path/dotdot-segment"});
          cases.push_back({"src/platform/generated/../crow_cldr_locales.inc",
                           "path/dotdot-segment"});
          cases.push_back({"../crow_locale_data.hpp", "path/dotdot-segment"});
          cases.push_back({"/src/platform/crow_locale_data.hpp",
                           "path/absolute-posix"});
          cases.push_back({"//src/platform/crow_locale_data.hpp",
                           "path/absolute-posix"});
          cases.push_back({"src:platform/crow_locale_data.hpp",
                           "path/colon"});
          cases.push_back({"C:/other/repo/src/platform/crow_locale_data.hpp",
                           "path/drive-letter"});
          cases.push_back({"c:\\repo\\src\\platform\\crow_locale_data.hpp",
                           "path/backslash"});
          cases.push_back({"src\\platform\\crow_locale_data.hpp",
                           "path/backslash"});
          cases.push_back({"\\\\server\\share\\crow_locale_data.hpp",
                           "path/backslash"});
          cases.push_back({"src/platform/./crow_locale_data.hpp",
                           "path/dot-segment"});
          cases.push_back({"src//platform/crow_locale_data.hpp",
                           "path/empty-segment"});
          cases.push_back({"src/platform/crow_locale_data.hpp/",
                           "path/empty-segment"});
          cases.push_back({"", "path/empty"});
          // Alternate spellings and substitutions, including real repository
          // files that a substring check would happily wave through.
          cases.push_back({"SRC/platform/crow_locale_data.hpp",
                           "path/unexpected-path"});
          cases.push_back({"src/Platform/crow_locale_data.hpp",
                           "path/unexpected-path"});
          cases.push_back({"./src/platform/crow_locale_data.hpp",
                           "path/dot-segment"});
          cases.push_back({"xsrc/platform/crow_locale_data.hpp",
                           "path/unexpected-path"});
          cases.push_back({"src/platform/crow_locale_data.hpp.bak",
                           "path/unexpected-path"});
          cases.push_back({"../src/platform/crow_locale_data.hpp ",
                           "path/control-or-space"});
          cases.push_back({"src/platform/crow_locale.cpp",
                           "path/unexpected-path"});
          cases.push_back({"src/db/crow_db.cpp", "path/unexpected-path"});
          cases.push_back({"CMakeLists.txt", "path/unexpected-path"});
          cases.push_back({"native_tests/fixtures/universal/coverage_evidence.json",
                           "path/unexpected-path"});
          cases.push_back({"src/platform/generated/crow_cldr_locales.inc",
                           nullptr} /* valid, position 1 */);
          // The U4a-data authority pair (positions 2 and 3) are equally exact.
          cases.push_back({"src/text/crow_unicode_data.hpp",
                           nullptr} /* valid, position 2 */);
          cases.push_back({"core/crow_unicode_data.py",
                           nullptr} /* valid, position 3 */);
          cases.push_back({"src/text/crow_unicode_data.hpp.bak",
                           "path/unexpected-path"});
          cases.push_back({"../core/crow_unicode_data.py",
                           "path/dotdot-segment"});
          cases.push_back({"/core/crow_unicode_data.py",
                           "path/absolute-posix"});
          cases.push_back({"core\\crow_unicode_data.py",
                           "path/backslash"});
          ctx.report("u2 r4-23 path controls: " + std::to_string(cases.size()) +
                     " cases (traversal/absolute/drive/unc/backslash/dot/"
                     "empty/control/substitution + 3 valid)");
          for (const PathCase& c : cases) {
            const char* why = u2_pin_path_reject(c.path);
            if (c.reason == nullptr) {
              if (why != nullptr) CT_FAIL(std::string("valid path rejected: ") +
                                          c.path + " -> " + why);
              continue;
            }
            if (why == nullptr)
              CT_FAIL(std::string("path accepted: ") + c.path);
            CT_EQ(std::string(why), std::string(c.reason));
            // And the whole-record gate refuses with the same reason in every
            // slot, proving the rejection happens inside the path check rather
            // than by accident later (the file behind the substituted path
            // exists for the authority pair and the coverage artifacts).
            for (std::size_t slot = 0; slot < kU2PinCount; ++slot) {
              std::vector<std::string> paths;
              for (std::size_t k = 0; k < kU2PinCount; ++k)
                paths.push_back(k == slot ? c.path
                                          : kU2ExpectedPins[k]);
              const std::string swapped =
                  u2_build_record(gate.registry_sha, gate.pins, &paths);
              const U2Gate g2 = u2_gate_record(swapped, root_str, true);
              CT_FALSE(g2.ok);
              // A case that names another valid pin's path is an ordering
              // refusal rather than an unexpected-path one; both are path/.
              if (u2_pin_path_reject(c.path) != nullptr)
                CT_EQ(g2.reason, std::string(c.reason));
              else
                CT_TRUE(ct::starts_with(g2.reason, "path/"));
            }
          }

          // Pin order is enforced: the two valid paths swapped are refused.
          {
            std::string swapped = record_text;
            const std::string a = kU2ExpectedPins[0];
            const std::string b = kU2ExpectedPins[1];
            CT_TRUE(swapped.find("\"" + a + "\"") != std::string::npos);
            CT_TRUE(swapped.find("\"" + b + "\"") != std::string::npos);
            swapped = ct::replace_all(swapped, a, "@@A@@");
            swapped = ct::replace_all(swapped, b, a);
            swapped = ct::replace_all(swapped, "@@A@@", b);
            const U2Gate g3 = u2_gate_record(swapped, root_str, true);
            CT_FALSE(g3.ok);
            CT_EQ(g3.reason, std::string("path/pin-order"));
          }

          // A reordered record that stays fully self-consistent - each entry
          // names one of the two valid paths together with that path's own
          // correct digest and size - must still be refused, and refused by the
          // path gate. This is what makes "the two exact paths in this order"
          // stronger than a membership test: the refusal cannot be an accident of
          // a mismatched digest or a missing file.
          {
            std::string rec = std::string("{\n") +
                "  \"schema\": \"crow-coverage-input/1\",\n" +
                "  \"generator\": \"scripts/gen_language_coverage.py\",\n" +
                "  \"registry_sha256\": \"" + gate.registry_sha + "\",\n" +
                "  \"artifacts\": [\n";
            for (std::size_t k = 0; k < kU2PinCount; ++k) {
              const U2ArtifactPin& src = gate.pins[kU2PinCount - 1 - k];
              rec += "    {\"path\": \"" + src.path + "\", \"sha256\": \"" +
                     src.sha256 + "\", \"bytes\": " +
                     std::to_string(src.bytes) + "}";
              rec += (k + 1 < kU2PinCount) ? ",\n" : "\n";
            }
            rec += "  ]\n}";
            const U2Gate reordered = u2_gate_record(rec, root_str, true);
            CT_FALSE(reordered.ok);
            CT_EQ(reordered.reason, std::string("path/pin-order"));
          }

          // Same real file, hostile spelling. For every spelling below the target
          // exists under the repo root and hashes to the pinned digest, so a
          // refusal proves the path gate - not file existence and not the digest
          // comparison - is doing the work, and that it runs before the join.
          {
            const std::string real0(kU2ExpectedPins[0]);
            const std::string root_fwd =
                ct::replace_all(root_str, "\\", "/");
            std::vector<std::string> spellings;
            spellings.push_back("./" + real0);
            spellings.push_back("src/./platform/crow_locale_data.hpp");
            spellings.push_back(
                "src/platform/generated/../crow_locale_data.hpp");
            spellings.push_back(root_str + "/" + real0);
            spellings.push_back(root_fwd + "/" + real0);
            spellings.push_back(std::string("/") + real0);
            spellings.push_back(ct::replace_all(real0, "/", "\\"));
            spellings.push_back(root_str + "\\" +
                                ct::replace_all(real0, "/", "\\"));
            // Positive control: the plain relative path resolves and matches, so
            // the refusals below cannot be blamed on a broken root.
            {
              const ct::fs::path joined =
                  u2_repo_root() / ct::path_from_utf8(real0);
              CT_TRUE(ct::file_exists(joined));
              CT_EQ(ct::sha256_file(joined), gate.pins[0].sha256);
            }
            for (const std::string& spelling : spellings) {
              const char* why = u2_pin_path_reject(spelling);
              if (why == nullptr) CT_FAIL("spelling accepted: " + spelling);
              CT_TRUE(ct::starts_with(std::string(why), "path/"));
              // Only slot 0 changes; every other entry stays the expected
              // path with its own correct digest, so the refusal can only
              // come from the path gate.
              std::vector<std::string> paths;
              paths.push_back(spelling);
              for (std::size_t k = 1; k < kU2PinCount; ++k)
                paths.push_back(kU2ExpectedPins[k]);
              const std::string rec =
                  u2_build_record(gate.registry_sha, gate.pins, &paths);
              const U2Gate g = u2_gate_record(rec, root_str, true);
              CT_FALSE(g.ok);
              CT_EQ(g.reason, std::string(why));
            }
          }

          // Record-shape controls: a trimmed or padded pin list is refused.
          {
            const std::size_t cut =
                record_text.rfind("},", record_text.find(kU2ExpectedPins[1]));
            CT_TRUE(cut != std::string::npos);
            std::string one = record_text.substr(0, cut + 1) + "]}";
            const U2Gate g4 = u2_gate_record(one, root_str, true);
            CT_FALSE(g4.ok);
            CT_EQ(g4.reason, std::string("record/pin-count"));

            std::string three = record_text;
            const std::string tail = std::string("    {\"path\": \"") +
                                     kU2ExpectedPins[0] + "\", \"sha256\": \"" +
                                     gate.pins[0].sha256 + "\", \"bytes\": " +
                                     std::to_string(gate.pins[0].bytes) +
                                     ", \"line_endings\": \"LF\"}";
            const std::size_t close = three.rfind("]");
            CT_TRUE(close != std::string::npos);
            three = three.substr(0, close) + ",\n" + tail + "\n" +
                    three.substr(close);
            const U2Gate g5 = u2_gate_record(three, root_str, true);
            CT_FALSE(g5.ok);
            CT_EQ(g5.reason, std::string("record/pin-count"));
          }

          // The path gate is not a blanket refusal: with valid paths and a root
          // that lacks the files, the join really happens and the reason is a
          // file lookup, not a path rejection.
          {
            const ct::fs::path empty_root =
                ctx.scratch_dir("u2_missing_root");
            const U2Gate g6 =
                u2_gate_record(record_text, ct::path_to_utf8(empty_root), true);
            CT_FALSE(g6.ok);
            CT_TRUE(ct::starts_with(g6.reason, "file/missing:"));
          }
        })

// -- legacy database -------------------------------------------------------

CT_TEST("tier3.legacy_db.reads_v2_0_and_stops_writing", "tier3", "1",
        "a v2.0 DB (no tokens column) recalls correctly and later reads are"
        " read-only", {
          const ct::fs::path fixture = ct::path_from_utf8(CT_FIXTURE_DIR) /
                                       "legacy_v20.db";
          ct::fs::path target = ctx.home_file("crow.db");
          ct::write_file(target, ct::read_file(fixture));

          Value hits = ctx.crow_json({"recall", "--query",
                                      "snake_case python function names",
                                      "--top-k", "3", "--no-stats"});
          CT_GE(hits.size(), std::size_t(1));
          CT_EQ(hits[0].at("key").as_string(),
                std::string("legacy naming rule"));
          CT_GE(hits[0].at("similarity").as_number(), 0.35);

          // The one documented schema upgrade may happen on the first open.
          // From then on the read path must not write: same size, same mtime.
          const std::uint64_t size_after_first = ct::file_size(target);
          const std::int64_t mtime_after_first = ct::file_mtime_ticks(target);

          for (int i = 0; i < 2; ++i) {
            Value again = ctx.crow_json(
                {"recall", "--query", "never force push to main", "--top-k",
                 "3", "--no-stats"});
            CT_GE(again.size(), std::size_t(1));
            CT_EQ(again[0].at("stance").as_string(), std::string("avoid"));
          }
          CT_EQ(ct::file_size(target), size_after_first);
          CT_EQ(ct::file_mtime_ticks(target), mtime_after_first);

          Value diag = ctx.admin("diagnostics");
          CT_EQ(diag.at("total_rows").as_int(), 5LL);
          CT_EQ(diag.at("by_register").at("arch").as_int(), 1LL);
        })

// -- migrate -> recall -----------------------------------------------------

CT_TEST("tier3.migrate_then_recall_end_to_end", "tier3", "1",
        "a v1 bank migrates, junk is filtered, and both scripts recall", {
          ct::fs::path bank = ctx.scratch_file("bank.json");
          ct::write_file(bank, ct::make_v1_value_bank_json());
          Value report = ctx.crow_json(
              {"migrate", "--apply", "--src-json", ct::p2s(bank)});
          CT_EQ(report.at("processed").as_int(), 5LL);
          CT_EQ(report.at("skipped_junk").as_int(), 3LL);
          CT_EQ(report.at("skipped_invalid").as_int(), 2LL);
          CT_EQ(report.at("migrated").as_int(), report.at("processed").as_int());

          Value english = ctx.crow_json(
              {"recall", "--query", "circular import broke the server",
               "--top-k", "3"});
          CT_GE(english.size(), std::size_t(1));
          CT_EQ(english[0].at("key").as_string(),
                std::string("import cycle"));
          CT_EQ(english[0].at("register").as_string(), std::string("bug"));

          Value korean =
              ctx.crow_json({"recall", "--query", "한국어 메모리도 저장된다",
                             "--top-k", "3"});
          CT_GE(korean.size(), std::size_t(1));
          CT_EQ(korean[0].at("key").as_string(), std::string("korean note"));

          Value avoid = ctx.crow_json(
              {"recall", "--query", "force push main branch", "--top-k", "3"});
          CT_GE(avoid.size(), std::size_t(1));
          CT_EQ(avoid[0].at("stance").as_string(), std::string("avoid"));
        })

// -- install -> run only the installed binary ------------------------------

CT_TEST("tier3.install_then_only_installed_binary", "tier3", "1",
        "after install, every surface works from the installed copy alone", {
          ctx.expect_ok(
              ctx.crow({"install", "--tools", "generic", "--no-migrate"}));
          ct::fs::path installed = ctx.home_dir("bin") / "crow.exe";
          if (!ct::file_exists(installed)) installed = ctx.home_dir("bin") / "crow";
          CT_TRUE(ct::file_exists(installed));

          // Remove the scratch copy of the build artifact: only the installed
          // binary may be launched from here on.
          ct::fs::path scratch_copy = ctx.scratch_file("build-copy");
          std::error_code ec;
          ct::fs::copy_file(ctx.binary(), scratch_copy, ec);
          CT_FALSE(static_cast<bool>(ec));
          ct::fs::remove(scratch_copy, ec);
          CT_FALSE(ct::file_exists(scratch_copy));

          const ct::EnvList env = {{"CROW_ADMIN_TOKEN", ""}};
          ct::Run version_spec;
          version_spec.args = {"--version"};
          version_spec.env = env;
          version_spec.exe = installed;
          ct::ProcResult version = ctx.run(version_spec);
          ctx.expect_ok(version);
          CT_CONTAINS(version.out, "1.5.1");

          ct::Run ingest_spec;
          ingest_spec.args = {"ingest", "--key", "installed run", "--value",
                              "the installed binary wrote this row",
                              "--register", "context", "--polarity", "1.0"};
          ingest_spec.exe = installed;
          ctx.expect_ok(ctx.run(ingest_spec));

          ct::Run recall_spec;
          recall_spec.args = {"recall", "--query", "installed binary row",
                              "--top-k", "3"};
          recall_spec.exe = installed;
          ct::ProcResult recalled = ctx.run(recall_spec);
          ctx.expect_ok(recalled);
          Value hits = ctx.parse_stdout(recalled, "installed recall");
          CT_GE(hits.size(), std::size_t(1));

          ct::Run hook_spec;
          hook_spec.args = {"hook", "session-start", "--format", "text"};
          hook_spec.stdin_data = "{}";
          hook_spec.exe = installed;
          ctx.expect_ok(ctx.run(hook_spec));
        })

// -- no Python on PATH -----------------------------------------------------

CT_TEST("tier3.nopython.path_without_python", "tier3", "1",
        "no python interpreter is reachable and every surface still works", {
          // Prove the pinned PATH really has no interpreter, instead of
          // assuming it.
          const std::string path = ctx.system_only_path();
          const std::vector<std::string> parts = ct::split_path_list(path);
          for (const auto& dir : parts) {
            if (dir.empty()) continue;
            for (const auto& entry :
                 ct::list_dir(ct::path_from_utf8(dir))) {
              const std::string name =
                  ct::lower(ct::path_to_utf8(entry.filename()));
              CT_FALSE(ct::starts_with(name, "python"));
              CT_FALSE(name == "py.exe" || name == "pyw.exe");
            }
          }

          const ct::EnvList env = {{"PATH", path},
                                   {"CROW_ADMIN_TOKEN", ""}};
          ct::ProcResult version = ctx.crow({"--version"}, {}, env);
          ctx.expect_ok(version);
          CT_CONTAINS(version.out, "1.5.1");

          Value ingested = ctx.ingest(
              "context", "no python row",
              "this row proves the engine needs no interpreter",
              {"--polarity", "1.0"}, env);
          CT_EQ(ingested.at("status").as_string(), std::string("ingested"));

          Value hits = ctx.crow_json(
              {"recall", "--query", "engine interpreter row", "--top-k", "2"},
              env);
          CT_GE(hits.size(), std::size_t(1));

          ct::ProcResult hook =
              ctx.hook("pre-invocation", "text",
                       ct::obj({{"lastUserInput",
                                 Value::string("engine interpreter row")},
                                {"conversationId", Value::string("np")}})
                           .dump(),
                       env);
          ctx.expect_ok(hook);
          CT_GT(ct::trim(hook.out).size(), std::size_t(0));

          std::vector<Value> reqs = {
              ct::mcp_request(1, "initialize",
                              ct::obj({{"protocolVersion",
                                        Value::string("2025-03-26")}})),
              ct::mcp_request(2, "tools/list", Value()),
          };
          ct::McpResult r = ct::mcp_roundtrip(ctx, reqs, env);
          CT_EQ(r.exit_code, 0);
          CT_EQ(ct::mcp_by_id(r, 2)
                    .at("result")
                    .at("tools")
                    .size(),
                std::size_t(3));
        })

// -- backup -> purge -> recover -> recall ----------------------------------

CT_TEST("tier3.backup_recover_preserves_recall", "tier3", "1",
        "rows deleted after a backup come back through recover", {
          ctx.ingest("arch", "wal design", "sqlite wal replaces the daemon",
                     {"--polarity", "1.0"});
          ctx.ingest("style", "small functions",
                     "prefer small pure functions over classes",
                     {"--polarity", "1.0"});
          ctx.ingest("bug", "import cycle",
                     "a circular import broke the server",
                     {"--polarity", "0.8"});
          Value backup = ctx.admin(
              "backup", ct::obj({{"action", Value::string("create")},
                                 {"tag", Value::string("roundtrip")}}));
          const std::string backup_path = backup.at("files")[0].as_string();

          const std::string token = "tier3-token";
          ctx.expect_ok(ctx.crow(
              {"admin", "--action", "purge", "--args",
               ct::obj({{"only_status", Value::string("active")},
                        {"confirm_all", Value::boolean(true)},
                        {"token", Value::string(token)}})
                   .dump()},
              {}, {{"CROW_ADMIN_TOKEN", token}}));
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 0LL);

          Value recovered = ctx.admin(
              "backup", ct::obj({{"action", Value::string("recover")},
                                 {"src", Value::string(backup_path)},
                                 {"token", Value::string(token)}}),
              {{"CROW_ADMIN_TOKEN", token}});
          CT_EQ(recovered.at("status").as_string(), std::string("recovered"));
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 3LL);

          Value hits = ctx.crow_json(
              {"recall", "--query", "sqlite wal daemon", "--top-k", "3"});
          CT_GE(hits.size(), std::size_t(1));
          CT_EQ(hits[0].at("key").as_string(), std::string("wal design"));
        })

// -- Python-written state files -------------------------------------------

CT_TEST("tier3.state.python_written_dedup_state", "tier3", "1",
        "a Python-written .last_inject/.last_ingest file produces the same"
        " decision", {
          ctx.ingest("arch", "core arch", "SQLite WAL replaces the daemon",
                     {"--polarity", "1.0"});
          const std::string prompt = "how do I run the test suite";
          const std::string digest = ct::sha256_hex(prompt);
          // Exactly the shape the oracle writes (ensure_ascii=False, 2-space
          // free format; the reader must only care about the fields).
          const std::string state =
              std::string("{\"conversationId\": \"py\", \"invocationNum\": 3, "
                          "\"input_sha256\": \"") +
              digest +
              "\", \"conversations\": {\"py\": \"" + digest +
              "\"}, \"updated_at\": 1763000000.0}";
          ct::write_file(ctx.home_file(".last_inject.json"), state);

          ct::ProcResult deduped = ctx.hook(
              "pre-invocation", "text",
              ct::obj({{"lastUserInput", Value::string(prompt)},
                       {"conversationId", Value::string("py")}})
                  .dump());
          ctx.expect_ok(deduped);
          CT_EQ(ct::trim(deduped.out), std::string(""));  // already injected

          // A different conversation re-injects even with the same prompt.
          ct::ProcResult fresh = ctx.hook(
              "pre-invocation", "text",
              ct::obj({{"lastUserInput", Value::string(prompt)},
                       {"conversationId", Value::string("other")}})
                  .dump());
          ctx.expect_ok(fresh);
          CT_GT(ct::trim(fresh.out).size(), std::size_t(0));

          // A ledger entry inside the grace window suppresses a second success
          // ingest for that command (key = register|sha256(key)[:16]).
          const std::string command = "ctest --test-dir build";
          const std::string ledger_key =
              "context|" + ct::sha256_hex(command).substr(0, 16);
          ct::write_file(ctx.home_file(".last_ingest.json"),
                         "{\"" + ledger_key + "\": " +
                             std::to_string(ct::unix_seconds_now()) + "}");
          const std::string payload =
              ct::obj({{"tool_input", ct::obj({{"command", Value::string(command)}})},
                       {"tool_response", ct::obj({{"exit_code", Value::integer(0)}})}})
                  .dump();
          ctx.expect_ok(ctx.hook("post-tool", "text", payload));
          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 1LL);
        })

// -- brain: text-only mode, determinism, stance ---------------------------

CT_TEST("tier3.brain.text_only_mode_is_the_oracle_path", "tier3", "1",
        "CROW_BRAIN=0 removes neural influence and keeps text scores", {
          ctx.ingest("style", "naming", "use snake_case for python names",
                     {"--polarity", "1.0"});
          ctx.ingest("arch", "wal design", "sqlite wal replaces the daemon",
                     {"--polarity", "1.0"});
          const std::vector<std::string> query = {
              "recall", "--query", "python naming snake_case", "--top-k",
              "5", "--no-stats"};
          Value on = ctx.crow_json(query);
          Value off = ctx.crow_json(query, {{"CROW_BRAIN", "0"}});
          CT_GE(off.size(), std::size_t(1));
          CT_EQ(off[0].at("key").as_string(), on[0].at("key").as_string());
          CT_NEAR(off[0].at("similarity").as_number(),
                  on[0].at("similarity").as_number(), 1e-9);

          // Text-only mode must not surface a row below the cutoff.
          Value unrelated = ctx.crow_json(
              {"recall", "--query", "quantum chromodynamics", "--top-k", "5"},
              {{"CROW_BRAIN", "0"}});
          CT_EQ(unrelated.size(), std::size_t(0));
        })

CT_TEST("tier3.brain.encoding_is_deterministic_across_processes", "tier3", "1",
        "two cold processes return byte-identical hints for the same bank", {
          ctx.ingest("style", "naming", "use snake_case for python names",
                     {"--polarity", "1.2"});
          ctx.ingest("arch", "wal design", "sqlite wal replaces the daemon",
                     {"--polarity", "1.0"});
          ctx.ingest("bug", "import cycle",
                     "a circular import broke the stdio server",
                     {"--polarity", "0.8"});
          const std::vector<std::string> args = {
              "recall", "--query", "sqlite wal daemon server", "--top-k",
              "3", "--no-stats"};
          ct::ProcResult first = ctx.crow(args);
          ct::ProcResult second = ctx.crow(args);
          ctx.expect_ok(first);
          ctx.expect_ok(second);
          CT_EQ(ct::trim(first.out), ct::trim(second.out));
        })

CT_TEST("tier3.brain.negative_polarity_only_changes_stance", "tier3", "1",
        "the same text stored positive and negative scores identically", {
          const std::string key = "release policy";
          const std::string value = "always stage the build before commit";
          Value positive = ctx.ingest("context", key, value,
                                      {"--polarity", "1.0"});
          CT_NEAR(positive.at("polarity_net").as_number(), 1.0, 1e-9);

          ct::fs::path other_home = ctx.make_home("negative");
          Value negative = ctx.ingest(
              "context", key, value, {"--polarity", "-1.0"},
              {{"CROW_HOME", ct::p2s(other_home)}});
          CT_NEAR(negative.at("polarity_net").as_number(), -0.6, 1e-9);

          const std::vector<std::string> query = {
              "recall", "--query", "stage build before commit", "--top-k", "1",
              "--no-stats"};
          Value pos_hits = ctx.crow_json(query);
          Value neg_hits =
              ctx.crow_json(query, {{"CROW_HOME", ct::p2s(other_home)}});
          CT_EQ(pos_hits.size(), std::size_t(1));
          CT_EQ(neg_hits.size(), std::size_t(1));
          CT_EQ(pos_hits[0].at("stance").as_string(), std::string("use"));
          CT_EQ(neg_hits[0].at("stance").as_string(), std::string("avoid"));
          CT_NEAR(pos_hits[0].at("similarity").as_number(),
                  neg_hits[0].at("similarity").as_number(), 1e-9);
        })

// -- Model2Vec neural readout, two vectors in one register -----------------

// Black-box view of the persisted vector columns: crow.db plus its WAL hold
// the self-describing CVEC blobs ("CVEC" magic, version, dim, f32 format,
// then 256 finite float32 values). Distinct payloads prove that at least two
// different vectors exist for the register under test.
std::string readout_home_db_bytes(const ct::fs::path& home) {
  std::string bytes;
  for (const char* name : {"crow.db", "crow.db-wal"}) {
    std::string part;
    if (ct::read_file_ok(home / name, &part)) bytes += part;
  }
  return bytes;
}

std::uint32_t readout_u32le(const std::string& s, std::size_t off) {
  const auto byte = [&](std::size_t i) -> std::uint32_t {
    return static_cast<unsigned char>(s[i]);
  };
  return byte(off) | (byte(off + 1) << 8) | (byte(off + 2) << 16) |
         (byte(off + 3) << 24);
}

float readout_f32le(const std::string& s, std::size_t off) {
  const std::uint32_t bits = readout_u32le(s, off);
  float value = 0.0f;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

std::vector<std::string> distinct_vector_payloads(const std::string& bytes) {
  std::vector<std::string> payloads;
  constexpr std::size_t kHeader = 24;   // magic+version+dim+fmt+scale+crc
  constexpr std::size_t kDim = 256;
  std::size_t pos = 0;
  while ((pos = bytes.find("CVEC", pos)) != std::string::npos) {
    if (pos + kHeader + kDim * sizeof(float) <= bytes.size() &&
        readout_u32le(bytes, pos + 4) == 1 &&
        readout_u32le(bytes, pos + 8) == kDim &&
        readout_u32le(bytes, pos + 12) == 1) {          // fmt = f32
      const std::string payload =
          bytes.substr(pos + kHeader, kDim * sizeof(float));
      bool finite = true;
      double norm2 = 0.0;
      for (std::size_t i = 0; i < kDim; ++i) {
        const float v = readout_f32le(payload, i * sizeof(float));
        if (!std::isfinite(v)) {
          finite = false;
          break;
        }
        norm2 += static_cast<double>(v) * v;
      }
      if (finite && norm2 > 0.0) payloads.push_back(payload);
    }
    pos += 4;
  }
  std::sort(payloads.begin(), payloads.end());
  payloads.erase(std::unique(payloads.begin(), payloads.end()),
                 payloads.end());
  return payloads;
}

// The vendored artifact lives next to native_tests/ in the source tree; it is
// copied into the test's private CROW_HOME so the encoder ladder resolves the
// real Model2Vec model instead of the hash fallback.
ct::fs::path readout_model_source() {
  return ct::fs::path(CT_FIXTURE_DIR).parent_path().parent_path() / "models" /
         "potion-base-8M";
}

void install_vendored_model(const ct::fs::path& home) {
  static const struct {
    const char* name;
    const char* sha;
  } kFiles[] = {
      {"model.safetensors",
       "f65d0f325faadc1e121c319e2faa41170d3fa07d8c89abd48ca5358d9a223de2"},
      {"vocab.txt",
       "1394523a67ddd404a825428018c0582a6998bcfa044ecbcbf1f4d71adb94c61c"},
      {"config.json",
       "2a6ac0e9aaa356a68a5688070db78fc3a464fefe85d2f06a1905ce3718687553"},
  };
  const ct::fs::path src = readout_model_source();
  for (const auto& file : kFiles) {
    const ct::fs::path in = src / file.name;
    if (!ct::file_exists(in)) {
      CT_FAIL("vendored model file missing: " + ct::path_to_utf8(in));
    }
    const std::string bytes = ct::read_file(in);
    CT_EQ(ct::sha256_hex(bytes), std::string(file.sha));
    const ct::fs::path out = home / "models" / "potion-base-8M" / file.name;
    ct::write_file(out, bytes);
    CT_EQ(ct::sha256_file(out), std::string(file.sha));
  }
  // Structural check of the safetensors header: u64 header length, N bytes of
  // JSON describing the [29528, 256] F32 tensor, then exactly the payload
  // bytes, so the three digests above describe a loadable artifact.
  const std::string st = ct::read_file(
      home / "models" / "potion-base-8M" / "model.safetensors");
  CT_EQ(st.size(), std::size_t(30236760));
  std::uint64_t header_len = 0;
  for (int i = 7; i >= 0; --i) {
    header_len = (header_len << 8) | static_cast<unsigned char>(st[static_cast<std::size_t>(i)]);
  }
  CT_EQ(header_len, std::uint64_t(80));
  const std::string header =
      st.substr(8, static_cast<std::size_t>(header_len));
  CT_CONTAINS(header, "29528,256");
  CT_CONTAINS(header, "0,30236672");
  CT_EQ(std::size_t(8) + static_cast<std::size_t>(header_len) + std::size_t(30236672),
        st.size());
}

long long readout_clock_ns(const std::string& clock) {
  // Mirrors the platform clock the binary uses: now_time_ns() is
  // CROW_TEST_NOW * 1e9 rounded half-away-from-zero.
  const double nanos = std::stod(clock) * 1e9;
  return nanos < 0 ? static_cast<long long>(nanos - 0.5)
                   : static_cast<long long>(nanos + 0.5);
}

// --- Synthetic Model2Vec fixture (non-finite rejection) ---------------------
//
// A tiny but fully valid potion-base-8M-shaped artifact: one row per token,
// one-hot rows, safetensors header padded so the payload starts on a float
// boundary. `nan_token` names the row whose first float is replaced with a
// quiet NaN; pass "" for an all-finite control that is otherwise byte-identical
// up to that word. The vocab row order is the tensor row order, and the loader
// requires dim == 256 and equal row counts. Tests that need a malformed vocab
// overwrite vocab.txt afterwards: the tensor stays structurally valid, so the
// loader rejects the artifact for the vocab reason under test.
void write_synthetic_model_vocab(const ct::fs::path& home,
                                 const std::vector<std::string>& tokens,
                                 const std::string& nan_token,
                                 const std::string& line_ending,
                                 bool trailing_newline) {
  const ct::fs::path dir = home / "models" / "potion-base-8M";
  std::string vocab;
  for (const std::string& token : tokens) {
    vocab += token + line_ending;
  }
  if (!trailing_newline && !vocab.empty()) {
    vocab.erase(vocab.size() - line_ending.size());
  }
  ct::write_file(dir / "vocab.txt", vocab);

  const std::size_t kRows = tokens.size();
  constexpr std::size_t kDim = 256;
  std::string payload(kRows * kDim * sizeof(float), '\0');
  const auto put_word = [&](std::size_t row, std::size_t col, std::uint32_t bits) {
    std::memcpy(&payload[(row * kDim + col) * sizeof(float)], &bits, sizeof(bits));
  };
  for (std::size_t row = 0; row < kRows; ++row) {
    if (!nan_token.empty() && tokens[row] == nan_token) {
      put_word(row, 0, 0x7FC00000u);  // quiet NaN, little-endian
    } else {
      float one = 1.0f;
      std::uint32_t bits = 0;
      std::memcpy(&bits, &one, sizeof(bits));
      put_word(row, row, bits);  // one-hot at column row
    }
  }

  std::string header =
      "{\"embeddings\":{\"dtype\":\"F32\",\"shape\":[" +
      std::to_string(kRows) +
      ",256],"
      "\"data_offsets\":[0," +
      std::to_string(kRows * kDim * sizeof(float)) + "]}}";
  while ((8 + header.size()) % sizeof(float) != 0) {
    header.push_back(' ');  // pad so the payload starts on a float boundary
  }
  std::string st;
  const std::uint64_t header_len = header.size();
  for (int shift = 0; shift < 64; shift += 8) {
    st.push_back(static_cast<char>((header_len >> shift) & 0xFFu));
  }
  st += header;
  st += payload;
  ct::write_file(dir / "model.safetensors", st);
}

void write_synthetic_model(const ct::fs::path& home,
                           const std::string& nan_token) {
  write_synthetic_model_vocab(home, {"alpha", "bravo", "charlie", "delta"},
                              nan_token, "\n", true);
}

// entry_uid = sha256(reg|key|ns).substr(0, 12). With the harness's fixed
// CROW_TEST_NOW the tie-break order of an exact text tie is reproducible.
std::string readout_uid_order(const std::string& reg, const std::string& key_a,
                              const std::string& key_b,
                              const std::string& clock) {
  const long long ns = readout_clock_ns(clock);
  const std::string uid_a = ct::sha256_hex(reg + "|" + key_a + "|" +
                                           std::to_string(ns))
                                .substr(0, 12);
  const std::string uid_b = ct::sha256_hex(reg + "|" + key_b + "|" +
                                           std::to_string(ns))
                                .substr(0, 12);
  return uid_a < uid_b ? "ab" : "ba";
}

CT_TEST("tier3.brain.model2vec_multi_vector_register_readout", "tier3", "1",
        "two vectors in one register make the Model2Vec readout observable",
        {
          // Two rows with BIT-identical text-channel scores for the query:
          // same query-term counts in both keys and the same document length,
          // so the cosine half matches exactly and the two-row BM25
          // normalisation (hi == lo) gives both rows 1.0. The text-only
          // order is therefore the entry_uid tie-break, which the fixed
          // harness clock makes computable. The brain-on order can then only
          // come from the per-register Hopfield anchors. Those anchors are
          // content-determined when the register holds at least two distinct
          // vectors (non-degenerate centering); with a degenerate single-row
          // readout every anchor is zero and the brain-on order collapses
          // onto the clock-driven tie-break, which this test must catch.
          const std::string reg = "context";
          const std::string key_a = "kernel panic crash debugging";
          const std::string key_b = "kernel panic crash report";
          const std::string value_a = "alpha bravo charlie";
          const std::string value_b = "delta echo foxtrot";
          const std::string query = "kernel panic crash";
          const std::string t1 = "1763000000";

          auto order_of = [&](const Value& hints) {
            std::string order;
            for (std::size_t i = 0; i < hints.size(); ++i) {
              const std::string key = hints[i].at("key").as_string();
              if (key == key_a) {
                order.push_back('a');
              } else if (key == key_b) {
                order.push_back('b');
              } else {
                order.push_back('?');
              }
            }
            return order;
          };

          auto run_cycle = [&](const char* home_name, const std::string& clock,
                               std::string* on_order,
                               std::string* off_order) {
            ct::fs::path home = ctx.make_home(home_name);
            install_vendored_model(home);
            const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                     {"CROW_TEST_NOW", clock}};

            Value a = ctx.ingest(reg, key_a, value_a, {"--polarity", "1.0"},
                                 env);
            Value b = ctx.ingest(reg, key_b, value_b, {"--polarity", "1.0"},
                                 env);
            CT_EQ(a.at("status").as_string(), std::string("ingested"));
            CT_EQ(b.at("status").as_string(), std::string("ingested"));

            // Premise: two distinct, usable vectors landed for this register.
            const std::vector<std::string> vectors =
                distinct_vector_payloads(readout_home_db_bytes(home));
            CT_GE(vectors.size(), std::size_t(2));

            const std::vector<std::string> args = {
                "recall", "--query", query, "--top-k", "2", "--no-stats"};
            Value on = ctx.crow_json(args, env);
            ct::EnvList off_env = env;
            off_env.emplace_back("CROW_BRAIN", "0");
            Value off = ctx.crow_json(args, off_env);

            CT_EQ(on.size(), std::size_t(2));
            CT_EQ(off.size(), std::size_t(2));
            // The tie construction must hold on both channels.
            CT_NEAR(on[0].at("similarity").as_number(),
                    on[1].at("similarity").as_number(), 1e-9);
            CT_NEAR(off[0].at("similarity").as_number(),
                    off[1].at("similarity").as_number(), 1e-9);

            const std::string on_o = order_of(on);
            const std::string off_o = order_of(off);
            CT_TRUE(on_o == "ab" || on_o == "ba");
            CT_TRUE(off_o == "ab" || off_o == "ba");
            // Text-only ranking must break the exact tie by entry_uid, the
            // order computed from the clock - this validates the fixture.
            CT_EQ(off_o, readout_uid_order(reg, key_a, key_b, clock));
            *on_order = on_o;
            *off_order = off_o;
          };

          std::string on1;
          std::string off1;
          run_cycle("readout_a", t1, &on1, &off1);

          // A second, fresh home on a clock chosen so the entry_uid
          // tie-break flips: the control proves the tie-break input really
          // changed between the two cycles.
          const long long seconds1 = std::stoll(t1);
          std::string t2;
          for (int k = 1; k <= 240 && t2.empty(); ++k) {
            const std::string candidate =
                std::to_string(seconds1 + 60LL * static_cast<long long>(k));
            if (readout_uid_order(reg, key_a, key_b, candidate) != off1) {
              t2 = candidate;
            }
          }
          if (t2.empty()) {
            CT_FAIL("no clock within 240 minutes flips the uid tie-break");
          }

          std::string on2;
          std::string off2;
          run_cycle("readout_b", t2, &on2, &off2);

          CT_NE(off1, off2);  // control: the tie-break order flipped
          CT_EQ(on1, on2);    // the readout winner is content-determined
          ctx.report("model2vec readout orders: on=" + on1 + "/" + on2 +
                     " off=" + off1 + "/" + off2 + " clock2=" + t2);
        })

CT_TEST("tier3.brain.nonfinite_model_row_fails_closed", "tier3", "1",
        "a NaN in a row the encoder actually reads fail-closes the whole model "
        "onto the hash projection; unread rows change nothing",
        {
          const std::string clock = "1763000000";

          // The synthetic fixture is one-hot: model("alpha squad") is the exact
          // unit vector e_0 regardless of normalization rounding, so the
          // persisted CVEC key payload proves which encoder ran, independent
          // of the recall-side neural admission gates.
          const std::string e0(256 * sizeof(float), '\0');
          {
            const float one = 1.0f;
            std::memcpy(const_cast<char*>(e0.data()), &one, sizeof(one));
          }
          const auto db_bytes = [&](const ct::fs::path& home) {
            return readout_home_db_bytes(home);
          };

          // Homes: A/A_nm route the NaN row ("bravo") through the ingest key;
          // A2/B2/B2nm ingest a key that only ever touches good rows ("alpha")
          // against the NaN artifact (A2) and the byte-identical-except-NaN
          // finite control (B2, B2nm). One fixed clock makes entry_uid
          // tie-breaks reproducible.
          const ct::fs::path home_a = ctx.make_home("nonfinite_bad");
          const ct::fs::path home_a_nm = ctx.make_home("nonfinite_bad_nomodel");
          const ct::fs::path home_a2 = ctx.make_home("nonfinite_good_query");
          const ct::fs::path home_b2 = ctx.make_home("finite_good_query");
          const ct::fs::path home_b2_nm = ctx.make_home("finite_good_query_nomodel");
          write_synthetic_model(home_a, "bravo");
          write_synthetic_model(home_a_nm, "bravo");
          write_synthetic_model(home_a2, "bravo");
          write_synthetic_model(home_b2, "");
          write_synthetic_model(home_b2_nm, "");

          auto seed = [&](const ct::fs::path& home, const std::string& key,
                          bool no_model) {
            ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                               {"CROW_TEST_NOW", clock}};
            if (no_model) {
              env.emplace_back("CROW_NO_MODEL", "1");
            }
            const Value result = ctx.ingest("context", key, "charlie delta",
                                            {"--polarity", "1.0"}, env);
            CT_EQ(result.at("status").as_string(), std::string("ingested"));
          };
          auto recall_dump = [&](const ct::fs::path& home, const std::string& query,
                                 bool no_model) {
            ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                               {"CROW_TEST_NOW", clock}};
            if (no_model) {
              env.emplace_back("CROW_NO_MODEL", "1");
            }
            const ct::ProcResult r =
                ctx.crow({"recall", "--query", query, "--top-k", "2", "--no-stats"},
                         {}, env);
            ctx.expect_ok(r);
            return r.out;
          };

          seed(home_a, "bravo squad", false);
          seed(home_a_nm, "bravo squad", true);
          seed(home_a2, "alpha squad", false);
          seed(home_b2, "alpha squad", false);
          seed(home_b2_nm, "alpha squad", true);

          // Model engaged on the finite control, hash under CROW_NO_MODEL:
          // the key payload is the exact e_0 one-hot only when the model ran.
          CT_CONTAINS(db_bytes(home_b2), e0);
          CT_TRUE(db_bytes(home_b2_nm).find(e0) == std::string::npos);

          // Per-row semantics: the NaN artifact encodes good rows exactly like
          // the finite control (the bad row is never read, so nothing taints)...
          CT_CONTAINS(db_bytes(home_a2), e0);

          // ...while reading the NaN row fail-closes the whole model: the
          // "bravo squad" key would have persisted e_1 had the model run.
          const std::string e1(256 * sizeof(float), '\0');
          {
            const float one = 1.0f;
            std::memcpy(const_cast<char*>(e1.data()) + sizeof(float), &one,
                        sizeof(one));
          }
          CT_TRUE(db_bytes(home_a).find(e1) == std::string::npos);

          // Recall-surface behavior of the tainted pipeline: identical to the
          // CROW_NO_MODEL hash pipeline, with finite scores (no NaN poisoning).
          const std::string bad_model = recall_dump(home_a, "bravo", false);
          const std::string bad_hash = recall_dump(home_a_nm, "bravo", true);
          CT_EQ(bad_model, bad_hash);
          const Value bad_hits = ct::json::parse(bad_model);
          for (std::size_t i = 0; i < bad_hits.size(); ++i) {
            CT_TRUE(std::isfinite(bad_hits[i].at("similarity").as_number()));
          }

          // The good-row recalls of the NaN artifact and the finite control
          // agree end to end as well.
          CT_EQ(recall_dump(home_a2, "alpha", false),
                recall_dump(home_b2, "alpha", false));

          ctx.report("nonfinite row: e0 present for finite+untouched-NaN homes, "
                     "absent for touched-NaN and no-model homes; tainted recall "
                     "== no-model recall");
        })

CT_TEST("tier3.brain.real_model_cold_recall_deterministic", "tier3", "1",
        "with the vendored artifact installed, fresh-process recalls are "
        "byte-identical and the tie construction stays content-valid",
        {
          const ct::fs::path home = ctx.make_home("real_model_cold");
          install_vendored_model(home);
          const std::string clock = "1763000000";
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_TEST_NOW", clock}};

          const std::string reg = "context";
          const std::string key_a = "kernel panic crash debugging";
          const std::string key_b = "kernel panic crash report";
          const Value a = ctx.ingest(reg, key_a, "alpha bravo charlie",
                                     {"--polarity", "1.0"}, env);
          const Value b = ctx.ingest(reg, key_b, "delta echo foxtrot",
                                     {"--polarity", "1.0"}, env);
          CT_EQ(a.at("status").as_string(), std::string("ingested"));
          CT_EQ(b.at("status").as_string(), std::string("ingested"));
          // Two distinct neural payloads persisted: the encoder ran and the
          // vectors are the content-determined ones (SHA-pinned artifact).
          CT_GE(distinct_vector_payloads(readout_home_db_bytes(home)).size(),
                std::size_t(2));

          const std::vector<std::string> args = {
              "recall", "--query", "kernel panic crash", "--top-k", "2",
              "--no-stats"};
          const ct::ProcResult first = ctx.crow(args, {}, env);
          ctx.expect_ok(first);
          const ct::ProcResult second = ctx.crow(args, {}, env);
          ctx.expect_ok(second);
          // The core post-fix guarantee: per-row validation is deterministic,
          // so two cold processes agree byte for byte.
          CT_EQ(first.out, second.out);

          ct::EnvList off_env = env;
          off_env.emplace_back("CROW_BRAIN", "0");
          const ct::ProcResult off = ctx.crow(args, {}, off_env);
          ctx.expect_ok(off);
          const Value off_hits = ct::json::parse(off.out);
          std::string off_order;
          for (std::size_t i = 0; i < off_hits.size(); ++i) {
            const std::string key = off_hits[i].at("key").as_string();
            off_order += key == key_a ? "a" : (key == key_b ? "b" : "?");
          }
          // Text-only ranking must tie and break by entry_uid: validates that
          // the fixture really exercises the neural channel it encodes for.
          CT_EQ(off_order, readout_uid_order(reg, key_a, key_b, clock));

          const Value hits = ct::json::parse(first.out);
          for (std::size_t i = 0; i < hits.size(); ++i) {
            CT_TRUE(std::isfinite(hits[i].at("similarity").as_number()));
          }
          ctx.report("real-model cold recall deterministic across processes; "
                     "off-order matches uid tie-break");
        })

CT_TEST("tier3.brain.vocab_hash_row_alignment_and_error_paths", "tier3", "1",
        "the mapped hash-table vocabulary keeps file-order row alignment for "
        "any token order and line ending, keeps the first row of a duplicate "
        "token, and rejects blank/empty vocabs with the documented fail-closed "
        "hash fallback",
        {
          const std::string clock = "1763000000";
          // Deliberately NOT alphabetical: with sorted-order/file-order
          // confusion every row below would shift onto the wrong one-hot.
          const std::vector<std::string> tokens = {"zeta", "alpha", "mike",
                                                   "bravo", "delta"};
          const auto one_hot = [](std::size_t column) {
            std::string blob(256 * sizeof(float), '\0');
            const float one = 1.0f;
            std::memcpy(const_cast<char*>(blob.data()) + column * sizeof(float),
                        &one, sizeof(one));
            return blob;
          };
          const auto env_for = [&](const ct::fs::path& home, bool no_model) {
            ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                               {"CROW_TEST_NOW", clock}};
            if (no_model) {
              env.emplace_back("CROW_NO_MODEL", "1");
            }
            return env;
          };
          const auto db_bytes = [&](const ct::fs::path& home) {
            return readout_home_db_bytes(home);
          };
          const auto seed_all = [&](const ct::fs::path& home) {
            for (const std::string& token : tokens) {
              const Value result =
                  ctx.ingest("context", token, "corpus body " + token,
                             {"--polarity", "1.0"}, env_for(home, false));
              CT_EQ(result.at("status").as_string(), std::string("ingested"));
            }
          };

          const ct::fs::path home_lf = ctx.make_home("vocab_lf");
          const ct::fs::path home_crlf = ctx.make_home("vocab_crlf");
          const ct::fs::path home_noend = ctx.make_home("vocab_crlf_noend");
          const ct::fs::path home_dup = ctx.make_home("vocab_dup");
          const ct::fs::path home_blank = ctx.make_home("vocab_blank");
          const ct::fs::path home_empty = ctx.make_home("vocab_empty");
          const ct::fs::path home_nm = ctx.make_home("vocab_nomodel");
          const ct::fs::path home_nm2 = ctx.make_home("vocab_nomodel_empty");

          write_synthetic_model_vocab(home_lf, tokens, "", "\n", true);
          write_synthetic_model_vocab(home_crlf, tokens, "", "\r\n", true);
          write_synthetic_model_vocab(home_noend, tokens, "", "\r\n", false);
          // Duplicate "alpha" at rows 0 and 2: find must return the first.
          write_synthetic_model_vocab(home_dup,
                                      {"alpha", "bravo", "alpha", "delta",
                                       "zeta"},
                                      "", "\n", true);
          write_synthetic_model_vocab(home_blank, tokens, "", "\n", true);
          write_synthetic_model_vocab(home_empty, tokens, "", "\n", true);
          write_synthetic_model_vocab(home_nm, tokens, "", "\n", true);
          write_synthetic_model_vocab(home_nm2, tokens, "", "\n", true);
          // Malformed vocabs over a structurally valid 5-row tensor, so the
          // loader rejects for the vocab reason under test.
          ct::write_file(home_blank / "models" / "potion-base-8M" / "vocab.txt",
                         "zeta\nalpha\n\nbravo\ndelta\n");
          ct::write_file(home_empty / "models" / "potion-base-8M" / "vocab.txt",
                         "");

          // Row alignment: every single-token key persists its exact one-hot,
          // for LF, CRLF, and CRLF-without-a-trailing-newline vocab files.
          seed_all(home_lf);
          seed_all(home_crlf);
          seed_all(home_noend);
          for (std::size_t row = 0; row < tokens.size(); ++row) {
            CT_CONTAINS(db_bytes(home_lf), one_hot(row));
            CT_CONTAINS(db_bytes(home_crlf), one_hot(row));
            CT_CONTAINS(db_bytes(home_noend), one_hot(row));
          }

          // Cross-process parity of the three line-ending variants.
          const std::vector<std::string> args = {
              "recall", "--query", "alpha bravo", "--top-k", "5", "--no-stats"};
          const ct::ProcResult lf = ctx.crow(args, {}, env_for(home_lf, false));
          ctx.expect_ok(lf);
          const ct::ProcResult crlf =
              ctx.crow(args, {}, env_for(home_crlf, false));
          ctx.expect_ok(crlf);
          const ct::ProcResult noend =
              ctx.crow(args, {}, env_for(home_noend, false));
          ctx.expect_ok(noend);
          CT_EQ(lf.out, crlf.out);
          CT_EQ(lf.out, noend.out);

          // Duplicate token: "alpha" maps to row 0, never row 2.
          {
            const Value a =
                ctx.ingest("context", "alpha", "dup body",
                           {"--polarity", "1.0"}, env_for(home_dup, false));
            CT_EQ(a.at("status").as_string(), std::string("ingested"));
            const Value b =
                ctx.ingest("context", "bravo", "dup body",
                           {"--polarity", "1.0"}, env_for(home_dup, false));
            CT_EQ(b.at("status").as_string(), std::string("ingested"));
            const std::string bytes = db_bytes(home_dup);
            CT_CONTAINS(bytes, one_hot(0));
            CT_CONTAINS(bytes, one_hot(1));
            CT_TRUE(bytes.find(one_hot(2)) == std::string::npos);
          }

          // Blank line: open fails, the ladder falls back to the hash tier, no
          // one-hot payload is persisted (the hash projection is persisted
          // instead, identical to the no-model control), the documented reason
          // reaches stderr under CROW_DEBUG, and recall matches the control.
          {
            const Value seeded =
                ctx.ingest("context", "alpha", "blank body",
                           {"--polarity", "1.0"}, env_for(home_blank, false));
            CT_EQ(seeded.at("status").as_string(), std::string("ingested"));
            const Value seeded_nm =
                ctx.ingest("context", "alpha", "blank body",
                           {"--polarity", "1.0"}, env_for(home_nm, true));
            CT_EQ(seeded_nm.at("status").as_string(), std::string("ingested"));
            const std::string blank_bytes = db_bytes(home_blank);
            CT_TRUE(blank_bytes.find(one_hot(1)) == std::string::npos);
            CT_EQ(distinct_vector_payloads(blank_bytes),
                  distinct_vector_payloads(db_bytes(home_nm)));

            ct::EnvList debug_env = env_for(home_blank, false);
            debug_env.emplace_back("CROW_DEBUG", "1");
            const ct::ProcResult dump =
                ctx.crow({"recall", "--query", "alpha", "--top-k", "3",
                          "--no-stats"},
                         {}, debug_env);
            ctx.expect_ok(dump);
            CT_CONTAINS(dump.err, "vocab.txt has a blank line at row 3");
            const ct::ProcResult blank =
                ctx.crow({"recall", "--query", "alpha", "--top-k", "3",
                          "--no-stats"},
                         {}, env_for(home_blank, false));
            ctx.expect_ok(blank);
            const ct::ProcResult nm =
                ctx.crow({"recall", "--query", "alpha", "--top-k", "3",
                          "--no-stats"},
                         {}, env_for(home_nm, true));
            ctx.expect_ok(nm);
            CT_EQ(blank.out, nm.out);
          }

          // Empty file: same fail-closed surface with its own reason.
          {
            const Value seeded =
                ctx.ingest("context", "alpha", "empty body",
                           {"--polarity", "1.0"}, env_for(home_empty, false));
            CT_EQ(seeded.at("status").as_string(), std::string("ingested"));
            const Value seeded_nm2 =
                ctx.ingest("context", "alpha", "empty body",
                           {"--polarity", "1.0"}, env_for(home_nm2, true));
            CT_EQ(seeded_nm2.at("status").as_string(), std::string("ingested"));
            const std::string empty_bytes = db_bytes(home_empty);
            CT_TRUE(empty_bytes.find(one_hot(1)) == std::string::npos);
            CT_EQ(distinct_vector_payloads(empty_bytes),
                  distinct_vector_payloads(db_bytes(home_nm2)));
            ct::EnvList debug_env = env_for(home_empty, false);
            debug_env.emplace_back("CROW_DEBUG", "1");
            const ct::ProcResult dump =
                ctx.crow({"recall", "--query", "alpha", "--top-k", "3",
                          "--no-stats"},
                         {}, debug_env);
            ctx.expect_ok(dump);
            CT_CONTAINS(dump.err, "vocab.txt is empty");
          }

          ctx.report("vocab hash table: file-order one-hots exact for LF/CRLF/"
                     "no-trailing-newline; duplicate keeps first row; blank/"
                     "empty vocabs fail closed with documented diagnostics");
        })

CT_TEST("tier3.brain.zero_overlap_causal_association", "tier3", "2",
        "a causally related row with no shared words is admitted as a neural"
        " row with its true similarity", {
          // error -> fix -> principle, ingested in order so the temporal
          // synapse layer can wire the chain.
          ctx.ingest("bug", "linker failure",
                     "error LNK2019 unresolved external symbol",
                     {"--polarity", "-1.0"});
          ctx.ingest("arch", "link flags",
                     "add the missing library to the link flags",
                     {"--polarity", "1.0"});
          ctx.ingest("style", "verify dependencies",
                     "verify link dependencies before blaming the compiler",
                     {"--polarity", "1.0"});

          Value neural = ctx.crow_json({"recall", "--query", "LNK2019",
                                        "--top-k", "5", "--no-stats"});
          CT_GE(neural.size(), std::size_t(1));
          CT_EQ(neural[0].at("key").as_string(), std::string("linker failure"));

          int extra_rows = 0;
          int fix_index = -1;
          int principle_index = -1;
          for (std::size_t i = 0; i < neural.size(); ++i) {
            const std::string key = neural[i].at("key").as_string();
            if (key != "linker failure") ++extra_rows;
            if (key == "link flags") fix_index = static_cast<int>(i);
            if (key == "verify dependencies") principle_index =
                static_cast<int>(i);
            // Every returned row reports its own text similarity, never a
            // fabricated one.
            CT_GE(neural[i].at("similarity").as_number(), 0.0);
            CT_LE(neural[i].at("similarity").as_number(), 1.0);
          }
          CT_LE(extra_rows, 2);  // at most two neural-only rows
          CT_GE(fix_index, 0);
          CT_TRUE(neural[fix_index].at("similarity").as_number() < 0.35);
          if (principle_index >= 0) CT_LT(fix_index, principle_index);

          // CROW_BRAIN=0 must not admit anything below the text cutoff.
          Value text_only = ctx.crow_json(
              {"recall", "--query", "LNK2019", "--top-k", "5", "--no-stats"},
              {{"CROW_BRAIN", "0"}});
          CT_EQ(text_only.size(), std::size_t(1));
          CT_EQ(text_only[0].at("key").as_string(),
                std::string("linker failure"));
        })

CT_TEST("tier3.sleep.consolidation_is_idempotent", "tier3", "3",
        "32 new episodes make consolidation due and a repeated evolve is"
        " byte-identical", {
          ctx.ingest("arch", "core arch", "sqlite wal replaces the daemon",
                     {"--polarity", "1.0"});
          const long long base = 1763000000LL;
          for (int i = 0; i < 32; ++i) {
            ctx.set_now(base + i);
            ctx.ingest("context", "episode " + std::to_string(i),
                       "episode body for consolidation " + std::to_string(i),
                       {"--polarity", "1.0"});
          }
          // 25h later the automatic consolidation is due at session start.
          ctx.set_now(base + 32 + 25 * 3600);
          ctx.expect_ok(ctx.hook("session-start", "text", "{}"));

          Value first = ctx.admin("evolve");
          Value second = ctx.admin("evolve");
          CT_EQ(first.dump(), second.dump());
          CT_TRUE(first.at("candidates").is_array());
          CT_EQ(first.at("threshold_hits").as_int(), 3LL);

          CT_EQ(ctx.admin("diagnostics").at("total_rows").as_int(), 33LL);
        })

// -- install: adapter payloads --------------------------------------------

CT_TEST("tier3.install.adapters_preserve_user_content", "tier3", "1",
        "adapter deploys merge into user configs and a re-run is idempotent", {
          ct::fs::path cursor = ctx.deploy() / ".cursor";
          ct::write_file(cursor / "hooks.json",
                         "{\n  \"version\": 1,\n  \"foreignKey\": true,\n"
                         "  \"hooks\": {\"beforeShellExecution\": "
                         "[{\"command\": \"my-guard\"}]}\n}\n");
          ct::write_file(cursor / "mcp.json",
                         "{\"mcpServers\": {\"user-server\": "
                         "{\"url\": \"http://127.0.0.1:1\"}}}\n");
          ct::write_file(ctx.deploy() / ".clinerules", "MY OWN RULES\n");
          ct::write_file(ctx.deploy() / ".codex" / "AGENTS.md",
                         "user rules line\n");
          ct::write_file(ctx.deploy() / ".kimi-code" / "config.toml",
                         "model = \"k2\"\n");

          const char* tools =
              "cursor,cline,codex,zoo-code,kimi-code,antigravity,claude-code";
          ctx.expect_ok(ctx.crow(
              {"install", "--tools", tools, "--no-migrate"}));

          Value hooks = ct::json::parse(
              ct::read_file(cursor / "hooks.json"));
          CT_TRUE(hooks.at("foreignKey").as_bool());
          CT_TRUE(hooks.at("hooks").has("beforeShellExecution"));
          CT_CONTAINS(ct::read_file(cursor / "hooks.json"), "my-guard");

          // The binding contract splits two identities: the MCP server KEY
          // ("crow-memory") lives in mcp.json only, while hooks.json carries
          // whole-segment native hook COMMANDS. The installer rewrites the
          // template's legacy `python <CROW_HOME>/{bin,core}/crow_cli.py` into
          // `<CROW_BIN> hook <event> --format cursor` (is_crow_hook_command()
          // accepts both spellings so a Python-era install upgrades in place),
          // and nothing in the adapter template, the merge, or the oracle ever
          // writes the literal "crow-memory" into hooks.json. Asserting it there
          // demanded a string the product is forbidden to invent.
          const std::string deployed_hooks =
              ct::read_file(cursor / "hooks.json");
          for (const char* event :
               {"session-start", "pre-invocation", "post-tool"}) {
            CT_CONTAINS(deployed_hooks, std::string("hook ") + event +
                                            " --format cursor");
          }
          // Upgraded, not duplicated: no Python-era command survives.
          CT_NOT_CONTAINS(deployed_hooks, "crow_cli.py");
          CT_NOT_CONTAINS(deployed_hooks, "python");
          CT_NOT_CONTAINS(deployed_hooks, "crow_mcp_stdio");

          Value mcp = ct::json::parse(ct::read_file(cursor / "mcp.json"));
          CT_TRUE(mcp.at("mcpServers").has("user-server"));
          CT_TRUE(mcp.at("mcpServers").has("crow-memory"));

          const std::string clinerules =
              ct::read_file(ctx.deploy() / ".clinerules");
          CT_CONTAINS(clinerules, "MY OWN RULES");
          CT_EQ(count_of(clinerules, "<!-- >>> crow-memory v2 >>> -->"),
                std::size_t(1));
          CT_EQ(count_of(clinerules, "<!-- <<< crow-memory v2 <<< -->"),
                std::size_t(1));

          const std::string agents =
              ct::read_file(ctx.deploy() / ".codex" / "AGENTS.md");
          CT_CONTAINS(agents, "user rules line");
          CT_EQ(count_of(agents, "<!-- >>> crow-memory v2 >>> -->"),
                std::size_t(1));

          const std::string kimi =
              ct::read_file(ctx.deploy() / ".kimi-code" / "config.toml");
          CT_CONTAINS(kimi, "model = \"k2\"");
          CT_EQ(count_of(kimi, "# >>> crow-memory hooks v2 >>>"),
                std::size_t(1));

          CT_TRUE(ct::file_exists(ctx.deploy() / ".gemini" / "config" /
                                  "plugins" / "crow-memory" / "plugin.json"));
          CT_TRUE(ct::dir_exists(ctx.deploy() / ".claude" / "plugins" /
                                 "crow-memory"));

          // Second run: byte-identical files, no second marked block.
          const std::string hooks_before = ct::read_file(cursor / "hooks.json");
          const std::string rules_before = clinerules;
          ctx.expect_ok(ctx.crow(
              {"install", "--tools", tools, "--no-migrate"}));
          CT_EQ(ct::read_file(cursor / "hooks.json"), hooks_before);
          CT_EQ(ct::read_file(ctx.deploy() / ".clinerules"), rules_before);
        })

CT_TEST("tier3.install.broken_user_config_is_isolated", "tier3", "1",
        "a corrupt user config is backed up and rewritten without failing"
        " the other targets", {
          ct::fs::path cursor = ctx.deploy() / ".cursor";
          ct::write_file(cursor / "hooks.json", "{ this is not json");
          ct::ProcResult r = ctx.crow(
              {"install", "--tools", "cursor,codex", "--no-migrate"});
          ctx.expect_ok(r);
          CT_TRUE(ct::json::parse(ct::read_file(cursor / "hooks.json"))
                      .at("hooks")
                      .is_object());

          bool backup_found = false;
          for (const auto& entry : ct::list_dir(cursor)) {
            if (ct::contains(ct::path_to_utf8(entry.filename()),
                             "hooks.json.bak.")) {
              backup_found = true;
            }
          }
          CT_TRUE(backup_found);
          CT_TRUE(ct::file_exists(ctx.deploy() / ".codex" / "AGENTS.md"));
        })

CT_TEST("tier3.install.writes_no_legacy_crow_bin", "tier3", "1",
        "no crow.bin is produced anywhere in the home or deploy tree", {
          ctx.expect_ok(ctx.crow(
              {"install", "--tools", "cursor,codex", "--no-migrate"}));
          ctx.ingest("arch", "core arch", "sqlite wal replaces the daemon",
                     {"--polarity", "1.0"});
          ctx.crow_json({"recall", "--query", "sqlite wal", "--top-k", "2"});
          for (const ct::fs::path& root : {ctx.home(), ctx.deploy()}) {
            for (const auto& f : ct::walk_files(root)) {
              CT_NE(ct::lower(ct::path_to_utf8(f.filename())),
                    std::string("crow.bin"));
            }
          }
        })

// -- concurrency ----------------------------------------------------------

CT_TEST("tier3.concurrency.concurrent_hooks_stay_fail_open", "tier3", "1",
        "eight simultaneous post-tool hooks all exit 0 and the bank survives",
        {
          ctx.ingest("arch", "core arch", "sqlite wal replaces the daemon",
                     {"--polarity", "1.0"});
          const std::string payload =
              ct::obj({{"tool_input", ct::obj({{"command", Value::string("ctest")}})},
                       {"tool_response", ct::obj({{"exit_code", Value::integer(0)},
                                                  {"output", Value::string("ok")}})}})
                  .dump();
          std::atomic<int> failures{0};
          std::vector<std::thread> threads;
          for (int i = 0; i < 8; ++i) {
            threads.emplace_back([&] {
              try {
                ct::ProcResult r = ctx.hook("post-tool", "text", payload);
                if (r.exit_code != 0) failures.fetch_add(1);
              } catch (...) {
                failures.fetch_add(1);
              }
            });
          }
          for (auto& t : threads) t.join();
          CT_EQ(failures.load(), 0);

          Value diag = ctx.admin("diagnostics");
          CT_GE(diag.at("total_rows").as_int(), 1LL);
          Value hits = ctx.crow_json(
              {"recall", "--query", "sqlite wal daemon", "--top-k", "2"});
          CT_GE(hits.size(), std::size_t(1));
        })


// -- R4-C3: a cached read must never outlive a write from another process ----

CT_TEST("tier3.cache.cross_process_ingest_invalidates_session", "tier3", "1",
        "a row ingested by a separate crow process is visible to the next "
        "recall of a long-lived MCP session, and repeated recalls stay "
        "byte-identical", {
          ctx.ingest("context", "alpha note", "sqlite wal daemon memory body",
                     {"--polarity", "1.0"});
          auto session = ctx.mcp_session();
          session->write_line(
              ct::mcp_request(1, "initialize",
                              ct::obj({{"protocolVersion",
                                        Value::string("2025-03-26")}}))
                  .dump());
          std::string hello;
          CT_TRUE(session->read_line(&hello, 60000));

          const auto recall = [&session](int id) {
            session->write_line(
                ct::mcp_request(
                    id, "tools/call",
                    ct::obj({{"name", Value::string("crow_recall")},
                             {"arguments",
                              ct::obj({{"query",
                                        Value::string(
                                            "sqlite wal daemon memory body")},
                                       {"top_k", Value::integer(3)}})}}))
                    .dump());
            std::string line;
            CT_TRUE(session->read_line(&line, 60000));
            const Value resp = ct::json::parse(line);
            return ct::json::parse(
                resp.at("result").at("content")[0].at("text").as_string());
          };

          const Value first = recall(10);
          CT_EQ(first.size(), std::size_t(1));
          const Value second = recall(11);
          CT_EQ(first.dump(), second.dump());  // cached path == uncached path

          // A different OS process writes: PRAGMA data_version is the only
          // signal the session gets, so this pins the cross-process path.
          ctx.ingest("context", "beta note",
                     "sqlite wal daemon memory body topic",
                     {"--polarity", "1.0"});

          const Value third = recall(12);
          CT_EQ(third.size(), std::size_t(2));
          CT_TRUE(third.dump() != first.dump());

          session->close_stdin();
          int exit_code = -1;
          CT_TRUE(session->wait(60000, &exit_code));
          CT_EQ(exit_code, 0);
        })

// -- R4-C11: real-model English margin and Korean degradation --------------

CT_TEST("tier3.brain.real_model_english_association_margin", "tier3", "1",
        "with the vendored artifact installed, an English association is "
        "recalled first with a measured positive similarity margin "
        "(artifact-specific golden, not a semantic-quality claim)",
        {
          const ct::fs::path home = ctx.make_home("real_model_margin");
          install_vendored_model(home);
          const std::string clock = "1763000000";
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_TEST_NOW", clock}};
          const std::string reg = "context";
          const std::string target_key =
              "postgres connection pool exhausted under load";
          struct Row {
            const char* key;
            const char* value;
          };
          const Row rows[] = {
              {target_key.c_str(),
               "the database connection pool ran out of connections"},
              {"kubernetes pod crash loop backoff",
               "containers restart repeatedly"},
              {"banana bread recipe with walnuts",
               "bake at 180C for 40 minutes"},
              {"css flexbox centering trick",
               "use justify-content and align-items"},
          };
          for (const Row& row : rows) {
            const Value res = ctx.ingest(reg, row.key, row.value,
                                         {"--polarity", "1.0"}, env);
            CT_EQ(res.at("status").as_string(), std::string("ingested"));
          }
          // The vendored model really ran: at least two distinct real-model
          // vector payloads persisted (SHA-pinned artifact, not the hash).
          CT_GE(distinct_vector_payloads(readout_home_db_bytes(home)).size(),
                std::size_t(2));

          const Value hits =
              ctx.crow_json({"recall", "--query",
                             "database connection pool exhausted", "--top-k",
                             "4", "--no-stats"},
                            env);
          CT_GE(hits.size(), std::size_t(1));
          CT_EQ(hits[0].at("key").as_string(), target_key);
          const double best = hits[0].at("similarity").as_number();
          const double runner_up =
              hits.size() > 1 ? hits[1].at("similarity").as_number() : 0.0;
          CT_TRUE(std::isfinite(best));
          CT_TRUE(std::isfinite(runner_up));
          // Measured on this artifact (probe 2026-11-27): best 0.8536,
          // runner-up 0.0, margin 0.8536. The pinned floors sit well below
          // the measurement so a real regression fails, not the fixture.
          CT_GE(best, 0.50);
          CT_GE(best - runner_up, 0.30);

          // Text-only control: the same query still ranks the target first
          // with CROW_BRAIN=0, so the margin is not a neural-only artifact.
          ct::EnvList off_env = env;
          off_env.emplace_back("CROW_BRAIN", "0");
          const Value off_hits =
              ctx.crow_json({"recall", "--query",
                             "database connection pool exhausted", "--top-k",
                             "4", "--no-stats"},
                            off_env);
          CT_GE(off_hits.size(), std::size_t(1));
          CT_EQ(off_hits[0].at("key").as_string(), target_key);

          const auto fmt = [](double v) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.4f", v);
            return std::string(buf);
          };
          ctx.report("english margin measured: best=" + fmt(best) +
                     " runner_up=" + fmt(runner_up) +
                     " margin=" + fmt(best - runner_up));
        })

CT_TEST("tier3.brain.korean_model_vs_no_model_deterministic_degradation",
        "tier3", "1",
        "Korean recall with the vendored model is byte-deterministic across "
        "cold processes, CROW_NO_MODEL degrades to the hash encoder with "
        "the same defined finite results, and the two encoders persist "
        "different vectors (no Korean semantic-quality assertion)",
        {
          const ct::fs::path home_m = ctx.make_home("korean_model");
          const ct::fs::path home_n = ctx.make_home("korean_nomodel");
          install_vendored_model(home_m);
          const std::string clock = "1763000000";
          const ct::EnvList env_m = {{"CROW_HOME", ct::p2s(home_m)},
                                     {"CROW_TEST_NOW", clock}};
          ct::EnvList env_n = {{"CROW_HOME", ct::p2s(home_n)},
                               {"CROW_TEST_NOW", clock},
                               {"CROW_NO_MODEL", "1"}};
          const std::string key = "한국어 메모리 저장 테스트";
          const std::string value = "데이터베이스 연결 풀 고갈 해결 방법";

          const Value res_m = ctx.ingest("context", key, value,
                                         {"--polarity", "1.0"}, env_m);
          CT_EQ(res_m.at("status").as_string(), std::string("ingested"));
          const Value res_n = ctx.ingest("context", key, value,
                                         {"--polarity", "1.0"}, env_n);
          CT_EQ(res_n.at("status").as_string(), std::string("ingested"));

          // Degradation evidence: both encoders persisted real vectors for
          // the same Korean text, and they are different vectors - the
          // model path engaged on the model home, the hash projection ran
          // under CROW_NO_MODEL. Which one is "better" is not asserted.
          const auto model_payloads =
              distinct_vector_payloads(readout_home_db_bytes(home_m));
          const auto hash_payloads =
              distinct_vector_payloads(readout_home_db_bytes(home_n));
          CT_FALSE(model_payloads.empty());
          CT_FALSE(hash_payloads.empty());
          CT_TRUE(model_payloads != hash_payloads);

          const std::vector<std::string> args = {
              "recall", "--query", "한국어 메모리 저장", "--top-k", "2",
              "--no-stats"};
          const ct::ProcResult m1 = ctx.crow(args, {}, env_m);
          ctx.expect_ok(m1);
          const ct::ProcResult m2 = ctx.crow(args, {}, env_m);
          ctx.expect_ok(m2);
          CT_EQ(m1.out, m2.out);  // model path: cold-process deterministic

          const ct::ProcResult n1 = ctx.crow(args, {}, env_n);
          ctx.expect_ok(n1);
          const ct::ProcResult n2 = ctx.crow(args, {}, env_n);
          ctx.expect_ok(n2);
          CT_EQ(n1.out, n2.out);  // degraded hash path: same guarantee

          // Defined behavior on both sides: the row is retrievable with
          // finite, in-range scores. No ranking-quality comparison between
          // the encoders is made - that would be a semantic claim.
          for (const std::string* raw : {&m1.out, &n1.out}) {
            const Value hits = ct::json::parse(*raw);
            CT_GE(hits.size(), std::size_t(1));
            CT_EQ(hits[0].at("key").as_string(), key);
            const double sim = hits[0].at("similarity").as_number();
            CT_TRUE(std::isfinite(sim));
            CT_GE(sim, 0.0);
            CT_LE(sim, 1.0);
          }
          ctx.report("korean: model deterministic, hash deterministic, "
                     "payload sets differ (model=" +
                     ct::to_text(model_payloads.size()) + " hash=" +
                     ct::to_text(hash_payloads.size()) +
                     "), both retrieve with finite scores");
        })

}  // namespace
