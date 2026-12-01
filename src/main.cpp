// src/main.cpp - CLI dispatcher of Crow Brain v2 (contract S6/S7/S10).
//
// Native twin of the argparse surface of core/crow_cli.py plus the two
// additions the handoff spec requires: `--version` (spec 6.1-1) and the
// built-in `install` command (spec 6.1-2). One entry point serves every
// adapter and every script, so the exit-code table is the contract:
//
//   0  success. Hooks always exit 0, including every fail-open path.
//   1  runtime failure: {"status":"error","error":"<kind>: <msg>}" on stdout.
//   2  usage error: one line on stderr, stdout stays empty.
//
// This unit owns only src/main.cpp. It parses argv (the argparse-equivalent
// usage gate), emits compact UTF-8 JSON on stdout, and delegates:
//   hook              -> crow::cli::run_hook_command   (src/cli/hooks)
//   recall/ingest/admin -> crow::db::Database          (src/db)
//   migrate           -> crow::db::migrate             (src/db/crow_migrate)
//   serve-stdio       -> crow::mcp::serve_stdio        (src/mcp)
//   install           -> crow::install::install        (src/install)
//
// Brain wiring, through existing public APIs only (no other module is edited
// for this):
//   * `crow ingest` fills IngestOptions.key_vec / val_vec from the process
//     encoder when CROW_BRAIN is on. The ingest unit then folds those blobs
//     into the register centroid via brain::observe_ingest, so the online
//     centering EMA is live on the CLI write path. Titans scores that same
//     event before the EMA update, and saves its state on successful ingest.
//   * `crow hook session-start` runs the automatic CLS consolidation trigger
//     before the hook through brain::consolidate_if_due (src/brain/crow_sleep):
//     due only when >=32 new episodes exist and the previous consolidation is
//     >=24 h old, one 5 ms hook-budget measurement, and the body resets the
//     episode counter plus the last_sleep_at stamp inside its own single
//     short write transaction. Fail-open: any failure leaves the hook
//     envelope and its exit code untouched.
// Both wirings are gated on CROW_BRAIN != 0, so CROW_BRAIN=0 keeps the exact
// legacy text-only behaviour. T7 surface guard: every CLI database open runs
// prepare_neural_space (the explicit hash->model promotion open-maintenance
// leaves to a surface) except the read-only coverage admin action (R5-02),
// and vectors/Titans attach only while
// brain::vector_space_writable proves this process writes the home's active
// encoder space; hooks never vector-migrate (bounded 250 ms opens).
//
// stdout carries machine-readable output only; diagnostics go to stderr
// (CROW_DEBUG adds the failure line there). Every write is LF-only UTF-8: on
// Windows the standard streams are put in binary mode and the console code
// page is set to UTF-8 before anything is printed.

#include "version.hpp"

#include "brain/crow_brain.hpp"
#include "brain/crow_sleep.hpp"
#include "brain/crow_titans.hpp"
#include "cli/hooks.hpp"
#include "db/crow_db.hpp"
#include "db/crow_migrate.hpp"
#include "install/installer.hpp"
#include "mcp/mcp_stdio.hpp"
#include "platform/crow_platform.hpp"
#include "text/crow_sanitize.hpp"
#include "text/crow_text.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <cerrno>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using crow::db::json;

// ---------------------------------------------------------------------------
// Exit codes (oracle core/crow_cli.py main())
// ---------------------------------------------------------------------------

constexpr int kExitOk = 0;
constexpr int kExitRuntime = 1;
constexpr int kExitUsage = 2;

constexpr char kUsage[] =
    "crow " CROW_VERSION " - Crow Memory, native synaptic memory for AI coding assistants\n"
    "\n"
    "Usage:\n"
    "  crow --version\n"
    "  crow <command> [options]\n"
    "\n"
    "Commands:\n"
    "  hook          lifecycle hook adapter: session-start, pre-invocation, post-tool\n"
    "  recall        query the memory bank\n"
    "  ingest        store one experience\n"
    "  admin         administrative operations\n"
    "  migrate       import a legacy value_bank.json\n"
    "  install       install the binary, MCP entry, hooks and encoder model\n"
    "  serve-stdio   MCP JSON-RPC 2.0 server over stdio\n"
    "\n"
    "Exit codes: 0 ok, 1 runtime failure, 2 usage error (hooks always exit 0).\n";

// Frozen copies of the oracle choice lists (core/crow_cli.py:51-52 and the
// argparse `choices=` tuples), so a drift here is a deliberate edit. The
// native-only `coverage` action (plan v3 U3) is the intentional extension:
// the retired Python CLI stays frozen at the eight oracle actions and keeps
// rejecting `coverage` as unknown (pinned inside the tracked
// tests/test_crow_cli.py boundary class; R5-01).
constexpr std::string_view kAdminActions[9] = {
    "coverage",    "diagnostics", "drift",       "prompt", "backup",
    "evolve",      "project_info", "delete", "purge"};
constexpr std::string_view kDomains[3] = {"code", "life", "all"};
constexpr std::string_view kRecallFormats[2] = {"hint", "bias_block"};

// CLS consolidation trigger (plan addendum "CLS triggers"). The schedule
// constants live in the crow_sleep unit (brain::kConsolidationMinEpisodes /
// brain::kConsolidationMinIntervalSeconds); main only carries the hook-time
// budget measurement. An episode is a newly inserted memories row (the
// ingest unit increments brain_meta.episodes_since_sleep on insertion only).
constexpr auto kConsolidationBudget = std::chrono::milliseconds(5);

// ---------------------------------------------------------------------------
// Choice helpers
// ---------------------------------------------------------------------------

template <std::size_t N>
[[nodiscard]] bool in_list(const std::string& value,
                           const std::string_view (&list)[N]) noexcept {
    for (const std::string_view entry : list) {
        if (entry == value) {
            return true;
        }
    }
    return false;
}

// The same budget the migrate unit and the hook parser use: every surface
// that parses untrusted JSON shares one cap.
constexpr std::size_t kArgsNestingCap = 200;

[[nodiscard]] bool is_register(const std::string& value) noexcept {
    return in_list(value, crow::db::kRegisters);
}

[[nodiscard]] bool is_register_or_all(const std::string& value) noexcept {
    return value == "all" || is_register(value);
}

// ---------------------------------------------------------------------------
// Argv token walking (argparse-equivalent validation)
// ---------------------------------------------------------------------------

// "--name=value" splits into its parts; every other token passes through as a
// bare name (option or positional).
struct OptionToken {
    std::string name;  // "--name" for an option token, else the raw token
    std::string inline_value;
    bool has_inline = false;
    bool is_double_dash = false;
};

[[nodiscard]] OptionToken split_option(const std::string& token) {
    OptionToken out;
    if (token.rfind("--", 0) == 0) {
        out.is_double_dash = true;
        const std::size_t eq = token.find('=');
        if (eq != std::string::npos) {
            out.name = token.substr(0, eq);
            out.inline_value = token.substr(eq + 1);
            out.has_inline = true;
        } else {
            out.name = token;
        }
    } else {
        out.name = token;
    }
    return out;
}

// The value of an option must not look like another option: a `--name` token
// is refused, and so is the one short flag `-h`. Single-dash tokens such as
// `-inf` or `-1` are consumed as values, because the contract test requires
// `--polarity -inf` to reach the engine and fail as a runtime error (exit 1)
// instead of dying in the parser.
[[nodiscard]] bool looks_like_option(const std::string& token) noexcept {
    if (token.size() < 2 || token[0] != '-') {
        return false;
    }
    return token[1] == '-' || token == "-h";
}

struct Cursor {
    const std::vector<std::string>& tokens;
    std::size_t index = 0;
    std::string error;

    explicit Cursor(const std::vector<std::string>& argv) noexcept : tokens(argv) {}

    [[nodiscard]] bool has() const noexcept { return error.empty() && index < tokens.size(); }
    [[nodiscard]] std::string take() { return tokens[index++]; }

    // Consumes the value that follows an option name.
    bool value(const char* name, std::string& out) {
        if (index >= tokens.size() || looks_like_option(tokens[index])) {
            if (error.empty()) {
                error = std::string("option ") + name + " requires a value";
            }
            return false;
        }
        out = tokens[index++];
        return true;
    }

    void fail(std::string message) {
        if (error.empty()) {
            error = std::move(message);
        }
    }
};

// ---------------------------------------------------------------------------
// Numeric parsing (Python int()/float() surface on argv)
// ---------------------------------------------------------------------------

[[nodiscard]] std::string trim_ascii(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end &&
           std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
        ++begin;
    }
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return text.substr(begin, end - begin);
}

[[nodiscard]] bool parse_int(const std::string& raw, long long& out) {
    const std::string text = trim_ascii(raw);
    if (text.empty()) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const long long value = std::strtoll(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0' || errno == ERANGE) {
        return false;
    }
    out = value;
    return true;
}

[[nodiscard]] bool parse_double(const std::string& raw, double& out) {
    const std::string text = trim_ascii(raw);
    if (text.empty()) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || *end != '\0') {
        return false;
    }
    // Python float() turns an out-of-range literal into inf, not an error, so
    // ERANGE is deliberately not consulted here.
    out = value;
    return true;
}

// ---------------------------------------------------------------------------
// Output helpers
// ---------------------------------------------------------------------------

void print_usage(std::FILE* out) { std::fputs(kUsage, out); }

[[nodiscard]] int usage_error(const std::string& message) {
    std::fprintf(stderr, "crow: %s\n", message.c_str());
    return kExitUsage;
}

// Compact JSON, LF only, raw UTF-8 (Korean never becomes \uXXXX). Invalid
// UTF-8 inside a value degrades to U+FFFD instead of aborting the write, so a
// corrupt row can never turn a report into a crash.
void emit_json(const json& value) {
    std::fputs(
        value.dump(-1, ' ', false, json::error_handler_t::replace).c_str(),
        stdout);
    std::fputc('\n', stdout);
}

// Human-readable block emission is the installer's responsibility: its
// run_install_command() writes `output` and `error` to the streams itself.

void debug_line(const std::string& message) {
    if (!crow::platform::getenv_trimmed("CROW_DEBUG").empty()) {
        std::fprintf(stderr, "crow: %s\n", message.c_str());
    }
}

// ---------------------------------------------------------------------------
// T7 surface guard: active-space preparation (CLI only)
// ---------------------------------------------------------------------------

// The one vector migration a CLI surface may run. The admin-timeout open has
// already executed the T6 open-maintenance reconciliation, which handles every
// automatic identity state; the single state it deliberately leaves untouched
// is an explicit `hash`-identity home, which keeps that identity until a
// surface promotes it (T6 handoff). This call is that promotion, so a CLI
// neural use (recall's neural channel, ingest's vectors/Titans, admin evolve's
// consolidation) never runs against a space the process encoder cannot prove.
// Hooks never call it: their 250 ms busy timeout marks a bounded open, which
// must only ever run the model-independent token migration (plan L19/L20).
// Fail-open: a promotion fault leaves the bank serving lexically with neural
// state dark; the migration unit records migration_pending and a later open
// retries.
void prepare_neural_space(crow::db::Database& db) {
    if (!crow::brain::brain_enabled()) {
        return;
    }
    try {
        if (crow::brain::vector_space_writable(db)) {
            return;  // steady state: the process encoder owns this space
        }
        const std::optional<std::string> identity =
            crow::brain::home_vector_identity(db);
        if (!identity.has_value() || *identity != "hash") {
            return;  // every other mismatch is open-maintenance's job (T6)
        }
        if (crow::brain::shared_encoder().backend() ==
            crow::brain::EncoderBackend::Hash) {
            return;  // no usable model: never re-embed, never contaminate
        }
        (void)crow::db::migrate_vector_space(db);
    } catch (...) {
        debug_line("hash vector-space promotion failed; neural state stays dark");
    }
}

// Maps any escaped exception onto the runtime-failure row of the exit-code
// table. Must only be called from inside a catch clause (it rethrows to
// classify), and DbError keeps the oracle's "<kind>: <message>" wording.
[[nodiscard]] int report_runtime_error() {
    try {
        throw;
    } catch (const crow::db::DbError& error) {
        emit_json(error.to_error_json());
        debug_line(error.to_error_json().dump());
    } catch (const std::exception& error) {
        json payload;
        payload["status"] = "error";
        payload["error"] = std::string("Exception: ") + error.what();
        emit_json(payload);
        debug_line(payload.dump());
    } catch (...) {
        json payload;
        payload["status"] = "error";
        payload["error"] = "Exception: unknown error";
        emit_json(payload);
        debug_line(payload.dump());
    }
    return kExitRuntime;
}

// ---------------------------------------------------------------------------
// Default migration sources
// ---------------------------------------------------------------------------

// The Python CLI anchors --src-json/--src-prompt at the repository that
// contains its own file. This binary has no file anchor, so both resolve
// against the working directory first and then its parent: a checkout run from
// the repo root or from build/ finds the same files the oracle would.
[[nodiscard]] std::optional<std::filesystem::path> first_existing(
    const char* relative, const char* parent_relative) {
    const std::filesystem::path direct(relative);
    if (crow::platform::file_exists(direct)) {
        return direct;
    }
    const std::filesystem::path parent(parent_relative);
    if (crow::platform::file_exists(parent)) {
        return parent;
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// Automatic CLS consolidation trigger (hook session-start only)
// ---------------------------------------------------------------------------

// Runs the consolidation due-check on `hook session-start`. Design:
//   * one hook-timeout (250 ms) database open, fail-open on any error;
//   * due == episodes_since_sleep >= 32 AND now - last_sleep_at >= 86400 s
//     (a missing last_sleep_at reads as epoch 0), evaluated inside the
//     crow_sleep unit so the schedule and the body can never drift apart;
//   * the body stamps last_sleep_at and resets the episode counter in the
//     same short write transaction as the consolidation work, so a failed
//     run never leaves stale external bookkeeping behind;
//   * the whole call is measured against the 5 ms hook budget. The body is
//     bounded by construction (at most kSleepMaxEpisodes rows and
//     kSleepMaxRowVisits cosine comparisons), so the budget cannot be
//     missed by data volume; a miss is surfaced through CROW_DEBUG only,
//     never by blocking the hook. The read/cluster/plan phase runs before
//     any write transaction opens and carries the deadline: an over-budget
//     run skips the write entirely, so no promotion, prune, recenter, or
//     stamp is half-applied, and the untouched due counters make the next
//     session-start retry the consolidation.
void consolidate_session_start_if_due() {
    if (!crow::brain::brain_enabled()) {
        return;
    }
    try {
        crow::db::OpenOptions options;
        options.busy_timeout_ms = crow::db::kBusyTimeoutHookMs;
        crow::db::Database db(options);

        const auto started = std::chrono::steady_clock::now();
        (void)crow::brain::consolidate_if_due(db, crow::platform::now_seconds());
        if (std::chrono::steady_clock::now() - started > kConsolidationBudget) {
            debug_line("session-start consolidation exceeded the 5 ms budget");
        }
    } catch (...) {
        // Fail-open: consolidation is never allowed to affect the hook.
    }
}

// ---------------------------------------------------------------------------
// Subcommands
// ---------------------------------------------------------------------------

[[nodiscard]] int run_hook(const std::vector<std::string>& tail) {
    // The due-check runs only for a syntactically valid session-start: a
    // usage error must not leave database side effects behind.
    crow::cli::HookArgs parsed;
    std::string parse_error;
    if (crow::cli::parse_hook_args(tail, parsed, parse_error) &&
        parsed.event == "session-start") {
        consolidate_session_start_if_due();
    }
    try {
        return crow::cli::run_hook_command(tail, stdout, stderr);
    } catch (...) {
        // Fail-open, twice over: run_hook already swallows everything, and a
        // hook must never fail its host agent even if that guard itself is
        // bypassed (stack exhaustion, terminate handler).
        return kExitOk;
    }
}

[[nodiscard]] int run_recall(const std::vector<std::string>& tail) {
    crow::db::RecallOptions options;
    bool have_query = false;
    Cursor cursor(tail);
    while (cursor.has()) {
        const std::string raw = cursor.take();
        if (raw == "-h" || raw == "--help") {
            print_usage(stdout);
            return kExitOk;
        }
        const OptionToken token = split_option(raw);
        if (token.is_double_dash && token.name == "--query") {
            if (token.has_inline) {
                options.query = token.inline_value;
            } else if (!cursor.value("--query", options.query)) {
                break;
            }
            have_query = true;
            continue;
        }
        if (token.is_double_dash && token.name == "--register") {
            std::string value;
            if (token.has_inline) {
                value = token.inline_value;
            } else if (!cursor.value("--register", value)) {
                break;
            }
            if (!is_register_or_all(value)) {
                cursor.fail("argument --register: invalid choice: '" + value + "'");
                break;
            }
            options.reg = std::move(value);
            continue;
        }
        if (token.is_double_dash && token.name == "--domain") {
            std::string value;
            if (token.has_inline) {
                value = token.inline_value;
            } else if (!cursor.value("--domain", value)) {
                break;
            }
            if (!in_list(value, kDomains)) {
                cursor.fail("argument --domain: invalid choice: '" + value + "'");
                break;
            }
            options.domain = std::move(value);
            continue;
        }
        if (token.is_double_dash && token.name == "--top-k") {
            std::string value;
            if (token.has_inline) {
                value = token.inline_value;
            } else if (!cursor.value("--top-k", value)) {
                break;
            }
            long long parsed_value = 0;
            if (!parse_int(value, parsed_value)) {
                cursor.fail("argument --top-k: invalid int value: '" + value + "'");
                break;
            }
            options.top_k = static_cast<int>(parsed_value);
            continue;
        }
        if (token.is_double_dash && token.name == "--format") {
            std::string value;
            if (token.has_inline) {
                value = token.inline_value;
            } else if (!cursor.value("--format", value)) {
                break;
            }
            if (!in_list(value, kRecallFormats)) {
                cursor.fail("argument --format: invalid choice: '" + value + "'");
                break;
            }
            options.format = std::move(value);
            continue;
        }
        if (token.is_double_dash && token.name == "--project") {
            if (token.has_inline) {
                options.project = token.inline_value;
            } else {
                std::string value;
                if (!cursor.value("--project", value)) {
                    break;
                }
                options.project = std::move(value);
            }
            continue;
        }
        if (token.is_double_dash && token.name == "--strict-project") {
            if (token.has_inline) {
                cursor.fail("option --strict-project doesn't take a value");
                break;
            }
            options.strict_project = true;
            continue;
        }
        if (token.is_double_dash && token.name == "--no-stats") {
            if (token.has_inline) {
                cursor.fail("option --no-stats doesn't take a value");
                break;
            }
            options.track_stats = false;
            continue;
        }
        cursor.fail("unrecognized argument '" + raw + "'");
    }
    if (!cursor.error.empty()) {
        return usage_error(cursor.error);
    }
    if (!have_query) {
        return usage_error("missing required option --query");
    }

    try {
        crow::db::Database db;
        prepare_neural_space(db);
        emit_json(db.recall(options));
        return kExitOk;
    } catch (...) {
        return report_runtime_error();
    }
}

[[nodiscard]] int run_ingest(const std::vector<std::string>& tail) {
    crow::db::IngestOptions options;
    bool have_key = false;
    bool have_value = false;
    bool have_register = false;
    Cursor cursor(tail);
    while (cursor.has()) {
        const std::string raw = cursor.take();
        if (raw == "-h" || raw == "--help") {
            print_usage(stdout);
            return kExitOk;
        }
        const OptionToken token = split_option(raw);
        if (token.is_double_dash && token.name == "--key") {
            if (token.has_inline) {
                options.key = token.inline_value;
            } else if (!cursor.value("--key", options.key)) {
                break;
            }
            have_key = true;
            continue;
        }
        if (token.is_double_dash && token.name == "--value") {
            if (token.has_inline) {
                options.value = token.inline_value;
            } else if (!cursor.value("--value", options.value)) {
                break;
            }
            have_value = true;
            continue;
        }
        if (token.is_double_dash && token.name == "--register") {
            std::string value;
            if (token.has_inline) {
                value = token.inline_value;
            } else if (!cursor.value("--register", value)) {
                break;
            }
            if (!is_register(value)) {
                cursor.fail("argument --register: invalid choice: '" + value + "'");
                break;
            }
            options.reg = std::move(value);
            have_register = true;
            continue;
        }
        if (token.is_double_dash && token.name == "--polarity") {
            std::string value;
            if (token.has_inline) {
                value = token.inline_value;
            } else if (!cursor.value("--polarity", value)) {
                break;
            }
            double parsed_value = 0.0;
            if (!parse_double(value, parsed_value)) {
                cursor.fail("argument --polarity: invalid float value: '" + value + "'");
                break;
            }
            // nan/inf parse here on purpose: the engine rejects them with a
            // runtime error (exit 1), exactly like the oracle's float().
            options.polarity = parsed_value;
            continue;
        }
        if (token.is_double_dash && token.name == "--exit-code") {
            std::string value;
            if (token.has_inline) {
                value = token.inline_value;
            } else if (!cursor.value("--exit-code", value)) {
                break;
            }
            long long parsed_value = 0;
            if (!parse_int(value, parsed_value)) {
                cursor.fail("argument --exit-code: invalid int value: '" + value + "'");
                break;
            }
            constexpr long long kIntMax = 2147483647LL;
            if (parsed_value > kIntMax) {
                parsed_value = kIntMax;
            }
            if (parsed_value < -kIntMax) {
                parsed_value = -kIntMax;
            }
            options.exit_code = static_cast<int>(parsed_value);
            continue;
        }
        if (token.is_double_dash && token.name == "--user-edited") {
            if (token.has_inline) {
                cursor.fail("option --user-edited doesn't take a value");
                break;
            }
            options.user_edited = true;
            continue;
        }
        if (token.is_double_dash && token.name == "--project") {
            if (token.has_inline) {
                options.project = token.inline_value;
            } else {
                std::string value;
                if (!cursor.value("--project", value)) {
                    break;
                }
                options.project = std::move(value);
            }
            continue;
        }
        cursor.fail("unrecognized argument '" + raw + "'");
    }
    if (!cursor.error.empty()) {
        return usage_error(cursor.error);
    }
    if (!have_key) {
        return usage_error("missing required option --key");
    }
    if (!have_value) {
        return usage_error("missing required option --value");
    }
    if (!have_register) {
        return usage_error("missing required option --register");
    }

    try {
        // T7: open first. The open itself runs the bounded token migration and
        // the T6 identity reconciliation, and the write guard below can only be
        // answered against the open home.
        crow::db::Database db;
        prepare_neural_space(db);

        // Brain wiring: attach the encoder vectors the ingest unit stores and
        // folds into the register centroid (observe_ingest runs inside
        // Database::ingest after a successful insert). The vector encodes the
        // text as the engine stores it: scrubbed, and for values the same
        // 2000-code-point truncation the engine applies. The raw options are
        // handed over untouched so the oracle's single scrub pass stays byte
        // identical. T7 write guard: vectors are attached only when this
        // process provably writes the home's active encoder space
        // (brain::vector_space_writable, which includes CROW_BRAIN=0). During
        // pending/mismatch the text half still stores and the command still
        // exits 0; skipping the encode also keeps Titans and observe_ingest
        // from observing a space they may not write, so a hash projection can
        // never contaminate a model space.
        std::vector<float> key_vector;
        std::vector<float> value_vector;
        if (crow::brain::vector_space_writable(db)) {
            std::string key_text = crow::text::scrub_text(options.key);
            std::string value_text = crow::text::scrub_text(options.value);
            if (crow::text::code_point_count(value_text) > crow::db::kValueMaxChars) {
                value_text =
                    crow::text::smart_truncate(value_text, crow::db::kValueMaxChars);
            }
            const auto& encoder = crow::brain::shared_encoder();
            key_vector = encoder.encode_vector(key_text);
            value_vector = encoder.encode_vector(value_text);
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
            const auto gate = titans->observe(options.reg, key_vector, value_vector);
            if (!options.surprise) {
                options.surprise = gate.surprise;
            }
        }
        const json result = db.ingest(options);
        if (titans && (result.at("status") == "ingested" || result.at("status") == "merged")) {
            titans->flush();
        }
        emit_json(result);
        return kExitOk;
    } catch (...) {
        return report_runtime_error();
    }
}

[[nodiscard]] int run_admin(const std::vector<std::string>& tail) {
    std::string action;
    bool have_action = false;
    std::string args_text;
    bool have_args = false;
    Cursor cursor(tail);
    while (cursor.has()) {
        const std::string raw = cursor.take();
        if (raw == "-h" || raw == "--help") {
            print_usage(stdout);
            return kExitOk;
        }
        const OptionToken token = split_option(raw);
        if (token.is_double_dash && token.name == "--action") {
            if (token.has_inline) {
                action = token.inline_value;
            } else if (!cursor.value("--action", action)) {
                break;
            }
            have_action = true;
            continue;
        }
        if (token.is_double_dash && token.name == "--args") {
            if (token.has_inline) {
                args_text = token.inline_value;
            } else if (!cursor.value("--args", args_text)) {
                break;
            }
            have_args = true;
            continue;
        }
        cursor.fail("unrecognized argument '" + raw + "'");
    }
    if (!cursor.error.empty()) {
        return usage_error(cursor.error);
    }
    if (!have_action) {
        return usage_error("missing required option --action");
    }
    if (!in_list(action, kAdminActions)) {
        return usage_error("argument --action: invalid choice: '" + action + "'");
    }

    // --args must parse to a JSON object; the empty string behaves like "{}"
    // (Python `args or "{}"`), everything else must parse and be an object.
    // Depth guard before the DOM is built (R4-S2): a hostile blob can nest
    // tens of thousands of arrays deep inside one argv token, and the
    // recursive DOM consumers downstream (e.g. the admin error renderer's
    // value.dump()) would overflow the stack instead of mapping onto the
    // exit-code table. nlohmann 3.12.0 parses and destroys iteratively, so
    // the guard is for the consumers, not the parser.
    json extra = json::object();
    if (have_args && !args_text.empty()) {
        if (!crow::platform::json_nesting_within(args_text, kArgsNestingCap)) {
            return usage_error(
                "--args exceeds the maximum JSON nesting depth (200)");
        }
        try {
            extra = json::parse(args_text);
        } catch (const std::exception& error) {
            return usage_error(std::string("--args must be valid JSON: ") + error.what());
        }
        if (!extra.is_object()) {
            return usage_error("--args must be a JSON object");
        }
    }

    try {
        crow::db::Database db;
        // R5-02: `coverage` is a pure read-only surface over the locale
        // registry; it never touches vectors, so the hash->model
        // promotion must not run for it. Skipping keeps an isolated
        // hash-identity home byte-identical across CLI and MCP calls.
        if (action != "coverage") {
            prepare_neural_space(db);
        }
        emit_json(db.admin(action, extra));
        return kExitOk;
    } catch (...) {
        return report_runtime_error();
    }
}

[[nodiscard]] int run_migrate(const std::vector<std::string>& tail) {
    crow::db::MigrateOptions options;
    bool apply = false;
    bool dry_run = false;
    std::string src_json_text;
    bool have_src_json = false;
    std::string src_prompt_text;
    bool have_src_prompt = false;
    std::string home_text;
    bool have_home = false;

    Cursor cursor(tail);
    while (cursor.has()) {
        const std::string raw = cursor.take();
        if (raw == "-h" || raw == "--help") {
            print_usage(stdout);
            return kExitOk;
        }
        const OptionToken token = split_option(raw);
        if (token.is_double_dash && token.name == "--dry-run") {
            if (token.has_inline) {
                cursor.fail("option --dry-run doesn't take a value");
                break;
            }
            dry_run = true;
            continue;
        }
        if (token.is_double_dash && token.name == "--apply") {
            if (token.has_inline) {
                cursor.fail("option --apply doesn't take a value");
                break;
            }
            apply = true;
            continue;
        }
        if (token.is_double_dash && token.name == "--src-json") {
            if (token.has_inline) {
                src_json_text = token.inline_value;
            } else if (!cursor.value("--src-json", src_json_text)) {
                break;
            }
            have_src_json = true;
            continue;
        }
        if (token.is_double_dash && token.name == "--src-prompt") {
            if (token.has_inline) {
                src_prompt_text = token.inline_value;
            } else if (!cursor.value("--src-prompt", src_prompt_text)) {
                break;
            }
            have_src_prompt = true;
            continue;
        }
        if (token.is_double_dash && token.name == "--home") {
            if (token.has_inline) {
                home_text = token.inline_value;
            } else if (!cursor.value("--home", home_text)) {
                break;
            }
            have_home = true;
            continue;
        }
        if (token.is_double_dash && token.name == "--keep-junk") {
            if (token.has_inline) {
                cursor.fail("option --keep-junk doesn't take a value");
                break;
            }
            options.scrub_junk = false;
            continue;
        }
        if (token.is_double_dash && token.name == "--force-prompt") {
            if (token.has_inline) {
                cursor.fail("option --force-prompt doesn't take a value");
                break;
            }
            options.force_prompt = true;
            continue;
        }
        if (token.is_double_dash && token.name == "--force-migrate") {
            if (token.has_inline) {
                cursor.fail("option --force-migrate doesn't take a value");
                break;
            }
            options.force_migrate = true;
            continue;
        }
        cursor.fail("unrecognized argument '" + raw + "'");
    }
    if (!cursor.error.empty()) {
        return usage_error(cursor.error);
    }
    if (dry_run && apply) {
        return usage_error(
            "argument --dry-run: not allowed with argument --apply");
    }
    options.apply = apply;

    if (have_src_json) {
        options.src_json = crow::platform::path_from_utf8(src_json_text);
    } else if (const auto fallback =
                   first_existing("memory/value_bank.json",
                                  "../memory/value_bank.json");
               fallback.has_value()) {
        options.src_json = *fallback;
    } else {
        // Reported by the "src not found" payload below, like the oracle's
        // default path when the bank is absent.
        options.src_json = std::filesystem::path("memory/value_bank.json");
    }
    if (have_src_prompt) {
        options.src_prompt = crow::platform::path_from_utf8(src_prompt_text);
    } else {
        options.src_prompt =
            first_existing("memory/system_prompt.md", "../memory/system_prompt.md");
    }
    if (have_home) {
        options.home = crow::platform::path_from_utf8(home_text);
    }

    // Usage gate before any work: a missing source bank is the oracle's exit 2
    // with {"status":"error","message":"src not found: ..."} (parity with
    // core/migrate_from_v1.py main(), which the migration unit pins).
    if (!crow::platform::file_exists(options.src_json)) {
        json payload;
        payload["status"] = "error";
        payload["message"] =
            "src not found: " + crow::platform::path_to_utf8(options.src_json);
        emit_json(payload);
        return kExitUsage;
    }

    try {
        emit_json(crow::db::migrate(options));
        return kExitOk;
    } catch (...) {
        return report_runtime_error();
    }
}

// The install surface lives entirely inside the installer unit: it parses
// `argv_tail` (the six flags, --help, unknown tools -> exit 2), resolves the
// deploy roots, runs the eight targets with per-target isolation and writes
// its own report. main.cpp only hands over the tail, the running executable
// (source of the atomic binary copy and the anchor for finding adapters/,
// models/ and memory/ by walking up from its directory) and the two streams.
[[nodiscard]] int run_install(const std::vector<std::string>& tail,
                              const std::filesystem::path& executable) {
    try {
        return crow::install::run_install_command(tail, executable, stdout,
                                                  stderr);
    } catch (...) {
        // run_install() documents that it never throws (failures become
        // non-fatal log lines with exit 0); this guard only exists so an
        // escaped exception still maps onto the exit-code table instead of
        // terminating.
        return report_runtime_error();
    }
}

[[nodiscard]] int run_serve_stdio(const std::vector<std::string>& tail) {
    Cursor cursor(tail);
    while (cursor.has()) {
        const std::string raw = cursor.take();
        if (raw == "-h" || raw == "--help") {
            print_usage(stdout);
            return kExitOk;
        }
        cursor.fail("unrecognized argument '" + raw + "'");
    }
    if (!cursor.error.empty()) {
        return usage_error(cursor.error);
    }
    try {
        return crow::mcp::serve_stdio();
    } catch (...) {
        return report_runtime_error();
    }
}

// ---------------------------------------------------------------------------
// Dispatch
// ---------------------------------------------------------------------------

// The path of the running executable, used as the source of the installer's
// atomic binary copy. The OS module path is authoritative on Windows; argv[0]
// is only a fallback (POSIX, or when the module query fails) and is resolved
// against the current directory with an existence check, because argv[0] may
// be relative to the launcher's directory rather than this process's.
[[nodiscard]] std::filesystem::path running_executable(const std::string& argv0) {
#ifdef _WIN32
    wchar_t buffer[4096];
    const DWORD length = ::GetModuleFileNameW(nullptr, buffer, 4096);
    if (length > 0 && length < 4096) {
        return crow::platform::path_from_utf8(
            crow::platform::wide_to_utf8(buffer));
    }
#endif
    std::filesystem::path fallback = crow::platform::path_from_utf8(argv0);
    std::error_code error;
    const std::filesystem::path absolute =
        std::filesystem::absolute(fallback, error);
    if (!error && crow::platform::file_exists(absolute)) {
        return absolute;
    }
    return fallback;
}

[[nodiscard]] int run(const std::vector<std::string>& args) {
    if (args.size() <= 1) {
        print_usage(stderr);
        return kExitUsage;
    }

    const std::string& first = args[1];
    if (first == "-h" || first == "--help") {
        print_usage(stdout);
        return kExitOk;
    }
    if (first == "--version" || first == "-v") {
        std::printf("crow %s\n", CROW_VERSION);
        return kExitOk;
    }

    const std::vector<std::string> tail(args.begin() + 2, args.end());
    if (first == "hook") {
        return run_hook(tail);
    }
    if (first == "recall") {
        return run_recall(tail);
    }
    if (first == "ingest") {
        return run_ingest(tail);
    }
    if (first == "admin") {
        return run_admin(tail);
    }
    if (first == "migrate") {
        return run_migrate(tail);
    }
    if (first == "install") {
        // The installer copies the running binary and walks up from its
        // directory to find adapters/ and models/, so it needs a path that
        // exists in THIS process. argv[0] cannot be trusted: the black-box
        // suite spawns with a relative argv[0] while the child's working
        // directory is the data home, which makes absolute(argv[0]) point at
        // a file that does not exist. The OS module path is always correct.
        return run_install(tail, running_executable(args[0]));
    }
    if (first == "serve-stdio") {
        return run_serve_stdio(tail);
    }
    return usage_error("unknown command '" + first + "'");
}

}  // namespace

#ifdef _WIN32

int wmain(int argc, wchar_t** argv) {
    crow::platform::prepare_standard_streams();
    const int code = run(crow::platform::argv_to_utf8(argc, argv));
    std::fflush(stdout);
    std::fflush(stderr);
    return code;
}

#else

int main(int argc, char** argv) {
    crow::platform::prepare_standard_streams();
    const int code = run(crow::platform::argv_to_utf8(argc, argv));
    std::fflush(stdout);
    std::fflush(stderr);
    return code;
}

#endif
