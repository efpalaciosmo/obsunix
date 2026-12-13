#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace obsunix {

// The scene has exactly one slot of each kind: one screen, one camera, one
// microphone, and the sound the computer plays (an output's monitor).
enum class SourceSlot : std::uint8_t { Screen, Camera, Microphone, SystemAudio };

inline constexpr std::size_t kSlotCount = 4;
inline constexpr std::array<SourceSlot, kSlotCount> kAllSlots{
    SourceSlot::Screen, SourceSlot::Camera, SourceSlot::Microphone,
    SourceSlot::SystemAudio};

// True for the sources that have layers on a canvas.
constexpr bool has_picture(SourceSlot slot) noexcept {
  return slot == SourceSlot::Screen || slot == SourceSlot::Camera;
}

constexpr std::size_t slot_index(SourceSlot slot) noexcept {
  return static_cast<std::size_t>(slot);
}

// The two output pictures composed from the same captures. Recording always
// uses the horizontal one.
enum class CanvasId : std::uint8_t { Horizontal, Vertical };

inline constexpr std::array<CanvasId, 2> kAllCanvases{CanvasId::Horizontal,
                                                      CanvasId::Vertical};

constexpr std::size_t canvas_index(CanvasId canvas) noexcept {
  return static_cast<std::size_t>(canvas);
}

// Reference size of a canvas in pixels. Layer geometry is stored as fractions,
// so consumers may render at another size with the same aspect ratio.
struct CanvasSize {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  bool operator==(const CanvasSize&) const = default;
};

constexpr CanvasSize canvas_size(CanvasId canvas) noexcept {
  return canvas == CanvasId::Horizontal ? CanvasSize{1280, 720} : CanvasSize{720, 1280};
}

// ------------------------------------------------------------- video ----

// The size of the horizontal canvas; the vertical one is the same on its side.
enum class Resolution : std::uint8_t { P480, P720, P1080 };

inline constexpr std::array<Resolution, 3> kResolutions{
    Resolution::P1080, Resolution::P720, Resolution::P480};
inline constexpr std::array<std::uint32_t, 3> kFrameRates{24, 30, 60};
// Video bitrates offered to the user, in kbit/s. 0 picks one for the picture.
inline constexpr std::array<std::uint32_t, 5> kBitratesKbps{0, 2500, 4500, 6000, 9000};

// How both canvases are encoded, for recording and broadcasting alike.
struct VideoSettings {
  static constexpr std::uint32_t kMinBitrateKbps = 500;
  static constexpr std::uint32_t kMaxBitrateKbps = 50000;

  Resolution resolution = Resolution::P720;
  std::uint32_t fps = 30;           // one of kFrameRates
  std::uint32_t bitrate_kbps = 0;   // 0: automatic

  bool operator==(const VideoSettings&) const = default;
};

constexpr CanvasSize canvas_size(CanvasId canvas, Resolution resolution) noexcept {
  const CanvasSize wide = resolution == Resolution::P1080   ? CanvasSize{1920, 1080}
                          : resolution == Resolution::P480 ? CanvasSize{854, 480}
                                                           : CanvasSize{1280, 720};
  return canvas == CanvasId::Horizontal ? wide : CanvasSize{wide.height, wide.width};
}

// The bitrate one canvas is encoded at.
constexpr std::uint32_t video_bitrate_kbps(const VideoSettings& video) noexcept {
  if (video.bitrate_kbps != 0) return video.bitrate_kbps;
  const bool fast = video.fps > 30;
  switch (video.resolution) {
    case Resolution::P1080: return fast ? 6000 : 4500;
    case Resolution::P720: return fast ? 4500 : 3000;
    case Resolution::P480: return fast ? 2000 : 1500;
  }
  return 3000;
}

// What the user is sharing. Only meaningful for the screen slot.
enum class ShareKind : std::uint8_t { Unknown, Display, Window };

enum class Layout : std::uint8_t {
  ScreenOnly,
  CameraOnly,
  ScreenWithCameraOverlay,
};

// Distinguishes the failures the product must tell apart (contracts.md,
// "Privacy and error behavior").
enum class ErrorKind : std::uint8_t {
  Cancelled,         // the user dismissed a picker or prompt
  PermissionDenied,  // the desktop or the user refused access
  InputLost,         // an active source went away (window closed, unplugged)
  Unavailable,       // no backend or device can serve the request
  OutputFailed,      // a recording or streaming output failed
  Rejected,          // the core refused a command (invalid argument or state)
  Internal,
};

// User-facing reason attached to state. `message` must never contain secrets;
// the core redacts the stream key from output-adapter messages.
struct Reason {
  ErrorKind kind = ErrorKind::Internal;
  std::string message;

  bool operator==(const Reason&) const = default;
};

// Linear gain (1.0 = unity) and mute for an audio source: the microphone or the
// system audio. Shared by the core, the device adapter, and the media engine.
struct MicSettings {
  static constexpr float kMaxGain = 4.0f;

  float gain = 1.0f;
  bool muted = false;
  bool noise_suppression = false;  // microphone only

  bool operator==(const MicSettings&) const = default;
};

// Identity of a captured stream. These values have distinct roles and must not
// be interchanged: a portal node id is not an object serial. The portal file
// descriptor is deliberately absent; it is owned by the capture adapter.
struct StreamIdentity {
  std::optional<std::uint32_t> pipewire_node_id;
  std::optional<std::uint64_t> pipewire_object_serial;

  bool operator==(const StreamIdentity&) const = default;
};

struct SourceDescriptor {
  SourceSlot slot = SourceSlot::Screen;
  std::string device_id;  // stable device or portal-stream identity
  std::string label;      // user-visible name
  ShareKind share_kind = ShareKind::Unknown;
  StreamIdentity stream;

  bool operator==(const SourceDescriptor&) const = default;
};

std::string_view to_string(SourceSlot) noexcept;
std::string_view to_string(CanvasId) noexcept;
std::string_view to_string(ShareKind) noexcept;
std::string_view to_string(Layout) noexcept;
std::string_view to_string(Resolution) noexcept;  // "1080p", "720p", "480p"
std::string_view to_string(ErrorKind) noexcept;

}  // namespace obsunix
