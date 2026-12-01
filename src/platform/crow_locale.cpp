// Crow Brain v2 runtime locale registry (U1). See crow_locale.hpp for the
// contract. OS strings and adapter input are untrusted; every path validates
// before it reaches the snapshot, and nothing here touches the network, the
// recall/hook path, or any persistent store.

#include "platform/crow_locale.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cwchar>
#include <set>
#include <string_view>

#include "platform/crow_platform.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace crow {
namespace platform {
namespace locales {

namespace {

constexpr std::size_t kMaxTagBytes = 64;
constexpr std::size_t kMaxScriptsBytes = 64;
constexpr std::size_t kMaxScripts = 8;
constexpr std::size_t kMaxEntries = 4096;
constexpr std::size_t kMaxRejected = 256;
constexpr std::size_t kMaxSubtags = 8;  // plan R3-14: cap extensions/variants

bool is_ascii_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool is_ascii_digit(char c) { return c >= '0' && c <= '9'; }
bool is_ascii_alnum(char c) { return is_ascii_alpha(c) || is_ascii_digit(c); }

char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

// Strict-UTF-8 journal contract (R3-11/R4-01) holds by construction, without
// a validator pass: validate_tag accepts ASCII only, validate_scripts stores
// ISO 15924 ASCII only, and sanitize_for_journal emits either clipped
// tag-alphabet ASCII or the "hex:" ASCII form, so no malformed sequence,
// surrogate or U+FFFD can reach the journal. The former defense-in-depth
// strict_utf8 helper was dead code and is removed (R4-21).

// Bounded journal constants. These are the ONLY strings the platform itself
// ever writes into the journal; hostile input can never forge one because
// sanitize_for_journal hex-encodes any input that would collide (R4-21).
constexpr const char* kJournalConversionFailure = "conversion-failure";
constexpr const char* kJournalScriptsInvalid = "scripts:invalid";

// Pushes a platform-owned constant, bypassing input sanitization entirely.
void journal_constant(std::vector<std::string>* rejected, const char* constant) {
    if (rejected == nullptr || rejected->size() >= kMaxRejected) return;
    rejected->push_back(constant);
}

// Journals `raw` into the bounded rejected-tag list under R4-01 rules:
// the journal is part of the strict-UTF-8 Snapshot contract and is echoed by
// U3 without further sanitizing, so an entry is never raw hostile bytes.
//  * structurally-invalid tag-alphabet names ([A-Za-z0-9-], e.g. "en--US")
//    are journaled verbatim (clipped on a UTF-8 boundary, <= kMaxTagBytes),
//    UNLESS the clipped candidate re-validates as a BCP-47 tag or collides
//    with a platform-owned constant: a clipped prefix that is itself a valid
//    tag (or any string equal to an admitted tag, which implies it) must use
//    the hex form so no journal entry can ever equal an admitted tag (R4-22).
//  * anything containing other characters (paths, separators, non-ASCII,
//    control bytes) is journaled as a bounded "hex:" form so no path, host
//    or user text is ever echoed back; strict UTF-8 never appears raw.
static std::string sanitize_for_journal(const std::string& raw) {
    const std::size_t clip = std::min(raw.size(), kMaxTagBytes);
    bool tag_alphabet = true;
    for (std::size_t i = 0; i < clip; ++i) {
        const char c = raw[i];
        if (!is_ascii_alnum(c) && c != '-') {
            tag_alphabet = false;
            break;
        }
    }
    if (tag_alphabet) {
        // Clip on a UTF-8 character boundary: walk back over continuation
        // bytes so a multi-byte sequence is never torn.
        std::size_t end = clip;
        while (end > 0 && end < raw.size() &&
               (static_cast<unsigned char>(raw[end]) & 0xC0) == 0x80) {
            --end;
        }
        std::string verbatim = raw.substr(0, end);
        std::string canonical;
        if (verbatim == kJournalConversionFailure || verbatim == kJournalScriptsInvalid ||
            validate_tag(verbatim, &canonical)) {
            // R4-22 / R4-21: a clipped candidate that re-validates could
            // collide with an admitted tag, and a constant collision is a
            // forgery attempt; both take the hex form.
            tag_alphabet = false;  // fall through to the hex form
        } else {
            return verbatim;
        }
    }
    // Hex form: "hex:" + lowercase hex of the first 28 bytes (<= 60 chars),
    // which keeps the journal entry bounded and echoes nothing readable.
    std::string out = "hex:";
    const std::size_t n = std::min(raw.size(), std::size_t(28));
    static const char kHex[] = "0123456789abcdef";
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char b = static_cast<unsigned char>(raw[i]);
        out += kHex[b >> 4];
        out += kHex[b & 0x0F];
    }
    return out;
}

void journal_rejected(std::vector<std::string>* rejected, const std::string& raw) {
    if (rejected == nullptr || rejected->size() >= kMaxRejected) return;
    rejected->push_back(sanitize_for_journal(raw));
}

}  // namespace

bool validate_tag(const std::string& raw, std::string* canonical) {
    if (raw.empty() || raw.size() > kMaxTagBytes) return false;
    for (char c : raw) {
        if (!is_ascii_alnum(c) && c != '-') return false;
    }
    // Split into subtags; none may be empty, and the shape must follow the
    // BCP-47 subset: primary 2-8 alpha (or the "x" private-use singleton),
    // then region (2 alpha / 3 digit), script (4 alpha), variant (5-8 alnum /
    // 4 alnum starting with a digit), or singleton extensions (1 alpha + 2-8
    // alnum each). Total subtags capped at kMaxSubtags (plan R3-14).
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (start <= raw.size()) {
        const std::size_t dash = raw.find('-', start);
        const std::size_t end = dash == std::string::npos ? raw.size() : dash;
        if (end == start) return false;  // empty subtag
        parts.emplace_back(raw.data() + start, end - start);
        if (parts.size() > kMaxSubtags) return false;
        if (dash == std::string::npos) break;
        start = dash + 1;
    }
    bool private_use = false;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const std::string_view p = parts[i];
        if (p.size() > 8) return false;
        bool all_alpha = true, all_digit = true, all_alnum = true;
        for (char c : p) {
            all_alpha = all_alpha && is_ascii_alpha(c);
            all_digit = all_digit && is_ascii_digit(c);
            all_alnum = all_alnum && is_ascii_alnum(c);
        }
        if (!all_alnum) return false;
        if (i == 0) {
            if (p == "x") {
                // Bare "x" with no following subtag is not a valid tag.
                if (parts.size() == 1) return false;
                private_use = true;
                continue;
            }
            if (!(p.size() >= 2 && p.size() <= 8 && all_alpha)) return false;
            continue;
        }
        if (private_use) {
            continue;  // 1-8 alnum after "x"
        }
        if (p.size() == 1) {
            const char c = ascii_lower(p[0]);
            if (c == 'x') {
                if (i + 1 >= parts.size()) return false;  // trailing singleton
                private_use = true;
                continue;
            }
            if (!is_ascii_alpha(p[0])) return false;  // extension singleton must be alpha
            // Private-use / extension singleton: a subtag must follow.
            if (i + 1 >= parts.size()) return false;
            if (parts[i + 1].size() < 2) return false;
            continue;
        }
        if (p.size() == 2 && all_alpha) continue;           // region
        if (p.size() == 3 && all_digit) continue;           // UN M.49 region
        if (p.size() == 4 && all_alpha) continue;           // script
        if (p.size() >= 5 && p.size() <= 8 && all_alnum) continue;  // variant
        if (p.size() == 4 && is_ascii_digit(p[0]) && all_alnum) continue;
        return false;
    }
    if (canonical != nullptr) {
        canonical->assign(raw);
        for (char& c : *canonical) c = ascii_lower(c);
    }
    return true;
}

bool validate_scripts(const std::string& raw, std::vector<std::string>* out) {
    if (out != nullptr) out->clear();
    if (raw.empty()) return true;  // empty script list is contract-legal (R3-09)
    std::size_t count = 0;
    std::size_t start = 0;
    while (start <= raw.size()) {
        while (start < raw.size() &&
               (raw[start] == ' ' || raw[start] == '\t' || raw[start] == ';')) {
            ++start;  // tolerate space/tab/semicolon separators from hostile input
        }
        if (start >= raw.size()) break;
        std::size_t end = start;
        while (end < raw.size() && raw[end] != ' ' && raw[end] != '\t' &&
               raw[end] != ';') {
            ++end;
        }
        const std::string_view code(raw.data() + start, end - start);
        bool ok = code.size() == 4;
        for (char c : code) ok = ok && is_ascii_alpha(c);
        if (!ok) return false;
        if (count >= kMaxScripts) return false;
        // The 8-code cap (4 bytes each + 7 separators = 39) implies the 64-byte
        // bound, so only the code-count check above is reachable (R4-19).
        if (out != nullptr) {
            // Case-insensitive acceptance, ISO 15924 Title-Case canonical
            // storage ([A-Z][a-z]{3}) per R4-04: "latn"/"LATN"/"LaTn" all
            // store as "Latn".
            std::string canonical(code);
            canonical[0] = static_cast<char>(
                canonical[0] >= 'a' && canonical[0] <= 'z' ? canonical[0] - 'a' + 'A'
                                                           : canonical[0]);
            for (std::size_t k = 1; k < canonical.size(); ++k) {
                canonical[k] = ascii_lower(canonical[k]);
            }
            out->push_back(std::move(canonical));
        }
        ++count;
        start = end;
    }
    return true;
}

// Pure truncation helper (R5-08), exposed for the focused unit tests because
// Windows cannot inject an environment value larger than the retained bound:
// cuts `value` to `limit` bytes at the last complete `separator`-delimited
// item boundary, dropping the incomplete trailing item entirely so a partial
// valid-shaped tag can never be admitted. With a separator that never occurs
// (e.g. '\0' for a single-valued variable) an oversized value drops as a
// whole. Complete item order, content and count are otherwise preserved.
std::string truncate_env_list(std::string value, std::size_t limit, char separator) {
    if (value.size() <= limit) return value;
    if (limit == 0) return std::string();
    // A complete item ends at a separator position p <= limit; rfind only
    // searches positions <= limit, so a separator beyond the limit (and the
    // partial item it terminates) is never selected.
    const std::size_t p = value.rfind(separator, limit);
    if (p == std::string::npos) return std::string();
    return value.substr(0, p);
}

namespace {

// Canonicalize a raw candidate: validate the tag, then the scripts; journal
// rejects. Returns true when the tag is usable (scripts may simply drop).
bool accept_entry(const std::string& raw_tag, const std::string& raw_scripts,
                  std::vector<std::string>* rejected, Entry* entry) {
    std::string tag;
    if (!validate_tag(raw_tag, &tag)) {
        journal_rejected(rejected, raw_tag);
        return false;
    }
    std::vector<std::string> scripts;
    if (!validate_scripts(raw_scripts, &scripts)) {
        // Scripts-invalid never echoes the tag: bounded platform constant
        // (R4-21). The entry is rejected as a whole, matching the adapter
        // contract that a malformed scripts suffix invalidates the item.
        journal_constant(rejected, kJournalScriptsInvalid);
        return false;
    }
    entry->tag = std::move(tag);
    entry->scripts = std::move(scripts);
    entry->enumerated = true;
    return true;
}

// Deterministic ordering and input-order first-wins dedup (R4-12): an
// unstable sort would make which duplicate survives unspecified, so the sort
// is stable and the first occurrence in enumeration order wins.
void finalize(std::vector<Entry>* entries) {
    std::stable_sort(entries->begin(), entries->end(),
                     [](const Entry& a, const Entry& b) { return a.tag < b.tag; });
    entries->erase(std::unique(entries->begin(), entries->end(),
                               [](const Entry& a, const Entry& b) {
                                   return a.tag == b.tag;
                               }),
                   entries->end());
    if (entries->size() > kMaxEntries) entries->resize(kMaxEntries);
}

// ---------------------------------------------------------------------------
// Tier 1: CROW_TEST_LOCALES adapter (bounded synthetic operator input).
// ---------------------------------------------------------------------------

// Bounded env read (R4-20/R4-21/R4-25): a hostile or broken environment can
// hold a very long value; every tier retains at most kMaxEnvValue bytes (the
// Windows per-variable limit), consistently for the adapter and the POSIX
// locale variables.
constexpr std::size_t kMaxEnvValue = 32767;
std::string bounded_env(const char* name) {
    std::string value = getenv_string(name);
    if (value.size() > kMaxEnvValue) value.resize(kMaxEnvValue);
    return value;
}

bool tier_test_adapter(std::vector<Entry>* entries, std::vector<std::string>* rejected,
                       std::string* note) {
    // Trimmed, bounded read: a blank value means "tier absent" exactly as
    // before (the item-level trim below still applies per entry). On
    // retained-size truncation the incomplete trailing comma-item is dropped
    // (R5-08), never partially admitted.
    std::string value = truncate_env_list(bounded_env("CROW_TEST_LOCALES"),
                                          kMaxEnvValue, ',');
    const std::size_t value_first = value.find_first_not_of(" \t");
    const std::size_t value_last = value.find_last_not_of(" \t");
    value = value_first == std::string::npos
                ? std::string()
                : value.substr(value_first, value_last - value_first + 1);
    if (value.empty()) return false;
    bool any = false;
    std::size_t start = 0;
    while (start <= value.size() && entries->size() < kMaxEntries) {
        const std::size_t comma = value.find(',', start);
        const std::size_t end = comma == std::string::npos ? value.size() : comma;
        std::string item = value.substr(start, end - start);
        // Trim surrounding whitespace; an optional "=Latn Cyrl" suffix
        // carries synthetic scripts as a space-separated ISO 15924 list
        // (also bounded by the shared validator).
        const std::size_t first = item.find_first_not_of(" \t");
        const std::size_t last = item.find_last_not_of(" \t");
        item = first == std::string::npos ? std::string() : item.substr(first, last - first + 1);
        std::string raw_scripts;
        const std::size_t eq = item.find('=');
        if (eq != std::string::npos) {
            raw_scripts = item.substr(eq + 1);
            item = item.substr(0, eq);
        }
        Entry e;
        e.source = "test-adapter";
        if (!item.empty() && accept_entry(item, raw_scripts, rejected, &e)) {
            entries->push_back(std::move(e));
            any = true;
        } else if (item.empty()) {
            journal_rejected(rejected, item);
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    if (!any) return false;
    finalize(entries);
    *note = "test-adapter (CROW_TEST_LOCALES)";
    return true;
}

#ifdef _WIN32
// ---------------------------------------------------------------------------
// Tier 2: Windows NLS. Three explicit EnumSystemLocalesEx passes; installed UI
// languages are matched separately, never inferred from the locale table.
// ---------------------------------------------------------------------------

struct NlsCollect {
    std::vector<Entry>* entries;
    std::vector<std::string>* rejected;
    std::set<std::string> seen;
};

// Strict UTF-16 -> UTF-8 (WC_ERR_INVALID_CHARS): unpaired surrogates fail
// loudly instead of degrading into U+FFFD. `wide_len` in wchar units, -1 for a
// NUL-terminated string; embedded NULs are preserved so double-NUL-separated
// UI language lists survive into the splitter. A -1 length is resolved to an
// explicit wcslen up front: with a literal -1 the API counts the terminating
// NUL in its size calculation, and a buffer sized without it would be one
// byte short on the write call (ERROR_INSUFFICIENT_BUFFER). Explicit lengths
// never involve a terminator.
bool wide_to_utf8_strict(const wchar_t* wide, int wide_len, std::string* out) {
    if (wide == nullptr) return false;
    if (wide_len < 0) {
        wide_len = static_cast<int>(std::wcslen(wide));
    }
    if (wide_len == 0) {
        out->clear();  // empty name converts to an empty string, not a failure
        return true;
    }
    const int len = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide,
                                          wide_len, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return false;
    // The second call receives the real buffer extent (R4-18): out holds
    // exactly `len` bytes and WideCharToMultiByte can never write past it.
    out->resize(static_cast<std::size_t>(len));
    const int out_len = static_cast<int>(out->size());
    if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, wide_len,
                              out->data(), out_len, nullptr, nullptr) <= 0) {
        return false;
    }
    return true;
}

BOOL CALLBACK nls_enum_proc(LPWSTR locale_name, DWORD /*flags*/, LPARAM lparam) {
    auto* collect = reinterpret_cast<NlsCollect*>(lparam);
    std::string name;
    if (!wide_to_utf8_strict(locale_name, -1, &name)) {
        journal_constant(collect->rejected, kJournalConversionFailure);
        return TRUE;  // enumeration continues; one bad name never aborts
    }
    std::string tag;
    if (!validate_tag(name, &tag)) {
        // Genuinely invalid name (measured on the acceptance host: the empty
        // "" name that LOCALE_WINDOWS and LOCALE_NEUTRALDATA both lead with).
        journal_rejected(collect->rejected, name);
        return TRUE;
    }
    if (!collect->seen.insert(tag).second) {
        // Valid but already enumerated by an earlier pass: skip silently
        // (R4-03). Measured callback counts on the acceptance host
        // (Windows 11): LOCALE_WINDOWS 913, LOCALE_SUPPLEMENTAL 0,
        // LOCALE_NEUTRALDATA 308; the neutral-data names re-walk the WINDOWS
        // set and are dropped here, not journaled, so `entries` and
        // `rejected_tags` stay disjoint by tag.
        return TRUE;
    }
    wchar_t buffer[256] = {};
    std::string scripts_raw;
    if (::GetLocaleInfoEx(locale_name, LOCALE_SSCRIPTS, buffer, 256) > 0) {
        if (!wide_to_utf8_strict(buffer, -1, &scripts_raw)) scripts_raw.clear();
    }
    std::vector<std::string> scripts;
    if (!validate_scripts(scripts_raw, &scripts)) {
        scripts.clear();  // scripts are routing metadata; a bad list drops, not rejects
    }
    Entry e;
    e.tag = std::move(tag);
    e.scripts = std::move(scripts);
    e.source = "windows-nls";
    e.enumerated = true;
    collect->entries->push_back(std::move(e));
    return TRUE;
}

void mark_installed_ui(std::vector<Entry>* entries) {
    // User + system preferred UI languages; match by lowercase primary tag.
    // NOTE: Get(User|System)PreferredUILanguages dereferences pulNumLanguages
    // unconditionally on Windows 11 (verified on the acceptance host: a null
    // counter segfaults even for a size query), so a real ULONG is always
    // passed. A 256-wchar stack buffer covers any realistic fallback chain;
    // the rare overflow path re-queries the exact size into a heap buffer.
    std::set<std::string> ui_tags;
    using UiLangFn = BOOL(WINAPI*)(DWORD, PULONG, PZZWSTR, PULONG);
    const UiLangFn fns[2] = {&::GetUserPreferredUILanguages,
                             &::GetSystemPreferredUILanguages};
    for (int fn = 0; fn < 2; ++fn) {
        wchar_t stack_buf[256] = {};
        ULONG num = 0;
        ULONG count = 256;
        std::wstring wide;
        const wchar_t* data = stack_buf;
        if (!fns[fn](MUI_LANGUAGE_NAME, &num, stack_buf, &count)) {
            ULONG needed = 0;
            num = 0;
            if (!fns[fn](MUI_LANGUAGE_NAME, &num, nullptr, &needed) || needed == 0 ||
                needed > 4096) {
                continue;
            }
            wide.assign(needed, L'\0');
            count = needed;
            if (!fns[fn](MUI_LANGUAGE_NAME, &num, wide.data(), &count)) continue;
            data = wide.data();
        }
        // Scan only within the extent the API reported (`count` chars,
        // including terminators): stop at the double NUL or at count-1,
        // whichever comes first, so a malformed list can never read past the
        // buffer (R4-18).
        std::string raw;
        int wide_len = 0;
        const int limit = count > 0 ? static_cast<int>(count) - 1 : 0;
        while (wide_len < limit &&
               (data[wide_len] != L'\0' || data[wide_len + 1] != L'\0')) {
            ++wide_len;
        }
        if (!wide_to_utf8_strict(data, wide_len, &raw)) continue;
        std::size_t start = 0;
        while (start <= raw.size()) {
            const std::size_t nul = raw.find('\0', start);
            const std::size_t end = nul == std::string::npos ? raw.size() : nul;
            std::string item = raw.substr(start, end - start);
            std::string tag;
            if (!item.empty() && validate_tag(item, &tag)) {
                ui_tags.insert(tag);
                const std::size_t dash = tag.find('-');
                if (dash != std::string::npos) ui_tags.insert(tag.substr(0, dash));
            }
            if (nul == std::string::npos) break;
            start = nul + 1;
        }
    }
    LANGID lang = ::GetUserDefaultUILanguage();
    wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
    if (::LCIDToLocaleName(MAKELCID(lang, SORT_DEFAULT), name, LOCALE_NAME_MAX_LENGTH, 0) > 0) {
        std::string tag;
        if (wide_to_utf8_strict(name, -1, &tag) && validate_tag(tag, &tag)) {
            ui_tags.insert(tag);
        }
    }
    for (Entry& e : *entries) {
        const std::size_t dash = e.tag.find('-');
        const std::string primary = dash == std::string::npos ? e.tag : e.tag.substr(0, dash);
        e.installed_ui = ui_tags.count(e.tag) > 0 || ui_tags.count(primary) > 0;
    }
}

bool tier_windows_nls(std::vector<Entry>* entries, std::vector<std::string>* rejected,
                      std::string* note) {
    NlsCollect collect{entries, rejected, {}};
    for (DWORD flags : {LOCALE_WINDOWS, LOCALE_SUPPLEMENTAL, LOCALE_NEUTRALDATA}) {
        if (::EnumSystemLocalesEx(nls_enum_proc, flags, reinterpret_cast<LPARAM>(&collect),
                                  nullptr) == FALSE) {
            // A failed pass is not fatal: keep whatever the other passes yielded.
            continue;
        }
    }
    if (entries->empty()) return false;
    mark_installed_ui(entries);
    finalize(entries);
    *note = "windows-nls (EnumSystemLocalesEx: WINDOWS, SUPPLEMENTAL, NEUTRALDATA)";
    return true;
}
#endif  // _WIN32
// ---------------------------------------------------------------------------
// Tier 3: POSIX locale environment. Compiled on every platform (R4-02): the
// variables are read through getenv_string, so the tier is also a degraded
// fallback on Windows hosts whose NLS enumeration yields nothing, exactly the
// plan:73 order (operator input -> NLS -> POSIX locale env -> CLDR).
// LANGUAGE may hold a colon list; LC_ALL > LC_MESSAGES > LANG; the ".codeset"
// and "@modifier" suffixes and '_' separators are normalized into the BCP-47
// subset.
// ---------------------------------------------------------------------------

std::string normalize_posix_locale(std::string raw) {
    const std::size_t dot = raw.find('.');
    if (dot != std::string::npos) raw = raw.substr(0, dot);
    const std::size_t at = raw.find('@');
    if (at != std::string::npos) raw = raw.substr(0, at);
    for (char& c : raw) {
        if (c == '_') c = '-';
    }
    return raw;
}

bool tier_posix_env(std::vector<Entry>* entries, std::vector<std::string>* rejected,
                    std::string* note) {
    std::vector<std::string> candidates;
    // LANGUAGE is a colon list; the LC_* / LANG variables are single-valued.
    // On retained-size truncation the incomplete trailing item drops whole
    // (R5-08): '\0' never occurs, so an oversized single value is discarded
    // instead of partially admitted.
    const std::string language =
        truncate_env_list(bounded_env("LANGUAGE"), kMaxEnvValue, ':');
    std::size_t start = 0;
    while (start <= language.size()) {
        const std::size_t colon = language.find(':', start);
        candidates.push_back(language.substr(
            start, colon == std::string::npos ? std::string::npos : colon - start));
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    const std::string lc_all =
        truncate_env_list(bounded_env("LC_ALL"), kMaxEnvValue, '\0');
    if (!lc_all.empty()) candidates.push_back(lc_all);
    const std::string lc_messages =
        truncate_env_list(bounded_env("LC_MESSAGES"), kMaxEnvValue, '\0');
    if (!lc_messages.empty()) candidates.push_back(lc_messages);
    const std::string lang =
        truncate_env_list(bounded_env("LANG"), kMaxEnvValue, '\0');
    if (!lang.empty()) candidates.push_back(lang);

    bool any = false;
    for (const std::string& raw : candidates) {
        Entry e;
        e.source = "posix-locale-env";
        if (accept_entry(normalize_posix_locale(raw), "", rejected, &e)) {
            entries->push_back(std::move(e));
            any = true;
        }
        if (entries->size() >= kMaxEntries) break;
    }
    if (!any) return false;
    finalize(entries);
    *note = "posix-locale-env (LANGUAGE/LC_ALL/LC_MESSAGES/LANG)";
    return true;
}

// ---------------------------------------------------------------------------
// Tier 4: generated CLDR universe (U2-owned data). The generated include is
// wired by U2; until then this tier reports unavailable rather than
// fabricating registry content.
// ---------------------------------------------------------------------------

bool tier_generated_cldr(std::vector<Entry>* entries, std::vector<std::string>* rejected,
                         std::string* note) {
#if CROW_HAVE_CLDR_UNIVERSE
    // U2 supplies generated/crow_cldr_locales.inc defining
    //   static const char* const kCldrTags[] / kCldrScripts[] (parallel arrays,
    //   self-asserted against drift and the 4096 cap inside the include).
    #include "generated/crow_cldr_locales.inc"
    bool any = false;
    for (std::size_t i = 0; i < kCldrUniverseCount && entries->size() < kMaxEntries; ++i) {
        Entry e;
        e.source = "generated-cldr";
        if (accept_entry(kCldrTags[i], kCldrScripts[i], rejected, &e)) {
            entries->push_back(std::move(e));
            any = true;
        }
    }
    if (!any) return false;
    finalize(entries);
    *note = "generated-cldr (U2 pinned registry)";
    return true;
#else
    return false;  // U2 data not linked yet; tier stays dark
#endif
}

}  // namespace

Snapshot enumerate(std::string* error) {
    Snapshot snapshot;
    std::vector<Entry> entries;
    std::string note;

    // Exclusive fallback order per plan:73: operator/adapter input -> NLS ->
    // POSIX locale env -> generated CLDR. On POSIX builds the env tier doubles
    // as the ambient tier (no NLS exists there); on Windows it is the
    // degraded-NLS fallback compiled in by R4-02.
    bool ok = tier_test_adapter(&entries, &snapshot.rejected_tags, &note);
#ifdef _WIN32
    if (!ok) ok = tier_windows_nls(&entries, &snapshot.rejected_tags, &note);
#endif
    if (!ok) ok = tier_posix_env(&entries, &snapshot.rejected_tags, &note);
    if (!ok) ok = tier_generated_cldr(&entries, &snapshot.rejected_tags, &note);

    if (!ok) {
        snapshot.source_note = "unavailable: no locale tier produced a valid entry";
        if (error != nullptr) {
            *error = "no locale source available (adapter empty/absent, NLS/POSIX "
                     "enumeration yielded no valid tag, generated CLDR universe not linked)";
        }
        return snapshot;
    }
    snapshot.entries = std::move(entries);
    snapshot.source_note = note;
    return snapshot;
}

#ifdef CROW_LOCALE_TEST_TIERS
Snapshot enumerate_tier_for_test(int tier, std::string* error) {
    Snapshot snapshot;
    std::vector<Entry> entries;
    std::string note;
    bool ok = false;
    switch (tier) {
        case 1:
            ok = tier_test_adapter(&entries, &snapshot.rejected_tags, &note);
            break;
        case 2:
#ifdef _WIN32
            ok = tier_windows_nls(&entries, &snapshot.rejected_tags, &note);
#else
            ok = tier_posix_env(&entries, &snapshot.rejected_tags, &note);
#endif
            break;
        case 3:
            ok = tier_posix_env(&entries, &snapshot.rejected_tags, &note);
            break;
        case 4:
            ok = tier_generated_cldr(&entries, &snapshot.rejected_tags, &note);
            break;
        default:
            if (error != nullptr) *error = "unknown tier";
            return snapshot;
    }
    if (!ok && error != nullptr) {
        *error = "tier produced no valid entry";
    }
    snapshot.entries = std::move(entries);
    snapshot.source_note = note;
    return snapshot;
}
#endif  // CROW_LOCALE_TEST_TIERS

}  // namespace locales
}  // namespace platform
}  // namespace crow
