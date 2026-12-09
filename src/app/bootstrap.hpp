#pragma once

#include <iosfwd>

namespace obsunix::app {

// Process entry point, separated from main() so it can be tested.
//   (no args)      run the studio window on the real desktop backends
//   --backends     print what is wired in and what is not, then exit
//   --self-check   exercise the core against stand-ins; exit 0 on success
//   --version      print version and contract revision
// The composition itself is in composition.hpp.
int run(int argc, const char* const* argv, std::ostream& out, std::ostream& err);

}  // namespace obsunix::app
