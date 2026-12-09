#include "obsunix/devices/camera_portal.hpp"

#include <gio/gio.h>
#include <gio/gunixfdlist.h>

#include <mutex>
#include <string>

namespace obsunix::devices {
namespace {

constexpr const char* kService = "org.freedesktop.portal.Desktop";
constexpr const char* kPath = "/org/freedesktop/portal/desktop";
constexpr const char* kCamera = "org.freedesktop.portal.Camera";

struct Answer {
  bool done = false;
  std::uint32_t code = 2;
};

struct GErrorGuard {
  GError* e = nullptr;
  ~GErrorGuard() { g_clear_error(&e); }
  std::string message() const { return e && e->message ? e->message : "unknown error"; }
};

class Portal final : public CameraPortal {
 public:
  bool camera_present() override {
    std::lock_guard lock(mu_);
    if (checked_) return present_;
    checked_ = true;
    GErrorGuard err;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err.e);
    if (!bus) return present_ = false;
    GVariant* reply = g_dbus_connection_call_sync(
        bus, kService, kPath, "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", kCamera, "IsCameraPresent"), G_VARIANT_TYPE("(v)"),
        G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, &err.e);
    if (reply) {
      GVariant* value = nullptr;
      g_variant_get(reply, "(v)", &value);
      present_ = value && g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN) &&
                 g_variant_get_boolean(value);
      if (value) g_variant_unref(value);
      g_variant_unref(reply);
    }
    g_object_unref(bus);
    return present_;
  }

  std::expected<int, Reason> open_remote(const std::atomic<bool>& cancel) override {
    // The Response signal is delivered to the thread-default context at the
    // time of subscribing, so this call owns a private one and iterates it.
    GMainContext* ctx = g_main_context_new();
    g_main_context_push_thread_default(ctx);
    auto result = run(ctx, cancel);
    g_main_context_pop_thread_default(ctx);
    g_main_context_unref(ctx);
    return result;
  }

 private:
  static void on_response(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                          const gchar*, GVariant* params, gpointer user) {
    auto* answer = static_cast<Answer*>(user);
    guint32 code = 2;
    g_variant_get(params, "(ua{sv})", &code, nullptr);
    answer->code = code;
    answer->done = true;
  }

  std::expected<int, Reason> run(GMainContext* ctx, const std::atomic<bool>& cancel) {
    GErrorGuard err;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err.e);
    if (!bus) {
      return std::unexpected(Reason{ErrorKind::Unavailable,
                                    "The desktop session bus is not reachable: " + err.message()});
    }

    // Request path: /…/request/<sender, ':' dropped, '.' as '_'>/<token>.
    std::string sender = g_dbus_connection_get_unique_name(bus);
    if (!sender.empty() && sender[0] == ':') sender.erase(0, 1);
    for (auto& c : sender) {
      if (c == '.') c = '_';
    }
    static std::atomic<unsigned> counter{0};
    const std::string token = "obsunix_cam_" + std::to_string(counter.fetch_add(1));
    const std::string request = std::string(kPath) + "/request/" + sender + "/" + token;

    Answer answer;
    const guint sub = g_dbus_connection_signal_subscribe(
        bus, kService, "org.freedesktop.portal.Request", "Response", request.c_str(), nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE, &Portal::on_response, &answer, nullptr);

    auto finish = [&](std::expected<int, Reason> r) {
      g_dbus_connection_signal_unsubscribe(bus, sub);
      g_object_unref(bus);
      return r;
    };

    GVariantBuilder options;
    g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&options, "{sv}", "handle_token", g_variant_new_string(token.c_str()));
    GVariant* started = g_dbus_connection_call_sync(
        bus, kService, kPath, kCamera, "AccessCamera", g_variant_new("(a{sv})", &options),
        G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &err.e);
    if (!started) {
      return finish(std::unexpected(Reason{
          ErrorKind::Unavailable, "The desktop has no camera portal: " + err.message()}));
    }
    g_variant_unref(started);

    // Wake up regularly so a cancel is noticed while the prompt is open.
    GSource* tick = g_timeout_source_new(100);
    g_source_set_callback(tick, [](gpointer) -> gboolean { return G_SOURCE_CONTINUE; }, nullptr,
                          nullptr);
    g_source_attach(tick, ctx);
    while (!answer.done && !cancel.load()) g_main_context_iteration(ctx, TRUE);
    g_source_destroy(tick);
    g_source_unref(tick);

    if (!answer.done) {  // cancelled: dismiss the prompt
      g_dbus_connection_call_sync(bus, kService, request.c_str(),
                                  "org.freedesktop.portal.Request", "Close", nullptr, nullptr,
                                  G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
      return finish(std::unexpected(Reason{ErrorKind::Cancelled, "Camera access was cancelled"}));
    }
    if (answer.code == 1) {
      return finish(std::unexpected(
          Reason{ErrorKind::PermissionDenied, "Camera access was denied"}));
    }
    if (answer.code != 0) {
      return finish(std::unexpected(
          Reason{ErrorKind::Unavailable, "The camera request ended without access"}));
    }

    GVariantBuilder none;
    g_variant_builder_init(&none, G_VARIANT_TYPE_VARDICT);
    GUnixFDList* fds = nullptr;
    GVariant* reply = g_dbus_connection_call_with_unix_fd_list_sync(
        bus, kService, kPath, kCamera, "OpenPipeWireRemote", g_variant_new("(a{sv})", &none),
        G_VARIANT_TYPE("(h)"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &fds, nullptr, &err.e);
    if (!reply) {
      return finish(std::unexpected(Reason{
          ErrorKind::Unavailable, "The camera portal gave no PipeWire remote: " + err.message()}));
    }
    gint index = -1;
    g_variant_get(reply, "(h)", &index);
    g_variant_unref(reply);
    const int fd = fds ? g_unix_fd_list_get(fds, index, &err.e) : -1;
    if (fds) g_object_unref(fds);
    if (fd < 0) {
      return finish(std::unexpected(
          Reason{ErrorKind::Unavailable, "The camera portal descriptor was unusable"}));
    }
    return finish(fd);
  }

  std::mutex mu_;
  bool checked_ = false;
  bool present_ = false;
};

}  // namespace

std::unique_ptr<CameraPortal> make_gdbus_camera_portal() { return std::make_unique<Portal>(); }

}  // namespace obsunix::devices
