#include "source_feed.hpp"

namespace obsunix::app {

void SourceFeed::on_video_frame(SourceSlot slot, SessionId session, const VideoFrame& frame) {
  const auto index = slot_index(slot);
  {
    std::lock_guard lock(mu_);
    if (current_[index] != session) held_[index] = Held{session, frame};
  }
  if (video_) video_->on_video_frame(slot, session, frame);
}

void SourceFeed::on_audio_block(SourceSlot slot, SessionId session, const AudioBlock& block) {
  if (audio_) audio_->on_audio_block(slot, session, block);
}

void SourceFeed::on_snapshot(const Snapshot& snapshot) {
  for (const auto& source : snapshot.sources) observe(source);
}

void SourceFeed::on_update(const Update& update) {
  if (const auto* changed = std::get_if<SourceChanged>(&update.event)) observe(changed->state);
}

void SourceFeed::observe(const SourceState& source) {
  const auto index = slot_index(source.slot);
  std::optional<Held> replay;
  {
    std::lock_guard lock(mu_);
    current_[index] = source.status == SourceStatus::Active ? source.session : SessionId{};
    auto& held = held_[index];
    if (held) {
      if (current_[index] && held->session == current_[index]) {
        replay = std::move(held);  // the core just made it current
        held.reset();
      } else if (held->session != source.pending_session) {
        held.reset();  // ended, replaced, or never going to become current
      }
    }
  }
  if (replay && video_) video_->on_video_frame(source.slot, replay->session, replay->frame);
}

}  // namespace obsunix::app
