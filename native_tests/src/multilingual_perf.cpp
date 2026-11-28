// Tier 4 multilingual performance and host protocol.
//
// The fixed budget is unchanged from TEST_READY (cold CLI recall: 5 warmups +
// 30 fresh processes, median < 25 ms, p95 < 40 ms; nearest-rank percentiles).
// T0 additionally records the host fingerprint and raw samples so a reviewer
// can see machine load instead of arguing about one number.
#include <cstdlib>
#include <string>
#include <vector>

#include "harness.hpp"
#include "multilingual_corpus.hpp"

namespace {

using ct::json::Value;
using ct::MlCorpus;

std::string host_env(const char* name) {
  const char* v = std::getenv(name);
  return v != nullptr ? std::string(v) : std::string("unknown");
}

}  // namespace

CT_TEST("tier4.ml.host_fingerprint_and_cold_samples", "tier4", "T5",
        "prints the acceptance host fingerprint and raw cold-recall samples",
        {
          std::string onedrive = "no";
          if (ct::path_to_utf8(ct::path_from_utf8(CT_FIXTURE_DIR))
                  .find("OneDrive") != std::string::npos) {
            onedrive = "yes (checkout under OneDrive)";
          }
          ctx.report("host.name=" + host_env("COMPUTERNAME"));
          ctx.report("host.cpu=" + host_env("PROCESSOR_IDENTIFIER"));
          ctx.report("host.os=" + host_env("OS"));
          ctx.report("host.configure=cmake -B build -DCMAKE_BUILD_TYPE=Release"
                     " (generator per CMakeCache, acceptance via"
                     " ctest --test-dir build --output-on-failure)");
          ctx.report("host.onedrive=" + onedrive);

          const MlCorpus c = ct::load_ml_corpus();
          ctx.ingest("context", "host fingerprint probe", c.memories[0].value,
                     {"--polarity", "1.0"});
          std::vector<double> samples;
          for (int i = 0; i < 10; ++i) {
            const double t0 = ct::monotonic_ms();
            Value hits = ct::ml_recall(ctx, c.memories[0].exact, 3);
            const double t1 = ct::monotonic_ms();
            CT_GE(hits.size(), std::size_t(1));
            samples.push_back(t1 - t0);
          }
          ctx.report("cold-samples " + ct::format_samples(samples, 2));
          for (double s : samples) CT_TRUE(s > 0.0);
        })

CT_TEST("tier4.ml.cold_cli_recall_budget_multilingual", "tier4", "T2",
        "fixed cold protocol over a 240-row multilingual bank: median < 25 ms"
        " and p95 < 40 ms with raw samples printed",
        {
          const MlCorpus c = ct::load_ml_corpus();

          // 240 deterministic rows through one MCP session, then checkpoint.
          std::vector<Value> reqs;
          int id = 1;
          for (int n = 0; n < 240; ++n) {
            const auto& m = c.memories[static_cast<std::size_t>(n) %
                                       c.memories.size()];
            Value args = Value::object();
            args.set("key", Value::string("perf multilingual row " +
                                          std::to_string(n)));
            args.set("value", Value::string(m.value));
            args.set("register", Value::string("context"));
            args.set("polarity", Value::number(0.5));
            Value params = Value::object();
            params.set("name", Value::string("crow_ingest"));
            params.set("arguments", std::move(args));
            reqs.push_back(
                ct::mcp_request(id++, "tools/call", std::move(params)));
          }
          ct::McpResult seed = ct::mcp_roundtrip(ctx, reqs);
          CT_EQ(seed.exit_code, 0);
          Value backup = ctx.admin("backup",
                                   ct::obj({{"action",
                                             Value::string("create")}}));
          CT_TRUE(backup.is_object());

          const std::string query = c.memories[0].exact;
          for (int i = 0; i < 5; ++i) {
            ct::ProcResult warm =
                ctx.crow({"recall", "--query", query, "--top-k", "3",
                          "--no-stats"});
            ctx.expect_ok(warm);
          }
          std::vector<double> samples;
          for (int i = 0; i < 30; ++i) {
            const double t0 = ct::monotonic_ms();
            ct::ProcResult r = ctx.crow({"recall", "--query", query,
                                         "--top-k", "3", "--no-stats"});
            const double t1 = ct::monotonic_ms();
            ctx.expect_ok(r);
            samples.push_back(t1 - t0);
          }
          const double med = ct::median(samples);
          const double p95 = ct::percentile(samples, 0.95);
          ctx.report("cold-cli samples_ms=" + ct::format_samples(samples, 2));
          ctx.report("cold-cli median_ms=" + ct::fmt_num(med, 2) +
                     " p95_ms=" + ct::fmt_num(p95, 2) +
                     " n=" + std::to_string(samples.size()) +
                     " budget=median<25 p95<40");
          CT_LT(med, 25.0);
          CT_LT(p95, 40.0);
        })
