#pragma once

#include <gio/gio.h>

#include "theme.hpp"

namespace obsunix::ui {

// The Wayland shell dispatches settings changes on its own thread.
class AppearancePortal {
 public:
  AppearancePortal();
  ~AppearancePortal();
  AppearancePortal(const AppearancePortal&) = delete;
  AppearancePortal& operator=(const AppearancePortal&) = delete;

  theme::Palette poll();

 private:
  void apply(const char* key, GVariant* value);

  GMainContext* context_ = g_main_context_new();
  GDBusConnection* bus_ = nullptr;
  guint subscription_ = 0;
  bool light_ = false;
  Color accent_ = theme::kDefaultAccent;
};

}  // namespace obsunix::ui
