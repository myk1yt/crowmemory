#include "crow_security.hpp"

// Implementation notes that the header does not carry.
//
// * Order of checks is part of the contract because the CLI prints the first
//   refusal verbatim. "unset token" is reported before "supplied token", and
//   "not inside backups" before "not a file", exactly like the oracle.
// * No Win32 or POSIX call appears outside one function below: path
//   resolution, clocks and digests all come from the platform boundary. The
//   single exception is the audit-ledger append (append_event_line): the
//   boundary has no append primitive, and standard fstream append is not
//   atomic on Windows (MSVC opens "ab" without FILE_APPEND_DATA, so
//   concurrent writers seek to the same end-of-file and overwrite each
//   other; measured 8 writers x 100 iterations lost rows every time, while
//   FILE_APPEND_DATA lost none). That one function mirrors the boundary's
//   open/write/flush/close idioms per platform, so the unit still compiles
//   and tests on both platforms with one call path above it.
// * Every failure is a return value. A hook that reaches these helpers must
//   stay fail-open, so nothing below throws past a public function.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include "platform/crow_platform.hpp"
#include "text/crow_sanitize.hpp"
#include "text/crow_text.hpp"

namespace crow::security {
namespace {

#ifdef _WIN32
// Windows resolves paths case-insensitively, so the confinement comparison
// folds ASCII case there and stays byte-exact everywhere else.
constexpr bool kCaseInsensitivePaths = true;
#else
constexpr bool kCaseInsensitivePaths = false;
#endif

constexpr std::string_view kQuarantineTagView{kQuarantineTag};
constexpr std::string_view kRedactionMarker{"[redacted]"};

bool is_separator(char value) noexcept { return value == '/' || value == '\\'; }

char ascii_lower_char(char value) noexcept {
    return (value >= 'A' && value <= 'Z') ? static_cast<char>(value - 'A' + 'a') : value;
}

std::string ascii_lower(std::string_view text) {
    std::string lowered(text);
    for (char& character : lowered) {
        character = ascii_lower_char(character);
    }
    return lowered;
}

std::string trim_ascii(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\n' ||
                           text[begin] == '\r' || text[begin] == '\v' || text[begin] == '\f')) {
        ++begin;
    }
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\n' ||
                           text[end - 1] == '\r' || text[end - 1] == '\v' ||
                           text[end - 1] == '\f')) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

// " ".join(text.split()): the audit ledger and the staged rule are one line by
// construction, so a caller cannot inject an extra ledger row or a second
// instruction through a newline.
std::string one_line(std::string_view text) { return text::flatten_whitespace(text); }

bool is_secret_field(std::string_view key) {
    const std::string lowered = ascii_lower(key);
    if (lowered == "token" || lowered == "admin_token" || lowered == "crow_admin_token" ||
        lowered == "secret") {
        return true;
    }
    constexpr std::string_view kSuffix{"_token"};
    return lowered.size() >= kSuffix.size() &&
           lowered.compare(lowered.size() - kSuffix.size(), kSuffix.size(), kSuffix) == 0;
}

// Removes trailing separators so the prefix test below compares directories and
// never falls over a "/" or "\" a caller happened to append. Filesystem roots
// ("/", "C:\") keep their separator.
std::string strip_trailing_separators(std::string text) {
    while (text.size() > 1 && is_separator(text.back())) {
        if (text.size() == 3 && text[1] == ':') {
            break;
        }
        text.pop_back();
    }
    return text;
}

// realpath semantics without the strictness: resolve what exists, normalize the
// rest lexically, anchor relative input at the working directory. Returned
// unfolded so the caller keeps the on-disk spelling.
std::string resolved_utf8(const std::filesystem::path& path) {
    std::error_code code;
    const std::filesystem::path absolute =
        path.is_absolute() ? path : std::filesystem::absolute(path, code);
    if (code) {
        return std::string();
    }
    std::filesystem::path resolved = std::filesystem::weakly_canonical(absolute, code);
    if (code) {
        resolved = absolute.lexically_normal();
    }
    return strip_trailing_separators(platform::path_to_utf8(resolved));
}

bool is_within(std::string_view root, std::string_view candidate) {
    if (root.empty() || candidate.empty()) {
        return false;
    }
    if (candidate == root) {
        return true;
    }
    if (candidate.size() <= root.size()) {
        return false;
    }
    if (candidate.compare(0, root.size(), root) != 0) {
        return false;
    }
    if (is_separator(root.back())) {
        return true;
    }
    return is_separator(candidate[root.size()]);
}

// O(1) tail probe for the audit ledger: true when an existing, non-empty
// ledger does not end in a newline. Only the last byte is inspected, so the
// probe never loads, rewrites or locks the file it guards; it exists purely so
// an append can restore row separation instead of swallowing the next event.
bool ledger_needs_newline(const std::filesystem::path& path) {
    std::error_code code;
    const std::uintmax_t size = std::filesystem::file_size(path, code);
    if (code || size == 0) {
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    in.seekg(-1, std::ios::end);
    char last = '\n';
    in.get(last);
    return !in.fail() && last != '\n';
}

// One append-mode write per event (R4-S7). The platform boundary has no
// append primitive and standard fstream append is not atomic on Windows (the
// CRT opens "ab" without FILE_APPEND_DATA and seeks to end per handle, so
// concurrent writers overwrite each other), so the two OS append primitives
// are called directly here: O_APPEND on POSIX and FILE_APPEND_DATA on
// Windows. Both force every write to the end of the file atomically, which is
// the property the ledger needs. This mirrors the boundary's
// open/write/flush/close idioms (exclusive-create 0600 on POSIX, EINTR retry
// loop, fsync / FlushFileBuffers before close). O_CREAT applies its mode only
// at creation, so a fresh ledger is owner-only and an existing ledger keeps
// whatever mode it already had.
bool append_event_line(const std::filesystem::path& path, std::string_view payload) {
#ifdef _WIN32
    const HANDLE handle =
        ::CreateFileW(path.c_str(), FILE_APPEND_DATA,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                      nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool ok = true;
    std::size_t done = 0;
    while (done < payload.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(
            payload.size() - done, static_cast<std::size_t>(1) << 20));
        DWORD written = 0;
        if (::WriteFile(handle, payload.data() + done, chunk, &written, nullptr) == 0 ||
            written == 0) {
            ok = false;
            break;
        }
        done += static_cast<std::size_t>(written);
    }
    if (ok && ::FlushFileBuffers(handle) == 0) {
        ok = false;
    }
    ::CloseHandle(handle);
    return ok;
#else
    const int handle =
        ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, static_cast<mode_t>(0600));
    if (handle < 0) {
        return false;
    }
    bool ok = true;
    std::size_t done = 0;
    while (done < payload.size()) {
        const ssize_t written = ::write(handle, payload.data() + done, payload.size() - done);
        if (written > 0) {
            done += static_cast<std::size_t>(written);
            continue;
        }
        if (written < 0 && errno == EINTR) {
            continue;
        }
        ok = false;
        break;
    }
    if (ok && ::fsync(handle) != 0) {
        ok = false;
    }
    if (::close(handle) != 0) {
        ok = false;
    }
    return ok;
#endif
}

}  // namespace

// ---------------------------------------------------------------------------
// Constant-time comparison
// ---------------------------------------------------------------------------

bool constant_time_equals(std::string_view a, std::string_view b) {
    const std::size_t a_size = a.size();
    const std::size_t b_size = b.size();
    const std::size_t longest = a_size > b_size ? a_size : b_size;
    // volatile keeps the accumulator in memory: the optimizer cannot turn the
    // fixed-count loop into an early-exit memcmp, so the running time depends
    // only on the longer length, never on where the first difference is.
    volatile unsigned char accumulator = (a_size == b_size) ? 0u : 1u;
    for (std::size_t index = 0; index < longest; ++index) {
        const unsigned char left =
            index < a_size ? static_cast<unsigned char>(a[index]) : static_cast<unsigned char>(0);
        const unsigned char right =
            index < b_size ? static_cast<unsigned char>(b[index]) : static_cast<unsigned char>(0);
        accumulator = static_cast<unsigned char>(accumulator | static_cast<unsigned char>(left ^ right));
    }
    return accumulator == 0u;
}

// ---------------------------------------------------------------------------
// Admin token gate
// ---------------------------------------------------------------------------

std::optional<std::string_view> token_argument(const std::optional<std::string>& token) {
    if (!token.has_value()) {
        return std::nullopt;
    }
    return std::string_view(*token);
}

TokenGate require_admin_token(std::string_view action, std::optional<std::string_view> supplied_token) {
    TokenGate gate;
    const std::string expected = platform::getenv_string(kAdminTokenEnv);

    // Fail closed: no variable, or a blank one, gates the action. "Unset" never
    // means "open". Scope: the MCP/CLI tool path only; a shell-capable agent
    // can read the environment (R3-X1 design limitation), so this gate is a
    // workflow control, not a sandbox.
    if (trim_ascii(expected).empty()) {
        gate.error = std::string(action) + " is gated: set the " + kAdminTokenEnv +
                     " environment variable, then pass its value as args['token']";
        return gate;
    }

    bool matches = false;
    if (supplied_token.has_value() && !supplied_token->empty()) {
        // Hash both sides before comparing. The comparison then always runs
        // over two 64-character hex digests, so neither the length of the
        // secret nor a shared prefix is measurable from the outside.
        const std::string supplied_digest = platform::sha256_hex(*supplied_token);
        const std::string expected_digest = platform::sha256_hex(expected);
        matches = constant_time_equals(supplied_digest, expected_digest);
    }

    if (!matches) {
        gate.error = std::string(action) +
                     " refused: args['token'] does not match the value of " + kAdminTokenEnv;
        return gate;
    }

    gate.allowed = true;
    return gate;
}

// ---------------------------------------------------------------------------
// Audit log
// ---------------------------------------------------------------------------

std::string redact_secret(std::string_view text, std::string_view secret) {
    if (secret.empty() || text.empty()) {
        return std::string(text);
    }
    std::string redacted;
    redacted.reserve(text.size());
    std::size_t position = 0;
    while (position < text.size()) {
        const std::size_t hit = text.find(secret, position);
        if (hit == std::string_view::npos) {
            redacted.append(text.substr(position));
            break;
        }
        redacted.append(text.substr(position, hit - position));
        redacted.append(kRedactionMarker);
        position = hit + secret.size();
    }
    return redacted;
}

bool audit_log(const std::filesystem::path& home, std::string_view action, std::string_view detail,
               const std::vector<AuditField>& extra) {
    if (home.empty() || trim_ascii(action).empty()) {
        return false;
    }
    try {
        std::string line = platform::now_iso8601_seconds();
        if (line.empty()) {
            return false;
        }
        line.push_back(' ');
        line.append(one_line(action));
        line.push_back(' ');
        // The detail is only ever a digest: a promoted rule is readable through
        // the rule= field below, and an arbitrary argument can never be pasted
        // into the ledger verbatim.
        line.append(platform::sha1_hex(detail));

        const std::string secret = platform::getenv_string(kAdminTokenEnv);
        for (const AuditField& field : extra) {
            if (field.key.empty() || is_secret_field(field.key)) {
                continue;
            }
            line.push_back(' ');
            line.append(one_line(field.key));
            line.push_back('=');
            line.append(one_line(redact_secret(field.value, secret)));
        }
        line.push_back('\n');

        // R4-S7: one append-mode write per event, never a whole-file
        // read-modify-write, so concurrent writers interleave at event
        // boundaries instead of the last whole-file rewrite winning. This is
        // the oracle's open(path, "a") + one write; the line is bounded by
        // construction (a SHA-1 digest plus flattened bounded fields).
        const std::filesystem::path path = home / kAuditLogName;
        std::string payload;
        payload.reserve(line.size() + 1);
        if (ledger_needs_newline(path)) {
            // A hand-edited ledger that lost its final newline must not swallow
            // the next event into the previous row.
            payload.push_back('\n');
        }
        payload.append(line);

        (void)platform::create_directories(path.parent_path());
        return append_event_line(path, payload);
    } catch (...) {
        // Best-effort by contract: an audit failure never fails the operation.
        return false;
    }
}

// ---------------------------------------------------------------------------
// Path confinement
// ---------------------------------------------------------------------------

ConfinedPath confine_to_directory(const std::filesystem::path& root, std::string_view candidate) {
    ConfinedPath confined;
    if (root.empty() || candidate.empty()) {
        confined.error = "path is not confined to the allowed directory";
        return confined;
    }

    const std::string resolved_root = resolved_utf8(root);
    const std::string resolved_candidate = resolved_utf8(platform::path_from_utf8(candidate));
    if (resolved_root.empty() || resolved_candidate.empty()) {
        confined.error = "path cannot be resolved: " + std::string(candidate);
        return confined;
    }

    std::string root_key = resolved_root;
    std::string candidate_key = resolved_candidate;
    if (kCaseInsensitivePaths) {
        root_key = ascii_lower(root_key);
        candidate_key = ascii_lower(candidate_key);
    }
    if (!is_within(root_key, candidate_key)) {
        confined.error = "'" + std::string(candidate) + "' is outside " + resolved_root;
        return confined;
    }

    confined.ok = true;
    confined.path = platform::path_from_utf8(resolved_candidate);
    return confined;
}

ConfinedPath confine_backup_source(const std::filesystem::path& home, std::string_view candidate) {
    ConfinedPath confined;
    if (candidate.empty()) {
        confined.error = "backup recover requires existing 'src'";
        return confined;
    }

    const ConfinedPath inside = confine_to_directory(home / kBackupsDirName, candidate);
    if (!inside.ok) {
        // The oracle wording on purpose: the refusal names the allowed
        // directory, not the rejected path, so a wrong argument cannot be used
        // to echo an arbitrary filesystem location back into a transcript.
        confined.error = "recover 'src' must live inside <home>/backups";
        return confined;
    }

    std::error_code code;
    const bool regular = std::filesystem::is_regular_file(inside.path, code);
    if (code || !regular) {
        confined.error = "backup recover requires existing 'src'";
        return confined;
    }
    return inside;
}

std::string sanitize_backup_tag(std::string_view raw) {
    std::string tag;
    tag.reserve(raw.size());
    bool pending_dash = false;
    for (const char character : raw) {
        char mapped = '\0';
        if (character >= 'A' && character <= 'Z') {
            mapped = ascii_lower_char(character);
        } else if ((character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') ||
                   character == '_') {
            mapped = character;
        }
        if (mapped == '\0') {
            // Collapse every run of rejected bytes, including each byte of a
            // multi-byte UTF-8 sequence, into one separator. A tag can therefore
            // never contain "..", a separator or a drive letter.
            if (!tag.empty()) {
                pending_dash = true;
            }
            continue;
        }
        if (pending_dash) {
            tag.push_back('-');
            pending_dash = false;
        }
        tag.push_back(mapped);
    }
    const std::size_t first = tag.find_first_not_of('-');
    if (first == std::string::npos) {
        return "manual";
    }
    tag.erase(0, first);
    while (!tag.empty() && tag.back() == '-') {
        tag.pop_back();
    }
    return tag.empty() ? std::string("manual") : tag;
}

// ---------------------------------------------------------------------------
// Prompt quarantine
// ---------------------------------------------------------------------------

PromptRule validate_prompt_rule(std::string_view raw_rule) {
    PromptRule rule;
    rule.rule = text::flatten_whitespace(text::scrub_text(raw_rule));
    if (rule.rule.empty()) {
        rule.error = "prompt append requires a 'rule'";
        return rule;
    }
    if (text::code_point_count(rule.rule) > kPromptRuleMaxChars) {
        rule.error = "prompt append rule must be at most " + std::to_string(kPromptRuleMaxChars) +
                     " chars";
        return rule;
    }
    const std::string lowered = ascii_lower(rule.rule);
    if (lowered.find("rule:") != std::string::npos || lowered.find("[permanent") != std::string::npos ||
        lowered.find("===") != std::string::npos) {
        // A staged line must never be able to read as a section heading or a
        // permanent instruction once it is promoted into system_prompt.md.
        rule.error = "rule contains forbidden marker text";
        return rule;
    }
    rule.ok = true;
    return rule;
}

std::string quarantine_line(std::string_view rule, std::string_view iso8601) {
    const std::size_t date_length = std::min<std::size_t>(iso8601.size(), 10);
    std::string line = "- ";
    if (date_length == 10) {
        line.append(iso8601.substr(0, date_length));
    } else {
        line.append("0000-00-00");
    }
    line.append(" ");
    line.append(kQuarantineTagView);
    line.append(" ");
    line.append(rule);
    return line;
}

std::string quarantine_line(std::string_view rule) {
    return quarantine_line(rule, platform::now_iso8601_seconds());
}

bool is_quarantined(std::string_view line) {
    return line.find(kQuarantineTagView) != std::string_view::npos;
}

std::vector<std::string> split_lines(std::string_view content) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    std::size_t index = 0;
    while (index < content.size()) {
        const char character = content[index];
        if (character == '\n' || character == '\r') {
            lines.emplace_back(content.substr(start, index - start));
            if (character == '\r' && index + 1 < content.size() && content[index + 1] == '\n') {
                ++index;
            }
            start = index + 1;
        }
        ++index;
    }
    if (start < content.size()) {
        lines.emplace_back(content.substr(start));
    }
    return lines;
}

QuarantineTarget locate_quarantined_line(const std::vector<std::string>& lines,
                                         std::optional<std::size_t> one_based_line,
                                         std::string_view match) {
    QuarantineTarget target;
    if (one_based_line.has_value()) {
        // An explicit line number wins and is never second-guessed: when the
        // caller names a line that is not a staged rule, nothing is promoted.
        const std::size_t number = *one_based_line;
        if (number >= 1 && number <= lines.size() && is_quarantined(lines[number - 1])) {
            target.found = true;
            target.index = number - 1;
        }
        return target;
    }
    const std::string needle = trim_ascii(match);
    if (needle.empty()) {
        return target;
    }
    for (std::size_t index = 0; index < lines.size(); ++index) {
        if (is_quarantined(lines[index]) && lines[index].find(needle) != std::string::npos) {
            target.found = true;
            target.index = index;
            break;
        }
    }
    return target;
}

std::string release_quarantine(std::string_view line) {
    const std::size_t tag = line.find(kQuarantineTagView);
    if (tag == std::string_view::npos) {
        return one_line(line);
    }
    std::string without_tag;
    without_tag.reserve(line.size());
    without_tag.append(line.substr(0, tag));
    without_tag.append(line.substr(tag + kQuarantineTagView.size()));
    // Removing the tag leaves a double space behind; a promoted line is injected
    // at every session start, so it has to be canonical.
    return one_line(without_tag);
}

// ---------------------------------------------------------------------------
// Recover source validation
// ---------------------------------------------------------------------------

SourceCheck validate_recover_source(bool has_memories_table,
                                    const std::vector<std::string>& memories_columns) {
    SourceCheck check;
    if (!has_memories_table) {
        check.error = "source is not a Crow Memory database (no memories table)";
        return check;
    }
    // The row loader reads exactly these columns; a table without them is a
    // different schema that would restore into a database the code cannot read.
    constexpr std::string_view kRequiredColumns[] = {"entry_uid", "register", "key_text",
                                                     "value_text", "polarity_net"};
    for (const std::string_view required : kRequiredColumns) {
        bool present = false;
        for (const std::string& column : memories_columns) {
            if (column == required) {
                present = true;
                break;
            }
        }
        if (!present) {
            check.error = "source is not a Crow Memory database (memories table has wrong columns)";
            return check;
        }
    }
    check.ok = true;
    return check;
}

}  // namespace crow::security
