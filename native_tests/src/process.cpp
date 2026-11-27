#include "process.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "support.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace ct {
namespace {

std::string quote_display(const std::vector<std::string>& args) {
  std::string out;
  for (const auto& a : args) {
    if (!out.empty()) out.push_back(' ');
    bool needs = a.empty() || a.find_first_of(" \t\"") != std::string::npos;
    if (needs) out.push_back('"');
    out.append(a);
    if (needs) out.push_back('"');
  }
  return out;
}

#ifdef _WIN32

// MSVCRT argv quoting, so an argument containing spaces/quotes reaches the
// child exactly as written (the suite passes JSON on the command line).
std::wstring quote_arg(const std::wstring& arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
    return arg;
  }
  std::wstring out;
  out.push_back(L'"');
  for (auto it = arg.begin();; ++it) {
    std::size_t backslashes = 0;
    while (it != arg.end() && *it == L'\\') {
      ++it;
      ++backslashes;
    }
    if (it == arg.end()) {
      out.append(backslashes * 2, L'\\');
      break;
    }
    if (*it == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
    } else {
      out.append(backslashes, L'\\');
      out.push_back(*it);
    }
  }
  out.push_back(L'"');
  return out;
}

std::wstring build_command_line(const std::filesystem::path& exe,
                                const std::vector<std::string>& args) {
  std::wstring line = quote_arg(exe.wstring());
  for (const auto& a : args) {
    line.push_back(L' ');
    line.append(quote_arg(to_wide(a)));
  }
  return line;
}

std::wstring build_env_block(const EnvList& env) {
  std::wstring block;
  for (const auto& kv : env) {
    block.append(to_wide(kv.first));
    block.push_back(L'=');
    block.append(to_wide(kv.second));
    block.push_back(L'\0');
  }
  block.push_back(L'\0');
  return block;
}

class Handle {
 public:
  Handle() = default;
  explicit Handle(HANDLE h) : h_(h) {}
  ~Handle() { reset(); }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  Handle(Handle&& o) noexcept : h_(o.h_) { o.h_ = nullptr; }
  Handle& operator=(Handle&& o) noexcept {
    if (this != &o) {
      reset();
      h_ = o.h_;
      o.h_ = nullptr;
    }
    return *this;
  }
  HANDLE get() const { return h_; }
  bool valid() const { return h_ != nullptr && h_ != INVALID_HANDLE_VALUE; }
  void reset() {
    if (valid()) ::CloseHandle(h_);
    h_ = nullptr;
  }

 private:
  HANDLE h_ = nullptr;
};

// Which end of an anonymous pipe the CHILD process receives.
enum class PipeEnd { kChildReads, kChildWrites };

// Creates an anonymous pipe and clears HANDLE_FLAG_INHERIT on exactly the end the
// parent keeps. Both ends are seeded inheritable because CreatePipe offers no
// per-end control, and the child-facing end must stay that way: a
// non-inheritable handle handed to STARTF_USESTDHANDLES arrives as an invalid
// standard handle, so a stdin reader sees immediate EOF and every hook/MCP
// payload becomes "". The parent-facing end must not be inheritable either, or
// bInheritHandles leaks it into later children and a closed writer keeps our
// reader alive forever.
void make_pipe(PipeEnd role, Handle* read_end, Handle* write_end) {
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE r = nullptr;
  HANDLE w = nullptr;
  if (!::CreatePipe(&r, &w, &sa, 0)) {
    throw std::runtime_error("CreatePipe failed");
  }
  HANDLE parent_end = (role == PipeEnd::kChildReads) ? w : r;
  if (!::SetHandleInformation(parent_end, HANDLE_FLAG_INHERIT, 0)) {
    const DWORD error = ::GetLastError();
    ::CloseHandle(r);
    ::CloseHandle(w);
    throw std::runtime_error("SetHandleInformation failed (error " +
                             std::to_string(error) + ")");
  }
  read_end->reset();
  write_end->reset();
  *read_end = Handle(r);
  *write_end = Handle(w);
}

std::string read_all_pipe(HANDLE h) {
  std::string data;
  char buf[8192];
  while (true) {
    DWORD got = 0;
    BOOL ok = ::ReadFile(h, buf, sizeof(buf), &got, nullptr);
    if (!ok || got == 0) break;
    data.append(buf, got);
  }
  return data;
}

void write_all_pipe(HANDLE h, const std::string& data) {
  std::size_t offset = 0;
  while (offset < data.size()) {
    DWORD written = 0;
    DWORD chunk = static_cast<DWORD>(
        std::min<std::size_t>(data.size() - offset, 1u << 20));
    if (!::WriteFile(h, data.data() + offset, chunk, &written, nullptr)) {
      return;
    }
    if (written == 0) return;
    offset += written;
  }
}

#else  // POSIX

struct ChildProcess {
  pid_t pid = 0;
  int stdin_fd = -1;
  int stdout_fd = -1;
  int stderr_fd = -1;
};

ChildProcess spawn(const ProcSpec& spec) {
  int in_pipe[2] = {-1, -1};
  int out_pipe[2] = {-1, -1};
  int err_pipe[2] = {-1, -1};
  if (::pipe(in_pipe) != 0 || ::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
    throw std::runtime_error("pipe() failed");
  }
  pid_t pid = ::fork();
  if (pid < 0) throw std::runtime_error("fork() failed");
  if (pid == 0) {
    ::dup2(in_pipe[0], 0);
    ::dup2(out_pipe[1], 1);
    ::dup2(err_pipe[1], 2);
    ::close(in_pipe[0]);
    ::close(in_pipe[1]);
    ::close(out_pipe[0]);
    ::close(out_pipe[1]);
    ::close(err_pipe[0]);
    ::close(err_pipe[1]);
    for (const auto& kv : spec.env) ::setenv(kv.first.c_str(), kv.second.c_str(), 1);
    if (!spec.cwd.empty()) ::chdir(spec.cwd.c_str());
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(spec.exe.c_str()));
    for (const auto& a : spec.args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    ::execv(argv[0], argv.data());
    ::_exit(127);
  }
  ::close(in_pipe[0]);
  ::close(out_pipe[1]);
  ::close(err_pipe[1]);
  ChildProcess out;
  out.pid = pid;
  out.stdin_fd = in_pipe[1];
  out.stdout_fd = out_pipe[0];
  out.stderr_fd = err_pipe[0];
  return out;
}

std::string read_all_fd(int fd) {
  std::string data;
  char buf[8192];
  while (true) {
    ssize_t got = ::read(fd, buf, sizeof(buf));
    if (got <= 0) break;
    data.append(buf, static_cast<std::size_t>(got));
  }
  return data;
}

void write_all_fd(int fd, const std::string& data) {
  std::size_t offset = 0;
  while (offset < data.size()) {
    ssize_t n = ::write(fd, data.data() + offset, data.size() - offset);
    if (n <= 0) return;
    offset += static_cast<std::size_t>(n);
  }
}

#endif

}  // namespace

std::string ProcResult::out_trimmed() const { return trim(out); }

#ifdef _WIN32

ProcResult run_process(const ProcSpec& spec) {
  ProcResult res;
  res.display = quote_display(spec.args);

  Handle child_stdout_r, child_stdout_w, child_stderr_r, child_stderr_w,
      child_stdin_r, child_stdin_w;
  try {
    make_pipe(PipeEnd::kChildWrites, &child_stdout_r, &child_stdout_w);
    make_pipe(PipeEnd::kChildWrites, &child_stderr_r, &child_stderr_w);
    make_pipe(PipeEnd::kChildReads, &child_stdin_r, &child_stdin_w);
  } catch (const std::exception& e) {
    res.spawn_failed = true;
    res.err = e.what();
    return res;
  }

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  si.hStdOutput = child_stdout_w.get();
  si.hStdError = child_stderr_w.get();
  si.hStdInput = child_stdin_r.get();

  PROCESS_INFORMATION pi{};
  std::wstring cmdline = build_command_line(spec.exe, spec.args);
  std::wstring env_block = build_env_block(spec.env);
  std::wstring cwd = spec.cwd.wstring();
  const double t0 = monotonic_ms();
  BOOL ok = ::CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                             CREATE_UNICODE_ENVIRONMENT | DETACHED_PROCESS,
                             env_block.data(),
                             cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
  if (!ok) {
    res.spawn_failed = true;
    res.err = "CreateProcessW failed for " + path_to_utf8(spec.exe) +
              " (error " + std::to_string(::GetLastError()) + ")";
    return res;
  }
  Handle process(pi.hProcess);
  Handle thread(pi.hThread);
  child_stdout_w.reset();
  child_stderr_w.reset();
  child_stdin_r.reset();

  std::string out_data;
  std::string err_data;
  std::thread out_reader([&] { out_data = read_all_pipe(child_stdout_r.get()); });
  std::thread err_reader([&] { err_data = read_all_pipe(child_stderr_r.get()); });
  std::thread in_writer([&] {
    if (!spec.stdin_data.empty()) {
      write_all_pipe(child_stdin_w.get(), spec.stdin_data);
    }
    child_stdin_w.reset();
  });

  DWORD wait = ::WaitForSingleObject(process.get(),
                                     static_cast<DWORD>(spec.timeout_ms));
  if (wait == WAIT_TIMEOUT) {
    res.timed_out = true;
    ::TerminateProcess(process.get(), 91);
    ::WaitForSingleObject(process.get(), 5000);
  }
  in_writer.join();
  out_reader.join();
  err_reader.join();

  DWORD code = 0;
  if (::GetExitCodeProcess(process.get(), &code)) {
    res.exit_code = static_cast<int>(code);
  }
  res.out = std::move(out_data);
  res.err = std::move(err_data);
  res.elapsed_ms = monotonic_ms() - t0;
  return res;
}

struct ChildSession::Impl {
  Handle process;
  Handle thread;
  Handle stdin_w;
  Handle stdout_r;
  Handle stderr_r;
  std::thread out_reader;
  std::thread err_reader;
  std::mutex m;
  std::condition_variable cv;
  std::deque<std::string> lines;
  bool eof = false;
  std::atomic<bool> exited{false};
  int exit_code = -1;
  std::string partial;
  std::string err_accum;

  ~Impl() { terminate(); }

  void terminate() {
    if (process.valid()) {
      DWORD code = 0;
      if (::GetExitCodeProcess(process.get(), &code) &&
          code == STILL_ACTIVE) {
        ::TerminateProcess(process.get(), 92);
      }
      ::WaitForSingleObject(process.get(), 5000);
    }
    stdin_w.reset();
    stdout_r.reset();
    stderr_r.reset();
    if (out_reader.joinable()) out_reader.join();
    if (err_reader.joinable()) err_reader.join();
    process.reset();
    thread.reset();
  }

  void read_stdout() {
    char buf[4096];
    std::string line_buf;
    while (true) {
      DWORD got = 0;
      BOOL ok = ::ReadFile(stdout_r.get(), buf, sizeof(buf), &got, nullptr);
      if (!ok || got == 0) break;
      for (DWORD i = 0; i < got; ++i) {
        char c = buf[i];
        if (c == '\n') {
          std::string line = line_buf;
          if (!line.empty() && line.back() == '\r') line.pop_back();
          line_buf.clear();
          {
            std::lock_guard<std::mutex> lock(m);
            lines.push_back(std::move(line));
          }
          cv.notify_all();
        } else {
          line_buf.push_back(c);
        }
      }
    }
    if (!line_buf.empty()) {
      std::lock_guard<std::mutex> lock(m);
      lines.push_back(line_buf);
      cv.notify_all();
    }
    {
      std::lock_guard<std::mutex> lock(m);
      eof = true;
    }
    cv.notify_all();
  }

  void read_stderr() {
    char buf[4096];
    while (true) {
      DWORD got = 0;
      BOOL ok = ::ReadFile(stderr_r.get(), buf, sizeof(buf), &got, nullptr);
      if (!ok || got == 0) break;
      err_accum.append(buf, got);
      if (err_accum.size() > 8192) {
        err_accum.erase(0, err_accum.size() - 8192);
      }
    }
  }
};

ChildSession::ChildSession(std::filesystem::path exe,
                           std::vector<std::string> args, EnvList env,
                           std::filesystem::path cwd) {
  impl_ = new Impl();
  Handle child_stdout_r, child_stdout_w, child_stderr_r, child_stderr_w,
      child_stdin_r, child_stdin_w;
  make_pipe(PipeEnd::kChildWrites, &child_stdout_r, &child_stdout_w);
  make_pipe(PipeEnd::kChildWrites, &child_stderr_r, &child_stderr_w);
  make_pipe(PipeEnd::kChildReads, &child_stdin_r, &child_stdin_w);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  si.hStdOutput = child_stdout_w.get();
  si.hStdError = child_stderr_w.get();
  si.hStdInput = child_stdin_r.get();

  PROCESS_INFORMATION pi{};
  std::wstring cmdline = build_command_line(exe, args);
  std::wstring env_block = build_env_block(env);
  std::wstring wcwd = cwd.wstring();
  BOOL ok = ::CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                             CREATE_UNICODE_ENVIRONMENT | DETACHED_PROCESS,
                             env_block.data(), wcwd.empty() ? nullptr : wcwd.c_str(),
                             &si, &pi);
  if (!ok) {
    delete impl_;
    impl_ = nullptr;
    throw std::runtime_error("CreateProcessW failed (error " +
                             std::to_string(::GetLastError()) + ")");
  }
  impl_->process = Handle(pi.hProcess);
  impl_->thread = Handle(pi.hThread);
  impl_->stdin_w = std::move(child_stdin_w);
  impl_->stdout_r = std::move(child_stdout_r);
  impl_->stderr_r = std::move(child_stderr_r);
  child_stdout_w.reset();
  child_stderr_w.reset();
  child_stdin_r.reset();

  Impl* impl = impl_;
  impl->out_reader = std::thread([impl] { impl->read_stdout(); });
  impl->err_reader = std::thread([impl] { impl->read_stderr(); });
}

ChildSession::~ChildSession() {
  if (impl_ != nullptr) {
    stderr_tail_ = impl_->err_accum;
    impl_->terminate();
    delete impl_;
    impl_ = nullptr;
  }
}

bool ChildSession::alive() const {
  if (impl_ == nullptr || !impl_->process.valid()) return false;
  DWORD code = 0;
  if (!::GetExitCodeProcess(impl_->process.get(), &code)) return false;
  return code == STILL_ACTIVE;
}

void ChildSession::write_line(const std::string& line) {
  write_raw(line + "\n");
}

void ChildSession::write_raw(const std::string& data) {
  if (impl_ == nullptr || !impl_->stdin_w.valid()) return;
  write_all_pipe(impl_->stdin_w.get(), data);
}

void ChildSession::close_stdin() {
  if (impl_ != nullptr) impl_->stdin_w.reset();
}

bool ChildSession::read_line(std::string* line, int timeout_ms) {
  if (impl_ == nullptr) return false;
  std::unique_lock<std::mutex> lock(impl_->m);
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  impl_->cv.wait_until(lock, deadline,
                       [&] { return !impl_->lines.empty() || impl_->eof; });
  if (impl_->lines.empty()) return false;
  *line = std::move(impl_->lines.front());
  impl_->lines.pop_front();
  return true;
}

bool ChildSession::wait(int timeout_ms, int* exit_code) {
  if (impl_ == nullptr) return false;
  std::unique_lock<std::mutex> lock(impl_->m);
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  impl_->cv.wait_until(lock, deadline, [&] { return impl_->eof; });
  lock.unlock();
  if (!impl_->eof) return false;
  DWORD code = 0;
  ::WaitForSingleObject(impl_->process.get(), static_cast<DWORD>(timeout_ms));
  if (!::GetExitCodeProcess(impl_->process.get(), &code)) return false;
  if (exit_code != nullptr) *exit_code = static_cast<int>(code);
  return true;
}

void ChildSession::terminate() {
  if (impl_ != nullptr) impl_->terminate();
}

#else  // POSIX

ProcResult run_process(const ProcSpec& spec) {
  ProcResult res;
  res.display = quote_display(spec.args);
  const double t0 = monotonic_ms();
  ChildProcess child;
  try {
    child = spawn(spec);
  } catch (const std::exception& e) {
    res.spawn_failed = true;
    res.err = e.what();
    return res;
  }
  std::string out_data;
  std::string err_data;
  std::thread out_reader([&] { out_data = read_all_fd(child.stdout_fd); });
  std::thread err_reader([&] { err_data = read_all_fd(child.stderr_fd); });
  std::thread in_writer([&] {
    if (!spec.stdin_data.empty()) write_all_fd(child.stdin_fd, spec.stdin_data);
    ::close(child.stdin_fd);
  });
  in_writer.join();
  out_reader.join();
  err_reader.join();
  ::close(child.stdout_fd);
  ::close(child.stderr_fd);
  int status = 0;
  ::waitpid(child.pid, &status, 0);
  res.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  res.out = std::move(out_data);
  res.err = std::move(err_data);
  res.elapsed_ms = monotonic_ms() - t0;
  return res;
}

struct ChildSession::Impl {
  pid_t pid = 0;
  int stdin_fd = -1;
  int stdout_fd = -1;
  int stderr_fd = -1;
  std::thread out_reader;
  std::thread err_reader;
  std::mutex m;
  std::condition_variable cv;
  std::deque<std::string> lines;
  bool eof = false;
  std::string err_accum;

  ~Impl() { terminate(); }

  void terminate() {
    if (pid > 0) ::kill(pid, SIGKILL);
    if (stdin_fd >= 0) ::close(stdin_fd);
    stdin_fd = -1;
    if (out_reader.joinable()) out_reader.join();
    if (err_reader.joinable()) err_reader.join();
    if (stdout_fd >= 0) ::close(stdout_fd);
    if (stderr_fd >= 0) ::close(stderr_fd);
    stdout_fd = stderr_fd = -1;
    if (pid > 0) ::waitpid(pid, nullptr, 0);
    pid = 0;
  }

  void read_stdout() {
    char buf[4096];
    std::string line_buf;
    while (true) {
      ssize_t got = ::read(stdout_fd, buf, sizeof(buf));
      if (got <= 0) break;
      for (ssize_t i = 0; i < got; ++i) {
        char c = buf[i];
        if (c == '\n') {
          std::string line = line_buf;
          if (!line.empty() && line.back() == '\r') line.pop_back();
          line_buf.clear();
          {
            std::lock_guard<std::mutex> lock(m);
            lines.push_back(std::move(line));
          }
          cv.notify_all();
        } else {
          line_buf.push_back(c);
        }
      }
    }
    if (!line_buf.empty()) {
      std::lock_guard<std::mutex> lock(m);
      lines.push_back(line_buf);
      cv.notify_all();
    }
    {
      std::lock_guard<std::mutex> lock(m);
      eof = true;
    }
    cv.notify_all();
  }

  void read_stderr() {
    char buf[4096];
    while (true) {
      ssize_t got = ::read(stderr_fd, buf, sizeof(buf));
      if (got <= 0) break;
      err_accum.append(buf, static_cast<std::size_t>(got));
      if (err_accum.size() > 8192) err_accum.erase(0, err_accum.size() - 8192);
    }
  }
};

ChildSession::ChildSession(std::filesystem::path exe,
                           std::vector<std::string> args, EnvList env,
                           std::filesystem::path cwd) {
  ProcSpec spec;
  spec.exe = exe;
  spec.args = args;
  spec.env = env;
  spec.cwd = cwd;
  ChildProcess child = spawn(spec);
  impl_ = new Impl();
  impl_->pid = child.pid;
  impl_->stdin_fd = child.stdin_fd;
  impl_->stdout_fd = child.stdout_fd;
  impl_->stderr_fd = child.stderr_fd;
  Impl* impl = impl_;
  impl->out_reader = std::thread([impl] { impl->read_stdout(); });
  impl->err_reader = std::thread([impl] { impl->read_stderr(); });
}

ChildSession::~ChildSession() {
  if (impl_ != nullptr) {
    stderr_tail_ = impl_->err_accum;
    delete impl_;
    impl_ = nullptr;
  }
}

bool ChildSession::alive() const {
  if (impl_ == nullptr || impl_->pid <= 0) return false;
  int status = 0;
  pid_t r = ::waitpid(impl_->pid, &status, WNOHANG);
  return r == 0;
}

void ChildSession::write_line(const std::string& line) {
  write_raw(line + "\n");
}

void ChildSession::write_raw(const std::string& data) {
  if (impl_ == nullptr || impl_->stdin_fd < 0) return;
  write_all_fd(impl_->stdin_fd, data);
}

void ChildSession::close_stdin() {
  if (impl_ != nullptr && impl_->stdin_fd >= 0) {
    ::close(impl_->stdin_fd);
    impl_->stdin_fd = -1;
  }
}

bool ChildSession::read_line(std::string* line, int timeout_ms) {
  if (impl_ == nullptr) return false;
  std::unique_lock<std::mutex> lock(impl_->m);
  auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  impl_->cv.wait_until(lock, deadline,
                       [&] { return !impl_->lines.empty() || impl_->eof; });
  if (impl_->lines.empty()) return false;
  *line = std::move(impl_->lines.front());
  impl_->lines.pop_front();
  return true;
}

bool ChildSession::wait(int timeout_ms, int* exit_code) {
  if (impl_ == nullptr || impl_->pid <= 0) return false;
  auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    int status = 0;
    pid_t r = ::waitpid(impl_->pid, &status, WNOHANG);
    if (r == impl_->pid) {
      if (exit_code != nullptr) {
        *exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
      }
      impl_->pid = 0;
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

void ChildSession::terminate() {
  if (impl_ != nullptr) impl_->terminate();
}

#endif

}  // namespace ct
