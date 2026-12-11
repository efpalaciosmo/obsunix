#include "obsunix/devices/devices.hpp"

#include "obsunix/devices/camera_portal.hpp"
#include "obsunix/devices/pipewire_backend.hpp"

namespace obsunix::devices {

#ifndef OBSUNIX_DEVICES_HAVE_PIPEWIRE
std::shared_ptr<DeviceBackend> make_pipewire_microphone_backend(const Clock&) { return nullptr; }
std::shared_ptr<DeviceBackend> make_pipewire_system_audio_backend(const Clock&) { return nullptr; }
std::shared_ptr<DeviceBackend> make_pipewire_camera_backend(const Clock&,
                                                            std::shared_ptr<CameraPortal>,
                                                            CameraOptions) {
  return nullptr;
}
#endif
#ifndef OBSUNIX_DEVICES_HAVE_GDBUS
std::unique_ptr<CameraPortal> make_gdbus_camera_portal() { return nullptr; }
#endif

BackendSupport backend_support() noexcept {
  BackendSupport s;
#ifdef OBSUNIX_DEVICES_HAVE_PIPEWIRE
  s.pipewire = true;
#endif
#ifdef OBSUNIX_DEVICES_HAVE_GDBUS
  s.portal = true;
#endif
  return s;
}

std::unique_ptr<DeviceAdapter> make_desktop_microphone_adapter(AudioSink& sink,
                                                               const Clock& clock) {
  DeviceAdapterDeps deps;
  deps.slot = SourceSlot::Microphone;
  deps.audio = &sink;
  deps.backend = make_pipewire_microphone_backend(clock);
  return make_device_adapter(std::move(deps));
}

std::unique_ptr<DeviceAdapter> make_desktop_system_audio_adapter(AudioSink& sink,
                                                                 const Clock& clock) {
  DeviceAdapterDeps deps;
  deps.slot = SourceSlot::SystemAudio;
  deps.audio = &sink;
  deps.backend = make_pipewire_system_audio_backend(clock);
  return make_device_adapter(std::move(deps));
}

std::unique_ptr<DeviceAdapter> make_desktop_camera_adapter(VideoSink& sink, const Clock& clock,
                                                           CameraOptions options) {
  DeviceAdapterDeps deps;
  deps.slot = SourceSlot::Camera;
  deps.video = &sink;
  deps.backend = make_pipewire_camera_backend(clock, make_gdbus_camera_portal(), options);
  return make_device_adapter(std::move(deps));
}

}  // namespace obsunix::devices
