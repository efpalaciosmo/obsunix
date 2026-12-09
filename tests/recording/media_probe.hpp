#pragma once

// Reads a media file back the way a player would: demux, decode, and report
// what came out.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace obsunix::recording::testing {

struct ProbedFrame {
  double pts_s = 0;
  int b = 0, g = 0, r = 0;  // centre pixel
};

struct Probe {
  bool opened = false;        // the file demuxed and reached EOS
  std::string error;
  std::string container;      // caps name of the container, e.g. video/x-matroska
  std::string video_codec;    // video/x-h264
  std::string audio_codec;    // audio/mpeg
  int width = 0, height = 0;
  int audio_rate = 0, audio_channels = 0;
  double duration_s = 0;      // container duration
  std::vector<ProbedFrame> frames;
  double audio_seconds = 0;   // decoded
  double audio_rms = 0;
  double first_audio_pts_s = -1;
};

// Container and stream info through GstDiscoverer, then a full decode.
Probe probe_file(const std::filesystem::path& path);

}  // namespace obsunix::recording::testing
