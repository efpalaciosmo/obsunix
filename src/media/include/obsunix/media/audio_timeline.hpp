#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "obsunix/media.hpp"
#include "obsunix/types.hpp"

namespace obsunix::media {

struct AudioStats {
  std::uint64_t chunks_pulled = 0;
  std::uint64_t silent_chunks = 0;      // pulled with no real input at all
  std::uint64_t underruns = 0;          // input ran dry after it had started
  std::uint64_t overflow_frames = 0;    // oldest frames discarded to bound latency
  std::uint64_t frames_received = 0;
  std::uint64_t filtered_frames = 0;  // delivered with noise suppression
  std::uint32_t filter_ready_frames = 0;  // queued at the head of the jitter buffer
  bool filter_failed = false;
  double correction_ppm = 0;  // positive: consume input faster
};

// Turns the irregular mic blocks into the continuous, fixed-size stereo chunks
// the AAC encoder needs. The engine pulls one chunk per audio period on its
// media clock, so audio timing never depends on when blocks happen to arrive:
// missing input (muted device, disconnect, scheduling jitter) is filled with
// silence and the output stays continuous.
//
// A small jitter buffer ("prefill") is filled before real samples are released,
// which trades a fixed latency of about `prefill_frames` for glitch-free audio.
// The current mic settings are applied when a chunk is pulled, so a mute takes
// effect within one chunk (about 21 ms) even for audio that is already queued.
//
// push() and set_mic() may be called from any thread; pull() from one thread.
class AudioTimeline {
 public:
  AudioTimeline(std::uint32_t sample_rate, std::uint32_t chunk_frames,
                std::uint32_t prefill_frames, std::uint32_t max_buffer_frames);

  // Accepts raw (unprocessed) mic audio at any rate, mono or stereo.
  void push(const AudioBlock& block);
  void set_mic(MicSettings mic);
  // Drops queued audio and forgets resampler state (source replaced or lost).
  void reset();

  // Exactly `chunk_frames` stereo frames at `sample_rate` with the mic settings
  // applied, stamped `pts`.
  AudioBlock pull(MediaTime pts);

  // Pre-gain peak on the same -60..0 dB scale as the device meter.
  std::optional<float> filtered_level() const;
  MicSettings mic() const;
  AudioStats stats() const;
  std::uint32_t chunk_frames() const noexcept { return chunk_frames_; }
  std::uint32_t sample_rate() const noexcept { return rate_; }

 private:
  const std::uint32_t rate_;
  const std::uint32_t chunk_frames_;
  const std::uint32_t prefill_frames_;
  const std::uint32_t max_buffer_frames_;

  mutable std::mutex mutex_;
  std::deque<float> fifo_;  // interleaved stereo at rate_
  bool primed_ = false;
  MicSettings mic_;
  AudioStats stats_;

  // Positions in the resampled stream. A filter result is useful only while
  // the corresponding dry samples are still in the jitter buffer.
  bool filtering() const;
  void reset_filter();
  void run_filter(std::stop_token stop);
  std::uint64_t head_ = 0;
  std::uint64_t filter_epoch_ = 0;
  std::uint64_t wet_begin_ = 0, wet_end_ = 0;
  std::vector<float> wet_;
  std::optional<float> filtered_peak_;
  std::condition_variable_any filter_wake_;

  // Linear resampler state per source rate (guarded by mutex_).
  std::uint32_t src_rate_ = 0;
  double src_pos_ = 0.0;
  float prev_[2] = {0.0f, 0.0f};
  bool have_prev_ = false;

  // Compare the duration emitted by the resampler to capture time, independently
  // for each source. The absolute epoch (and fixed capture latency) cancels out.
  void track_clock(MediaTime pts);
  MediaTime last_pts_{};
  std::uint64_t measured_frames_ = 0;
  double phase_seconds_ = 0;
  double filtered_phase_ = 0;
  std::jthread filter_thread_;  // joined before destroying the buffers
};

}  // namespace obsunix::media
