#include "obsunix/media/packet_router.hpp"

#include <condition_variable>
#include <deque>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace obsunix::media {

namespace {
std::size_t payload_size(const EncodedPacket& p) { return p.data ? p.data->size() : 0; }
}  // namespace

// One attached output: a bounded queue drained by its own thread.
struct PacketRouter::Channel {
  OutputKind kind{};
  PacketSink* sink = nullptr;

  // Router state, guarded by State::mutex.
  bool started = false;            // first video keyframe seen
  bool waiting_for_keyframe = true;
  MediaTime start_pts{};           // timestamp of the starting keyframe
  bool config_sent[2] = {false, false};  // [video, audio]

  // Queue, guarded by qmutex.
  std::mutex qmutex;
  std::condition_variable qcv;
  std::deque<EncodedPacket> queue;
  std::size_t queued_bytes = 0;
  bool gate_open = false;  // both configs are at the front of the queue
  bool stop = false;
  std::thread thread;

  std::atomic<std::uint64_t> delivered{0};
  std::atomic<std::uint64_t> dropped{0};
  std::atomic<std::uint64_t> resyncs{0};
};

struct PacketRouter::State {
  std::size_t queue_limit;
  Hooks hooks;

  mutable std::mutex mutex;  // channels, configs, per-channel router state
  std::array<std::shared_ptr<Channel>, 2> channels;  // indexed by OutputKind
  std::optional<EncodedPacket> video_config;
  std::optional<EncodedPacket> audio_config;

  static std::size_t index(OutputKind k) { return static_cast<std::size_t>(k); }
};

PacketRouter::PacketRouter(std::size_t queue_limit_bytes, Hooks hooks)
    : state_(std::make_unique<State>()) {
  state_->queue_limit = queue_limit_bytes;
  state_->hooks = std::move(hooks);
}

PacketRouter::~PacketRouter() { shutdown(); }


void PacketRouter::attach(OutputKind output, PacketSink& sink) {
  detach(output);  // replace semantics

  auto ch = std::make_shared<Channel>();
  ch->kind = output;
  ch->sink = &sink;

  bool first = false;
  bool want_keyframe = false;
  {
    std::lock_guard lock(state_->mutex);
    first = !state_->channels[0] && !state_->channels[1];
    if (state_->video_config && state_->audio_config) {
      std::lock_guard q(ch->qmutex);
      ch->queue.push_back(*state_->video_config);
      ch->queue.push_back(*state_->audio_config);
      ch->queued_bytes += payload_size(*state_->video_config) + payload_size(*state_->audio_config);
      ch->gate_open = true;
      ch->config_sent[0] = ch->config_sent[1] = true;
      want_keyframe = true;
    }
    state_->channels[State::index(output)] = ch;
  }
  ch->thread = std::thread([ch, sink = &sink] {
    std::unique_lock lock(ch->qmutex);
    for (;;) {
      ch->qcv.wait(lock, [&] { return ch->stop || (ch->gate_open && !ch->queue.empty()); });
      if (ch->stop) return;
      EncodedPacket packet = std::move(ch->queue.front());
      ch->queue.pop_front();
      ch->queued_bytes -= payload_size(packet);
      lock.unlock();
      sink->on_packet(packet);
      ch->delivered.fetch_add(1, std::memory_order_relaxed);
      lock.lock();
    }
  });
  ch->qcv.notify_all();
  if (first && state_->hooks.demand_changed) state_->hooks.demand_changed(true);
  if (want_keyframe && state_->hooks.keyframe_wanted) state_->hooks.keyframe_wanted();
}

void PacketRouter::detach(OutputKind output) {
  std::shared_ptr<Channel> ch;
  bool last = false;
  {
    std::lock_guard lock(state_->mutex);
    ch = std::move(state_->channels[State::index(output)]);
    if (!ch) return;
    last = !state_->channels[0] && !state_->channels[1];
  }
  {
    std::lock_guard q(ch->qmutex);
    ch->stop = true;
  }
  ch->qcv.notify_all();
  if (ch->thread.joinable()) {
    if (ch->thread.get_id() == std::this_thread::get_id()) {
      ch->thread.detach();  // detach() called from on_packet(): unsupported, but do not deadlock
    } else {
      ch->thread.join();
    }
  }
  if (last && state_->hooks.demand_changed) state_->hooks.demand_changed(false);
}

bool PacketRouter::drain(std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    bool idle = true;
    {
      std::lock_guard lock(state_->mutex);
      for (auto& ch : state_->channels) {
        if (!ch) continue;
        std::lock_guard q(ch->qmutex);
        // A channel whose gate is closed cannot make progress; do not wait on it.
        if (ch->gate_open && !ch->queue.empty()) idle = false;
      }
    }
    if (idle) {
      // The queue is empty but the last packet may still be inside on_packet().
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void PacketRouter::shutdown() {
  detach(OutputKind::Recording);
  detach(OutputKind::Streaming);
}

bool PacketRouter::has_outputs() const {
  std::lock_guard lock(state_->mutex);
  return state_->channels[0] || state_->channels[1];
}

void PacketRouter::reset_stream() {
  std::lock_guard lock(state_->mutex);
  state_->video_config.reset();
  state_->audio_config.reset();
}

void PacketRouter::publish_config(const EncodedPacket& config) {
  std::lock_guard lock(state_->mutex);
  auto& slot = config.track == TrackKind::Video ? state_->video_config : state_->audio_config;
  slot = config;
  if (!(state_->video_config && state_->audio_config)) return;

  // Channels that were waiting for configuration get both at the front of
  // their queue, ahead of anything staged behind them.
  for (auto& ch : state_->channels) {
    if (!ch) continue;
    std::lock_guard q(ch->qmutex);
    if (ch->gate_open) continue;
    ch->queue.push_front(*state_->audio_config);
    ch->queue.push_front(*state_->video_config);
    ch->queued_bytes += payload_size(*state_->video_config) + payload_size(*state_->audio_config);
    ch->gate_open = true;
    ch->config_sent[0] = ch->config_sent[1] = true;
    ch->qcv.notify_all();
  }
}

void PacketRouter::publish(const EncodedPacket& packet) {
  bool want_keyframe = false;
  {
    std::lock_guard lock(state_->mutex);
    for (auto& ch : state_->channels) {
      if (!ch) continue;

      if (ch->waiting_for_keyframe) {
        if (packet.track == TrackKind::Video && packet.keyframe && !packet.codec_config) {
          ch->waiting_for_keyframe = false;
          ch->started = true;
          ch->start_pts = packet.pts;
        } else {
          continue;
        }
      } else if (packet.track == TrackKind::Audio && packet.pts < ch->start_pts) {
        continue;  // never deliver media older than the starting keyframe
      }

      std::lock_guard q(ch->qmutex);
      ch->queue.push_back(packet);
      ch->queued_bytes += payload_size(packet);

      if (ch->queued_bytes > state_->queue_limit) {
        // The sink fell behind: drop everything staged and restart at a keyframe.
        std::uint64_t dropped = 0;
        std::deque<EncodedPacket> keep;
        for (auto& p : ch->queue) {
          if (p.codec_config) keep.push_back(std::move(p));
          else ++dropped;
        }
        ch->queue = std::move(keep);
        ch->queued_bytes = 0;
        for (const auto& p : ch->queue) ch->queued_bytes += payload_size(p);
        ch->dropped.fetch_add(dropped, std::memory_order_relaxed);
        ch->resyncs.fetch_add(1, std::memory_order_relaxed);
        ch->waiting_for_keyframe = true;
        ch->started = false;
        want_keyframe = true;
      } else if (ch->gate_open) {
        ch->qcv.notify_all();
      }
    }
  }
  if (want_keyframe && state_->hooks.keyframe_wanted) state_->hooks.keyframe_wanted();
}

OutputStats PacketRouter::stats(OutputKind output) const {
  std::shared_ptr<Channel> ch;
  {
    std::lock_guard lock(state_->mutex);
    ch = state_->channels[State::index(output)];
  }
  OutputStats s;
  if (!ch) return s;
  s.attached = true;
  {
    std::lock_guard lock(state_->mutex);
    s.started = ch->started;
  }
  std::lock_guard q(ch->qmutex);
  s.queued_bytes = ch->queued_bytes;
  s.delivered_packets = ch->delivered.load();
  s.dropped_packets = ch->dropped.load();
  s.resyncs = ch->resyncs.load();
  return s;
}

}  // namespace obsunix::media
