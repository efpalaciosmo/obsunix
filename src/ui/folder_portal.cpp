#include "folder_portal.hpp"

#include <gio/gio.h>

#include <algorithm>
#include <memory>
#include <utility>

namespace obsunix::ui {
namespace {

constexpr char kDesktop[] = "org.freedesktop.portal.Desktop";
constexpr char kDesktopPath[] = "/org/freedesktop/portal/desktop";
constexpr char kRequest[] = "org.freedesktop.portal.Request";
const char* failure(PortalPick pick) {
  if (pick == PortalPick::Recording) return "Could not choose a recording through the desktop portal.";
  return pick == PortalPick::Image ? "Could not choose an image through the desktop portal."
                                   : "Could not choose a recording folder through the desktop portal.";
}

FolderChoice decode_response(GVariant* reply, PortalPick pick) {
  const char* const kFailure = failure(pick);
  guint32 code = 0;
  GVariant* results = nullptr;
  g_variant_get(reply, "(u@a{sv})", &code, &results);
  const auto values = std::unique_ptr<GVariant, decltype(&g_variant_unref)>(results, g_variant_unref);
  if (code == 1) return {};  // user canceled
  if (code != 0) return {{}, kFailure};

  GVariant* uris = g_variant_lookup_value(values.get(), "uris", G_VARIANT_TYPE_STRING_ARRAY);
  if (!uris) return {{}, kFailure};
  const auto choices = std::unique_ptr<GVariant, decltype(&g_variant_unref)>(uris, g_variant_unref);
  if (g_variant_n_children(choices.get()) != 1) return {{}, kFailure};
  const char* uri = nullptr;
  g_variant_get_child(choices.get(), 0, "&s", &uri);
  char* hostname = nullptr;
  const auto path = std::unique_ptr<char, decltype(&g_free)>(
      g_filename_from_uri(uri, &hostname, nullptr), g_free);
  const auto host = std::unique_ptr<char, decltype(&g_free)>(hostname, g_free);
  if (!path || (host && g_ascii_strcasecmp(host.get(), "localhost") != 0)) return {{}, kFailure};
  std::filesystem::path chosen(path.get());
  std::error_code ec;
  const bool usable = pick == PortalPick::RecordingFolder ? std::filesystem::is_directory(chosen, ec)
                                                          : std::filesystem::is_regular_file(chosen, ec);
  if (!chosen.is_absolute() || !usable) {
    if (pick == PortalPick::Recording) return {{}, "The desktop portal did not grant access to that recording."};
    return {{}, pick == PortalPick::Image
                    ? "The desktop portal did not grant access to that image."
                    : "The desktop portal did not grant access to a recording folder."};
  }
  return {std::move(chosen), {}};
}

FolderChoice choose(std::stop_token stop, const std::string& parent, PortalPick pick) {
  const char* const kFailure = failure(pick);
  const auto context = std::unique_ptr<GMainContext, decltype(&g_main_context_unref)>(
      g_main_context_new(), g_main_context_unref);
  const auto cancel = std::unique_ptr<GCancellable, decltype(&g_object_unref)>(
      g_cancellable_new(), g_object_unref);
  std::stop_callback stop_worker(stop, [&] {
    g_cancellable_cancel(cancel.get());
    g_main_context_wakeup(context.get());
  });
  const auto bus = std::unique_ptr<GDBusConnection, decltype(&g_object_unref)>(
      g_bus_get_sync(G_BUS_TYPE_SESSION, cancel.get(), nullptr), g_object_unref);
  if (!bus) return {{}, kFailure};

  const auto uuid = std::unique_ptr<char, decltype(&g_free)>(g_uuid_string_random(), g_free);
  std::string token = "obsunix_" + std::string(uuid.get());
  std::replace(token.begin(), token.end(), '-', '_');
  // The request path is predictable, so subscribe before OpenFile can complete.
  std::string sender = g_dbus_connection_get_unique_name(bus.get()) + 1;
  std::replace(sender.begin(), sender.end(), '.', '_');
  const auto request_path = std::string(kDesktopPath) + "/request/" + sender + "/" + token;

  struct Answer {
    PortalPick pick;
    std::optional<FolderChoice> choice;
  } answer{pick, std::nullopt};
  std::optional<FolderChoice>& choice = answer.choice;
  g_main_context_push_thread_default(context.get());
  const guint watch = g_dbus_connection_signal_subscribe(
      bus.get(), kDesktop, kRequest, "Response", request_path.c_str(), nullptr,
      G_DBUS_SIGNAL_FLAGS_NONE,
      [](GDBusConnection*, const char*, const char*, const char*, const char*,
         GVariant* parameters, gpointer user_data) {
        auto& out = *static_cast<Answer*>(user_data);
        out.choice = decode_response(parameters, out.pick);
      }, &answer, nullptr);

  GVariantBuilder options;
  g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add(&options, "{sv}", "handle_token", g_variant_new_string(token.c_str()));
  if (pick != PortalPick::RecordingFolder) {
    GVariantBuilder kinds;
    g_variant_builder_init(&kinds, G_VARIANT_TYPE("a(us)"));
    if (pick == PortalPick::Image) {
      g_variant_builder_add(&kinds, "(us)", 1u, "image/png");
      g_variant_builder_add(&kinds, "(us)", 1u, "image/jpeg");
    } else {
      g_variant_builder_add(&kinds, "(us)", 0u, "*.mkv");
    }
    GVariantBuilder filters;
    g_variant_builder_init(&filters, G_VARIANT_TYPE("a(sa(us))"));
    g_variant_builder_add(&filters, "(sa(us))",
                          pick == PortalPick::Image ? "PNG or JPEG pictures" : "Matroska recordings", &kinds);
    g_variant_builder_add(&options, "{sv}", "filters", g_variant_builder_end(&filters));
  } else {
    g_variant_builder_add(&options, "{sv}", "directory", g_variant_new_boolean(TRUE));
  }
  const char* title = pick == PortalPick::Image ? "Choose an image" :
                      pick == PortalPick::Recording ? "Recover interrupted recording" : "Choose recording folder";
  const auto reply = std::unique_ptr<GVariant, decltype(&g_variant_unref)>(
      g_dbus_connection_call_sync(
          bus.get(), kDesktop, kDesktopPath, "org.freedesktop.portal.FileChooser", "OpenFile",
          g_variant_new("(ssa{sv})", parent.c_str(), title, &options),
          G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 5000, cancel.get(), nullptr),
      g_variant_unref);
  const char* actual_path = nullptr;
  if (reply) g_variant_get(reply.get(), "(&o)", &actual_path);
  if (actual_path && request_path == actual_path) {
    while (!choice && !stop.stop_requested() && !g_dbus_connection_is_closed(bus.get())) {
      g_main_context_iteration(context.get(), TRUE);
    }
  }
  g_dbus_connection_signal_unsubscribe(bus.get(), watch);
  g_main_context_pop_thread_default(context.get());
  if (!choice) {
    g_dbus_connection_call(bus.get(), kDesktop, actual_path ? actual_path : request_path.c_str(),
                           kRequest, "Close", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 1000,
                           nullptr, nullptr, nullptr);
  }
  return choice.value_or(FolderChoice{{}, kFailure});
}

}  // namespace

void FolderPortal::start(std::function<void()> wake, std::string parent_window, PortalPick pick,
                         std::function<FolderChoice(const std::filesystem::path&, std::stop_token)> process) {
  worker_ = std::jthread([this, wake = std::move(wake), parent = std::move(parent_window),
                          pick, process = std::move(process)](std::stop_token stop) {
    auto choice = choose(stop, parent, pick);
    if (process && !choice.path.empty() && !stop.stop_requested()) choice = process(choice.path, stop);
    if (stop.stop_requested()) return;
    {
      std::lock_guard lock(mutex_);
      result_ = std::move(choice);
    }
    wake();
  });
}

std::optional<FolderChoice> FolderPortal::take() {
  std::lock_guard lock(mutex_);
  return std::exchange(result_, std::nullopt);
}

}  // namespace obsunix::ui
