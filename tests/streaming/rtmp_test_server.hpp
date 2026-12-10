#pragma once

// A controlled RTMP endpoint on loopback for the streaming tests. It speaks
// just enough of RTMP (simple handshake, chunk streams, AMF0 commands) to be a
// publish target, records every audio and video message it receives, and can
// misbehave on purpose: refuse the application, refuse the publish, never
// answer, stop reading, or drop the connection. A test can also cut the open
// connections and change how the next ones are treated.
//
// Nothing here is a general RTMP server and nothing leaves the loopback
// interface. The key it is given by tests is synthetic.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace obsunix::streaming::testing {

enum class ServerMode {
  Accept,           // accept the connection and the publish
  RejectConnect,    // answer connect with _error
  RejectPublish,    // answer publish with an error status (bad name)
  SilentHandshake,  // accept TCP and say nothing: a connect that never completes
  SilentPublish,    // complete connect and createStream, never answer publish
  StopReading,      // accept the publish, then stop reading the socket
  DropAfterMedia,   // accept the publish, close the socket after N media messages
};

struct MediaMessage {
  bool video = false;
  std::uint32_t timestamp = 0;  // milliseconds, absolute
  std::vector<std::uint8_t> payload;
  int connection = 0;  // which accepted connection sent it, from 1
  std::chrono::steady_clock::time_point arrived;
};

struct ServerSnapshot {
  int connections = 0;
  bool connect_seen = false;
  bool publish_seen = false;
  std::string app;          // from the connect command
  std::string publish_name; // the stream name (the key) as received
  std::vector<std::string> commands;  // command names in order
  std::size_t media_messages = 0;
  bool delete_stream_seen = false;
  bool peer_closed = false;  // the client closed the socket
};

class RtmpTestServer {
 public:
  explicit RtmpTestServer(ServerMode mode = ServerMode::Accept, std::size_t drop_after_media = 0);
  ~RtmpTestServer();
  RtmpTestServer(const RtmpTestServer&) = delete;
  RtmpTestServer& operator=(const RtmpTestServer&) = delete;

  std::uint16_t port() const { return port_; }
  bool ok() const { return listen_fd_ >= 0; }

  ServerSnapshot snapshot() const;
  std::vector<MediaMessage> media() const;
  // The received messages as an FLV file, ready for a demuxer. A connection
  // number selects what that connection sent; 0 takes everything.
  std::vector<std::uint8_t> flv(int connection = 0) const;
  // When each connection was accepted.
  std::vector<std::chrono::steady_clock::time_point> connection_times() const;
  // How connections accepted from now on are treated.
  void set_mode(ServerMode mode) { mode_ = mode; }
  // Closes every open connection, as a network cut would. Still listening.
  void drop_connections();
  // Wait helper for tests.
  bool wait_for(bool (*pred)(const ServerSnapshot&), int timeout_ms) const;

 private:
  struct Connection;
  void accept_loop();
  void serve(int fd, int connection);

  std::atomic<ServerMode> mode_;
  std::size_t drop_after_;
  int listen_fd_ = -1;
  std::uint16_t port_ = 0;
  std::atomic<bool> stopping_{false};
  std::thread acceptor_;
  mutable std::mutex mu_;
  ServerSnapshot snap_;
  std::vector<MediaMessage> media_;
  std::vector<std::thread> handlers_;
  std::vector<int> open_fds_;
  std::vector<std::chrono::steady_clock::time_point> accepted_;
};

}  // namespace obsunix::streaming::testing
