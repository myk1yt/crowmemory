#include "test_framework.hpp"

#include <cmath>

#include "support.hpp"

namespace ct {

std::vector<TestCase>& registry() {
  static std::vector<TestCase> tests;
  return tests;
}

Registrar::Registrar(const char* id, const char* tier, const char* surface,
                     const char* phase, const char* summary,
                     void (*fn)(Context&)) {
  TestCase tc;
  tc.id = id;
  tc.tier = tier;
  tc.surface = surface;
  tc.phase = phase;
  tc.summary = summary;
  tc.fn = fn;
  registry().push_back(std::move(tc));
}

void fail_at(const char* file, int line, const std::string& msg) {
  throw Failure(std::string(file) + ":" + std::to_string(line) + ": " + msg);
}

void expect_impl(bool ok, const std::string& detail, const char* file,
                 int line) {
  if (!ok) fail_at(file, line, detail);
}

void expect_near(double a, double b, double tol, const char* ea,
                 const char* eb, const char* file, int line) {
  if (!(std::fabs(a - b) <= tol)) {
    expect_impl(false,
                std::string("expected |") + ea + " - " + eb + "| <= " +
                    fmt_num(tol, 6) + ", got " + fmt_num(a, 6) + " vs " +
                    fmt_num(b, 6),
                file, line);
  }
}

void expect_contains(std::string_view hay, std::string_view needle,
                     const char* hay_expr, const char* file, int line) {
  if (!contains(hay, needle)) {
    expect_impl(false,
                std::string(hay_expr) + " must contain \"" +
                    std::string(needle) + "\"; actual: \"" +
                    std::string(hay.substr(0, 2000)) + "\"",
                file, line);
  }
}

void expect_not_contains(std::string_view hay, std::string_view needle,
                         const char* hay_expr, const char* file, int line) {
  if (contains(hay, needle)) {
    expect_impl(false,
                std::string(hay_expr) + " must NOT contain \"" +
                    std::string(needle) + "\"; actual: \"" +
                    std::string(hay.substr(0, 2000)) + "\"",
                file, line);
  }
}

void expect_starts_with(std::string_view hay, std::string_view prefix,
                        const char* hay_expr, const char* file, int line) {
  if (!starts_with(hay, prefix)) {
    expect_impl(false,
                std::string(hay_expr) + " must start with \"" +
                    std::string(prefix) + "\"; actual: \"" +
                    std::string(hay.substr(0, 2000)) + "\"",
                file, line);
  }
}

}  // namespace ct
