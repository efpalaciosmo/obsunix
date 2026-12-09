#pragma once

// RTMP(S) streaming output (packet P5): publishes the media engine's encoded
// H.264/AAC packets to one endpoint. Application values only; GStreamer stays
// inside the implementation.
//
// The stream key is a secret. It is held only by the session that uses it, it
// reaches the network backend as the RTMP stream name, and it never appears in
// a Reason, in diagnostics, or in a log line written by this module.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "obsunix/adapters.hpp"

namespace obsunix::streaming {

// A validated rtmp:// or rtmps:// endpoint. `application` is everything after
// the host, without the leading or trailing slash ("live" in
// rtmp://host/live). The key is not part of it.
struct Destination {
  bool secure = false;
  std::string host;  // without brackets for IPv6
  std::uint16_t port = 0;
  std::string application;
  bool operator==(const Destination&) const = default;
};

// On failure the message is safe to show: it never repeats the input.
std::expected<Destination, std::string> parse_endpoint(std::string_view endpoint);

// Returns the problem with the key, or nothing when it is usable. The message
// never repeats the key.
std::optional<std::string> check_key(std::string_view key);

// Replaces every occurrence of `secret` in `text` (and its URL-encoded form).
// An empty secret changes nothing.
std::string redact(std::string text, std::string_view secret);

struct RtmpOptions {
  // Bound on encoded media waiting for the network (bytes of packets queued
  // between the engine and the socket). Exceeding it fails the stream.
  std::size_t max_queued_bytes = 4u * 1024 * 1024;
  // Bound on the same queue, as media time.
  std::chrono::milliseconds max_queued_duration{6000};
  // From start() to the first media accepted by the destination.
  std::chrono::milliseconds connect_timeout{15000};
  // Queued media that the socket has not taken for this long is a stall.
  std::chrono::milliseconds stall_timeout{8000};
  // How long stop() waits for the orderly close (deleteStream) before
  // abandoning the connection.
  std::chrono::milliseconds stop_timeout{2000};
  // rtmps:// verifies the server certificate against the system trust store.
  // Tests and private servers with self-signed certificates can relax that.
  bool accept_untrusted_certificates = false;
};

// Reports whether the GStreamer elements the output needs are installed
// (flvmux, rtmp2sink, and TLS support for rtmps://). When false, the adapter
// from make_rtmp_streaming fails every start with Unavailable and this reason.
std::optional<std::string> rtmp_backend_problem();

// `distributor` must outlive the adapter. The adapter attaches itself to
// OutputKind::Streaming when a start begins and detaches before it reports
// stopped or failed. One stream at a time; a start after a failure is the
// manual retry.
std::unique_ptr<StreamingAdapter> make_rtmp_streaming(PacketDistributor& distributor,
                                                      RtmpOptions options = {});

}  // namespace obsunix::streaming
