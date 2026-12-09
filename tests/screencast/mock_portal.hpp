#pragma once

// A scriptable stand-in for xdg-desktop-portal's ScreenCast service, served on
// a private peer-to-peer D-Bus connection (no bus daemon needed). It speaks the
// real wire protocol: method calls, Request.Response signals, Session.Closed,
// and a file descriptor returned from OpenPipeWireRemote.

#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <unistd.h>

#include <condition_variable>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace obsunix::screencast::testing {

class MockPortal {
 public:
  enum class StartMode { Success, UserCancel, Deny, Hang };

  struct Config {
    StartMode start = StartMode::Success;
    unsigned source_types = 3;     // monitor | window
    unsigned cursor_modes = 3;     // hidden | embedded
    bool export_screencast = true; // false: the service does not exist
    unsigned stream_source_type = 2;  // what Start reports for the stream
  };

  explicit MockPortal(Config config) : config_(config) {
    dir_ = std::filesystem::temp_directory_path() / ("obsunix-mock-portal-" + std::to_string(::getpid()) + "-" + std::to_string(counter_++));
    std::filesystem::create_directories(dir_);
    address_ = "unix:path=" + (dir_ / "sock").string();
    thread_ = std::thread([this] { run(); });
    std::unique_lock lock(mu_);
    cv_.wait(lock, [this] { return ready_; });
  }

  ~MockPortal() {
    g_main_loop_quit(loop_);
    thread_.join();
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  // A client connection to the mock, or null.
  GDBusConnection* connect() const {
    GError* error = nullptr;
    GDBusConnection* c = g_dbus_connection_new_for_address_sync(
        address_.c_str(), G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT, nullptr, nullptr, &error);
    if (error) g_error_free(error);
    return c;
  }

  // ---- observations ----
  std::vector<std::string> calls() const { std::lock_guard l(mu_); return calls_; }
  bool called(const std::string& name) const {
    std::lock_guard l(mu_);
    for (auto& c : calls_) if (c == name) return true;
    return false;
  }
  unsigned select_types() const { std::lock_guard l(mu_); return select_types_; }
  bool select_has_cursor_mode() const { std::lock_guard l(mu_); return has_cursor_; }
  unsigned select_cursor_mode() const { std::lock_guard l(mu_); return cursor_mode_; }
  bool select_multiple() const { std::lock_guard l(mu_); return multiple_; }

  bool wait_for_call(const std::string& name, int ms = 2000) {
    std::unique_lock l(mu_);
    return cv_.wait_for(l, std::chrono::milliseconds(ms), [&] {
      for (auto& c : calls_) if (c == name) return true;
      return false;
    });
  }

  // The user pressed "stop sharing": the portal tells the app the session ended.
  void end_share() {
    post([this] {
      std::string path;
      { std::lock_guard l(mu_); path = session_path_; }
      if (path.empty() || !server_conn_) return;
      GError* e = nullptr;
      g_dbus_connection_emit_signal(server_conn_, nullptr, path.c_str(),
                                    "org.freedesktop.portal.Session", "Closed",
                                    g_variant_new("(a{sv})", nullptr), &e);
      if (e) g_error_free(e);
    });
  }

 private:
  static constexpr const char* kXml = R"(
<node>
 <interface name="org.freedesktop.portal.ScreenCast">
  <method name="CreateSession"><arg type="a{sv}" direction="in"/><arg type="o" direction="out"/></method>
  <method name="SelectSources"><arg type="o" direction="in"/><arg type="a{sv}" direction="in"/><arg type="o" direction="out"/></method>
  <method name="Start"><arg type="o" direction="in"/><arg type="s" direction="in"/><arg type="a{sv}" direction="in"/><arg type="o" direction="out"/></method>
  <method name="OpenPipeWireRemote"><arg type="o" direction="in"/><arg type="a{sv}" direction="in"/><arg type="h" direction="out"/></method>
  <property name="AvailableSourceTypes" type="u" access="read"/>
  <property name="AvailableCursorModes" type="u" access="read"/>
  <property name="version" type="u" access="read"/>
 </interface>
 <interface name="org.freedesktop.portal.Request">
  <method name="Close"/>
  <signal name="Response"><arg type="u"/><arg type="a{sv}"/></signal>
 </interface>
 <interface name="org.freedesktop.portal.Session">
  <method name="Close"/>
  <signal name="Closed"><arg type="a{sv}"/></signal>
 </interface>
</node>)";

  void post(std::function<void()> fn) {
    auto* f = new std::function<void()>(std::move(fn));
    g_main_context_invoke_full(context_, G_PRIORITY_DEFAULT,
        [](gpointer d) -> gboolean { (*static_cast<std::function<void()>*>(d))(); return G_SOURCE_REMOVE; },
        f, [](gpointer d) { delete static_cast<std::function<void()>*>(d); });
  }

  void record(const std::string& call) {
    { std::lock_guard l(mu_); calls_.push_back(call); }
    cv_.notify_all();
  }

  void run() {
    context_ = g_main_context_new();
    g_main_context_push_thread_default(context_);
    loop_ = g_main_loop_new(context_, FALSE);
    node_ = g_dbus_node_info_new_for_xml(kXml, nullptr);

    char* guid = g_dbus_generate_guid();
    GError* error = nullptr;
    server_ = g_dbus_server_new_sync(address_.c_str(), G_DBUS_SERVER_FLAGS_AUTHENTICATION_ALLOW_ANONYMOUS,
                                     guid, nullptr, nullptr, &error);
    g_free(guid);
    if (error) g_error_free(error);
    g_signal_connect(server_, "new-connection",
                     G_CALLBACK(+[](GDBusServer*, GDBusConnection* c, gpointer d) -> gboolean {
                       static_cast<MockPortal*>(d)->on_connection(c);
                       return TRUE;
                     }), this);
    g_dbus_server_start(server_);
    { std::lock_guard l(mu_); ready_ = true; }
    cv_.notify_all();
    g_main_loop_run(loop_);
    g_dbus_server_stop(server_);
    g_object_unref(server_);
    if (server_conn_) g_object_unref(server_conn_);
    g_dbus_node_info_unref(node_);
    g_main_loop_unref(loop_);
    g_main_context_pop_thread_default(context_);
    g_main_context_unref(context_);
  }

  void on_connection(GDBusConnection* c) {
    server_conn_ = G_DBUS_CONNECTION(g_object_ref(c));
    if (!config_.export_screencast) return;
    static const GDBusInterfaceVTable vtable = {
        &MockPortal::method_call, &MockPortal::get_property, nullptr, {}};
    g_dbus_connection_register_object(c, "/org/freedesktop/portal/desktop", node_->interfaces[0],
                                      &vtable, this, nullptr, nullptr);
  }

  static GVariant* get_property(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                                const gchar* name, GError**, gpointer data) {
    auto* self = static_cast<MockPortal*>(data);
    if (std::string(name) == "AvailableSourceTypes") return g_variant_new_uint32(self->config_.source_types);
    if (std::string(name) == "AvailableCursorModes") return g_variant_new_uint32(self->config_.cursor_modes);
    return g_variant_new_uint32(4);
  }

  static std::string token_of(GVariant* options) {
    const char* t = nullptr;
    g_variant_lookup(options, "handle_token", "&s", &t);
    return t ? t : "";
  }

  void respond_later(const std::string& request_path, unsigned code, GVariant* results) {
    GVariant* params = g_variant_new("(u@a{sv})", code, results);
    g_variant_ref_sink(params);
    post([this, request_path, params] {
      GError* e = nullptr;
      g_dbus_connection_emit_signal(server_conn_, nullptr, request_path.c_str(),
                                    "org.freedesktop.portal.Request", "Response", params, &e);
      if (e) g_error_free(e);
      g_variant_unref(params);
    });
  }

  void register_request(const std::string& path) {
    static const GDBusInterfaceVTable vtable = {&MockPortal::request_call, nullptr, nullptr, {}};
    g_dbus_connection_register_object(server_conn_, path.c_str(), node_->interfaces[1], &vtable, this,
                                      nullptr, nullptr);
  }

  static void request_call(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                           const gchar* method, GVariant*, GDBusMethodInvocation* inv, gpointer data) {
    auto* self = static_cast<MockPortal*>(data);
    if (std::string(method) == "Close") self->record("Request.Close");
    g_dbus_method_invocation_return_value(inv, nullptr);
  }

  static void session_call(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                          const gchar* method, GVariant*, GDBusMethodInvocation* inv, gpointer data) {
    auto* self = static_cast<MockPortal*>(data);
    if (std::string(method) == "Close") self->record("Session.Close");
    g_dbus_method_invocation_return_value(inv, nullptr);
  }

  static void method_call(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                          const gchar* method_name, GVariant* params, GDBusMethodInvocation* inv,
                          gpointer data) {
    auto* self = static_cast<MockPortal*>(data);
    const std::string method = method_name;
    self->record(method);
    auto request_path = [&](GVariant* options) {
      return "/org/freedesktop/portal/desktop/request/mock/" + token_of(options);
    };

    if (method == "CreateSession") {
      GVariant* options = g_variant_get_child_value(params, 0);
      const std::string req = request_path(options);
      const char* session_token = nullptr;
      g_variant_lookup(options, "session_handle_token", "&s", &session_token);
      const std::string session = "/org/freedesktop/portal/desktop/session/mock/" +
                                  std::string(session_token ? session_token : "s");
      g_variant_unref(options);
      self->register_request(req);
      {
        static const GDBusInterfaceVTable vtable = {&MockPortal::session_call, nullptr, nullptr, {}};
        g_dbus_connection_register_object(self->server_conn_, session.c_str(), self->node_->interfaces[2],
                                          &vtable, self, nullptr, nullptr);
        std::lock_guard l(self->mu_);
        self->session_path_ = session;
      }
      g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", req.c_str()));
      GVariantBuilder b;
      g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
      g_variant_builder_add(&b, "{sv}", "session_handle", g_variant_new_string(session.c_str()));
      self->respond_later(req, 0, g_variant_builder_end(&b));
    } else if (method == "SelectSources") {
      GVariant* options = g_variant_get_child_value(params, 1);
      {
        std::lock_guard l(self->mu_);
        std::uint32_t v = 0;
        self->select_types_ = g_variant_lookup(options, "types", "u", &v) ? v : 0;
        self->has_cursor_ = g_variant_lookup(options, "cursor_mode", "u", &v);
        self->cursor_mode_ = self->has_cursor_ ? v : 0;
        gboolean multiple = TRUE;
        g_variant_lookup(options, "multiple", "b", &multiple);
        self->multiple_ = multiple;
      }
      const std::string req = request_path(options);
      g_variant_unref(options);
      self->register_request(req);
      g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", req.c_str()));
      self->respond_later(req, 0, g_variant_new_array(G_VARIANT_TYPE("{sv}"), nullptr, 0));
    } else if (method == "Start") {
      GVariant* options = g_variant_get_child_value(params, 2);
      const std::string req = request_path(options);
      g_variant_unref(options);
      self->register_request(req);
      g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", req.c_str()));
      switch (self->config_.start) {
        case StartMode::Hang: break;  // the picker stays open
        case StartMode::UserCancel:
          self->respond_later(req, 1, g_variant_new_array(G_VARIANT_TYPE("{sv}"), nullptr, 0));
          break;
        case StartMode::Deny:
          self->respond_later(req, 2, g_variant_new_array(G_VARIANT_TYPE("{sv}"), nullptr, 0));
          break;
        case StartMode::Success: {
          GVariantBuilder props;
          g_variant_builder_init(&props, G_VARIANT_TYPE_VARDICT);
          g_variant_builder_add(&props, "{sv}", "source_type", g_variant_new_uint32(self->config_.stream_source_type));
          g_variant_builder_add(&props, "{sv}", "size", g_variant_new("(ii)", 800, 600));
          g_variant_builder_add(&props, "{sv}", "id", g_variant_new_string("stream-1"));
          GVariantBuilder streams;
          g_variant_builder_init(&streams, G_VARIANT_TYPE("a(ua{sv})"));
          g_variant_builder_add(&streams, "(u@a{sv})", 42u, g_variant_builder_end(&props));
          GVariantBuilder results;
          g_variant_builder_init(&results, G_VARIANT_TYPE_VARDICT);
          g_variant_builder_add(&results, "{sv}", "streams", g_variant_builder_end(&streams));
          self->respond_later(req, 0, g_variant_builder_end(&results));
          break;
        }
      }
    } else if (method == "OpenPipeWireRemote") {
      int fds[2];
      if (::pipe(fds) != 0) {
        g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.Failed", "pipe");
        return;
      }
      GUnixFDList* list = g_unix_fd_list_new();
      GError* e = nullptr;
      const int index = g_unix_fd_list_append(list, fds[0], &e);  // dups
      if (e) g_error_free(e);
      ::close(fds[0]);
      ::close(fds[1]);
      g_dbus_method_invocation_return_value_with_unix_fd_list(inv, g_variant_new("(h)", index), list);
      g_object_unref(list);
    }
  }

  Config config_;
  std::filesystem::path dir_;
  std::string address_;
  std::thread thread_;
  GMainContext* context_ = nullptr;
  GMainLoop* loop_ = nullptr;
  GDBusServer* server_ = nullptr;
  GDBusConnection* server_conn_ = nullptr;
  GDBusNodeInfo* node_ = nullptr;

  mutable std::mutex mu_;
  std::condition_variable cv_;
  bool ready_ = false;
  std::vector<std::string> calls_;
  std::string session_path_;
  unsigned select_types_ = 0;
  bool has_cursor_ = false;
  unsigned cursor_mode_ = 0;
  bool multiple_ = true;
  inline static int counter_ = 0;
};

}  // namespace obsunix::screencast::testing
