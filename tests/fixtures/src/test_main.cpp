#include <cstdio>
#include <cstring>
#include <exception>

#include "obsunix/testing/mini_test.hpp"

int main(int argc, char** argv) {
  using namespace obsunix::testing;
  const char* filter = nullptr;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--list")) {
      for (const auto& test : registry()) std::printf("%s\n", test.name);
      return 0;
    }
    filter = argv[i];
  }

  int run = 0;
  int failed_cases = 0;
  for (const auto& test : registry()) {
    if (filter && !std::strstr(test.name, filter)) continue;
    ++run;
    const int before = failure_count();
    std::printf("[ RUN  ] %s\n", test.name);
    try {
      test.fn();
    } catch (const RequireFailed&) {
      // already reported
    } catch (const std::exception& e) {
      report(__FILE__, __LINE__, std::string("unexpected exception: ") + e.what());
    }
    const bool ok = failure_count() == before;
    if (!ok) ++failed_cases;
    std::printf("[ %s ] %s\n", ok ? " OK " : "FAIL", test.name);
  }
  std::printf("%d case(s), %d failed\n", run, failed_cases);
  if (run == 0) {
    std::fprintf(stderr, "no test case matched\n");
    return 1;
  }
  return failed_cases == 0 ? 0 : 1;
}
