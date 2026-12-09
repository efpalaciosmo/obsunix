#pragma once

// Local recording (packet P4): writes the engine's encoded H.264/AAC packets to
// a Matroska file in the location the user authorized, one distinct file per
// recording. GStreamer stays inside the implementation.
//
//   auto recording = obsunix::recording::make_recording(engine);   // engine: PacketDistributor
//   CoreAdapters adapters{...};  adapters.recording = *recording;
//
// See src/outputs/recording/README.md for behavior, threading, and handoff.

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include "obsunix/adapters.hpp"

namespace obsunix::recording {

struct RecordingOptions {
  // Packets accepted but not yet written (the writer's own queue plus what the
  // muxer holds). A disk that falls this far behind fails the recording
  // locally; it never blocks the packet source or the other output.
  std::size_t queue_limit_bytes = 32u * 1024 * 1024;

  // The encoder must deliver codec configuration and a first keyframe within
  // this time of start(), or the recording fails ("no media arrived").
  std::chrono::milliseconds first_packet_timeout{10'000};

  // Time allowed for the muxer to finish the file after stop().
  std::chrono::milliseconds finalize_timeout{15'000};

  // File name is "<file_prefix>-YYYY-MM-DD_HH-MM-SS.mkv", with "-2", "-3", ...
  // appended when that name exists.
  std::string file_prefix = "OBSUnix";

  // Test seams. `clock` replaces the wall clock used for the file name;
  // `before_write` runs on the muxer's thread before each chunk is written to
  // the file and may block (a stalled disk).
  std::function<std::chrono::system_clock::time_point()> clock;
  std::function<void()> before_write;
};

// The adapter attaches to `distributor` in start() and detaches in stop() (or
// when the recording fails), before it finalizes the file. Destroying it
// finalizes any recording still running, without reporting to the core.
// Returns null (with `error` set when given) only if GStreamer cannot start.
std::unique_ptr<RecordingAdapter> make_recording(PacketDistributor& distributor,
                                                 RecordingOptions options = {},
                                                 std::string* error = nullptr);

// Whether the Matroska muxer and the parsers this adapter needs are installed;
// the reason when they are not.
std::string check_support();  // empty = supported

}  // namespace obsunix::recording
