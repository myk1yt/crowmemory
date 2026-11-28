// cli/hooks.cpp - lifecycle hook adapter of Crow Brain v2 (contract S6).
//
// Native twin of the hook half of core/crow_cli.py. The Python module is the
// oracle: every decision below (which field is read, in what order, with what
// precedence) reproduces it, and the only intentional deviation is the Claude
// `prompt` alias documented in cli/hooks.hpp and in the plan addendum.
//
// Structure, mirroring the oracle:
//   1. text helpers the oracle borrows from crow_text (strip, flatten, clip)
//   2. JSON helpers (depth-guarded parse, Python-compatible state-file dump)
//   3. stdin payload loading
//   4. post-tool signal extraction (_collect_signals and friends)
//   5. dedup / ledger state
//   6. the three hook events
//   7. run_hook / parse_hook_args / run_hook_command
//
// Failure policy: nothing in this file writes to stdout except the hook
// envelope, nothing throws out of run_hook(), and every failure path returns
// exit code 0.

#include "cli/hooks.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "brain/crow_brain.hpp"
#include "brain/crow_titans.hpp"
#include "db/crow_db.hpp"
#include "platform/crow_platform.hpp"
#include "text/crow_sanitize.hpp"
#include "text/crow_text.hpp"

namespace crow::cli {
namespace {

using crow::db::Database;
using crow::db::json;

// ---------------------------------------------------------------------------
// Oracle constants
// ---------------------------------------------------------------------------

// _collect_signals recursion cap and list-item cap of the oracle.
constexpr int kSignalDepthCap = 4;
constexpr std::size_t kSignalItemCap = 20;

// Nesting cap for every JSON text this file parses. nlohmann 3.12.0 parses
// and destroys iteratively, so a 200k-deep payload cannot exhaust the stack
// inside json::parse itself; the cap exists because recursive DOM consumers
// (python_dump and friends) descend per level, and because the oracle
// survives the same input through CPython's recursion limit and then fails
// open. Refusing to parse is the same observable outcome.
constexpr std::size_t kJsonNestingCap = 200;

// Priorities of _DETAIL_PRIORITY / _ERROR_PRIORITY.
constexpr int kErrorPriority = 6;

constexpr std::string_view kCommandKeys[] = {"command",     "cmd",      "commandline",
                                             "command_line", "shellcommand",
                                             "shell_command", "script"};
constexpr std::string_view kExitKeys[] = {"exitcode",   "exit_code",  "returncode",
                                          "return_code", "exitstatus", "exit_status",
                                          "statuscode", "status_code"};
constexpr std::string_view kErrorKeys[] = {"error",    "errors",    "toolerror",
                                           "tool_error", "iserror",  "is_error",
                                           "exception", "failed"};
constexpr std::string_view kDetailKeys[] = {"stderr", "stdout", "output", "message",
                                            "result", "text",   "detail", "details"};
constexpr std::string_view kSuccessKeys[] = {"success", "ok", "succeeded"};
// The keys _text_of() looks for inside a nested object, in oracle order.
constexpr std::string_view kNestedTextKeys[] = {"stderr", "stdout", "message", "text",
                                                "output", "detail"};

template <std::size_t N>
bool contains_key(std::string_view key, const std::string_view (&set)[N]) {
    for (std::size_t i = 0; i < N; ++i) {
        if (set[i] == key) {
            return true;
        }
    }
    return false;
}

// _DETAIL_PRIORITY of the oracle. A missing key defaults to 5.
int detail_priority(std::string_view key) {
    if (key == "stderr") return 0;
    if (key == "output") return 1;
    if (key == "stdout") return 2;
    if (key == "message" || key == "text" || key == "detail" || key == "details") return 3;
    if (key == "result") return 4;
    return 5;
}

const std::set<std::string>& ok_status_words() {
    static const std::set<std::string> words = {
        "0",   "ok",       "okay",   "success",  "succeeded", "successful",
        "pass", "passed",   "completed", "done",  "finished"};
    return words;
}

const std::set<std::string>& fail_status_words() {
    static const std::set<std::string> words = {
        "1",     "2",        "fail",   "failed",  "failure",  "error",
        "errored", "nonzero", "non-zero", "timeout", "timedout", "killed",
        "crashed", "aborted"};
    return words;
}

const std::set<std::string>& build_test_words() {
    static const std::set<std::string> words = {
        "pytest",  "py.test",  "unittest", "nosetests", "tox",     "nox",
        "jest",    "vitest",   "mocha",    "ava",       "karma",   "playwright",
        "cypress", "make",     "gmake",    "cmake",     "ninja",   "msbuild",
        "gradle",  "gradlew",  "mvn",      "maven",     "ant",     "bazel",
        "buck",    "cargo",    "rustc",    "dotnet",    "swift",   "xcodebuild",
        "npm",     "pnpm",     "yarn",     "npx",       "bun",     "corepack",
        "tsc",     "pyright",  "mypy",     "ruff",      "eslint",  "flake8",
        "pylint",  "black",    "isort",    "prettier",  "stylelint", "test",
        "tests",   "build",    "compile",  "lint",      "typecheck"};
    return words;
}

// ---------------------------------------------------------------------------
// Diagnostics
// ---------------------------------------------------------------------------

// CROW_DEBUG prints the swallowed failure to stderr and nowhere else. Called
// from inside a catch block so the live exception can be reported.
void debug_traceback() {
    if (platform::getenv_trimmed("CROW_DEBUG").empty()) {
        return;
    }
    const std::exception_ptr current = std::current_exception();
    if (current != nullptr) {
        try {
            std::rethrow_exception(current);
        } catch (const std::exception& error) {
            std::fprintf(stderr, "crow: hook failed open: %s\n", error.what());
            return;
        } catch (...) {
        }
    }
    std::fputs("crow: hook failed open\n", stderr);
}

// ---------------------------------------------------------------------------
// Text helpers
// ---------------------------------------------------------------------------

// The oracle borrows these from crow_text / crow_sanitize. `std::string` is
// UTF-8 everywhere, so every helper below works on code points.

std::size_t utf8_sequence_length(unsigned char lead) {
    if (lead < 0x80) return 1;
    if ((lead >> 5) == 0x6) return 2;
    if ((lead >> 4) == 0xE) return 3;
    if ((lead >> 3) == 0x1E) return 4;
    return 1;  // invalid lead byte: one code point's worth of replacement
}

std::uint32_t decode_code_point(std::string_view text, std::size_t offset,
                                std::size_t length) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
    std::uint32_t code_point = 0;
    switch (length) {
        case 1:
            code_point = bytes[offset];
            break;
        case 2:
            code_point = bytes[offset] & 0x1Fu;
            break;
        case 3:
            code_point = bytes[offset] & 0x0Fu;
            break;
        default:
            code_point = bytes[offset] & 0x07u;
            break;
    }
    for (std::size_t k = 1; k < length; ++k) {
        code_point =
            (code_point << 6) | static_cast<std::uint32_t>(bytes[offset + k] & 0x3Fu);
    }
    return code_point;
}

void append_code_point(std::string& out, std::uint32_t code_point) {
    if (code_point < 0x80) {
        out.push_back(static_cast<char>(code_point));
    } else if (code_point < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (code_point >> 6)));
        out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    } else if (code_point < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (code_point >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (code_point >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
    }
}

void append_replacement(std::string& out) { append_code_point(out, 0xFFFD); }

// bytes.decode("utf-8", "replace") of the oracle: an invalid lead byte and an
// invalid continuation byte each cost one replacement, and a sequence truncated
// by the end of the buffer costs one replacement for the whole partial
// sequence. Well-formed input is returned unchanged.
std::string utf8_repair(std::string_view text) {
    if (crow::text::is_valid_utf8(text)) {
        return std::string(text);
    }
    std::string out;
    out.reserve(text.size());
    const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
    const std::size_t size = text.size();
    std::size_t i = 0;
    while (i < size) {
        const unsigned char lead = bytes[i];
        if (lead < 0x80) {
            out.push_back(static_cast<char>(lead));
            ++i;
            continue;
        }
        std::size_t length = 0;
        unsigned char lowest = 0x80;
        unsigned char highest = 0xBF;
        if (lead >= 0xC2 && lead <= 0xDF) {
            length = 2;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            length = 3;
            if (lead == 0xE0) {
                lowest = 0xA0;
            } else if (lead == 0xED) {
                highest = 0x9F;
            }
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            length = 4;
            if (lead == 0xF0) {
                lowest = 0x90;
            } else if (lead == 0xF4) {
                highest = 0x8F;
            }
        } else {
            append_replacement(out);
            ++i;
            continue;
        }
        if (i + 1 >= size) {
            append_replacement(out);
            break;
        }
        if (bytes[i + 1] < lowest || bytes[i + 1] > highest) {
            append_replacement(out);
            ++i;
            continue;
        }
        if (i + length > size) {
            append_replacement(out);
            break;
        }
        bool continuations_ok = true;
        for (std::size_t k = 2; k < length; ++k) {
            if (bytes[i + k] < 0x80 || bytes[i + k] > 0xBF) {
                continuations_ok = false;
                break;
            }
        }
        if (!continuations_ok) {
            append_replacement(out);
            ++i;
            continue;
        }
        out.append(text, i, length);
        i += length;
    }
    return out;
}

// str.strip(): drop leading and trailing Unicode whitespace.
std::string python_strip(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end) {
        const std::size_t length =
            utf8_sequence_length(static_cast<unsigned char>(text[begin]));
        if (begin + length > end) {
            break;
        }
        if (!crow::text::is_unicode_space(decode_code_point(text, begin, length))) {
            break;
        }
        begin += length;
    }
    while (end > begin) {
        std::size_t start = end - 1;
        while (start > begin && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80) {
            --start;
        }
        const std::size_t length = end - start;
        if (!crow::text::is_unicode_space(decode_code_point(text, start, length))) {
            break;
        }
        end = start;
    }
    return std::string(text.substr(begin, end - begin));
}

// _clip(): flatten whitespace, then smart-truncate at an explicit limit.
std::string clip(std::string_view text, std::size_t limit) {
    const std::string flat = crow::text::flatten_whitespace(text);
    if (flat.empty()) {
        return std::string();
    }
    return crow::text::smart_truncate(flat, limit);
}

std::string to_lower_ascii(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// JSON helpers
// ---------------------------------------------------------------------------

// Parses JSON text, returning nullopt for anything the oracle's json.loads
// would reject (invalid syntax, invalid UTF-8, over-deep nesting). The depth
// pre-check is the shared platform scanner (R4-S5); refusal must happen
// before the DOM is built.
std::optional<json> parse_json_lenient(std::string_view text) {
    if (!platform::json_nesting_within(text, kJsonNestingCap)) {
        return std::nullopt;
    }
    try {
        return json::parse(text);
    } catch (...) {
        return std::nullopt;
    }
}

// _read_json_file(): {} on any read or parse failure, and {} for a
// non-object document.
json read_json_object(const std::filesystem::path& path) {
    std::string text;
    std::string error;
    if (!platform::read_file(path, text, &error)) {
        return json::object();
    }
    const std::optional<json> parsed = parse_json_lenient(text);
    if (!parsed.has_value() || !parsed->is_object()) {
        return json::object();
    }
    return *parsed;
}

std::string python_dump(const json& value);

std::string python_dump_string(const std::string& text) {
    const json copy = text;
    return copy.dump();
}

// Python-compatible rendering of a JSON value: `json.dump(value, handle,
// ensure_ascii=False)`, i.e. the default `", "` / `": "` separators, insertion
// order, no trailing newline and no ASCII escaping. Byte-identical state files
// keep a Python-written and a native-written .last_inject.json interchangeable.
std::string python_dump(const json& value) {
    if (value.is_string()) {
        return python_dump_string(value.get<std::string>());
    }
    if (value.is_boolean() || value.is_number() || value.is_null()) {
        return value.dump();
    }
    if (value.is_array()) {
        std::string out = "[";
        bool first = true;
        for (const auto& item : value) {
            if (!first) {
                out += ", ";
            }
            out += python_dump(item);
            first = false;
        }
        out += "]";
        return out;
    }
    if (value.is_object()) {
        std::string out = "{";
        bool first = true;
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!first) {
                out += ", ";
            }
            out += python_dump_string(it.key());
            out += ": ";
            out += python_dump(it.value());
            first = false;
        }
        out += "}";
        return out;
    }
    return std::string("null");
}

// _write_json_file(): best effort, never throwing. Returns false when the
// parent directory cannot be created or the atomic replace loses the OneDrive
// lock race; the caller then simply keeps its in-memory decision.
bool write_json_object(const std::filesystem::path& path, const json& payload) {
    std::string error;
    if (!platform::create_directories(path.parent_path())) {
        return false;
    }
    return platform::atomic_write_text(path, python_dump(payload), &error);
}

const json* member(const json& object, std::string_view key) {
    if (!object.is_object()) {
        return nullptr;
    }
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &*it;
}

std::optional<std::string> member_string(const json& object, std::string_view key) {
    const json* value = member(object, key);
    if (value == nullptr || !value->is_string()) {
        return std::nullopt;
    }
    return value->get<std::string>();
}

// _as_int(): bool is never an int, an integral float is, and a string must be a
// plain optional-sign decimal run.
std::optional<std::int64_t> as_int(const json& value) {
    if (value.is_boolean()) {
        return std::nullopt;
    }
    if (value.is_number_integer() || value.is_number_unsigned()) {
        return value.get<std::int64_t>();
    }
    if (value.is_number_float()) {
        const double number = value.get<double>();
        if (!std::isfinite(number) || number != std::floor(number)) {
            return std::nullopt;
        }
        return static_cast<std::int64_t>(number);
    }
    if (value.is_string()) {
        const std::string text = python_strip(value.get<std::string>());
        if (text.empty()) {
            return std::nullopt;
        }
        std::size_t index = 0;
        if (text[0] == '+' || text[0] == '-') {
            index = 1;
        }
        if (index >= text.size()) {
            return std::nullopt;
        }
        for (std::size_t i = index; i < text.size(); ++i) {
            if (text[i] < '0' || text[i] > '9') {
                return std::nullopt;
            }
        }
        try {
            return static_cast<std::int64_t>(std::stoll(text));
        } catch (...) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// stdin payload
// ---------------------------------------------------------------------------

// _load_payload(): a tty yields "", unreadable stdin yields "", invalid JSON
// yields {}, and a non-object document yields {}.
json load_payload() {
    if (platform::stdin_is_tty()) {
        return json::object();
    }
    const std::string raw = platform::read_all_stdin();
    const std::string text = python_strip(utf8_repair(raw));
    if (text.empty()) {
        return json::object();
    }
    const std::optional<json> parsed = parse_json_lenient(text);
    if (!parsed.has_value() || !parsed->is_object()) {
        return json::object();
    }
    return *parsed;
}

// _project_for(): cwd first, then the first workspace path.
std::optional<std::string> project_for(const json& payload) {
    std::vector<std::optional<std::string>> candidates;
    candidates.push_back(member_string(payload, "cwd"));
    const json* paths = member(payload, "workspacePaths");
    if (paths != nullptr && paths->is_array() && !paths->empty()) {
        const json& first = paths->front();
        if (first.is_string()) {
            candidates.push_back(first.get<std::string>());
        }
    }
    for (const std::optional<std::string>& candidate : candidates) {
        if (!candidate.has_value() || python_strip(*candidate).empty()) {
            continue;
        }
        const std::optional<std::string> slug = crow::text::project_slug(*candidate);
        if (slug.has_value() && !slug->empty()) {
            return slug;
        }
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// post-tool signal extraction (oracle _collect_signals and friends)
// ---------------------------------------------------------------------------

struct Signals {
    std::optional<std::string> command;
    std::optional<std::int64_t> exit;
    std::optional<std::string> status;
    std::optional<bool> success;
    bool error = false;
    // (priority, text) in traversal order; the sort below is stable.
    std::vector<std::pair<int, std::string>> detail;
};

bool looks_like_error(const json& value) {
    if (value.is_null()) {
        return false;
    }
    if (value.is_boolean()) {
        return value.get<bool>();
    }
    if (value.is_string()) {
        return !python_strip(value.get<std::string>()).empty();
    }
    if (value.is_number()) {
        return value.get<double>() != 0.0;
    }
    return !value.empty();
}

std::string text_of(const json& value) {
    if (value.is_string()) {
        return value.get<std::string>();
    }
    if (value.is_object()) {
        for (const std::string_view key : kNestedTextKeys) {
            const json* nested = member(value, key);
            if (nested != nullptr && nested->is_string()) {
                const std::string text = nested->get<std::string>();
                if (!python_strip(text).empty()) {
                    return text;
                }
            }
        }
        return std::string();
    }
    if (value.is_array()) {
        std::string out;
        bool first = true;
        for (const auto& item : value) {
            const std::string text = text_of(item);
            if (text.empty()) {
                continue;
            }
            if (!first) {
                out.push_back('\n');
            }
            out += text;
            first = false;
        }
        return out;
    }
    return std::string();
}

void collect_signals(const json& node, Signals& acc, int depth);

void collect_from_string(const std::string& text, Signals& acc, int depth) {
    const std::string stripped = python_strip(text);
    if (stripped.size() < 2 || stripped.front() != '{' || stripped.back() != '}') {
        return;
    }
    const std::optional<json> parsed = parse_json_lenient(stripped);
    if (!parsed.has_value()) {
        return;
    }
    if (parsed->is_object() || parsed->is_array()) {
        collect_signals(*parsed, acc, depth + 1);
    }
}

void collect_signals(const json& node, Signals& acc, int depth) {
    if (depth > kSignalDepthCap) {
        return;
    }
    if (node.is_string()) {
        collect_from_string(node.get<std::string>(), acc, depth);
        return;
    }
    if (node.is_array()) {
        const std::size_t count = std::min(node.size(), kSignalItemCap);
        for (std::size_t i = 0; i < count; ++i) {
            collect_signals(node[i], acc, depth);
        }
        return;
    }
    if (!node.is_object()) {
        return;
    }

    for (auto it = node.begin(); it != node.end(); ++it) {
        const std::string key = to_lower_ascii(python_strip(it.key()));
        const json& value = it.value();

        if (!acc.command.has_value() && contains_key(key, kCommandKeys) &&
            value.is_string()) {
            const std::string text = python_strip(value.get<std::string>());
            if (!text.empty()) {
                acc.command = text;
                continue;
            }
        }

        if (contains_key(key, kExitKeys)) {
            const std::optional<std::int64_t> number = as_int(value);
            if (number.has_value() && !acc.exit.has_value()) {
                acc.exit = number;
                continue;
            }
        }

        if (key == "status") {
            const std::optional<std::int64_t> number = as_int(value);
            if (number.has_value()) {
                if (!acc.exit.has_value()) {
                    acc.exit = number;
                }
                continue;
            }
            if (value.is_string()) {
                const std::string text =
                    to_lower_ascii(python_strip(value.get<std::string>()));
                if (!text.empty()) {
                    acc.status = text;
                    continue;
                }
            }
        }

        if (contains_key(key, kSuccessKeys)) {
            if (value.is_boolean()) {
                acc.success = value.get<bool>();
            } else {
                const std::optional<std::int64_t> number = as_int(value);
                if (number.has_value() && (*number == 0 || *number == 1) &&
                    !acc.success.has_value()) {
                    acc.success = (*number != 0);
                }
            }
            continue;
        }

        if (contains_key(key, kErrorKeys)) {
            if (looks_like_error(value)) {
                acc.error = true;
                const std::string text = text_of(value);
                if (!text.empty()) {
                    acc.detail.emplace_back(kErrorPriority, text);
                }
            }
            collect_signals(value, acc, depth + 1);
            continue;
        }

        if (contains_key(key, kDetailKeys)) {
            const std::string text = text_of(value);
            if (!text.empty()) {
                acc.detail.emplace_back(detail_priority(key), text);
            }
            collect_signals(value, acc, depth + 1);
            continue;
        }

        collect_signals(value, acc, depth + 1);
    }
}

// _decide_failure(): error flag, then exit code, then status words, then the
// success boolean, then "no opinion" (std::nullopt skips the row entirely).
std::optional<bool> decide_failure(const Signals& signals) {
    if (signals.error) {
        return true;
    }
    if (signals.exit.has_value()) {
        return *signals.exit != 0;
    }
    if (signals.status.has_value() && !signals.status->empty()) {
        const std::string& status = *signals.status;
        bool digits_only = true;
        for (const char c : status) {
            if (c < '0' || c > '9') {
                digits_only = false;
                break;
            }
        }
        if (digits_only) {
            for (const char c : status) {
                if (c != '0') {
                    return true;
                }
            }
            return false;
        }
        if (ok_status_words().count(status) > 0) {
            return false;
        }
        if (fail_status_words().count(status) > 0) {
            return true;
        }
    }
    if (signals.success.has_value()) {
        return !*signals.success;
    }
    return std::nullopt;
}

// str.splitlines() boundaries. Python splits on more than "\n": the vertical
// tab, form feed, the three ASCII information separators, NEL and the two
// Unicode line/paragraph separators all end a line, while "\x1f" does not.
bool is_line_break(std::uint32_t code_point) {
    switch (code_point) {
        case 0x0A:
        case 0x0B:
        case 0x0C:
        case 0x0D:
        case 0x1C:
        case 0x1D:
        case 0x1E:
        case 0x85:
        case 0x2028:
        case 0x2029:
            return true;
        default:
            return false;
    }
}

std::vector<std::string> non_empty_lines(const std::string& text) {
    std::vector<std::string> lines;
    const std::size_t size = text.size();
    std::size_t start = 0;
    std::size_t index = 0;
    while (index < size) {
        const std::size_t length = utf8_sequence_length(
            static_cast<unsigned char>(text[index]));
        if (index + length > size) {
            break;
        }
        const std::uint32_t code_point = decode_code_point(text, index, length);
        if (!is_line_break(code_point)) {
            index += length;
            continue;
        }
        std::string line = python_strip(text.substr(start, index - start));
        if (!line.empty()) {
            lines.push_back(std::move(line));
        }
        // "\r\n" is one boundary, exactly like CPython.
        if (code_point == 0x0D && index + length < size &&
            text[index + length] == '\n') {
            index += length + 1;
        } else {
            index += length;
        }
        start = index;
    }
    if (start < size) {
        std::string line = python_strip(text.substr(start));
        if (!line.empty()) {
            lines.push_back(std::move(line));
        }
    }
    return lines;
}

// _detail_line(): lowest priority number wins, stable on ties, last non-empty
// line of the chosen detail, clipped.
std::string detail_line(const Signals& signals) {
    std::vector<std::pair<int, std::string>> sorted = signals.detail;
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const std::pair<int, std::string>& a,
                        const std::pair<int, std::string>& b) { return a.first < b.first; });
    for (const auto& entry : sorted) {
        const std::vector<std::string> lines = non_empty_lines(entry.second);
        if (!lines.empty()) {
            return clip(lines.back(), kDetailMaxChars);
        }
    }
    return std::string();
}

// _is_build_or_test(): tokenize on anything outside [0-9a-z_.-], strip a path
// and a trailing ".exe", then match the frozen word set or a test*/build*
// prefix.
bool is_build_or_test(const std::string& command) {
    const std::string lowered = to_lower_ascii(command);
    const std::size_t size = lowered.size();
    std::size_t start = 0;
    while (start < size) {
        std::size_t end = start;
        while (end < size) {
            const char c = lowered[end];
            const bool token_char = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                                    c == '_' || c == '.' || c == '-';
            if (!token_char) {
                break;
            }
            ++end;
        }
        if (end > start) {
            std::string token = lowered.substr(start, end - start);
            const std::size_t slash = token.rfind('/');
            if (slash != std::string::npos) {
                token = token.substr(slash + 1);
            }
            if (token.size() > 4 && token.compare(token.size() - 4, 4, ".exe") == 0) {
                token = token.substr(0, token.size() - 4);
            }
            if (build_test_words().count(token) > 0) {
                return true;
            }
            if (token.rfind("test", 0) == 0 || token.rfind("build", 0) == 0) {
                return true;
            }
        }
        start = end + 1;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Dedup / ledger state
// ---------------------------------------------------------------------------

std::filesystem::path dedup_path(const std::filesystem::path& home) {
    return home / std::string(kDedupFileName);
}

std::filesystem::path ledger_path(const std::filesystem::path& home) {
    return home / std::string(kLedgerFileName);
}

std::string sha256_text(const std::string& text) { return platform::sha256_hex(text); }

std::string ledger_key(const std::string& register_name, const std::string& key) {
    return register_name + "|" + sha256_text(key).substr(0, 16);
}

// _should_inject(): invocation 1 always injects; afterwards a conversationId
// scopes the decision, and without one the global digest decides.
bool should_inject(const std::filesystem::path& home, const json& payload,
                   const std::string& text) {
    const json* invocation_num = member(payload, "invocationNum");
    if (invocation_num != nullptr) {
        const std::optional<std::int64_t> invocation = as_int(*invocation_num);
        if (invocation.has_value() && *invocation == 1) {
            return true;
        }
    }
    const json state = read_json_object(dedup_path(home));
    const std::optional<std::string> conversation = member_string(payload, "conversationId");
    if (conversation.has_value() && !python_strip(*conversation).empty()) {
        const json* by_conversation = member(state, "conversations");
        if (by_conversation == nullptr || !by_conversation->is_object()) {
            return true;
        }
        const auto it = by_conversation->find(python_strip(*conversation));
        if (it == by_conversation->end() || !it->is_string()) {
            return true;
        }
        return it->get<std::string>() != sha256_text(text);
    }
    const json* global = member(state, "input_sha256");
    if (global == nullptr || !global->is_string()) {
        return true;
    }
    return global->get<std::string>() != sha256_text(text);
}

// _record_injection(): re-insert the conversation so the map stays
// least-recent-first, evict down to the cap, then write the five fields.
void record_injection(const std::filesystem::path& home, const json& payload,
                      const std::string& text) {
    json state = read_json_object(dedup_path(home));
    json conversations = json::object();
    const json* existing = member(state, "conversations");
    if (existing != nullptr && existing->is_object()) {
        conversations = *existing;
    }
    const std::string digest = sha256_text(text);
    const std::optional<std::string> conversation = member_string(payload, "conversationId");
    if (conversation.has_value() && !python_strip(*conversation).empty()) {
        const std::string key = python_strip(*conversation);
        conversations.erase(key);
        conversations[key] = digest;
        while (conversations.size() > kDedupConversationsMax) {
            conversations.erase(conversations.begin());
        }
    }
    const json* conversation_raw = member(payload, "conversationId");
    state["conversationId"] = conversation_raw == nullptr ? json(nullptr) : *conversation_raw;
    const json* invocation_num = member(payload, "invocationNum");
    state["invocationNum"] = invocation_num == nullptr ? json(nullptr) : *invocation_num;
    state["input_sha256"] = digest;
    state["conversations"] = std::move(conversations);
    state["updated_at"] = platform::now_seconds();
    (void)write_json_object(dedup_path(home), state);
}

// _recently_ingested(): a numeric stamp inside GRACE_SECONDS suppresses a
// repeated success. A boolean, a string or a missing entry never suppresses.
bool recently_ingested(const std::filesystem::path& home, const std::string& register_name,
                       const std::string& key) {
    const json ledger = read_json_object(ledger_path(home));
    const auto it = ledger.find(ledger_key(register_name, key));
    if (it == ledger.end() || !it->is_number()) {
        return false;
    }
    return (platform::now_seconds() - it->get<double>()) < crow::db::kGraceSeconds;
}

// _mark_ingested(): drop entries older than the ledger TTL, then stamp.
void mark_ingested(const std::filesystem::path& home, const std::string& register_name,
                   const std::string& key) {
    json ledger = read_json_object(ledger_path(home));
    const double now = platform::now_seconds();
    json fresh = json::object();
    for (auto it = ledger.begin(); it != ledger.end(); ++it) {
        if (!it->is_number()) {
            continue;
        }
        if (now - it->get<double>() < kLedgerTtlSeconds) {
            fresh[it.key()] = it.value();
        }
    }
    fresh[ledger_key(register_name, key)] = now;
    (void)write_json_object(ledger_path(home), fresh);
}

// ---------------------------------------------------------------------------
// Pending post-tool failures (causal error -> fix pairing)
// ---------------------------------------------------------------------------
//
// The synapse plasticity unit (coder-report-synapse-plasticity-core.md §6.3)
// leaves the pair policy to this file: when a recorded failing build/test is
// followed by a recorded success of the same command, the transition links
// the failure row to the success row with one frozen STDP edge. Because a
// post-tool process is one-shot, the pending failure rides a small state
// file with the same TTL/cap discipline as the ledger. The file is new: no
// oracle or v1.5.0 counterpart reads it, so its shape is native-owned.
constexpr std::string_view kPendingFileName = ".posttool_pending.json";
constexpr std::size_t kPendingMaxEntries = 64;

std::filesystem::path pending_path(const std::filesystem::path& home) {
    return home / std::string(kPendingFileName);
}

// The event time of a row this process just ingested or merged: updated_at
// is exactly this event's write stamp.
std::optional<double> row_event_time(Database& db, const std::string& entry_uid) {
    const std::optional<crow::db::SqlRow> row = db.query_one(
        "SELECT updated_at FROM memories WHERE entry_uid = ? LIMIT 1",
        {crow::db::SqlValue(entry_uid)});
    if (!row.has_value() || row->is_null("updated_at")) {
        return std::nullopt;
    }
    return row->get_real("updated_at");
}

// _remember_pending_failure(): sweep expired and malformed entries, enforce
// the cap (oldest first), then stamp the newest failure for this command.
void remember_pending_failure(const std::filesystem::path& home,
                              const std::string& key, const std::string& entry_uid,
                              double at) {
    json pending = read_json_object(pending_path(home));
    const double now = platform::now_seconds();
    json fresh = json::object();
    for (auto it = pending.begin(); it != pending.end(); ++it) {
        const json* stamp = member(it.value(), "at");
        if (stamp == nullptr || !stamp->is_number() ||
            now - stamp->get<double>() >= kLedgerTtlSeconds) {
            continue;
        }
        fresh[it.key()] = it.value();
    }
    while (fresh.size() >= kPendingMaxEntries) {
        fresh.erase(fresh.begin());
    }
    fresh[ledger_key("context", key)] = json{{"uid", entry_uid}, {"at", at}};
    (void)write_json_object(pending_path(home), fresh);
}

// _resolve_pending_failure(): a recorded success consumes the pending failure
// of the same command. The pair must be two distinct rows: a success that
// merged into the failure row is one row whose transition already lives in
// polarity_net history (synapse report §7.9), and the plasticity helper
// refuses a self-link in any case. The entry is cleared before the wire so
// the transition is consumed exactly once.
void resolve_pending_failure(Database& db, const std::filesystem::path& home,
                             const std::string& key, const std::string& fix_uid,
                             double fix_at) {
    json pending = read_json_object(pending_path(home));
    const auto it = pending.find(ledger_key("context", key));
    if (it == pending.end()) {
        return;
    }
    // Copy before erase: iterators and references into a JSON element dangle
    // the moment the element leaves the object.
    const std::string error_uid =
        member(it.value(), "uid") != nullptr && member(it.value(), "uid")->is_string()
            ? member(it.value(), "uid")->get<std::string>()
            : std::string();
    const json* at = member(it.value(), "at");
    const bool has_at = at != nullptr && at->is_number();
    const double error_at = has_at ? at->get<double>() : 0.0;
    const bool entry_wellformed = !error_uid.empty() && has_at && std::isfinite(error_at);
    pending.erase(it);
    (void)write_json_object(pending_path(home), pending);
    if (!entry_wellformed || error_uid == fix_uid) {
        return;
    }
    (void)crow::brain::wire_posttool_error_fix(db, error_uid, error_at, fix_uid,
                                               fix_at);
}

// ---------------------------------------------------------------------------
// Bias block rendering
// ---------------------------------------------------------------------------

std::string bias_block_for(Database& db, const std::string& query,
                           const std::optional<std::string>& project) {
    crow::db::BiasOptions options;
    options.query = query;
    options.domain = "all";
    options.project = project;
    options.strict_project = false;
    options.top_k = kProjectTopK;
    return python_strip(db.bias_block(options));
}

std::string render_bias(std::string_view format, std::string_view event,
                        const std::string& block) {
    json envelope = json::object();
    if (format == "agy") {
        json inner;
        inner["systemMessage"] = block;
        json step;
        step["systemMessage"] = std::move(inner);
        envelope["injectSteps"] = json::array({std::move(step)});
        return envelope.dump() + "\n";
    }
    if (format == "claude") {
        json specific;
        specific["hookEventName"] =
            event == "session-start" ? "SessionStart" : "UserPromptSubmit";
        specific["additionalContext"] = block;
        envelope["hookSpecificOutput"] = std::move(specific);
        return envelope.dump() + "\n";
    }
    return block + "\n";
}

// ---------------------------------------------------------------------------
// Hook events
// ---------------------------------------------------------------------------

crow::db::OpenOptions hook_open_options() {
    crow::db::OpenOptions options;
    // Hooks are the fail-open path: a short busy timeout keeps a locked
    // database from stalling the host agent, and the caller swallows the
    // resulting error.
    options.busy_timeout_ms = crow::db::kBusyTimeoutHookMs;
    return options;
}

HookOutcome hook_session_start(const HookArgs& args) {
    const json payload = load_payload();
    Database db{hook_open_options()};
    const std::string block = bias_block_for(db, std::string(), project_for(payload));
    HookOutcome outcome;
    if (!block.empty()) {
        outcome.payload = render_bias(args.format, "session-start", block);
    }
    return outcome;
}

HookOutcome hook_pre_invocation(const HookArgs& args) {
    const json payload = load_payload();
    // Claude Code sends `prompt`; every other adapter sends `lastUserInput`.
    // The alias is a documented Brain v2 addition, and `lastUserInput` wins
    // when a payload carries both.
    std::string text;
    const std::optional<std::string> last_input = member_string(payload, "lastUserInput");
    if (last_input.has_value()) {
        text = *last_input;
    } else if (args.format == "claude") {
        const std::optional<std::string> prompt = member_string(payload, "prompt");
        if (prompt.has_value()) {
            text = *prompt;
        }
    }
    const std::filesystem::path home = platform::crow_home();

    if (!should_inject(home, payload, text)) {
        return HookOutcome{};
    }

    Database db{hook_open_options()};
    const std::string block = bias_block_for(db, text, project_for(payload));
    if (block.empty()) {
        // Nothing to say means nothing is recorded: the next identical prompt
        // is allowed to try again instead of being suppressed forever.
        return HookOutcome{};
    }

    HookOutcome outcome;
    outcome.payload = render_bias(args.format, "pre-invocation", block);
    record_injection(home, payload, text);
    return outcome;
}

// _auto_ingest_build_result(): the whole post-tool pipeline. Throws only on a
// database failure, which the caller turns into exit 0.
//
// Brain wiring (plan addendum L94 and the Titans CLI wiring, which this
// mirrors step for step): the encoder vectors of the exact stored text are
// attached, the register's Titans gate observes the event BEFORE the ingest
// updates the register centroid, the surprise rides into importance through
// the frozen 0.15 / 3.0 band, and a low-surprise repeat is dropped entirely,
// which changes neither the hook envelope nor the exit code. A salient event
// reports its eligibility delta for the incoming synapses of the new row.
// With CROW_BRAIN=0 none of this runs and the legacy write path is untouched.
//
// T7 surface guard: the database opens BEFORE any encode, on the bounded hook
// timeout (250 ms), so open-maintenance runs the model-independent token
// migration and never a vector re-embedding (plan L19/L20). Vectors, the
// Titans observation and the synapse wiring that depends on them run only
// while brain::vector_space_writable proves this process writes the home's
// active encoder space; during pending/mismatch the text half of the ingest
// still stores and the hook still exits 0.
void auto_ingest_build_result() {
    const json payload = load_payload();
    Signals signals;
    collect_signals(payload, signals, 0);
    if (!signals.command.has_value() || signals.command->empty()) {
        return;
    }
    const std::optional<bool> failed = decide_failure(signals);
    if (!failed.has_value() || !is_build_or_test(*signals.command)) {
        return;
    }

    const std::filesystem::path home = platform::crow_home();
    const std::string key = clip(*signals.command, kCommandMaxChars);

    std::string value;
    double polarity = 1.0;
    if (*failed) {
        const std::string detail = detail_line(signals);
        const std::string suffix = detail.empty() ? std::string() : ": " + detail;
        const std::string label =
            signals.exit.has_value() ? std::to_string(*signals.exit) : "unknown";
        value = "Build/test failed (exit " + label + ")" + suffix;
        polarity = -0.5;
    } else {
        if (recently_ingested(home, "context", key)) {
            return;
        }
        value = "Build/test succeeded";
        polarity = 1.0;
    }

    // Hostile build output must not ride into the bank verbatim (SEC-6): scrub
    // noise, flatten newlines, then clip.
    value = crow::text::scrub_text(value);
    value = clip(value, kValueMaxChars);
    if (value.empty()) {
        return;
    }

    crow::db::IngestOptions options;
    options.key = key;
    options.value = value;
    options.reg = "context";
    options.polarity = polarity;

    // T7: open before encoding. The bounded open runs the token migration and
    // never a vector migration, and the write guard below can only be
    // answered against the open home.
    Database db{hook_open_options()};

    // T7 write guard: attach the encoder vectors only when this process
    // provably writes the home's active encoder space (this includes
    // CROW_BRAIN=0). The storage gate in insert_row would drop the blobs
    // anyway, but skipping the encode here also keeps the Titans observation
    // below from reading centroids of a space this hook may not write.
    const bool neural_writable = crow::brain::vector_space_writable(db);

    // Encode exactly what the engine stores: the scrubbed key and the value
    // after this pipeline's own scrub and clip (both are what ingest sees,
    // and both transformations are idempotent).
    std::vector<float> key_vector;
    std::vector<float> value_vector;
    if (neural_writable) {
        const auto& encoder = crow::brain::shared_encoder();
        key_vector = encoder.encode_vector(crow::text::scrub_text(options.key));
        value_vector = encoder.encode_vector(options.value);
        crow::db::Blob key_blob = crow::brain::serialize_vector(key_vector);
        crow::db::Blob value_blob = crow::brain::serialize_vector(value_vector);
        if (!key_blob.empty()) {
            options.key_vec = std::move(key_blob);
        }
        if (!value_blob.empty()) {
            options.val_vec = std::move(value_blob);
        }
    }

    std::optional<crow::brain::TitansSession> titans;
    if (options.key_vec && options.val_vec) {
        titans.emplace(db);
        // Score against the centroid from before this ingest's EMA update.
        const crow::brain::TitansGateResult gate =
            titans->observe(options.reg, key_vector, value_vector);
        if (!options.surprise) {
            options.surprise = gate.surprise;
        }
        options.eligibility_delta = gate.eligibility_delta;
        // The write gate: a repeated, predictable event is auto-ingest noise
        // (plan L94). It is dropped before the database sees it; the caller's
        // envelope and the exit code are already fixed, and there is no
        // low_surprise rejection status.
        if (gate.noise) {
            return;
        }
    }

    const json result = db.ingest(options);
    const auto status = result.find("status");
    if (status != result.end() && status->is_string() &&
        status->get<std::string>() == "rejected") {
        return;
    }
    const bool stored = status != result.end() && status->is_string() &&
                        (status->get<std::string>() == "ingested" ||
                         status->get<std::string>() == "merged");
    if (titans && stored) {
        titans->flush();
    }
    if (!stored) {
        return;
    }
    if (!*failed) {
        mark_ingested(home, "context", key);
    }

    // Causal error -> fix plasticity: remember a recorded failure, wire it on
    // the next recorded success of the same command (synapse §6.3). The
    // remembered failure is a home state file, not neural state, so it is
    // written whenever the brain is on; the synapse edge that consumes it is
    // a neural write and waits for the active space - while pending/mismatch
    // the success leaves the failure in the TTL-capped file and a later
    // writable success pairs it.
    if (crow::brain::brain_enabled()) {
        const std::string uid = result.at("entry_uid").get<std::string>();
        const double at = row_event_time(db, uid).value_or(platform::now_seconds());
        if (*failed) {
            remember_pending_failure(home, key, uid, at);
        } else if (neural_writable) {
            resolve_pending_failure(db, home, key, uid, at);
        }
    }
}

HookOutcome hook_post_tool(const HookArgs& args) {
    HookOutcome outcome;
    try {
        auto_ingest_build_result();
    } catch (const std::exception&) {
        debug_traceback();
    } catch (...) {
        debug_traceback();
    }
    // agy and claude always answer with an envelope; the raw formats print
    // nothing at all for a post-tool event.
    if (args.format == "agy" || args.format == "claude") {
        outcome.payload = "{}\n";
    }
    return outcome;
}

HookOutcome dispatch_hook(const HookArgs& args) {
    if (args.event == "session-start") {
        return hook_session_start(args);
    }
    if (args.event == "pre-invocation") {
        return hook_pre_invocation(args);
    }
    return hook_post_tool(args);
}

}  // namespace

// ---------------------------------------------------------------------------
// Public surface
// ---------------------------------------------------------------------------

// The only option the `hook` subcommand has. Exposed so parse_hook_args and its
// documentation cannot drift apart.
constexpr std::string_view kFormatOptionName = "--format";

bool is_hook_event(std::string_view event) noexcept {
    for (const std::string_view candidate : kHookEvents) {
        if (candidate == event) {
            return true;
        }
    }
    return false;
}

bool is_hook_format(std::string_view format) noexcept {
    for (const std::string_view candidate : kHookFormats) {
        if (candidate == format) {
            return true;
        }
    }
    return false;
}

bool parse_hook_args(const std::vector<std::string>& argv, HookArgs& out,
                     std::string& error) {
    error.clear();
    out = HookArgs{};
    bool have_event = false;
    bool options_done = false;
    for (std::size_t i = 0; i < argv.size(); ++i) {
        const std::string& arg = argv[i];
        if (!options_done && arg == "--") {
            options_done = true;
            continue;
        }
        if (!options_done && arg.size() > 2 && arg[0] == '-' && arg[1] == '-') {
            // The oracle's argparse accepts an unambiguous prefix of the only
            // option this subcommand has, in both `--form text` and
            // `--form=text` spellings, and a repeated option keeps the last
            // value.
            std::string name = arg;
            std::string value;
            bool has_value = false;
            const std::size_t equals = arg.find('=');
            if (equals != std::string::npos) {
                name = arg.substr(0, equals);
                value = arg.substr(equals + 1);
                has_value = true;
            }
            if (name.size() < 3 || name.size() > kFormatOptionName.size() ||
                kFormatOptionName.substr(0, name.size()) != name) {
                error = "crow hook: unrecognized option '" + name + "'";
                return false;
            }
            if (!has_value) {
                if (i + 1 >= argv.size()) {
                    error = "crow hook: " + name + " requires a value";
                    return false;
                }
                value = argv[++i];
            }
            out.format = std::move(value);
            continue;
        }
        if (have_event) {
            error = "crow hook: unexpected extra argument '" + arg + "'";
            return false;
        }
        out.event = arg;
        have_event = true;
    }
    if (!have_event) {
        error =
            "crow hook: the event argument is required (session-start, pre-invocation, post-tool)";
        return false;
    }
    if (!is_hook_event(out.event)) {
        error = "crow hook: unknown event '" + out.event + "'";
        return false;
    }
    if (!is_hook_format(out.format)) {
        error = "crow hook: unknown format '" + out.format + "'";
        return false;
    }
    return true;
}

HookOutcome run_hook(const HookArgs& args) {
    try {
        return dispatch_hook(args);
    } catch (const std::exception&) {
        debug_traceback();
    } catch (...) {
        debug_traceback();
    }
    // Fail open: the host agent must never see a hook failure. agy and claude
    // still owe their post-tool envelope, exactly as on the happy path.
    HookOutcome outcome;
    if (args.event == "post-tool" && (args.format == "agy" || args.format == "claude")) {
        outcome.payload = "{}\n";
    }
    return outcome;
}

int run_hook_command(const std::vector<std::string>& argv, std::FILE* out,
                     std::FILE* err) {
    HookArgs args;
    std::string error;
    if (!parse_hook_args(argv, args, error)) {
        if (err != nullptr) {
            std::fputs(error.c_str(), err);
            std::fputc('\n', err);
        }
        return 2;
    }
    const HookOutcome outcome = run_hook(args);
    if (out != nullptr && !outcome.payload.empty()) {
        std::fwrite(outcome.payload.data(), 1, outcome.payload.size(), out);
        std::fflush(out);
    }
    return outcome.exit_code;
}

}  // namespace crow::cli
