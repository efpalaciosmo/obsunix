#include "obsunix/screencast/screencast.hpp"

#include "obsunix/screencast/screencast_adapter.hpp"

#ifdef OBSUNIX_SCREENCAST_HAVE_GDBUS
#include "obsunix/screencast/gdbus_portal.hpp"
#endif
#ifdef OBSUNIX_SCREENCAST_HAVE_PIPEWIRE
#include "obsunix/screencast/pipewire_receiver.hpp"
#endif

namespace obsunix::screencast {
namespace {

// Stands in for a missing backend: every open fails with a clear reason.
class MissingPortal final : public PortalClient {
 public:
  PortalHandle begin(const PortalRequest&, std::shared_ptr<PortalListener> listener) override {
    listener->failed({ErrorKind::Unavailable,
                      "This build has no desktop portal support (GIO was not found)"});
    return PortalHandle{1};
  }
  void close(PortalHandle) override {}
};

class MissingReceiver final : public StreamReceiver {
 public:
  void connect(UniqueFd, std::uint32_t, std::weak_ptr<StreamListener> listener) override {
    if (auto l = listener.lock()) {
      l->ended({ErrorKind::Unavailable, "This build has no PipeWire support (libpipewire was not found)"});
    }
  }
};

class MissingReceivers final : public StreamReceiverFactory {
 public:
  std::shared_ptr<StreamReceiver> create() override { return std::make_shared<MissingReceiver>(); }
};

}  // namespace

BackendSupport backend_support() noexcept {
  BackendSupport s;
#ifdef OBSUNIX_SCREENCAST_HAVE_GDBUS
  s.portal = true;
#endif
#ifdef OBSUNIX_SCREENCAST_HAVE_PIPEWIRE
  s.pipewire = true;
#endif
  return s;
}

std::unique_ptr<CaptureAdapter> make_desktop_screencast_adapter(
    VideoSink* sink, const Clock& clock,
    std::shared_ptr<const std::atomic<std::uint32_t>> max_fps,
    std::function<std::string()> parent_window, std::function<bool()> direct) {
  ScreenCastDeps deps;
  deps.sink = sink;
  deps.parent_window = std::move(parent_window);
#ifdef OBSUNIX_SCREENCAST_HAVE_GDBUS
  deps.portal = make_gdbus_portal_client();
#else
  deps.portal = std::make_shared<MissingPortal>();
#endif
#ifdef OBSUNIX_SCREENCAST_HAVE_PIPEWIRE
  deps.receivers = make_pipewire_receiver_factory(clock, std::move(max_fps), std::move(direct));
#else
  (void)clock;
  (void)max_fps;
  (void)direct;
  deps.receivers = std::make_shared<MissingReceivers>();
#endif
  return make_screencast_adapter(std::move(deps));
}

}  // namespace obsunix::screencast
