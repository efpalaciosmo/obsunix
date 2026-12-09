#include "obsunix/screencast/gdbus_portal.hpp"

#include <gio/gio.h>
#include <gio/gunixfdlist.h>

#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <string>
#include <thread>
#include <utility>

namespace obsunix::screencast {
namespace {

constexpr const char* kScreenCast = "org.freedesktop.portal.ScreenCast";
constexpr const char* kRequestIface = "org.freedesktop.portal.Request";
constexpr const char* kSessionIface = "org.freedesktop.portal.Session";

// ScreenCast bit masks (portal API).
constexpr std::uint32_t kSourceMonitor = 1, kSourceWindow = 2;
constexpr std::uint32_t kCursorHidden = 1, kCursorEmbedded = 2;

template <typename T>
struct GObjectDeleter {
  void operator()(T* p) const noexcept { if (p) g_object_unref(p); }
};
struct VariantDeleter {
  void operator()(GVariant* v) const noexcept { if (v) g_variant_unref(v); }
};
using VariantPtr = std::unique_ptr<GVariant, VariantDeleter>;

Reason reason_from_error(const GError* error) {
  if (!error) return {ErrorKind::Internal, "Unknown portal error"};
  if (g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED)) {
    return {ErrorKind::PermissionDenied, "The desktop denied access to screen sharing"};
  }
  if (g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN) ||
      g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_NAME_HAS_NO_OWNER) ||
      g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_NO_REPLY) ||
      g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD) ||
      g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CLOSED)) {
    return {ErrorKind::Unavailable, "The screen sharing portal is not available"};
  }
  return {ErrorKind::Unavailable, std::string("Screen sharing portal error: ") + error->message};
}

std::string last_component(const char* path) {
  std::string s = path ? path : "";
  const auto slash = s.rfind('/');
  return slash == std::string::npos ? s : s.substr(slash + 1);
}

class Client final : public PortalClient {
 public:
  explicit Client(GDBusPortalOptions options) : options_(std::move(options)) {
    context_ = g_main_context_new();
    loop_ = g_main_loop_new(context_, FALSE);
    if (options_.connection) {
      connection_.reset(G_DBUS_CONNECTION(g_object_ref(options_.connection)));
    }
    std::promise<void> ready;
    thread_ = std::thread([this, &ready] {
      g_main_context_push_thread_default(context_);
      setup();
      ready.set_value();
      g_main_loop_run(loop_);
      teardown();
      g_main_context_pop_thread_default(context_);
    });
    ready.get_future().wait();
  }

  ~Client() override {
    post_and_wait([this] {
      auto ids = std::vector<std::uint64_t>();
      for (auto& [id, flow] : flows_) ids.push_back(id);
      for (auto id : ids) close_in_loop(id);
      // Let replies to calls still in flight run their handlers (they release
      // descriptors and heap state) before the loop stops.
      const auto deadline = g_get_monotonic_time() + 500 * G_TIME_SPAN_MILLISECOND;
      while (inflight_ > 0 && g_get_monotonic_time() < deadline) {
        if (!g_main_context_iteration(context_, FALSE)) g_usleep(2000);
      }
    });
    g_main_loop_quit(loop_);
    thread_.join();
    g_main_loop_unref(loop_);
    g_main_context_unref(context_);
  }

  PortalHandle begin(const PortalRequest& request,
                     std::shared_ptr<PortalListener> listener) override {
    const PortalHandle handle{next_handle_.fetch_add(1)};
    post([this, handle, request, listener = std::move(listener)]() mutable {
      auto flow = std::make_shared<Flow>();
      flow->id = handle.value;
      flow->request = request;
      flow->listener = std::move(listener);
      flows_[flow->id] = flow;
      if (!connection_) {
        fail(flow, {ErrorKind::Unavailable, "No D-Bus session bus is available"});
        return;
      }
      step_create_session(flow);
    });
    return handle;
  }

  void close(PortalHandle handle) override {
    if (!handle) return;
    post_and_wait([this, handle] { close_in_loop(handle.value); });
  }

 private:
  enum class Step { CreateSession, SelectSources, Start, OpenRemote, Granted, Done };

  struct Flow {
    std::uint64_t id = 0;
    PortalRequest request;
    std::shared_ptr<PortalListener> listener;
    Step step = Step::CreateSession;
    std::string session_handle;
    std::string pending_token;   // token of the Request awaiting a Response
    std::string request_path;    // as returned by the method call, if known
    bool closed = false;         // close() was called; report nothing further
  };
  using FlowPtr = std::shared_ptr<Flow>;

  // ---- loop-thread plumbing ----

  void setup() {
    if (!connection_) {
      GError* error = nullptr;
      connection_.reset(g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error));
      if (error) g_error_free(error);
    }
    if (!connection_) return;
    const char* sender = options_.bus_name.empty() ? nullptr : options_.bus_name.c_str();
    response_sub_ = g_dbus_connection_signal_subscribe(
        connection_.get(), sender, kRequestIface, "Response", nullptr, nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE, &Client::on_response_signal, this, nullptr);
    closed_sub_ = g_dbus_connection_signal_subscribe(
        connection_.get(), sender, kSessionIface, "Closed", nullptr, nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE, &Client::on_closed_signal, this, nullptr);
  }

  void teardown() {
    if (connection_) {
      if (response_sub_) g_dbus_connection_signal_unsubscribe(connection_.get(), response_sub_);
      if (closed_sub_) g_dbus_connection_signal_unsubscribe(connection_.get(), closed_sub_);
    }
    flows_.clear();
    connection_.reset();
  }

  void post(std::function<void()> fn) {
    auto* boxed = new std::function<void()>(std::move(fn));
    g_main_context_invoke_full(
        context_, G_PRIORITY_DEFAULT,
        [](gpointer data) -> gboolean {
          (*static_cast<std::function<void()>*>(data))();
          return G_SOURCE_REMOVE;
        },
        boxed, [](gpointer data) { delete static_cast<std::function<void()>*>(data); });
  }

  // Runs `fn` on the loop thread and waits; runs inline when already there.
  void post_and_wait(std::function<void()> fn) {
    if (g_main_context_is_owner(context_)) {
      fn();
      return;
    }
    std::promise<void> done;
    post([&] {
      fn();
      done.set_value();
    });
    done.get_future().wait();
  }

  // ---- flow bookkeeping (loop thread only) ----

  std::string new_token(const char* what) {
    return "obsunix_" + std::to_string(::getpid()) + "_" + what + "_" +
           std::to_string(token_counter_++);
  }

  const char* destination() const {
    return options_.bus_name.empty() ? nullptr : options_.bus_name.c_str();
  }

  // Each flow ends with exactly one outcome and is dropped. Nothing is
  // reported once the flow was closed by the caller.
  void fail(const FlowPtr& flow, Reason reason) {
    if (flow->closed || flow->step == Step::Done) return;
    flow->step = Step::Done;
    release_remote(flow);
    flows_.erase(flow->id);
    flow->listener->failed(std::move(reason));
  }

  void cancel_flow(const FlowPtr& flow) {
    if (flow->closed || flow->step == Step::Done) return;
    flow->step = Step::Done;
    release_remote(flow);
    flows_.erase(flow->id);
    flow->listener->cancelled();
  }

  // Closes the portal session (also dismisses a picker still on screen).
  void release_remote(const FlowPtr& flow) {
    if (!flow->pending_token.empty()) pending_.erase(flow->pending_token);
    flow->pending_token.clear();
    if (!connection_) return;
    if (!flow->request_path.empty()) {
      g_dbus_connection_call(connection_.get(), destination(), flow->request_path.c_str(),
                             kRequestIface, "Close", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE,
                             -1, nullptr, nullptr, nullptr);
      flow->request_path.clear();
    }
    if (!flow->session_handle.empty()) {
      g_dbus_connection_call(connection_.get(), destination(), flow->session_handle.c_str(),
                             kSessionIface, "Close", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE,
                             -1, nullptr, nullptr, nullptr);
      flow->session_handle.clear();
    }
  }

  void close_in_loop(std::uint64_t id) {
    auto it = flows_.find(id);
    if (it == flows_.end()) return;
    auto flow = it->second;
    flow->closed = true;
    flow->step = Step::Done;
    release_remote(flow);
    flows_.erase(it);
  }

  // ---- portal requests ----

  struct Call {
    Client* client;
    FlowPtr flow;
    Step step;
  };

  GVariantBuilder* options_builder(const std::string& token) {
    auto* b = g_variant_builder_new(G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(b, "{sv}", "handle_token", g_variant_new_string(token.c_str()));
    return b;
  }

  void call_step(const FlowPtr& flow, const char* method, GVariant* params, Step step) {
    auto* call = new Call{this, flow, step};
    ++inflight_;
    g_dbus_connection_call(connection_.get(), destination(), options_.object_path.c_str(),
                           kScreenCast, method, params, G_VARIANT_TYPE("(o)"),
                           G_DBUS_CALL_FLAGS_NONE, -1, nullptr,
                           &Client::on_call_done, call);
  }

  void step_create_session(const FlowPtr& flow) {
    flow->step = Step::CreateSession;
    flow->pending_token = new_token("create");
    pending_[flow->pending_token] = flow->id;
    auto* b = options_builder(flow->pending_token);
    g_variant_builder_add(b, "{sv}", "session_handle_token",
                          g_variant_new_string(new_token("session").c_str()));
    call_step(flow, "CreateSession", g_variant_new("(a{sv})", b), Step::CreateSession);
    g_variant_builder_unref(b);
  }

  std::uint32_t read_mask(const char* property, std::uint32_t fallback) {
    GError* error = nullptr;
    VariantPtr reply(g_dbus_connection_call_sync(
        connection_.get(), destination(), options_.object_path.c_str(),
        "org.freedesktop.DBus.Properties", "Get", g_variant_new("(ss)", kScreenCast, property),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, &error));
    if (error) g_error_free(error);
    if (!reply) return fallback;
    GVariant* inner = nullptr;
    g_variant_get(reply.get(), "(v)", &inner);
    std::uint32_t value = fallback;
    if (inner && g_variant_is_of_type(inner, G_VARIANT_TYPE_UINT32)) value = g_variant_get_uint32(inner);
    if (inner) g_variant_unref(inner);
    return value;
  }

  void step_select_sources(const FlowPtr& flow) {
    flow->step = Step::SelectSources;
    const auto available = read_mask("AvailableSourceTypes", kSourceMonitor | kSourceWindow);
    std::uint32_t types = 0;
    if (flow->request.monitors) types |= kSourceMonitor;
    if (flow->request.windows) types |= kSourceWindow;
    types &= available;
    if (types == 0) {
      fail(flow, {ErrorKind::Unavailable, "The desktop cannot share the requested source types"});
      return;
    }
    flow->pending_token = new_token("select");
    pending_[flow->pending_token] = flow->id;
    auto* b = options_builder(flow->pending_token);
    g_variant_builder_add(b, "{sv}", "types", g_variant_new_uint32(types));
    g_variant_builder_add(b, "{sv}", "multiple", g_variant_new_boolean(FALSE));
    const auto cursors = read_mask("AvailableCursorModes", 0);
    const auto cursor = flow->request.embed_cursor ? kCursorEmbedded : kCursorHidden;
    if (cursors & cursor) {
      g_variant_builder_add(b, "{sv}", "cursor_mode", g_variant_new_uint32(cursor));
    }
    call_step(flow, "SelectSources",
              g_variant_new("(oa{sv})", flow->session_handle.c_str(), b), Step::SelectSources);
    g_variant_builder_unref(b);
  }

  void step_start(const FlowPtr& flow) {
    flow->step = Step::Start;
    flow->pending_token = new_token("start");
    pending_[flow->pending_token] = flow->id;
    auto* b = options_builder(flow->pending_token);
    call_step(flow, "Start",
              g_variant_new("(osa{sv})", flow->session_handle.c_str(),
                            flow->request.parent_window.c_str(), b),
              Step::Start);
    g_variant_builder_unref(b);
  }

  void step_open_remote(const FlowPtr& flow, std::vector<PortalStream> streams) {
    flow->step = Step::OpenRemote;
    auto* b = g_variant_builder_new(G_VARIANT_TYPE_VARDICT);
    auto* ctx = new RemoteCall{this, flow, std::move(streams)};
    ++inflight_;
    g_dbus_connection_call_with_unix_fd_list(
        connection_.get(), destination(), options_.object_path.c_str(), kScreenCast,
        "OpenPipeWireRemote", g_variant_new("(oa{sv})", flow->session_handle.c_str(), b),
        G_VARIANT_TYPE("(h)"), G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr,
        &Client::on_remote_done, ctx);
    g_variant_builder_unref(b);
  }

  struct RemoteCall {
    Client* client;
    FlowPtr flow;
    std::vector<PortalStream> streams;
  };

  // ---- GDBus callbacks (loop thread) ----

  static void on_call_done(GObject* source, GAsyncResult* result, gpointer data) {
    std::unique_ptr<Call> call(static_cast<Call*>(data));
    GError* error = nullptr;
    VariantPtr reply(g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error));
    --call->client->inflight_;
    call->client->on_call_reply(call->flow, call->step, reply.get(), error);
    if (error) g_error_free(error);
  }

  void on_call_reply(const FlowPtr& flow, Step step, GVariant* reply, GError* error) {
    if (flow->closed) {
      // close() ran before this reply told us the Request path. Dismiss that
      // Request now, so a picker that is still open goes away.
      if (!error && reply && connection_) {
        const char* path = nullptr;
        g_variant_get(reply, "(&o)", &path);
        if (path) {
          g_dbus_connection_call(connection_.get(), destination(), path, kRequestIface, "Close",
                                 nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr,
                                 nullptr);
        }
      }
      return;
    }
    if (flow->step == Step::Done) return;
    if (error) {
      fail(flow, reason_from_error(error));
      return;
    }
    // The immediate reply carries the Request object path; the outcome comes
    // later as a Response signal matched by token.
    const char* path = nullptr;
    g_variant_get(reply, "(&o)", &path);
    if (flow->step == step) flow->request_path = path ? path : "";
  }

  static void on_response_signal(GDBusConnection*, const gchar*, const gchar* object_path,
                                 const gchar*, const gchar*, GVariant* parameters,
                                 gpointer data) {
    static_cast<Client*>(data)->on_response(object_path, parameters);
  }

  static void on_closed_signal(GDBusConnection*, const gchar*, const gchar* object_path,
                               const gchar*, const gchar*, GVariant*, gpointer data) {
    static_cast<Client*>(data)->on_session_closed(object_path);
  }

  void on_response(const char* object_path, GVariant* parameters) {
    const auto token = last_component(object_path);
    auto pending = pending_.find(token);
    if (pending == pending_.end()) return;  // not ours, or already cancelled
    auto it = flows_.find(pending->second);
    pending_.erase(pending);
    if (it == flows_.end()) return;
    auto flow = it->second;
    if (flow->closed || flow->step == Step::Done) return;
    flow->pending_token.clear();
    flow->request_path.clear();

    std::uint32_t code = 2;
    GVariant* results = nullptr;
    g_variant_get(parameters, "(u@a{sv})", &code, &results);
    VariantPtr results_owner(results);

    if (code == 1) return cancel_flow(flow);
    if (code != 0) {
      // Response 2: ended in some other way. At the picker step this is the
      // portal refusing the share; elsewhere the request could not run.
      return fail(flow, flow->step == Step::Start
                            ? Reason{ErrorKind::PermissionDenied,
                                     "The desktop refused the screen share"}
                            : Reason{ErrorKind::Unavailable,
                                     "The screen sharing portal could not set up the session"});
    }

    switch (flow->step) {
      case Step::CreateSession: {
        const char* handle = nullptr;
        if (!g_variant_lookup(results, "session_handle", "&s", &handle) || !handle) {
          return fail(flow, {ErrorKind::Unavailable, "The portal returned no session"});
        }
        flow->session_handle = handle;
        return step_select_sources(flow);
      }
      case Step::SelectSources: return step_start(flow);
      case Step::Start: return on_started(flow, results);
      default: return;
    }
  }

  void on_started(const FlowPtr& flow, GVariant* results) {
    std::vector<PortalStream> streams;
    VariantPtr list(g_variant_lookup_value(results, "streams", G_VARIANT_TYPE("a(ua{sv})")));
    if (list) {
      GVariantIter it;
      g_variant_iter_init(&it, list.get());
      std::uint32_t node = 0;
      GVariant* props = nullptr;
      while (g_variant_iter_next(&it, "(u@a{sv})", &node, &props)) {
        VariantPtr props_owner(props);
        PortalStream s;
        s.node_id = node;
        std::uint32_t source_type = 0;
        if (g_variant_lookup(props, "source_type", "u", &source_type)) {
          s.kind = source_type == kSourceWindow ? ShareKind::Window : ShareKind::Display;
        }
        std::int32_t w = 0, h = 0;
        if (g_variant_lookup(props, "size", "(ii)", &w, &h)) s.size = {w, h};
        const char* id = nullptr;
        if (g_variant_lookup(props, "id", "&s", &id) && id) s.id = id;
        streams.push_back(std::move(s));
      }
    }
    if (streams.empty()) {
      return fail(flow, {ErrorKind::Unavailable, "No source was shared"});
    }
    step_open_remote(flow, std::move(streams));
  }

  static void on_remote_done(GObject* source, GAsyncResult* result, gpointer data) {
    std::unique_ptr<RemoteCall> call(static_cast<RemoteCall*>(data));
    GError* error = nullptr;
    GUnixFDList* fds = nullptr;
    VariantPtr reply(g_dbus_connection_call_with_unix_fd_list_finish(
        G_DBUS_CONNECTION(source), &fds, result, &error));
    // Taking ownership immediately means every exit path below closes the fd.
    UniqueFd fd;
    if (reply && fds) {
      gint32 index = -1;
      g_variant_get(reply.get(), "(h)", &index);
      GError* fd_error = nullptr;
      fd.reset(g_unix_fd_list_get(fds, index, &fd_error));
      if (fd_error) g_error_free(fd_error);
    }
    if (fds) g_object_unref(fds);
    --call->client->inflight_;
    call->client->on_remote(call->flow, std::move(call->streams), std::move(fd), error);
    if (error) g_error_free(error);
  }

  void on_remote(const FlowPtr& flow, std::vector<PortalStream> streams, UniqueFd fd,
                 GError* error) {
    if (flow->closed || flow->step == Step::Done) return;  // fd closes here
    if (error) {
      return fail(flow, reason_from_error(error));
    }
    if (!fd) return fail(flow, {ErrorKind::Unavailable, "The portal returned no PipeWire remote"});
    flow->step = Step::Granted;
    PortalGrant grant;
    grant.streams = std::move(streams);
    grant.pipewire_fd = std::move(fd);
    flow->listener->granted(std::move(grant));
  }

  void on_session_closed(const char* object_path) {
    for (const auto& entry : flows_) {
      const FlowPtr keep = entry.second;
      if (keep->closed || keep->step == Step::Done || keep->session_handle != object_path) continue;
      keep->step = Step::Done;
      keep->session_handle.clear();  // already closed on the portal side
      release_remote(keep);
      flows_.erase(keep->id);
      keep->listener->closed({ErrorKind::InputLost, "The screen share ended"});
      return;
    }
  }

  GDBusPortalOptions options_;
  GMainContext* context_ = nullptr;
  GMainLoop* loop_ = nullptr;
  std::thread thread_;
  std::unique_ptr<GDBusConnection, GObjectDeleter<GDBusConnection>> connection_;
  guint response_sub_ = 0;
  guint closed_sub_ = 0;

  std::atomic<std::uint64_t> next_handle_{1};
  std::uint64_t token_counter_ = 1;                 // loop thread
  int inflight_ = 0;                                // loop thread: calls awaiting a reply
  std::map<std::uint64_t, FlowPtr> flows_;          // loop thread
  std::map<std::string, std::uint64_t> pending_;    // request token -> flow id
};

}  // namespace

std::shared_ptr<PortalClient> make_gdbus_portal_client(GDBusPortalOptions options) {
  return std::make_shared<Client>(std::move(options));
}

}  // namespace obsunix::screencast
