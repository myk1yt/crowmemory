// U0 unit: universal language coverage and deep-surface black-box contract.
//
// Spec-blind: authored only from
// docs/261128_0002_session_universal-language-semantic/IMPLEMENTATION_PLAN.md
// (the v3 binding amendments supersede conflicting v2 wording). No production
// implementation or architect/research reasoning was read. Contract spellings
// the plan leaves unnamed are pinned here per the TEST_READY section 6 policy
// (the suite fails loudly if the implementation spells them differently):
//
//   * admin action name        : `coverage`  (CLI `admin --action coverage`,
//                                MCP crow_admin {action:"coverage"})
//   * explicit input adapter   : CROW_TEST_LOCALES, comma-separated BCP-47
//                                tags (fallback tier 1 "explicit test/operator
//                                input"; enumerate() has no parameters, so the
//                                operator input enters through the child env).
//                                Falsifiability (R3-01): the adapter must
//                                surface at least one valid tag NLS enumeration
//                                cannot produce, under a label distinct from the
//                                ambient tiers, and the adapter run is diffed
//                                against a baseline run without the env var.
//   * evidence ref grammar     : ^[a-z0-9][a-z0-9._:-]{0,62}$ (lowercase only,
//                                R3-16 pins the fixture's ref_grammar string to
//                                what valid_ref_id implements) with kinds
//                                exemplar:/token:/model:/eval:<para|cross>:n<N>/
//                                ci:/gate:pass (fixtures/universal/
//                                evidence_rung_cases.json is the normative
//                                table consumed by both ceiling tests)
//   * rung ladder is cumulative (R3-10): L(n) requires evidence for every
//     lower rung; competing eval cells resolve to the lower rung ("lower rung
//     wins conflicts"); parsed n is bounded (no integer-overflow path).
//   * rung floor (R3-03): every entry with any evidence is >= encodable and
//     every token:-evidenced entry is >= tokenizable, so the ladder cannot
//     collapse to enumerated; empty-evidence entries may stay enumerated.
//
// Expected red before the owning units land: everything that drives the
// `coverage` action, CROW_TEST_LOCALES, or `--deep`/`deep:true` (U1/U3/U5/U7b).
// The fixture-driven validator tests are the negative controls: they prove the
// gate logic rejects mutants without any production surface.
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "harness.hpp"
#include "multilingual_corpus.hpp"

#ifndef CT_FIXTURE_DIR
#error "CT_FIXTURE_DIR must point at native_tests/fixtures"
#endif

namespace {

using ct::json::Value;

// -- strict UTF-8 validation (the contract: every string is UTF-8) ----------
// R3-11: the suite's shared validator is reused, not forked;
// ct::ml_strict_utf8 also rejects U+FFFD, so lossy substitution fails loudly.
bool strict_utf8(const std::string& s) { return ct::ml_strict_utf8(s); }

bool is_alpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_alnum(char c) { return is_alpha(c) || is_digit(c); }

// Valid BCP-47 subset (the platform-accepted shape): primary subtag 2-8
// ALPHA, further subtags 1-8 alphanumerics, '-' separated, at most 8 subtags
// total (R3-14: empty subtags and unbounded subtag stuffing are rejected).
// Underscores, spaces, paths and every non-ASCII byte are outside the subset.
bool valid_tag(const std::string& tag) {
  if (tag.empty() || tag.size() > 64) return false;
  std::size_t i = 0;
  bool first = true;
  int subtags = 0;
  // i <= size so a trailing '-' ("en-") yields a zero-length final subtag
  // and is rejected like every other empty subtag.
  while (i <= tag.size()) {
    std::size_t j = tag.find('-', i);
    if (j == std::string::npos) j = tag.size();
    const std::size_t len = j - i;
    if (len == 0) return false;  // empty subtag: "en-", "en--US", leading '-'
    ++subtags;
    if (subtags > 8) return false;
    if (first) {
      if (len < 2 || len > 8) return false;
      for (std::size_t k = i; k < j; ++k)
        if (!is_alpha(tag[k])) return false;
      first = false;
    } else {
      if (len < 1 || len > 8) return false;
      for (std::size_t k = i; k < j; ++k)
        if (!is_alnum(tag[k])) return false;
    }
    i = j + 1;
  }
  return !first;
}

// scripts field: <=64 bytes, at most 8 ISO 15924 four-letter script codes
// separated by space, comma or semicolon (routing metadata only). R3-09: an
// empty scripts field is contract-legal (LOCALE_SSCRIPTS is legitimately empty
// for neutral/unspecialized locales), so the format is validated only when the
// field is non-empty; no minimum is fabricated.
bool valid_scripts(const std::string& scripts) {
  if (scripts.size() > 64) return false;
  int count = 0;
  std::size_t i = 0;
  while (i < scripts.size()) {
    while (i < scripts.size() && (scripts[i] == ' ' || scripts[i] == ',' ||
                                  scripts[i] == ';'))
      ++i;
    if (i >= scripts.size()) break;
    std::size_t j = i;
    while (j < scripts.size() && scripts[j] != ' ' && scripts[j] != ',' &&
           scripts[j] != ';')
      ++j;
    if (j - i != 4) return false;
    if (!is_alpha(scripts[i]) || !is_alpha(scripts[i + 1]) ||
        !is_alpha(scripts[i + 2]) || !is_alpha(scripts[i + 3]))
      return false;
    if (scripts[i] < 'A' || scripts[i] > 'Z') return false;
    for (std::size_t k = i + 1; k < j; ++k)
      if (scripts[k] < 'a' || scripts[k] > 'z') return false;
    ++count;
    if (count > 8) return false;
    i = j;
  }
  return count <= 8;
}

// Source labels and evidence refs are bounded enum/ref-id strings only:
// no prose, no paths, no URLs (see each validator for its exact alphabet).
// R3-16: this is exactly the fixture's pinned grammar
// ^[a-z0-9][a-z0-9._:-]{0,62}$ - uppercase is rejected here, and
// tier3.u5.evidence_rung_ceiling_cases asserts the fixture states the same
// grammar string.
bool valid_ref_id(const std::string& ref) {
  if (ref.empty() || ref.size() > 63) return false;
  const auto lower_alnum = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
  };
  if (!lower_alnum(ref[0])) return false;
  for (char c : ref) {
    if (lower_alnum(c) || c == '.' || c == '_' || c == ':' || c == '-') continue;
    return false;
  }
  return true;
}

// R3-15: the label rule is case-insensitive (fallback tiers are spelled
// "NLS", "CLDR", "POSIX" in the plan), while the length cap and the bounded
// enum character set (letters, digits, '_', '-') stay enforced.
bool valid_source_label(const std::string& src) {
  if (src.empty() || src.size() > 32) return false;
  if (!is_alpha(src[0])) return false;
  for (char c : src) {
    if (is_alpha(c) || is_digit(c) || c == '_' || c == '-') continue;
    return false;
  }
  return true;
}

// -- rung ladder -----------------------------------------------------------
const char* kRungs[6] = {"enumerated", "encodable",    "tokenizable",
                         "model-declared", "evaluated", "gate-passing"};

int rung_rank(const std::string& rung) {
  for (int i = 0; i < 6; ++i)
    if (rung == kRungs[i]) return i;
  return -1;
}

// Parsed evaluation-cell size for one metric. R3-07/R3-10: the digit tail is
// bounded (more than 9 digits is a rejected tail, never a wrapped int) and is
// accumulated in unsigned long long with an early exit once the count passes
// 200, so no grammar-legal ref can overflow the test binary into a false
// pass. Competing refs for the same metric resolve to the LOWER cell ("lower
// rung wins conflicts"): one stale eval:para:n150 ref caps the entry no matter
// how many inflated refs sit beside it.
int eval_cell_min_n(const std::vector<std::string>& refs, const char* metric) {
  const std::string prefix = std::string("eval:") + metric + ":n";
  int best = -1;
  for (const auto& ref : refs) {
    if (!ct::starts_with(ref, prefix)) continue;
    const std::string tail = ref.substr(prefix.size());
    if (tail.empty() || tail.size() > 9) continue;  // bounded digit run
    unsigned long long n = 0;
    bool digits = true;
    for (char c : tail) {
      if (!is_digit(c)) {
        digits = false;
        break;
      }
      n = n * 10ULL + static_cast<unsigned long long>(c - '0');
      if (n > 200ULL) break;  // early exit; only the >=200 decision matters
    }
    if (!digits) continue;
    const int v = (n > 200ULL) ? 201 : static_cast<int>(n);
    if (best < 0 || v < best) best = v;  // lower cell wins conflicts
  }
  return best;
}

bool eval_cell_at_least(const std::vector<std::string>& refs,
                        const char* metric) {
  return eval_cell_min_n(refs, metric) >= 200;
}

// R3-03 rung floor (driven by fixtures/universal/evidence_rung_cases.json):
// any non-empty evidence list proves at least `encodable`, `token:` evidence
// proves at least `tokenizable`, and empty evidence may stay `enumerated`.
std::string evidence_min_rung(const std::vector<std::string>& refs) {
  bool token = false;
  for (const auto& ref : refs) {
    if (ct::starts_with(ref, "token:")) token = true;
  }
  if (token) return "tokenizable";
  if (!refs.empty()) return "encodable";
  return "enumerated";
}

// The evidence ceiling (fixtures/universal/evidence_rung_cases.json is the
// normative table): the ladder is cumulative (R3-10) - L(n) requires evidence
// for every lower rung - evaluated and gate-passing require n>=200 on BOTH the
// para and cross cells plus CI evidence refs and the model declaration;
// otherwise the rung is capped below evaluated. Lower rung wins conflicts.
std::string evidence_max_rung(const std::vector<std::string>& refs) {
  bool exemplar = false, token = false, model = false, ci = false, gate = false;
  for (const auto& ref : refs) {
    if (ct::starts_with(ref, "exemplar:")) exemplar = true;
    if (ct::starts_with(ref, "token:")) token = true;
    if (ct::starts_with(ref, "model:")) model = true;
    if (ct::starts_with(ref, "ci:")) ci = true;
    if (ref == "gate:pass") gate = true;
  }
  const bool cells =
      eval_cell_at_least(refs, "para") && eval_cell_at_least(refs, "cross");
  // Cumulative: each rung implies the evidence of every rung below it, so a
  // bare "model:foo" cannot license an L3 claim while L1/L2 were never proven.
  int rank = 0;
  if (exemplar) rank = 1;
  if (rank >= 1 && token) rank = 2;
  if (rank >= 2 && model) rank = 3;
  if (rank >= 3 && ci && cells) rank = 4;
  if (rank >= 4 && gate) rank = 5;
  return kRungs[rank];
}

// -- misc helpers ----------------------------------------------------------
std::vector<std::string> sorted_keys(const Value& v) {
  std::vector<std::string> keys = v.keys();
  std::sort(keys.begin(), keys.end());
  return keys;
}

void expect_keys(const Value& v, std::vector<std::string> want,
                 const char* what) {
  if (!v.is_object()) CT_FAIL(std::string(what) + " is not a JSON object");
  std::sort(want.begin(), want.end());
  const std::vector<std::string> got = sorted_keys(v);
  if (got != want) {
    std::string detail = std::string(what) + " keys mismatch: got [";
    for (const auto& k : got) detail += k + ",";
    detail += "] want [";
    for (const auto& k : want) detail += k + ",";
    detail += "]";
    CT_FAIL(detail);
  }
}

// Privacy canaries (plan:67 "no paths/font families/host/user names or memory
// text"): the host name, the user name and a seeded memory-text canary must
// never appear in any captured coverage surface (R3-08). R3-26: canaries below
// a useful minimum length are skipped - a 1-3 character needle matches
// innocent text everywhere and proves nothing.
constexpr char kMemoryCanary[] = "u0-privacy-canary-7f3a9c-memory-text";
static_assert(sizeof(kMemoryCanary) - 1 >= 16,
              "the memory canary must be long enough to be a useful needle");
constexpr std::size_t kMinCanaryChars = 4;

std::vector<std::string> privacy_canaries() {
  std::vector<std::string> out;
  for (const char* var : {"COMPUTERNAME", "HOSTNAME", "USERNAME", "USER"}) {
    const char* v = std::getenv(var);
    if (v == nullptr || *v == '\0') continue;
    std::string s(v);
    if (s.size() < kMinCanaryChars) continue;  // R3-26: useful length only
    out.push_back(std::move(s));
  }
  out.push_back(kMemoryCanary);
  return out;
}

void expect_no_paths_fonts_or_prose_leaks(const std::string& raw) {
  CT_TRUE(strict_utf8(raw));
  const std::string hay = ct::lower(raw);  // lowered once (R3-08)
  const std::vector<std::string> needles = {
      "\\", "c:", "/users/", "/home/", ".ttf", ".otf", "font"};
  for (const std::string& needle : needles) {
    if (ct::contains(hay, needle))
      CT_FAIL("coverage output leaks [" + needle + "]");
  }
  for (const std::string& canary : privacy_canaries()) {
    if (ct::contains(hay, ct::lower(canary)))
      CT_FAIL("coverage output leaks host/user/memory canary [" + canary + "]");
  }
}

// Every captured CLI coverage surface runs the leak/privacy gate (R3-08).
Value coverage_cli(ct::Context& ctx, ct::EnvList env = {}) {
  const ct::ProcResult raw =
      ctx.crow({"admin", "--action", "coverage"}, {}, std::move(env));
  ctx.expect_ok(raw);
  expect_no_paths_fonts_or_prose_leaks(raw.out);
  return ct::json::parse(raw.out);
}

// Seeds the memory-text canary so every captured coverage surface can prove it
// never echoes ingested memory (plan:67, R3-08).
void seed_privacy_canary(ct::Context& ctx) {
  ctx.ingest("context", "privacy canary row", kMemoryCanary,
             {"--polarity", "1.0"});
}

Value coverage_mcp(ct::Context& ctx, ct::EnvList env = {}) {
  ct::McpResult r = ct::mcp_roundtrip(
      ctx, {ct::mcp_request(
               1, "tools/call",
               ct::obj({{"name", Value::string("crow_admin")},
                        {"arguments", ct::obj(
                                          {{"action", Value::string("coverage")}})}}))},
      std::move(env));
  CT_EQ(r.exit_code, 0);
  const Value& resp = ct::mcp_by_id(r, 1).at("result");
  CT_FALSE(resp.at("isError").as_bool());
  const std::string text = resp.at("content")[0].at("text").as_string();
  expect_no_paths_fonts_or_prose_leaks(text);  // R3-08: MCP surface too
  return ct::json::parse(text);
}

// Full crow-language-coverage/1 structural shape (v3 amendment: each locale
// entry is {tag,scripts,source,rung,evidence}).
// counts leaves: R3-22 accepts nested count objects and validates every leaf
// as a non-negative integer count; no flat-map shape is invented. Returns the
// number of leaves so the caller can require a non-empty counts object.
long long expect_counts_leaves(const Value& node, const std::string& path) {
  if (node.is_object()) {
    long long leaves = 0;
    for (const auto& [k, v] : node.members())
      leaves += expect_counts_leaves(v, path + "." + k);
    return leaves;
  }
  if (!node.is_number())
    CT_FAIL("snapshot.counts leaf " + path + " is not a number");
  CT_GE(node.as_number(), 0.0);
  CT_EQ(node.as_number(), static_cast<double>(node.as_int()));
  return 1;
}

// R3-03: snapshot.counts stays consistent with the document population
// whenever a leaf reports it (locales/entries/accepted, rejected).
void expect_counts_consistent(const Value& node, const std::string& prefix,
                              long long locales, long long rejected) {
  for (const auto& [k, v] : node.members()) {
    const std::string key = prefix.empty() ? k : prefix + "." + k;
    if (v.is_object()) {
      expect_counts_consistent(v, key, locales, rejected);
      continue;
    }
    const std::string lk = ct::lower(key);
    const bool locale_k = lk == "locales" || lk == "entries" || lk == "accepted";
    const bool reject_k = lk == "rejected";
    if (locale_k && v.as_int() != locales)
      CT_FAIL("snapshot.counts." + key + " inconsistent with locales");
    if (reject_k && v.as_int() != rejected)
      CT_FAIL("snapshot.counts." + key + " inconsistent with rejected_tags");
  }
}

void validate_coverage_document(const Value& doc) {
  expect_keys(doc, {"schema", "snapshot", "locales", "summary"}, "coverage");
  CT_EQ(doc.at("schema").as_string(), std::string("crow-language-coverage/1"));

  const Value& snap = doc.at("snapshot");
  expect_keys(snap, {"source_note", "counts", "rejected_tags"}, "snapshot");
  CT_TRUE(snap.at("source_note").is_string());
  CT_FALSE(snap.at("source_note").as_string().empty());
  CT_TRUE(snap.at("counts").is_object());
  CT_TRUE(snap.at("rejected_tags").is_array());

  const Value& locales = doc.at("locales");
  CT_TRUE(locales.is_array());
  // R3-03: an empty locale list is silent enumeration failure. The fallback
  // chain (explicit input -> NLS -> POSIX env -> generated CLDR universe)
  // always yields at least one locale, so the baseline is non-empty.
  CT_FALSE(locales.size() == 0);
  for (const auto& entry : locales.items()) {
    expect_keys(entry, {"tag", "scripts", "source", "rung", "evidence"},
                "locale entry");
    CT_TRUE(entry.at("tag").is_string());
    CT_TRUE(entry.at("scripts").is_string());
    CT_TRUE(entry.at("source").is_string());
    CT_TRUE(entry.at("rung").is_string());
    CT_FALSE(entry.at("rung").as_string().empty());
    CT_TRUE(entry.at("evidence").is_array());
    for (const auto& ref : entry.at("evidence").items())
      CT_TRUE(ref.is_string());
  }

  // R3-22 + R3-03: nested counts are accepted (leaves validated) and the
  // counts must stay consistent with the document population whenever they
  // report it.
  CT_GE(expect_counts_leaves(snap.at("counts"), "counts"), 1LL);
  expect_counts_consistent(snap.at("counts"), "",
                           static_cast<long long>(locales.size()),
                           static_cast<long long>(
                               snap.at("rejected_tags").size()));

  const Value& summary = doc.at("summary");
  expect_keys(summary, {"by_rung"}, "summary");
  std::vector<std::string> want_rungs(std::begin(kRungs), std::end(kRungs));
  expect_keys(summary.at("by_rung"), want_rungs, "summary.by_rung");
  for (const auto& [k, v] : summary.at("by_rung").members()) {
    CT_TRUE(v.is_number());
    CT_GE(v.as_int(), 0LL);
    CT_TRUE(rung_rank(k) >= 0);
  }
}

void expect_rung_accounting(const Value& doc) {
  const Value& locales = doc.at("locales");
  int counts[6] = {0, 0, 0, 0, 0, 0};
  for (const auto& entry : locales.items()) {
    const int rank = rung_rank(entry.at("rung").as_string());
    if (rank < 0) CT_FAIL("unknown rung: " + entry.at("rung").as_string());
    ++counts[rank];
  }
  long long sum = 0;
  for (int i = 0; i < 6; ++i) {
    const long long reported =
        doc.at("summary").at("by_rung").at(kRungs[i]).as_int();
    CT_EQ(reported, static_cast<long long>(counts[i]));
    sum += reported;
  }
  CT_EQ(sum, static_cast<long long>(locales.size()));
}

// -- universal corpus registry gate validator (R3-12) ----------------------
// Mirrors every gate named in fixtures/universal/corpus_registry_schema.json
// as a reusable, side-effect-free check so the delivered U5 registry path can
// be wired to the same function at U5 integration (delivered-registry wiring
// is explicitly owned by U5). Returns {accepted, reason}. R3-23: every member
// access is defensive - a malformed registry (missing claims/provenance or any
// other accessed member) produces a named rejection, never a JSON exception.
std::pair<bool, std::string> registry_gate_check(
    const Value& reg, const std::vector<std::string>& required_fields) {
  auto reject = [](const std::string& why) {
    return std::make_pair(false, why);
  };
  if (!reg.is_object()) return reject("registry is not an object");
  if (!reg.has("status") || !reg.at("status").is_string() ||
      reg.at("status").as_string() != "delivery")
    return reject("status is not delivery");
  if (!reg.has("languages")) return reject("missing languages member");
  const Value& langs = reg.at("languages");
  if (!langs.is_array()) return reject("languages is not an array");
  if (static_cast<long long>(langs.size()) < 30)
    return reject("fewer than 30 languages blocks completion");
  std::vector<std::string> families;
  std::vector<std::string> template_families;
  long long gate_passing = 0;
  for (const auto& lang : langs.items()) {
    for (const auto& f : required_fields) {
      if (!lang.has(f)) return reject("missing required field " + f);
    }
    if (!lang.at("license").is_string() || lang.at("license").as_string().empty())
      return reject("missing license");
    if (!lang.at("source").is_string() || lang.at("source").as_string().empty())
      return reject("missing source");
    const Value& prov = lang.at("provenance");
    if (!prov.is_object() || !prov.has("model_under_eval_authored"))
      return reject("provenance missing model_under_eval_authored");
    if (!prov.at("model_under_eval_authored").is_bool())
      return reject("provenance.model_under_eval_authored is not a boolean");
    if (prov.at("model_under_eval_authored").as_bool())
      return reject("model under evaluation authored expected answers");
    if (!lang.at("sample_counts").is_object())
      return reject("sample_counts is not an object");
    for (const auto& split : {"selection", "held_out"}) {
      if (!lang.at("sample_counts").has(split))
        return reject(std::string("sample_counts missing ") + split);
      const Value& cell = lang.at("sample_counts").at(split);
      if (!cell.is_object() || !cell.has("paraphrase") || !cell.has("cross"))
        return reject(std::string("sample_counts.") + split +
                      " missing paraphrase/cross");
      if (!cell.at("paraphrase").is_number() || !cell.at("cross").is_number())
        return reject(std::string("sample_counts.") + split +
                      " cells are not numbers");
      // exactly n=200 per metric cell (plan v3:32): missing cells are
      // failures and oversized cells break the frozen macro-averaging.
      if (cell.at("paraphrase").as_int() != 200 ||
          cell.at("cross").as_int() != 200)
        return reject("n must be exactly 200 per metric cell");
    }
    if (!lang.at("split_hashes").is_object() ||
        !lang.at("split_hashes").has("selection") ||
        !lang.at("split_hashes").has("held_out"))
      return reject("split_hashes missing selection/held_out");
    const Value& hashes = lang.at("split_hashes");
    if (!hashes.at("selection").is_string() || !hashes.at("held_out").is_string())
      return reject("split_hashes values are not strings");
    if (hashes.at("selection").as_string() ==
        hashes.at("held_out").as_string())
      return reject("selection and held-out splits leak (identical hashes)");
    if (!lang.at("leakage_audit").is_object())
      return reject("leakage_audit is not an object");
    const Value& leak = lang.at("leakage_audit");
    if (!leak.has("near_duplicate_pairs"))
      return reject("leakage_audit missing near_duplicate_pairs");
    if (!leak.at("near_duplicate_pairs").is_number())
      return reject("leakage_audit.near_duplicate_pairs is not a number");
    if (leak.at("near_duplicate_pairs").as_int() != 0)
      return reject("near-duplicate leakage not audited clean");
    // Template-family audit: one shared template family across languages is
    // the cross-lingual translation-leakage shape the audit exists to catch.
    for (const auto& key : {"index_template_families",
                            "query_template_families"}) {
      if (!leak.has(key))
        return reject(std::string("leakage_audit missing ") + key);
      if (!leak.at(key).is_array())
        return reject(std::string("leakage_audit.") + key + " is not an array");
      for (const auto& fam : leak.at(key).items()) {
        if (!fam.is_string())
          return reject(std::string("leakage_audit.") + key +
                        " entries are not strings");
        const std::string name = fam.as_string();
        if (std::find(template_families.begin(), template_families.end(),
                      name) != template_families.end())
          return reject("template families not pairwise distinct");
        template_families.push_back(name);
      }
    }
    // R3-25 (VP intent confirmed): typological_family is an explicit
    // structural typology-PROFILE label for diversity accounting, not a
    // genetic language family. The pairwise-distinct gate is retained as-is;
    // U5 documents each profile so diversity stays auditable. Never relax.
    if (!lang.at("typological_family").is_string())
      return reject("typological_family is not a string");
    const std::string family = lang.at("typological_family").as_string();
    if (std::find(families.begin(), families.end(), family) != families.end())
      return reject("typological families not pairwise distinct");
    families.push_back(family);
    if (!lang.has("claims")) return reject("missing claims member");
    if (!lang.at("claims").is_array())
      return reject("claims is not an array");
    if (!lang.has("ci_refs") || !lang.at("ci_refs").is_array())
      return reject("ci_refs missing or not an array");
    bool lang_gate_passing = false;
    for (const auto& claim : lang.at("claims").items()) {
      if (!claim.is_string()) return reject("claims entries are not strings");
      const std::string c = claim.as_string();
      if (c == "evaluated" || c == "gate-passing") {
        if (lang.at("ci_refs").size() == 0)
          return reject("L4/L5 claim without CI evidence refs");
      }
      if (c == "gate-passing") lang_gate_passing = true;
    }
    if (lang_gate_passing) ++gate_passing;
  }
  // GO gate: only enforced when the registry claims GO.
  if (reg.has("go_claimed")) {
    if (!reg.at("go_claimed").is_bool())
      return reject("go_claimed is not a boolean");
    if (reg.at("go_claimed").as_bool()) {
      if (gate_passing < 12)
        return reject("go claimed with fewer than 12 languages passing both "
                      "cells");
    }
  }
  return std::make_pair(true, std::string());
}

}  // namespace

// ============================================================ schema surface

CT_RESEARCH_TEST("tier2.cov.admin_coverage_schema_shape", "tier2", "U3",
        "admin --action coverage prints exactly the crow-language-coverage/1 "
        "document shape with bounded strict-UTF-8 strings and no path/font/"
        "host leaks", {
          seed_privacy_canary(ctx);
          const ct::ProcResult raw = ctx.crow({"admin", "--action", "coverage"});
          ctx.expect_ok(raw);
          expect_no_paths_fonts_or_prose_leaks(raw.out);
          const Value doc = ct::json::parse(raw.out);
          validate_coverage_document(doc);
          expect_rung_accounting(doc);
        })

CT_RESEARCH_TEST("tier2.cov.rung_vocabulary_exact", "tier2", "U3",
        "rung values are exactly enumerated/encodable/tokenizable/"
        "model-declared/evaluated/gate-passing and model-declared is never "
        "displayed as supported", {
          seed_privacy_canary(ctx);
          const Value doc = coverage_cli(ctx);
          validate_coverage_document(doc);
          for (const auto& entry : doc.at("locales").items()) {
            const std::string rung = entry.at("rung").as_string();
            CT_GE(rung_rank(rung), 0);
            CT_FALSE(ct::contains(rung, "supported"));
            CT_FALSE(ct::contains(rung, "font"));
            CT_FALSE(ct::contains(entry.at("scripts").as_string(), "font"));
            // Rung is the evidence ceiling: lower rung wins conflicts, so an
            // entry can never display more support than its evidence proves,
            // and `model-declared` (rank 3) is a declaration, not support.
            if (rung == "model-declared") {
              for (const auto& ref : entry.at("evidence").items()) {
                CT_FALSE(ct::contains(ref.as_string(), "supported"));
              }
            }
          }
          expect_rung_accounting(doc);
        })

CT_RESEARCH_TEST("tier2.cov.tag_and_script_caps", "tier2", "U1",
        "every tag and scripts string obeys the caps: tag<=64B validated "
        "BCP-47 subset (no empty subtags, <=8 subtags), scripts<=64B with "
        "<=8 ISO 15924 codes (empty scripts is contract-legal)", {
          seed_privacy_canary(ctx);
          const Value doc = coverage_cli(ctx);
          validate_coverage_document(doc);
          std::vector<std::string> seen;
          for (const auto& entry : doc.at("locales").items()) {
            const std::string tag = entry.at("tag").as_string();
            if (!valid_tag(tag)) CT_FAIL("invalid/capped tag: [" + tag + "]");
            if (!valid_scripts(entry.at("scripts").as_string()))
              CT_FAIL("invalid/capped scripts for tag " + tag + ": [" +
                      entry.at("scripts").as_string() + "]");
            if (std::find(seen.begin(), seen.end(), tag) != seen.end())
              CT_FAIL("duplicate locale entry: " + tag);
            seen.push_back(tag);
          }
          for (const auto& rej : doc.at("snapshot").at("rejected_tags").items()) {
            // A rejected tag is still a tag: the 64B cap and strict UTF-8
            // hold even for attacker-controlled OS/env strings.
            const std::string t = rej.as_string();
            CT_TRUE(strict_utf8(t));
            CT_LE(t.size(), std::size_t(64));
            CT_TRUE(std::find(seen.begin(), seen.end(), t) == seen.end());
          }
        })

CT_RESEARCH_TEST("tier2.cov.output_caps_4096_entries_1mib", "tier2", "U3",
        "the coverage document never exceeds 4096 locale entries or 1 MiB of "
        "output", {
          seed_privacy_canary(ctx);
          const ct::ProcResult raw = ctx.crow({"admin", "--action", "coverage"});
          ctx.expect_ok(raw);
          expect_no_paths_fonts_or_prose_leaks(raw.out);
          CT_LE(raw.out.size(), std::size_t(1048576));
          const Value doc = ct::json::parse(raw.out);
          CT_LE(doc.at("locales").size(), std::size_t(4096));
        })

// ========================================================== fallback labels

CT_RESEARCH_TEST("tier2.cov.fallback_source_labels_deterministic", "tier2", "U1",
        "every locale carries an explicit bounded source label, the snapshot "
        "carries a bounded source_note, and two runs are byte-identical", {
          seed_privacy_canary(ctx);
          const ct::ProcResult a = ctx.crow({"admin", "--action", "coverage"});
          const ct::ProcResult b = ctx.crow({"admin", "--action", "coverage"});
          ctx.expect_ok(a);
          ctx.expect_ok(b);
          expect_no_paths_fonts_or_prose_leaks(a.out);  // R3-08
          expect_no_paths_fonts_or_prose_leaks(b.out);
          CT_EQ(a.out, b.out);  // deterministic fallback; runtime data is
                                // never persisted between runs
          const Value doc = ct::json::parse(a.out);
          validate_coverage_document(doc);
          for (const auto& entry : doc.at("locales").items()) {
            const std::string src = entry.at("source").as_string();
            if (!valid_source_label(src))
              CT_FAIL("source label not an explicit bounded enum: [" + src +
                      "]");
          }
          const std::string note =
              doc.at("snapshot").at("source_note").as_string();
          CT_FALSE(note.empty());
          CT_TRUE(strict_utf8(note));
          // R3-22: no invented 512-byte note bound; the 1 MiB output cap is
          // the only size bound the contract states for this field.
          for (const auto& rej :
               doc.at("snapshot").at("rejected_tags").items()) {
            CT_LE(rej.as_string().size(), std::size_t(64));
            CT_TRUE(strict_utf8(rej.as_string()));
          }
        })

// ================================================================ attacks

CT_RESEARCH_TEST("tier2.cov.hostile_locale_env_attacks", "tier2", "U1",
        "hostile POSIX locale env values never crash coverage, never leak "
        "verbatim into locale tags and never break the caps", {
          seed_privacy_canary(ctx);
          const std::vector<std::string> hostile = {
              std::string(4096, 'x'),
              "../../../../Windows/System32/evil",
              "en\"},{\"schema\":\"fake",
              "xx-YY\r\nInjected: yes",
              "en-Latn-Latn-Latn-Latn-Latn-Latn-Latn-Latn-Latn",
              "toolonglanguagetag",
              "qps-ploc\xE2\x80\xAEgnp.exe",
          };
          for (const auto& payload : hostile) {
            ct::EnvList env;
            env.push_back({"LANG", payload});
            env.push_back({"LC_ALL", payload});
            env.push_back({"LC_CTYPE", payload});
            env.push_back({"LANGUAGE", payload});
            // The admin call is well-formed, so it must succeed: hostile
            // locale env degrades into the fallback tiers / rejected_tags,
            // never into a refusal or a crash (untrusted OS strings are
            // capped, not fatal), and never into a non-UTF-8 or non-JSON
            // stdout.
            const ct::ProcResult raw =
                ctx.crow({"admin", "--action", "coverage"}, {}, env);
            ctx.expect_ok(raw);
            CT_TRUE(strict_utf8(raw.out));
            expect_no_paths_fonts_or_prose_leaks(raw.out);  // R3-08
            const Value doc = ct::json::parse(raw.out);
            validate_coverage_document(doc);
            for (const auto& entry : doc.at("locales").items()) {
              const std::string tag = entry.at("tag").as_string();
              CT_NE(tag, payload);
              CT_TRUE(valid_tag(tag));
            }
            for (const auto& rej :
                 doc.at("snapshot").at("rejected_tags").items()) {
              CT_LE(rej.as_string().size(), std::size_t(64));
            }
            expect_rung_accounting(doc);
          }
        })

CT_RESEARCH_TEST("tier2.cov.explicit_input_adapter_tag_attacks", "tier2", "U1",
        "the explicit test/operator input adapter (CROW_TEST_LOCALES) is "
        "falsifiable: synthetic tags NLS cannot produce appear only with the "
        "env var, under one explicit-tier label distinct from the ambient "
        "tiers and with exclusive precedence; tag/script attacks never become "
        "locale entries and the 4096/1MiB caps hold", {
          seed_privacy_canary(ctx);

          // (a) R3-01: diff the adapter run against a baseline run without the
          // env var. The synthetic tags are a BCP-47-private-use-style tag and
          // a CLDR-plural-style synthetic tag; no NLS enumeration or generated
          // CLDR universe can produce either, so an implementation that
          // ignores the adapter cannot surface them.
          const ct::ProcResult base_raw =
              ctx.crow({"admin", "--action", "coverage"});
          ctx.expect_ok(base_raw);
          expect_no_paths_fonts_or_prose_leaks(base_raw.out);
          const Value base_doc = ct::json::parse(base_raw.out);
          validate_coverage_document(base_doc);

          // The env payload stays mixed-case (it must be accepted and
          // canonicalized); the emitted tags are the plan's canonical
          // lowercase forms (crow_locale.hpp Entry.tag contract, pinned by
          // the U1 white-box suite), so the comparisons below use the
          // canonical spellings.
          const std::string synth_env1 = "zz-Zzzz";
          const std::string synth_env2 = "qq-Qqqq-x-adapter";
          const std::string synth1 = "zz-zzzz";
          const std::string synth2 = "qq-qqqq-x-adapter";
          ct::EnvList ok_env;
          ok_env.push_back({"CROW_TEST_LOCALES", synth_env1 + "," + synth_env2});
          const Value ok_doc = coverage_cli(ctx, ok_env);
          validate_coverage_document(ok_doc);

          // Exclusive precedence: fallback tier 1 that enumerates yields
          // exactly its tags; the NLS/POSIX/CLDR tiers are not consulted.
          CT_EQ(ok_doc.at("locales").size(), std::size_t(2));
          std::string adapter_label;
          int found = 0;
          for (const auto& entry : ok_doc.at("locales").items()) {
            const std::string tag = entry.at("tag").as_string();
            if (tag != synth1 && tag != synth2)
              CT_FAIL("adapter run surfaced a non-explicit tag: " + tag);
            ++found;
            const std::string src = entry.at("source").as_string();
            CT_TRUE(valid_source_label(src));
            if (adapter_label.empty()) adapter_label = src;
            CT_EQ(src, adapter_label);
            for (const auto& b : base_doc.at("locales").items()) {
              CT_NE(tag, b.at("tag").as_string());      // baseline diff
              CT_NE(src, b.at("source").as_string());   // tier-distinct label
            }
          }
          CT_EQ(found, 2);

          // (b) tag/script attacks: nothing invalid becomes a locale entry,
          // and every attack payload is explicitly absent from `locales`
          // (R3-14: empty subtags and subtag stuffing fail the BCP-47 shape).
          const std::string oversized = std::string(65, 'a');
          const std::vector<std::string> attack_list = {
              "en_US_POSIX",
              "../../Windows/System32",
              "x\"y",
              "xx-YY\r\nInjected",
              "en-Latn-Latn-Latn-Latn-Latn-Latn-Latn-Latn-Latn",
              "toolonglanguagetag",
              oversized,
              "en-",
              "en--US",
          };
          CT_FALSE(valid_tag(attack_list[4]));  // 10-subtag stuffing
          CT_FALSE(valid_tag(attack_list[7]));  // empty trailing subtag
          CT_FALSE(valid_tag(attack_list[8]));  // empty interior subtag
          std::string attacks;
          for (std::size_t i = 0; i < attack_list.size(); ++i) {
            if (i > 0) attacks += ",";
            attacks += attack_list[i];
          }
          ct::EnvList bad_env;
          bad_env.push_back({"CROW_TEST_LOCALES", attacks});
          const Value bad_doc = coverage_cli(ctx, bad_env);
          validate_coverage_document(bad_doc);
          std::vector<std::string> bad_tags;
          for (const auto& entry : bad_doc.at("locales").items()) {
            const std::string tag = entry.at("tag").as_string();
            CT_TRUE(valid_tag(tag));
            CT_NE(tag, oversized);
            CT_FALSE(ct::contains(tag, ".."));
            CT_FALSE(ct::contains(tag, "_"));
            CT_FALSE(ct::contains(tag, "\r"));
            CT_FALSE(ct::contains(tag, "\n"));
            bad_tags.push_back(tag);
          }
          for (const auto& payload : attack_list) {
            if (std::find(bad_tags.begin(), bad_tags.end(), payload) !=
                bad_tags.end())
              CT_FAIL("attack payload became a locale entry: [" + payload +
                      "]");
          }
          for (const auto& rej :
               bad_doc.at("snapshot").at("rejected_tags").items()) {
            CT_LE(rej.as_string().size(), std::size_t(64));
            CT_TRUE(strict_utf8(rej.as_string()));
          }

          // (c) 4200 explicit compact valid unique three-letter primary
          // tags (algorithmic aaa..odometer, ~16.8 KB, inside the retained
          // 32767-byte env bound): the 4096-entry cap is genuinely reached.
          std::string bulk;
          int emitted = 0;
          for (char a = 'a'; a <= 'z' && emitted < 4200; ++a) {
            for (char b = 'a'; b <= 'z' && emitted < 4200; ++b) {
              for (char c = 'a'; c <= 'z' && emitted < 4200; ++c) {
                if (emitted > 0) bulk += ",";
                bulk += a;
                bulk += b;
                bulk += c;
                ++emitted;
              }
            }
          }
          CT_EQ(emitted, 4200);
          CT_TRUE(bulk.size() < 32767);
          ct::EnvList bulk_env;
          bulk_env.push_back({"CROW_TEST_LOCALES", bulk});
          const ct::ProcResult raw =
              ctx.crow({"admin", "--action", "coverage"}, {}, bulk_env);
          ctx.expect_ok(raw);
          expect_no_paths_fonts_or_prose_leaks(raw.out);  // R3-08
          CT_LE(raw.out.size(), std::size_t(1048576));
          const Value bulk_doc = ct::json::parse(raw.out);
          validate_coverage_document(bulk_doc);
          CT_EQ(bulk_doc.at("locales").size(), std::size_t(4096));
          expect_rung_accounting(bulk_doc);
        })

// ========================================================= rung ceilings

CT_RESEARCH_TEST("tier2.cov.rung_ceiling_requires_n200_ci", "tier2", "U5",
        "every entry's rung stays between its evidence floor and ceiling: any "
        "evidence proves >= encodable and token: evidence proves >= "
        "tokenizable (R3-03), while evaluated/gate-passing need n>=200 "
        "para+cross cells, CI refs and the model declaration (R3-10: the "
        "ladder is cumulative, lower rung wins conflicts)", {
          seed_privacy_canary(ctx);
          const Value doc = coverage_cli(ctx);
          validate_coverage_document(doc);
          for (const auto& entry : doc.at("locales").items()) {
            const std::string rung = entry.at("rung").as_string();
            std::vector<std::string> refs;
            for (const auto& ref : entry.at("evidence").items()) {
              const std::string s = ref.as_string();
              if (!valid_ref_id(s))
                CT_FAIL("evidence ref is not a bounded ref-id: [" + s + "]");
              refs.push_back(s);
            }
            const std::string ceiling = evidence_max_rung(refs);
            const std::string floor = evidence_min_rung(refs);
            const int claimed = rung_rank(rung);
            const int allowed = rung_rank(ceiling);
            const int required = rung_rank(floor);
            if (claimed > allowed) {
              CT_FAIL("rung ceiling violated for " + entry.at("tag").as_string() +
                      ": claims " + rung + " but evidence only proves " +
                      ceiling);
            }
            if (claimed < required) {
              // R3-03 lower bound (fixtures/universal/evidence_rung_cases.json
              // is the pinned driver): the ladder cannot collapse below what
              // the evidence proves.
              CT_FAIL("rung floor violated for " + entry.at("tag").as_string() +
                      ": claims " + rung + " but evidence proves at least " +
                      floor);
            }
            if (claimed >= rung_rank("evaluated")) {
              // n>=200 + CI evidence refs are mandatory at L4/L5.
              CT_TRUE(eval_cell_at_least(refs, "para"));
              CT_TRUE(eval_cell_at_least(refs, "cross"));
              bool ci = false;
              for (const auto& ref : refs)
                if (ct::starts_with(ref, "ci:")) ci = true;
              CT_TRUE(ci);
            }
          }
        })

// ============================================ native CLI / MCP parity + legacy

CT_RESEARCH_TEST("tier3.cov.native_cli_mcp_parity", "tier3", "U3",
        "the coverage document is byte-equivalent between CLI admin and the "
        "MCP crow_admin tool on the same home", {
          seed_privacy_canary(ctx);
          const Value cli = coverage_cli(ctx);
          const Value mcp = coverage_mcp(ctx);
          validate_coverage_document(cli);
          validate_coverage_document(mcp);
          CT_EQ(cli.dump(), mcp.dump());
        })

CT_RESEARCH_TEST("tier3.cov.legacy_and_unknown_action_rejected", "tier3", "U3",
        "the native CLI and native MCP reject legacy and unknown spellings of "
        "the `coverage` action as unknown (R3-05: the retired-Python "
        "CLI/MCP/admin and translated-legacy rejection of `coverage` is a "
        "Python-surface pin owned by the U3/U8 track; this harness runs no "
        "Python by policy). R3-15: the case-only variant is not asserted; "
        "case-separated spellings are genuinely different actions", {
          const std::vector<std::string> legacy = {
              "language_coverage", "coverage-v0", "coverage_v0",
              "crow-language-coverage"};
          for (const auto& action : legacy) {
            const ct::ProcResult r = ctx.crow({"admin", "--action", action});
            CT_FALSE(r.spawn_failed);
            CT_TRUE(r.exit_code == 1 || r.exit_code == 2);
            CT_FALSE(ct::contains(r.out, "crow-language-coverage/1"));

            ct::McpResult m = ct::mcp_roundtrip(
                ctx, {ct::mcp_request(
                         1, "tools/call",
                         ct::obj({{"name", Value::string("crow_admin")},
                                  {"arguments", ct::obj({{"action", Value::string(
                                                                        action)}})}}))});
            CT_EQ(m.exit_code, 0);
            const Value& resp = ct::mcp_by_id(m, 1).at("result");
            bool rejected = resp.has("isError") && resp.at("isError").as_bool();
            if (!rejected) {
              const std::string text =
                  resp.at("content")[0].at("text").as_string();
              rejected = ct::contains(text, "unknown") ||
                         ct::contains(ct::lower(text), "error") ||
                         ct::contains(text, "unsupported");
            }
            CT_TRUE(rejected);
            CT_FALSE(ct::contains(m.raw, "crow-language-coverage/1"));
          }
        })

// ============================================ universal corpus registry gates

CT_RESEARCH_TEST("tier3.u5.universal_corpus_registry_gates", "tier3", "U5",
        "the deterministic authoring template and validator prove the schema, "
        "provenance, split and leakage gates without fabricating language "
        "data", {
          const ct::fs::path dir =
              ct::path_from_utf8(CT_FIXTURE_DIR) / "universal";
          const Value schema =
              ct::json::parse(ct::read_file(dir / "corpus_registry_schema.json"));
          CT_EQ(schema.at("schema").as_string(),
                std::string("crow-universal-corpus/1"));
          const Value gates = schema.at("gates");
          // The fixture must pin the contract numbers, not invented ones.
          CT_EQ(gates.at("min_languages").as_int(), 30LL);
          CT_EQ(gates.at("min_samples_per_metric_cell").as_int(), 200LL);
          CT_EQ(gates.at("go_min_languages_passing_both_cells").as_int(), 12LL);
          CT_EQ(gates.at("max_near_duplicate_pairs").as_int(), 0LL);
          CT_TRUE(gates.at("requires_ci_refs_for_l4").as_bool());
          CT_TRUE(gates.at("split_hashes_must_differ").as_bool());
          CT_FALSE(gates.at("model_under_eval_authorship_allowed").as_bool());

          // The template is a placeholder skeleton only: 30 slots, empty text
          // arrays, "<...>" markers everywhere a human must fill data.
          const Value tpl =
              ct::json::parse(ct::read_file(dir / "authoring_template.json"));
          CT_EQ(tpl.at("status").as_string(), std::string("template"));
          CT_EQ(tpl.at("languages").size(), std::size_t(30));
          std::vector<std::string> want_fields;
          for (const auto& f :
               schema.at("language_entry_required_fields").items())
            want_fields.push_back(f.as_string());
          std::sort(want_fields.begin(), want_fields.end());
          for (const auto& lang : tpl.at("languages").items()) {
            const std::vector<std::string> have = sorted_keys(lang);
            for (const auto& f : want_fields) {
              if (std::find(have.begin(), have.end(), f) == have.end())
                CT_FAIL("template slot missing field " + f);
            }
            CT_TRUE(ct::starts_with(lang.at("iso_code").as_string(), "<"));
            const Value& texts = lang.at("texts");
            for (const auto& k : {"index", "query_paraphrase", "query_cross"}) {
              (void)k;
              CT_EQ(texts.at(k).size(), std::size_t(0));
            }
          }

          // Gate proofs on synthetic structural instances (numbers, booleans
          // and hashes only - never language data). R3-12: the validator is
          // the reusable registry_gate_check above, and every gate named in
          // corpus_registry_schema.json has a mutant here.
          auto make_registry = [&](int languages, int n, bool ci,
                                   bool diff_hashes, int dup, bool model_wrote,
                                   bool license, bool distinct_families,
                                   const std::vector<std::string>& claims,
                                   int gate_passing_langs = 0,
                                   bool go_claimed = false,
                                   bool shared_template = false,
                                   bool drop_claims = false,
                                   bool drop_prov_flag = false) {
            Value reg = Value::object();
            reg.set("schema", Value::string("crow-universal-corpus/1"));
            reg.set("status", Value::string("delivery"));
            reg.set("go_claimed", Value::boolean(go_claimed));
            Value arr = Value::array();
            for (int i = 0; i < languages; ++i) {
              Value lang = Value::object();
              lang.set("iso_code",
                       Value::string("ql" + std::to_string(100 + i)));
              lang.set("language_name", Value::string("structural slot " +
                                                     std::to_string(i)));
              lang.set("typological_family",
                       Value::string(distinct_families
                                         ? "family-" + std::to_string(i)
                                         : "shared-family"));
              lang.set("script_families",
                       ct::obj({{"0", Value::string("Zyyy")}}));
              lang.set("source", Value::string("licensed source record"));
              lang.set("license",
                       Value::string(license ? "CC-BY-4.0" : ""));
              Value prov = Value::object();
              prov.set("author_kind", Value::string("human"));
              if (!drop_prov_flag)
                prov.set("model_under_eval_authored",
                         Value::boolean(model_wrote));
              prov.set("translation_author", Value::string("human translator"));
              lang.set("provenance", prov);
              Value counts = Value::object();
              for (const auto& split : {"selection", "held_out"}) {
                Value cell = Value::object();
                cell.set("paraphrase", Value::integer(n));
                cell.set("cross", Value::integer(n));
                counts.set(split, cell);
              }
              lang.set("sample_counts", counts);
              Value hashes = Value::object();
              hashes.set("selection",
                         Value::string(diff_hashes ? "aaaa" : "same"));
              hashes.set("held_out",
                         Value::string(diff_hashes ? "bbbb" : "same"));
              lang.set("split_hashes", hashes);
              Value leak = Value::object();
              leak.set("near_duplicate_pairs", Value::integer(dup));
              Value idx_fams = Value::array();
              Value qry_fams = Value::array();
              if (shared_template) {
                idx_fams.push(Value::string("shared-template-family"));
                qry_fams.push(Value::string("shared-query-family"));
              }
              leak.set("index_template_families", idx_fams);
              leak.set("query_template_families", qry_fams);
              lang.set("leakage_audit", leak);
              Value ci_refs = Value::array();
              if (ci) ci_refs.push(Value::string("ci:bootstrap95"));
              lang.set("ci_refs", ci_refs);
              Value lang_claims = Value::array();
              std::vector<std::string> use_claims = claims;
              if (i < gate_passing_langs)
                use_claims = {"evaluated", "gate-passing"};
              for (const auto& c : use_claims) lang_claims.push(Value::string(c));
              if (!drop_claims) lang.set("claims", lang_claims);
              arr.push(lang);
            }
            reg.set("languages", arr);
            return reg;
          };

          auto expect_reject = [&](const Value& reg, const char* what) {
            const auto [ok, err] = registry_gate_check(reg, want_fields);
            if (ok) CT_FAIL(std::string("validator accepted a mutant: ") + what);
            CT_FALSE(err.empty());
          };

          const Value good = make_registry(30, 200, true, true, 0, false, true,
                                           true, {});
          CT_TRUE(registry_gate_check(good, want_fields).first);
          expect_reject(make_registry(29, 200, true, true, 0, false, true, true,
                                      {}),
                        "29 languages");
          expect_reject(make_registry(30, 199, true, true, 0, false, true, true,
                                      {}),
                        "n=199 cell");
          expect_reject(make_registry(30, 5000, true, true, 0, false, true,
                                      true, {}),
                        "n=5000 cell (exactly n=200, plan v3:32)");
          expect_reject(make_registry(30, 200, false, true, 0, false, true,
                                      true, {"evaluated"}),
                        "L4 claim without CI refs");
          expect_reject(make_registry(30, 200, true, false, 0, false, true,
                                      true, {}),
                        "identical split hashes");
          expect_reject(make_registry(30, 200, true, true, 1, false, true, true,
                                      {}),
                        "near-duplicate leakage");
          expect_reject(make_registry(30, 200, true, true, 0, true, true, true,
                                      {}),
                        "model-under-evaluation authorship");
          expect_reject(make_registry(30, 200, true, true, 0, false, false,
                                      true, {}),
                        "missing license");
          expect_reject(make_registry(30, 200, true, true, 0, false, true,
                                      false, {}),
                        "non-distinct typological families");
          expect_reject(make_registry(30, 200, true, true, 0, false, true, true,
                                      {}, 0, false, true),
                        "shared template family across languages");
          // GO gate (go_min_languages_passing_both_cells): falsifiable only
          // when the registry claims GO - 11 passing languages are rejected,
          // 12 pass, and no GO claim leaves the gate unasserted.
          expect_reject(make_registry(30, 200, true, true, 0, false, true, true,
                                      {}, 11, true),
                        "GO claimed with 11 gate-passing languages");
          CT_TRUE(registry_gate_check(
                      make_registry(30, 200, true, true, 0, false, true, true,
                                    {}, 12, true),
                      want_fields)
                      .first);
          CT_TRUE(registry_gate_check(
                      make_registry(30, 200, true, true, 0, false, true, true,
                                    {}, 11, false),
                      want_fields)
                      .first);
          // R3-23: malformed registries produce named rejections, never
          // exceptions from missing claims/provenance members.
          expect_reject(make_registry(30, 200, true, true, 0, false, true, true,
                                      {}, 0, false, false, true, false),
                        "language missing claims member");
          expect_reject(make_registry(30, 200, true, true, 0, false, true, true,
                                      {}, 0, false, false, false, true),
                        "provenance missing model_under_eval_authored");
          CT_EQ(gates.at("exact_samples_per_metric_cell").as_int(), 200LL);
          CT_TRUE(gates.at("template_families_must_be_pairwise_distinct")
                      .as_bool());
          CT_EQ(gates.at("go_claim_field").as_string(),
                std::string("go_claimed"));
        })

// R8-03 (corpus part): the DELIVERED U5 registry is loaded from fixtures
// and driven through the same reusable registry_gate_check. Missing files
// or language dirs are loud failures, never skips. The Python validator
// (scripts/universal_eval/validate_u5.py) is the full gate and runs at
// unit/final close; this native test pins the delivered registry to the
// authoritative C++ checker so a hand-edited or half-delivered registry
// cannot pass unnoticed.
CT_RESEARCH_TEST("tier3.u5.delivered_corpus_registry_gate", "tier3", "U5",
        "the delivered universal/corpus_registry.json loads, every language "
        "directory and every per-language corpus file exists on disk, the "
        "attribution is present, and registry_gate_check accepts the "
        "delivery", {
          const ct::fs::path dir =
              ct::path_from_utf8(CT_FIXTURE_DIR) / "universal";
          const ct::fs::path reg_path = dir / "corpus_registry.json";
          CT_TRUE(ct::file_exists(reg_path));
          const Value reg = ct::json::parse(ct::read_file(reg_path));
          CT_EQ(reg.at("schema").as_string(),
                std::string("crow-universal-corpus/1"));
          CT_EQ(reg.at("status").as_string(), std::string("delivery"));
          // attribution + provenance must survive with the delivery
          CT_FALSE(reg.at("sources").at("attribution").as_string().empty());
          CT_FALSE(reg.at("sources").at("license").as_string().empty());

          const Value schema =
              ct::json::parse(ct::read_file(dir / "corpus_registry_schema.json"));
          std::vector<std::string> want_fields;
          for (const auto& f :
               schema.at("language_entry_required_fields").items())
            want_fields.push_back(f.as_string());

          const char* kFiles[] = {
              "texts.json",          "tatoeba_ids.json",
              "selection.paraphrase.json", "held_out.paraphrase.json",
              "selection.cross.json",      "held_out.cross.json",
              "unrelated.json"};
          CT_TRUE(reg.at("languages").size() >= 30);
          for (const auto& lang : reg.at("languages").items()) {
            const std::string iso = lang.at("iso_code").as_string();
            const ct::fs::path ldir = dir / "corpus" / iso;
            CT_TRUE(ct::dir_exists(ldir));
            for (const auto* f : kFiles) {
              CT_TRUE(ct::file_exists(ldir / f));
            }
          }
          const auto [ok, err] = registry_gate_check(reg, want_fields);
          if (!ok) CT_FAIL("delivered registry rejected: " + err);
        })

CT_RESEARCH_TEST("tier3.u5.evidence_rung_ceiling_cases", "tier3", "U5",
        "the rung-ladder validator matches every pinned evidence case in both "
        "directions (ceiling and the R3-03 floor), including the cumulative-"
        "ladder, lower-cell-wins and bounded-n mutants", {
          const Value cases = ct::json::parse(
              ct::read_file(ct::path_from_utf8(CT_FIXTURE_DIR) / "universal" /
                            "evidence_rung_cases.json"));
          CT_EQ(cases.at("schema").as_string(),
                std::string("crow-coverage-evidence-cases/1"));
          // R3-16: the fixture's grammar string is exactly what valid_ref_id
          // implements - the two can never drift apart silently.
          CT_EQ(cases.at("ref_grammar").as_string(),
                std::string("^[a-z0-9][a-z0-9._:-]{0,62}$"));
          CT_EQ(cases.at("rung_order").size(), std::size_t(6));
          for (std::size_t i = 0; i < 6; ++i) {
            CT_EQ(cases.at("rung_order")[i].as_string(),
                  std::string(kRungs[i]));
          }
          int checked = 0;
          bool saw_exemplar_floor = false;
          bool saw_token_floor = false;
          for (const auto& c : cases.at("cases").items()) {
            std::vector<std::string> refs;
            for (const auto& ref : c.at("evidence").items()) {
              CT_TRUE(valid_ref_id(ref.as_string()));
              refs.push_back(ref.as_string());
            }
            const std::string got = evidence_max_rung(refs);
            if (got != c.at("max_rung").as_string()) {
              CT_FAIL("evidence case " + c.at("id").as_string() + ": ceiling " +
                      got + " != pinned " + c.at("max_rung").as_string());
            }
            // R3-03: the floor is pinned alongside the ceiling so the ladder
            // cannot collapse to enumerated.
            CT_TRUE(c.has("min_rung"));
            const std::string floor = evidence_min_rung(refs);
            if (floor != c.at("min_rung").as_string()) {
              CT_FAIL("evidence case " + c.at("id").as_string() + ": floor " +
                      floor + " != pinned " + c.at("min_rung").as_string());
            }
            if (c.at("id").as_string() == "exemplar_only_encodable" &&
                c.at("min_rung").as_string() == "encodable")
              saw_exemplar_floor = true;
            if (c.at("id").as_string() == "token_evidence_tokenizable" &&
                c.at("min_rung").as_string() == "tokenizable")
              saw_token_floor = true;
            ++checked;
          }
          CT_GE(checked, 11);
          // The pinned positive rung cases the live floor assertion is driven
          // by: one locale at encodable from exemplar: evidence and one at
          // tokenizable from token: evidence.
          CT_TRUE(saw_exemplar_floor);
          CT_TRUE(saw_token_floor);
        })

CT_RESEARCH_TEST("tier3.u5.frozen_corpus_byte_identity", "tier3", "1",
        "the frozen 15-language corpus and its goldens stay byte-identical "
        "while the universal corpus is authored separately", {
          struct Pin {
            const char* rel;
            const char* sha;
          };
          const Pin pins[] = {
              {"multilingual/corpus.json",
               "4bac831f942ac576dbe87c0b233de80af3ccf3a81c0eb0b33a9cbf67a61a1051"},
              {"multilingual/goldens_token_ids.json",
               "9265ddef5fdc4ebe25d82c6e52edeaa4ec6892e92661251e8c294bdd04024fc0"},
              {"multilingual/goldens_vectors.json",
               "6d873b48820fcfa0190edd49d17e74814c4900ee201a29db186a0827891bea31"},
              {"multilingual/legacy_native_v15/crow.db",
               "2c91b02cc4b705f553fa2b57d60af8e616e35cca6a30433698517da4ae5342e9"},
          };
          for (const auto& pin : pins) {
            const ct::fs::path p =
                ct::path_from_utf8(CT_FIXTURE_DIR) / ct::path_from_utf8(pin.rel);
            CT_TRUE(ct::file_exists(p));
            CT_EQ(ct::sha256_file(p), std::string(pin.sha));
          }
        })

// ==================================================== deep surface contract

namespace {

const std::vector<std::string> kHintFields = {
    "confidence", "entry_uid", "key",   "project",
    "register",   "similarity", "stance", "value"};

void expect_hint_shape(const Value& hints) {
  CT_TRUE(hints.is_array());
  CT_GE(hints.size(), std::size_t(1));
  for (const auto& h : hints.items()) {
    std::vector<std::string> keys = h.keys();
    std::sort(keys.begin(), keys.end());
    std::vector<std::string> want = kHintFields;
    std::sort(want.begin(), want.end());
    if (keys != want) CT_FAIL("hint keys drifted from the 8 public fields");
  }
}

Value mcp_recall(ct::Context& ctx, int id, const std::string& query,
                 bool has_deep, bool deep, ct::EnvList env = {}) {
  Value args = Value::object();
  args.set("query", Value::string(query));
  args.set("top_k", Value::integer(3));
  if (has_deep) args.set("deep", Value::boolean(deep));
  ct::McpResult r = ct::mcp_roundtrip(
      ctx, {ct::mcp_request(id, "tools/call",
                            ct::obj({{"name", Value::string("crow_recall")},
                                     {"arguments", args}}))},
      std::move(env));
  CT_EQ(r.exit_code, 0);
  const Value& resp = ct::mcp_by_id(r, id).at("result");
  CT_FALSE(resp.at("isError").as_bool());
  const std::string text = resp.at("content")[0].at("text").as_string();
  CT_TRUE(strict_utf8(text));  // R3-11: every captured surface
  return ct::json::parse(text);
}

}  // namespace

CT_RESEARCH_TEST("tier2.deep.default_off_surface_unchanged", "tier2", "U7b",
        "deep is default-off: default CLI output is stable around deep calls, "
        "deep:false equals no flag, and hint keys never change", {
          ctx.ingest("style", "deep default probe",
                     "use snake_case for python names", {"--polarity", "1.0"});
          ctx.ingest("context", "deep parity row", "run pytest before release",
                     {"--polarity", "1.0"});
          const std::string query = "python naming snake_case";

          const ct::ProcResult d0 =
              ctx.crow({"recall", "--query", query, "--top-k", "3", "--no-stats"});
          ctx.expect_ok(d0);
          CT_TRUE(strict_utf8(d0.out));  // R3-11
          const Value hints0 = ct::json::parse(d0.out);
          expect_hint_shape(hints0);

          // The deep option is accepted and keeps the identical hint shape.
          const ct::ProcResult deep =
              ctx.crow({"recall", "--query", query, "--top-k", "3",
                        "--no-stats", "--deep"});
          ctx.expect_ok(deep);
          CT_TRUE(strict_utf8(deep.out));  // R3-11
          expect_hint_shape(ct::json::parse(deep.out));

          // Default surface untouched by the deep call (deep scores are
          // ephemeral; no persisted mode switch).
          const ct::ProcResult d1 =
              ctx.crow({"recall", "--query", query, "--top-k", "3", "--no-stats"});
          ctx.expect_ok(d1);
          CT_TRUE(strict_utf8(d1.out));  // R3-11
          CT_EQ(d1.out, d0.out);

          // MCP: deep:false is transport-identical to the default call.
          const Value off = mcp_recall(ctx, 1, query, true, false);
          const Value dflt = mcp_recall(ctx, 2, query, false, false);
          expect_hint_shape(off);
          CT_EQ(off.dump(), dflt.dump());

          const Value deep_mcp = mcp_recall(ctx, 3, query, true, true);
          expect_hint_shape(deep_mcp);
        })

CT_RESEARCH_TEST("tier3.deep.cli_mcp_parity", "tier3", "U7b",
        "default and deep recall results are transport-identical between the "
        "CLI and the MCP crow_recall entry point", {
          ctx.ingest("style", "deep parity probe",
                     "use snake_case for python names", {"--polarity", "1.0"});
          ctx.ingest("context", "deep parity second row",
                     "run pytest before release", {"--polarity", "1.0"});
          const std::string query = "python naming snake_case";

          // R3-17: every ProcResult is validated before its stdout is parsed,
          // so a missing --deep surfaces as a named exit-code failure instead
          // of an opaque JSON exception.
          const ct::ProcResult cli_default_raw =
              ctx.crow({"recall", "--query", query, "--top-k", "3", "--no-stats"});
          ctx.expect_ok(cli_default_raw);
          CT_TRUE(strict_utf8(cli_default_raw.out));  // R3-11
          const Value cli_default = ct::json::parse(cli_default_raw.out);
          const Value mcp_default = mcp_recall(ctx, 1, query, false, false);
          CT_EQ(cli_default.dump(), mcp_default.dump());

          const ct::ProcResult cli_deep_raw =
              ctx.crow({"recall", "--query", query, "--top-k", "3", "--no-stats",
                        "--deep"});
          ctx.expect_ok(cli_deep_raw);
          CT_TRUE(strict_utf8(cli_deep_raw.out));  // R3-11
          const Value cli_deep = ct::json::parse(cli_deep_raw.out);
          const Value mcp_deep = mcp_recall(ctx, 2, query, true, true);
          expect_hint_shape(cli_deep);
          expect_hint_shape(mcp_deep);
          CT_EQ(cli_deep.dump(), mcp_deep.dump());
        })
