// Harness self-tests: the suite must prove that IT can fail.
//
// A green test run means nothing if the framework silently swallows failures,
// if a mistyped filter selects zero tests, or if the isolation guard lets a
// child inherit the developer's real home. These tests exercise those paths
// with real child processes.
#include <algorithm>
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

ct::fs::path self_executable() {
#ifdef _WIN32
  wchar_t buf[4096];
  DWORD n = ::GetModuleFileNameW(nullptr, buf, 4096);
  if (n > 0 && n < 4096) return ct::fs::path(std::wstring(buf, n));
#endif
  return ct::fs::path(ct::to_wide("crow_native_tests"));
}

ct::ProcResult run_self(const std::vector<std::string>& args) {
  ct::ProcSpec spec;
  spec.exe = self_executable();
  spec.args = args;
  spec.env = {};
  spec.timeout_ms = 120000;
  return ct::run_process(spec);
}

CT_TEST("selftest.deliberate_failure_child_exits_nonzero", "selftest", "0",
        "a child running a deliberately broken test returns non-zero with the"
        " assertion detail", {
          ct::ProcResult bad = run_self({"--selftest-child-fail"});
          CT_FALSE(bad.spawn_failed);
          CT_EQ(bad.exit_code, 42);
          CT_CONTAINS(bad.out, "FAILED  ] selftest.deliberate_failure");
          CT_CONTAINS(bad.out, "expected");
          CT_CONTAINS(bad.out, "1 failed");

          ct::ProcResult good = run_self({"--selftest-child-pass"});
          CT_EQ(good.exit_code, 0);
          CT_CONTAINS(good.out, "OK");
        })

CT_TEST("selftest.empty_selection_is_an_error", "selftest", "0",
        "a mistyped tier or --only id exits 2 instead of reporting success", {
          ct::ProcResult tier = run_self(
              {"--tier", "no_such_tier", "--binary", "does-not-exist"});
          CT_EQ(tier.exit_code, 2);
          CT_CONTAINS(tier.out + tier.err, "selection");

          ct::ProcResult only = run_self(
              {"--only", "no.such.test", "--binary", "does-not-exist"});
          CT_EQ(only.exit_code, 2);
        })

CT_TEST("selftest.isolation_guard_rejects_unsafe_home", "selftest", "0",
        "the harness refuses any CROW_HOME outside its per-test temp root", {
          bool outside_rejected = false;
          try {
            ctx.require_isolated(ctx.root().parent_path() / "elsewhere",
                                 "CROW_HOME");
          } catch (const ct::Failure& f) {
            outside_rejected = ct::contains(f.what(), "isolation guard");
          }
          CT_TRUE(outside_rejected);

          bool inside_accepted = true;
          try {
            ctx.require_isolated(ctx.home(), "CROW_HOME");
          } catch (...) {
            inside_accepted = false;
          }
          CT_TRUE(inside_accepted);

          bool env_rejected = false;
          try {
            ctx.validate_env({{"CROW_HOME", "C:\\Windows"}});
          } catch (const ct::Failure& f) {
            env_rejected = ct::contains(f.what(), "isolation guard");
          }
          CT_TRUE(env_rejected);
        })

CT_TEST("selftest.registry_is_complete_and_unique", "selftest", "0",
        "the registry covers every registered tier with unique ids and known phases",
        {
          std::vector<std::string> ids;
          int product_count = 0;
          int research_count = 0;
          int tier_counts[10] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
          for (const auto& tc : ct::registry()) {
            ids.push_back(tc.id);
            CT_FALSE(tc.summary.empty());
            CT_FALSE(tc.surface.empty());
            CT_FALSE(tc.phase.empty());
            CT_TRUE(tc.surface == "product" || tc.surface == "research");
            if (tc.surface == "product") ++product_count;
            if (tc.surface == "research") ++research_count;
            CT_TRUE(tc.fn != nullptr);
            if (tc.tier == "selftest") ++tier_counts[0];
            else if (tc.tier == "tier1") ++tier_counts[1];
            else if (tc.tier == "tier2") ++tier_counts[2];
            else if (tc.tier == "tier3") ++tier_counts[3];
            else if (tc.tier == "tier4") ++tier_counts[4];
            else if (tc.tier == "titans_cli") ++tier_counts[5];
            else if (tc.tier == "sleep_wiring") ++tier_counts[6];
            else if (tc.tier == "posttool_brain") ++tier_counts[7];
            else if (tc.tier == "ingest_parity") ++tier_counts[8];
            // T3 negative-lesson lifecycle unit (TU-E), registered by the
            // multilingual recall session.
            else if (tc.tier == "lifecycle") ++tier_counts[9];
            else CT_FAIL("unknown tier: " + tc.tier);
          }
          std::sort(ids.begin(), ids.end());
          for (std::size_t i = 1; i < ids.size(); ++i) CT_NE(ids[i - 1], ids[i]);
          CT_GE(ids.size(), std::size_t(60));
          CT_GT(product_count, 0);
          CT_GT(research_count, 0);
          for (int count : tier_counts) CT_GT(count, 0);
        })

CT_TEST("selftest.json_reader_rejects_malformed_input", "selftest", "0",
        "the JSON reader used for assertions fails closed on bad input", {
          const std::vector<std::string> bad = {
              "\"unterminated", "{\"a\": }", "[1,2,", "{\"a\":1} trailing",
              "nul", "\"\\uZZZZ\"", "{\"a\": 1e999}",
          };
          for (const auto& text : bad) {
            bool threw = false;
            try {
              ct::json::parse(text);
            } catch (const ct::json::Error&) {
              threw = true;
            }
            CT_TRUE(threw);
          }
          const std::string deep = "[" + std::string(2000, '[') +
                                   std::string(2000, ']') + "]";
          bool deep_threw = false;
          try {
            ct::json::parse(deep, 512);
          } catch (const ct::json::Error&) {
            deep_threw = true;
          }
          CT_TRUE(deep_threw);

          ct::json::Value ok = ct::json::parse(
              "{\"s\":\"한국어\",\"n\":1.5,\"b\":true,\"a\":[1,null]}");
          CT_EQ(ok.at("s").as_string(), std::string("한국어"));
          CT_NEAR(ok.at("n").as_number(), 1.5, 1e-12);
          CT_TRUE(ok.at("b").as_bool());
          CT_EQ(ok.at("a").size(), std::size_t(2));
        })

CT_TEST("selftest.scratch_paths_distinguish_files_and_directories", "selftest",
        "0",
        "scratch_file never creates a directory, so writes reach the binary"
        " instead of throwing", {
          ct::fs::path dir = ctx.scratch_dir("subdir");
          CT_TRUE(ct::dir_exists(dir));

          // A file path must stay a non-existent file until the test writes it.
          ct::fs::path bank = ctx.scratch_file("subdir/bank.json");
          CT_FALSE(ct::dir_exists(bank));
          CT_FALSE(ct::file_exists(bank));
          ct::write_file(bank, "{\"entries\":[]}");
          CT_TRUE(ct::file_exists(bank));
          CT_FALSE(ct::dir_exists(bank));
          CT_EQ(ct::read_file(bank), std::string("{\"entries\":[]}"));

          // The same must hold directly under the temp root, which is where the
          // migration fixtures live.
          ct::fs::path root_file = ctx.scratch_file("outside.db");
          ct::write_file(root_file, "x");
          CT_EQ(ct::read_file(root_file), std::string("x"));

          // Asking scratch_file for something that is already a directory is a
          // harness bug: refuse it and point at the right helper.
          bool refused = false;
          try {
            ctx.scratch_file("subdir");
          } catch (const ct::Failure& f) {
            refused = ct::contains(f.what(), "scratch_dir");
          }
          CT_TRUE(refused);
        })

CT_TEST("selftest.sha256_known_vectors", "selftest", "0",
        "the SHA-256 used for fixture integrity matches the published vectors",
        {
          CT_EQ(ct::sha256_hex(""),
                std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495"
                            "991b7852b855"));
          CT_EQ(ct::sha256_hex("abc"),
                std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410"
                            "ff61f20015ad"));
          CT_EQ(ct::sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
                std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ec"
                            "edd419db06c1"));
        })

}  // namespace
