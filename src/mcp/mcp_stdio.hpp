#pragma once

// mcp_stdio.hpp - the stdio MCP server of Crow Brain v2 (contract S7).
//
// Native twin of core/crow_mcp_stdio.py. JSON-RPC 2.0 over newline-delimited
// UTF-8 on stdin/stdout: protocol 2025-03-26, server identity crow-memory
// 1.5.0, exactly three tools (crow_recall / crow_ingest / crow_admin) and two
// prompts (crow_memory_bias / crow_evolved_rules), backed by one Database
// instance that is opened on <CROW_HOME> when the process starts and closed
// when stdin reaches EOF.
//
// This unit owns only src/mcp/mcp_stdio.hpp and src/mcp/mcp_stdio.cpp. It
// never edits the database header, never prints outside the NDJSON contract,
// and never exits nonzero because of a hostile frame: one bad frame yields a
// -32700 parse error and the loop keeps serving (SEC-4).
//
// Public surface (what src/main.cpp needs and nothing more):
//
//   int crow::mcp::serve_stdio();
//
// StdioServer is exposed so a test can drive the same dispatch in-process
// without touching the real stdin/stdout.

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "db/crow_db.hpp"
#include "version.hpp"

namespace crow::mcp {

// Frozen protocol identity, copied from the oracle module constants.
inline constexpr std::string_view kProtocolVersion = "2025-03-26";
inline constexpr std::string_view kServerName = "crow-memory";
inline constexpr std::string_view kServerVersion = CROW_VERSION;

// SEC-4 frame guards. A single stdin line longer than kMaxFrameBytes is
// drained and answered with -32700; a frame whose bracket nesting exceeds
// kMaxFrameDepth is refused before the DOM is built, which is what keeps a
// 200k-deep frame from exhausting the process stack.
inline constexpr std::size_t kMaxFrameBytes = 8u * 1024u * 1024u;
inline constexpr std::size_t kMaxFrameDepth = 1000;

// The serve loop. Opens the database (fail-open: an unopenable database still
// answers initialize / ping / tools/list and reports the failure as -32603 on
// the database-backed methods), pumps newline-delimited frames until EOF, and
// always returns 0.
int serve_stdio();

// One MCP process. Owns the Database; handle_frame/handle_message are pure
// dispatch and never touch stdin/stdout.
class StdioServer {
public:
    // Protocol-level failure: answered as a JSON-RPC error object.
    struct RpcError {
        int code;
        std::string message;
    };
    // Tool-level failure: answered as MCP content with isError=true, exactly
    // like the oracle's _ToolError.
    struct ToolError {
        std::string message;
    };

    // `options.home` empty resolves CROW_HOME / ~/.crow-memory, exactly like
    // the oracle's _home().
    explicit StdioServer(db::OpenOptions options = {});
    ~StdioServer();

    StdioServer(const StdioServer&) = delete;
    StdioServer& operator=(const StdioServer&) = delete;

    // One raw frame (no trailing newline) -> the response to emit, or
    // std::nullopt when the frame must stay silent (notifications, blank
    // lines). A frame that is not valid JSON, is nested too deeply, or is not
    // an object yields the matching error response instead of throwing.
    [[nodiscard]] std::optional<db::json> handle_frame(std::string_view frame);

    // One already-decoded message -> response, or std::nullopt for silence.
    [[nodiscard]] std::optional<db::json> handle_message(const db::json& message);

    // False when the database could not be opened; database_error() then
    // carries the reason the -32603 responses name.
    [[nodiscard]] bool database_ready() const noexcept { return db_ != nullptr; }
    [[nodiscard]] const std::string& database_error() const noexcept {
        return db_error_;
    }

    void close() noexcept;

private:
    [[nodiscard]] db::Database& require_database();
    [[nodiscard]] static bool is_known_method(std::string_view method);
    [[nodiscard]] db::json dispatch(std::string_view method, const db::json& params);
    [[nodiscard]] db::json initialize();
    [[nodiscard]] db::json tools_call(const db::json& params);
    [[nodiscard]] db::json prompts_get(const db::json& params);

    [[nodiscard]] std::vector<db::json> tool_recall(const db::json& arguments);
    [[nodiscard]] std::vector<db::json> tool_ingest(const db::json& arguments);
    [[nodiscard]] std::vector<db::json> tool_admin(const db::json& arguments);

    [[nodiscard]] std::string raw_prompt_text();
    [[nodiscard]] std::string evolved_rules_prompt();
    [[nodiscard]] std::string bias_prompt();

    std::unique_ptr<db::Database> db_;
    std::string db_error_;
};

}  // namespace crow::mcp
