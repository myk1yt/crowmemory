// crow_migrate.cpp - v1.5 value_bank.json -> v2 crow.db migration (S10).
//
// Native twin of core/migrate_from_v1.py. The oracle is the specification;
// every branch below maps to a line of it:
//
//   _is_junk          -> is_junk_entry        (JUNK_KEYS / JUNK_VALUE_MARKERS)
//   _entry_polarity   -> entry_polarity       (sign(polarity_net|polarity) x |importance|)
//   source_fingerprint-> source_fingerprint   (SHA-256 over the bank CONTENT)
//   read/write_fingerprint -> same names     (.migrated_v1.json guard, atomic)
//   _migrate_system_prompt -> seed_system_prompt (byte-identical, backup, never raises)
//   migrate()         -> migrate()            (filters, per-entry isolation,
//                                               counts, guard, prompt, fingerprint)
//
// Deliberate porting decisions, all invisible unless the matching input shows
// up in a bank:
//
//   * str()/int()/float() conversions of loosely typed fields are reproduced
//     (python_str / python_to_int / python_to_float), so a bank that stores
//     "importance": "2" or "register": 7 behaves exactly like the oracle.
//   * The junk-key comparison is a Unicode-aware strip + lowercase, because
//     the oracle calls str.strip().str.lower() before the set membership test.
//   * error_detail carries the native exception text instead of the Python
//     one; it is informational and never part of a count identity.
//   * The fingerprint file is compact JSON. The oracle writes it with
//     json.dump's default ", "/": " separators; both spellings parse to the
//     same object, and the guard only ever compares the digest field.

#include "db/crow_migrate.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "platform/crow_platform.hpp"
#include "text/crow_sanitize.hpp"
#include "text/crow_text.hpp"

namespace crow::db {
namespace {

// ---------------------------------------------------------------------------
// Oracle constants (core/migrate_from_v1.py)
// ---------------------------------------------------------------------------

constexpr std::string_view kJunkKeys[] = {"k", "test key", "test", "hello"};
constexpr std::string_view kJunkValueMarkers[] = {"[CHECKPOINT]",
                                                  "Whiteboard state:",
                                                  "Dep analysis:"};
// Default importance when the field is missing or not float-convertible.
constexpr double kDefaultImportance = 1.0;
// The default source paths of the oracle are CLI/installer policy; the library
// requires an explicit src_prompt and treats "not engaged" as "no seeding".
constexpr std::string_view kDbFileName = "crow.db";
// Python's str(exc)[:200] slice for error_detail entries.
constexpr std::size_t kErrorDetailMaxChars = 200;
// Nesting budget for the shared depth scanner (R3-S4): nlohmann 3.12.0
// parses and destroys iteratively, so the stack risk is not json::parse
// itself but the recursive DOM consumers downstream (value.dump() and
// per-element walkers) on a repo-shipped value_bank.json nesting 200k arrays
// deep during install auto-migrate. The oracle survives the same input
// through CPython's recursion limit and then fails the load; refusing to
// parse first is the same observable outcome. Same budget as the hook
// payload scanner.
constexpr std::size_t kJsonNestingCap = 200;

// ---------------------------------------------------------------------------
// UTF-8 walking (bank strings are valid UTF-8 by JSON construction; a broken
// byte is passed through as its own unit so a walk can never run away)
// ---------------------------------------------------------------------------

[[nodiscard]] std::size_t utf8_sequence_width(std::string_view text,
                                              std::size_t index) {
    const auto lead = static_cast<unsigned char>(text[index]);
    std::size_t width = 1;
    if (lead >= 0xF0) {
        width = 4;
    } else if (lead >= 0xE0) {
        width = 3;
    } else if (lead >= 0xC0) {
        width = 2;
    }
    if (index + width > text.size()) {
        return 1;
    }
    for (std::size_t k = 1; k < width; ++k) {
        if ((static_cast<unsigned char>(text[index + k]) & 0xC0) != 0x80) {
            return 1;
        }
    }
    return width;
}

[[nodiscard]] std::uint32_t utf8_code_point(std::string_view text,
                                            std::size_t index,
                                            std::size_t width) {
    const auto lead = static_cast<unsigned char>(text[index]);
    if (width == 1) {
        return lead;
    }
    // 2-byte lead keeps 5 payload bits, 3-byte keeps 4, 4-byte keeps 3.
    std::uint32_t code = lead & (0xFFU >> (width + 1));
    for (std::size_t k = 1; k < width; ++k) {
        code = (code << 6) |
               (static_cast<unsigned char>(text[index + k]) & 0x3F);
    }
    return code;
}

// Python str.strip(): every code point where str.isspace() is true.
[[nodiscard]] std::string python_strip(std::string_view text) {
    std::size_t begin = 0;
    while (begin < text.size()) {
        const std::size_t width = utf8_sequence_width(text, begin);
        if (!text::is_unicode_space(utf8_code_point(text, begin, width))) {
            break;
        }
        begin += width;
    }
    std::size_t end = text.size();
    while (end > begin) {
        std::size_t start = end - 1;
        while (start > begin &&
               (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80) {
            --start;
        }
        const std::size_t width = utf8_sequence_width(text, start);
        if (!text::is_unicode_space(utf8_code_point(text, start, width))) {
            break;
        }
        end = start;
    }
    return std::string(text.substr(begin, end - begin));
}

// Python str.lower() restricted to what can enter the ASCII junk set: the
// ASCII fold plus U+212A KELVIN SIGN, the only other code point whose Python
// lowercase is a single ASCII letter. Every other code point lowercases to
// itself or to a non-ASCII letter and can never match.
[[nodiscard]] std::string python_lower_ascii_set(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t index = 0;
    while (index < text.size()) {
        const std::size_t width = utf8_sequence_width(text, index);
        const std::uint32_t code = utf8_code_point(text, index, width);
        if (code >= 'A' && code <= 'Z') {
            out.push_back(static_cast<char>(code + 32));
        } else if (code == 0x212A) {
            out.push_back('k');
        } else {
            out.append(text, index, width);
        }
        index += width;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Python value semantics over JSON
// ---------------------------------------------------------------------------

[[nodiscard]] std::string python_type_name(const json& value) {
    if (value.is_string()) {
        return "str";
    }
    if (value.is_null()) {
        return "NoneType";
    }
    if (value.is_boolean()) {
        return "bool";
    }
    if (value.is_number_integer() || value.is_number_unsigned()) {
        return "int";
    }
    if (value.is_number_float()) {
        return "float";
    }
    if (value.is_array()) {
        return "list";
    }
    if (value.is_object()) {
        return "dict";
    }
    return "object";
}

// Python repr() of a str: single quotes unless the text contains a single
// quote and no double quote; backslash, newline, tab and CR are escaped.
[[nodiscard]] std::string python_quote(std::string_view text) {
    bool has_single = false;
    bool has_double = false;
    for (const char character : text) {
        if (character == '\'') {
            has_single = true;
        } else if (character == '"') {
            has_double = true;
        }
    }
    const char quote = (has_single && !has_double) ? '"' : '\'';
    std::string out;
    out.push_back(quote);
    for (const char character : text) {
        switch (character) {
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (character == quote) {
                    out.push_back('\\');
                }
                out.push_back(character);
                break;
        }
    }
    out.push_back(quote);
    return out;
}

// Python repr(): what str() of a container produces, and what a scalar
// container element produces. Floats use nlohmann's shortest round-trip
// form, which matches CPython's repr for every finite double.
[[nodiscard]] std::string python_repr(const json& value) {
    if (value.is_string()) {
        return python_quote(value.get<std::string>());
    }
    if (value.is_null()) {
        return "None";
    }
    if (value.is_boolean()) {
        return value.get<bool>() ? "True" : "False";
    }
    if (value.is_number()) {
        return value.dump();
    }
    if (value.is_array()) {
        std::string out = "[";
        bool first = true;
        for (const auto& element : value) {
            if (!first) {
                out += ", ";
            }
            out += python_repr(element);
            first = false;
        }
        out += "]";
        return out;
    }
    if (value.is_object()) {
        std::string out = "{";
        bool first = true;
        for (const auto& item : value.items()) {
            if (!first) {
                out += ", ";
            }
            out += python_quote(item.key()) + ": " + python_repr(item.value());
            first = false;
        }
        out += "}";
        return out;
    }
    return value.dump();
}

// Python str(): the string itself for text, repr() for everything else.
[[nodiscard]] std::string python_str(const json& value) {
    if (value.is_string()) {
        return value.get<std::string>();
    }
    return python_repr(value);
}

// Python truthiness for the "entries" or "items" or [] chain.
[[nodiscard]] bool truthy(const json& value) {
    if (value.is_null() || value.is_boolean()) {
        return value.is_boolean() && value.get<bool>();
    }
    if (value.is_number()) {
        return value.get<double>() != 0.0;
    }
    if (value.is_string()) {
        return !value.get_ref<const std::string&>().empty();
    }
    return !value.empty();
}

// Removes underscores that sit between two digits, the only underscore
// placement Python's float()/int() string parsers accept.
[[nodiscard]] std::string strip_digit_underscores(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '_' && i > 0 && i + 1 < text.size() &&
            std::isdigit(static_cast<unsigned char>(text[i - 1])) != 0 &&
            std::isdigit(static_cast<unsigned char>(text[i + 1])) != 0) {
            continue;
        }
        out.push_back(text[i]);
    }
    return out;
}

// Python float(): numbers pass through, booleans become 1.0/0.0, strings are
// parsed (surrounding whitespace, sign, decimal/exponent, inf/nan spellings)
// and anything else is not convertible, which the caller treats the way the
// oracle's except (TypeError, ValueError) does.
[[nodiscard]] bool python_to_float(const json& value, double& out) {
    if (value.is_number()) {
        out = value.get<double>();
        return true;
    }
    if (value.is_boolean()) {
        out = value.get<bool>() ? 1.0 : 0.0;
        return true;
    }
    if (!value.is_string()) {
        return false;
    }
    std::string text = python_strip(value.get<std::string>());
    text = strip_digit_underscores(text);
    if (text.empty()) {
        return false;
    }
    // strtod would accept hex and parenthesised negatives; float() does not.
    for (const char character : text) {
        const char lowered = static_cast<char>(
            std::tolower(static_cast<unsigned char>(character)));
        if (lowered == 'x' || character == '(' || character == ')') {
            return false;
        }
    }
    char* end = nullptr;
    const double parsed = std::strtod(text.c_str(), &end);
    if (end == nullptr || *end != '\0') {
        return false;
    }
    out = parsed;
    return true;
}

// Python int(): truncates floats toward zero, accepts digit strings, and
// raises on anything else. `overflow` reports the values a SQLite bind would
// refuse (the oracle's per-entry error), not a parse failure.
[[nodiscard]] bool python_to_int(const json& value, std::int64_t& out,
                                 bool& overflow) {
    overflow = false;
    if (value.is_number_integer() || value.is_number_unsigned()) {
        if (value.is_number_unsigned()) {
            const std::uint64_t raw = value.get<std::uint64_t>();
            if (raw > static_cast<std::uint64_t>(
                          std::numeric_limits<std::int64_t>::max())) {
                overflow = true;
                out = std::numeric_limits<std::int64_t>::max();
                return true;
            }
            out = static_cast<std::int64_t>(raw);
            return true;
        }
        out = value.get<std::int64_t>();
        return true;
    }
    if (value.is_boolean()) {
        out = value.get<bool>() ? 1 : 0;
        return true;
    }
    if (value.is_number_float()) {
        const double raw = value.get<double>();
        if (!std::isfinite(raw)) {
            return false;  // int(inf) / int(nan) raise, they do not overflow
        }
        constexpr double kInt64Max = 9223372036854775807.0;
        constexpr double kInt64Min = -9223372036854775808.0;
        if (raw >= kInt64Max + 1.0 || raw < kInt64Min) {
            overflow = true;
            out = raw < 0 ? std::numeric_limits<std::int64_t>::min()
                          : std::numeric_limits<std::int64_t>::max();
            return true;
        }
        out = static_cast<std::int64_t>(raw);
        return true;
    }
    if (!value.is_string()) {
        return false;
    }
    const std::string text = strip_digit_underscores(
        python_strip(value.get<std::string>()));
    if (text.empty()) {
        return false;
    }
    std::size_t index = 0;
    bool negative = false;
    if (text[index] == '+' || text[index] == '-') {
        negative = text[index] == '-';
        ++index;
    }
    if (index >= text.size()) {
        return false;
    }
    std::uint64_t magnitude = 0;
    for (std::size_t i = index; i < text.size(); ++i) {
        const auto digit = static_cast<unsigned char>(text[i]);
        if (std::isdigit(digit) == 0) {
            return false;
        }
        const auto value_digit = static_cast<std::uint64_t>(digit - '0');
        if (magnitude > (std::numeric_limits<std::uint64_t>::max() - value_digit) / 10) {
            overflow = true;
            out = negative ? std::numeric_limits<std::int64_t>::min()
                           : std::numeric_limits<std::int64_t>::max();
            return true;
        }
        magnitude = magnitude * 10 + value_digit;
    }
    const std::uint64_t limit =
        negative ? static_cast<std::uint64_t>(1) << 63
                : static_cast<std::uint64_t>(
                      std::numeric_limits<std::int64_t>::max());
    if (magnitude > limit) {
        overflow = true;
        out = negative ? std::numeric_limits<std::int64_t>::min()
                       : std::numeric_limits<std::int64_t>::max();
        return true;
    }
    out = negative ? -static_cast<std::int64_t>(magnitude)
                   : static_cast<std::int64_t>(magnitude);
    return true;
}

// Python str(exc)[:200] by code points, so a multi-byte message can never be
// cut in half.
[[nodiscard]] std::string truncate_code_points(const std::string& text,
                                               std::size_t limit) {
    return text::code_point_slice(text, 0, limit);
}

// CPython's json.loads() refuses a leading UTF-8 byte order mark, while
// nlohmann's parser silently skips it. A bank or guard file that starts with
// EF BB BF must therefore be rejected here, or the native port would accept a
// document the oracle refuses (a BOM bank would migrate instead of raising,
// and a BOM guard file would arm the fingerprint guard instead of reading
// as absent).
[[nodiscard]] bool has_utf8_bom(std::string_view text) {
    return text.size() >= 3 &&
           static_cast<unsigned char>(text[0]) == 0xEF &&
           static_cast<unsigned char>(text[1]) == 0xBB &&
           static_cast<unsigned char>(text[2]) == 0xBF;
}

[[nodiscard]] bool is_known_register(std::string_view reg) {
    for (const std::string_view known : kRegisters) {
        if (known == reg) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Junk filter and polarity (oracle _is_junk / _entry_polarity)
// ---------------------------------------------------------------------------

[[nodiscard]] bool is_junk_entry(const json& entry) {
    const auto key_it = entry.find("key");
    const std::string key = key_it != entry.end() ? python_str(*key_it)
                                                  : std::string();
    const std::string folded = python_lower_ascii_set(python_strip(key));
    for (const std::string_view junk : kJunkKeys) {
        if (folded == junk) {
            return true;
        }
    }
    const auto value_it = entry.find("value");
    const std::string value = value_it != entry.end() ? python_str(*value_it)
                                                      : std::string();
    for (const std::string_view marker : kJunkValueMarkers) {
        if (value.find(marker) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// Contract S10: sign(polarity_net or stored polarity) x importance magnitude.
// A missing, null or non-numeric polarity is positive; a missing or
// non-numeric importance has magnitude 1.0.
[[nodiscard]] double entry_polarity(const json& entry) {
    const json* raw = nullptr;
    const auto net_it = entry.find("polarity_net");
    if (net_it != entry.end()) {
        raw = &*net_it;
    } else {
        const auto polarity_it = entry.find("polarity");
        if (polarity_it != entry.end()) {
            raw = &*polarity_it;
        }
    }
    double sign = 1.0;
    if (raw != nullptr && !raw->is_null()) {
        double value = 0.0;
        if (python_to_float(*raw, value)) {
            // NaN >= 0 is false in Python too, so a NaN polarity is negative.
            sign = value >= 0.0 ? 1.0 : -1.0;
        }
    }
    double magnitude = kDefaultImportance;
    const auto importance_it = entry.find("importance");
    if (importance_it != entry.end()) {
        double value = 0.0;
        if (python_to_float(*importance_it, value)) {
            magnitude = std::fabs(value);
        }
    }
    return sign * magnitude;
}

// ---------------------------------------------------------------------------
// File helpers
// ---------------------------------------------------------------------------

[[nodiscard]] std::string path_utf8(const std::filesystem::path& path) {
    return platform::path_to_utf8(path);
}

// Portable st_mtime. The file_clock epoch differs per standard library
// (1601 on MSVC, 1970 on libstdc++), so the offset is measured at run time
// instead of being assumed.
[[nodiscard]] std::optional<double> file_mtime_seconds(
    const std::filesystem::path& path) {
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(path, ec);
    if (ec) {
        return std::nullopt;
    }
    const auto file_now = std::filesystem::file_time_type::clock::now();
    const auto system_now = std::chrono::system_clock::now();
    const auto offset = std::chrono::duration_cast<
        std::chrono::system_clock::duration>(stamp - file_now);
    const auto converted = std::chrono::time_point_cast<
        std::chrono::system_clock::duration>(system_now + offset);
    const double seconds =
        std::chrono::duration<double>(converted.time_since_epoch()).count();
    if (!std::isfinite(seconds)) {
        return std::nullopt;
    }
    return seconds;
}

// time.strftime("%Y%m%d_%H%M%S") from the local clock (CROW_TEST_NOW aware).
// A broken clock falls back to a fixed stamp instead of an empty name.
[[nodiscard]] std::string local_stamp() {
    const std::string iso = platform::now_iso8601_seconds();
    std::string digits;
    digits.reserve(14);
    for (const char character : iso) {
        if (character >= '0' && character <= '9') {
            digits.push_back(character);
        }
    }
    if (digits.size() < 14) {
        return std::string("00000000_000000");
    }
    digits.resize(14);
    digits.insert(8, 1, '_');
    return digits;
}

[[nodiscard]] bool source_is_regular_file(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

// ---------------------------------------------------------------------------
// Report counters
// ---------------------------------------------------------------------------

struct Counters {
    std::int64_t processed = 0;
    std::int64_t inserted = 0;
    std::int64_t merged = 0;
    std::int64_t rejected = 0;
    std::int64_t skipped_junk = 0;
    std::int64_t skipped_invalid = 0;
    std::int64_t errors = 0;
};

// ---------------------------------------------------------------------------
// Stored timestamp / ingest_count restore (oracle post-ingest UPDATE)
// ---------------------------------------------------------------------------

void restore_stored_fields(Database& db, const json& entry,
                           const json& result) {
    std::vector<std::string> sets;
    std::vector<SqlValue> params;
    const auto timestamp_it = entry.find("timestamp");
    if (timestamp_it != entry.end() && !timestamp_it->is_null()) {
        double timestamp = 0.0;
        if (python_to_float(*timestamp_it, timestamp)) {
            sets.emplace_back("created_at = ?");
            params.emplace_back(timestamp);
            sets.emplace_back("updated_at = ?");
            params.emplace_back(timestamp);
        }
    }
    const auto count_it = entry.find("ingest_count");
    if (count_it != entry.end() && !count_it->is_null()) {
        std::int64_t ingest_count = 0;
        bool overflow = false;
        if (python_to_int(*count_it, ingest_count, overflow)) {
            if (overflow) {
                // sqlite3 refuses to bind an int beyond 64 bits.
                throw std::runtime_error(
                    "Python int too large to convert to SQLite INTEGER");
            }
            sets.emplace_back("ingest_count = MAX(ingest_count, ?)");
            params.emplace_back(ingest_count);
        }
    }
    if (sets.empty()) {
        return;
    }
    const std::string entry_uid = result.at("entry_uid").get<std::string>();
    std::string sql = "UPDATE memories SET ";
    for (std::size_t i = 0; i < sets.size(); ++i) {
        if (i != 0) {
            sql += ", ";
        }
        sql += sets[i];
    }
    sql += " WHERE entry_uid = ?";
    params.emplace_back(entry_uid);
    Transaction txn(db);
    (void)db.execute(sql, params);
    txn.commit();
    db.note_rows_written();  // R4-C3: a migrated row changed
}

// ---------------------------------------------------------------------------
// system_prompt.md seeding (oracle _migrate_system_prompt)
// ---------------------------------------------------------------------------

void seed_system_prompt(const std::optional<std::filesystem::path>& src_prompt,
                        const std::filesystem::path& home, bool apply,
                        bool force_prompt, json& prompt) {
    prompt["dst"] = path_utf8(home / kMigratePromptName);
    if (!src_prompt.has_value()) {
        return;  // no source engaged: src stays null, nothing is seeded
    }
    try {
        const std::filesystem::path source = *src_prompt;
        const std::filesystem::path target = home / kMigratePromptName;
        prompt["src"] = path_utf8(source);
        if (!source_is_regular_file(source)) {
            return;  // a missing (or non-file) source is a quiet no-op
        }
        const bool target_exists = platform::file_exists(target);
        prompt["would_copy"] = force_prompt || !target_exists;
        if (!apply) {
            return;
        }
        if (target_exists && !force_prompt) {
            prompt["skipped_exists"] = true;
            return;
        }
        (void)platform::create_directories(home);
        if (target_exists) {
            // Forced overwrite: back the live file up first.
            const std::filesystem::path backup =
                target.string() + ".bak." + local_stamp();
            std::string live;
            std::string error;
            if (!platform::read_file(target, live, &error)) {
                throw std::runtime_error(error);
            }
            if (!platform::atomic_write_text(backup, live, &error)) {
                throw std::runtime_error(error);
            }
        }
        std::string content;
        std::string error;
        if (!platform::read_file(source, content, &error)) {
            throw std::runtime_error(error);
        }
        if (!platform::atomic_write_text(target, content, &error)) {
            throw std::runtime_error(error);
        }
        prompt["copied"] = true;
    } catch (const std::exception& exc) {
        prompt["error"] = truncate_code_points(exc.what(), kErrorDetailMaxChars);
    }
}

// ---------------------------------------------------------------------------
// Fingerprint guard
// ---------------------------------------------------------------------------

[[nodiscard]] json stored_digest(const json& stored) {
    const auto it = stored.find("src_sha256");
    if (it == stored.end() || !it->is_string()) {
        return json(nullptr);
    }
    return *it;
}

}  // namespace

// ---------------------------------------------------------------------------
// Public fingerprint helpers
// ---------------------------------------------------------------------------

std::filesystem::path fingerprint_path(const std::filesystem::path& home) {
    return Database::resolve_home(home) / kMigratedV1Name;
}

std::string source_fingerprint(const std::filesystem::path& src_json) {
    std::string raw;
    std::string error;
    if (!platform::read_file(src_json, raw, &error)) {
        throw DbError("OperationalError",
                      "cannot read source bank " + path_utf8(src_json) + ": " +
                          error);
    }
    return platform::sha256_hex(raw);
}

json read_fingerprint(const std::filesystem::path& home) {
    const std::filesystem::path path = fingerprint_path(home);
    std::string raw;
    std::string error;
    if (!platform::read_file(path, raw, &error)) {
        return json(nullptr);
    }
    // A fingerprint the depth scanner refuses is treated like any other
    // unreadable guard: absent (R3-S4). The file is written by this tool as
    // flat JSON, so a deep document can only be hostile hand-editing.
    if (!platform::json_nesting_within(raw, kJsonNestingCap)) {
        return json(nullptr);
    }
    const json parsed = json::parse(raw, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object() || has_utf8_bom(raw)) {
        return json(nullptr);
    }
    return parsed;
}

std::optional<json> write_fingerprint(const std::filesystem::path& home,
                                      const std::string& src_sha256,
                                      const json& report,
                                      std::optional<double> src_mtime,
                                      std::string* error) {
    json payload;
    payload["src_sha256"] = src_sha256;
    payload["src_mtime"] =
        src_mtime.has_value() ? json(*src_mtime) : json(nullptr);
    payload["processed"] = report.value("processed", std::int64_t{0});
    payload["inserted"] = report.value("inserted", std::int64_t{0});
    payload["merged"] = report.value("merged", std::int64_t{0});
    payload["applied_at"] = platform::now_seconds();

    const std::filesystem::path path = fingerprint_path(home);
    std::string write_error;
    if (!platform::atomic_write_text(path, payload.dump(), &write_error)) {
        if (error != nullptr) {
            *error = write_error;
        }
        return std::nullopt;
    }
    return payload;
}

// ---------------------------------------------------------------------------
// Options JSON boundary
// ---------------------------------------------------------------------------

json MigrateOptions::to_json() const {
    json out;
    out["src_json"] = path_utf8(src_json);
    out["home"] = home.has_value() ? json(path_utf8(*home)) : json(nullptr);
    out["apply"] = apply;
    out["scrub_junk"] = scrub_junk;
    out["src_prompt"] =
        src_prompt.has_value() ? json(path_utf8(*src_prompt)) : json(nullptr);
    out["force_prompt"] = force_prompt;
    out["force_migrate"] = force_migrate;
    return out;
}

MigrateOptions MigrateOptions::from_json(const json& value) {
    MigrateOptions out;
    const json source = value.is_object() ? value : json::object();
    if (const auto it = source.find("src_json");
        it != source.end() && it->is_string()) {
        out.src_json = platform::path_from_utf8(it->get<std::string>());
    }
    if (const auto it = source.find("home");
        it != source.end() && it->is_string()) {
        out.home = platform::path_from_utf8(it->get<std::string>());
    }
    if (const auto it = source.find("apply");
        it != source.end() && it->is_boolean()) {
        out.apply = it->get<bool>();
    }
    if (const auto it = source.find("scrub_junk");
        it != source.end() && it->is_boolean()) {
        out.scrub_junk = it->get<bool>();
    }
    if (const auto it = source.find("src_prompt");
        it != source.end() && it->is_string()) {
        out.src_prompt = platform::path_from_utf8(it->get<std::string>());
    }
    if (const auto it = source.find("force_prompt");
        it != source.end() && it->is_boolean()) {
        out.force_prompt = it->get<bool>();
    }
    if (const auto it = source.find("force_migrate");
        it != source.end() && it->is_boolean()) {
        out.force_migrate = it->get<bool>();
    }
    return out;
}

// ---------------------------------------------------------------------------
// migrate()
// ---------------------------------------------------------------------------

json migrate(const MigrateOptions& options) {
    const std::filesystem::path home =
        Database::resolve_home(options.home.value_or(std::filesystem::path{}));

    // One read feeds both the digest and the parser, exactly like the oracle:
    // a bank that changes between the two would otherwise be hashed as one
    // document and parsed as another.
    std::optional<double> src_mtime = file_mtime_seconds(options.src_json);
    std::optional<std::string> src_sha256;
    std::optional<std::string> raw_bytes;
    std::string read_error;
    {
        std::string raw;
        if (platform::read_file(options.src_json, raw, &read_error)) {
            raw_bytes = std::move(raw);
            src_sha256 = platform::sha256_hex(*raw_bytes);
        }
    }

    // The stored guard is reported in every mode, including the dry run.
    const json stored = read_fingerprint(home);

    Counters count;
    json per_register = json::object();
    std::vector<std::string> error_detail;

    // Assembles the oracle report with its exact key order. error_detail is
    // appended last, which is where the oracle's setdefault() puts it.
    auto build_report = [&](bool skipped_fingerprint_match) {
        json report;
        report["migrated"] = count.processed;
        report["processed"] = count.processed;
        report["inserted"] = count.inserted;
        report["merged"] = count.merged;
        report["rejected"] = count.rejected;
        report["skipped_junk"] = count.skipped_junk;
        report["skipped_invalid"] = count.skipped_invalid;
        report["errors"] = count.errors;
        report["per_register"] = per_register;
        report["dry_run"] = !options.apply;
        report["skipped_fingerprint_match"] = skipped_fingerprint_match;
        report["fingerprint"] = stored;
        json prompt;
        prompt["src"] = nullptr;
        prompt["dst"] = nullptr;
        prompt["would_copy"] = false;
        prompt["copied"] = false;
        prompt["skipped_exists"] = false;
        prompt["error"] = nullptr;
        seed_system_prompt(options.src_prompt, home, options.apply,
                           options.force_prompt, prompt);
        report["prompt"] = prompt;
        for (const std::string& detail : error_detail) {
            if (!report.contains("error_detail")) {
                report["error_detail"] = json::array();
            }
            report["error_detail"].push_back(detail);
        }
        return report;
    };

    // Fingerprint guard: the same bank was already applied into this home, so
    // re-ingesting it would merge every row again and ratchet importance and
    // polarity_net. The guard never blocks prompt seeding.
    const bool digest_matches =
        src_sha256.has_value() && stored.is_object() &&
        stored_digest(stored) == json(*src_sha256);
    if (options.apply && !options.force_migrate && digest_matches &&
        platform::file_exists(home / kDbFileName)) {
        return build_report(true);
    }

    // Parse the bank. The oracle re-opens the file here when the first read
    // failed, which raises the same OSError out of migrate().
    json bank;
    if (raw_bytes.has_value()) {
        if (!text::is_valid_utf8(*raw_bytes)) {
            raise_value_error("source bank is not valid UTF-8");
        }
        if (has_utf8_bom(*raw_bytes)) {
            raise_value_error("source bank is not valid JSON: Unexpected "
                              "UTF-8 BOM (decode using utf-8-sig)");
        }
        // The shared depth scanner runs before the DOM is built: the
        // recursive DOM consumers downstream (dump/walkers), not the
        // iterative parser, are the stack risk, and an install auto-migrated
        // bank is untrusted repo content (R3-S4). The check sits outside the parse
        // try-block so its message is not re-wrapped as a parse failure.
        if (!platform::json_nesting_within(*raw_bytes, kJsonNestingCap)) {
            raise_value_error(
                "source bank is not valid JSON: nesting too deep");
        }
        try {
            bank = json::parse(*raw_bytes);
        } catch (const std::exception& exc) {
            raise_value_error(std::string("source bank is not valid JSON: ") +
                              exc.what());
        }
    } else {
        throw DbError("OperationalError",
                      "cannot read source bank " + path_utf8(options.src_json) +
                          ": " + read_error);
    }

    // `{"entries": [...]}` / `{"items": [...]}` / a bare array: the first
    // truthy container wins, an object with neither is an empty bank.
    json entries = bank;
    if (bank.is_object()) {
        const json* chosen = nullptr;
        const auto entries_it = bank.find("entries");
        const auto items_it = bank.find("items");
        if (entries_it != bank.end() && truthy(*entries_it)) {
            chosen = &*entries_it;
        } else if (items_it != bank.end() && truthy(*items_it)) {
            chosen = &*items_it;
        }
        entries = chosen != nullptr ? *chosen : json::array();
    }

    // The database is opened only for an apply: a dry run writes nothing and
    // must not even create the home directory.
    std::optional<Database> db;
    if (options.apply) {
        db.emplace(home, kBusyTimeoutAdminMs);
    }

    auto handle_entry = [&](const json& entry) {
        try {
            if (!entry.is_object()) {
                // entry.get(...) in the oracle raises AttributeError here.
                throw std::runtime_error("'" + python_type_name(entry) +
                                         "' object has no attribute 'get'");
            }
            if (options.scrub_junk && is_junk_entry(entry)) {
                ++count.skipped_junk;
                return;
            }
            const auto register_it = entry.find("register");
            const std::string reg = register_it != entry.end()
                                        ? python_str(*register_it)
                                        : std::string();
            const auto key_it = entry.find("key");
            const std::string key =
                key_it != entry.end() ? text::scrub_text(python_str(*key_it))
                                      : std::string();
            const auto value_it = entry.find("value");
            const std::string value =
                value_it != entry.end() ? text::scrub_text(python_str(*value_it))
                                        : std::string();
            if (!is_known_register(reg) || key.empty() || value.empty()) {
                ++count.skipped_invalid;
                return;
            }
            per_register[reg] = per_register.contains(reg)
                                    ? per_register[reg].get<std::int64_t>() + 1
                                    : std::int64_t{1};
            ++count.processed;
            if (!options.apply) {
                return;
            }

            IngestOptions ingest;
            ingest.key = key;
            ingest.value = value;
            ingest.reg = reg;
            ingest.polarity = entry_polarity(entry);
            const auto project_it = entry.find("project");
            if (project_it != entry.end() && !project_it->is_null()) {
                if (!project_it->is_string()) {
                    // os.fspath() inside project_slug() refuses anything else.
                    throw std::runtime_error(
                        "expected str, bytes or os.PathLike object, not " +
                        python_type_name(*project_it));
                }
                ingest.project = project_it->get<std::string>();
            }

            const json result = db->ingest(ingest);
            const std::string status = result.value("status", std::string());
            if (status == "rejected") {
                ++count.rejected;
                return;
            }
            // Count the row exactly once, right after ingest succeeds; a
            // later timestamp-restore fault only bumps errors.
            if (status == "merged") {
                ++count.merged;
            } else {
                ++count.inserted;
            }
            restore_stored_fields(*db, entry, result);
        } catch (const std::exception& exc) {
            ++count.errors;
            error_detail.push_back(
                truncate_code_points(exc.what(), kErrorDetailMaxChars));
        }
    };

    if (entries.is_array()) {
        for (const auto& entry : entries) {
            handle_entry(entry);
        }
    } else if (entries.is_object()) {
        // Iterating a dict yields its keys, which are then non-dict entries.
        for (const auto& item : entries.items()) {
            handle_entry(json(item.key()));
        }
    } else if (entries.is_string()) {
        // Iterating a string yields its one-character entries.
        const std::string text = entries.get<std::string>();
        for (const char character : text) {
            handle_entry(json(std::string(1, character)));
        }
    } else {
        throw DbError("TypeError", "'" + python_type_name(entries) +
                                       "' object is not iterable");
    }

    json report = build_report(false);

    // A fingerprint only records a clean apply: with errors > 0 the next run
    // must stay unguarded so the failed rows can be retried.
    if (options.apply && src_sha256.has_value() && count.errors == 0) {
        std::string write_error;
        const std::optional<json> payload = write_fingerprint(
            home, *src_sha256, report, src_mtime, &write_error);
        if (payload.has_value()) {
            report["fingerprint"] = *payload;
        } else {
            // A guard write must not fail the migration; the failure is
            // reported like any other per-entry detail.
            if (!report.contains("error_detail")) {
                report["error_detail"] = json::array();
            }
            report["error_detail"].push_back(
                truncate_code_points("fingerprint: " + write_error,
                                     kErrorDetailMaxChars));
        }
    }
    return report;
}

}  // namespace crow::db

// ---------------------------------------------------------------------------
// T6: independent token and vector migrations (multilingual recall)
// ---------------------------------------------------------------------------
//
// See crow_migrate.hpp for the contract. Implementation notes:
//
//   * Generation validation uses COUNT(*) + SUM(id) + SUM(updated_at): an
//     insert changes the count and the id sum, a merge changes updated_at,
//     so any concurrent writer is detected before a single row is written.
//   * The migrated token blob is the canonical joint form
//     text::tokens_blob(key, value) - the exact bytes every fresh ingest,
//     merge and sleep write - so a converted row is byte-identical to a
//     freshly written row for the same texts (cross-boundary spaceless
//     bigrams included) and decodes to the legacy joint frequency vector.
//     The migration's progress record is the persisted tokenizer_version,
//     not per-row bytes: a row whose legacy blob already equals the
//     canonical form legitimately keeps its bytes.
//   * Everything here is fail-open and never throws out of the maintenance
//     hook: exhausted retries record migration_pending and the next open
//     retries.

#include "brain/crow_brain.hpp"

namespace crow::db {
namespace {

constexpr int kMigrationMaxAttempts = 3;

// Pre-T6 native homes were embedded exclusively with the vendored English
// model; v1.5.0 shipped no other artifact. That makes the identity provable
// without re-embedding when exactly that encoder is present.
constexpr std::string_view kLegacyNativeIdentity = "potion-base-8M";

[[nodiscard]] std::optional<std::string> meta_get(const Database& db,
                                                  std::string_view key) {
    try {
        const std::optional<SqlRow> row = db.query_one(
            "SELECT value FROM brain_meta WHERE key = ?",
            {SqlValue(std::string(key))});
        if (!row.has_value() || row->is_null("value")) {
            return std::nullopt;
        }
        return row->get_text("value");
    } catch (...) {
        return std::nullopt;
    }
}

// Single autocommit statement: atomic on its own and joined to a caller's
// transaction when one is active (same pattern as observe_ingest).
[[nodiscard]] bool meta_upsert(Database& db, std::string_view key,
                               std::string_view value) {
    try {
        (void)db.execute(
            "INSERT INTO brain_meta(key, value) VALUES(?, ?)"
            " ON CONFLICT(key) DO UPDATE SET value = excluded.value",
            {SqlValue(std::string(key)), SqlValue(std::string(value))});
        return true;
    } catch (...) {
        return false;
    }
}

// Database-wide write-generation snapshot. NULL SUM results (empty bank)
// read back as 0 through COALESCE.
struct GenerationSnapshot {
    std::int64_t count = 0;
    std::int64_t sum_id = 0;
    double sum_updated = 0.0;
};

[[nodiscard]] std::optional<GenerationSnapshot> read_generation(
    const Database& db) {
    try {
        const std::optional<SqlRow> row = db.query_one(
            "SELECT COUNT(*) AS n, COALESCE(SUM(id), 0) AS sid,"
            " COALESCE(SUM(updated_at), 0.0) AS sup FROM memories");
        if (!row.has_value()) {
            return std::nullopt;
        }
        GenerationSnapshot out;
        out.count = row->get_int("n");
        out.sum_id = row->get_int("sid");
        out.sum_updated = row->get_real("sup");
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

[[nodiscard]] bool same_generation(const GenerationSnapshot& a,
                                   const GenerationSnapshot& b) {
    return a.count == b.count && a.sum_id == b.sum_id &&
           std::fabs(a.sum_updated - b.sum_updated) <= 1e-6;
}

// The lexical token blob the migration writes. The format has exactly one
// owner - text::tokens_blob, the joint key + space + value tokenization every
// fresh writer stores - so a migrated row's blob is byte-identical to a fresh
// row's blob for the same texts. This alias owns no format of its own and
// exists only as the migration unit's named call site (the crow_migrate.hpp
// tokenizer-generation note points here): the U4a grapheme-cluster tokenizer
// makes it the v3 blob, and because every fresh ingest, merge and sleep write
// goes through the same function, the migration can never drift from the
// writers.
[[nodiscard]] std::string token_blob_v3(std::string_view key_text,
                                        std::string_view value_text) {
    return text::tokens_blob(key_text, value_text);
}

// Records the exhausted-retry diagnostic. Best-effort: the bank stays
// servable either way and the next open retries the migration.
void mark_pending(Database& db, std::string_view kind) {
    (void)meta_upsert(db, kBrainMetaMigrationPending,
                      std::string(kind) + "@" +
                          platform::now_iso8601_seconds());
}

void clear_pending(Database& db) {
    try {
        (void)db.execute("DELETE FROM brain_meta WHERE key = ?",
                         {SqlValue(std::string(kBrainMetaMigrationPending))});
    } catch (...) {
        // Diagnostic only.
    }
}

// True for the bounded (hook-style) opens: they run the cheap, model-free
// token migration but must never run a vector re-embedding.
[[nodiscard]] bool bounded_open(const Database& db) noexcept {
    return db.busy_timeout() < kBusyTimeoutAdminMs;
}

// ---------------------------------------------------------------------------
// Open-maintenance reconciliation (registered into Database::apply_open)
// ---------------------------------------------------------------------------

void run_open_maintenance(Database& db) {
    // 1. Token migration: model-independent, permitted on every open
    //    (bounded hook/install/upgrade paths included) and under
    //    CROW_BRAIN=0 / missing models. Bounded retries, fail-open.
    const json token_report = migrate_token_blobs(db);
    const std::string token_status =
        token_report.value("status", std::string());
    if (token_status == "ok") {
        clear_pending(db);
    }
    // R7-05: a Foreign token verdict means the home belongs to a build this
    // binary does not own (or to a future generation of its own line), so the
    // ledger says NOTHING about the state stored in it. Neither reconciliation
    // below is then permitted: re-embedding would rewrite every vector and
    // wipe the derived neural state (register_state, synapses,
    // entry_evolve_hits) while stamping this process's encoder identity into
    // a foreign home, and even the meta-only identity stamps (legacy,
    // unknown-model) would write an account of a space this build never
    // verified. Return before any of it, so the bank keeps serving exactly the
    // bytes its own ledger describes. This is fail-open, not a failure: the
    // open still answers, the hook still exits 0, and nothing is rewritten.
    if (token_status == "foreign") {
        return;
    }

    // 2. Vector-space identity reconciliation.
    if (!brain::brain_enabled()) {
        return;  // brain off: no neural writes happen, nothing to reconcile
    }
    std::int64_t vector_rows = 0;
    try {
        vector_rows = db.query_int(
            "SELECT COUNT(*) FROM memories WHERE key_vec IS NOT NULL");
    } catch (...) {
        return;
    }
    const std::optional<std::string> identity =
        meta_get(db, kBrainMetaEncoderIdentity);
    if (!identity.has_value()) {
        if (vector_rows == 0) {
            return;  // fresh home: the first vector write stamps the identity
        }
        const std::string encoder_id = brain::shared_encoder().identity();
        const bool model_encoder =
            brain::shared_encoder().backend() != brain::EncoderBackend::Hash;
        if (encoder_id == kLegacyNativeIdentity) {
            // A pre-multilingual native bank provably lives in the vendored
            // English model's space: record the identity without a costly
            // and pointless re-embed. Meta-only write, safe on any open.
            (void)meta_upsert(db, kBrainMetaEncoderIdentity, encoder_id);
            return;
        }
        if (!model_encoder) {
            // No usable model for a bank that holds real vectors: mark the
            // space unverifiable. Hash projection must never write here and
            // neural reads stay dark until a real model returns.
            (void)meta_upsert(db, kBrainMetaEncoderIdentity,
                              kVectorIdentityUnknownModel);
            return;
        }
        // A different model than the provable legacy one (e.g. the
        // multilingual artifact appeared): the stored space cannot be
        // trusted, so rewrite it - but never from a bounded hook open. A
        // bounded open stamps the unverifiable marker instead (meta-only,
        // the same cost class as the hash branch above): the identity-less
        // bank then reads neural-dark until a non-bounded open migrates it,
        // so a hook never scores one encoder's query against another
        // encoder's vectors and never writes vectors itself.
        if (bounded_open(db)) {
            (void)meta_upsert(db, kBrainMetaEncoderIdentity,
                              kVectorIdentityUnknownModel);
            return;
        }
        (void)migrate_vector_space(db);
        return;
    }
    if (*identity == brain::shared_encoder().identity()) {
        return;  // same space: steady state, nothing to do
    }
    if (*identity == kVectorIdentityUnknownModel) {
        // A model is back: rewrite the whole space into it (non-hook only).
        if (brain::shared_encoder().backend() != brain::EncoderBackend::Hash &&
            !bounded_open(db)) {
            (void)migrate_vector_space(db);
        }
        return;
    }
    if (*identity == "hash") {
        return;  // explicit hash-only home: it keeps its identity until the
                 // user promotes it through an explicit migration call
    }
    // Recorded model space that differs from the process encoder. A hash
    // encoder (missing/corrupt model) never re-embeds and never
    // contaminates; a different model rewrites the space (non-hook only).
    if (brain::shared_encoder().backend() != brain::EncoderBackend::Hash &&
        !bounded_open(db)) {
        (void)migrate_vector_space(db);
    }
}

// Registers the maintenance hook exactly once, from the full binary only
// (this translation unit is part of the crow executable's source list and of
// no white-box test target, so schema-only linkers never see it).
struct OpenMaintenanceRegistration {
    OpenMaintenanceRegistration() {
        set_open_maintenance_hook(&run_open_maintenance);
    }
};

const OpenMaintenanceRegistration g_open_maintenance_registration{};

}  // namespace

// ---------------------------------------------------------------------------
// migrate_token_blobs
// ---------------------------------------------------------------------------

json migrate_token_blobs(Database& db) {
    json report;
    report["kind"] = "token";

    // The matrix (plan v3 U4b) is decided by the single shared authority in
    // crow_migrate.hpp: Absent and Migratable ("2") migrate, Canonical ("3")
    // is a byte-identical no-op, and every other present value is Foreign.
    // Nothing here parses or tolerates a version, so neither a silent
    // downgrade to "2" nor a heuristic acceptance of "2.0"/" 2"/"02" exists.
    const TokenLedger ledger = read_token_ledger(db);
    if (ledger == TokenLedger::Canonical) {
        report["status"] = "noop";
        return report;  // second-open no-op: not even a write lock
    }
    if (ledger == TokenLedger::Foreign) {
        // A foreign version is never guessed over: it belongs to a newer or a
        // different build. Leave the bank exactly as it is, bytes and marker.
        report["status"] = "foreign";
        if (const std::optional<std::string> version =
                meta_get(db, kBrainMetaTokenizerVersion)) {
            report["version"] = *version;
        }
        return report;
    }

    struct RowUpdate {
        std::int64_t id = 0;
        std::string tokens;
    };

    bool done = false;
    // Started attempts: one per entered try, including one that breaks out
    // below. The report must state this count truthfully in every outcome.
    int attempts = 0;
    std::size_t row_count = 0;
    while (attempts < kMigrationMaxAttempts && !done) {
        ++attempts;
        const std::optional<GenerationSnapshot> before = read_generation(db);
        if (!before.has_value()) {
            break;
        }
        // Precompute outside the write lock (plan L19).
        std::vector<RowUpdate> computed;
        try {
            const std::vector<SqlRow> rows = db.query(
                "SELECT id, key_text, value_text FROM memories ORDER BY id");
            computed.reserve(rows.size());
            for (const SqlRow& row : rows) {
                computed.push_back(
                    {row.get_int("id"),
                     token_blob_v3(row.get_text("key_text"),
                                   row.get_text("value_text"))});
            }
        } catch (...) {
            break;
        }

        try {
            Transaction txn(db);
            const std::optional<GenerationSnapshot> inside =
                read_generation(db);
            if (!inside.has_value() || !same_generation(*before, *inside)) {
                txn.rollback();  // a writer slipped in: full retry
                continue;
            }
            Statement stmt = db.prepare("UPDATE memories SET tokens = ?"
                                        " WHERE id = ?");
            for (const RowUpdate& update : computed) {
                stmt.bind(1, std::string_view(update.tokens));
                stmt.bind(2, update.id);
                (void)stmt.step();
                stmt.reset();
            }
            if (!meta_upsert(db, kBrainMetaTokenizerVersion,
                             kTokenizerVersionCurrent)) {
                txn.rollback();
                continue;
            }
            txn.commit();
            row_count = computed.size();
            done = true;
        } catch (const DbError&) {
            continue;  // BUSY/locked: retry within the bounded budget
        } catch (...) {
            break;
        }
    }

    if (!done) {
        report["status"] = "pending";
        report["attempts"] = attempts;
        mark_pending(db, "token");
        return report;  // fail-open: lexical service continues on old tokens
    }
    report["status"] = "ok";
    report["rows"] = static_cast<std::int64_t>(row_count);
    report["attempts"] = attempts;
    db.note_rows_written();  // every row's stored tokens were re-derived
    return report;
}

// ---------------------------------------------------------------------------
// migrate_vector_space
// ---------------------------------------------------------------------------

json migrate_vector_space(Database& db) {
    json report;
    report["kind"] = "vector";

    // R7-05 (defence in depth): open maintenance is gated above, but this
    // function is also reachable from the explicit promotion surfaces (the CLI
    // and the stdio server's prepare_neural_space), so the refusal is enforced
    // here as well. A Foreign token ledger means the home's own account of its
    // generation is one this build cannot read, and a vector rewrite is the
    // most destructive operation in the unit: it re-embeds every row and
    // deletes register_state, synapses and entry_evolve_hits in the same
    // transaction. Refuse before touching the encoder or a write lock, on the
    // same single classifier the migration, recall and ingest consult.
    if (read_token_ledger(db) == TokenLedger::Foreign) {
        report["status"] = "foreign";
        report["reason"] = "foreign-token-ledger";
        return report;
    }

    const brain::Encoder& encoder = brain::shared_encoder();
    if (encoder.backend() == brain::EncoderBackend::Hash) {
        // The hash projection never re-embeds and never writes into an
        // existing model space (plan L22). This is also the missing-model
        // upgrade path: pending lexical service, vectors untouched.
        report["status"] = "skipped";
        report["reason"] = "hash-encoder";
        return report;
    }
    if (!brain::brain_enabled()) {
        report["status"] = "skipped";
        report["reason"] = "brain-disabled";
        return report;
    }
    const std::string target_identity = encoder.identity();

    struct RowUpdate {
        std::int64_t id = 0;
        SqlValue key_vec;
        SqlValue val_vec;
    };
    auto encode_blob = [&encoder](std::string_view text) -> SqlValue {
        const std::vector<float> vector = encoder.encode_vector(text);
        const Blob blob = brain::serialize_vector(vector);
        return blob.empty() ? SqlValue(nullptr) : SqlValue(blob);
    };

    bool done = false;
    // Started attempts: one per entered try, including one that breaks out
    // below. The report must state this count truthfully in every outcome.
    int attempts = 0;
    std::size_t row_count = 0;
    while (attempts < kMigrationMaxAttempts && !done) {
        ++attempts;
        const std::optional<GenerationSnapshot> before = read_generation(db);
        const std::optional<std::string> identity_before =
            meta_get(db, kBrainMetaEncoderIdentity);
        if (!before.has_value()) {
            break;
        }
        // Precompute every current key/value vector outside the write lock.
        std::vector<RowUpdate> computed;
        try {
            const std::vector<SqlRow> rows = db.query(
                "SELECT id, key_text, value_text FROM memories ORDER BY id");
            computed.reserve(rows.size());
            for (const SqlRow& row : rows) {
                computed.push_back({row.get_int("id"),
                                    encode_blob(row.get_text("key_text")),
                                    encode_blob(row.get_text("value_text"))});
            }
        } catch (...) {
            break;
        }

        try {
            Transaction txn(db);
            const std::optional<GenerationSnapshot> inside =
                read_generation(db);
            const std::optional<std::string> identity_inside =
                meta_get(db, kBrainMetaEncoderIdentity);
            if (!inside.has_value() || !same_generation(*before, *inside) ||
                identity_before != identity_inside) {
                txn.rollback();  // concurrent writer or identity flip: retry
                continue;
            }
            Statement stmt = db.prepare(
                "UPDATE memories SET key_vec = ?, val_vec = ?"
                " WHERE id = ?");
            for (const RowUpdate& update : computed) {
                stmt.bind(1, update.key_vec);
                stmt.bind(2, update.val_vec);
                stmt.bind(3, update.id);
                (void)stmt.step();
                stmt.reset();
            }
            // State derived from the old space is meaningless in the new one:
            // centroids/MLP (register_state), the synapse graph, the evolve
            // similarity ledger and every in-process read cache keyed on the
            // pre-commit read state. Texts, polarity and importance stay.
            (void)db.execute("DELETE FROM register_state");
            (void)db.execute("DELETE FROM synapses");
            (void)db.execute("DELETE FROM entry_evolve_hits");
            if (!meta_upsert(db, kBrainMetaEncoderIdentity, target_identity)) {
                txn.rollback();
                continue;
            }
            txn.commit();
            row_count = computed.size();
            done = true;
        } catch (const DbError&) {
            continue;
        } catch (...) {
            break;
        }
    }

    if (!done) {
        report["status"] = "pending";
        report["attempts"] = attempts;
        mark_pending(db, "vector");
        return report;
    }
    report["status"] = "ok";
    report["rows"] = static_cast<std::int64_t>(row_count);
    report["identity"] = target_identity;
    report["attempts"] = attempts;
    db.note_rows_written();
    db.note_synapses_written();
    return report;
}

}  // namespace crow::db
