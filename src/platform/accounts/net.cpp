// HTTPS through libsoup and the chat socket through GIO. Certificates are
// verified by the platform's TLS backend. Nothing here logs: requests carry
// tokens.

#include <gio/gio.h>
#include <libsoup/soup.h>

#include <cstdlib>
#include <utility>

#include "obsunix/accounts/service.hpp"

namespace obsunix::accounts {
namespace {

constexpr std::size_t kLargestResponse = 4u * 1024 * 1024;
constexpr std::size_t kLongestLine = 16u * 1024;

// Cancels a GIO call when a stop is requested.
struct Cancel {
  explicit Cancel(std::stop_token stop) : callback(std::move(stop), Trigger{cancellable}) {}
  ~Cancel() { g_object_unref(cancellable); }
  struct Trigger {
    GCancellable* target;
    void operator()() const { g_cancellable_cancel(target); }
  };
  GCancellable* cancellable = g_cancellable_new();
  std::stop_callback<Trigger> callback;
};

class SoupClient final : public HttpClient {
 public:
  explicit SoupClient(std::string agent) : agent_(std::move(agent)) {}

  HttpResponse send(const HttpRequest& request, std::stop_token stop) override {
    HttpResponse out;
    SoupMessage* message = soup_message_new(request.method.c_str(), request.url.c_str());
    if (!message) return out;
    soup_message_add_flags(message, SOUP_MESSAGE_NO_REDIRECT);
    SoupMessageHeaders* headers = soup_message_get_request_headers(message);
    for (const auto& [name, value] : request.headers) {
      soup_message_headers_append(headers, name.c_str(), value.c_str());
    }
    if (!request.content_type.empty()) {
      GBytes* body = g_bytes_new(request.body.data(), request.body.size());
      soup_message_set_request_body_from_bytes(message, request.content_type.c_str(), body);
      g_bytes_unref(body);
    }
    // A session belongs to one thread and its main context, so each request has
    // its own of both.
    GMainContext* context = g_main_context_new();
    g_main_context_push_thread_default(context);
    SoupSession* session = soup_session_new_with_options("timeout", 20u, "user-agent",
                                                         agent_.c_str(), nullptr);
    const Cancel cancel(std::move(stop));
    GError* error = nullptr;
    GBytes* answer = soup_session_send_and_read(session, message, cancel.cancellable, &error);
    if (answer) {
      gsize size = 0;
      const auto* data = static_cast<const char*>(g_bytes_get_data(answer, &size));
      if (size <= kLargestResponse) {
        out.status = static_cast<int>(soup_message_get_status(message));
        if (data) out.body.assign(data, size);
      }
      g_bytes_unref(answer);
    }
    g_clear_error(&error);
    g_object_unref(message);
    g_object_unref(session);
    while (g_main_context_iteration(context, FALSE)) {}  // what the session left behind
    g_main_context_pop_thread_default(context);
    g_main_context_unref(context);
    return out;
  }

 private:
  const std::string agent_;
};

class SocketStream final : public ChatStream {
 public:
  SocketStream(std::string host, std::uint16_t port, bool tls)
      : host_(std::move(host)), port_(port), tls_(tls) {}
  ~SocketStream() override {
    if (connection_) g_object_unref(connection_);
  }

  bool connect(std::stop_token stop) override {
    GSocketClient* client = g_socket_client_new();
    g_socket_client_set_tls(client, tls_);
    // The server pings about every five minutes: silence beyond that is a
    // dead connection.
    g_socket_client_set_timeout(client, 400);
    const Cancel cancel(std::move(stop));
    GError* error = nullptr;
    connection_ = g_socket_client_connect_to_host(client, host_.c_str(), port_,
                                                  cancel.cancellable, &error);
    g_clear_error(&error);
    g_object_unref(client);
    return connection_ != nullptr;
  }

  std::optional<std::string> read_line(std::stop_token stop) override {
    if (!connection_) return std::nullopt;
    const Cancel cancel(stop);
    GInputStream* in = g_io_stream_get_input_stream(G_IO_STREAM(connection_));
    for (;;) {
      if (const auto end = buffer_.find('\n'); end != std::string::npos) {
        std::string line = buffer_.substr(0, end);
        buffer_.erase(0, end + 1);
        if (line.ends_with('\r')) line.pop_back();
        return line;
      }
      if (stop.stop_requested() || buffer_.size() > kLongestLine) return std::nullopt;
      char chunk[4096];
      GError* error = nullptr;
      const gssize read = g_input_stream_read(in, chunk, sizeof chunk, cancel.cancellable, &error);
      g_clear_error(&error);
      if (read <= 0) return std::nullopt;
      buffer_.append(chunk, static_cast<std::size_t>(read));
    }
  }

  bool write_line(const std::string& line, std::stop_token stop) override {
    if (!connection_ || line.find_first_of("\r\n") != std::string::npos) return false;
    const std::string wire = line + "\r\n";
    const Cancel cancel(std::move(stop));
    GOutputStream* out = g_io_stream_get_output_stream(G_IO_STREAM(connection_));
    GError* error = nullptr;
    const bool ok = g_output_stream_write_all(out, wire.data(), wire.size(), nullptr,
                                              cancel.cancellable, &error);
    g_clear_error(&error);
    return ok;
  }

 private:
  const std::string host_;
  const std::uint16_t port_;
  const bool tls_;
  GSocketConnection* connection_ = nullptr;
  std::string buffer_;
};

}  // namespace

std::shared_ptr<HttpClient> make_http_client(std::string user_agent) {
  return std::make_shared<SoupClient>(std::move(user_agent));
}

std::unique_ptr<ChatStream> make_socket_chat_stream(std::string host, std::uint16_t port, bool tls) {
  return std::make_unique<SocketStream>(std::move(host), port, tls);
}

ChatStreamFactory twitch_chat_factory() {
  return [] { return make_socket_chat_stream("irc.chat.twitch.tv", 6697); };
}

}  // namespace obsunix::accounts
