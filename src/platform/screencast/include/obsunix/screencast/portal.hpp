#pragma once

// The XDG Desktop Portal ScreenCast flow, as the adapter sees it.
//
// A PortalClient runs the whole request sequence (CreateSession, SelectSources,
// Start with the desktop picker, OpenPipeWireRemote) and reports one outcome
// per begin(). D-Bus proxies and GLib objects stay inside the implementation.
//
// Threading: begin() and close() may be called from any thread and return
// quickly. Listener callbacks arrive from the client's own thread. After
// close(handle) returns, the listener for that handle is not called again.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "obsunix/ids.hpp"
#include "obsunix/screencast/unique_fd.hpp"
#include "obsunix/types.hpp"

namespace obsunix::screencast {

using PortalHandle = StrongId<struct PortalHandleTag>;

// One entry of the Start response. `node_id` is a PipeWire node id, not an
// object serial.
struct PortalStream {
  std::uint32_t node_id = 0;
  ShareKind kind = ShareKind::Unknown;
  std::optional<std::pair<std::int32_t, std::int32_t>> size;  // logical size
  std::string id;                                              // portal stream id, if any
};

// What the portal granted. `pipewire_fd` is the authorized PipeWire remote;
// the receiver that connects to `streams[i].node_id` takes it over.
struct PortalGrant {
  std::vector<PortalStream> streams;
  UniqueFd pipewire_fd;
};

struct PortalRequest {
  bool monitors = true;
  bool windows = true;
  bool embed_cursor = true;
  // Window identifier for the picker dialog, e.g. "wayland:<exported handle>";
  // empty when the studio shell has none yet.
  std::string parent_window;
};

// Exactly one of granted / cancelled / failed follows each begin(). `closed`
// may follow `granted` when the desktop ends the share (stop-sharing button,
// window closed, compositor restart).
class PortalListener {
 public:
  virtual ~PortalListener() = default;
  virtual void granted(PortalGrant grant) = 0;
  virtual void cancelled() = 0;
  virtual void failed(Reason reason) = 0;
  virtual void closed(Reason reason) = 0;
};

class PortalClient {
 public:
  virtual ~PortalClient() = default;

  // Starts the flow. The returned handle is valid until close().
  virtual PortalHandle begin(const PortalRequest& request,
                             std::shared_ptr<PortalListener> listener) = 0;

  // Cancels a pending flow or ends a granted session, releasing the portal's
  // side of it. Idempotent.
  virtual void close(PortalHandle handle) = 0;
};

}  // namespace obsunix::screencast
