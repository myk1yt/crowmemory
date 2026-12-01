#include "install/installer.hpp"

// installer.cpp - native port of scripts/install_plugin.py. See the header
// for the full contract. Every log line below is a byte-for-byte copy of the
// oracle's format (install_plugin.py prints these through `print("  " + line)`),
// because the e2e assertions of both test suites look for exact substrings
// such as "  updated ", "  backup    ", "FAILED (non-fatal)" and
// "Partial install: N/M".

#include <algorithm>
#include <atomic>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "db/crow_migrate.hpp"
#include "platform/crow_platform.hpp"
#include "version.hpp"

namespace crow::install {
namespace {

namespace fs = std::filesystem;
using json = db::json;  // nlohmann::ordered_json, oracle key order

// ---------------------------------------------------------------------------
// Small utilities
// ---------------------------------------------------------------------------

[[noreturn]] void fail(const std::string& message) { throw std::runtime_error(message); }

std::string utf8(const fs::path& path) { return platform::path_to_utf8(path); }

std::string lower_ascii(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string trim_ascii(std::string_view text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

// Python's str.rstrip() on a template body: drop trailing ASCII whitespace.
std::string rstrip_ws(std::string text) {
    while (!text.empty() &&
           std::isspace(static_cast<unsigned char>(text.back())) != 0) {
        text.pop_back();
    }
    return text;
}

// Python's .rstrip("\n"): only newline characters, nothing else.
std::string rstrip_newlines(std::string text) {
    while (!text.empty() && text.back() == '\n') {
        text.pop_back();
    }
    return text;
}

// Strict UTF-8: rejects overlong forms, surrogates and code points above
// U+10FFFF, exactly like CPython's utf-8 codec. Used wherever the oracle
// catches UnicodeDecodeError.
bool is_valid_utf8(std::string_view text) {
    size_t i = 0;
    const size_t n = text.size();
    while (i < n) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c < 0x80U) {
            ++i;
            continue;
        }
        size_t length = 0;
        unsigned int cp = 0;
        if ((c & 0xE0U) == 0xC0U) {
            length = 2;
            cp = c & 0x1FU;
        } else if ((c & 0xF0U) == 0xE0U) {
            length = 3;
            cp = c & 0x0FU;
        } else if ((c & 0xF8U) == 0xF0U) {
            length = 4;
            cp = c & 0x07U;
        } else {
            return false;
        }
        if (i + length > n) {
            return false;
        }
        for (size_t k = 1; k < length; ++k) {
            const auto cc = static_cast<unsigned char>(text[i + k]);
            if ((cc & 0xC0U) != 0x80U) {
                return false;
            }
            cp = (cp << 6) | (cc & 0x3FU);
        }
        if (length == 2 && cp < 0x80U) return false;
        if (length == 3 && cp < 0x800U) return false;
        if (length == 4 && cp < 0x10000U) return false;
        if (cp > 0x10FFFFU) return false;
        if (cp >= 0xD800U && cp <= 0xDFFFU) return false;
        i += length;
    }
    return true;
}

// CPython's json.loads() refuses a leading BOM while nlohmann silently skips
// it; every JSON read below must reject a BOM first so a BOM file takes the
// same backup-and-recreate path the oracle takes (same lesson as the migrate
// unit's BOM guard).
bool has_utf8_bom(std::string_view text) {
    return text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
           static_cast<unsigned char>(text[1]) == 0xBB &&
           static_cast<unsigned char>(text[2]) == 0xBF;
}

// Universal-newline compare for the CRLF-insensitive unchanged check: the
// oracle reads the target with newline=None (so \r\n and lone \r both become
// \n) and normalizes the candidate with replace("\r\n", "\n").
std::string normalize_newlines(std::string text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r') {
            if (i + 1 < text.size() && text[i + 1] == '\n') {
                ++i;
            }
            out.push_back('\n');
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

void replace_all(std::string& text, std::string_view from, std::string_view to) {
    if (from.empty()) {
        return;
    }
    size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
}

// Full string escaping for a path substituted into a double-quoted JSON/TOML
// value: backslash and quote are escaped and C0/DEL control characters land as
// \uXXXX, so a hostile path can never break out of the surrounding string
// (R3-S2). This replaces the oracle's backslash-only doubling, which let a raw
// quote or newline injected through --home/CROW_HOME end up verbatim inside
// deployed JSON/TOML payloads.
std::string escape_string_value(std::string_view path) {
    std::string out;
    out.reserve(path.size() + 8);
    static constexpr char kHex[] = "0123456789abcdef";
    for (char c : path) {
        const auto uc = static_cast<unsigned char>(c);
        switch (c) {
            case '\\':
                out += "\\\\";
                break;
            case '"':
                out += "\\\"";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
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
                if (uc < 0x20U || uc == 0x7FU) {
                    out += "\\u00";
                    out.push_back(kHex[(uc >> 4) & 0x0FU]);
                    out.push_back(kHex[uc & 0x0FU]);
                } else {
                    out.push_back(c);
                }
                break;
        }
    }
    return out;
}

// Command-context substitution needs the path to survive shell tokenization,
// so it is wrapped in the platform's shell quoting. Characters the quoting
// cannot make safe are refused: on Windows the double quote is reserved in
// file names (a resolved path can never carry one), while a POSIX path may
// legally hold a single quote or a raw control character. Those cases fail
// closed (the caller throws and the deploy target is marked FAILED) instead of
// writing a payload whose command line an attacker controls (R3-S2).
bool command_path_unquotable(std::string_view path) {
    for (char c : path) {
        const auto uc = static_cast<unsigned char>(c);
        if (uc < 0x20U || uc == 0x7FU) {
            return true;
        }
#ifdef _WIN32
        if (c == '"') {
            return true;
        }
#else
        if (c == '\'') {
            return true;
        }
#endif
    }
    return false;
}

// The shell token a hook command substitutes: one argv token even when the
// path contains spaces (R3-C2). Windows hosts parse hook command lines with
// double quotes; POSIX hosts with single quotes, which also neutralize $, `
// and backslash expansion inside the path.
std::string quote_command_path(std::string_view path) {
#ifdef _WIN32
    return std::string("\"") + std::string(path) + "\"";
#else
    return std::string("'") + std::string(path) + "'";
#endif
}

// json.dumps(data, indent=2, ensure_ascii=False) + "\n": two-space indent,
// raw UTF-8 (nlohmann never escapes non-ASCII), one trailing newline.
std::string dump_json(const json& value) { return value.dump(2) + "\n"; }

// Python dict/entry equality is key-order insensitive; ordered_json compares
// its object as a vector of pairs, so normalize through nlohmann::json (a
// std::map) before comparing. This is what keeps a hand-written mcpServers
// entry with a different key order from being rewritten on every run.
bool json_content_equal(const json& lhs, const json& rhs) {
    return nlohmann::json(lhs) == nlohmann::json(rhs);
}

// Local-time backup stamp, %Y%m%d_%H%M%S, from platform::now_seconds() so
// CROW_TEST_NOW pins it in tests. Two backups inside one second get the
// .1/.2 counter suffix in backup_file() (oracle R2-10).
std::string backup_timestamp() {
    const double epoch = platform::now_seconds();
    std::time_t seconds = static_cast<std::time_t>(epoch);
    std::tm broken{};
#ifdef _WIN32
    ::localtime_s(&broken, &seconds);
#else
    ::localtime_r(&seconds, &broken);
#endif
    char buffer[32] = {};
    if (std::strftime(buffer, sizeof(buffer), "%Y%m%d_%H%M%S", &broken) == 0) {
        return "19700101_000000";
    }
    return std::string(buffer);
}

// ---------------------------------------------------------------------------
// Path resolution
// ---------------------------------------------------------------------------

// Python Path.resolve() equivalent: make absolute against the working
// directory, then resolve symlinks and `..` lexically (weakly, so a path that
// does not exist yet still resolves - the oracle's strict=False behavior).
fs::path finalize_path(const fs::path& path) {
    if (path.empty()) {
        return {};
    }
    std::error_code ec;
    fs::path absolute = path;
    if (!path.is_absolute()) {
        fs::path cwd = fs::current_path(ec);
        if (!ec) {
            absolute = cwd / path;
        }
    }
    fs::path canonical = fs::weakly_canonical(absolute, ec);
    return ec ? absolute : canonical;
}

fs::path expand_and_resolve(const fs::path& path) {
    if (path.empty()) {
        return {};
    }
    const std::string raw = utf8(path);
    if (!raw.empty() && raw.front() == '~') {
        return finalize_path(platform::expand_user(raw));
    }
    return finalize_path(path);
}

// Walk up from `start` (inclusive) for at most `max_levels` parents and
// return the first directory containing `probe` (a UTF-8 relative path), or
// an empty path. This is how the installer finds its repository payload
// (adapters/, models/, memory/) from an executable that lives in build/,
// build/Release/ or anywhere else under the checkout.
fs::path find_upward(const fs::path& start, std::string_view probe, int max_levels = 8) {
    if (start.empty()) {
        return {};
    }
    std::error_code ec;
    fs::path current = fs::weakly_canonical(start, ec);
    if (ec) {
        current = start;
    }
    for (int level = 0; level <= max_levels; ++level) {
        if (platform::file_exists(current / platform::path_from_utf8(probe))) {
            return current;
        }
        const fs::path parent = current.parent_path();
        if (parent.empty() || parent == current) {
            break;
        }
        current = parent;
    }
    return {};
}

// True when a (relative) path climbs out of its base with a `..` component.
// fs::relative() inside a tree can never produce one, so a `..` here means
// the path came from something the iterator must not trust (R4-S4).
bool relative_path_escapes(const fs::path& relative) {
    for (const auto& part : relative) {
        if (part == "..") {
            return true;
        }
    }
    return false;
}

// R4-S1 strong repository identity: an adapters/ directory alone can be
// planted in any ancestor (a stray ~/adapters is not a checkout), so payload
// discovery only trusts an anchor that ALSO carries CHANGELOG.md and the
// generic adapter next to each other, exactly like a real checkout.
bool has_repo_identity(const fs::path& dir) {
    return platform::file_exists(dir / "CHANGELOG.md") &&
           platform::file_exists(dir / "adapters" / "generic" / "AGENTS.md");
}

// find_upward() + the identity requirement: untrusted ancestors (user home,
// deploy root, arbitrary directories that happen to contain the probe) yield
// an empty path and every consumer falls back to SKIP.
fs::path find_identity_root(const fs::path& start, std::string_view probe) {
    const fs::path anchor = find_upward(start, probe);
    if (anchor.empty() || !has_repo_identity(anchor)) {
        return {};
    }
    return anchor;
}

// ---------------------------------------------------------------------------
// File primitives (backup / atomic write / atomic copy)
// ---------------------------------------------------------------------------

// shutil.copy2(target, <name>.bak.<ts>) with the R2-10 counter suffix: the
// timestamp has one-second resolution, so a second backup inside the same
// second must land on .bak.<ts>.1 instead of clobbering the first.
void backup_file(const fs::path& target, std::vector<std::string>& log) {
    const std::string stamp = backup_timestamp();
    const std::string base_name = utf8(target.filename()) + ".bak." + stamp;
    fs::path base = target.parent_path() / platform::path_from_utf8(base_name);
    fs::path backup = base;
    int counter = 1;
    while (platform::file_exists(backup)) {
        backup = target.parent_path() /
                 platform::path_from_utf8(base_name + "." + std::to_string(counter));
        ++counter;
    }
    std::ifstream input(target, std::ios::binary);
    if (!input) {
        fail("cannot read " + utf8(target) + " for backup");
    }
    std::ofstream output(backup, std::ios::binary | std::ios::trunc);
    if (!output) {
        fail("cannot create backup " + utf8(backup));
    }
    output << input.rdbuf();
    output.close();
    if (!output || input.bad()) {
        fail("cannot write backup " + utf8(backup));
    }
    log.push_back("  backup    " + utf8(target) + " -> " + utf8(backup));
}

enum class WriteStatus { created, updated, unchanged };

std::string padded_status(WriteStatus status) {
    switch (status) {
        case WriteStatus::created:
            return "created  ";  // f"{status:9s}"
        case WriteStatus::updated:
            return "updated  ";
        default:
            return "unchanged";
    }
}

// write_text_deploy(): create | update (with backup) | unchanged. The compare
// is newline-insensitive, a target that cannot be read as UTF-8 falls through
// to backup+overwrite (the oracle's except (OSError, UnicodeDecodeError)),
// and the write goes through the platform atomic state machine so a symlinked
// target keeps being written through the link.
WriteStatus write_text_deploy(const fs::path& target, std::string_view content,
                              std::vector<std::string>& log) {
    const bool existed = platform::file_exists(target);
    if (existed) {
        std::string current;
        std::string error;
        const bool readable = platform::read_file(target, current, &error);
        if (readable && is_valid_utf8(current) &&
            normalize_newlines(std::string(current)) == normalize_newlines(std::string(content))) {
            return WriteStatus::unchanged;
        }
        backup_file(target, log);
    }
    std::string error;
    if (!platform::atomic_write_text(target, content, &error)) {
        fail("cannot write " + utf8(target) + ": " + error);
    }
    return existed ? WriteStatus::updated : WriteStatus::created;
}

// Stream copy used for the binary and the model files: no whole-file string,
// works for the 30 MB safetensors blob, and the destination always lands
// through a same-directory temp + platform::atomic_replace (OneDrive pitfall).
void copy_file_bytes(const fs::path& source, const fs::path& destination) {
    std::ifstream input(source, std::ios::binary);
    if (!input) {
        fail("cannot read " + utf8(source));
    }
    std::ofstream output(destination, std::ios::binary | std::ios::trunc);
    if (!output) {
        fail("cannot create " + utf8(destination));
    }
    std::vector<char> buffer(1u << 20);
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = input.gcount();
        if (got > 0) {
            output.write(buffer.data(), got);
            if (!output) {
                fail("cannot write " + utf8(destination));
            }
        }
    }
    output.close();
    if (!output) {
        fail("cannot close " + utf8(destination));
    }
}

// copy2 semantics + atomic replace: the temp file inherits the source's
// permission bits on POSIX, the crow binary additionally keeps its execute
// bit, and a symlinked destination is written through the link.
void atomic_copy_file(const fs::path& source, const fs::path& target, bool want_exec) {
    fs::path destination = target;
    std::error_code ec;
    if (fs::is_symlink(destination, ec)) {
        const fs::path resolved = fs::weakly_canonical(destination, ec);
        if (!ec && !resolved.empty()) {
            destination = resolved;
        }
    }
    if (destination.has_parent_path()) {
        platform::create_directories(destination.parent_path());
    }
    static std::atomic<unsigned> temp_counter{0};
    const std::string suffix = ".tmp." + std::to_string(platform::process_id()) + "." +
                               std::to_string(temp_counter.fetch_add(1));
    const fs::path temp =
        destination.parent_path() /
        platform::path_from_utf8(utf8(destination.filename()) + suffix);
    {
        std::error_code remove_ec;
        fs::remove(temp, remove_ec);
    }
    copy_file_bytes(source, temp);
#ifndef _WIN32
    {
        std::error_code perm_ec;
        const fs::perms source_perms = fs::status(source, perm_ec).permissions();
        if (!perm_ec) {
            fs::permissions(temp, source_perms, perm_ec);
        }
        if (want_exec) {
            perm_ec.clear();
            const fs::perms exec = fs::status(temp, perm_ec).permissions();
            if (!perm_ec) {
                fs::permissions(temp, exec | fs::perms::owner_exec, perm_ec);
            }
        }
    }
#else
    (void)want_exec;
#endif
    std::string error;
    if (!platform::atomic_replace(temp, destination, &error)) {
        std::error_code remove_ec;
        fs::remove(temp, remove_ec);
        fail("cannot install " + utf8(destination) + ": " + error);
    }
}

// ---------------------------------------------------------------------------
// Token rewrite
// ---------------------------------------------------------------------------

bool escape_suffix(const fs::path& path) {
    const std::string extension = lower_ascii(utf8(path.extension()));
    return extension == ".json" || extension == ".toml" || extension == ".cmd";
}

// ---------------------------------------------------------------------------
// Install state
// ---------------------------------------------------------------------------

struct State {
    InstallOptions opts;
    fs::path home;
    fs::path deploy;
    fs::path exe_path;   // canonical argv[0], empty when unknown
    fs::path exe_dir;    // anchor for the upward payload search
    fs::path repo_root;  // empty when no checkout is reachable
    fs::path adapters;   // <repo>/adapters, empty when not found
    fs::path models_src; // <repo>/models/potion-base-8M, empty when not found
    fs::path blink_src;  // <repo>/models/blink-multilingual-64M, empty when not found
    fs::path prompt_src; // <repo_root>/memory/system_prompt.md of the
                         // authenticated repo anchor (R5-S1); empty when the
                         // file is missing or refused (symlinked source)
    fs::path bin_target; // <home>/bin/crow[.exe]
    std::string home_utf8;
    std::string bin_utf8;
    std::vector<std::string> log;
    std::vector<std::string> failed;

    void line(std::string text) { log.push_back(std::move(text)); }
};

// <repo>/adapters/<name>, or an empty path when no adapters directory is
// reachable (deploy_tree then logs SKIP; direct snippet reads then throw and
// the tool is marked FAILED, exactly like the oracle's missing-file paths).
fs::path adapters_sub(const State& state, std::string_view name) {
    if (state.adapters.empty()) {
        return {};
    }
    return state.adapters / platform::path_from_utf8(std::string(name));
}

// R4-S1: pinned SHA-256 digests of every adapter template file shipped under
// adapters/ (keys relative to <repo>/adapters/, forward slashes). Adapter
// templates reach editor configs (mcp.json, hooks.toml, AGENTS.md, ...), so
// they are authenticated like the model artifacts: an unpinned or
// digest-mismatched template is NEVER read, failing closed instead of
// deploying bytes from an untrusted payload source.
constexpr std::pair<std::string_view, std::string_view> kPinnedAdapterSha256[] = {
    {"antigravity/hooks.json",
     "0f8e55cae9c758718c0a152570afa899c36a4d2b495af508f8873e609a5276af"},
    {"antigravity/mcp_config.json",
     "920231b61f1779148ed458c7db8a705e144ce2a2c1aaf1e4f9450edd31c860af"},
    {"antigravity/plugin.json",
     "046cc833f28ef6fcee30ead3b97bff7cfb295d887e5d5030306aad8ce7cfa342"},
    {"antigravity/rules/AGENTS.md",
     "ed492b2383f24b0c3f2c395cd7dd9e3b73fa0d6d57b33eba207850d58991467a"},
    {"antigravity/skills/crow-memory/SKILL.md",
     "7638b839ed94ff42e42b0eff72245fc8981dcba66b489688a350031da68e3fe6"},
    {"claude-code/.claude-plugin/plugin.json",
     "046cc833f28ef6fcee30ead3b97bff7cfb295d887e5d5030306aad8ce7cfa342"},
    {"claude-code/.mcp.json",
     "920231b61f1779148ed458c7db8a705e144ce2a2c1aaf1e4f9450edd31c860af"},
    {"claude-code/hooks/hooks.json",
     "2a6afd981141b05ba155e237e2db92a7341562f011b9ed1ee7a3406c4965070b"},
    {"claude-code/skills/crow-memory/SKILL.md",
     "7a4934c7d3498b13038ae5cee3eb7ed817d625349f02067042d17f9ba95a85df"},
    {"cline/crow-memory.md",
     "b9a62f58e88b5875548337a557d5772d6362ef3ce0432c04424ad85e3bd5da8c"},
    {"cline/mcp.json.snippet",
     "920231b61f1779148ed458c7db8a705e144ce2a2c1aaf1e4f9450edd31c860af"},
    {"codex/AGENTS.md",
     "ed492b2383f24b0c3f2c395cd7dd9e3b73fa0d6d57b33eba207850d58991467a"},
    {"cursor/hooks.json",
     "bf0efa231f7ab9fd465c4ee8c71409db2f567258d2c2d9671ac1143addba6d19"},
    {"cursor/mcp.json",
     "920231b61f1779148ed458c7db8a705e144ce2a2c1aaf1e4f9450edd31c860af"},
    {"cursor/rules/crow-memory.mdc",
     "1f935e2a85444c88f917d998342a09033adf31adcd9b3666cc1352c3702e0026"},
    {"generic/AGENTS.md",
     "ed492b2383f24b0c3f2c395cd7dd9e3b73fa0d6d57b33eba207850d58991467a"},
    {"kimi-code/AGENTS.md",
     "ed492b2383f24b0c3f2c395cd7dd9e3b73fa0d6d57b33eba207850d58991467a"},
    {"kimi-code/hooks.toml.snippet",
     "e1209f9e80f4955ce7571fdd6831c1dbaa0370e443eec1e1576ab9bc8f0aa645"},
    {"kimi-code/mcp.json.snippet",
     "920231b61f1779148ed458c7db8a705e144ce2a2c1aaf1e4f9450edd31c860af"},
    {"kimi-code/skills/crow-memory/SKILL.md",
     "ddddb0e085eb68c4bf123fbacbeddc4b8f374fd3954fca84eb245280165ed0b0"},
    {"zoo-code/AGENTS.md",
     "ed492b2383f24b0c3f2c395cd7dd9e3b73fa0d6d57b33eba207850d58991467a"},
};

std::optional<std::string_view> pinned_adapter_sha(std::string_view name) {
    for (const auto& [pinned_name, sha] : kPinnedAdapterSha256) {
        if (pinned_name == name) {
            return sha;
        }
    }
    return std::nullopt;
}

// Authenticate one adapter template against the pin table before any caller
// reads a byte of it. Throws (fail closed) on anything unpinned, mismatched,
// or outside the pinned adapters tree.
void authenticate_adapter_template(const State& state, const fs::path& path) {
    if (state.adapters.empty()) {
        fail("template file missing: adapters directory not found next to the "
             "executable");
    }
    std::error_code rel_ec;
    const fs::path relative = fs::relative(path, state.adapters, rel_ec);
    std::string name = utf8(relative);
    std::replace(name.begin(), name.end(), '\\', '/');
    if (rel_ec || relative.empty() || relative.is_absolute() ||
        relative_path_escapes(relative) || name.empty()) {
        fail("adapter template is outside the pinned adapters tree: " +
             utf8(path));
    }
    const std::optional<std::string_view> pin = pinned_adapter_sha(name);
    if (!pin.has_value()) {
        fail("adapter template is not in the SHA-256 pin table; refusing an "
             "untrusted payload source: " +
             name);
    }
    std::string sha;
    std::string error;
    if (!platform::sha256_file_hex(path, sha, &error)) {
        fail("cannot hash adapter template " + name + ": " + error);
    }
    if (sha != *pin) {
        fail("adapter template failed SHA-256 authentication; refusing an "
             "untrusted payload source: " +
             name);
    }
}

std::string read_required(const State& state, const fs::path& path) {
    if (path.empty()) {
        fail("template file missing: adapters directory not found next to the executable");
    }
    authenticate_adapter_template(state, path);
    std::string content;
    std::string error;
    if (!platform::read_file(path, content, &error)) {
        fail("cannot read " + utf8(path) + ": " + error);
    }
    // Python's Path.read_text() opens in text mode with newline=None, so
    // \r\n and lone \r both come back as \n before any rewrite or compare.
    return normalize_newlines(std::move(content));
}

// ---------------------------------------------------------------------------
// Deploy primitives
// ---------------------------------------------------------------------------

void upsert_marked_block(State& state, const fs::path& target, std::string_view body,
                         std::string_view begin, std::string_view end) {
    const std::string block =
        std::string(begin) + "\n" + rstrip_ws(std::string(body)) + "\n" + std::string(end) + "\n";
    const bool existed = platform::file_exists(target);
    if (existed) {
        std::string raw;
        std::string error;
        if (!platform::read_file(target, raw, &error)) {
            fail("cannot read " + utf8(target) + ": " + error);
        }
        if (!is_valid_utf8(raw)) {
            // R2-6: rewriting a non-UTF-8 file would corrupt the user's
            // encoding, so the target is left byte-identical with a warning.
            state.line("  WARN      " + utf8(target) +
                       " is not UTF-8 text; skipped, no marked block was written "
                       "(convert it to UTF-8 first)");
            return;
        }
        // Universal-newline read, exactly like the oracle's read_text().
        std::string old = normalize_newlines(std::move(raw));
        size_t begin_at = old.find(begin);
        size_t end_at = old.find(end);
        bool stripped = false;
        // Drop end markers that have no begin marker before them: a stray or
        // out-of-order end marker must not abort the deployer (R2-4).
        while (end_at != std::string::npos &&
               (begin_at == std::string::npos || end_at < begin_at)) {
            old.erase(end_at, end.size());
            stripped = true;
            begin_at = old.find(begin);
            end_at = old.find(end);
        }
        if (stripped) {
            state.line("  WARN      " + utf8(target) +
                       " had a stray end marker; it was stripped before the block "
                       "was written");
        }
        if (begin_at != std::string::npos && end_at != std::string::npos) {
            // Canonical form: exactly one trailing newline, so re-runs compare
            // equal instead of accumulating newlines after the end marker.
            std::string updated =
                old.substr(0, begin_at) + block + old.substr(end_at + end.size());
            updated = rstrip_newlines(std::move(updated)) + "\n";
            if (updated == old && !stripped) {
                state.line("  unchanged " + utf8(target));
                return;
            }
            backup_file(target, state.log);
            error.clear();
            if (!platform::atomic_write_text(target, updated, &error)) {
                fail("cannot write " + utf8(target) + ": " + error);
            }
            state.line("  updated   " + utf8(target) + " (marked block)");
            return;
        }
        if (begin_at != std::string::npos) {
            // The file was truncated inside our block: replace from the lone
            // begin marker to EOF and repair it instead of appending a copy.
            std::string updated = rstrip_newlines(old.substr(0, begin_at) + block) + "\n";
            backup_file(target, state.log);
            error.clear();
            if (!platform::atomic_write_text(target, updated, &error)) {
                fail("cannot write " + utf8(target) + ": " + error);
            }
            state.line("  updated   " + utf8(target) + " (repaired truncated block)");
            return;
        }
        std::string updated = rstrip_newlines(std::move(old)) + "\n\n" + block;
        backup_file(target, state.log);
        error.clear();
        if (!platform::atomic_write_text(target, updated, &error)) {
            fail("cannot write " + utf8(target) + ": " + error);
        }
        state.line("  appended  " + utf8(target));
        return;
    }
    std::string error;
    if (!platform::atomic_write_text(target, block, &error)) {
        fail("cannot write " + utf8(target) + ": " + error);
    }
    state.line("  created   " + utf8(target));
}

// Recursive copy of one adapter payload directory with token rewriting.
// Dotfiles included (pathlib rglob includes them), __pycache__ excluded,
// files processed in sorted order for a deterministic log.
void deploy_tree(const fs::path& source, const fs::path& destination, State& state) {
    if (source.empty()) {
        state.line("  SKIP      template dir missing: adapters directory not found "
                   "next to the executable");
        return;
    }
    std::error_code ec;
    if (!fs::is_directory(source, ec)) {
        state.line("  SKIP      template dir missing: " + utf8(source));
        return;
    }
    std::vector<std::pair<std::string, fs::path>> files;
    fs::recursive_directory_iterator it(source, ec);
    if (ec) {
        fail("cannot list " + utf8(source) + ": " + ec.message());
    }
    const fs::recursive_directory_iterator end;
    for (; it != end; it.increment(ec)) {
        if (ec) {
            fail("cannot list " + utf8(source) + ": " + ec.message());
        }
        const fs::path entry = it->path();
        std::error_code link_ec;
        // R4-S4: a symlinked payload entry is skipped outright; the iterator
        // never follows it, so it cannot smuggle bytes in from outside the
        // template tree.
        if (it->is_symlink(link_ec)) {
            state.line("  WARN      symlinked adapter entry skipped: " +
                       utf8(entry));
            if (it->is_directory(link_ec)) {
                it.disable_recursion_pending();
            }
            continue;
        }
        std::error_code type_ec;
        if (it->is_directory(type_ec)) {
            if (entry.filename() == "__pycache__") {
                it.disable_recursion_pending();
            }
            continue;
        }
        if (!it->is_regular_file(type_ec)) {
            continue;
        }
        std::error_code rel_ec;
        const fs::path relative = fs::relative(entry, source, rel_ec);
        if (rel_ec) {
            fail("cannot relativize " + utf8(entry));
        }
        if (relative_path_escapes(relative)) {
            state.line("  WARN      adapter entry escapes the template root; "
                       "skipped: " +
                       utf8(entry));
            continue;
        }
        const std::string relative_utf8 = utf8(relative);
        if (relative_utf8.find("__pycache__") != std::string::npos) {
            continue;
        }
        files.emplace_back(relative_utf8, entry);
    }
    std::sort(files.begin(), files.end(),
              [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
    for (const auto& item : files) {
        const fs::path& entry = item.second;
        const fs::path target = destination / platform::path_from_utf8(item.first);
        // R4-S1: tree entries are authenticated like direct snippet reads;
        // an untrusted entry is skipped with a WARN instead of being
        // deployed into the editor config.
        std::error_code auth_rel_ec;
        std::string auth_name =
            utf8(fs::relative(entry, state.adapters, auth_rel_ec));
        std::replace(auth_name.begin(), auth_name.end(), '\\', '/');
        bool trusted = false;
        if (!auth_rel_ec && !auth_name.empty()) {
            const auto pin = pinned_adapter_sha(auth_name);
            std::string sha;
            std::string error;
            trusted = pin.has_value() &&
                      platform::sha256_file_hex(entry, sha, &error) &&
                      sha == *pin;
        }
        if (!trusted) {
            state.line("  WARN      untrusted adapter entry skipped (not in the "
                       "SHA-256 pin table or digest mismatch): " +
                       auth_name);
            continue;
        }
        const std::string raw = read_required(state, entry);
        const std::string content =
            rewrite_template_tokens(raw, state.home_utf8, state.bin_utf8,
                                    escape_suffix(entry));
        const WriteStatus status = write_text_deploy(target, content, state.log);
        state.line("  " + padded_status(status) + " " + utf8(target));
    }
}

// Native-ize one mcpServers entry: a template (legacy or half-migrated) that
// still spawns `python .../crow_mcp_stdio.py` becomes `<bin> serve-stdio`.
void nativeize_mcp_entry(json& entry, std::string_view bin_utf8) {
    if (!entry.is_object()) {
        return;
    }
    const auto args_it = entry.find("args");
    const bool mcp_args =
        args_it != entry.end() && args_it->is_array() && args_it->size() >= 1 &&
        (*args_it)[0].is_string() &&
        (*args_it)[0].get<std::string>().find("crow_mcp_stdio") != std::string::npos;
    std::string command;
    const auto command_it = entry.find("command");
    if (command_it != entry.end() && command_it->is_string()) {
        command = command_it->get<std::string>();
    }
    const bool python_command = command == "python";
    if (!mcp_args && !python_command) {
        return;
    }
    entry["command"] = std::string(bin_utf8);
    if (mcp_args) {
        entry["args"] = json::array({std::string("serve-stdio")});
    }
}

// merge_mcp_server(): merge one mcpServers["crow-memory"] entry, never the
// whole file. Invalid UTF-8/JSON leads to backup + recreate (with the
// oracle's created/updated asymmetry), a non-object top level is recreated
// but keeps existed=true (one backup, "updated"), foreign servers survive,
// and an equal entry short-circuits as unchanged.
void merge_mcp_server(State& state, const fs::path& target, const fs::path& snippet) {
    const std::string rewritten =
        rewrite_template_tokens(read_required(state, snippet), state.home_utf8, state.bin_utf8, true);
    json entry;
    try {
        entry = json::parse(rewritten);
    } catch (const std::exception&) {
        fail("adapter snippet is not valid JSON: " + utf8(snippet));
    }
    if (!entry.is_object()) {
        fail("adapter snippet is not a JSON object: " + utf8(snippet));
    }
    const auto servers_it = entry.find("mcpServers");
    if (servers_it == entry.end() || !servers_it->is_object() ||
        !servers_it->contains(std::string(kMcpServerKey))) {
        fail("adapter snippet has no mcpServers." + std::string(kMcpServerKey) + ": " +
             utf8(snippet));
    }
    // Copy out before reusing `entry`: the sub-object lives inside the very
    // value being assigned.
    json server_entry = (*servers_it)[std::string(kMcpServerKey)];
    entry = std::move(server_entry);
    nativeize_mcp_entry(entry, state.bin_utf8);

    json data = json::object();
    bool existed = platform::file_exists(target);
    if (existed) {
        std::string raw;
        std::string error;
        if (!platform::read_file(target, raw, &error)) {
            fail("cannot read " + utf8(target) + ": " + error);
        }
        bool valid = is_valid_utf8(raw) && !has_utf8_bom(raw);
        json parsed;
        if (valid) {
            try {
                parsed = json::parse(raw);
            } catch (const std::exception&) {
                valid = false;
            }
        }
        if (!valid) {
            state.line("  WARN      " + utf8(target) +
                       " is not valid UTF-8 JSON; recreating it");
            backup_file(target, state.log);
            data = json::object();
            existed = false;
        } else if (!parsed.is_object()) {
            state.line("  WARN      " + utf8(target) +
                       " top-level JSON is not an object; recreating it");
            data = json::object();
        } else {
            data = std::move(parsed);
        }
    }
    if (!data.contains("mcpServers")) {
        data["mcpServers"] = json::object();
    }
    json& servers = data["mcpServers"];
    if (!servers.is_object()) {
        if (!servers.is_null()) {
            state.line("  WARN      " + utf8(target) +
                       ": \"mcpServers\" is not an object; replacing it");
        }
        servers = json::object();
    }
    const auto existing = servers.find(std::string(kMcpServerKey));
    if (existing != servers.end() && json_content_equal(*existing, entry)) {
        state.line("  unchanged " + utf8(target) + " (mcpServers." +
                   std::string(kMcpServerKey) + ")");
        return;
    }
    if (existed) {
        backup_file(target, state.log);
    }
    servers[std::string(kMcpServerKey)] = entry;
    std::string error;
    if (!platform::atomic_write_text(target, dump_json(data), &error)) {
        fail("cannot write " + utf8(target) + ": " + error);
    }
    state.line(std::string(existed ? "  updated   " : "  created   ") + utf8(target) +
               " (mcpServers." + std::string(kMcpServerKey) + ")");
}

// Crow's own entry inside a shared hooks.json: the dict form the oracle
// accepts (command string) plus the native binary spelling.
bool is_crow_hook_entry(const json& entry) {
    if (!entry.is_object()) {
        return false;
    }
    const auto it = entry.find("command");
    if (it == entry.end() || !it->is_string()) {
        return false;
    }
    return is_crow_hook_command(it->get<std::string>());
}

// merge_cursor_hooks(): event-key merge, never wholesale. Foreign events and
// foreign entries survive; inside a shared event list only Crow's own
// entries are replaced, at the position of the first Crow slot; duplicate
// Crow entries collapse to one. An existing file that is not a JSON object
// is backed up and rewritten from the adapter template with a WARN.
void merge_cursor_hooks(State& state, const fs::path& target, const fs::path& snippet) {
    const std::string rewritten =
        rewrite_template_tokens(read_required(state, snippet), state.home_utf8, state.bin_utf8, true);
    json template_json;
    try {
        template_json = json::parse(rewritten);
    } catch (const std::exception&) {
        fail("adapter snippet is not valid JSON: " + utf8(snippet));
    }
    if (!template_json.is_object()) {
        fail("adapter snippet is not a JSON object: " + utf8(snippet));
    }
    json crow_hooks = json::object();
    const auto template_hooks = template_json.find("hooks");
    if (template_hooks != template_json.end() && template_hooks->is_object()) {
        crow_hooks = *template_hooks;
    }
    const std::string fresh = dump_json(template_json);

    if (!platform::file_exists(target)) {
        std::string error;
        if (!platform::atomic_write_text(target, fresh, &error)) {
            fail("cannot write " + utf8(target) + ": " + error);
        }
        state.line("  created   " + utf8(target) + " (hooks)");
        return;
    }
    std::string raw;
    std::string read_error;
    if (!platform::read_file(target, raw, &read_error)) {
        fail("cannot read " + utf8(target) + ": " + read_error);
    }
    // The oracle compares its rebuilt JSON against read_text() (universal
    // newlines), so normalize before the equality check as well.
    raw = normalize_newlines(std::move(raw));
    json loaded;
    bool valid = is_valid_utf8(raw) && !has_utf8_bom(raw);
    if (valid) {
        try {
            loaded = json::parse(raw);
        } catch (const std::exception&) {
            valid = false;
        }
    }
    if (!valid || !loaded.is_object()) {
        // Invalid UTF-8/JSON and a non-object top level share the oracle's
        // single WARN + backup + template-rewrite path.
        state.line("  WARN      " + utf8(target) +
                   " is not a JSON object; it was backed up and rewritten from "
                   "the adapter template. Content that is not valid JSON could "
                   "not be merged.");
        backup_file(target, state.log);
        std::string error;
        if (!platform::atomic_write_text(target, fresh, &error)) {
            fail("cannot write " + utf8(target) + ": " + error);
        }
        state.line("  updated   " + utf8(target) + " (template rewritten)");
        return;
    }

    json merged = std::move(loaded);
    json hooks = json::object();
    const auto merged_hooks = merged.find("hooks");
    if (merged_hooks != merged.end()) {
        if (merged_hooks->is_object()) {
            hooks = *merged_hooks;
        } else if (!merged_hooks->is_null()) {
            state.line("  WARN      " + utf8(target) +
                       ": \"hooks\" is not an object; replacing it");
        }
    }
    for (auto it = crow_hooks.begin(); it != crow_hooks.end(); ++it) {
        const std::string event = it.key();
        json current = json::array();
        const auto found = hooks.find(event);
        if (found != hooks.end() && !found->is_null()) {
            if (found->is_array()) {
                current = *found;
            } else {
                state.line("  WARN      " + utf8(target) + ": hooks." + event +
                           " is not an array; replacing it");
            }
        }
        json out = json::array();
        bool placed = false;
        for (const json& item : current) {
            if (is_crow_hook_entry(item)) {
                if (!placed) {
                    // The first Crow slot keeps its position in the list.
                    for (const json& entry : it.value()) {
                        out.push_back(entry);
                    }
                    placed = true;
                }
            } else {
                out.push_back(item);
            }
        }
        if (!placed) {
            for (const json& entry : it.value()) {
                out.push_back(entry);
            }
        }
        hooks[event] = std::move(out);
    }
    merged["hooks"] = std::move(hooks);
    for (auto it = template_json.begin(); it != template_json.end(); ++it) {
        // e.g. "version", only when the user's file does not carry it yet
        if (!merged.contains(it.key())) {
            merged[it.key()] = it.value();
        }
    }
    const std::string updated = dump_json(merged);
    if (updated == raw) {
        state.line("  unchanged " + utf8(target));
        return;
    }
    backup_file(target, state.log);
    std::string error;
    if (!platform::atomic_write_text(target, updated, &error)) {
        fail("cannot write " + utf8(target) + ": " + error);
    }
    state.line("  updated   " + utf8(target) + " (hooks merged)");
}

}  // namespace

// ---------------------------------------------------------------------------
// Public helpers
// ---------------------------------------------------------------------------

std::string binary_file_name() {
#ifdef _WIN32
    return "crow.exe";
#else
    return "crow";
#endif
}

std::vector<std::string> default_tools() {
    std::vector<std::string> tools;
    tools.reserve(8);
    for (const std::string_view tool : kTools) {
        tools.emplace_back(tool);
    }
    return tools;
}

bool is_known_tool(std::string_view tool) {
    for (const std::string_view known : kTools) {
        if (known == tool) {
            return true;
        }
    }
    return false;
}

bool is_crow_hook_command(std::string_view command) {
    // Legacy Python-era spelling, recognized verbatim like the oracle's
    // CROW_HOOK_MARKER = "crow_cli.py".
    if (command.find(kHookMarkerLegacy) != std::string_view::npos) {
        return true;
    }
    // Native spelling: a whole path segment `crow` or `crow.exe`, optionally
    // quoted, followed by whitespace and the `hook` subcommand as a whole
    // word. `crow-metrics`, `crowbar`, `mycrow`, `crow.exe.bak` and
    // `crow_cli.py` (already handled above) never match, so a foreign command
    // cannot be swallowed by the merge.
    size_t pos = 0;
    while ((pos = command.find("crow", pos)) != std::string_view::npos) {
        bool boundary_before = pos == 0;
        if (!boundary_before) {
            const char prev = command[pos - 1];
            boundary_before = prev == ' ' || prev == '\t' || prev == '/' ||
                              prev == '\\' || prev == '"' || prev == '\'';
        }
        size_t after = pos + 4;
        if (command.compare(after, 4, ".exe") == 0) {
            after += 4;
        }
        if (after < command.size() &&
            (command[after] == '"' || command[after] == '\'')) {
            ++after;
        }
        // `hook` follows after at least one space or tab; skip the run of
        // whitespace before matching the subcommand word itself.
        if (boundary_before && after < command.size() &&
            (command[after] == ' ' || command[after] == '\t')) {
            size_t hook_at = after;
            while (hook_at < command.size() &&
                   (command[hook_at] == ' ' || command[hook_at] == '\t')) {
                ++hook_at;
            }
            if (command.compare(hook_at, 4, "hook") == 0) {
                const size_t word = hook_at + 4;
                const bool word_end =
                    word >= command.size() || command[word] == ' ' ||
                    command[word] == '\t' || command[word] == '"' ||
                    command[word] == '\'' || command[word] == '|' ||
                    command[word] == ';';
                if (word_end) {
                    return true;
                }
            }
        }
        ++pos;
    }
    return false;
}

std::string rewrite_template_tokens(std::string text, std::string_view home_utf8,
                                    std::string_view bin_utf8, bool escape) {
    // 1. Legacy CLI invocations (both path families the adapters use).
    replace_all(text, "python <CROW_HOME>/bin/crow_cli.py", "<CROW_BIN>");
    replace_all(text, "python <CROW_HOME>/core/crow_cli.py", "<CROW_BIN>");
    // 2. Legacy MCP spawn, only inside payloads that actually mention the
    //    stdio server, so prose that merely documents it is untouched.
    if (text.find("crow_mcp_stdio") != std::string::npos) {
        replace_all(text, "\"args\": [\"<CROW_HOME>/bin/crow_mcp_stdio.py\"]",
                    "\"args\": [\"serve-stdio\"]");
        replace_all(text, "\"args\": [\"<CROW_HOME>/core/crow_mcp_stdio.py\"]",
                    "\"args\": [\"serve-stdio\"]");
        replace_all(text, "\"command\": \"python\"", "\"command\": \"<CROW_BIN>\"");
    }
    // 3./4. Token substitution, context-aware (R3-C2/R3-S2):
    //   * escape=false payloads (markdown/prose) keep the oracle behavior:
    //     the raw path, unescaped;
    //   * escape=true payloads (double-quoted JSON/TOML/.cmd strings) get the
    //     full string escaping, and a token followed by whitespace is a hook
    //     COMMAND: it is additionally wrapped in shell quotes so the host
    //     shell parses the (possibly spaced) path as one token. A token that
    //     ends the string (mcp.json "command") stays a plain argv value and
    //     must NOT pick up shell quotes. Command paths whose characters the
    //     quoting cannot make safe fail closed via command_path_unquotable().
    auto substitute_token = [&](std::string_view token, std::string_view raw_path) {
        size_t pos = 0;
        while ((pos = text.find(token, pos)) != std::string::npos) {
            const size_t after = pos + token.size();
            const bool command =
                after < text.size() && (text[after] == ' ' || text[after] == '\t');
            std::string replacement(raw_path);
            if (escape) {
                if (command) {
                    if (command_path_unquotable(raw_path)) {
                        fail("refusing to deploy a command whose path cannot be "
                             "quoted safely (quote or control character): " +
                             std::string(raw_path));
                    }
                    replacement = escape_string_value(quote_command_path(raw_path));
                } else {
                    replacement = escape_string_value(raw_path);
                }
            }
            text.replace(pos, token.size(), replacement);
            pos += replacement.size();
        }
    };
    substitute_token("<CROW_HOME>", home_utf8);
    substitute_token("<CROW_BIN>", bin_utf8);
    return text;
}

// ===========================================================================
// Part 2: deployers, binary/model installation, migration, rendering
// ===========================================================================

namespace {

// ---------------------------------------------------------------------------
// Next-steps guidance (oracle NEXT_STEPS / COMMON_NEXT_STEPS, :591-612)
// ---------------------------------------------------------------------------

std::string join_comma(const std::vector<std::string>& items) {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            out += ", ";
        }
        out += items[i];
    }
    return out;
}

std::vector<std::string> next_steps_for(std::string_view tool) {
    if (tool == "generic") {
        return {"Copy adapters/generic/AGENTS.md to your project root (or paste "
                "into your global agent config). No restart needed."};
    }
    if (tool == "antigravity") {
        return {"Validate: agy plugin validate "
                "~/.gemini/config/plugins/crow-memory --strict",
                "Restart Antigravity to activate the hooks."};
    }
    if (tool == "kimi-code") {
        return {"Restart Kimi Code; hooks and the stdio MCP server load at startup.",
                "If the old v1 crow_memory HTTP(:9021)/SSE(:9020) entry is still "
                "in mcp.json, remove it (the installer replaced it with stdio)."};
    }
    if (tool == "claude-code") {
        return {"Restart Claude Code; the plugin loads from "
                "~/.claude/plugins/crow-memory."};
    }
    if (tool == "cursor") {
        return {"Restart Cursor; it reads ~/.cursor/hooks.json and ~/.cursor/mcp.json."};
    }
    if (tool == "cline") {
        return {"Restart your IDE so Cline reloads ~/.clinerules and MCP settings."};
    }
    if (tool == "codex") {
        return {"Codex reads ~/.codex/AGENTS.md automatically on next run."};
    }
    if (tool == "zoo-code") {
        return {"Zoo Code reads AGENTS.md; copy it into a project root for "
                "per-project memory."};
    }
    return {};
}

const std::vector<std::string>& common_next_steps() {
    static const std::vector<std::string> steps = {
        "If Crow Memory v1.5 autostart is still registered (Task Scheduler "
        "'CrowMemoryAuto' or start_crow_sse.bat), disable it: v2 needs no server, "
        "port, or scheduler."};
    return steps;
}

// ---------------------------------------------------------------------------
// Per-tool deployers (all best effort; an exception becomes a FAILED line
// and the remaining tools keep deploying)
// ---------------------------------------------------------------------------

void deploy_generic(State& state) {
    const fs::path agents = state.adapters.empty()
                                ? fs::path("adapters/generic/AGENTS.md")
                                : state.adapters / "generic" / "AGENTS.md";
    state.line("generic   no auto-deploy location; copy " + utf8(agents) +
               " into your project root or paste its rules into your global agent "
               "instructions.");
}

void deploy_antigravity(State& state) {
    const fs::path destination = state.deploy / ".gemini" / "config" / "plugins" /
                                 "crow-memory";
    state.line("antigravity -> " + utf8(destination));
    deploy_tree(adapters_sub(state, "antigravity"), destination, state);
    const fs::path legacy = state.deploy / ".gemini" / "config" / "plugins" /
                            "crow_memory";
    std::error_code ec;
    if (fs::is_directory(legacy, ec)) {
        std::error_code eq;
        const bool same_target = fs::equivalent(legacy, destination, eq) && !eq;
        if (!same_target) {
            state.line("  NOTE      legacy plugin dir " + utf8(legacy) +
                       " still exists; remove it so Antigravity does not load two "
                       "copies of Crow Memory.");
        }
    }
}

void deploy_kimi_code(State& state) {
    const fs::path kdir = state.deploy / ".kimi-code";
    state.line("kimi-code   -> " + utf8(kdir));
    merge_mcp_server(state, kdir / "mcp.json",
                     adapters_sub(state, "kimi-code/mcp.json.snippet"));
    const std::string body = rewrite_template_tokens(
        read_required(state, adapters_sub(state, "kimi-code/hooks.toml.snippet")),
        state.home_utf8, state.bin_utf8, true);
    upsert_marked_block(state, kdir / "config.toml", body, kTomlMarkBegin,
                        kTomlMarkEnd);
    deploy_tree(adapters_sub(state, "kimi-code/skills"), kdir / "skills", state);
}

void deploy_claude_code(State& state) {
    const fs::path destination = state.deploy / ".claude" / "plugins" / "crow-memory";
    state.line("claude-code -> " + utf8(destination));
    deploy_tree(adapters_sub(state, "claude-code"), destination, state);
}

void deploy_cursor(State& state) {
    const fs::path cdir = state.deploy / ".cursor";
    state.line("cursor      -> " + utf8(cdir));
    merge_cursor_hooks(state, cdir / "hooks.json",
                       adapters_sub(state, "cursor/hooks.json"));
    merge_mcp_server(state, cdir / "mcp.json", adapters_sub(state, "cursor/mcp.json"));
    deploy_tree(adapters_sub(state, "cursor/rules"), cdir / "rules", state);
}

void deploy_cline(State& state) {
    state.line("cline       -> ~/.clinerules (rules) + manual MCP step");
    const std::string body = rewrite_template_tokens(
        read_required(state, adapters_sub(state, "cline/crow-memory.md")), state.home_utf8,
        state.bin_utf8, false);
    upsert_marked_block(state, state.deploy / ".clinerules", body, kMdMarkBegin,
                        kMdMarkEnd);
    const fs::path cline_mcp = state.deploy / ".cline" / "mcp_settings.json";
    if (platform::file_exists(cline_mcp)) {
        merge_mcp_server(state, cline_mcp,
                         adapters_sub(state, "cline/mcp.json.snippet"));
    } else {
        state.line("  SKIP      " + utf8(cline_mcp) +
                   " not found; add the crow-memory server from "
                   "adapters/cline/mcp.json.snippet via the Cline MCP settings UI "
                   "(rewriting <CROW_HOME> first).");
    }
}

// codex and zoo-code share the marked-block AGENTS.md deploy; the payload is
// always adapters/generic/AGENTS.md (oracle _deploy_agents_md :559-565).
void deploy_agents_md(State& state, std::string_view sub) {
    const fs::path target =
        state.deploy / platform::path_from_utf8(std::string(sub)) / "AGENTS.md";
    const std::string body = rewrite_template_tokens(
        read_required(state, adapters_sub(state, "generic/AGENTS.md")), state.home_utf8,
        state.bin_utf8, false);
    upsert_marked_block(state, target, body, kMdMarkBegin, kMdMarkEnd);
}

void deploy_codex(State& state) {
    state.line("codex       -> ~/.codex/AGENTS.md (marked block; existing rules are "
               "preserved)");
    deploy_agents_md(state, ".codex");
}

void deploy_zoo_code(State& state) {
    state.line("zoo-code    -> ~/.zoo/AGENTS.md (marked block; existing rules are "
               "preserved). Copy to a project root for per-project memory");
    deploy_agents_md(state, ".zoo");
}

using Deployer = void (*)(State&);

Deployer find_deployer(std::string_view tool) {
    if (tool == "generic") return &deploy_generic;
    if (tool == "antigravity") return &deploy_antigravity;
    if (tool == "kimi-code") return &deploy_kimi_code;
    if (tool == "claude-code") return &deploy_claude_code;
    if (tool == "cursor") return &deploy_cursor;
    if (tool == "cline") return &deploy_cline;
    if (tool == "codex") return &deploy_codex;
    if (tool == "zoo-code") return &deploy_zoo_code;
    return nullptr;
}

// ---------------------------------------------------------------------------
// Binary and model installation (native additions, never fatal)
// ---------------------------------------------------------------------------

void install_binary(State& state) {
    platform::create_directories(state.home / "bin");
    if (state.exe_path.empty()) {
        state.line("  SKIP      binary source unknown (argv[0] was not provided); "
                   "keeping any installed binary");
        return;
    }
    if (!platform::file_exists(state.exe_path)) {
        state.line("  SKIP      binary source not found: " + utf8(state.exe_path));
        return;
    }
    const fs::path target = state.bin_target;
    if (platform::file_exists(target)) {
        std::error_code eq;
        bool same = fs::equivalent(state.exe_path, target, eq);
        if (!same) {
            std::error_code canon_ec;
            const fs::path canon_target = fs::weakly_canonical(target, canon_ec);
            same = !canon_ec && canon_target == state.exe_path;
        }
        if (same) {
            // Re-install from the installed binary: nothing to copy.
            state.line("  unchanged " + utf8(target));
            return;
        }
        std::string source_sha;
        std::string error;
        if (!platform::sha256_file_hex(state.exe_path, source_sha, &error)) {
            fail("cannot hash " + utf8(state.exe_path) + ": " + error);
        }
        std::string target_sha;
        if (platform::sha256_file_hex(target, target_sha, &error) &&
            target_sha == source_sha) {
            state.line("  unchanged " + utf8(target));
            return;
        }
        // A differing installed binary is backed up first (oracle backup rule).
        backup_file(target, state.log);
        atomic_copy_file(state.exe_path, target, /*want_exec=*/true);
        state.line("  updated   " + utf8(target));
        return;
    }
    atomic_copy_file(state.exe_path, target, /*want_exec=*/true);
    state.line("  created   " + utf8(target));
}

// Pinned SHA-256 digests of the vendored model artifacts (implementation-plan
// round-1 addendum plus the T4 blink artifact and the T5-C compiled vocabulary
// indexes; verified against models/ at report time). Keys are paths relative to
// <repo>/models/. A source that does
// not match its pin is NOT copied: install-time corruption fails closed
// instead of overwriting a good installed file.
constexpr std::pair<std::string_view, std::string_view> kPinnedModelSha256[] = {
    {"potion-base-8M/model.safetensors",
     "f65d0f325faadc1e121c319e2faa41170d3fa07d8c89abd48ca5358d9a223de2"},
    {"potion-base-8M/vocab.txt",
     "1394523a67ddd404a825428018c0582a6998bcfa044ecbcbf1f4d71adb94c61c"},
    {"potion-base-8M/config.json",
     "2a6ac0e9aaa356a68a5688070db78fc3a464fefe85d2f06a1905ce3718687553"},
    // The potion LICENSE ships with the artifact on purpose (R4-S9): it is
    // pinned like every other model file instead of riding along unpinned.
    {"potion-base-8M/LICENSE-MIT.txt",
     "1151fa173e75b46c11722837d69bc4a93a05bb5ff03e702f786cc1a1a646043a"},
    {"blink-multilingual-64M/model.safetensors",
     "e5709f744dde2ccdff6799e608308765cb55f7ca9287f33f38bfe2d4a965b3d0"},
    {"blink-multilingual-64M/vocab.txt",
     "327f3e0264c9922ce2bec56b250e5b5eaee5b66c4da878d984e203d39f570e40"},
    {"blink-multilingual-64M/vocab.index",
     "fd0d77204a61e230f2fc76c6e91ccafebb4ca979735f1b8a3d6e78d89d830596"},
    {"blink-multilingual-64M/added_tokens.txt",
     "54edb1651568cbf8c0546545a9ad43012411cce5acbcb79d0788b2fb7aebaf5c"},
    {"blink-multilingual-64M/added_tokens.index",
     "bd61f4852358598b79689346dbc755f50857333839436a29790ae06eb14c4a01"},
    {"blink-multilingual-64M/config.json",
     "c2b251ff9512d3ab9245089d3cef7e02b676b4116ff65cecf91a998a64a905ed"},
    {"blink-multilingual-64M/blink_manifest.json",
     "19d90a6a5bbaee94aa1770bcdaf176f0306bf41ff082cba9c2c2be57663be937"},
};

std::optional<std::string_view> pinned_model_sha(std::string_view name) {
    for (const auto& [pinned_name, sha] : kPinnedModelSha256) {
        if (pinned_name == name) {
            return sha;
        }
    }
    return std::nullopt;
}

void install_models(State& state) {
    const fs::path models_dst = state.home / "models";

    // Both model tiers install independently: a checkout that carries only
    // potion (or only blink) still installs what it has, and a missing tier
    // never blocks the other.
    std::vector<fs::path> sources;
    if (!state.models_src.empty() && platform::file_exists(state.models_src)) {
        sources.push_back(state.models_src);
    } else if (platform::file_exists(models_dst)) {
        state.line("  SKIP      model source not found; keeping the installed "
                   "models");
    } else {
        state.line("  SKIP      model source not found: models/potion-base-8M");
    }
    if (!state.blink_src.empty() && platform::file_exists(state.blink_src)) {
        sources.push_back(state.blink_src);
    } else {
        state.line("  SKIP      model source not found: models/"
                   "blink-multilingual-64M");
    }
    if (sources.empty()) {
        return;
    }
    platform::create_directories(models_dst);

    // One manifest entry per file actually present under <repo>/models,
    // sorted by name: no timestamps, so a re-run writes byte-identical
    // manifest bytes (tier1.install.layout_and_idempotence pins that).
    std::vector<std::pair<std::string, fs::path>> files;
    std::error_code ec;
    for (const fs::path& source_root : sources) {
        fs::recursive_directory_iterator it(source_root, ec);
        if (ec) {
            fail("cannot list " + utf8(source_root) + ": " + ec.message());
        }
        const fs::recursive_directory_iterator end;
        for (; it != end; it.increment(ec)) {
            if (ec) {
                fail("cannot list " + utf8(source_root) + ": " + ec.message());
            }
            const fs::path entry = it->path();
            std::error_code link_ec;
            // R4-S4: symlinked model entries are skipped outright; the
            // iterator never follows them out of the model tree.
            if (it->is_symlink(link_ec)) {
                state.line("  WARN      symlinked model entry skipped: " +
                           utf8(entry));
                continue;
            }
            std::error_code type_ec;
            if (it->is_directory(type_ec) || !it->is_regular_file(type_ec)) {
                continue;
            }
            std::error_code rel_ec;
            fs::path relative =
                fs::relative(entry, source_root.parent_path(), rel_ec);
            if (rel_ec || relative.empty()) {
                fail("cannot relativize " + utf8(entry));
            }
            if (relative_path_escapes(relative)) {
                state.line("  WARN      model entry escapes the model root; "
                           "skipped: " +
                           utf8(entry));
                continue;
            }
            std::string name = utf8(relative);
            std::replace(name.begin(), name.end(), '\\', '/');
            // R4-S9: every shipped model file is pinned. An unknown sidecar
            // is excluded with a WARN rather than copied unpinned.
            if (!pinned_model_sha(name).has_value()) {
                state.line("  WARN      " + name +
                           " is not in the model pin table; excluded as an "
                           "unknown sidecar");
                continue;
            }
            files.emplace_back(std::move(name), entry);
        }
    }
    std::sort(files.begin(), files.end(),
              [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
    if (files.empty()) {
        state.line("  SKIP      model source directory is empty: " +
                   utf8(state.models_src));
        return;
    }

    json manifest;
    manifest["version"] = 1;
    manifest["files"] = json::array();
    for (const auto& [name, source] : files) {
        std::string source_sha;
        std::string error;
        if (!platform::sha256_file_hex(source, source_sha, &error)) {
            fail("cannot hash " + utf8(source) + ": " + error);
        }
        const std::optional<std::string_view> pin = pinned_model_sha(name);
        const bool source_ok = !pin.has_value() || *pin == source_sha;
        const fs::path target = models_dst / platform::path_from_utf8(name);
        if (!source_ok) {
            state.line("  WARN      " + name + " SHA-256 mismatch: expected " +
                       std::string(*pin) + ", got " + source_sha +
                       "; keeping the installed copy");
            if (!platform::file_exists(target)) {
                continue;  // fail closed: a corrupt source installs nothing
            }
        } else if (platform::file_exists(target)) {
            std::string target_sha;
            if (platform::sha256_file_hex(target, target_sha, &error) &&
                target_sha == source_sha) {
                state.line("  unchanged " + utf8(target));
            } else {
                backup_file(target, state.log);
                atomic_copy_file(source, target, /*want_exec=*/false);
                state.line("  updated   " + utf8(target));
            }
        } else {
            platform::create_directories(target.parent_path());
            atomic_copy_file(source, target, /*want_exec=*/false);
            state.line("  created   " + utf8(target));
        }
        std::string installed_sha;
        if (!platform::sha256_file_hex(target, installed_sha, &error)) {
            fail("cannot hash " + utf8(target) + ": " + error);
        }
        std::error_code size_ec;
        const auto bytes = fs::file_size(target, size_ec);
        json entry;
        entry["name"] = name;
        entry["bytes"] =
            size_ec ? std::uint64_t{0} : static_cast<std::uint64_t>(bytes);
        entry["sha256"] = installed_sha;
        if (pin.has_value()) {
            entry["expected_sha256"] = std::string(*pin);
            entry["verified"] = installed_sha == *pin;
        }
        manifest["files"].push_back(std::move(entry));
    }
    const fs::path manifest_path = models_dst / "manifest.json";
    const WriteStatus status =
        write_text_deploy(manifest_path, dump_json(manifest), state.log);
    state.line("  " + padded_status(status) + " " + utf8(manifest_path));
}

// ---------------------------------------------------------------------------
// Migration (D5 resolution chain, always best effort)
// ---------------------------------------------------------------------------

void run_migration(State& state) {
    if (state.opts.no_migrate) {
        state.line("migrate: skipped (--no-migrate)");
        return;
    }
    std::optional<fs::path> source;
    bool explicit_missing = false;
    fs::path explicit_path;
    if (state.opts.src_json.has_value()) {
        explicit_path = expand_and_resolve(*state.opts.src_json);
        if (platform::file_exists(explicit_path)) {
            source = explicit_path;
        } else {
            explicit_missing = true;
        }
    }
    if (!source.has_value() && !explicit_missing) {
        std::vector<fs::path> candidates;
        const std::string env = platform::getenv_string("CROW_SRC_JSON");
        if (!env.empty()) {
            candidates.push_back(
                expand_and_resolve(platform::path_from_utf8(env)));
        }
        if (!state.exe_dir.empty()) {
            candidates.push_back(state.exe_dir.parent_path() / "memory" /
                                 "value_bank.json");
            candidates.push_back(state.exe_dir / "memory" / "value_bank.json");
            const fs::path anchor =
                find_upward(state.exe_dir, "memory/value_bank.json");
            if (!anchor.empty()) {
                candidates.push_back(anchor / "memory" / "value_bank.json");
            }
        }
        candidates.push_back(state.home / "value_bank.json");
        for (const fs::path& candidate : candidates) {
            if (platform::file_exists(candidate)) {
                source = candidate;
                break;
            }
        }
    }
    if (explicit_missing) {
        state.line("migrate   SKIP (source " + utf8(explicit_path) + " not found)");
        return;
    }
    if (!source.has_value()) {
        state.line("migrate   {\"migrated\":false,\"reason\":\"src_missing\"}");
        return;
    }
    db::MigrateOptions options;
    options.src_json = *source;
    options.home = state.home;
    options.apply = true;
    options.force_migrate = state.opts.force_migrate;
    if (!state.prompt_src.empty()) {
        options.src_prompt = state.prompt_src;
    }
    try {
        const json report = db::migrate(options);
        state.line("migrate   " + report.dump());
    } catch (const std::exception& e) {
        // Oracle: every migration failure is non-fatal (install_plugin.py:483-484).
        state.line(std::string("migrate   FAILED (non-fatal): \"") + e.what() + "\"");
    }
}

// ---------------------------------------------------------------------------
// Resolution and rendering
// ---------------------------------------------------------------------------

void resolve_state(const InstallOptions& options, State& state) {
    state.opts = options;

    const fs::path home =
        options.home.has_value() ? expand_and_resolve(*options.home)
                                 : expand_and_resolve(platform::crow_home());
    if (home.empty()) {
        fail("cannot resolve the data home directory");
    }
    state.home = home;
    state.home_utf8 = utf8(home);

    fs::path deploy;
    if (options.deploy_home.has_value()) {
        deploy = expand_and_resolve(*options.deploy_home);
    } else {
        const std::string env = platform::getenv_string("CROW_DEPLOY_HOME");
        if (!env.empty()) {
            deploy = expand_and_resolve(platform::path_from_utf8(env));
        } else {
            // Oracle deploy_root(): Path.home() without a resolve() call.
            deploy = platform::home_directory();
        }
    }
    if (deploy.empty()) {
        fail("cannot resolve the adapter deploy root");
    }
    state.deploy = deploy;

    if (!options.executable.empty()) {
        state.exe_path = finalize_path(options.executable);
    }
    state.exe_dir = state.exe_path.empty() ? finalize_path(fs::current_path())
                                           : state.exe_path.parent_path();

    // Payload discovery (R4-S1): every anchor must carry strong repository
    // identity (CHANGELOG.md next to adapters/) and must not BE the data home
    // or deploy root. A planted tree in the home/deploy directory is an
    // untrusted payload source: it is refused with a WARN and every consumer
    // falls back to SKIP, so a binary copied into ~/bin can never deploy
    // ~/adapters into editor configs.
    auto trusted_anchor = [&](const fs::path& anchor) {
        if (anchor.empty()) {
            return false;
        }
        if (anchor == state.home || anchor == state.deploy) {
            state.line("WARN      refusing untrusted payload source " +
                       utf8(anchor) +
                       ": it is the data home/deploy root, not a repository "
                       "checkout");
            return false;
        }
        return true;
    };

    const fs::path repo_anchor =
        find_identity_root(state.exe_dir, "adapters/generic/AGENTS.md");
    if (trusted_anchor(repo_anchor)) {
        state.repo_root = repo_anchor;
        state.adapters = repo_anchor / "adapters";
    }
    const fs::path models_anchor =
        find_identity_root(state.exe_dir, "models/potion-base-8M");
    if (trusted_anchor(models_anchor)) {
        state.models_src = models_anchor / "models" / "potion-base-8M";
    }
    // The blink tier is discovered on its own probe so a checkout that ships
    // only the multilingual artifact (or only potion) still installs what it
    // carries.
    const fs::path blink_anchor = find_identity_root(
        state.exe_dir, "models/blink-multilingual-64M/blink_manifest.json");
    if (trusted_anchor(blink_anchor)) {
        state.blink_src = blink_anchor / "models" / "blink-multilingual-64M";
    }
    // R5-S1: the prompt seed is taken ONLY from the repository anchor
    // authenticated above (strong repository identity plus the adapter pin
    // checks), never from an independent upward search of its own. A planted
    // memory/system_prompt.md in any other ancestor is not a prompt source:
    // the seed lands byte-identically in <home>/system_prompt.md, a permanent
    // instruction file, so its bytes must come from the same checkout the
    // adapter payloads were authenticated against. A symlinked prompt source
    // (or a symlinked memory/ directory) is refused outright with a WARN so
    // the seed can never reach bytes outside the authenticated tree; a
    // missing prompt file keeps the old quiet no-seed behavior.
    if (!state.repo_root.empty()) {
        const fs::path prompt =
            state.repo_root / "memory" / "system_prompt.md";
        std::error_code link_ec;
        if (fs::is_symlink(prompt, link_ec) ||
            fs::is_symlink(prompt.parent_path(), link_ec)) {
            state.line("WARN      refusing symlinked prompt source " +
                       utf8(prompt));
        } else if (platform::file_exists(prompt)) {
            state.prompt_src = prompt;
        }
    }

    state.bin_target =
        state.home / "bin" / platform::path_from_utf8(binary_file_name());
    state.bin_utf8 = utf8(state.bin_target);
}

std::string render_banner(const State& state) {
    std::string out;
    out += "Crow Memory v" CROW_VERSION " installer\n";
    out += "  repo   : ";
    out += state.repo_root.empty() ? std::string("(unknown)") : utf8(state.repo_root);
    out += "\n";
    out += "  home   : " + state.home_utf8 + "\n";
    out += "  deploy : " + utf8(state.deploy) + "\n";
    out += "  tools  : " + join_comma(state.opts.tools) + "\n";
    return out;
}

std::string render_report(const State& state) {
    std::string out;
    for (const std::string& line : state.log) {
        out += "  " + line + "\n";
    }
    if (!state.failed.empty()) {
        const std::size_t ok = state.opts.tools.size() - state.failed.size();
        out += "\nPartial install: " + std::to_string(ok) + "/" +
               std::to_string(state.opts.tools.size()) +
               " deploy targets ok; failed: " + join_comma(state.failed) +
               " (see FAILED lines above). Everything else was deployed.\n";
    }
    out += "\nNext steps:\n";
    for (const std::string& tool : state.opts.tools) {
        for (const std::string& step : next_steps_for(tool)) {
            out += "  [" + tool + "] " + step + "\n";
        }
    }
    for (const std::string& step : common_next_steps()) {
        out += "  [all] " + step + "\n";
    }
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------

bool parse_install_args(const std::vector<std::string>& args, InstallOptions& out,
                        std::string& error) {
    out = InstallOptions{};
    error.clear();
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        auto require_value = [&](std::string_view option) -> const std::string* {
            if (i + 1 >= args.size()) {
                error = "option " + std::string(option) + " requires a value";
                return nullptr;
            }
            ++i;
            return &args[i];
        };
        if (arg == "--help" || arg == "-h") {
            out.help = true;
            return true;
        }
        if (arg == "--no-migrate") {
            out.no_migrate = true;
            continue;
        }
        if (arg == "--force-migrate") {
            out.force_migrate = true;
            continue;
        }
        if (arg == "--tools") {
            const std::string* value = require_value("--tools");
            if (value == nullptr) {
                return false;
            }
            const std::string raw = lower_ascii(trim_ascii(*value));
            std::vector<std::string> tools;
            if (raw == "all") {
                tools = default_tools();
            } else {
                size_t start = 0;
                while (start <= raw.size()) {
                    const size_t comma = raw.find(',', start);
                    const std::string segment =
                        trim_ascii(raw.substr(start, comma == std::string::npos
                                                          ? std::string::npos
                                                          : comma - start));
                    if (!segment.empty()) {
                        tools.push_back(segment);
                    }
                    if (comma == std::string::npos) {
                        break;
                    }
                    start = comma + 1;
                }
            }
            std::vector<std::string> unknown;
            for (const std::string& tool : tools) {
                if (!is_known_tool(tool)) {
                    unknown.push_back(tool);
                }
            }
            if (!unknown.empty()) {
                error = "unknown tool(s): " + join_comma(unknown) +
                        " (choose from: all, " + join_comma(default_tools()) + ")";
                return false;
            }
            out.tools = std::move(tools);
            continue;
        }
        if (arg == "--home") {
            const std::string* value = require_value("--home");
            if (value == nullptr) {
                return false;
            }
            out.home = platform::path_from_utf8(*value);
            continue;
        }
        if (arg == "--deploy-home") {
            const std::string* value = require_value("--deploy-home");
            if (value == nullptr) {
                return false;
            }
            out.deploy_home = platform::path_from_utf8(*value);
            continue;
        }
        if (arg == "--src-json") {
            const std::string* value = require_value("--src-json");
            if (value == nullptr) {
                return false;
            }
            out.src_json = platform::path_from_utf8(*value);
            continue;
        }
        error = "unrecognized argument: " + arg;
        return false;
    }
    return true;
}

std::string install_usage() {
    std::string text;
    text += "Crow Memory v" CROW_VERSION
            " plugin installer (native, idempotent, non-destructive).\n"
            "\n"
            "Usage:\n"
            "  crow install [options]\n"
            "\n"
            "Options:\n"
            "  --tools <list>        comma-separated tool list or 'all' "
            "(default: all)\n"
            "  --home <path>         data home (default: env CROW_HOME or "
            "~/.crow-memory)\n"
            "  --deploy-home <path>  adapter deploy root (default: env "
            "CROW_DEPLOY_HOME or the user home)\n"
            "  --no-migrate          skip v1 -> v2 memory migration\n"
            "  --force-migrate       re-apply the v1 migration even when "
            "<home>/.migrated_v1.json\n"
            "                        matches the source bank (default: skip, so a "
            "re-run cannot\n"
            "                        re-weight rows)\n"
            "  --src-json <path>     v1 value_bank.json path (default: "
            "<repo>/memory/value_bank.json)\n"
            "  -h, --help            show this help\n"
            "\n"
            "Tools: all | generic, antigravity, kimi-code, claude-code, cursor, "
            "cline, codex, zoo-code\n"
            "\n"
            "Crow Memory v" CROW_VERSION " - https://github.com/" CROW_REPO_OWNER
            "/" CROW_REPO_NAME "\n";
    return text;
}

InstallReport run_install(const InstallOptions& options) {
    InstallReport report;
    if (options.help) {
        report.output = install_usage();
        return report;
    }

    State state;
    std::string banner;
    try {
        resolve_state(options, state);
        banner = render_banner(state);
    } catch (const std::exception& e) {
        report.output = std::string("crow: install: ") + e.what() + "\n";
        return report;
    }

    try {
        install_binary(state);
    } catch (const std::exception& e) {
        state.line(std::string("binary: FAILED (non-fatal): \"") + e.what() + "\"");
    }
    try {
        install_models(state);
    } catch (const std::exception& e) {
        state.line(std::string("models: FAILED (non-fatal): \"") + e.what() + "\"");
    }

    for (const std::string& tool : state.opts.tools) {
        const Deployer deployer = find_deployer(tool);
        if (deployer == nullptr) {
            state.failed.push_back(tool);
            state.line(tool + ": FAILED (non-fatal): unknown tool");
            continue;
        }
        try {
            // Per-target guard: one broken user config must not abort the
            // remaining tools, and the install still exits 0 (oracle :670-676).
            deployer(state);
        } catch (const std::exception& e) {
            state.failed.push_back(tool);
            state.line(tool + ": FAILED (non-fatal): \"" + e.what() + "\"");
        }
    }

    try {
        run_migration(state);
    } catch (const std::exception& e) {
        state.line(std::string("migrate   FAILED (non-fatal): \"") + e.what() + "\"");
    }

    report.output = banner + render_report(state);
    report.failed_tools = state.failed;
    return report;
}

int run_install_command(const std::vector<std::string>& argv_tail,
                        const std::filesystem::path& executable, std::FILE* out,
                        std::FILE* err) {
    InstallOptions options;
    std::string error;
    if (!parse_install_args(argv_tail, options, error)) {
        if (err != nullptr) {
            const std::string message =
                "crow: install: " + error + "\nTry 'crow install --help'.\n";
            std::fputs(message.c_str(), err);
        }
        return 2;
    }
    options.executable = executable;
    const InstallReport report = run_install(options);
    if (out != nullptr) {
        std::fputs(report.output.c_str(), out);
    }
    if (!report.error.empty() && err != nullptr) {
        std::fputs(report.error.c_str(), err);
    }
    return report.exit_code;
}

}  // namespace crow::install
