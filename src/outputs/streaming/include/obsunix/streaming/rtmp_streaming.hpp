#pragma once

// RTMP(S) streaming output (packet P5): publishes the media engine's encoded
// H.264/AAC packets to any number of endpoints at once. Application values only;
// GStreamer stays inside the implementation.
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

// Every bound and timeout applies to each session on its own.
struct RtmpOptions {
  // Bound on encoded media waiting for the network (bytes of packets queued
  // between the engine and the socket). Exceeding it ends the connection.
  std::size_t max_queued_bytes = 4u * 1024 * 1024;
  // Bound on the same queue, as media time.
  std::chrono::milliseconds max_queued_duration{6000};
  // From the start of a connection attempt to the first media accepted by the
  // destination.
  std::chrono::milliseconds connect_timeout{15000};
  // Queued media that the socket has not taken for this long is a stall.
  std::chrono::milliseconds stall_timeout{8000};
  // How long stop() waits for the orderly close (deleteStream) before
  // abandoning the connection.
  std::chrono::milliseconds stop_timeout{2000};
  // A session that was live and lost its connection retries until it is
  // stopped. The first retry waits `reconnect_initial_delay` (at least 10 ms)
  // and each further one twice as long, up to `reconnect_max_delay`. A
  // connection that stayed live for `reconnect_reset_after` starts over from
  // the initial delay, so a destination that drops right away is not hammered.
  std::chrono::milliseconds reconnect_initial_delay{1000};
  std::chrono::milliseconds reconnect_max_delay{30000};
  std::chrono::milliseconds reconnect_reset_after{10000};
  // rtmps:// verifies the server certificate against the system trust store.
  // Tests and private servers with self-signed certificates can relax that.
  bool accept_untrusted_certificates = false;
};

// Returns a reason if the required GStreamer elements are missing. The adapter
// reports Unavailable with that reason; secure destinations also require a GLib
// TLS backend.
std::optional<std::string> rtmp_backend_problem();

// `distributor` must outlive the adapter, and so must the events of any session
// that has not reported stopped or failed. Each start() adds an independent
// session: its own pipeline, bounded queue and subscription to the video of
// `request.canvas`, taken anew for every connection and released before stopped
// or failed is reported.
//
// A session that fails before it was ever live reports failed; a start with a
// new session id is the manual retry. A live session that loses its connection
// reports reconnecting and then live again, until stop(). Destroying the
// adapter stops every session.
std::unique_ptr<StreamingAdapter> make_rtmp_streaming(PacketDistributor& distributor,
                                                      RtmpOptions options = {});

}  // namespace obsunix::streaming
