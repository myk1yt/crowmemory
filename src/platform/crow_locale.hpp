#pragma once

// Crow Brain v2 runtime locale registry (plan v3 U1). enumerate() answers one
// question: which BCP-47 locale tags can this host name right now, and with
// which ISO 15924 scripts does Windows route each tag. It is the data source
// for the admin-only `coverage` action (U3); it is never called from the
// recall/hook hot path and never persists anything.
//
// Contract (docs/261128_0002_session_universal-language-semantic/
// IMPLEMENTATION_PLAN.md:61,73): Snapshot{entries, source_note,
// rejected_tags}; Entry{tag, scripts, source, enumerated, installed_ui}. All
// strings strict UTF-8; tag <= 64 bytes; scripts <= 64 bytes and <= 8 entries;
// at most 4096 entries. enumerate() is not noexcept (it allocates); errors
// return through the error out-parameter so the admin boundary can contain
// allocation exceptions.
//
// Exclusive fallback order, first tier with at least one valid entry wins:
//   1. CROW_TEST_LOCALES  ("test-adapter")  bounded synthetic operator input
//   2. Windows NLS EnumSystemLocalesEx      ("windows-nls")
//   3. POSIX locale environment             ("posix-locale-env"; on POSIX
//      builds this is the ambient tier, on Windows the degraded-NLS fallback)
//   4. generated CLDR universe              ("generated-cldr", U2 data)
// OS strings and adapter input are untrusted: strict UTF-8, BCP-47 subset
// validation, bounded rejected-tag journal, deterministic sort and dedup.
// LOCALE_SSCRIPTS data is routing metadata only; it never filters text.

#include <string>
#include <vector>

namespace crow {
namespace platform {
namespace locales {

struct Entry {
    std::string tag;             // canonical lowercase BCP-47 subset tag, <= 64 bytes
    std::vector<std::string> scripts;  // ISO 15924 codes, <= 8, <= 64 bytes total; may be empty
    std::string source;          // bounded tier label: test-adapter / windows-nls /
                                 // posix-locale-env / generated-cldr
    bool enumerated = false;     // true when the tag came out of enumerate()
    // True when the host UI language shares this tag's primary language
    // subtag (regional variants are flagged together), e.g. a ko-KR UI flags
    // every ko-* entry (R4-13).
    bool installed_ui = false;
};

struct Snapshot {
    std::vector<Entry> entries;
    std::string source_note;          // human-readable tier summary
    std::vector<std::string> rejected_tags;  // bounded journal of invalid input tags
};

// Enumerates locales from the first available fallback tier. On success
// returns a snapshot with entries.size() <= 4096, sorted by tag, deduplicated,
// and *error left untouched. When no tier yields a valid entry, returns an
// empty snapshot, sets *error (when non-null) and still exit-code safe.
Snapshot enumerate(std::string* error);

// Exposed for the focused unit tests: validate one candidate tag against the
// BCP-47 subset grammar (case-insensitive; returns canonical lowercase form
// when valid). Also exposed: split a Windows LOCALE_SSCRIPTS value ("Latn Cyrl
// ...") into at most 8 validated ISO 15924 codes. Both reject anything that is
// not strict ASCII/UTF-8 shape and never throw on hostile input.
bool validate_tag(const std::string& raw, std::string* canonical);
bool validate_scripts(const std::string& raw, std::vector<std::string>* out);

// Pure list-truncation helper (R5-08), exposed for the focused unit tests
// because no host environment can inject a value above the retained bound:
// cuts `value` to `limit` bytes at the last complete `separator`-delimited
// item boundary, dropping the incomplete trailing item so a partial
// valid-shaped tag is never admitted. A separator that never occurs ('\0')
// drops an oversized single value whole. Production callers use the
// kMaxEnvValue bound; `limit` is a parameter purely for testability.
std::string truncate_env_list(std::string value, std::size_t limit, char separator);

// Focused-test-only hook (R4-20): compiled into the production binary ONLY
// when CROW_LOCALE_TEST_TIERS is defined, which the root CMake wiring sets
// solely on the crow_platform_locales_tests target. Production builds never
// define it, so the hook is not exported. `tier` is 1 (test adapter),
// 2 (Windows NLS / POSIX env ambient), 3 (POSIX env, every platform) or 4
// (generated CLDR).
#ifdef CROW_LOCALE_TEST_TIERS
Snapshot enumerate_tier_for_test(int tier, std::string* error);
#endif

}  // namespace locales
}  // namespace platform
}  // namespace crow
