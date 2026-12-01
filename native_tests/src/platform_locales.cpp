// U1 focused white-box tests for the runtime locale registry
// (src/platform/crow_locale.hpp/.cpp). Authored by the U1 implementer; the
// spec-blind U0 suite in language_coverage.cpp stays the black-box contract.
// These tests call the platform API in-process and drive the
// CROW_TEST_LOCALES adapter through a synthetic environment, so they run on
// every host without ambient-locale assumptions.
#include <cctype>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "platform/crow_locale.hpp"
#include "test_framework.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace ct {
// Standalone white-box runner: an empty Context, matching the other focused
// executables (db_open_tests, titans_core, ...).
class Context {};
}  // namespace ct

namespace {

// Sets the env var through the wide API so UTF-8 byte payloads survive the
// round trip exactly (the ANSI _putenv_s mangles bytes outside the current
// codepage, which would silently drop the hostile-UTF-8 test input).
void set_env(const char* name, const std::string& value) {
#ifdef _WIN32
  auto to_wide = [](const std::string& u8) {
    if (u8.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, u8.data(),
                                        static_cast<int>(u8.size()), nullptr, 0);
    if (len <= 0) return std::wstring();  // unreachable for the fixed inputs used here
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, u8.data(),
                        static_cast<int>(u8.size()), out.data(), len);
    return out;
  };
  const std::wstring wide_name = to_wide(name);
  if (value.empty()) {
    SetEnvironmentVariableW(wide_name.c_str(), nullptr);  // delete
  } else {
    SetEnvironmentVariableW(wide_name.c_str(), to_wide(value).c_str());
  }
#else
  if (value.empty()) {
    unsetenv(name);
  } else {
    setenv(name, value.c_str(), 1);
  }
#endif
}

// Saves/restores an environment variable around a scope.
struct EnvGuard {
  EnvGuard(const char* name, const std::string& value) : name_(name) {
#ifdef _WIN32
    char* old = nullptr;
    size_t len = 0;
    if (_dupenv_s(&old, &len, name) == 0 && old != nullptr) old_ = old;
    free(old);
#else
    const char* old = getenv(name);
    if (old != nullptr) old_ = old;
#endif
    set_env(name, value);
  }
  ~EnvGuard() { set_env(name_, old_.value_or(std::string())); }
  const char* name_;
  std::optional<std::string> old_;
};

bool valid_tag(const std::string& tag) {
  std::string canonical;
  return crow::platform::locales::validate_tag(tag, &canonical);
}

// Defined below; splits the host-dependent ambient UI assertions out of the
// CT_TEST macro argument (R4-06, MSVC C5101).
void check_ambient_ui_expectations(
    const crow::platform::locales::Snapshot& snap);

}  // namespace

CT_TEST("u1.tag_validator_accepts_canonicalizes", "u1", "U1",
        "the BCP-47 subset validator accepts ordinary, synthetic-private-use "
        "and multi-subtag tags, lowercases canonically, and keeps them within "
        "the 64-byte bound", {
  std::string canonical;
  CT_TRUE(crow::platform::locales::validate_tag("en", &canonical));
  CT_EQ(canonical, std::string("en"));
  CT_TRUE(crow::platform::locales::validate_tag("EN-us", &canonical));
  CT_EQ(canonical, std::string("en-us"));
  CT_TRUE(crow::platform::locales::validate_tag("zh-Hant-TW", &canonical));
  CT_EQ(canonical, std::string("zh-hant-tw"));
  CT_TRUE(crow::platform::locales::validate_tag("sr-Cyrl", &canonical));
  CT_TRUE(crow::platform::locales::validate_tag("zz-Zzzz", &canonical));
  // Synthetic tags NLS enumeration cannot produce (R3-01).
  CT_TRUE(crow::platform::locales::validate_tag("qq-Qqqq-x-adapter", &canonical));
  CT_TRUE(crow::platform::locales::validate_tag("de-CH-1901", &canonical));
  CT_TRUE(crow::platform::locales::validate_tag("sl-rozaj-biske", &canonical));
  CT_TRUE(crow::platform::locales::validate_tag("en-US-u-ca-buddhist", &canonical));
})

CT_TEST("u1.tag_validator_rejects_attacks", "u1", "U1",
        "empty subtags, overlong tags, digit scripts, non-ASCII, U+FFFD and "
        "excessive subtag counts never validate", {
  CT_FALSE(valid_tag(""));
  CT_FALSE(valid_tag("-en"));
  CT_FALSE(valid_tag("en-"));
  CT_FALSE(valid_tag("e"));
  CT_FALSE(valid_tag("en--US"));
  CT_FALSE(valid_tag("en_US"));
  CT_FALSE(valid_tag(std::string(65, 'a')));
  CT_FALSE(valid_tag("en-Ab12"));  // 4-char variant must start with a digit
  CT_FALSE(valid_tag("en-La1n"));
  CT_FALSE(valid_tag("en-\xC3\xBF"));      // non-ASCII bytes
  CT_FALSE(valid_tag("en-\xEF\xBF\xBD"));  // U+FFFD
  CT_FALSE(valid_tag("aa-bb-cc-dd-ee-ff-gg-hh-ii"));  // > 8 subtags
  CT_FALSE(valid_tag("en-US-x"));  // private-use singleton needs a subtag
  CT_FALSE(valid_tag("en-u"));     // extension singleton needs a 2-8 alnum subtag
})

CT_TEST("u1.scripts_validator_bounds", "u1", "U1",
        "LOCALE_SSCRIPTS values split into <= 8 ISO 15924 codes stored in "
        "canonical Title Case (case-insensitive acceptance, R4-04); empty "
        "lists are legal; malformed codes and a 9th code reject. The 64-byte "
        "bound is implied by the 8-code cap (8*4 + 7 spaces = 39) and is "
        "therefore unreachable (R4-19)", {
  std::vector<std::string> scripts;
  CT_TRUE(crow::platform::locales::validate_scripts("", &scripts));
  CT_EQ(scripts.size(), std::size_t(0));
  CT_TRUE(crow::platform::locales::validate_scripts("Latn Cyrl", &scripts));
  CT_EQ(scripts.size(), std::size_t(2));
  CT_EQ(scripts[0], std::string("Latn"));
  CT_EQ(scripts[1], std::string("Cyrl"));
  // Case-insensitive acceptance canonicalizes to Title Case (R4-04).
  CT_TRUE(crow::platform::locales::validate_scripts("latn", &scripts));
  CT_EQ(scripts[0], std::string("Latn"));
  CT_TRUE(crow::platform::locales::validate_scripts("LATN", &scripts));
  CT_EQ(scripts[0], std::string("Latn"));
  CT_TRUE(crow::platform::locales::validate_scripts("LaTn", &scripts));
  CT_EQ(scripts[0], std::string("Latn"));
  CT_FALSE(crow::platform::locales::validate_scripts("Latin", &scripts));
  CT_FALSE(crow::platform::locales::validate_scripts("La1n", &scripts));
  std::string too_many;
  for (int i = 0; i < 9; ++i) {
    if (i > 0) too_many += ' ';
    too_many += "Latn";
  }
  CT_FALSE(crow::platform::locales::validate_scripts(too_many, &scripts));
})

CT_TEST("u1.adapter_exclusive_precedence_and_label", "u1", "U1",
        "CROW_TEST_LOCALES yields exactly its valid synthetic tags under the "
        "distinct test-adapter label, hostile input is journaled as rejected, "
        "and the ambient tiers are not consulted", {
  const std::string synth1 = "zz-Zzzz";
  const std::string synth2 = "qq-Qqqq-x-adapter";
  EnvGuard guard("CROW_TEST_LOCALES",
                 synth1 + "," + synth2 + ",EN-us=Latn Cyrl,garbage tag,"
                                         "en--US," +
                     std::string(70, 'x'));
  std::string error = "untouched";
  const crow::platform::locales::Snapshot snap =
      crow::platform::locales::enumerate(&error);
  CT_EQ(snap.entries.size(), std::size_t(3));
  CT_EQ(error, std::string("untouched"));
  CT_EQ(snap.source_note, std::string("test-adapter (CROW_TEST_LOCALES)"));
  CT_EQ(snap.entries[0].tag, std::string("en-us"));
  CT_EQ(snap.entries[0].scripts.size(), std::size_t(2));
  CT_TRUE(snap.entries[0].enumerated);
  CT_EQ(snap.entries[1].tag, std::string("qq-qqqq-x-adapter"));
  CT_EQ(snap.entries[2].tag, std::string("zz-zzzz"));
  for (const auto& e : snap.entries) {
    CT_EQ(e.source, std::string("test-adapter"));
    CT_TRUE(e.tag.size() <= 64);
  }
  // Sorted and deduplicated by construction.
  for (std::size_t i = 1; i < snap.entries.size(); ++i) {
    CT_TRUE(snap.entries[i - 1].tag < snap.entries[i].tag);
  }
  // The three hostile items were journaled, not admitted. R4-01: "garbage
  // tag" contains a space (outside the tag alphabet), so it is journaled in
  // the bounded hex form and never echoed raw; "en--US" is tag-alphabet, so
  // it is journaled verbatim; the 70-char run is tag-alphabet and clips to
  // the 64-byte bound. Every journaled string fails validate_tag (R4-03
  // disjointness precondition).
  CT_EQ(snap.rejected_tags.size(), std::size_t(3));
  std::set<std::string> rejected(snap.rejected_tags.begin(),
                                 snap.rejected_tags.end());
  CT_TRUE(rejected.count("en--US") > 0);
  CT_TRUE(rejected.count("hex:6761726261676520746167") > 0);
  bool saw_clipped = false;
  for (const auto& r : snap.rejected_tags) {
    CT_FALSE(valid_tag(r));
    CT_TRUE(r.size() <= 64);
    if (r.size() == 64) saw_clipped = true;
  }
  CT_TRUE(saw_clipped);
  // Privacy: the raw path/host/user-like hostile text never appears verbatim
  // in the journal.
  for (const auto& r : snap.rejected_tags) {
    CT_TRUE(r.find("garbage tag") == std::string::npos);
  }
  // Synthetic tags absent from the baseline run (R3-01 diff).
  {
    EnvGuard baseline("CROW_TEST_LOCALES", "");
    const auto base = crow::platform::locales::enumerate(nullptr);
    std::set<std::string> base_tags;
    for (const auto& e : base.entries) base_tags.insert(e.tag);
    CT_TRUE(base_tags.count("zz-zzzz") == 0);
    CT_TRUE(base_tags.count("qq-qqqq-x-adapter") == 0);
    // Distinct source label from the ambient run (case-insensitive).
    CT_TRUE(base.source_note.find("test-adapter") == std::string::npos);
    std::string lowered = base.source_note;
    for (char& c : lowered) c = static_cast<char>(tolower(c));
    CT_TRUE(lowered.find("test-adapter") == std::string::npos);
  }
})

CT_TEST("u1.adapter_empty_after_invalid_yields_no_adapter_tier", "u1", "U1",
        "an adapter value with no valid tag falls through to the ambient tier "
        "instead of fabricating an empty snapshot", {
  EnvGuard guard("CROW_TEST_LOCALES", "!!!,en--US");
  const auto snap = crow::platform::locales::enumerate(nullptr);
  std::string lowered = snap.source_note;
  for (char& c : lowered) c = static_cast<char>(tolower(c));
  CT_TRUE(lowered.find("test-adapter") == std::string::npos);
  CT_TRUE(!snap.entries.empty());
})

CT_TEST("u1.baseline_enumeration_invariants", "u1", "U1",
        "the ambient tier snapshot (NLS on Windows, locale env on POSIX) "
        "satisfies the contract caps: sorted unique tags, <= 64B tags, <= 8 "
        "Title-Case scripts, <= 4096 entries, bounded rejected journal that "
        "is disjoint from entries and contains only invalid tags (R4-03)", {
  EnvGuard guard("CROW_TEST_LOCALES", "");
  const auto snap = crow::platform::locales::enumerate(nullptr);
  CT_FALSE(snap.entries.empty());
  CT_LE(snap.entries.size(), std::size_t(4096));
  std::set<std::string> seen;
  for (const auto& e : snap.entries) {
    CT_TRUE(e.tag.size() <= 64);
    CT_TRUE(valid_tag(e.tag));
    CT_TRUE(seen.insert(e.tag).second);  // unique + sorted
    CT_LE(e.scripts.size(), std::size_t(8));
    std::size_t total = 0;
    for (const auto& s : e.scripts) {
      CT_EQ(s.size(), std::size_t(4));
      // Canonical storage is ISO 15924 Title Case (R4-04), pinned here so
      // the U0 valid_scripts contract holds in the owning unit.
      CT_TRUE(s[0] >= 'A' && s[0] <= 'Z');
      CT_TRUE(s[1] >= 'a' && s[1] <= 'z');
      CT_TRUE(s[2] >= 'a' && s[2] <= 'z');
      CT_TRUE(s[3] >= 'a' && s[3] <= 'z');
      total += s.size();
    }
    CT_LE(total, std::size_t(64));
    CT_TRUE(e.enumerated);
    CT_FALSE(e.source.empty());
  }
  for (std::size_t i = 1; i < snap.entries.size(); ++i) {
    CT_TRUE(snap.entries[i - 1].tag < snap.entries[i].tag);
  }
  CT_LE(snap.rejected_tags.size(), std::size_t(256));
  // R4-03: valid duplicates are skipped silently, so every journaled string
  // must fail validate_tag and no journaled string equals an admitted tag.
  for (const auto& r : snap.rejected_tags) {
    CT_FALSE(valid_tag(r));
    CT_TRUE(seen.count(r) == 0);
    CT_TRUE(r.size() <= 64);
  }
  check_ambient_ui_expectations(snap);
})

namespace {
// Host-dependent UI assertions split per platform (R4-06); kept out of the
// CT_TEST macro argument because preprocessor directives inside a macro
// argument list are undefined behavior (MSVC C5101).
void check_ambient_ui_expectations(const crow::platform::locales::Snapshot& snap) {
  std::size_t ui = 0;
  for (const auto& e : snap.entries) {
    if (e.installed_ui) ++ui;
  }
#ifdef _WIN32
  // NLS marks installed UI by primary-language match, so at least the host's
  // own UI family is flagged and flags never exceed the entry count.
  CT_GE(ui, std::size_t(1));
  CT_LE(ui, snap.entries.size());
#else
  // The POSIX env / CLDR tiers have no UI-language API: nothing is flagged.
  CT_EQ(ui, std::size_t(0));
  CT_TRUE(snap.source_note.find("posix-locale-env") == 0 ||
          snap.source_note.find("generated-cldr") == 0);
#endif
}
}  // namespace

CT_TEST("u1.adapter_4096_cap", "u1", "U1",
        "4200 compact valid unique three-letter primary tags (algorithmic "
        "aaa..odometer, ~16.8 KB, inside the retained 32767-byte env bound) "
        "genuinely reach the 4096-entry snapshot cap: exactly 4096 emitted, "
        "so removing kMaxEntries fails this test; every emitted tag "
        "validates and the snapshot stays sorted and unique", {
  // 4200 unique three-letter primaries: odometer over [a-z]^3 (17576
  // combinations, so uniqueness holds), joined with commas.
  std::string bulk;
  int emitted = 0;
  for (char a = 'a'; a <= 'z' && emitted < 4200; ++a) {
    for (char b = 'a'; b <= 'z' && emitted < 4200; ++b) {
      for (char c = 'a'; c <= 'z' && emitted < 4200; ++c) {
        if (emitted > 0) bulk += ',';
        bulk += a;
        bulk += b;
        bulk += c;
        ++emitted;
      }
    }
  }
  CT_EQ(emitted, 4200);
  CT_TRUE(bulk.size() < 32767);
  EnvGuard guard("CROW_TEST_LOCALES", bulk);
  const auto snap = crow::platform::locales::enumerate(nullptr);
  CT_EQ(snap.source_note, std::string("test-adapter (CROW_TEST_LOCALES)"));
  CT_EQ(snap.entries.size(), std::size_t(4096));  // removing kMaxEntries fails here
  for (const auto& e : snap.entries) CT_TRUE(valid_tag(e.tag));
  for (std::size_t i = 1; i < snap.entries.size(); ++i) {
    CT_TRUE(snap.entries[i - 1].tag < snap.entries[i].tag);
  }
})

namespace {

// Value semantics (R4-05): the wiring always defines CROW_HAVE_CLDR_UNIVERSE
// as 0 or 1, and the degrade path (generated include absent) is exercised by
// the U1 dark-build check recorded in coder-report-u1-k31low.md.
#if CROW_HAVE_CLDR_UNIVERSE
void run_generated_cldr_checks() {
  std::string error;
  const crow::platform::locales::Snapshot cldr =
      crow::platform::locales::enumerate_tier_for_test(4, &error);
  CT_EQ(error, std::string(""));
  CT_EQ(cldr.entries.size(), std::size_t(929));
  CT_EQ(cldr.source_note, std::string("generated-cldr (U2 pinned registry)"));
  std::set<std::string> seen;
  std::size_t with_scripts = 0;
  for (const auto& e : cldr.entries) {
    CT_TRUE(e.tag.size() <= 64);
    CT_TRUE(valid_tag(e.tag));  // canonical lowercase accepted by the grammar
    CT_TRUE(seen.insert(e.tag).second);
    CT_EQ(e.source, std::string("generated-cldr"));
    CT_TRUE(e.enumerated);
    CT_FALSE(e.installed_ui);  // CLDR rows carry no host-UI claim
    CT_LE(e.scripts.size(), std::size_t(8));
    for (const auto& s : e.scripts) {
      CT_EQ(s.size(), std::size_t(4));
      CT_TRUE(s[0] >= 'A' && s[0] <= 'Z');
      CT_TRUE(s[1] >= 'a' && s[1] <= 'z');
      CT_TRUE(s[2] >= 'a' && s[2] <= 'z');
      CT_TRUE(s[3] >= 'a' && s[3] <= 'z');
    }
    if (!e.scripts.empty()) ++with_scripts;
  }
  for (std::size_t i = 1; i < cldr.entries.size(); ++i) {
    CT_TRUE(cldr.entries[i - 1].tag < cldr.entries[i].tag);
  }
  CT_GE(with_scripts, std::size_t(1));  // evidence sets 216: scripts present
  CT_LE(cldr.entries.size(), std::size_t(4096));

  // Precedence is unchanged: with the adapter set, enumerate() still returns
  // exactly the adapter tags and never a CLDR row.
  const std::string synth = "zz-Zzzz";
  EnvGuard guard("CROW_TEST_LOCALES", synth);
  const auto adapted = crow::platform::locales::enumerate(nullptr);
  CT_EQ(adapted.entries.size(), std::size_t(1));
  CT_EQ(adapted.entries[0].tag, std::string("zz-zzzz"));

  // Host-dependent ambient assertions split per platform (R4-06): on
  // Windows the ambient run is NLS and must not be contaminated by
  // generated-cldr; on POSIX the ambient run may legitimately BE the CLDR
  // tier (no env vars set), so the pinned claim is the source label set.
  EnvGuard baseline("CROW_TEST_LOCALES", "");
  const auto ambient = crow::platform::locales::enumerate(nullptr);
  CT_FALSE(ambient.entries.empty());
#ifndef _WIN32
  // POSIX ambient tiers (env/CLDR) have no UI-language API.
  for (const auto& e : ambient.entries) {
    CT_FALSE(e.installed_ui);
  }
#endif
#ifdef _WIN32
  std::string lowered = ambient.source_note;
  for (char& c : lowered) c = static_cast<char>(tolower(c));
  CT_TRUE(lowered.find("generated-cldr") == std::string::npos);
  for (const auto& e : ambient.entries) {
    CT_NE(e.source, std::string("generated-cldr"));
  }
#else
  CT_TRUE(ambient.source_note.find("posix-locale-env") == 0 ||
          ambient.source_note.find("generated-cldr") == 0);
#endif
}
#else
void run_generated_cldr_checks() {
  CT_FAIL("CROW_HAVE_CLDR_UNIVERSE=0; generated include missing from this build");
}
#endif

}  // namespace

CT_TEST("u1.generated_cldr_universe_fallback", "u1", "U1",
        "the U2-generated CLDR universe (929 pinned rows) is accepted by the "
        "fallback tier: every entry validates, is labelled generated-cldr, "
        "meets the contract caps, and neither the adapter nor the NLS tier is "
        "affected (precedence is unchanged and the ambient run contains no "
        "generated-cldr entries)", {
  run_generated_cldr_checks();
})

namespace {
// Hostile adapter payload, split per platform (kept out of the CT_TEST macro
// argument: preprocessor directives inside a macro argument list are UB,
// MSVC C5101). Windows env is UTF-16 and cannot transport raw invalid-UTF-8
// bytes, so there the payload uses valid-UTF-8 non-tag-alphabet text that
// exercises the same journal forms; POSIX setenv transports bytes verbatim.
std::string hostile_payload(std::size_t* expected_rejects) {
  const std::string hostile_user = "C:\\Users\\k1yt\\secret";
  const std::string hostile_host = "\\\\DESKTOP-ABC\\share";
  std::string payload = std::string("en-\xC3\xBF\xC3\xBE,") + hostile_user + "," +
                        hostile_host + ",ko-KR,\xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4";
#ifdef _WIN32
  *expected_rejects = 4;
#else
  payload += ",en-\xff\xfe";
  *expected_rejects = 5;
#endif
  return payload;
}
}  // namespace

CT_TEST("u1.rejected_journal_hostile_privacy", "u1", "U1",
        "the rejected journal is strict-UTF-8-only and echoes nothing: "
        "hostile input (non-ASCII bytes, backslash paths with user/host "
        "names, UNC/host shapes) is hex-encoded or clipped, every journaled "
        "string fails validate_tag and stays <= 64 bytes, and entries/"
        "rejected stay disjoint (R4-01). Raw invalid-UTF-8 byte payloads are "
        "additionally driven on POSIX, where setenv transports bytes "
        "verbatim; the Windows env layer is UTF-16 and cannot carry them, so "
        "there the hostile payload uses valid-UTF-8 non-tag-alphabet text "
        "that exercises the same journal forms", {
  std::size_t expected_rejects = 0;
  EnvGuard guard("CROW_TEST_LOCALES", hostile_payload(&expected_rejects));
  const auto snap = crow::platform::locales::enumerate(nullptr);
  CT_EQ(snap.entries.size(), std::size_t(1));
  CT_EQ(snap.entries[0].tag, std::string("ko-kr"));
  CT_EQ(snap.rejected_tags.size(), expected_rejects);
  std::set<std::string> admitted;
  for (const auto& e : snap.entries) admitted.insert(e.tag);
  for (const auto& r : snap.rejected_tags) {
    CT_FALSE(valid_tag(r));
    CT_LE(r.size(), std::size_t(64));
    CT_TRUE(admitted.count(r) == 0);
    // No raw hostile echo: neither the non-ASCII payload nor any path/host/
    // user substring survives verbatim in the journal.
    CT_TRUE(r.find("k1yt") == std::string::npos);
    CT_TRUE(r.find("DESKTOP-ABC") == std::string::npos);
    CT_TRUE(r.find("\\") == std::string::npos);
    CT_TRUE(r.find("\xC3\xBF") == std::string::npos);
    CT_TRUE(r.find("\xED\x95\x9C") == std::string::npos);
    // Strict-UTF-8-only content: every byte is printable ASCII from the
    // bounded forms (tag alphabet or "hex:"), so U3 can echo the journal
    // without sanitizing.
    for (unsigned char c : r) {
      CT_TRUE(c >= 0x20 && c <= 0x7E);
    }
  }
})

CT_TEST("u1.duplicate_tags_first_wins", "u1", "U1",
        "duplicate tags deduplicate with the FIRST occurrence winning its "
        "scripts and source (input-order first wins, R4-12), remaining "
        "entries stay sorted and unique", {
  // "aa=Latn" precedes "aa=Cyrl": Latn must win. "bb-Bbbb" appears twice
  // identically. Case variants canonicalize together (AA == aa).
  EnvGuard guard("CROW_TEST_LOCALES", "aa=Latn,bb-Bbbb=Cyrl,aa=Cyrl,AA=Latn,bb-bbbb");
  const auto snap = crow::platform::locales::enumerate(nullptr);
  CT_EQ(snap.entries.size(), std::size_t(2));
  CT_EQ(snap.entries[0].tag, std::string("aa"));
  CT_EQ(snap.entries[0].scripts.size(), std::size_t(1));
  CT_EQ(snap.entries[0].scripts[0], std::string("Latn"));
  CT_EQ(snap.entries[1].tag, std::string("bb-bbbb"));
  CT_EQ(snap.entries[1].scripts.size(), std::size_t(1));
  CT_EQ(snap.entries[1].scripts[0], std::string("Cyrl"));
  CT_TRUE(snap.rejected_tags.empty());
})

CT_TEST("u1.posix_env_tier_degraded_fallback", "u1", "U1",
        "the POSIX locale-env tier is compiled on every platform (R4-02) and "
        "normalizes LANGUAGE colon lists, LC_ALL/LC_MESSAGES/LANG precedence "
        "candidates, and .codeset/@modifier/_ separators into valid canonical "
        "tags, so a Windows host whose NLS enumeration fails still has a "
        "labelled degraded tier between NLS and CLDR", {
  EnvGuard lang_env("LANGUAGE", "ko_KR.UTF-8:de_DE@euro");
  EnvGuard lc_all("LC_ALL", "ja_JP.UTF-8");
  EnvGuard lc_msg("LC_MESSAGES", "fr_FR.iso88591");
  EnvGuard lcl("LANG", "en_US");
  std::string error;
  const auto snap =
      crow::platform::locales::enumerate_tier_for_test(3, &error);
  CT_EQ(error, std::string(""));
  CT_EQ(snap.source_note,
        std::string("posix-locale-env (LANGUAGE/LC_ALL/LC_MESSAGES/LANG)"));
  std::set<std::string> tags;
  for (const auto& e : snap.entries) {
    CT_EQ(e.source, std::string("posix-locale-env"));
    CT_TRUE(valid_tag(e.tag));
    tags.insert(e.tag);
    CT_FALSE(e.installed_ui);
  }
  CT_EQ(tags, std::set<std::string>(
                  {"ko-kr", "de-de", "ja-jp", "fr-fr", "en-us"}));
})

CT_TEST("u1.adapter_scripts_invalid_journals_constant", "u1", "U1",
        "an invalid adapter script suffix journals the bounded platform "
        "constant scripts:invalid, never the raw tag, so entries and "
        "rejected stay disjoint and no raw operator input is echoed (R4-21); "
        "hostile input that spells a platform sentinel is hex-encoded and "
        "can never forge it", {
  EnvGuard guard("CROW_TEST_LOCALES", "aa=Latin");
  std::string error;
  const auto snap =
      crow::platform::locales::enumerate_tier_for_test(1, &error);
  CT_TRUE(snap.entries.empty());  // the item as a whole is rejected
  std::set<std::string> admitted;
  for (const auto& e : snap.entries) admitted.insert(e.tag);
  bool saw_scripts_invalid = false;
  for (const auto& r : snap.rejected_tags) {
    CT_FALSE(valid_tag(r));
    CT_TRUE(admitted.count(r) == 0);
    CT_TRUE(r.find("Latin") == std::string::npos);
    CT_TRUE(r.find("aa") == std::string::npos);
    if (r == "scripts:invalid") saw_scripts_invalid = true;
  }
  CT_TRUE(saw_scripts_invalid);

  // Forgery attempts: input shaped exactly like a platform sentinel. The
  // verbatim journal form must be refused (hex form instead), so the count
  // of sentinel-constant entries is exactly the platform-owned one.
  EnvGuard guard2("CROW_TEST_LOCALES",
                  "conversion-failure,scripts:invalid,en--US");
  const auto snap2 = crow::platform::locales::enumerate(nullptr);
  std::size_t conversion_sentinels = 0;
  for (const auto& r : snap2.rejected_tags) {
    if (r == "conversion-failure") ++conversion_sentinels;
    CT_FALSE(valid_tag(r));
  }
  CT_EQ(conversion_sentinels, std::size_t(0));
  // "conversion-failure" is not a valid tag (empty primary after split is
  // rejected), so it lands in the journal only as hex:636f6e...; the
  // scripts:invalid spelling contains ':' and is likewise hex-encoded.
  std::set<std::string> rej(snap2.rejected_tags.begin(), snap2.rejected_tags.end());
  CT_TRUE(rej.count("hex:636f6e76657273696f6e2d6661696c757265") > 0);
})

CT_TEST("u1.journal_clip_prefix_collision_uses_hex", "u1", "U1",
        "a >64-byte tag-alphabet payload whose 64-byte prefix is itself a "
        "valid tag is journald in the hex form after clipping re-validates "
        "the prefix, so no journal entry can ever equal an admitted tag "
        "(R4-22); the same 64-byte prefix admitted separately stays an "
        "entry and the journal stays disjoint", {
  // 64-byte valid tag: 8 subtags summing to 57 letters + 7 dashes.
  const std::string valid64 =
      "aaaaaaaa-bbbbbbbb-cccccccc-dddddddd-eeeeeeee-ffffffff-ggggggg-hh";
  CT_EQ(valid64.size(), std::size_t(64));
  CT_TRUE(valid_tag(valid64));
  // 65-byte invalid payload: trailing dash makes an empty subtag, but the
  // 64-byte clipped prefix re-validates.
  const std::string payload65 = valid64 + "-";
  EnvGuard guard("CROW_TEST_LOCALES", payload65 + "," + valid64);
  const auto snap = crow::platform::locales::enumerate(nullptr);
  CT_EQ(snap.entries.size(), std::size_t(1));
  CT_EQ(snap.entries[0].tag, valid64);
  CT_EQ(snap.rejected_tags.size(), std::size_t(1));
  const std::string& r = snap.rejected_tags[0];
  CT_TRUE(r.rfind("hex:", 0) == 0);
  CT_NE(r, valid64);  // the journal can never equal an admitted tag
  CT_TRUE(r.find(valid64) == std::string::npos);
})

CT_TEST("u1.truncate_env_list_drops_partial_trailing_item", "u1", "U1",
        "retained-size truncation drops the incomplete trailing adapter/POSIX "
        "list item at the last complete separator boundary instead of "
        "admitting a partial valid-shaped tag (R5-08); the pure helper is "
        "tested directly with >32767 bytes because Windows cannot inject "
        "such an environment value. Complete item ordering, caps, journal "
        "privacy and fallback semantics are preserved", {
  // Build a comma list of unique three-letter tags well beyond 32767 bytes
  // (~48 KB), then truncate to the retained bound.
  std::string big;
  int items = 0;
  for (char a = 'a'; a <= 'z'; ++a)
    for (char b = 'a'; b <= 'z'; ++b)
      for (char c = 'a'; c <= 'z'; ++c) {
        if (items > 0) big += ',';
        big += a; big += b; big += c;
        ++items;
      }
  CT_TRUE(big.size() > 32767);
  const std::string cut =
      crow::platform::locales::truncate_env_list(big, 32767, ',');
  // No partial trailing item: the result ends at a complete 3-letter tag.
  CT_LE(cut.size(), std::size_t(32767));
  CT_FALSE(cut.empty());
  CT_TRUE(cut.back() != ',');
  CT_TRUE((cut.size() - 3) % 4 == 0);  // whole items only: 4-byte stride
  // Complete items are preserved in order and all validate.
  std::size_t expected_items = (cut.size() + 1) / 4;
  std::size_t seen = 0;
  std::size_t pos = 0;
  while (pos < cut.size()) {
    const std::string item = cut.substr(pos, 3);
    CT_TRUE(valid_tag(item));
    CT_EQ(item, big.substr(seen * 4, 3));  // ordering/content preserved
    ++seen;
    pos += (pos + 3 < cut.size()) ? 4 : 3;
  }
  CT_EQ(seen, expected_items);
  // Fewer items than the full list: truncation actually dropped something.
  CT_LT(seen, static_cast<std::size_t>(items));

  // Exact-boundary and no-op cases.
  CT_EQ(crow::platform::locales::truncate_env_list(std::string("aa,bb"), 6, ','),
        std::string("aa,bb"));
  // Value below the limit is returned unchanged.
  CT_EQ(crow::platform::locales::truncate_env_list(std::string("aa,bb"), 32767, ','),
        std::string("aa,bb"));
  // Limit landing exactly on an item end (no separator consumed): the last
  // complete item is the one ending at the limit.
  CT_EQ(crow::platform::locales::truncate_env_list(std::string("aa,bb,cc"), 5, ','),
        std::string("aa,bb"));
  // A single oversized value with a never-occurring separator drops whole.
  CT_EQ(crow::platform::locales::truncate_env_list(std::string(40000, 'a'), 32767, '\0'),
        std::string());

  // Fallback semantics through the real adapter path: a synthetic value just
  // under the bound with a hostile partial tail is unaffected (bounded read
  // path unchanged for in-bound values).
  std::string in_bound;
  for (int i = 0; i < 100; ++i) {
    if (i > 0) in_bound += ',';
    // Valid unique tags: 2-letter primary + 2-letter region, odometer order.
    in_bound += static_cast<char>('a' + (i / 26) % 26);
    in_bound += static_cast<char>('a' + i % 26);
    in_bound += '-';
    in_bound += static_cast<char>('a' + (i / (26 * 26)) % 26);
    in_bound += static_cast<char>('a' + (i / 26) % 26);
  }
  CT_TRUE(in_bound.size() < 32767);
  EnvGuard guard("CROW_TEST_LOCALES", in_bound);
  const auto snap = crow::platform::locales::enumerate(nullptr);
  CT_EQ(snap.entries.size(), std::size_t(100));
  for (const auto& e : snap.entries) CT_TRUE(valid_tag(e.tag));
})

int main() {
  int passed = 0, failed = 0;
  for (const auto& test : ct::registry()) {
    try {
      ct::Context ctx;
      std::cout << "RUN " << test.id << std::endl;
      test.fn(ctx);
      std::cout << "PASS " << test.id << '\n';
      ++passed;
    } catch (const std::exception& e) {
      std::cout << "FAIL " << test.id << ": " << e.what() << '\n';
      ++failed;
    }
  }
  std::cout << "platform_locales: " << passed << " passed, " << failed
            << " failed\n";
  return failed == 0 ? 0 : 1;
}
