#include "obsunix/media/audio_timeline.hpp"

#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <optional>
#include <string>

namespace obsunix::media {
namespace {

constexpr std::size_t kHop = 480;
using Frame = std::array<float, kHop>;

// One outstanding request at a time. Only the filter thread waits for the
// helper, never the PipeWire callback or the thread driving audio and video.
class Worker {
 public:
  Worker() {
    const char* dir = std::getenv("OBSUNIX_DEEPFILTER_DIR");
    std::string path = std::string(dir ? dir : OBSUNIX_FILTER_DIR) + "/obsunix-deepfilter";
    char* args[] = {path.data(), nullptr};
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0) return;
    fd_ = pair[0];
    const timeval timeout{.tv_sec = 3, .tv_usec = 0};
    if (setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0) {
      close(pair[1]);
      return;
    }
    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) == 0) {
      if (posix_spawn_file_actions_adddup2(&actions, pair[1], STDIN_FILENO) == 0 &&
          posix_spawn_file_actions_addclosefrom_np(&actions, 3) == 0) {
        pid_t child;
        if (posix_spawn(&child, path.c_str(), &actions, nullptr, args, environ) == 0) pid_ = child;
      }
      posix_spawn_file_actions_destroy(&actions);
    }
    close(pair[1]);
  }

  Worker(const Worker&) = delete;
  Worker& operator=(const Worker&) = delete;
  ~Worker() {
    if (fd_ >= 0) close(fd_);
    if (pid_ > 0) {
      kill(pid_, SIGKILL);  // run() may be stuck in the plugin
      while (waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {}
    }
  }

  bool process(Frame& samples, std::stop_token stop) {
    if (pid_ <= 0) return false;
    std::stop_callback cancel(stop, [this] { shutdown(fd_, SHUT_RDWR); });
    return send(fd_, samples.data(), sizeof(samples), MSG_NOSIGNAL | MSG_DONTWAIT) == sizeof(samples) &&
           recv(fd_, samples.data(), sizeof(samples), 0) == sizeof(samples);
  }

 private:
  pid_t pid_ = -1;
  int fd_ = -1;
};

}  // namespace

bool AudioTimeline::filtering() const {
  return mic_.noise_suppression && !mic_.muted && mic_.gain > 0;
}

void AudioTimeline::reset_filter() {
  ++filter_epoch_;
  filtered_peak_.reset();
  wet_begin_ = wet_end_ = 0;
  stats_.filter_failed = filtering() && rate_ != 48000;
  filter_wake_.notify_one();
}

void AudioTimeline::run_filter(std::stop_token stop) {
  std::optional<Worker> worker;
  std::unique_lock lock(mutex_);
  auto epoch = filter_epoch_;
  auto next = head_;
  while (!stop.stop_requested()) {
    filter_wake_.wait(lock, stop, [&] {
      return epoch != filter_epoch_ ||
             (filtering() && !stats_.filter_failed &&
              std::max(head_, next) + kHop <= head_ + fifo_.size() / 2);
    });
    if (stop.stop_requested()) break;
    if (epoch != filter_epoch_) {
      epoch = filter_epoch_;
      next = head_;
      lock.unlock();
      worker.reset();
      lock.lock();
      continue;
    }

    // Initialize with silence. The head may advance by hundreds of ms
    // while loading the model. Never feed it a stale microphone frame.
    if (!worker) {
      lock.unlock();
      worker.emplace();
      Frame silence{};
      const bool ready = worker->process(silence, stop);
      if (!ready) worker.reset();
      lock.lock();
      if (epoch == filter_epoch_) stats_.filter_failed = !ready;
      continue;
    }

    // Skip audio already sent to the encoder during startup or a stall.
    next = std::max(next, head_);
    Frame samples;
    const auto offset = (next - head_) * 2;
    for (std::size_t i = 0; i < kHop; ++i) {
      samples[i] = (fifo_[offset + i * 2] + fifo_[offset + i * 2 + 1]) * 0.5f;
    }
    lock.unlock();
    const bool ok = worker->process(samples, stop);
    if (!ok) worker.reset();
    lock.lock();
    if (epoch != filter_epoch_) continue;
    if (!ok) {
      stats_.filter_failed = true;
      wet_begin_ = wet_end_ = 0;
      continue;
    }

    if (next != wet_end_) wet_begin_ = next;
    std::size_t pos = next % wet_.size();
    for (float sample : samples) {
      wet_[pos] = sample;
      if (++pos == wet_.size()) pos = 0;
    }
    next += kHop;
    wet_end_ = next;
  }
}

}  // namespace obsunix::media
