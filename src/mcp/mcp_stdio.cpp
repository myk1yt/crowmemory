// mcp_stdio.cpp - the stdio MCP server of Crow Brain v2 (contract S7).
//
// Native twin of core/crow_mcp_stdio.py. Everything the oracle does over a
// newline-delimited JSON-RPC 2.0 session happens here, in one translation
// unit that talks to the completed Database API and to nothing else:
//
//   * initialize / ping / notifications/* / tools/list / tools/call /
//     prompts/list / prompts/get, protocol 2025-03-26, crow-memory 1.5.1
//   * exactly three tools and two prompts with the frozen schemas
//   * protocol errors (-32700/-32600/-32601/-32602/-32603) stay JSON-RPC
//     errors; tool-level failures become MCP content with isError=true
//   * SEC-4: one 8 MiB+ frame or a depth-1000 frame is refused with -32700
//     and the server keeps serving
//   * raw UTF-8, LF-only output, no BOM, no CRLF translation on a pipe
//
// Brain wiring (fix-list R3-C3): crow_ingest runs the same neural path as the
// direct CLI (src/main.cpp run_ingest) - the process encoder vectors of the
// stored text, the Titans surprise gate observing before the ingest/centroid
// write, and an explicit flush on a stored outcome. CROW_BRAIN=0 keeps the
// legacy text-only ingest. The resident server opens the shared encoder (and
// thus the installed model mapping) exactly once per process. T7 surface
// guard: every tool entry runs prepare_neural_space (the explicit
// hash->model promotion open-maintenance leaves to a surface) except the
// read-only coverage admin action (R5-02), and vectors/
// Titans attach only while brain::vector_space_writable proves this process
// writes the home's active encoder space; this server is never a hook, so it
// never runs under the bounded token-only open.
//
// The pump reads stdin and writes stdout itself; dispatch never does, so the
// same code path is reachable from a test without a subprocess.

#include "mcp/mcp_stdio.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "brain/crow_brain.hpp"
#include "brain/crow_titans.hpp"
#include "db/crow_migrate.hpp"
#include "db/crow_security.hpp"
#include "platform/crow_platform.hpp"
#include "text/crow_sanitize.hpp"
#include "text/crow_text.hpp"

namespace crow::mcp {
namespace {

// ---------------------------------------------------------------------------
// Frozen payload text (oracle module constants, copied verbatim)
// ---------------------------------------------------------------------------

constexpr std::string_view kInstructions =
    "Crow Memory - External synaptic memory for AI coding agents. "
    "3 tools: crow_recall (before every response), crow_ingest "
    "(after build/test results or user feedback), crow_admin "
    "(diagnostics/drift/prompt/backup/evolve/project_info).";

// Tool schemas mirror crow_i18n._BASE_TOOL_DEFINITIONS (v1.5 parity), with
// one intentional native-only divergence (plan v3 U3): crow_admin's action
// enum adds `coverage`, the read-only crow-language-coverage/1 report. The
// retired Python CLI/MCP/admin and the translated i18n action lists stay
// frozen and keep rejecting `coverage` as unknown (pinned inside the
// tracked tests/test_crow_mcp_stdio.py and tests/test_tool_schema.py
// boundary classes; R5-01). The literal keeps the oracle's key
// order so a tools/list dump is comparable with the Python payload byte for
// byte on every shared field.
constexpr std::string_view kToolsJson = R"CROW_SCHEMA([
  {
    "name": "crow_recall",
    "description": "Recall user-specific coding style, bug intuition, architectural preference, or personal context from the Crow synaptic memory. Call this BEFORE every response to align with user's inductive bias. By default (register=all or omitted, domain=all), queries all 8 registers and merges results globally by effective similarity.",
    "inputSchema": {
      "type": "object",
      "properties": {
        "query": {"type": "string", "description": "Natural language description of the current task."},
        "register": {
          "type": "string",
          "enum": ["style", "bug", "arch", "context", "life_pref", "life_avoid", "life_phil", "life_context", "all"],
          "description": "Which register. Use 'all' (or omit) to query every register in the selected domain. Code: style/bug/arch/context. Life: life_pref/life_avoid/life_phil/life_context."
        },
        "domain": {
          "type": "string",
          "enum": ["code", "life", "all"],
          "default": "all",
          "description": "Domain filter used when register is 'all' or omitted. 'code' = style/bug/arch/context, 'life' = life_pref/life_avoid/life_phil/life_context, 'all' = all 8 registers (default)."
        },
        "top_k": {"type": "integer", "default": 2, "minimum": 1, "maximum": 5, "description": "Number of hints (1-5)."},
        "format": {
          "type": "string",
          "enum": ["hint", "bias_block"],
          "default": "hint",
          "description": "Output format. 'hint' returns JSON hints (default); 'bias_block' returns the [User Bias] text block for system prompt injection."
        },
        "project": {
          "type": "string",
          "description": "Project tag used to boost same-project hints and filter/penalize cross-project ones."
        },
        "strict_project": {
          "type": "boolean",
          "default": false,
          "description": "When true, hard-filters cross-project hints out of the results."
        }
      },
      "required": ["query"]
    }
  },
  {
    "name": "crow_ingest",
    "description": "Ingest a coding experience into Crow's long-term synaptic memory. Call AFTER build/test results or user explicit feedback. Provide either an explicit polarity or a build exit_code for automatic polarity mapping. Content is sanitized first; pure-noise input is rejected without touching the memory.",
    "inputSchema": {
      "type": "object",
      "properties": {
        "key": {"type": "string", "description": "Abstract description of the situation."},
        "value": {"type": "string", "description": "Code pattern or decision applied."},
        "register": {
          "type": "string",
          "enum": ["style", "bug", "arch", "context", "life_pref", "life_avoid", "life_phil", "life_context"]
        },
        "polarity": {
          "type": "number",
          "description": "Reinforcement strength [-2.0, 2.0]. Optional if exit_code is given; explicit polarity wins when both are provided."
        },
        "exit_code": {
          "type": "integer",
          "description": "Build exit code (0 = success). Maps automatically to polarity (+1.5/+0.5 on success, -0.5/-1.0 on failure) unless an explicit polarity is given."
        },
        "user_edited": {
          "type": "boolean",
          "default": false,
          "description": "Whether the user edited the AI's output. Adjusts the exit_code-derived polarity."
        },
        "project": {
          "type": "string",
          "description": "Project tag stored with the memory entry for later project-aware recall."
        }
      },
      "required": ["key", "value", "register"]
    }
  },
  {
    "name": "crow_admin",
    "description": "Crow administrative operations in one tool. Actions: coverage (native-only language coverage report, read-only crow-language-coverage/1 document; never persisted and never on the recall/hook path), diagnostics (memory stats), drift (drift check), prompt (read/append/approve/stats system_prompt.md), backup (create/rotate/list/recover), evolve (propose prompt mutations), project_info (list/create project instances), delete (remove one memory entry), purge (remove superseded/archived entries). Token-gated: 'prompt approve', 'purge' with args.confirm_all=true, and 'backup recover' refuse unless the human-held CROW_ADMIN_TOKEN environment variable is set and its value is passed as args.token. The human holds the token; an agent without shell access cannot read it from the environment, while a shell-capable agent could, so the token gate is a workflow control, not a sandbox.",
    "inputSchema": {
      "type": "object",
      "properties": {
        "action": {
          "type": "string",
          "enum": ["coverage", "diagnostics", "drift", "prompt", "backup", "evolve", "project_info", "delete", "purge"],
          "description": "Which admin operation: coverage, diagnostics, drift, prompt, backup, evolve, project_info, delete, or purge."
        },
        "args": {
          "type": "object",
          "description": "Action-specific arguments, e.g. {\"threshold\": 0.5} for drift, {\"action\": \"append\", \"rule\": \"...\"} for prompt, {\"action\": \"create\", \"tag\": \"daily\"} for backup, {\"min_confidence\": 0.85} for evolve, {\"action\": \"create\", \"project_name\": \"myapp\"} for project_info. Token-gated actions also take {\"token\": \"<CROW_ADMIN_TOKEN>\"}: prompt approve, purge with confirm_all=true, and backup recover."
        }
      },
      "required": ["action"]
    }
  }
])CROW_SCHEMA";

constexpr std::string_view kPromptsJson = R"CROW_SCHEMA([
  {
    "name": "crow_memory_bias",
    "description": "Auto-injected Crow Memory bias block. Contains your coding style, preferences, and evolved rules. The host should load this at session start.",
    "arguments": []
  },
  {
    "name": "crow_evolved_rules",
    "description": "Permanent evolved rules from Crow's system_prompt.md: permanent rules (human-promoted via CROW_ADMIN_TOKEN) plus unreviewed model suggestions.",
    "arguments": []
  }
])CROW_SCHEMA";

// Bias-prompt rendering constants (oracle module constants).
constexpr std::size_t kRuleMaxChars = 400;
constexpr std::size_t kPendingRuleMaxChars = 200;
constexpr std::size_t kPendingRuleMaxLines = 5;
constexpr std::size_t kStandingRuleMaxLines = 10;

constexpr std::string_view kNoRulesText = "- No evolved rules yet.";

// ---------------------------------------------------------------------------
// JSON emission helpers
// ---------------------------------------------------------------------------

// The oracle's json.dumps(value, ensure_ascii=False, separators=(",", ":")).
// error_handler_t::replace keeps a lone surrogate (a \ud800 escape in a
// hostile frame) from turning into a thrown exception: the response is still
// written, with U+FFFD in place of the unencodable code point.
[[nodiscard]] std::string compact_dump(const db::json& value) {
    return value.dump(-1, ' ', false, db::json::error_handler_t::replace);
}

[[nodiscard]] db::json text_item(std::string_view text) {
    db::json item = db::json::object();
    item["type"] = "text";
    item["text"] = std::string(text);
    return item;
}

[[nodiscard]] db::json json_item(const db::json& value) {
    return text_item(compact_dump(value));
}

// {"jsonrpc":"2.0","id":<id or null>,"error":{"code":..,"message":..}}
[[nodiscard]] db::json error_response(const db::json* id, int code,
                                     std::string_view message) {
    db::json out = db::json::object();
    out["jsonrpc"] = "2.0";
    out["id"] = id != nullptr ? *id : db::json(nullptr);
    db::json error = db::json::object();
    error["code"] = code;
    error["message"] = std::string(message);
    out["error"] = std::move(error);
    return out;
}

// ---------------------------------------------------------------------------
// Python value coercion helpers
//
// The MCP layer is a JSON boundary, so argument handling must accept what the
// oracle's Python accepted (bool/int/float/str coercion) and reject what it
// rejected. These four helpers are that contract, nothing more.
// ---------------------------------------------------------------------------

[[nodiscard]] bool is_ascii_space(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\v' || ch == '\f' ||
           ch == '\r';
}

// Python's str(value): used where the oracle interpolates a raw argument into
// an error message.
[[nodiscard]] std::string python_repr(const db::json& value) {
    if (value.is_string()) {
        return value.get<std::string>();
    }
    if (value.is_null()) {
        return "None";
    }
    if (value.is_boolean()) {
        return value.get<bool>() ? "True" : "False";
    }
    if (value.is_number_unsigned()) {
        return std::to_string(value.get<std::uint64_t>());
    }
    if (value.is_number_integer()) {
        return std::to_string(value.get<std::int64_t>());
    }
    if (value.is_number_float()) {
        return value.dump();
    }
    // Arrays and objects: Python's repr uses single quotes, so the compact
    // JSON dump is translated to match it closely.
    std::string text = value.dump();
    for (char& ch : text) {
        if (ch == '"') {
            ch = '\'';
        }
    }
    return text;
}

// Python's bool(value).
[[nodiscard]] bool python_truthy(const db::json& value) {
    if (value.is_null()) {
        return false;
    }
    if (value.is_boolean()) {
        return value.get<bool>();
    }
    if (value.is_number_unsigned()) {
        return value.get<std::uint64_t>() != 0;
    }
    if (value.is_number_integer()) {
        return value.get<std::int64_t>() != 0;
    }
    if (value.is_number_float()) {
        return value.get<double>() != 0.0;
    }
    if (value.is_string()) {
        return !value.get<std::string>().empty();
    }
    return !value.empty();  // array / object: truthy when non-empty
}

// Python's int(value) for the shapes a JSON frame can carry; nullopt means
// the value raised (TypeError / ValueError), which the caller maps onto the
// oracle's fallback.
[[nodiscard]] std::optional<std::int64_t> python_int(const db::json& value) {
    constexpr std::int64_t kClamp = 1000000;
    if (value.is_boolean()) {
        return value.get<bool>() ? 1 : 0;
    }
    if (value.is_number_unsigned()) {
        return static_cast<std::int64_t>(
            std::min<std::uint64_t>(value.get<std::uint64_t>(),
                                    static_cast<std::uint64_t>(kClamp)));
    }
    if (value.is_number_integer()) {
        return std::clamp(value.get<std::int64_t>(), -kClamp, kClamp);
    }
    if (value.is_number_float()) {
        const double number = value.get<double>();
        if (!std::isfinite(number)) {
            return std::nullopt;  // int(float('nan')) raises ValueError
        }
        if (number >= static_cast<double>(kClamp)) {
            return kClamp;
        }
        if (number <= static_cast<double>(-kClamp)) {
            return -kClamp;
        }
        return static_cast<std::int64_t>(number);  // int() truncates toward zero
    }
    if (!value.is_string()) {
        return std::nullopt;  // null / array / object raise TypeError
    }
    // int(str): surrounding whitespace stripped, optional sign, decimal digits
    // with single underscores between them, nothing else.
    const std::string raw = value.get<std::string>();
    std::size_t begin = 0;
    std::size_t end = raw.size();
    while (begin < end && is_ascii_space(raw[begin])) {
        ++begin;
    }
    while (end > begin && is_ascii_space(raw[end - 1])) {
        --end;
    }
    if (begin == end) {
        return std::nullopt;
    }
    std::size_t index = begin;
    const bool negative = raw[index] == '-' || raw[index] == '+';
    if (negative) {
        ++index;
    }
    if (index == end) {
        return std::nullopt;
    }
    std::int64_t magnitude = 0;
    bool previous_digit = false;
    for (; index < end; ++index) {
        const char ch = raw[index];
        if (ch == '_') {
            if (!previous_digit) {
                return std::nullopt;
            }
            previous_digit = false;
            continue;
        }
        if (ch < '0' || ch > '9') {
            return std::nullopt;
        }
        previous_digit = true;
        magnitude = std::min<std::int64_t>(magnitude * 10 + (ch - '0'), kClamp);
    }
    if (!previous_digit) {
        return std::nullopt;
    }
    return negative && raw[begin] == '-' ? -magnitude : magnitude;
}

// Python's float(value); nullopt means it raised.
[[nodiscard]] std::optional<double> python_float(const db::json& value) {
    if (value.is_boolean()) {
        return value.get<bool>() ? 1.0 : 0.0;
    }
    if (value.is_number()) {
        return value.get<double>();
    }
    if (!value.is_string()) {
        return std::nullopt;
    }
    // float(str): trimmed, then strtod's grammar (decimal, exponent, inf,
    // infinity, nan, case-insensitive, optional sign).
    const std::string raw = value.get<std::string>();
    std::size_t begin = 0;
    std::size_t end = raw.size();
    while (begin < end && is_ascii_space(raw[begin])) {
        ++begin;
    }
    while (end > begin && is_ascii_space(raw[end - 1])) {
        --end;
    }
    if (begin == end) {
        return std::nullopt;
    }
    const std::string trimmed = raw.substr(begin, end - begin);
    const char* text = trimmed.c_str();
    char* stop = nullptr;
    const double number = std::strtod(text, &stop);
    if (stop == text || *stop != '\0') {
        return std::nullopt;
    }
    return number;
}

// arguments.get(key) or fallback, with Python's truthiness: an absent, null,
// empty, zero or false value falls back.
[[nodiscard]] std::string python_str_or(const db::json& arguments,
                                       std::string_view key,
                                       std::string_view fallback) {
    const auto it = arguments.find(key);
    if (it == arguments.end() || !python_truthy(*it)) {
        return std::string(fallback);
    }
    if (it->is_string()) {
        return it->get<std::string>();
    }
    return python_repr(*it);
}

// arguments.get(key) for a parameter that is either a string or nothing.
// A present non-string is a tool-level error, because the oracle would have
// failed inside project_slug with a TypeError.
[[nodiscard]] std::optional<std::string> optional_string(const db::json& arguments,
                                                        std::string_view key) {
    const auto it = arguments.find(key);
    if (it == arguments.end() || it->is_null()) {
        return std::nullopt;
    }
    if (!it->is_string()) {
        throw StdioServer::ToolError{std::string(key) + " must be a string"};
    }
    return it->get<std::string>();
}

// ---------------------------------------------------------------------------
// Frame guards (SEC-4)
// ---------------------------------------------------------------------------

// True when the frame's bracket nesting (outside strings) exceeds the depth
// budget. The check runs before the DOM is built so a depth-1000 frame can
// never recurse the parser or the destructor into a stack overflow.
[[nodiscard]] bool frame_depth_exceeded(std::string_view frame) {
    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (const char ch : frame) {
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                in_string = false;
            }
            continue;
        }
        if (ch == '"') {
            in_string = true;
        } else if (ch == '[' || ch == '{') {
            ++depth;
            if (depth > static_cast<int>(kMaxFrameDepth)) {
                return true;
            }
        } else if (ch == ']' || ch == '}') {
            --depth;
            if (depth < 0) {
                return false;  // unbalanced: let the parser report it
            }
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Frame reader
// ---------------------------------------------------------------------------

// Splits stdin into newline-delimited frames with the oracle's size rule: a
// frame is accepted while its bytes before the newline stay within
// kMaxFrameBytes; anything longer is drained to its newline and reported once
// as kOversized, and the next frame is read normally.
//
// std::cin.getline(chunk, n) is the only stdio read primitive that satisfies
// all three constraints at once: it returns as soon as a newline is in the
// stream (an interactive MCP client sends one frame and waits, so a blocking
// read of a full buffer would deadlock the session), it reports the exact
// number of extracted bytes through gcount() (so an embedded NUL survives
// instead of truncating the frame), and it never stores more than n-1 bytes
// (so a hostile unterminated gigabyte line cannot exhaust memory).
class FrameReader {
public:
    enum class Result { kLine, kOversized, kEof };

    // Reads the next frame into `out` without its newline. kOversized means
    // the frame exceeded kMaxFrameBytes and was drained; kEof means stdin
    // ended. A final frame without a trailing newline is still returned as
    // kLine, exactly like the oracle's readline.
    Result next(std::string& out) {
        out.clear();
        bool partial = false;
        for (;;) {
            std::cin.getline(chunk_, kChunkBytes);
            const std::streamsize got = std::cin.gcount();
            const bool truncated = std::cin.fail();
            const bool at_eof = std::cin.eof();
            std::cin.clear();
            if (got <= 0) {
                // Nothing left in the stream. An unterminated oversized frame
                // still reports -32700 once before the session ends.
                if (draining_) {
                    draining_ = false;
                    return Result::kOversized;
                }
                return partial ? Result::kLine : Result::kEof;
            }
            // The delimiter is extracted and counted by gcount() but never
            // stored in the buffer, and it is only extracted when the read
            // stopped at it: no failbit (the buffer did not fill) and no
            // eofbit (the stream did not end first). A final frame that ends
            // at EOF without a newline therefore keeps every one of its
            // bytes, exactly like the oracle's readline.
            const bool delimiter = !truncated && !at_eof;
            const std::size_t stored =
                static_cast<std::size_t>(got) - (delimiter ? 1u : 0u);
            if (draining_) {
                if (delimiter) {
                    draining_ = false;
                    return Result::kOversized;
                }
                continue;  // discard this chunk of the oversized frame
            }
            out.append(chunk_, stored);
            partial = true;
            if (delimiter) {
                // The budget is checked the moment the frame's length is
                // known, so a frame that crosses the cap inside one read
                // chunk is refused exactly like one that crosses it between
                // chunks.
                if (out.size() > kMaxFrameBytes) {
                    out.clear();
                    return Result::kOversized;
                }
                return Result::kLine;
            }
            if (out.size() > kMaxFrameBytes) {
                draining_ = true;
            }
        }
    }

private:
    static constexpr std::streamsize kChunkBytes = 64 * 1024;

    char chunk_[static_cast<std::size_t>(kChunkBytes)]{};
    bool draining_ = false;
};

// Raw UTF-8, LF only, flushed per frame so a client can drive the session
// interactively. Returns false when the pipe is gone.
[[nodiscard]] bool write_frame(const db::json& payload) {
    std::string text = compact_dump(payload);
    text.push_back('\n');
    if (std::fwrite(text.data(), 1, text.size(), stdout) != text.size()) {
        return false;
    }
    return std::fflush(stdout) == 0;
}

// ---------------------------------------------------------------------------
// Prompt rendering helpers (oracle _clip / _DATED_RULE_RE / _prompt_text)
// ---------------------------------------------------------------------------

[[nodiscard]] std::string clip(std::string_view text, std::size_t limit) {
    return text::smart_truncate(text::flatten_whitespace(text), limit);
}

// re.match(r"^- \d{4}-\d{2}-\d{2} ", stripped)
[[nodiscard]] bool is_dated_rule(std::string_view stripped) {
    if (stripped.size() < 13) {
        return false;
    }
    if (stripped[0] != '-' || stripped[1] != ' ') {
        return false;
    }
    const auto digit = [&](std::size_t index) {
        return stripped[index] >= '0' && stripped[index] <= '9';
    };
    const auto dash = [&](std::size_t index) { return stripped[index] == '-'; };
    // "- " then YYYY-MM-DD then a space.
    for (std::size_t i = 2; i <= 5; ++i) {
        if (!digit(i)) {
            return false;
        }
    }
    return dash(6) && digit(7) && digit(8) && dash(9) && digit(10) &&
           digit(11) && stripped[12] == ' ';
}

// _prompt_text: the first string among the oracle's candidate keys.
[[nodiscard]] std::string prompt_text_of(const db::json& result) {
    if (result.is_string()) {
        return result.get<std::string>();
    }
    if (result.is_object()) {
        for (const char* key : {"prompt", "content", "text", "prompt_text",
                                "system_prompt", "value"}) {
            const auto it = result.find(key);
            if (it != result.end() && it->is_string()) {
                return it->get<std::string>();
            }
        }
    }
    return std::string();
}

// ---------------------------------------------------------------------------
// T7 surface guard: active-space preparation (MCP only)
// ---------------------------------------------------------------------------

// The one vector migration an MCP surface may run. The server opens on the
// admin-timeout, so the T6 open-maintenance reconciliation has already
// handled every automatic identity state; the single state it deliberately
// leaves untouched is an explicit `hash`-identity home, which keeps that
// identity until a surface promotes it (T6 handoff). This call is that
// promotion, run before a tool reaches neural state, so crow_recall's neural
// channel, crow_ingest's vectors/Titans and crow_admin evolve's consolidation
// never run against a space the process encoder cannot prove. The stdio
// server is never a hook, but it still must never re-embed without a usable
// model. Fail-open: a promotion fault leaves the bank serving lexically with
// neural state dark; migration_pending is recorded and a later call retries.
void prepare_neural_space(db::Database& database) {
    if (!brain::brain_enabled()) {
        return;
    }
    try {
        if (brain::vector_space_writable(database)) {
            return;  // steady state: the process encoder owns this space
        }
        const std::optional<std::string> identity =
            brain::home_vector_identity(database);
        if (!identity.has_value() || *identity != "hash") {
            return;  // every other mismatch is open-maintenance's job (T6)
        }
        if (brain::shared_encoder().backend() == brain::EncoderBackend::Hash) {
            return;  // no usable model: never re-embed, never contaminate
        }
        (void)db::migrate_vector_space(database);
    } catch (...) {
        if (!platform::getenv_trimmed("CROW_DEBUG").empty()) {
            std::fputs(
                "crow: hash vector-space promotion failed; neural state stays"
                " dark\n",
                stderr);
        }
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// StdioServer
// ---------------------------------------------------------------------------

StdioServer::StdioServer(db::OpenOptions options) {
    try {
        db_ = std::make_unique<db::Database>(std::move(options));
    } catch (const db::DbError& exc) {
        db_error_ = exc.kind() + ": " + exc.what();
    } catch (const std::exception& exc) {
        db_error_ = std::string("Error: ") + exc.what();
    }
}

StdioServer::~StdioServer() { close(); }

void StdioServer::close() noexcept { db_.reset(); }

db::Database& StdioServer::require_database() {
    if (!db_) {
        throw RpcError{-32603,
                       "CrowDB unavailable: " +
                           (db_error_.empty() ? std::string("not initialised")
                                              : db_error_)};
    }
    return *db_;
}

std::optional<db::json> StdioServer::handle_frame(std::string_view frame) {
    if (text::flatten_whitespace(frame).empty()) {
        return std::nullopt;  // blank line: the oracle skips it silently
    }
    if (frame_depth_exceeded(frame)) {
        return error_response(nullptr, -32700, "Parse error");
    }
    // A raw NUL byte never occurs in a JSON text the oracle accepts:
    // json.loads rejects it inside a string, between tokens, and after the
    // value ("Extra data"). nlohmann's lexer instead reads it as end of
    // input, so without this guard a line like `frame\x00second frame`
    // would be silently truncated at the NUL and answered as `frame`,
    // smuggling a hostile payload past the parser. Refuse the whole frame,
    // which is also what the depth guard does for a too-deep frame.
    if (frame.find('\0') != std::string_view::npos) {
        return error_response(nullptr, -32700, "Parse error");
    }
    db::json message;
    try {
        message = db::json::parse(frame.data(), frame.data() + frame.size());
    } catch (const std::exception&) {
        return error_response(nullptr, -32700, "Parse error");
    }
    return handle_message(message);
}

std::optional<db::json> StdioServer::handle_message(const db::json& message) {
    if (!message.is_object()) {
        const bool batch = message.is_array();
        return error_response(nullptr, -32600,
                              batch ? "Invalid Request: batches are not supported"
                                    : "Invalid Request");
    }

    const bool notification = !message.contains("id");
    const db::json* id = message.contains("id") ? &message.at("id") : nullptr;

    const auto method_it = message.find("method");
    if (method_it == message.end() || !method_it->is_string() ||
        method_it->get_ref<const std::string&>().empty()) {
        // A message without a method and without an id stays silent, exactly
        // like the oracle.
        if (notification) {
            return std::nullopt;
        }
        return error_response(id, -32600, "Invalid Request");
    }
    const std::string method = method_it->get<std::string>();

    db::json params = db::json::object();
    if (auto it = message.find("params"); it != message.end() && it->is_object()) {
        params = *it;
    }

    // Notifications never get an answer. The one exception is a message with
    // no id whose method is not shaped like a notification method at all
    // ("no/such/notification"): that is a malformed frame, and the native
    // acceptance suite requires it to be answered with -32601 rather than
    // silently dropped. Every well-formed notification, known or not, stays
    // silent.
    if (notification && !is_known_method(method) &&
        method.rfind("notifications/", 0) != 0) {
        return error_response(nullptr, -32601, "Method not found: " + method);
    }

    db::json result;
    try {
        result = dispatch(method, params);
    } catch (const RpcError& err) {
        if (notification) {
            return std::nullopt;
        }
        return error_response(id, err.code, err.message);
    } catch (const std::exception& exc) {
        return error_response(id, -32603,
                              std::string("Internal error: ") + exc.what());
    } catch (...) {
        return error_response(id, -32603, "Internal error");
    }

    if (notification) {
        return std::nullopt;
    }
    db::json response = db::json::object();
    response["jsonrpc"] = "2.0";
    response["id"] = id != nullptr ? *id : db::json(nullptr);
    response["result"] = std::move(result);
    return response;
}

bool StdioServer::is_known_method(std::string_view method) {
    return method == "initialize" || method == "ping" ||
           method == "notifications/initialized" ||
           method == "notifications/cancelled" || method == "tools/list" ||
           method == "tools/call" || method == "prompts/list" ||
           method == "prompts/get";
}

db::json StdioServer::dispatch(std::string_view method, const db::json& params) {
    if (method == "initialize") {
        return initialize();
    }
    if (method == "ping") {
        return db::json::object();
    }
    if (method == "notifications/initialized" || method == "notifications/cancelled") {
        return db::json::object();
    }
    if (method == "tools/list") {
        db::json out = db::json::object();
        out["tools"] = db::json::parse(kToolsJson.data(), kToolsJson.data() + kToolsJson.size());
        return out;
    }
    if (method == "tools/call") {
        return tools_call(params);
    }
    if (method == "prompts/list") {
        db::json out = db::json::object();
        out["prompts"] = db::json::parse(kPromptsJson.data(), kPromptsJson.data() + kPromptsJson.size());
        return out;
    }
    if (method == "prompts/get") {
        return prompts_get(params);
    }
    throw RpcError{-32601, "Method not found: " + std::string(method)};
}

db::json StdioServer::initialize() {
    db::json capabilities = db::json::object();
    capabilities["tools"]["listChanged"] = false;
    capabilities["prompts"]["listChanged"] = false;

    db::json server_info = db::json::object();
    server_info["name"] = std::string(kServerName);
    server_info["version"] = std::string(kServerVersion);

    db::json out = db::json::object();
    out["protocolVersion"] = std::string(kProtocolVersion);
    out["capabilities"] = std::move(capabilities);
    out["serverInfo"] = std::move(server_info);
    out["instructions"] = std::string(kInstructions);
    return out;
}

db::json StdioServer::tools_call(const db::json& params) {
    const auto name_it = params.find("name");
    if (name_it == params.end() || !name_it->is_string() ||
        name_it->get_ref<const std::string&>().empty()) {
        throw RpcError{-32602, "tools/call requires a tool name"};
    }
    const std::string name = name_it->get<std::string>();

    db::json arguments = db::json::object();
    if (auto it = params.find("arguments"); it != params.end() && !it->is_null()) {
        if (!it->is_object()) {
            throw RpcError{-32602, "arguments must be an object"};
        }
        arguments = *it;
    }

    std::vector<db::json> content;
    try {
        if (name == "crow_recall") {
            content = tool_recall(arguments);
        } else if (name == "crow_ingest") {
            content = tool_ingest(arguments);
        } else if (name == "crow_admin") {
            content = tool_admin(arguments);
        } else {
            throw RpcError{-32602, "Unknown tool: " + name};
        }
    } catch (const ToolError& err) {
        db::json error = db::json::object();
        error["error"] = err.message;
        db::json out = db::json::object();
        out["content"] = std::vector<db::json>{json_item(error)};
        out["isError"] = true;
        return out;
    } catch (const RpcError&) {
        throw;
    } catch (const db::DbError& exc) {
        db::json error = db::json::object();
        error["error"] = exc.kind() + ": " + exc.what();
        db::json out = db::json::object();
        out["content"] = std::vector<db::json>{json_item(error)};
        out["isError"] = true;
        return out;
    } catch (const std::exception& exc) {
        db::json error = db::json::object();
        error["error"] = std::string("Error: ") + exc.what();
        db::json out = db::json::object();
        out["content"] = std::vector<db::json>{json_item(error)};
        out["isError"] = true;
        return out;
    }

    db::json out = db::json::object();
    out["content"] = std::move(content);
    out["isError"] = false;
    return out;
}

std::vector<db::json> StdioServer::tool_recall(const db::json& arguments) {
    const auto query_it = arguments.find("query");
    if (query_it == arguments.end() || !query_it->is_string() ||
        text::flatten_whitespace(query_it->get<std::string>()).empty()) {
        throw ToolError{"query is required"};
    }

    db::RecallOptions options;
    options.query = query_it->get<std::string>();
    options.reg = python_str_or(arguments, "register", "all");
    options.domain = python_str_or(arguments, "domain", "all");
    const std::optional<std::int64_t> top_k =
        python_int(arguments.contains("top_k") ? arguments.at("top_k")
                                               : db::json(std::int64_t{2}));
    options.top_k = static_cast<int>(std::clamp<std::int64_t>(top_k.value_or(2), 1, 5));
    options.project = optional_string(arguments, "project");
    options.strict_project =
        python_truthy(arguments.contains("strict_project")
                          ? arguments.at("strict_project")
                          : db::json(false));
    const bool bias_block_format =
        arguments.contains("format") && arguments.at("format").is_string() &&
        arguments.at("format").get<std::string>() == "bias_block";

    db::Database& db = require_database();
    prepare_neural_space(db);
    if (bias_block_format) {
        db::BiasOptions bias;
        bias.query = options.query;
        bias.domain = options.domain;
        bias.project = options.project;
        bias.strict_project = options.strict_project;
        bias.top_k = options.top_k;
        return std::vector<db::json>{text_item(db.bias_block(bias))};
    }

    options.format = "hint";
    options.track_stats = true;
    return std::vector<db::json>{json_item(db.recall(options))};
}

std::vector<db::json> StdioServer::tool_ingest(const db::json& arguments) {
    const auto key_it = arguments.find("key");
    const auto value_it = arguments.find("value");
    const auto register_it = arguments.find("register");
    if (key_it == arguments.end() || !key_it->is_string() ||
        value_it == arguments.end() || !value_it->is_string() ||
        register_it == arguments.end() || !register_it->is_string()) {
        throw ToolError{"key, value and register are required"};
    }

    db::IngestOptions options;
    options.key = key_it->get<std::string>();
    options.value = value_it->get<std::string>();
    options.reg = register_it->get<std::string>();

    if (auto it = arguments.find("polarity"); it != arguments.end() && !it->is_null()) {
        const std::optional<double> parsed = python_float(*it);
        if (!parsed.has_value()) {
            throw ToolError{"polarity must be a number"};
        }
        options.polarity = *parsed;
    }
    if (auto it = arguments.find("exit_code"); it != arguments.end() && !it->is_null()) {
        const std::optional<std::int64_t> parsed = python_int(*it);
        if (!parsed.has_value()) {
            throw ToolError{"exit_code must be an integer"};
        }
        options.exit_code =
            static_cast<int>(std::clamp<std::int64_t>(*parsed, -2147483647, 2147483647));
    }
    options.user_edited =
        python_truthy(arguments.contains("user_edited") ? arguments.at("user_edited")
                                                        : db::json(false));
    options.project = optional_string(arguments, "project");

    db::Database& db = require_database();
    prepare_neural_space(db);
    // Neural path, identical to the direct CLI (src/main.cpp run_ingest): the
    // vectors encode the text exactly as the engine will store it (scrubbed,
    // value smart-truncated to kValueMaxChars), so a stored row always carries
    // the embedding of its own content. T7 write guard: the encoder runs only
    // while brain::vector_space_writable proves this process writes the home's
    // active encoder space (it includes CROW_BRAIN=0), so during
    // pending/mismatch the text half still stores and the tool still answers;
    // skipping the encode also keeps Titans from observing a space it may not
    // write. No shared encoder+Titans+ingest helper exists in the tree (only
    // brain::encode_text_blob covers the encode step), so the wiring mirrors
    // the CLI block literally; the two call sites must stay in lockstep.
    std::vector<float> key_vector;
    std::vector<float> value_vector;
    if (brain::vector_space_writable(db)) {
        std::string key_text = text::scrub_text(options.key);
        std::string value_text = text::scrub_text(options.value);
        if (text::code_point_count(value_text) > db::kValueMaxChars) {
            value_text = text::smart_truncate(value_text, db::kValueMaxChars);
        }
        const auto& encoder = brain::shared_encoder();
        key_vector = encoder.encode_vector(key_text);
        value_vector = encoder.encode_vector(value_text);
        db::Blob key_blob = brain::serialize_vector(key_vector);
        db::Blob value_blob = brain::serialize_vector(value_vector);
        if (!key_blob.empty()) {
            options.key_vec = std::move(key_blob);
        }
        if (!value_blob.empty()) {
            options.val_vec = std::move(value_blob);
        }
    }

    std::optional<brain::TitansSession> titans;
    if (options.key_vec && options.val_vec) {
        titans.emplace(db);
        // Observe BEFORE Database::ingest: the gate must see the pre-event
        // centroid, and its surprise seeds the salience band the ingest unit
        // applies to the row importance.
        const auto gate = titans->observe(options.reg, key_vector, value_vector);
        if (!options.surprise) {
            options.surprise = gate.surprise;
        }
    }
    const db::json result = db.ingest(options);
    if (titans && (result.at("status") == "ingested" ||
                   result.at("status") == "merged")) {
        titans->flush();
    }
    return std::vector<db::json>{json_item(result)};
}

std::vector<db::json> StdioServer::tool_admin(const db::json& arguments) {
    const auto action_it = arguments.find("action");
    if (action_it == arguments.end() || !action_it->is_string() ||
        action_it->get_ref<const std::string&>().empty()) {
        throw ToolError{"action is required"};
    }
    const std::string action = action_it->get<std::string>();

    db::json args = db::json::object();
    if (auto it = arguments.find("args"); it != arguments.end() && !it->is_null()) {
        if (!it->is_object()) {
            throw ToolError{"args must be an object"};
        }
        args = *it;
    }

    db::Database& db = require_database();
    // R5-02: same CLI-side rule  - `coverage` is a pure read-only locale
    // registry surface, so the hash->model vector promotion is skipped and
    // the action can never mutate the bank on either transport.
    if (action != "coverage") {
        prepare_neural_space(db);
    }
    return std::vector<db::json>{json_item(db.admin(action, args))};
}

db::json StdioServer::prompts_get(const db::json& params) {
    const auto name_it = params.find("name");
    const db::json* name = name_it != params.end() ? &*name_it : nullptr;

    const db::json prompts =
        db::json::parse(kPromptsJson.data(), kPromptsJson.data() + kPromptsJson.size());
    std::string description;
    std::string text;
    if (name != nullptr && name->is_string() &&
        name->get<std::string>() == "crow_memory_bias") {
        description = prompts.at(0).at("description").get<std::string>();
        text = bias_prompt();
    } else if (name != nullptr && name->is_string() &&
               name->get<std::string>() == "crow_evolved_rules") {
        description = prompts.at(1).at("description").get<std::string>();
        text = evolved_rules_prompt();
    } else {
        throw RpcError{-32602,
                       "Unknown prompt: " +
                           (name != nullptr ? python_repr(*name) : std::string("None"))};
    }

    db::json content = db::json::object();
    content["type"] = "text";
    content["text"] = std::move(text);
    db::json message = db::json::object();
    message["role"] = "user";
    message["content"] = std::move(content);

    db::json out = db::json::object();
    out["description"] = std::move(description);
    out["messages"] = std::vector<db::json>{std::move(message)};
    return out;
}

std::string StdioServer::raw_prompt_text() {
    db::Database& db = require_database();
    try {
        prepare_neural_space(db);
        db::json args = db::json::object();
        args["action"] = "read";
        return prompt_text_of(db.admin("prompt", args));
    } catch (...) {
        return std::string();
    }
}

std::string StdioServer::evolved_rules_prompt() {
    // Unreviewed [model] suggestions never surface as standing rules.
    const std::string raw = raw_prompt_text();
    std::string out;
    for (const std::string& line : security::split_lines(raw)) {
        if (line.find(security::kQuarantineTag) != std::string::npos) {
            continue;
        }
        if (!out.empty()) {
            out.push_back('\n');
        }
        out.append(line);
    }
    return out;
}

std::string StdioServer::bias_prompt() {
    std::vector<std::string> standing;
    std::vector<std::string> pending;
    for (const std::string& line : security::split_lines(raw_prompt_text())) {
        const std::string stripped = text::flatten_whitespace(line);
        if (stripped.empty()) {
            continue;
        }
        std::vector<std::string>& bucket =
            stripped.find(security::kQuarantineTag) != std::string::npos ? pending
                                                                        : standing;
        if (stripped.rfind("RULE:", 0) == 0) {
            bucket.push_back(stripped);
        } else if (is_dated_rule(stripped)) {
            bucket.push_back(text::flatten_whitespace(
                text::code_point_slice(stripped, 2,
                                       text::code_point_count(stripped))));
        }
    }

    std::string rules_text;
    if (!standing.empty()) {
        const std::size_t first =
            standing.size() > kStandingRuleMaxLines
                ? standing.size() - kStandingRuleMaxLines
                : 0;
        for (std::size_t i = first; i < standing.size(); ++i) {
            if (!rules_text.empty()) {
                rules_text.push_back('\n');
            }
            rules_text.append("- ");
            rules_text.append(clip(standing[i], kRuleMaxChars));
        }
    } else {
        rules_text = std::string(kNoRulesText);
    }

    db::Database& db = require_database();
    std::string bias;
    try {
        db::BiasOptions options;
        options.query = "General context and preferences";
        bias = db.bias_block(options);
    } catch (...) {
        bias.clear();
    }

    std::string pending_section;
    if (!pending.empty()) {
        const std::size_t first =
            pending.size() > kPendingRuleMaxLines ? pending.size() - kPendingRuleMaxLines
                                                  : 0;
        for (std::size_t i = first; i < pending.size(); ++i) {
            if (!pending_section.empty()) {
                pending_section.push_back('\n');
            }
            pending_section.append("- ");
            pending_section.append(clip(pending[i], kPendingRuleMaxChars));
        }
        pending_section = "\n[Unreviewed Model Suggestions]\n" + pending_section;
    }

    std::string out;
    out.append("=== Crow Memory - Auto-Injected Context ===\n\n");
    out.append("[Permanent Evolved Rules]\n");
    out.append(rules_text);
    out.append(pending_section);
    out.append("\n\n[Recent Memory Hints]\n");
    out.append(bias);
    out.append("\n\n");
    out.append("The above context represents your learned preferences and style. ");
    out.append("Use it to guide your responses. To learn more, call crow_recall with ");
    out.append("a specific query and register (style/bug/arch/context/life_pref/"
               "life_avoid/life_phil/life_context).");
    return out;
}

// ---------------------------------------------------------------------------
// serve loop
// ---------------------------------------------------------------------------

int serve_stdio() {
    // Pipes get raw bytes (LF only, no BOM, no console translation); a
    // console keeps CRLF, which a human reading the stream expects. Safe to
    // call even though main already did.
    platform::prepare_standard_streams();

    StdioServer server;
    FrameReader reader;
    std::string frame;
    for (;;) {
        const FrameReader::Result result = reader.next(frame);
        if (result == FrameReader::Result::kEof) {
            break;
        }
        if (result == FrameReader::Result::kOversized) {
            const db::json response =
                error_response(nullptr, -32700, "Parse error: message too large");
            if (!write_frame(response)) {
                break;
            }
            continue;
        }
        std::optional<db::json> response;
        try {
            response = server.handle_frame(frame);
        } catch (...) {
            response = error_response(nullptr, -32700, "Parse error");
        }
        if (response.has_value() && !write_frame(*response)) {
            break;  // stdout is gone: fail open and end the session
        }
    }
    server.close();
    return 0;
}

}  // namespace crow::mcp
