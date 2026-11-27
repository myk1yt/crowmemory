// Subprocess control for black-box testing.
//
// Every scenario runs the real crow binary in a freshly spawned process: the
// suite never links the implementation, never imports a source header, and
// never uses a shell (no cmd.exe, no /bin/sh, therefore no PATH surprises and
// no command-injection surface). The environment is supplied explicitly, so a
// test cannot inherit the developer's real CROW_HOME.
#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace ct {

struct ProcResult {
  int exit_code = -1;
  bool spawn_failed = false;
  bool timed_out = false;
  std::string out;
  std::string err;
  double elapsed_ms = 0.0;
  std::string display;  // human-readable argv used for diagnostics

  std::string out_trimmed() const;
};

using EnvList = std::vector<std::pair<std::string, std::string>>;

struct ProcSpec {
  std::filesystem::path exe;
  std::vector<std::string> args;
  std::string stdin_data;
  EnvList env;  // complete environment, not a delta
  std::filesystem::path cwd;
  int timeout_ms = 120000;
};

// Runs to completion, capturing stdout/stderr as raw bytes (UTF-8 by contract).
ProcResult run_process(const ProcSpec& spec);

// A long-lived child with line-oriented stdin/stdout, used for the MCP stdio
// session and for the in-process warm-recall measurement.
class ChildSession {
 public:
  ChildSession(std::filesystem::path exe, std::vector<std::string> args,
               EnvList env, std::filesystem::path cwd);
  ~ChildSession();
  ChildSession(const ChildSession&) = delete;
  ChildSession& operator=(const ChildSession&) = delete;

  bool alive() const;
  void write_line(const std::string& line);
  void write_raw(const std::string& data);
  void close_stdin();
  // Returns false on timeout or EOF.
  bool read_line(std::string* line, int timeout_ms);
  // Waits for exit; returns false on timeout (child is then terminated).
  bool wait(int timeout_ms, int* exit_code);
  void terminate();
  const std::string& stderr_tail() const { return stderr_tail_; }

 private:
  struct Impl;
  Impl* impl_;
  std::string stderr_tail_;
};

}  // namespace ct
