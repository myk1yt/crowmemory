#pragma once

// installer.hpp - the built-in `crow install` command of Crow Brain v2.
//
// Native twin of scripts/install_plugin.py (706 lines, the Zero-Python
// replacement target). One process, no interpreter, no subprocess: this unit
// copies the running binary into <CROW_HOME>/bin, installs the encoder model
// with a SHA-256 manifest, deploys the eight adapter targets into their tool
// config locations, and migrates a legacy value_bank.json through the native
// crow::db::migrate() API - all best effort, idempotent, non-destructive, and
// always exiting 0 except for a usage error (exit 2).
//
// This unit owns only src/install/installer.hpp and src/install/installer.cpp.
// It never edits adapters/, never invokes a Python runtime, and never calls a
// Win32/POSIX API directly: paths, atomic replace, digests and clocks all come
// from the platform layer, JSON from nlohmann, migration from db/crow_migrate.
//
// Oracle parity (scripts/install_plugin.py line references):
//
//   * Eight tool targets in fixed order: generic, antigravity, kimi-code,
//     claude-code, cursor, cline, codex, zoo-code (install_plugin.py:42-43).
//   * Flags: --tools/--home/--no-migrate/--force-migrate/--src-json
//     (:625-636) plus --deploy-home (implementation-plan D8, mirrors
//     CROW_DEPLOY_HOME for test isolation). Unknown tool or option exits 2
//     before any output (:641-644); --help exits 0.
//   * Merge markers are frozen and deliberately keep the word "v2"
//     (install_plugin.py:48-51): renaming them would break idempotency on
//     already-installed clients.
//   * Deploy primitives: context-aware token rewrite (string escaping plus
//     shell quoting in command contexts, failing closed on unquotable
//     command paths - R3-C2/R3-S2, a deliberate divergence from the oracle's
//     backslash-only doubling), timestamped backups with a same-second
//     counter (R2-10), atomic replace through the platform state machine,
//     CRLF-insensitive unchanged compare, symlink write-through, and the
//     marked-block edge cases (lone begin repair, stray end strip, non-UTF-8
//     skip).
//   * The Cursor hooks.json merge recognizes Crow's own entries by command
//     text and replaces them in place so foreign entries and events survive;
//     the native port accepts BOTH the legacy `crow_cli.py` spelling and a
//     native `crow[.exe] hook ...` invocation (upgrade path, R2 trap).
//   * Per-target isolation: one broken user config marks that tool FAILED
//     (non-fatal) and never aborts the others; the process still exits 0 and
//     prints `Partial install: N/M ...` (:670-693, :702).
//   * Migration is in-process through crow::db::migrate() with apply=true,
//     force_migrate from --force-migrate, and the repository
//     memory/system_prompt.md as the prompt seed; every failure is logged as
//     `migrate   FAILED (non-fatal)` and never changes the exit code
//     (:466-489, :679-684).
//
// Native additions (binding, implementation-plan "Installer and adapters" and
// round-1/round-2 addenda):
//
//   * The binary is atomically copied to <CROW_HOME>/bin/crow.exe (Windows)
//     or crow (POSIX); <CROW_BIN> in a template is rewritten to that absolute
//     path with context-aware escaping: full string escaping inside JSON,
//     TOML and .cmd payloads, plus shell quoting when the token sits in a
//     hook command, so spaced home/deploy paths stay executable (R3-C2).
//   * Legacy template commands `python <CROW_HOME>/{bin,core}/crow_cli.py`
//     and the MCP spawn `"command": "python", "args": ["<CROW_HOME>/
//     {bin,core}/crow_mcp_stdio.py"]` are rewritten to the native binary
//     (`<CROW_BIN> hook ...` and `<CROW_BIN> serve-stdio`), so a template
//     tree that has not been migrated yet still deploys a Zero-Python config.
//   * Installed model files are SHA-256 verified against the pinned
//     implementation-plan digests, recorded in <CROW_HOME>/models/manifest.json
//     (deterministic content: a re-run writes byte-identical manifest bytes),
//     and a source whose digest does not match is NOT copied over a good
//     installed file (fail closed to the hash encoder, never fatal here).
//   * --src-json resolution order (D5): explicit flag -> $CROW_SRC_JSON ->
//     <exe_dir>/../memory/value_bank.json -> <exe_dir>/memory/value_bank.json
//     -> an upward search for memory/value_bank.json -> <CROW_HOME>/
//     value_bank.json. No candidate found logs
//     `migrate   {"migrated":false,"reason":"src_missing"}` and exits 0.

#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace crow::install {

// ---------------------------------------------------------------------------
// Frozen contract constants (oracle scripts/install_plugin.py)
// ---------------------------------------------------------------------------

// The eight deploy targets, in oracle order. `--tools all` and the default
// both mean exactly this list.
inline constexpr std::string_view kTools[8] = {"generic",  "antigravity", "kimi-code",
                                               "claude-code", "cursor",   "cline",
                                               "codex",    "zoo-code"};

// Marked-block delimiters. The "v2" spelling is intentional and frozen:
// installed clients already carry these exact bytes, and renaming them would
// append a second block instead of replacing the first (agent-version-rename).
inline constexpr std::string_view kTomlMarkBegin = "# >>> crow-memory hooks v2 >>>";
inline constexpr std::string_view kTomlMarkEnd = "# <<< crow-memory hooks v2 <<<";
inline constexpr std::string_view kMdMarkBegin = "<!-- >>> crow-memory v2 >>> -->";
inline constexpr std::string_view kMdMarkEnd = "<!-- <<< crow-memory v2 <<< -->";

// Identity used to recognize Crow's own entries inside a shared hooks.json.
// The legacy spelling stays; is_crow_hook_command() also accepts the native
// binary spelling so a Python-era install upgrades in place without leaving
// duplicate hooks behind.
inline constexpr std::string_view kHookMarkerLegacy = "crow_cli.py";

// MCP server key merged into every mcpServers container.
inline constexpr std::string_view kMcpServerKey = "crow-memory";

// The subcommand word main.cpp dispatches on.
inline constexpr std::string_view kInstallCommand = "install";

// The installed binary file name: crow.exe on Windows, crow elsewhere.
[[nodiscard]] std::string binary_file_name();

// The default tool list, in kTools order. InstallOptions::tools starts from
// this, and `--tools all` assigns it.
[[nodiscard]] std::vector<std::string> default_tools();

// True when `tool` is one of the eight known targets (case-sensitive after
// the parser lowercases the flag value, exactly like the oracle).
[[nodiscard]] bool is_known_tool(std::string_view tool);

// ---------------------------------------------------------------------------
// Options and report
// ---------------------------------------------------------------------------

// Everything `crow install` accepts. parse_install_args() is the only
// intended producer for CLI use; the defaults are a full `all` install with
// both roots taken from the environment (CROW_HOME / CROW_DEPLOY_HOME) and
// the migration enabled, matching the oracle defaults.
struct InstallOptions {
    // Resolved tool list. Empty means "no deploy targets" (the oracle's
    // `--tools ","`), NOT "all": parse_install_args() always fills this.
    std::vector<std::string> tools = default_tools();

    // nullopt -> platform::crow_home() (CROW_HOME or ~/.crow-memory).
    std::optional<std::filesystem::path> home;

    // nullopt -> $CROW_DEPLOY_HOME, else the user home directory. The
    // --deploy-home flag wins over the environment (implementation-plan D8).
    std::optional<std::filesystem::path> deploy_home;

    bool no_migrate = false;    // skip the v1 -> v2 migration entirely
    bool force_migrate = false; // bypass <home>/.migrated_v1.json

    // nullopt -> the D5 resolution chain documented at the top of this file.
    std::optional<std::filesystem::path> src_json;

    // argv[0] of the running process. Used as the source of the atomic binary
    // copy and as the anchor for finding the repository payload (adapters/,
    // models/, memory/) by walking up from its directory. main.cpp must pass
    // it; empty means "unknown" and the binary copy is skipped with a log
    // line instead of failing the install.
    std::filesystem::path executable;

    // Set by the parser for --help/-h: run_install() then renders
    // install_usage() and performs no work.
    bool help = false;
};

// What an install produced. `output` is the complete human report (banner,
// step log, optional Partial-install line, next steps) ready for stdout;
// `error` carries a usage message for stderr and is empty otherwise.
struct InstallReport {
    // 0 for every install outcome including total deploy failure; 2 only for
    // a usage error (unknown tool/option/missing value) - the same contract
    // as the oracle's argparse.
    int exit_code = 0;
    std::string output;
    std::string error;
    // Tools whose deployer raised; drives the `Partial install: N/M` line.
    std::vector<std::string> failed_tools;
};

// The tokens after the `install` word, in any order. Returns false and fills
// `error` with a one-line message when an option is missing its value, an
// unknown option or extra positional is present, or a tool name is unknown.
// On success `out` holds the parsed options (help flag included).
[[nodiscard]] bool parse_install_args(const std::vector<std::string>& args,
                                      InstallOptions& out, std::string& error);

// The `crow install --help` text (usage, all six options, tool list, and the
// repository identity line).
[[nodiscard]] std::string install_usage();

// Runs a full install and returns the report. Never throws: infrastructure
// failures land in `output` as non-fatal log lines with exit_code 0. The
// caller (main.cpp) prints `output` to stdout and `error` to stderr.
[[nodiscard]] InstallReport run_install(const InstallOptions& options);

// The single call main.cpp makes for the `install` subcommand: parses
// `argv_tail` (the tokens after `install`), resolves `executable` (argv[0]),
// runs the install, writes `output` to `out` (usage errors to `err`) and
// returns the process exit code (0 or 2).
[[nodiscard]] int run_install_command(const std::vector<std::string>& argv_tail,
                                      const std::filesystem::path& executable,
                                      std::FILE* out, std::FILE* err);

// ---------------------------------------------------------------------------
// Shared helpers (exposed for scratch verification and future tests)
// ---------------------------------------------------------------------------

// True when a hooks.json `command` string points at Crow Memory itself:
// either the legacy spelling containing `crow_cli.py`, or a native
// `<...>/crow[.exe] hook ...` invocation. Never matches foreign commands
// such as `crow-metrics ...` - the token must be a whole path segment and
// `hook` must follow it. Non-command text (args arrays, prose) is the
// caller's responsibility; this function only looks at the command string.
[[nodiscard]] bool is_crow_hook_command(std::string_view command);

// The token rewrite every template payload goes through, in this order:
//   1. legacy `python <CROW_HOME>/{bin,core}/crow_cli.py` -> `<CROW_BIN>`
//   2. legacy MCP spawn `"command": "python"` + crow_mcp_stdio.py args ->
//      `"command": "<CROW_BIN>"` + `"args": ["serve-stdio"]` (only in
//      payloads that mention crow_mcp_stdio, i.e. MCP configs)
//   3. `<CROW_HOME>` -> home
//   4. `<CROW_BIN>`   -> binary path
// `escape` is true for .json/.toml/.cmd payloads (double-quoted string
// context) and false for markdown/plain text. Escaping is context-aware
// (R3-C2/R3-S2, a deliberate divergence from the oracle's backslash-only
// doubling):
//   * escape=false: the raw path, exactly like the oracle.
//   * escape=true, token ends the string (mcp.json "command", env values):
//     full string escaping (backslash, quote, control characters) with no
//     shell quoting - the value is an argv element, not a command line.
//   * escape=true, token followed by whitespace (hook command strings):
//     the path is additionally wrapped in platform shell quotes ("..." on
//     Windows, '...' on POSIX) so a spaced home/deploy path stays one shell
//     token. A command path containing the platform quote character or a
//     control character cannot be made safe and fails closed: the function
//     throws and the deploy target is marked FAILED (non-fatal) instead of
//     writing an injectable payload.
// A re-run is byte-identical because the substitution is a pure function of
// the resolved paths, and is_crow_hook_command() recognizes the quoted
// command form so upgrades replace earlier unquoted installs in place.
[[nodiscard]] std::string rewrite_template_tokens(std::string text,
                                                  std::string_view home_utf8,
                                                  std::string_view bin_utf8,
                                                  bool escape);

}  // namespace crow::install
