#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "obsunix/types.hpp"

namespace obsunix {

// Ask the capture adapter for selectable sources; answered by SourcesListed.
struct ListSources { SourceSlot slot = SourceSlot::Screen; };

// Open or replace the source in a slot. For the screen slot an unset device id
// shows the desktop picker; camera and microphone require a device id. While a
// source is active the current one keeps running until the new one opens, and
// stays selected if the replacement is canceled or fails.
struct SelectSource {
  SourceSlot slot = SourceSlot::Screen;
  std::optional<std::string> device_id;
};

// Release the slot's source, or cancel a pending open.
struct RemoveSource { SourceSlot slot = SourceSlot::Screen; };

struct SetLayout { Layout layout = Layout::ScreenOnly; };

// Linear gain in [0, MicSettings::kMaxGain].
struct SetMicGain { float gain = 1.0f; };
struct SetMicMuted { bool muted = false; };

// Rejected while a recording is starting, running, or finalizing.
struct SetRecordingLocation { std::filesystem::path location; };

// Rejected while a stream is connecting, live, or stopping. The key is masked
// in state and redacted from messages.
struct SetDestination {
  std::string endpoint;
  std::string key;
};

// Output starts require an available video source for the current layout. A
// recording also needs a save location; a stream needs an rtmp:// or rtmps://
// endpoint and a key.
struct StartRecording {};
struct StopRecording {};
struct StartStreaming {};
struct StopStreaming {};

using Command = std::variant<ListSources, SelectSource, RemoveSource, SetLayout,
                             SetMicGain, SetMicMuted, SetRecordingLocation,
                             SetDestination, StartRecording, StopRecording,
                             StartStreaming, StopStreaming>;

// Stable name of the command type, safe for logs (carries no arguments, so no
// stream key).
std::string_view command_name(const Command& command) noexcept;

}  // namespace obsunix
