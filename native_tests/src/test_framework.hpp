// Tiny test framework for the native black-box suite.
//
// Why not Catch2/GoogleTest: the migration must not add a test dependency that
// the offline build has to vendor, and the suite has to prove its own harness
// can fail. The framework therefore keeps everything it needs in-tree and runs
// a deliberate-failure child process (see main.cpp, --selftest).
#pragma once

#include <cstddef>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace ct {

class Context;

struct Failure : std::runtime_error {
  explicit Failure(const std::string& what) : std::runtime_error(what) {}
};

struct TestCase {
  std::string id;
  std::string tier;    // tier1..tier4, or "selftest"
  std::string surface;  // product default gate or research contract gate
  std::string phase;   // implementation phase that turns it green
  std::string summary;
  void (*fn)(Context&) = nullptr;
};

std::vector<TestCase>& registry();

struct Registrar {
  Registrar(const char* id, const char* tier, const char* surface,
            const char* phase, const char* summary, void (*fn)(Context&));
};

[[noreturn]] void fail_at(const char* file, int line, const std::string& msg);

void expect_impl(bool ok, const std::string& detail, const char* file,
                 int line);

template <class T>
std::string to_text(const T& value) {
  if constexpr (requires(std::ostream& os, const T& v) { os << v; }) {
    std::ostringstream os;
    os << value;
    return os.str();
  } else {
    return "<unprintable>";
  }
}

template <class A, class B>
void expect_eq(const A& a, const B& b, const char* ea, const char* eb,
               const char* file, int line) {
  if (!(a == b)) {
    expect_impl(false,
                std::string("expected ") + ea + " == " + eb + ", got \"" +
                    to_text(a) + "\" vs \"" + to_text(b) + "\"",
                file, line);
  }
}

template <class A, class B>
void expect_ne(const A& a, const B& b, const char* ea, const char* eb,
               const char* file, int line) {
  if (!(a != b)) {
    expect_impl(false,
                std::string("expected ") + ea + " != " + eb + ", both are \"" +
                    to_text(a) + "\"",
                file, line);
  }
}

template <class A, class B>
void expect_lt(const A& a, const B& b, const char* ea, const char* eb,
               const char* file, int line) {
  if (!(a < b)) {
    expect_impl(false,
                std::string("expected ") + ea + " < " + eb + ", got " +
                    to_text(a) + " vs " + to_text(b),
                file, line);
  }
}

template <class A, class B>
void expect_le(const A& a, const B& b, const char* ea, const char* eb,
               const char* file, int line) {
  if (!(a <= b)) {
    expect_impl(false,
                std::string("expected ") + ea + " <= " + eb + ", got " +
                    to_text(a) + " vs " + to_text(b),
                file, line);
  }
}

template <class A, class B>
void expect_gt(const A& a, const B& b, const char* ea, const char* eb,
               const char* file, int line) {
  if (!(a > b)) {
    expect_impl(false,
                std::string("expected ") + ea + " > " + eb + ", got " +
                    to_text(a) + " vs " + to_text(b),
                file, line);
  }
}

template <class A, class B>
void expect_ge(const A& a, const B& b, const char* ea, const char* eb,
               const char* file, int line) {
  if (!(a >= b)) {
    expect_impl(false,
                std::string("expected ") + ea + " >= " + eb + ", got " +
                    to_text(a) + " vs " + to_text(b),
                file, line);
  }
}

void expect_near(double a, double b, double tol, const char* ea,
                 const char* eb, const char* file, int line);
void expect_contains(std::string_view hay, std::string_view needle,
                     const char* hay_expr, const char* file, int line);
void expect_not_contains(std::string_view hay, std::string_view needle,
                         const char* hay_expr, const char* file, int line);
void expect_starts_with(std::string_view hay, std::string_view prefix,
                        const char* hay_expr, const char* file, int line);

}  // namespace ct

#define CT_CAT_INNER(a, b) a##b
#define CT_CAT(a, b) CT_CAT_INNER(a, b)

#define CT_TEST(ID, TIER, PHASE, SUMMARY, ...)                              \
  static void CT_CAT(ct_body_, __LINE__)(::ct::Context& ctx);               \
  static ::ct::Registrar CT_CAT(ct_reg_, __LINE__)(                         \
      ID, TIER, "product", PHASE, SUMMARY, &CT_CAT(ct_body_, __LINE__));    \
  static void CT_CAT(ct_body_, __LINE__)([[maybe_unused]] ::ct::Context& ctx) \
      __VA_ARGS__

#define CT_RESEARCH_TEST(ID, TIER, PHASE, SUMMARY, ...)                      \
  static void CT_CAT(ct_body_, __LINE__)(::ct::Context& ctx);               \
  static ::ct::Registrar CT_CAT(ct_reg_, __LINE__)(                         \
      ID, TIER, "research", PHASE, SUMMARY, &CT_CAT(ct_body_, __LINE__));    \
  static void CT_CAT(ct_body_, __LINE__)(                                \
      [[maybe_unused]] ::ct::Context& ctx) __VA_ARGS__

#define CT_FAIL(msg) ::ct::fail_at(__FILE__, __LINE__, (msg))
#define CT_EXPECT(cond) ::ct::expect_impl((cond), #cond, __FILE__, __LINE__)
#define CT_TRUE(cond) ::ct::expect_impl((cond), #cond, __FILE__, __LINE__)
#define CT_FALSE(cond) \
  ::ct::expect_impl(!(cond), std::string("!(") + #cond + ")", __FILE__, __LINE__)
#define CT_EQ(a, b) ::ct::expect_eq((a), (b), #a, #b, __FILE__, __LINE__)
#define CT_NE(a, b) ::ct::expect_ne((a), (b), #a, #b, __FILE__, __LINE__)
#define CT_LT(a, b) ::ct::expect_lt((a), (b), #a, #b, __FILE__, __LINE__)
#define CT_LE(a, b) ::ct::expect_le((a), (b), #a, #b, __FILE__, __LINE__)
#define CT_GT(a, b) ::ct::expect_gt((a), (b), #a, #b, __FILE__, __LINE__)
#define CT_GE(a, b) ::ct::expect_ge((a), (b), #a, #b, __FILE__, __LINE__)
#define CT_NEAR(a, b, tol) \
  ::ct::expect_near((a), (b), (tol), #a, #b, __FILE__, __LINE__)
#define CT_CONTAINS(hay, needle) \
  ::ct::expect_contains((hay), (needle), #hay, __FILE__, __LINE__)
#define CT_NOT_CONTAINS(hay, needle) \
  ::ct::expect_not_contains((hay), (needle), #hay, __FILE__, __LINE__)
#define CT_STARTS_WITH(hay, prefix) \
  ::ct::expect_starts_with((hay), (prefix), #hay, __FILE__, __LINE__)
