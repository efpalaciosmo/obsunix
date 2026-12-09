#pragma once

// PortalClient over GDBus (GIO). Compiled only when gio-2.0 is found.

#include <memory>
#include <string>

#include "obsunix/screencast/portal.hpp"

typedef struct _GDBusConnection GDBusConnection;

namespace obsunix::screencast {

struct GDBusPortalOptions {
  // Connection to use. Null connects to the session bus. The client takes a
  // reference.
  GDBusConnection* connection = nullptr;
  // Empty means no destination, for a peer-to-peer connection (tests).
  std::string bus_name = "org.freedesktop.portal.Desktop";
  std::string object_path = "/org/freedesktop/portal/desktop";
};

// Owns a GLib main-loop thread. A missing session bus or portal is reported
// through the listener as failed(Unavailable), never thrown.
std::shared_ptr<PortalClient> make_gdbus_portal_client(GDBusPortalOptions options = {});

}  // namespace obsunix::screencast
