#pragma once

// Scriptable portal and PipeWire substitutes for the screencast adapter tests.

#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <utility>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <thread>
#include <vector>

#include "obsunix/screencast/portal.hpp"
#include "obsunix/screencast/stream_receiver.hpp"

namespace obsunix::screencast::testing {

inline bool fd_is_open(int fd) { return ::fcntl(fd, F_GETFD) != -1; }

// A descriptor standing in for the PipeWire remote. `fd` is its number, so a
// test can later check that it was closed.
inline UniqueFd new_remote(int* fd) {
  int fds[2];
  if (::pipe(fds) != 0) return {};
  ::close(fds[1]);
  *fd = fds[0];
  return UniqueFd(fds[0]);
}

inline bool wait_until(const std::function<bool()>& pred, int ms = 2000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return pred();
}

class FakePortal final : public PortalClient {
 public:
  struct Flow {
    std::shared_ptr<PortalListener> listener;
    bool closed = false;
    int close_calls = 0;
  };

  PortalHandle begin(const PortalRequest& request, std::shared_ptr<PortalListener> listener) override {
    std::lock_guard lock(mu_);
    requests.push_back(request);
    const PortalHandle handle{next_++};
    flows_[handle.value] = Flow{std::move(listener), false, 0};
    return handle;
  }

  void close(PortalHandle handle) override {
    std::lock_guard lock(mu_);
    auto& f = flows_[handle.value];
    f.closed = true;
    ++f.close_calls;
  }

  PortalHandle last() const { std::lock_guard lock(mu_); return PortalHandle{next_ - 1}; }
  bool closed(PortalHandle h) const { std::lock_guard lock(mu_); return flows_.at(h.value).closed; }
  int close_calls(PortalHandle h) const { std::lock_guard lock(mu_); return flows_.at(h.value).close_calls; }
  std::shared_ptr<PortalListener> listener(PortalHandle h) const {
    std::lock_guard lock(mu_);
    return flows_.at(h.value).listener;
  }

  // The portal delivers a callback even after close() in a race; the adapter
  // must cope. These do not check `closed`.
  void grant(PortalHandle h, std::vector<PortalStream> streams, UniqueFd fd) {
    listener(h)->granted(PortalGrant{std::move(streams), std::move(fd)});
  }
  void cancel(PortalHandle h) { listener(h)->cancelled(); }
  void fail(PortalHandle h, Reason r) { listener(h)->failed(std::move(r)); }
  void end_share(PortalHandle h) { listener(h)->closed({ErrorKind::InputLost, "share ended"}); }

  std::vector<PortalRequest> requests;

 private:
  mutable std::mutex mu_;
  std::uint64_t next_ = 1;
  std::map<std::uint64_t, Flow> flows_;
};

class FakeReceiver final : public StreamReceiver {
 public:
  struct Call { int fd; std::uint32_t node; };

  explicit FakeReceiver(std::shared_ptr<std::atomic<bool>> alive) : alive_(std::move(alive)) { *alive_ = true; }
  ~FakeReceiver() override { *alive_ = false; }  // the owned fd closes with `remote_`

  void connect(UniqueFd remote, std::uint32_t node, std::weak_ptr<StreamListener> listener) override {
    call = Call{remote.get(), node};
    remote_ = std::move(remote);
    listener_ = std::move(listener);
    if (auto_connect) connected();
  }

  void connected() {
    StreamFormat f;
    f.width = 64; f.height = 32; f.pixel_format = PixelFormat::Bgra8; f.padding_alpha = true;
    listener_.lock()->connected(f);
  }
  void send_frame(std::chrono::nanoseconds pts) {
    VideoFrame frame;
    frame.width = 64; frame.height = 32; frame.pts = pts;
    frame.planes[0] = {0, 64 * 4};
    frame.storage = std::make_shared<MemoryFrameStorage>(std::vector<std::byte>(64 * 32 * 4));
    listener_.lock()->frame(frame);
  }
  void end(Reason r) { listener_.lock()->ended(std::move(r)); }

  Call call{-1, 0};
  bool auto_connect = false;

 private:
  std::shared_ptr<std::atomic<bool>> alive_;
  UniqueFd remote_;
  std::weak_ptr<StreamListener> listener_;
};

class FakeReceivers final : public StreamReceiverFactory {
 public:
  bool auto_connect = false;
  std::shared_ptr<StreamReceiver> create() override {
    auto alive = std::make_shared<std::atomic<bool>>(false);
    auto r = std::make_shared<FakeReceiver>(alive);
    r->auto_connect = auto_connect;
    receivers.push_back({r, alive});
    return r;
  }
  struct Entry { std::weak_ptr<FakeReceiver> receiver; std::shared_ptr<std::atomic<bool>> alive; };
  std::vector<Entry> receivers;
  FakeReceiver* at(std::size_t i) const { return receivers.at(i).receiver.lock().get(); }
  bool alive(std::size_t i) const { return *receivers.at(i).alive; }
};

}  // namespace obsunix::screencast::testing
