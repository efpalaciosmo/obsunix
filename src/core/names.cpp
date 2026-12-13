#include "obsunix/commands.hpp"
#include "obsunix/types.hpp"

namespace obsunix {

std::string_view to_string(SourceSlot slot) noexcept {
  switch (slot) {
    case SourceSlot::Screen: return "screen";
    case SourceSlot::Camera: return "camera";
    case SourceSlot::Microphone: return "microphone";
    case SourceSlot::SystemAudio: return "system-audio";
  }
  return "?";
}

std::string_view to_string(CanvasId canvas) noexcept {
  switch (canvas) {
    case CanvasId::Horizontal: return "horizontal";
    case CanvasId::Vertical: return "vertical";
  }
  return "?";
}

std::string_view to_string(ShareKind kind) noexcept {
  switch (kind) {
    case ShareKind::Unknown: return "unknown";
    case ShareKind::Display: return "display";
    case ShareKind::Window: return "window";
  }
  return "?";
}

std::string_view to_string(Layout layout) noexcept {
  switch (layout) {
    case Layout::ScreenOnly: return "screen-only";
    case Layout::CameraOnly: return "camera-only";
    case Layout::ScreenWithCameraOverlay: return "screen-with-camera-overlay";
  }
  return "?";
}

std::string_view to_string(Resolution resolution) noexcept {
  switch (resolution) {
    case Resolution::P480: return "480p";
    case Resolution::P720: return "720p";
    case Resolution::P1080: return "1080p";
  }
  return "?";
}

std::string_view to_string(ErrorKind kind) noexcept {
  switch (kind) {
    case ErrorKind::Cancelled: return "cancelled";
    case ErrorKind::PermissionDenied: return "permission-denied";
    case ErrorKind::InputLost: return "input-lost";
    case ErrorKind::Unavailable: return "unavailable";
    case ErrorKind::OutputFailed: return "output-failed";
    case ErrorKind::Rejected: return "rejected";
    case ErrorKind::Internal: return "internal";
  }
  return "?";
}

std::string_view command_name(const Command& command) noexcept {
  struct Namer {
    std::string_view operator()(const ListSources&) const { return "ListSources"; }
    std::string_view operator()(const SelectSource&) const { return "SelectSource"; }
    std::string_view operator()(const RemoveSource&) const { return "RemoveSource"; }
    std::string_view operator()(const SetLayout&) const { return "SetLayout"; }
    std::string_view operator()(const SetMicGain&) const { return "SetMicGain"; }
    std::string_view operator()(const SetMicNoiseSuppression&) const { return "SetMicNoiseSuppression"; }
    std::string_view operator()(const SetMicMuted&) const { return "SetMicMuted"; }
    std::string_view operator()(const SetRecordingLocation&) const { return "SetRecordingLocation"; }
    std::string_view operator()(const StartRecording&) const { return "StartRecording"; }
    std::string_view operator()(const StopRecording&) const { return "StopRecording"; }
    std::string_view operator()(const CreateScene&) const { return "CreateScene"; }
    std::string_view operator()(const DuplicateScene&) const { return "DuplicateScene"; }
    std::string_view operator()(const RenameScene&) const { return "RenameScene"; }
    std::string_view operator()(const RemoveScene&) const { return "RemoveScene"; }
    std::string_view operator()(const SelectScene&) const { return "SelectScene"; }
    std::string_view operator()(const SetLayer&) const { return "SetLayer"; }
    std::string_view operator()(const SetLayerOnTop&) const { return "SetLayerOnTop"; }
    std::string_view operator()(const AddDestination&) const { return "AddDestination"; }
    std::string_view operator()(const UpdateDestination&) const { return "UpdateDestination"; }
    std::string_view operator()(const RemoveDestination&) const { return "RemoveDestination"; }
    std::string_view operator()(const SetDestinationEnabled&) const { return "SetDestinationEnabled"; }
    std::string_view operator()(const StartBroadcast&) const { return "StartBroadcast"; }
    std::string_view operator()(const StopBroadcast&) const { return "StopBroadcast"; }
    std::string_view operator()(const SetVideoSettings&) const { return "SetVideoSettings"; }
    std::string_view operator()(const RestoreStreamKey&) const { return "RestoreStreamKey"; }
    std::string_view operator()(const SetSystemGain&) const { return "SetSystemGain"; }
    std::string_view operator()(const SetSystemMuted&) const { return "SetSystemMuted"; }
    std::string_view operator()(const AddOverlay&) const { return "AddOverlay"; }
    std::string_view operator()(const UpdateOverlay&) const { return "UpdateOverlay"; }
    std::string_view operator()(const SetOverlayBox&) const { return "SetOverlayBox"; }
    std::string_view operator()(const RemoveOverlay&) const { return "RemoveOverlay"; }
    std::string_view operator()(const UndoSceneEdit&) const { return "UndoSceneEdit"; }
    std::string_view operator()(const RedoSceneEdit&) const { return "RedoSceneEdit"; }
  };
  return std::visit(Namer{}, command);
}

}  // namespace obsunix
