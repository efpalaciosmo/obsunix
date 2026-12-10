#include "rtmp_test_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>

namespace obsunix::streaming::testing {
namespace {

using Bytes = std::vector<std::uint8_t>;

// ---- AMF0 -----------------------------------------------------------------

void put16(Bytes& b, unsigned v) { b.push_back(v >> 8); b.push_back(v & 0xff); }
void put32(Bytes& b, std::uint32_t v) { for (int s = 24; s >= 0; s -= 8) b.push_back((v >> s) & 0xff); }

void amf_string(Bytes& b, const std::string& s) { b.push_back(0x02); put16(b, s.size()); b.insert(b.end(), s.begin(), s.end()); }
void amf_number(Bytes& b, double d) {
  b.push_back(0x00);
  std::uint64_t u;
  std::memcpy(&u, &d, 8);
  for (int s = 56; s >= 0; s -= 8) b.push_back((u >> s) & 0xff);
}
void amf_null(Bytes& b) { b.push_back(0x05); }
void amf_key(Bytes& b, const std::string& k) { put16(b, k.size()); b.insert(b.end(), k.begin(), k.end()); }
void amf_end(Bytes& b) { b.push_back(0); b.push_back(0); b.push_back(0x09); }

struct Amf {
  std::string str;
  double num = 0;
  int type = -1;
  std::map<std::string, std::string> props;  // string properties of an object
};

// Parses a sequence of AMF0 values; enough for command messages.
std::vector<Amf> parse_amf(const Bytes& d) {
  std::vector<Amf> out;
  std::size_t i = 0;
  auto u16 = [&](std::size_t at) { return (d[at] << 8) | d[at + 1]; };
  auto read_value = [&](auto&& self, Amf& v) -> bool {
    if (i >= d.size()) return false;
    v.type = d[i++];
    switch (v.type) {
      case 0x00: {
        if (i + 8 > d.size()) return false;
        std::uint64_t u = 0;
        for (int k = 0; k < 8; ++k) u = (u << 8) | d[i++];
        std::memcpy(&v.num, &u, 8);
        return true;
      }
      case 0x01: ++i; return true;
      case 0x02: {
        if (i + 2 > d.size()) return false;
        const std::size_t n = u16(i);
        i += 2;
        if (i + n > d.size()) return false;
        v.str.assign(reinterpret_cast<const char*>(&d[i]), n);
        i += n;
        return true;
      }
      case 0x05: case 0x06: return true;
      case 0x08: i += 4; [[fallthrough]];
      case 0x03: {
        for (;;) {
          if (i + 2 > d.size()) return false;
          const std::size_t n = u16(i);
          i += 2;
          if (n == 0) { if (i < d.size() && d[i] == 0x09) ++i; return true; }
          if (i + n > d.size()) return false;
          std::string key(reinterpret_cast<const char*>(&d[i]), n);
          i += n;
          Amf inner;
          if (!self(self, inner)) return false;
          if (inner.type == 0x02) v.props[key] = inner.str;
        }
      }
      default: return false;
    }
  };
  while (i < d.size()) {
    Amf v;
    if (!read_value(read_value, v)) break;
    out.push_back(std::move(v));
  }
  return out;
}

// ---- sockets ----------------------------------------------------------------

bool send_all(int fd, const std::uint8_t* p, std::size_t n) {
  while (n) {
    const ssize_t w = ::send(fd, p, n, MSG_NOSIGNAL);
    if (w <= 0) return false;
    p += w;
    n -= static_cast<std::size_t>(w);
  }
  return true;
}

// ---- chunk stream writer ----------------------------------------------------

bool send_message(int fd, unsigned csid, std::uint8_t type, std::uint32_t stream_id, const Bytes& payload) {
  Bytes out;
  constexpr std::size_t kChunk = 128;
  for (std::size_t off = 0; off < payload.size() || off == 0; off += kChunk) {
    if (off == 0) {
      out.push_back(csid & 0x3f);  // fmt 0
      out.push_back(0); out.push_back(0); out.push_back(0);  // timestamp
      out.push_back(payload.size() >> 16); out.push_back(payload.size() >> 8); out.push_back(payload.size());
      out.push_back(type);
      for (int k = 0; k < 4; ++k) out.push_back((stream_id >> (8 * k)) & 0xff);  // little endian
    } else {
      out.push_back(0xc0 | (csid & 0x3f));  // fmt 3
    }
    const std::size_t n = std::min(kChunk, payload.size() - off);
    out.insert(out.end(), payload.begin() + off, payload.begin() + off + n);
    if (payload.empty()) break;
  }
  return send_all(fd, out.data(), out.size());
}

}  // namespace

struct RtmpTestServer::Connection {};

RtmpTestServer::RtmpTestServer(ServerMode mode, std::size_t drop_after_media)
    : mode_(mode), drop_after_(drop_after_media) {
  listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
  if (listen_fd_ < 0) return;
  int one = 1;
  ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  if (mode_ == ServerMode::StopReading) {
    int small = 4096;  // inherited by accepted sockets: a small window fills quickly
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_RCVBUF, &small, sizeof small);
  }
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || ::listen(listen_fd_, 8) != 0) {
    ::close(listen_fd_);
    listen_fd_ = -1;
    return;
  }
  socklen_t len = sizeof addr;
  ::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len);
  port_ = ntohs(addr.sin_port);
  acceptor_ = std::thread([this] { accept_loop(); });
}

RtmpTestServer::~RtmpTestServer() {
  stopping_ = true;
  if (listen_fd_ >= 0) ::shutdown(listen_fd_, SHUT_RDWR);
  if (acceptor_.joinable()) acceptor_.join();
  std::vector<std::thread> handlers;
  {
    std::lock_guard l(mu_);
    handlers.swap(handlers_);
  }
  for (auto& t : handlers) t.join();
  if (listen_fd_ >= 0) ::close(listen_fd_);
}

void RtmpTestServer::accept_loop() {
  while (!stopping_) {
    pollfd p{listen_fd_, POLLIN, 0};
    if (::poll(&p, 1, 50) <= 0) continue;
    const int fd = ::accept(listen_fd_, nullptr, nullptr);
    if (fd < 0) continue;
    std::lock_guard l(mu_);
    const int connection = ++snap_.connections;
    accepted_.push_back(std::chrono::steady_clock::now());
    open_fds_.push_back(fd);
    handlers_.emplace_back([this, fd, connection] { serve(fd, connection); });
  }
}

ServerSnapshot RtmpTestServer::snapshot() const {
  std::lock_guard l(mu_);
  return snap_;
}

std::vector<MediaMessage> RtmpTestServer::media() const {
  std::lock_guard l(mu_);
  return media_;
}

std::vector<std::chrono::steady_clock::time_point> RtmpTestServer::connection_times() const {
  std::lock_guard l(mu_);
  return accepted_;
}

void RtmpTestServer::drop_connections() {
  std::lock_guard l(mu_);
  for (const int fd : open_fds_) ::shutdown(fd, SHUT_RDWR);
}

bool RtmpTestServer::wait_for(bool (*pred)(const ServerSnapshot&), int timeout_ms) const {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < end) {
    if (pred(snapshot())) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return pred(snapshot());
}

std::vector<std::uint8_t> RtmpTestServer::flv(int connection) const {
  Bytes out{'F', 'L', 'V', 1, 0x05, 0, 0, 0, 9, 0, 0, 0, 0};
  for (const auto& m : media()) {
    if (connection != 0 && m.connection != connection) continue;
    const std::size_t n = m.payload.size();
    out.push_back(m.video ? 9 : 8);
    out.push_back(n >> 16); out.push_back(n >> 8); out.push_back(n);
    out.push_back(m.timestamp >> 16); out.push_back(m.timestamp >> 8); out.push_back(m.timestamp);
    out.push_back(m.timestamp >> 24);
    out.push_back(0); out.push_back(0); out.push_back(0);
    out.insert(out.end(), m.payload.begin(), m.payload.end());
    put32(out, static_cast<std::uint32_t>(11 + n));
  }
  return out;
}

void RtmpTestServer::serve(int fd, int connection) {
  const ServerMode mode = mode_;
  auto closed = [&] {
    std::lock_guard l(mu_);
    std::erase(open_fds_, fd);
    ::close(fd);
  };
  auto read_exact = [&](std::uint8_t* p, std::size_t n) {
    while (n) {
      pollfd pf{fd, POLLIN, 0};
      if (stopping_) return false;
      const int r = ::poll(&pf, 1, 50);
      if (r == 0) continue;
      if (r < 0) return false;
      const ssize_t got = ::recv(fd, p, n, 0);
      if (got <= 0) {
        std::lock_guard l(mu_);
        snap_.peer_closed = true;
        return false;
      }
      p += got;
      n -= static_cast<std::size_t>(got);
    }
    return true;
  };

  if (mode == ServerMode::SilentHandshake) {
    while (!stopping_) {
      std::uint8_t b[256];
      pollfd pf{fd, POLLIN, 0};
      if (::poll(&pf, 1, 50) > 0 && ::recv(fd, b, sizeof b, 0) <= 0) {
        std::lock_guard l(mu_);
        snap_.peer_closed = true;
        break;
      }
    }
    return closed();
  }

  // Simple handshake.
  std::uint8_t c0;
  Bytes c1(1536), c2(1536);
  if (!read_exact(&c0, 1) || !read_exact(c1.data(), c1.size())) return closed();
  Bytes s(1 + 1536 + 1536);
  s[0] = 3;
  for (std::size_t i = 8; i < 1536; ++i) s[1 + i] = static_cast<std::uint8_t>(i * 7);
  std::memcpy(&s[1 + 1536], c1.data(), 1536);
  if (!send_all(fd, s.data(), s.size()) || !read_exact(c2.data(), c2.size())) return closed();

  struct ChunkState {
    std::uint32_t ts = 0, delta = 0, len = 0, stream = 0;
    std::uint8_t type = 0;
    Bytes data;
  };
  std::map<unsigned, ChunkState> states;
  std::size_t in_chunk = 128;
  std::size_t media_count = 0;
  bool publishing = false;

  auto reply_command = [&](std::uint32_t stream, const Bytes& body) { return send_message(fd, 3, 20, stream, body); };
  auto status = [&](const char* level, const char* code, const std::string& desc) {
    Bytes b;
    amf_string(b, "onStatus"); amf_number(b, 0); amf_null(b);
    b.push_back(0x03);
    amf_key(b, "level"); amf_string(b, level);
    amf_key(b, "code"); amf_string(b, code);
    amf_key(b, "description"); amf_string(b, desc);
    amf_end(b);
    return reply_command(1, b);
  };

  auto on_message = [&](const ChunkState& st) -> bool {
    if (st.type == 1 && st.data.size() >= 4) {
      in_chunk = (st.data[0] << 24) | (st.data[1] << 16) | (st.data[2] << 8) | st.data[3];
      return true;
    }
    if (st.type == 8 || st.type == 9) {
      std::lock_guard l(mu_);
      media_.push_back({st.type == 9, st.ts, st.data, connection, std::chrono::steady_clock::now()});
      ++snap_.media_messages;
      ++media_count;
      return true;
    }
    if (st.type != 20) return true;
    const auto v = parse_amf(st.data);
    if (v.empty() || v[0].type != 0x02) return true;
    const std::string& name = v[0].str;
    const double txn = v.size() > 1 ? v[1].num : 0;
    {
      std::lock_guard l(mu_);
      snap_.commands.push_back(name);
    }
    if (name == "connect") {
      {
        std::lock_guard l(mu_);
        snap_.connect_seen = true;
        if (v.size() > 2) snap_.app = v[2].props.count("app") ? v[2].props.at("app") : "";
      }
      if (mode == ServerMode::RejectConnect) {
        Bytes b;
        amf_string(b, "_error"); amf_number(b, txn); amf_null(b);
        b.push_back(0x03);
        amf_key(b, "level"); amf_string(b, "error");
        amf_key(b, "code"); amf_string(b, "NetConnection.Connect.Rejected");
        amf_key(b, "description"); amf_string(b, "Connection rejected");
        amf_end(b);
        return reply_command(0, b);
      }
      Bytes win, bw;
      put32(win, 2500000);
      put32(bw, 2500000); bw.push_back(2);
      if (!send_message(fd, 2, 5, 0, win) || !send_message(fd, 2, 6, 0, bw)) return false;
      Bytes b;
      amf_string(b, "_result"); amf_number(b, txn);
      b.push_back(0x03);
      amf_key(b, "fmsVer"); amf_string(b, "FMS/3,0,1,123");
      amf_key(b, "capabilities"); amf_number(b, 31);
      amf_end(b);
      b.push_back(0x03);
      amf_key(b, "level"); amf_string(b, "status");
      amf_key(b, "code"); amf_string(b, "NetConnection.Connect.Success");
      amf_key(b, "description"); amf_string(b, "Connection succeeded.");
      amf_end(b);
      return reply_command(0, b);
    }
    if (name == "createStream") {
      Bytes b;
      amf_string(b, "_result"); amf_number(b, txn); amf_null(b); amf_number(b, 1);
      return reply_command(0, b);
    }
    if (name == "publish") {
      {
        std::lock_guard l(mu_);
        snap_.publish_seen = true;
        if (v.size() > 3) snap_.publish_name = v[3].str;
      }
      if (mode == ServerMode::SilentPublish) return true;
      if (mode == ServerMode::RejectPublish) {
        // Some peers echo the rejected publish name in their response.
        return status("error", "NetStream.Publish.BadName",
                      "Publish name rejected: " + (v.size() > 3 ? v[3].str : std::string{}));
      }
      publishing = true;
      return status("status", "NetStream.Publish.Start", "Publishing");
    }
    if (name == "deleteStream" || name == "closeStream") {
      std::lock_guard l(mu_);
      snap_.delete_stream_seen = true;
    }
    return true;
  };

  while (!stopping_) {
    if (mode == ServerMode::StopReading && publishing) {
      while (!stopping_) std::this_thread::sleep_for(std::chrono::milliseconds(20));
      break;
    }
    if (mode == ServerMode::DropAfterMedia && media_count >= drop_after_ && publishing) {
      ::shutdown(fd, SHUT_RDWR);
      break;
    }
    std::uint8_t b0;
    if (!read_exact(&b0, 1)) break;
    const unsigned fmt = b0 >> 6;
    unsigned csid = b0 & 0x3f;
    std::uint8_t ext[2];
    if (csid == 0) { if (!read_exact(ext, 1)) break; csid = 64 + ext[0]; }
    else if (csid == 1) { if (!read_exact(ext, 2)) break; csid = 64 + ext[0] + ext[1] * 256; }
    auto& st = states[csid];
    std::uint8_t h[11];
    const std::size_t hl = fmt == 0 ? 11 : fmt == 1 ? 7 : fmt == 2 ? 3 : 0;
    if (hl && !read_exact(h, hl)) break;
    if (fmt <= 2) {
      const std::uint32_t t = (h[0] << 16) | (h[1] << 8) | h[2];
      std::uint32_t value = t;
      if (t == 0xffffff) {
        std::uint8_t e[4];
        if (!read_exact(e, 4)) break;
        value = (e[0] << 24) | (e[1] << 16) | (e[2] << 8) | e[3];
      }
      if (fmt == 0) { st.ts = value; st.delta = 0; } else { st.ts += value; st.delta = value; }
      if (fmt <= 1) {
        st.len = (h[3] << 16) | (h[4] << 8) | h[5];
        st.type = h[6];
      }
      if (fmt == 0) st.stream = h[7] | (h[8] << 8) | (h[9] << 16) | (std::uint32_t{h[10]} << 24);
      st.data.clear();
    } else if (st.data.empty()) {
      if (st.len == 0) break;  // continuation without a message in progress
      st.ts += st.delta;       // a new message repeating the previous header
    }
    const std::size_t want = std::min<std::size_t>(in_chunk, st.len - st.data.size());
    const std::size_t at = st.data.size();
    st.data.resize(at + want);
    if (!read_exact(st.data.data() + at, want)) break;
    if (st.data.size() == st.len) {
      if (!on_message(st)) break;
      st.data.clear();
    }
  }
  closed();
}

}  // namespace obsunix::streaming::testing
