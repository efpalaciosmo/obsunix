#pragma once

// P1 capture adapter for the screen slot: portal flow plus PipeWire frames
// behind the shared CaptureAdapter interface.

#include <functional>
#include <memory>
#include <string>

#include "obsunix/adapters.hpp"
#include "obsunix/media.hpp"
#include "obsunix/screencast/portal.hpp"
#include "obsunix/screencast/stream_receiver.hpp"

namespace obsunix::screencast {

struct ScreenCastDeps {
  std::shared_ptr<PortalClient> portal;
  std::shared_ptr<StreamReceiverFactory> receivers;
  VideoSink* sink = nullptr;  // receives frames of opened sessions; may be null
  PortalRequest request;
  // Read at every open for PortalRequest::parent_window; unset or empty means
  // the picker has no parent.
  std::function<std::string()> parent_window;
};

// Implements CaptureAdapter for SourceSlot::Screen. Other slots are reported
// as unavailable. The destructor releases every open or pending session.
std::unique_ptr<CaptureAdapter> make_screencast_adapter(ScreenCastDeps deps);

}  // namespace obsunix::screencast
