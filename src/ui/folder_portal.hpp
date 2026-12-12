#pragma once

#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace obsunix::ui {

struct FolderChoice {
  std::filesystem::path path;
  std::string error;
};

// What the desktop's file chooser is asked for.
enum class PortalPick { RecordingFolder, Image, Recording };

class FolderPortal {
 public:
  // `parent_window` places the dialog over the studio; may be empty.
  void start(std::function<void()> wake, std::string parent_window = {},
             PortalPick pick = PortalPick::RecordingFolder,
             std::function<FolderChoice(const std::filesystem::path&, std::stop_token)> process = {});
  std::optional<FolderChoice> take();

 private:
  std::mutex mutex_;
  std::optional<FolderChoice> result_;
  std::jthread worker_;
};

}  // namespace obsunix::ui
