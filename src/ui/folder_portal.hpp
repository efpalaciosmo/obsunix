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

class FolderPortal {
 public:
  void start(std::function<void()> wake);
  std::optional<FolderChoice> take();

 private:
  std::mutex mutex_;
  std::optional<FolderChoice> result_;
  std::jthread worker_;
};

}  // namespace obsunix::ui
