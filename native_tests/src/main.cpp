// Runner for the native black-box suite.
//
// Modes:
//   --binary PATH        the crow executable under test (required)
//   --tier NAME          run every test whose tier matches exactly
//   --surface NAME       all (default), product, or research
//   --filter TEXT        run every test whose id/tier/surface/phase contains TEXT
//   --only ID            run exactly one test id
//   --list               print "id<TAB>tier<TAB>surface<TAB>phase<TAB>summary"
//   --selftest           prove the harness can fail (deliberate-failure child)
//   -v/--verbose         print each test as it runs
//
// Exit codes: 0 all selected tests passed, 1 a test failed, 2 usage/config
// error (including an empty selection: a mistyped filter must never look green).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "harness.hpp"
#include "support.hpp"
#include "test_framework.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

namespace fs = ct::fs;

fs::path self_exe_path(const char* argv0) {
#ifdef _WIN32
  wchar_t buf[4096];
  DWORD n = ::GetModuleFileNameW(nullptr, buf, 4096);
  if (n > 0 && n < 4096) return fs::path(std::wstring(buf, n));
#endif
  fs::path p = ct::path_from_utf8(argv0 != nullptr ? argv0 : "");
  std::error_code ec;
  fs::path abs = fs::absolute(p, ec);
  return ec ? p : abs;
}

struct Options {
  fs::path binary;
  std::string tier;
  std::string surface;
  std::string filter;
  std::string only;
  bool list = false;
  bool selftest = false;
  bool child_fail = false;
  bool child_pass = false;
  bool verbose = false;
};

void usage() {
  std::printf(
      "usage: crow_native_tests --binary <path/to/crow[.exe]> [--tier NAME]\n"
      "                         [--surface all|product|research]\n"
      "                         [--filter TEXT] [--only ID] [--list] [-v]\n"
      "                         [--selftest | --selftest-child-fail |\n"
      "                          --selftest-child-pass]\n");
}

bool parse_options(int argc, char** argv, Options* opt) {
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto need = [&](const char* name) -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "%s requires a value\n", name);
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "--binary") {
      opt->binary = ct::path_from_utf8(need("--binary"));
    } else if (a == "--tier") {
      opt->tier = need("--tier");
    } else if (a == "--surface") {
      opt->surface = ct::lower(need("--surface"));
      if (opt->surface != "all" && opt->surface != "product" &&
          opt->surface != "research") {
        std::fprintf(stderr, "invalid surface: %s\n", opt->surface.c_str());
        return false;
      }
    } else if (a == "--filter") {
      opt->filter = ct::lower(need("--filter"));
    } else if (a == "--only") {
      opt->only = need("--only");
    } else if (a == "--list") {
      opt->list = true;
    } else if (a == "--selftest") {
      opt->selftest = true;
    } else if (a == "--selftest-child-fail") {
      opt->child_fail = true;
    } else if (a == "--selftest-child-pass") {
      opt->child_pass = true;
    } else if (a == "-v" || a == "--verbose") {
      opt->verbose = true;
    } else if (a == "-h" || a == "--help") {
      usage();
      std::exit(0);
    } else {
      std::fprintf(stderr, "unknown argument: %s\n", a.c_str());
      usage();
      return false;
    }
  }
  return true;
}

std::vector<ct::TestCase*> select(const Options& opt) {
  std::vector<ct::TestCase*> out;
  for (auto& tc : ct::registry()) {
    if (!opt.only.empty()) {
      if (tc.id == opt.only) out.push_back(&tc);
      continue;
    }
    if (!opt.tier.empty() && tc.tier != opt.tier) continue;
    if (!opt.surface.empty() && opt.surface != "all" &&
        tc.surface != opt.surface) continue;
    if (!opt.filter.empty()) {
      const std::string hay = ct::lower(tc.id + " " + tc.tier + " " +
                                        tc.surface + " " + tc.phase + " " +
                                        tc.summary);
      if (hay.find(opt.filter) == std::string::npos) continue;
    }
    if (opt.tier.empty() && opt.filter.empty()) {
      // A bare run executes product and research contracts, so the unfiltered
      // CTest run keeps every research failure visible.
      out.push_back(&tc);
      continue;
    }
    out.push_back(&tc);
  }
  std::stable_sort(out.begin(), out.end(),
                   [](const ct::TestCase* a, const ct::TestCase* b) {
                     if (a->tier != b->tier) return a->tier < b->tier;
                     return a->id < b->id;
                   });
  return out;
}

int run_deliberate_failure_child() {
  std::printf("[ RUN      ] selftest.deliberate_failure\n");
  try {
    CT_EQ(2 + 2, 5);
  } catch (const ct::Failure& f) {
    std::printf("[  FAILED  ] selftest.deliberate_failure: %s\n", f.what());
    std::printf("# 1 test, 0 passed, 1 failed\n");
    return 42;  // non-zero on purpose: the parent asserts this
  }
  std::printf("[       OK ] selftest.deliberate_failure (unexpected)\n");
  return 0;
}

int run_selftest(const fs::path& self) {
  auto spawn_child = [&](const std::vector<std::string>& args,
                         ct::ProcResult* res) {
    ct::ProcSpec spec;
    spec.exe = self;
    spec.args = args;
    ct::EnvList env;
    spec.env = env;
    spec.timeout_ms = 60000;
    *res = ct::run_process(spec);
  };

  int failures = 0;
  auto check = [&](bool ok, const std::string& what) {
    std::printf("[ %s ] %s\n", ok ? "      OK" : "  FAILED", what.c_str());
    if (!ok) ++failures;
  };

  // 1. The harness must be able to fail: a child running a deliberately broken
  //    test has to return non-zero, with the assertion detail on stdout. A
  //    framework whose failures are swallowed would pass every suite.
  ct::ProcResult bad;
  spawn_child({"--selftest-child-fail"}, &bad);
  check(!bad.spawn_failed, "deliberate-failure child spawns");
  check(bad.exit_code == 42,
        "deliberate-failure child returns 42 (got " +
            std::to_string(bad.exit_code) + ")");
  check(ct::contains(bad.out, "FAILED  ] selftest.deliberate_failure"),
        "deliberate-failure child reports the failing test id");
  check(ct::contains(bad.out, "expected"),
        "deliberate-failure child prints the assertion detail");
  check(ct::contains(bad.out, "1 failed"),
        "deliberate-failure child prints a failure summary");

  // 2. A passing child returns 0: the assertion path is not "always fail".
  ct::ProcResult good;
  spawn_child({"--selftest-child-pass"}, &good);
  check(good.exit_code == 0,
        "passing child returns 0 (got " + std::to_string(good.exit_code) + ")");

  // 3. An empty selection is a configuration error, not a green run.
  ct::ProcResult empty;
  spawn_child({"--tier", "no_such_tier", "--binary", "does-not-exist"}, &empty);
  check(empty.exit_code == 2,
        "empty selection exits 2 (got " + std::to_string(empty.exit_code) +
            ")");
  check(ct::contains(empty.out + empty.err, "selection"),
        "empty selection explains itself");

  // 4. A mistyped --only id is also a configuration error.
  ct::ProcResult unknown;
  spawn_child({"--only", "no.such.test", "--binary", "does-not-exist"},
              &unknown);
  check(unknown.exit_code == 2,
        "unknown --only exits 2 (got " + std::to_string(unknown.exit_code) +
            ")");

  std::printf("\n# harness self-test: %d check(s) failed\n", failures);
  return failures == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  if (!parse_options(argc, argv, &opt)) return 2;
  const fs::path self = self_exe_path(argc > 0 ? argv[0] : nullptr);

  if (opt.child_fail) return run_deliberate_failure_child();
  if (opt.child_pass) {
    std::printf("[       OK ] selftest.passing_child\n");
    return 0;
  }
  if (opt.selftest) return run_selftest(self);

  std::vector<ct::TestCase*> tests = select(opt);

  if (opt.list) {
    for (const auto* tc : tests) {
      std::printf("%s\t%s\t%s\t%s\t%s\n", tc->id.c_str(), tc->tier.c_str(),
                  tc->surface.c_str(), tc->phase.c_str(), tc->summary.c_str());
    }
    if (tests.empty()) {
      std::fprintf(stderr, "no tests matched the selection\n");
      return 2;
    }
    return 0;
  }

  if (tests.empty()) {
    std::fprintf(stderr,
                 "no tests matched the selection (tier=\"%s\" filter=\"%s\" "
                 "only=\"%s\"); an empty selection is an error, never a pass\n",
                 opt.tier.c_str(), opt.filter.c_str(), opt.only.c_str());
    return 2;
  }

  if (opt.binary.empty()) {
    std::fprintf(stderr,
                 "--binary is required: point it at the built crow executable\n");
    return 2;
  }
  if (!ct::file_exists(opt.binary)) {
    std::fprintf(stderr, "binary under test not found: %s\n",
                 ct::path_to_utf8(opt.binary).c_str());
    return 2;
  }

  std::printf("# crow native black-box suite\n");
  std::printf("# binary  : %s\n", ct::path_to_utf8(opt.binary).c_str());
  std::printf("# selected: %zu test(s)%s%s surface=%s\n", tests.size(),
              opt.tier.empty() ? "" : " tier=",
              opt.tier.empty() ? "" : opt.tier.c_str(),
              opt.surface.empty() ? "all" : opt.surface.c_str());
  std::fflush(stdout);

  int passed = 0;
  int failed = 0;
  std::vector<std::string> failures;

  for (auto* tc : tests) {
    if (opt.verbose) {
      std::printf("[ RUN      ] %s  (%s)\n", tc->id.c_str(),
                  tc->summary.c_str());
      std::fflush(stdout);
    }
    const double started = ct::monotonic_ms();
    ct::TempDir temp("nt");
    ct::Context ctx(opt.binary, temp.path());
    std::string failure;
    try {
      tc->fn(ctx);
    } catch (const ct::Failure& f) {
      failure = f.what();
    } catch (const std::exception& e) {
      failure = std::string("exception: ") + e.what();
    } catch (...) {
      failure = "unknown exception";
    }
    const double elapsed = ct::monotonic_ms() - started;

    for (const auto& line : ctx.reports()) {
      std::printf("# report  : %s\n", line.c_str());
    }

    if (failure.empty()) {
      ++passed;
      if (opt.verbose) {
        std::printf("[       OK ] %s (%.0f ms)\n", tc->id.c_str(), elapsed);
      }
    } else {
      ++failed;
      std::printf("[  FAILED  ] %s: %s\n", tc->id.c_str(), failure.c_str());
      failures.push_back(tc->id + ": " + failure);
    }
    std::fflush(stdout);
  }

  std::printf("# ------------------------------------------------------------\n");
  if (failed == 0) {
    std::printf("# %zu tests, %d passed, 0 failed, 0 skipped\n", tests.size(),
                passed);
  } else {
    std::printf("# %zu tests, %d passed, %d failed, 0 skipped\n", tests.size(),
                passed, failed);
    for (const auto& f : failures) {
      std::printf("#   %s\n", f.c_str());
    }
  }
  return failed == 0 ? 0 : 1;
}
