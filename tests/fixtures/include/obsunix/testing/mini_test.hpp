#pragma once

// Dependency-free test harness. Usage:
//
//   #include "obsunix/testing/mini_test.hpp"
//   OBSUNIX_TEST(my_case) { CHECK(1 + 1 == 2); CHECK_EQ(a, b); REQUIRE(ptr); }
//
// and link obsunix_test_main_dep for main(). Run one case with
//   ./my-tests <substring-of-name>      list cases with: ./my-tests --list
// CHECK records a failure and continues; REQUIRE stops the current case.

#include <concepts>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace obsunix::testing {

struct TestCase {
  const char* name;
  void (*fn)();
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

inline int& failure_count() {
  static int failures = 0;
  return failures;
}

struct Registrar {
  Registrar(const char* name, void (*fn)()) { registry().push_back({name, fn}); }
};

struct RequireFailed : std::runtime_error {
  using std::runtime_error::runtime_error;
};

template <typename T>
std::string describe(const T& value) {
  using D = std::remove_cvref_t<T>;
  if constexpr (std::is_same_v<D, bool>) {
    return value ? "true" : "false";
  } else if constexpr (std::is_convertible_v<D, std::string_view>) {
    return "\"" + std::string(std::string_view(value)) + "\"";
  } else if constexpr (std::is_same_v<D, std::filesystem::path>) {
    return "path(\"" + value.string() + "\")";
  } else if constexpr (requires { to_string(value); }) {
    return std::string(to_string(value));
  } else if constexpr (std::is_enum_v<D>) {
    return "enum(" + std::to_string(static_cast<long long>(value)) + ")";
  } else if constexpr (std::is_arithmetic_v<D>) {
    return std::to_string(value);
  } else if constexpr (requires { value.value; }) {
    return "id(" + std::to_string(value.value) + ")";
  } else if constexpr (requires { value.has_value(); }) {
    return value.has_value() ? "some(" + describe(*value) + ")" : "none";
  } else {
    return "<value>";
  }
}

inline void report(const char* file, int line, const std::string& text) {
  ++failure_count();
  std::fprintf(stderr, "  FAIL %s:%d: %s\n", file, line, text.c_str());
}

template <typename A, typename B>
bool check_eq(const char* file, int line, const char* ea, const char* eb, const A& a, const B& b) {
  if (a == b) return true;
  report(file, line, std::string(ea) + " == " + eb + "  (" + describe(a) + " vs " + describe(b) + ")");
  return false;
}

}  // namespace obsunix::testing

#define OBSUNIX_TEST(name)                                                         \
  static void name();                                                              \
  static ::obsunix::testing::Registrar obsunix_registrar_##name(#name, &name);     \
  static void name()

#define CHECK(expr)                                                                \
  do {                                                                             \
    if (!(expr)) ::obsunix::testing::report(__FILE__, __LINE__, #expr);            \
  } while (0)

#define CHECK_EQ(a, b) ::obsunix::testing::check_eq(__FILE__, __LINE__, #a, #b, (a), (b))

#define REQUIRE(expr)                                                              \
  do {                                                                             \
    if (!(expr)) {                                                                 \
      ::obsunix::testing::report(__FILE__, __LINE__, "REQUIRE " #expr);            \
      throw ::obsunix::testing::RequireFailed(#expr);                              \
    }                                                                              \
  } while (0)

#define REQUIRE_EQ(a, b)                                                           \
  do {                                                                             \
    if (!::obsunix::testing::check_eq(__FILE__, __LINE__, #a, #b, (a), (b)))       \
      throw ::obsunix::testing::RequireFailed(#a " == " #b);                       \
  } while (0)
