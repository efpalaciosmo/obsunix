#pragma once

// Scriptable substitutes for every adapter interface, plus a manual clock.
// Each fake records the calls it receives and can either complete requests
// immediately (an "auto" mode) or wait for the test to complete them
// explicitly, which is how tests model asynchronous grants, late events from
// replaced sessions, and failures at awkward moments.
//
// Completions go through the *Events interface the core passed in, exactly as
// a real adapter would, so they are queued until Core::pump().

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "obsunix/adapters.hpp"
#include "obsunix/media.hpp"

namespace obsunix::testing {

class ManualClock final : public Clock {
 public:
  MediaTime now() const override { return now_; }
  void advance(MediaTime delta) { now_ += delta; }
  void set(MediaTime value) { now_ = value; }

 private:
  MediaTime now_{};
};

class FakeCapture final : public CaptureAdapter {
 public:
  enum class Mode {
    Manual,   // wait for complete_open()/cancel()/fail()/lose()
    Succeed,  // report opened immediately
    Deny,     // report failed(PermissionDenied) immediately
    Cancel,   // report cancelled immediately
  };

  Mode mode = Mode::Manual;
  std::vector<SourceDescriptor> available;  // returned by list_sources()
  std::vector<OpenRequest> opens;           // every open(), in order
  std::vector<SessionId> closes;            // every close(), in order

  std::vector<SourceDescriptor> list_sources(SourceSlot slot) override {
    std::vector<SourceDescriptor> out;
    for (const auto& d : available) {
      if (d.slot == slot) out.push_back(d);
    }
    return out;
  }

  void open(const OpenRequest& request, CaptureEvents& events) override {
    opens.push_back(request);
    events_ = &events;
    switch (mode) {
      case Mode::Manual: break;
      case Mode::Succeed: events.opened(request.session, descriptor_for(request)); break;
      case Mode::Deny:
        events.failed(request.session, {ErrorKind::PermissionDenied, "Permission denied"});
        break;
      case Mode::Cancel: events.cancelled(request.session); break;
    }
  }

  void close(SessionId session) override { closes.push_back(session); }

  SessionId last_session() const { return opens.empty() ? SessionId{} : opens.back().session; }
  bool closed(SessionId session) const {
    for (auto s : closes) if (s == session) return true;
    return false;
  }

  // The descriptor Mode::Succeed reports: a matching entry of `available`, or a
  // synthetic one (a picked display for the screen slot).
  SourceDescriptor descriptor_for(const OpenRequest& request) const {
    for (const auto& d : available) {
      if (d.slot == request.slot && request.device_id && d.device_id == *request.device_id) return d;
    }
    SourceDescriptor d;
    d.slot = request.slot;
    d.device_id = request.device_id.value_or("portal:picked");
    d.label = "Fake " + std::string(to_string(request.slot));
    if (request.slot == SourceSlot::Screen) d.share_kind = ShareKind::Display;
    return d;
  }

  // Manual completions (route through the events object of the latest open).
  void complete_open(SessionId session, SourceDescriptor descriptor) { events_->opened(session, std::move(descriptor)); }
  void cancel(SessionId session) { events_->cancelled(session); }
  void fail(SessionId session, Reason reason) { events_->failed(session, std::move(reason)); }
  void lose(SessionId session, Reason reason) { events_->lost(session, std::move(reason)); }

 private:
  CaptureEvents* events_ = nullptr;
};

class FakeRecording final : public RecordingAdapter {
 public:
  bool auto_start = false;     // report started() as soon as start() is called
  bool auto_finalize = false;  // report saved() as soon as stop() is called

  std::vector<RecordingRequest> starts;
  std::vector<SessionId> stops;

  void start(const RecordingRequest& request, RecordingEvents& events) override {
    starts.push_back(request);
    events_ = &events;
    if (auto_start) events.started(request.session);
  }

  void stop(SessionId session) override {
    stops.push_back(session);
    if (auto_finalize && events_) events_->saved(session, path_for(session));
  }

  // A distinct file name per session, under the requested location.
  std::filesystem::path path_for(SessionId session) const {
    for (const auto& r : starts) {
      if (r.session == session) {
        return r.location / ("recording-" + std::to_string(session.value) + ".mkv");
      }
    }
    return {};
  }

  void started(SessionId s) { events_->started(s); }
  void saved(SessionId s, std::filesystem::path p) { events_->saved(s, std::move(p)); }
  void fail(SessionId s, Reason r, std::optional<std::filesystem::path> partial = std::nullopt) {
    events_->failed(s, std::move(r), std::move(partial));
  }

  SessionId last_session() const { return starts.empty() ? SessionId{} : starts.back().session; }

 private:
  RecordingEvents* events_ = nullptr;
};

class FakeStreaming final : public StreamingAdapter {
 public:
  bool auto_live = false;  // report live() as soon as start() is called
  bool auto_stop = false;  // report stopped() as soon as stop() is called

  std::vector<StreamRequest> starts;  // includes the key: fixtures only, never logged
  std::vector<SessionId> stops;

  void start(const StreamRequest& request, StreamEvents& events) override {
    starts.push_back(request);
    events_ = &events;
    if (auto_live) events.live(request.session);
  }

  void stop(SessionId session) override {
    stops.push_back(session);
    if (auto_stop && events_) events_->stopped(session);
  }

  void live(SessionId s) { events_->live(s); }
  void stopped(SessionId s) { events_->stopped(s); }
  void fail(SessionId s, Reason r) { events_->failed(s, std::move(r)); }

  SessionId last_session() const { return starts.empty() ? SessionId{} : starts.back().session; }

 private:
  StreamEvents* events_ = nullptr;
};

// Collects delivered media and packets, for fixtures that stand in for the
// media engine or an output.
class CollectingPacketSink final : public PacketSink {
 public:
  std::vector<EncodedPacket> packets;
  void on_packet(const EncodedPacket& packet) override { packets.push_back(packet); }
};

// A complete adapter set around the fakes, plus a Core wired to them. This is
// the usual starting point for a test or for a feature agent's fixture.
struct FakeBackends {
  ManualClock clock;
  FakeCapture screen;
  FakeCapture camera;
  FakeCapture microphone;
  FakeRecording recording;
  FakeStreaming streaming;
  FakeCapture system_audio;

  CoreAdapters adapters() {
    return {screen, camera, microphone, recording, streaming, &system_audio};
  }
};

}  // namespace obsunix::testing
