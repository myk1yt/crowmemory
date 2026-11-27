#pragma once

// cli/hooks.hpp - lifecycle hook adapter of Crow Brain v2 (contract S6).
//
// Native twin of the hook half of core/crow_cli.py. Three events
// (`session-start`, `pre-invocation`, `post-tool`) x five output formats
// (`agy`, `claude`, `kimi`, `cursor`, `text`) are served by one process that an
// AI coding assistant spawns on its own hot path. That placement dictates the
// single most important rule in this file: a hook never fails the host.
// Malformed stdin, an unwritable CROW_HOME, a locked database, a missing model
// or an unexpected C++ exception all degrade to "nothing to inject" with exit
// code 0, and diagnostics go to stderr only when CROW_DEBUG is set.
//
// This unit owns only:
//   * argv parsing for `crow hook <event> [--format <fmt>]`
//   * stdin payload loading (JSON object or fail-open `{}`)
//   * the three hook events and their exact stdout envelopes
//   * the two dedup/ledger state files and their formats
//   * post-tool build/test signal extraction and auto-ingest
//
// It does NOT own the database, the sanitizer, the tokenizer or the platform
// layer: it calls them. It does not own the CLI dispatch table either - main()
// calls run_hook_command() and maps the returned exit code.
//
// Fail-open is delegated to the caller: run_hook() swallows every exception and
// reports exit code 0, and main() is still expected to wrap the call, because a
// process that cannot even reach the catch block (stack exhaustion, a throwing
// terminate handler) must not turn into a host-agent failure either.
//
// Every constant here is a frozen copy of the Python oracle so a later unit
// cannot retune them locally.

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace crow::cli {

// ---------------------------------------------------------------------------
// Frozen contract constants (oracle core/crow_cli.py)
// ---------------------------------------------------------------------------

inline constexpr std::string_view kHookEvents[3] = {"session-start", "pre-invocation",
                                                    "post-tool"};
inline constexpr std::string_view kHookFormats[5] = {"agy", "claude", "kimi", "cursor",
                                                     "text"};

// State files inside CROW_HOME. Their names are part of the contract: a
// v1.5.0 Python install and this binary must read each other's state.
inline constexpr std::string_view kDedupFileName = ".last_inject.json";
inline constexpr std::string_view kLedgerFileName = ".last_ingest.json";

// Top-k of the two-tier bias block a hook renders.
inline constexpr int kProjectTopK = 3;
// `conversations` entries kept in .last_inject.json, least-recent-first.
inline constexpr std::size_t kDedupConversationsMax = 20;
// Command key cap and failure-detail cap of the post-tool auto-ingest.
inline constexpr std::size_t kCommandMaxChars = 300;
inline constexpr std::size_t kDetailMaxChars = 240;
// Value cap of the auto-ingested row: detail cap + the "Build/test ..." headroom.
inline constexpr std::size_t kValueMaxChars = kDetailMaxChars + 60;
// Ledger entry lifetime, and the freshness window that suppresses a repeated
// success. The window is GRACE_SECONDS of the database layer (3600 s).
inline constexpr double kLedgerTtlSeconds = 86400.0;

// ---------------------------------------------------------------------------
// Public surface
// ---------------------------------------------------------------------------

// Parsed `crow hook <event> [--format <fmt>]`.
struct HookArgs {
    std::string event;
    std::string format = "text";
};

// What a hook wants to say. `payload` is the exact byte sequence for stdout
// (empty means "print nothing"), and `exit_code` is 0 for every hook outcome
// including the fail-open ones.
struct HookOutcome {
    int exit_code = 0;
    std::string payload;
};

[[nodiscard]] bool is_hook_event(std::string_view event) noexcept;
[[nodiscard]] bool is_hook_format(std::string_view format) noexcept;

// Parses the argv tail that follows the `hook` subcommand word, i.e.
// `{"<event>", "--format", "<fmt>"}` in any order (the program name and the
// `hook` word itself are not part of it). Returns false and fills `error` with
// a one-line usage message when the event is unknown, the format is unknown,
// an option is missing its value, or an unknown option or extra positional
// argument is present.
[[nodiscard]] bool parse_hook_args(const std::vector<std::string>& argv, HookArgs& out,
                                   std::string& error);

// Runs one hook end to end and returns what main() should print. Never throws;
// any failure is swallowed into exit code 0 with an empty payload (or the
// fail-open envelope for agy/claude post-tool), and a CROW_DEBUG traceback goes
// to stderr.
[[nodiscard]] HookOutcome run_hook(const HookArgs& args);

// The single call main() makes for the `hook` subcommand: parse, run, write the
// payload to `out` and return the process exit code (0 for every hook outcome,
// 2 for a usage error, which is the only non-zero code a hook can produce).
// `argv` is the tail after the `hook` word, exactly as parse_hook_args expects.
// `err` receives the usage message and, under CROW_DEBUG, the swallowed
// failure. Either stream may be null.
[[nodiscard]] int run_hook_command(const std::vector<std::string>& argv, std::FILE* out,
                                   std::FILE* err);

}  // namespace crow::cli
