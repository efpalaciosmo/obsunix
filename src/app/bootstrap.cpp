#include "bootstrap.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <cstring>
#include <filesystem>
#include <iostream>

#include "composition.hpp"
#include "obsunix/obsunix.hpp"
#include "studio.hpp"

#ifndef OBSUNIX_VERSION
#define OBSUNIX_VERSION "unknown"
#endif

namespace obsunix::app {
namespace {

class TextObserver final : public StateObserver {
 public:
  explicit TextObserver(std::ostream& out) : out_(out) {}
  void on_snapshot(const Snapshot& s) override { out_ << to_text(s); }
  void on_update(const Update& u) override { out_ << to_text(u) << '\n'; }

 private:
  std::ostream& out_;
};

void print_usage(std::ostream& out) {
  out << "usage: obsunix [--backends | --self-check | --version | --help]\n"
         "  (no option)   open the studio window\n"
         "  --backends    show which parts of the application are built and wired\n"
         "  --self-check  run the core against stand-in backends\n";
}

// Opens `folder` with the desktop's default handler without waiting for it and
// without leaving a zombie (double fork). A sandboxed build replaces this with
// the OpenURI portal (packet P8).
void open_folder(const std::filesystem::path& folder) {
  const pid_t child = ::fork();
  if (child < 0) return;
  if (child == 0) {
    if (::fork() == 0) {
      ::execlp("xdg-open", "xdg-open", folder.c_str(), static_cast<char*>(nullptr));
    }
    ::_exit(0);
  }
  ::waitpid(child, nullptr, 0);
}

int run_self_check(std::ostream& out, std::ostream& err) {
  CompositionOptions options;
  options.desktop_backends = false;  // never touch the desktop
  auto app = Composition::create(std::move(options));
  Core& core = app->core();

  TextObserver printer(out);
  const auto subscription = core.subscribe(printer);

  // A request to a stand-in backend must end in a visible, explained failure.
  core.submit(SelectSource{SourceSlot::Screen, std::nullopt});
  core.pump();
  const auto source = core.snapshot().source(SourceSlot::Screen);
  int status = 0;
  if (source.status != SourceStatus::Failed || !source.reason ||
      source.reason->kind != ErrorKind::Unavailable) {
    err << "self-check failed: screen source did not report Unavailable\n";
    status = 1;
  } else {
    out << "self-check ok\n";
  }
  core.unsubscribe(subscription);
  return status;
}

int run_backends(std::ostream& out) {
  auto app = Composition::create({});
  for (const auto& line : app->describe()) out << line << '\n';
  out << "studio window: "
      << (ui::studio_window_available() ? "built"
                                        : "NOT built (Wayland/EGL development files missing)")
      << '\n';
  return 0;
}

int run_studio_window(std::ostream& err) {
  if (!ui::studio_window_available()) {
    err << "obsunix: this build has no studio window (Wayland/EGL development files were "
           "missing). Run `obsunix --backends` to see what is built.\n";
    return 1;
  }
  auto app = Composition::create({});
  app->set_fault_observer([&err](const Reason& reason) {
    err << "obsunix: encoding stopped: " << reason.message << '\n';
  });

  ui::StudioConfig config;
  config.hooks.open_folder = open_folder;
  const auto exit = ui::run_studio(app->core(), app->clock(), app->preview(), config);
  if (!exit.ok) {
    err << "obsunix: " << exit.error << '\n';
    return 1;
  }
  return 0;
}

}  // namespace

int run(int argc, const char* const* argv, std::ostream& out, std::ostream& err) {
  enum class Mode { Studio, Backends, SelfCheck } mode = Mode::Studio;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--version")) {
      out << "obsunix " << OBSUNIX_VERSION << " (" << kContractRevision << ")\n";
      return 0;
    }
    if (!std::strcmp(argv[i], "--help")) {
      print_usage(out);
      return 0;
    }
    if (!std::strcmp(argv[i], "--self-check")) {
      mode = Mode::SelfCheck;
    } else if (!std::strcmp(argv[i], "--backends")) {
      mode = Mode::Backends;
    } else {
      err << "obsunix: unknown option '" << argv[i] << "'\n";
      print_usage(err);
      return 2;
    }
  }
  switch (mode) {
    case Mode::SelfCheck: return run_self_check(out, err);
    case Mode::Backends: return run_backends(out);
    case Mode::Studio: return run_studio_window(err);
  }
  return 2;
}

}  // namespace obsunix::app
