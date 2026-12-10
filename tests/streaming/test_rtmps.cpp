// RTMPS on loopback: the plain test endpoint behind a TLS terminator with a
// self-signed certificate made for this run. Shows that media gets through the
// encrypted connection and that, by default, an untrusted certificate is refused
// before anything (the stream key included) is sent.

#include <gio/gio.h>

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "event_log.hpp"
#include "flv_decode.hpp"
#include "obsunix/streaming/rtmp_streaming.hpp"
#include "obsunix/testing/mini_test.hpp"
#include "rtmp_test_server.hpp"
#include "synthetic_distributor.hpp"

using namespace obsunix;
using namespace obsunix::streaming;
using namespace obsunix::streaming::testing;
using namespace std::chrono_literals;

namespace {

constexpr SessionId kSession{1};
constexpr const char* kKey = "synthetic-key-rtmps-7733";

// A certificate for 127.0.0.1 that no system trusts. The files exist only while
// it is being loaded.
GTlsCertificate* self_signed_certificate() {
  auto name = (std::filesystem::temp_directory_path() / "obsunix-rtmps-XXXXXX").string();
  if (!::mkdtemp(name.data())) return nullptr;
  const std::filesystem::path folder = name;
  const auto certificate = (folder / "cert.pem").string();
  const auto key = (folder / "key.pem").string();
  const std::string command =
      "openssl req -x509 -newkey rsa:2048 -nodes -days 1 -subj /CN=localhost "
      "-addext subjectAltName=IP:127.0.0.1,DNS:localhost -keyout '" +
      key + "' -out '" + certificate + "' 2>/dev/null";
  GTlsCertificate* loaded = nullptr;
  if (std::system(command.c_str()) == 0) {
    loaded = g_tls_certificate_new_from_files(certificate.c_str(), key.c_str(), nullptr);
  }
  std::error_code error;
  std::filesystem::remove_all(folder, error);
  return loaded;
}

// Accepts TLS connections and forwards the plain bytes to `target` on loopback.
class TlsTerminator {
 public:
  explicit TlsTerminator(std::uint16_t target) : target_(target) {
    certificate_ = self_signed_certificate();
    listener_ = g_socket_listener_new();
    cancel_ = g_cancellable_new();
    port_ = g_socket_listener_add_any_inet_port(listener_, nullptr, nullptr);
    if (ok()) acceptor_ = std::jthread([this] { accept(); });
  }
  ~TlsTerminator() {
    g_cancellable_cancel(cancel_);
    if (acceptor_.joinable()) acceptor_.join();
    pumps_.clear();  // joins
    g_object_unref(listener_);
    g_object_unref(cancel_);
    if (certificate_) g_object_unref(certificate_);
  }

  bool ok() const { return certificate_ && port_ != 0; }
  std::uint16_t port() const { return port_; }

 private:
  using Stream = std::shared_ptr<GIOStream>;
  static Stream owned(GIOStream* stream) { return {stream, [](GIOStream* s) { g_object_unref(s); }}; }

  void accept() {
    while (GSocketConnection* raw = g_socket_listener_accept(listener_, nullptr, cancel_, nullptr)) {
      const Stream socket = owned(G_IO_STREAM(raw));
      GIOStream* tls_raw = g_tls_server_connection_new(socket.get(), certificate_, nullptr);
      if (!tls_raw) continue;
      const Stream tls = owned(tls_raw);
      if (!g_tls_connection_handshake(G_TLS_CONNECTION(tls.get()), cancel_, nullptr)) continue;
      GSocketClient* client = g_socket_client_new();
      GSocketConnection* upstream_raw =
          g_socket_client_connect_to_host(client, "127.0.0.1", target_, cancel_, nullptr);
      g_object_unref(client);
      if (!upstream_raw) continue;
      const Stream upstream = owned(G_IO_STREAM(upstream_raw));
      pumps_.emplace_back([this, tls, upstream] { pump(tls, upstream); });
      pumps_.emplace_back([this, tls, upstream] { pump(upstream, tls); });
    }
  }

  void pump(const Stream& from, const Stream& to) {
    std::vector<char> buffer(16 * 1024);
    for (;;) {
      const gssize n = g_input_stream_read(g_io_stream_get_input_stream(from.get()), buffer.data(),
                                           buffer.size(), cancel_, nullptr);
      if (n <= 0 || !g_output_stream_write_all(g_io_stream_get_output_stream(to.get()), buffer.data(),
                                               static_cast<gsize>(n), nullptr, cancel_, nullptr)) {
        break;
      }
    }
    // Let the other side see the end too.
    if (G_IS_SOCKET_CONNECTION(to.get())) {
      g_socket_shutdown(g_socket_connection_get_socket(G_SOCKET_CONNECTION(to.get())), FALSE, TRUE,
                        nullptr);
    }
  }

  std::uint16_t target_;
  std::uint16_t port_ = 0;
  GTlsCertificate* certificate_ = nullptr;
  GSocketListener* listener_ = nullptr;
  GCancellable* cancel_ = nullptr;
  std::vector<std::jthread> pumps_;  // touched by the acceptor until it is joined
  std::jthread acceptor_;
};

StreamRequest request(const TlsTerminator& tls) {
  return {kSession, "rtmps://127.0.0.1:" + std::to_string(tls.port()) + "/live", kKey,
          DestinationId{1}, CanvasId::Horizontal};
}

RtmpOptions options(bool accept_untrusted) {
  RtmpOptions o;
  o.connect_timeout = 5s;
  o.stop_timeout = 500ms;
  o.accept_untrusted_certificates = accept_untrusted;
  return o;
}

}  // namespace

OBSUNIX_TEST(rtmps_carries_decodable_media) {
  REQUIRE(!rtmp_backend_problem().has_value());
  RtmpTestServer server;
  TlsTerminator tls(server.port());
  SyntheticDistributor media;
  REQUIRE(server.ok() && tls.ok() && media.ok());
  EventLog log;
  auto adapter = make_rtmp_streaming(media, options(true));
  adapter->start(request(tls), log);
  REQUIRE(log.wait_state(kSession, "live"));
  REQUIRE(server.wait_for([](const ServerSnapshot& s) { return s.media_messages >= 60; }, 5000));
  adapter->stop(kSession);
  REQUIRE(log.wait_state(kSession, "stopped"));
  CHECK(server.snapshot().publish_name == kKey);
  const auto decoded = decode_flv(server.flv());
  REQUIRE(decoded.ok);
  REQUIRE(decoded.pictures.size() >= 8);
  CHECK(decoded.pictures.front().width == 320);
  CHECK(decoded.pictures.front().r > 180);
  CHECK(decoded.audio_rms(0.05, 0.25) > 0.05);
}

OBSUNIX_TEST(rtmps_refuses_an_untrusted_certificate_by_default) {
  RtmpTestServer server;
  TlsTerminator tls(server.port());
  SyntheticDistributor media;
  REQUIRE(server.ok() && tls.ok() && media.ok());
  EventLog log;
  auto adapter = make_rtmp_streaming(media, options(false));
  adapter->start(request(tls), log);
  REQUIRE(log.wait_state(kSession, "failed"));
  const auto event = log.snapshot().back();
  REQUIRE(event.reason.has_value());
  CHECK(event.reason->message.find("certificate") != std::string::npos);
  CHECK(event.reason->message.find(kKey) == std::string::npos);
  CHECK(!server.snapshot().connect_seen);
  CHECK(!server.snapshot().publish_seen);
}
