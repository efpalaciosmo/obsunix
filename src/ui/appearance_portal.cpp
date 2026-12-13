#include "appearance_portal.hpp"

#include <string_view>

namespace obsunix::ui {
namespace {

constexpr char kDesktop[] = "org.freedesktop.portal.Desktop";
constexpr char kPath[] = "/org/freedesktop/portal/desktop";
constexpr char kSettings[] = "org.freedesktop.portal.Settings";
constexpr char kAppearance[] = "org.freedesktop.appearance";

}  // namespace

AppearancePortal::AppearancePortal() {
  bus_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
  if (!bus_) return;

  // Subscribe before reading so a change during startup cannot be lost.
  g_main_context_push_thread_default(context_);
  subscription_ = g_dbus_connection_signal_subscribe(
      bus_, kDesktop, kSettings, "SettingChanged", kPath, kAppearance, G_DBUS_SIGNAL_FLAGS_NONE,
      [](GDBusConnection*, const char*, const char*, const char*, const char*, GVariant* params, void* data) {
        if (!g_variant_is_of_type(params, G_VARIANT_TYPE("(ssv)"))) return;
        const char *ns, *key;
        g_autoptr(GVariant) value = nullptr;
        g_variant_get(params, "(&s&sv)", &ns, &key, &value);
        static_cast<AppearancePortal*>(data)->apply(key, value);
      },
      this, nullptr);
  g_main_context_pop_thread_default(context_);

  const char* namespaces[] = {kAppearance, nullptr};
  g_autoptr(GVariant) reply = g_dbus_connection_call_sync(
      bus_, kDesktop, kPath, kSettings, "ReadAll", g_variant_new("(^as)", namespaces),
      G_VARIANT_TYPE("(a{sa{sv}})"), G_DBUS_CALL_FLAGS_NONE, 500, nullptr, nullptr);
  if (!reply) return;
  g_autoptr(GVariant) all = g_variant_get_child_value(reply, 0);
  g_autoptr(GVariant) settings = g_variant_lookup_value(all, kAppearance, G_VARIANT_TYPE_VARDICT);
  if (!settings) return;
  for (const char* key : {"color-scheme", "accent-color"}) {
    g_autoptr(GVariant) value = g_variant_lookup_value(settings, key, nullptr);
    if (value) apply(key, value);
  }
}

AppearancePortal::~AppearancePortal() {
  if (subscription_) g_dbus_connection_signal_unsubscribe(bus_, subscription_);
  g_clear_object(&bus_);
  while (g_main_context_iteration(context_, false)) {}
  g_main_context_unref(context_);
}

void AppearancePortal::apply(const char* key, GVariant* value) {
  const std::string_view name(key);
  if (name == "color-scheme" && g_variant_is_of_type(value, G_VARIANT_TYPE_UINT32)) {
    light_ = g_variant_get_uint32(value) == 2;
  } else if (name == "accent-color" && g_variant_is_of_type(value, G_VARIANT_TYPE("(ddd)"))) {
    double r, g, b;
    g_variant_get(value, "(ddd)", &r, &g, &b);
    accent_ = theme::desktop_accent(r, g, b);
  }
}

theme::Palette AppearancePortal::poll() {
  while (g_main_context_iteration(context_, false)) {}
  return theme::palette(light_, accent_);
}

}  // namespace obsunix::ui
