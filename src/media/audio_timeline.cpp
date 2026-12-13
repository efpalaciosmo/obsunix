#include "obsunix/media/audio_timeline.hpp"

#include <algorithm>
#include <cmath>

namespace obsunix::media {

AudioTimeline::AudioTimeline(std::uint32_t sample_rate, std::uint32_t chunk_frames,
                             std::uint32_t prefill_frames, std::uint32_t max_buffer_frames)
    : rate_(sample_rate),
      chunk_frames_(chunk_frames),
      prefill_frames_(prefill_frames),
      max_buffer_frames_(std::max(max_buffer_frames, prefill_frames + chunk_frames)) {}

void AudioTimeline::set_mic(MicSettings mic) {
  std::lock_guard lock(mutex_);
  const bool was_filtering = filtering();
  mic_ = mic;
  if (filtering() != was_filtering) reset_filter();
  if (filtering() && !stats_.filter_failed && !filter_thread_.joinable()) {
    wet_.resize(max_buffer_frames_);
    filter_thread_ = std::jthread([this](std::stop_token stop) { run_filter(stop); });
  }
}

void AudioTimeline::reset() {
  std::lock_guard lock(mutex_);
  fifo_.clear();
  head_ = 0;
  reset_filter();
  primed_ = false;
  src_rate_ = 0;
  src_pos_ = 0.0;
  have_prev_ = false;
  measured_frames_ = 0;
  phase_seconds_ = filtered_phase_ = stats_.correction_ppm = 0;
}

void AudioTimeline::track_clock(MediaTime pts) {
  // Integrate clock error rather than applying each callback's scheduling
  // jitter to the pitch. A discontinuity is a new epoch, not clock drift.
  const double elapsed = pts > last_pts_ ? std::chrono::duration<double>(pts - last_pts_).count() : 0;
  last_pts_ = pts;
  phase_seconds_ -= elapsed;
  if (measured_frames_ == 0 || elapsed == 0 || std::abs(phase_seconds_) > 0.1) {
    measured_frames_ = 0;
    phase_seconds_ = filtered_phase_ = stats_.correction_ppm = 0;
    return;
  }
  // Smooth over roughly half a second so one late callback at the end of
  // a measurement interval cannot steer the next two seconds of sound.
  filtered_phase_ += std::min(1.0, elapsed / 0.5) * (phase_seconds_ - filtered_phase_);
  if (measured_frames_ >= 2ull * rate_) {
    // Slew the accumulated error away over four seconds, at most 0.2%.
    stats_.correction_ppm = std::abs(filtered_phase_) < 1.0 / rate_
                                ? 0.0 : std::clamp(filtered_phase_ * 250'000, -2000.0, 2000.0);
    measured_frames_ = 0;
  }
}

void AudioTimeline::push(const AudioBlock& block) {
  const auto in = block.interleaved();
  const std::uint32_t channels = channel_count(block.layout);
  if (block.sample_rate == 0 || block.frame_count == 0 ||
      in.size() < std::size_t{block.frame_count} * channels) {
    return;  // malformed block: treated like missing input
  }

  std::lock_guard lock(mutex_);
  stats_.frames_received += block.frame_count;
  if (src_rate_ != block.sample_rate) {
    src_rate_ = block.sample_rate;
    src_pos_ = 0.0;
    have_prev_ = false;
    measured_frames_ = 0;
  }
  track_clock(block.pts);
  const auto before = fifo_.size();

  auto frame_at = [&](std::size_t i, float out[2]) {
    if (channels == 1) {
      out[0] = out[1] = in[i];
    } else {
      out[0] = in[i * 2];
      out[1] = in[i * 2 + 1];
    }
  };

  if (src_rate_ == rate_ && stats_.correction_ppm == 0 && (!have_prev_ || src_pos_ == 1.0)) {
    for (std::size_t i = 0; i < block.frame_count; ++i) {
      float f[2];
      frame_at(i, f);
      fifo_.push_back(f[0]);
      fifo_.push_back(f[1]);
    }
    // If drift starts, interpolation continues at the first new sample.
    frame_at(block.frame_count - 1, prev_);
    src_pos_ = 1.0;
    have_prev_ = true;
  } else {
    // Streaming linear resampler. Position 0 is the carried-over previous
    // sample; position n is the n-th input sample of this block.
    const double step = static_cast<double>(src_rate_) / rate_ * (1.0 + stats_.correction_ppm * 1e-6);
    const std::size_t n = block.frame_count;
    float cur[2] = {0, 0};
    auto sample = [&](std::size_t k, float out[2]) {  // k in [0, n]; 0 = previous
      if (k == 0) {
        out[0] = prev_[0];
        out[1] = prev_[1];
      } else {
        frame_at(k - 1, out);
      }
    };
    if (!have_prev_) {
      frame_at(0, prev_);
      have_prev_ = true;
    }
    while (src_pos_ < static_cast<double>(n)) {
      const auto k = static_cast<std::size_t>(src_pos_);
      const auto frac = static_cast<float>(src_pos_ - static_cast<double>(k));
      float a[2], b[2];
      sample(k, a);
      sample(k + 1, b);
      cur[0] = a[0] + (b[0] - a[0]) * frac;
      cur[1] = a[1] + (b[1] - a[1]) * frac;
      fifo_.push_back(cur[0]);
      fifo_.push_back(cur[1]);
      src_pos_ += step;
    }
    src_pos_ -= static_cast<double>(n);
    frame_at(n - 1, prev_);
  }
  const auto emitted = (fifo_.size() - before) / 2;
  measured_frames_ += emitted;
  phase_seconds_ += static_cast<double>(emitted) / rate_;

  // Bound the latency: discard the oldest audio beyond the limit.
  const std::size_t max_samples = std::size_t{max_buffer_frames_} * 2;
  if (fifo_.size() > max_samples) {
    const std::size_t keep = std::size_t{prefill_frames_} * 2;
    const std::size_t drop = fifo_.size() - keep;
    fifo_.erase(fifo_.begin(), fifo_.begin() + static_cast<std::ptrdiff_t>(drop));
    stats_.overflow_frames += drop / 2;
    head_ += drop / 2;
    measured_frames_ = 0;
  }
  if (filtering()) filter_wake_.notify_one();
}

AudioBlock AudioTimeline::pull(MediaTime pts) {
  auto samples = std::make_shared<std::vector<float>>(std::size_t{chunk_frames_} * 2, 0.0f);
  MicSettings mic;
  bool real = false;
  bool filtered = false;
  {
    std::lock_guard lock(mutex_);
    mic = mic_;
    ++stats_.chunks_pulled;
    const std::size_t need = std::size_t{chunk_frames_} * 2;
    if (!primed_ && fifo_.size() >= std::size_t{prefill_frames_} * 2 && !fifo_.empty()) primed_ = true;
    if (primed_) {
      const auto count = std::min(need, fifo_.size());
      real = count != 0;
      if (head_ >= wet_begin_ && head_ + count / 2 <= wet_end_ && real) {
        filtered = true;
        float peak = 0;
        std::size_t pos = head_ % wet_.size();
        for (std::size_t i = 0; i < count / 2; ++i) {
          const float sample = wet_[pos];
          if (++pos == wet_.size()) pos = 0;
          peak = std::max(peak, std::abs(sample));
          (*samples)[2 * i] = (*samples)[2 * i + 1] = std::clamp(sample * mic.gain, -1.0f, 1.0f);
        }
        filtered_peak_ = std::max(peak, filtered_peak_.value_or(0) * 0.85f);
        stats_.filtered_frames += count / 2;
      } else {
        std::copy_n(fifo_.begin(), count, samples->begin());
      }
      fifo_.erase(fifo_.begin(), fifo_.begin() + static_cast<std::ptrdiff_t>(count));
      head_ += count / 2;
      if (count < need) {
        // Ran dry: the remainder is already silence.
        primed_ = false;
        measured_frames_ = 0;
        ++stats_.underruns;
      }
    }
    if (!filtered) filtered_peak_.reset();
    if (!real) ++stats_.silent_chunks;
  }

  AudioBlock chunk;
  chunk.sample_rate = rate_;
  chunk.layout = ChannelLayout::Stereo;
  chunk.frame_count = chunk_frames_;
  chunk.pts = pts;
  chunk.samples = std::move(samples);
  if (filtered) return chunk;  // gain applied while expanding mono to stereo
  return apply_mic_settings(chunk, mic);
}

std::optional<float> AudioTimeline::filtered_level() const {
  std::lock_guard lock(mutex_);
  if (!filtered_peak_) return std::nullopt;
  if (*filtered_peak_ <= 0.001f) return 0.0f;
  return std::min(1.0f, 1.0f + std::log10(*filtered_peak_) / 3.0f);
}

MicSettings AudioTimeline::mic() const {
  std::lock_guard lock(mutex_);
  return mic_;
}

AudioStats AudioTimeline::stats() const {
  std::lock_guard lock(mutex_);
  AudioStats result = stats_;
  if (wet_begin_ <= head_ && head_ < wet_end_) result.filter_ready_frames = wet_end_ - head_;
  return result;
}

}  // namespace obsunix::media
