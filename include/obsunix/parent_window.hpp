#pragma once

#include <mutex>
#include <string>
#include <utility>

namespace obsunix {

// How desktop portal dialogs name the studio window so they are placed over it:
// "wayland:<exported handle>". The window sets it once the compositor exported
// the surface and clears it when it goes away; portal clients read it when they
// make a request. Empty means "no parent". Thread-safe.
class ParentWindow {
 public:
  void set(std::string identifier) {
    std::lock_guard lock(mutex_);
    identifier_ = std::move(identifier);
  }
  std::string get() const {
    std::lock_guard lock(mutex_);
    return identifier_;
  }

 private:
  mutable std::mutex mutex_;
  std::string identifier_;
};

}  // namespace obsunix
