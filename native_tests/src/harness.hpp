// Black-box harness: one isolated world per test.
//
// Every child process is started with a freshly built environment whose
// CROW_HOME / CROW_DEPLOY_HOME / USERPROFILE / HOME all live under a private
// temp directory. Nothing is inherited, so a test physically cannot reach the
// developer's real ~/.crow-memory, and validate_env() fails a test that tries.
#pragma once

#include <atomic>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "json_lite.hpp"
#include "process.hpp"
#include "support.hpp"
#include "test_framework.hpp"

namespace ct {

// Fixed clock handed to children: reproducibility beats wall-clock truth in a
// spec test. Tests advance it explicitly to exercise decay/grace/sleep.
constexpr const char* kDefaultNow = "1763000000";

struct Run {
  std::vector<std::string> args;
  std::string stdin_data;
  EnvList env;                 // overrides merged onto the isolated base
  int timeout_ms = 120000;
  fs::path exe;                // empty => the binary under test
  fs::path cwd;                // empty => home()
};

class Context {
 public:
  Context(fs::path binary, fs::path temp_root);
  // Context::run may be called from several threads (the concurrency scenario);
  // reports()/expect_* helpers stay single-threaded by construction.

  // -- paths --------------------------------------------------------------
  const fs::path& binary() const { return binary_; }
  const fs::path& root() const { return root_; }
  const fs::path& home() const { return home_; }
  const fs::path& deploy() const { return deploy_; }
  const fs::path& fake_user() const { return fake_user_; }

  fs::path home_file(std::string_view name) const;
  fs::path home_dir(std::string_view name) const;
  // Scratch paths under this test's temp root. The two kinds are separate on
  // purpose: a path meant for a file must never be created as a directory, or
  // the writer throws before the binary under test is ever spawned.
  fs::path scratch_dir(std::string_view name) const;   // creates root/<name>/
  fs::path scratch_file(std::string_view name) const;  // creates only the parent
  fs::path make_home(std::string_view name);           // creates root/<name>/

  // -- clock --------------------------------------------------------------
  void set_now(long long unix_seconds);
  void set_now_text(std::string text) { now_ = std::move(text); }
  const std::string& now_text() const { return now_; }

  // -- environment --------------------------------------------------------
  EnvList base_env() const;
  EnvList env_with(const EnvList& extra) const;
  // The isolated PATH used by default: the platform's system directory only.
  std::string system_only_path() const;

  // -- process control ----------------------------------------------------
  ProcResult run(const Run& spec);
  ProcResult crow(std::vector<std::string> args, std::string stdin_data = {},
                  EnvList env = {}, int timeout_ms = 120000);
  std::unique_ptr<ChildSession> mcp_session(EnvList env = {});

  // -- assertions on command results --------------------------------------
  void expect_ok(const ProcResult& r);
  void expect_exit(const ProcResult& r, int code);
  json::Value parse_stdout(const ProcResult& r, const char* what);
  json::Value crow_json(std::vector<std::string> args, EnvList env = {});

  // -- contract conveniences ----------------------------------------------
  json::Value ingest(const std::string& register_name, const std::string& key,
                     const std::string& value,
                     std::vector<std::string> extra = {}, EnvList env = {});
  json::Value admin(const std::string& action, json::Value args = json::Value(),
                    EnvList env = {});
  ProcResult hook(const std::string& event, const std::string& format,
                  const std::string& stdin_json, EnvList env = {});

  // -- reporting ----------------------------------------------------------
  void report(std::string line) { reports_.push_back(std::move(line)); }
  const std::vector<std::string>& reports() const { return reports_; }

  // -- isolation guard (also exercised by selftest.isolation_guard) --------
  void require_isolated(const fs::path& p, const char* what) const;
  void validate_env(const EnvList& env) const;

  std::vector<std::string> getenv_value(const EnvList& env,
                                        std::string_view key) const;

  int child_runs() const { return child_runs_.load(); }

 private:
  fs::path binary_;
  fs::path root_;
  fs::path home_;
  fs::path deploy_;
  fs::path fake_user_;
  std::string now_ = kDefaultNow;
  std::vector<std::string> reports_;
  std::atomic<int> child_runs_{0};
};

// Percentile helpers used by the fixed performance protocol (nearest rank).
double percentile(std::vector<double> samples, double p);
double median(std::vector<double> samples);
std::string format_samples(const std::vector<double>& samples, int decimals);

// -- MCP stdio helpers ----------------------------------------------------
struct McpResult {
  std::vector<json::Value> responses;
  int exit_code = -1;
  bool eof_seen = false;
  std::string raw;
  std::string stderr_tail;
};

// Writes every request as one newline-delimited frame, closes stdin, reads all
// responses until EOF. This is the exact shape a host agent uses.
McpResult mcp_roundtrip(Context& ctx,
                        const std::vector<json::Value>& requests,
                        EnvList env = {}, int timeout_ms = 120000);

// Same session, but the frames are sent verbatim: hostile/garbage input is part
// of the contract and cannot be expressed as a json::Value.
McpResult mcp_roundtrip_raw(Context& ctx,
                            const std::vector<std::string>& raw_frames,
                            EnvList env = {}, int timeout_ms = 120000);

json::Value mcp_request(int id, const std::string& method, json::Value params);
json::Value mcp_notification(const std::string& method);
const json::Value& mcp_by_id(const McpResult& result, int id);

// -- misc ----------------------------------------------------------------
std::string p2s(const fs::path& p);

json::Value obj(
    std::initializer_list<std::pair<const char*, json::Value>> items);
void expect_path_equivalent(const std::string& actual, const fs::path& expected,
                            const char* what);


// Deterministic fixtures built by C++ (never checked-in JSON written by hand).
std::string make_v1_value_bank_json();
std::string make_legacy_system_prompt();

}  // namespace ct
