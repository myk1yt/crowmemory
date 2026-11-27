#include "harness.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ct {
namespace {

std::string env_lookup_host(const char* name, const char* fallback) {
#ifdef _WIN32
  wchar_t buf[1024];
  DWORD n = ::GetEnvironmentVariableW(to_wide(name).c_str(), buf, 1024);
  if (n > 0 && n < 1024) return to_utf8(std::wstring(buf, n));
  return fallback;
#else
  const char* v = std::getenv(name);
  return (v != nullptr && *v != '\0') ? std::string(v) : std::string(fallback);
#endif
}

void set_env(EnvList* env, std::string key, std::string value) {
  for (auto& kv : *env) {
    if (kv.first == key) {
      kv.second = std::move(value);
      return;
    }
  }
  env->emplace_back(std::move(key), std::move(value));
}

// Creates `p` as a directory and proves it is one. Failing loudly here beats a
// later "cannot write <file>" from a writer that was handed a directory.
fs::path ensure_directory(const fs::path& p) {
  std::error_code ec;
  fs::create_directories(p, ec);
  if (ec) {
    throw Failure("cannot create directory \"" + path_to_utf8(p) + "\": " +
                  ec.message());
  }
  if (!dir_exists(p)) {
    throw Failure("path exists but is not a directory: \"" + path_to_utf8(p) +
                  "\"");
  }
  return p;
}

}  // namespace

Context::Context(fs::path binary, fs::path temp_root)
    : binary_(std::move(binary)), root_(std::move(temp_root)) {
  home_ = root_ / "crowhome";
  deploy_ = root_ / "deployhome";
  fake_user_ = root_ / "user";
  std::error_code ec;
  fs::create_directories(home_, ec);
  fs::create_directories(deploy_, ec);
  fs::create_directories(fake_user_, ec);
  fs::create_directories(root_ / "tmp", ec);
}

fs::path Context::home_file(std::string_view name) const {
  return home_ / path_from_utf8(std::string(name));
}

fs::path Context::home_dir(std::string_view name) const {
  return home_ / path_from_utf8(std::string(name));
}

fs::path Context::scratch_dir(std::string_view name) const {
  return ensure_directory(root_ / path_from_utf8(std::string(name)));
}

fs::path Context::scratch_file(std::string_view name) const {
  fs::path p = root_ / path_from_utf8(std::string(name));
  if (dir_exists(p)) {
    throw Failure("scratch_file(\"" + std::string(name) +
                  "\") resolves to an existing directory \"" + path_to_utf8(p) +
                  "\"; use scratch_dir() when the path really is a directory");
  }
  if (!p.parent_path().empty()) ensure_directory(p.parent_path());
  return p;
}

fs::path Context::make_home(std::string_view name) { return scratch_dir(name); }

void Context::set_now(long long unix_seconds) {
  now_ = std::to_string(unix_seconds);
}

std::string Context::system_only_path() const {
#ifdef _WIN32
  std::string root = env_lookup_host("SystemRoot", "C:\\Windows");
  return root + "\\System32";
#else
  return "/usr/bin:/bin";
#endif
}

EnvList Context::base_env() const {
  EnvList env;
#ifdef _WIN32
  std::string sysroot = env_lookup_host("SystemRoot", "C:\\Windows");
  set_env(&env, "SystemRoot", sysroot);
  set_env(&env, "windir", sysroot);
  set_env(&env, "ComSpec", sysroot + "\\System32\\cmd.exe");
#else
  set_env(&env, "LANG", "C.UTF-8");
#endif
  set_env(&env, "PATH", system_only_path());
  set_env(&env, "TEMP", path_to_utf8(root_ / "tmp"));
  set_env(&env, "TMP", path_to_utf8(root_ / "tmp"));
  set_env(&env, "TMPDIR", path_to_utf8(root_ / "tmp"));
  const std::string fake_user = path_to_utf8(fake_user_);
  set_env(&env, "USERPROFILE", fake_user);
  set_env(&env, "HOME", fake_user);
  set_env(&env, "CROW_HOME", path_to_utf8(home_));
  set_env(&env, "CROW_DEPLOY_HOME", path_to_utf8(deploy_));
  set_env(&env, "CROW_TEST_NOW", now_);
  set_env(&env, "CROW_BRAIN", "1");
  return env;
}

EnvList Context::env_with(const EnvList& extra) const {
  EnvList env = base_env();
  for (const auto& kv : extra) set_env(&env, kv.first, kv.second);
  return env;
}

std::vector<std::string> Context::getenv_value(const EnvList& env,
                                               std::string_view key) const {
  std::vector<std::string> out;
  for (const auto& kv : env) {
    if (kv.first == key) out.push_back(kv.second);
  }
  return out;
}

void Context::require_isolated(const fs::path& p, const char* what) const {
  if (p.empty()) return;
  if (!is_within(p, root_)) {
    throw Failure(std::string("isolation guard: ") + what + " \"" +
                  path_to_utf8(p) + "\" is outside the per-test temp root \"" +
                  path_to_utf8(root_) + "\"");
  }
}

void Context::validate_env(const EnvList& env) const {
  auto require = [&](std::string_view key) {
    for (const auto& kv : env) {
      if (kv.first != key) continue;
      require_isolated(path_from_utf8(kv.second), std::string(key).c_str());
    }
  };
  require("CROW_HOME");
  require("CROW_DEPLOY_HOME");
  // A default-home bug must still land in the temp root, never in the
  // developer's profile.
  auto user_home = getenv_value(env, "USERPROFILE");
  if (user_home.empty()) user_home = getenv_value(env, "HOME");
  for (const auto& value : user_home) {
    require_isolated(path_from_utf8(value), "USERPROFILE/HOME");
  }
}

ProcResult Context::run(const Run& spec) {
  ProcSpec ps;
  ps.exe = spec.exe.empty() ? binary_ : spec.exe;
  ps.args = spec.args;
  ps.stdin_data = spec.stdin_data;
  ps.env = env_with(spec.env);
  ps.cwd = spec.cwd.empty() ? home_ : spec.cwd;
  ps.timeout_ms = spec.timeout_ms;
  validate_env(ps.env);
  require_isolated(ps.cwd, "working directory");
  if (!file_exists(ps.exe)) {
    throw Failure("binary under test not found: " + path_to_utf8(ps.exe) +
                  " (native_tests/CMakeLists.txt must point --binary at the "
                  "built crow executable)");
  }
  std::error_code ec;
  fs::create_directories(ps.cwd, ec);
  ++child_runs_;
  ProcResult res = run_process(ps);
  if (res.spawn_failed) {
    throw Failure("could not start " + path_to_utf8(ps.exe) + ": " + res.err);
  }
  return res;
}

ProcResult Context::crow(std::vector<std::string> args, std::string stdin_data,
                         EnvList env, int timeout_ms) {
  Run spec;
  spec.args = std::move(args);
  spec.stdin_data = std::move(stdin_data);
  spec.env = std::move(env);
  spec.timeout_ms = timeout_ms;
  return run(spec);
}

std::unique_ptr<ChildSession> Context::mcp_session(EnvList env) {
  EnvList final_env = env_with(env);
  validate_env(final_env);
  require_isolated(home_, "CROW_HOME");
  std::error_code ec;
  fs::create_directories(home_, ec);
  ++child_runs_;
  return std::make_unique<ChildSession>(binary_, std::vector<std::string>{"serve-stdio"},
                                        final_env, home_);
}

void Context::expect_ok(const ProcResult& r) {
  if (r.timed_out) {
    CT_FAIL("command timed out after " + fmt_num(r.elapsed_ms, 1) +
            " ms: " + r.display + "\nstdout: " + r.out +
            "\nstderr: " + r.err);
  }
  if (r.exit_code != 0) {
    CT_FAIL("expected exit 0, got " + std::to_string(r.exit_code) + ": " +
            r.display + "\nstdout: " + r.out + "\nstderr: " + r.err);
  }
}

void Context::expect_exit(const ProcResult& r, int code) {
  if (r.timed_out) {
    CT_FAIL("command timed out after " + fmt_num(r.elapsed_ms, 1) +
            " ms: " + r.display + "\nstdout: " + r.out);
  }
  if (r.exit_code != code) {
    CT_FAIL("expected exit " + std::to_string(code) + ", got " +
            std::to_string(r.exit_code) + ": " + r.display + "\nstdout: " +
            r.out + "\nstderr: " + r.err);
  }
}

json::Value Context::parse_stdout(const ProcResult& r, const char* what) {
  try {
    return json::parse(trim(r.out));
  } catch (const std::exception& e) {
    throw Failure(std::string("stdout of ") + what + " is not valid JSON (" +
                  e.what() + "): \"" + r.out.substr(0, 2000) + "\"");
  }
}

json::Value Context::crow_json(std::vector<std::string> args, EnvList env) {
  ProcResult r = crow(std::move(args), {}, std::move(env));
  expect_ok(r);
  return parse_stdout(r, r.display.c_str());
}

json::Value Context::ingest(const std::string& register_name,
                            const std::string& key, const std::string& value,
                            std::vector<std::string> extra, EnvList env) {
  std::vector<std::string> args = {"ingest", "--key", key, "--value", value,
                                   "--register", register_name};
  for (auto& e : extra) args.push_back(std::move(e));
  return crow_json(std::move(args), std::move(env));
}

json::Value Context::admin(const std::string& action, json::Value args,
                           EnvList env) {
  std::vector<std::string> argv = {"admin", "--action", action};
  if (args.is_object() && args.size() > 0) {
    argv.push_back("--args");
    argv.push_back(args.dump());
  }
  return crow_json(std::move(argv), std::move(env));
}

ProcResult Context::hook(const std::string& event, const std::string& format,
                         const std::string& stdin_json, EnvList env) {
  return crow({"hook", event, "--format", format}, stdin_json, std::move(env));
}

double percentile(std::vector<double> samples, double p) {
  if (samples.empty()) return 0.0;
  std::sort(samples.begin(), samples.end());
  const double index = std::round(p * static_cast<double>(samples.size() - 1));
  std::size_t i = static_cast<std::size_t>(std::max(0.0, index));
  if (i >= samples.size()) i = samples.size() - 1;
  return samples[i];
}

double median(std::vector<double> samples) {
  if (samples.empty()) return 0.0;
  std::sort(samples.begin(), samples.end());
  const std::size_t n = samples.size();
  if (n % 2 == 1) return samples[n / 2];
  return 0.5 * (samples[n / 2 - 1] + samples[n / 2]);
}

std::string format_samples(const std::vector<double>& samples, int decimals) {
  std::vector<std::string> parts;
  parts.reserve(samples.size());
  for (double v : samples) parts.push_back(fmt_num(v, decimals));
  return join(parts, ",");
}

// A v1.5 value_bank.json fixture, generated in code so the bytes (and therefore
// the migration fingerprint) are reproducible on every platform.
std::string make_v1_value_bank_json() {
  struct Entry {
    const char* key;
    const char* value;
    const char* register_name;
    double importance;
    double polarity;
  };
  // 5 valid entries, 2 junk keys, 1 junk value marker, 1 invalid register,
  // 1 entry with no value: the filter counts are asserted by tier2/tier3.
  static const Entry kEntries[] = {
      {"daemon port note", "the SSE daemon listened on port 9020", "arch",
       0.9, 1.0},
      {"korean note", "한국어 메모리도 저장된다", "context", 0.7, 1.0},
      {"push safety", "never force push to the main branch", "life_avoid", 1.5,
       -1.0},
      {"naming", "use snake_case for python function names", "style", 1.2, 1.0},
      {"import cycle", "a circular import broke the stdio server", "bug", 0.8,
       1.0},
      {"k", "test key noise", "style", 1.0, 1.0},
      {"test key", "another junk row", "context", 1.0, 1.0},
      {"checkpoint blob", "[CHECKPOINT] whiteboard dump that must be filtered",
       "arch", 1.0, 1.0},
      {"unknown register row", "this row cannot be ingested", "bogus", 1.0, 1.0},
      {"empty value row", "", "style", 1.0, 1.0},
  };
  std::string out = "[\n";
  bool first = true;
  for (const auto& e : kEntries) {
    if (!first) out += ",\n";
    first = false;
    out += "  {\"key\":";
    out += json::quote(e.key);
    out += ",\"value\":";
    out += json::quote(e.value);
    out += ",\"register\":";
    out += json::quote(e.register_name);
    out += ",\"importance\":";
    out += json::Value::number(e.importance).dump();
    out += ",\"polarity\":";
    out += json::Value::number(e.polarity).dump();
    out += ",\"timestamp\":1763000000}";
  }
  out += "\n]\n";
  return out;
}

std::string make_legacy_system_prompt() {
  return "# Crow Memory legacy system prompt\n"
         "\n"
         "RULE: Always recall before answering.\n"
         "RULE: Always ingest after answering.\n";
}


// -- MCP stdio helpers ----------------------------------------------------
json::Value mcp_request(int id, const std::string& method, json::Value params) {
  json::Value req = json::Value::object();
  req.set("jsonrpc", json::Value::string("2.0"));
  req.set("id", json::Value::integer(id));
  req.set("method", json::Value::string(method));
  if (!params.is_null()) req.set("params", std::move(params));
  return req;
}

json::Value mcp_notification(const std::string& method) {
  json::Value req = json::Value::object();
  req.set("jsonrpc", json::Value::string("2.0"));
  req.set("method", json::Value::string(method));
  return req;
}

McpResult mcp_roundtrip(Context& ctx, const std::vector<json::Value>& requests,
                        EnvList env, int timeout_ms) {
  std::vector<std::string> frames;
  frames.reserve(requests.size());
  for (const auto& req : requests) frames.push_back(req.dump());
  return mcp_roundtrip_raw(ctx, frames, std::move(env), timeout_ms);
}

McpResult mcp_roundtrip_raw(Context& ctx,
                            const std::vector<std::string>& raw_frames,
                            EnvList env, int timeout_ms) {
  McpResult out;
  auto session = ctx.mcp_session(std::move(env));
  for (const auto& frame : raw_frames) {
    session->write_line(frame);
  }
  session->close_stdin();
  std::string line;
  while (session->read_line(&line, timeout_ms)) {
    out.raw.append(line);
    out.raw.push_back(static_cast<char>(10));
    if (trim(line).empty()) continue;
    try {
      out.responses.push_back(json::parse(line));
    } catch (const std::exception& e) {
      CT_FAIL("MCP response is not valid JSON (" + std::string(e.what()) +
              "): \"" + line + "\"");
    }
  }
  out.eof_seen = true;
  int code = -1;
  if (!session->wait(timeout_ms, &code)) {
    session->terminate();
    CT_FAIL("MCP server did not exit after stdin EOF");
  }
  out.exit_code = code;
  out.stderr_tail = session->stderr_tail();
  return out;
}

const json::Value& mcp_by_id(const McpResult& result, int id) {
  for (const auto& resp : result.responses) {
    if (resp.is_object() && resp.has("id") && resp.at("id").is_number() &&
        resp.at("id").as_int() == id) {
      return resp;
    }
  }
  CT_FAIL("no MCP response with id " + std::to_string(id) + " (saw " +
          std::to_string(result.responses.size()) + " responses)");
}

std::string p2s(const fs::path& p) { return path_to_utf8(p); }

json::Value obj(
    std::initializer_list<std::pair<const char*, json::Value>> items) {
  json::Value value = json::Value::object();
  for (const auto& kv : items) value.set(kv.first, kv.second);
  return value;
}

void expect_path_equivalent(const std::string& actual, const fs::path& expected,
                            const char* what) {
  std::error_code ec;
  fs::path a = fs::weakly_canonical(path_from_utf8(actual), ec);
  if (ec) a = path_from_utf8(actual);
  fs::path b = fs::weakly_canonical(expected, ec);
  if (ec) b = expected;
#ifdef _WIN32
  std::string as = lower(path_to_utf8(a));
  std::string bs = lower(path_to_utf8(b));
  // Accept either separator form: both name the same file on Windows.
  as = replace_all(as, "/", "\\");
  bs = replace_all(bs, "/", "\\");
#else
  std::string as = path_to_utf8(a);
  std::string bs = path_to_utf8(b);
#endif
  if (as != bs) {
    throw Failure(std::string(what) + ": expected path \"" + bs +
                  "\", got \"" + as + "\"");
  }
}

}  // namespace ct
