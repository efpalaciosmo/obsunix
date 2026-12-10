# P5 streaming

`obsunix_streaming_dep` exposes
`obsunix::streaming::make_rtmp_streaming(PacketDistributor&, RtmpOptions)`.
The app passes this factory to `CompositionOptions::make_streaming`. The adapter
uses contract `obsunix-contract/2`. Its distributor, and the event sink of every
unfinished session, must outlive the adapter's use of them.

## Sessions

One adapter runs any number of sessions, one per `start()`. Each session has its
own thread, GStreamer pipeline, bounded queue and
`subscribe(request.canvas, ...)` subscription, so a destination that fails,
stalls or reconnects does not touch the others or the recording. The only thing
they share is a lock that keeps their subscribe and unsubscribe calls in order.
`stop()` works while connecting, live and reconnecting. Destroying the adapter
tells every session to stop before joining any of them.

| What happens | Reported |
| --- | --- |
| The destination accepts the stream | `live` |
| It refuses, or fails or times out before it was ever live | `failed` (terminal) |
| A live connection drops, stalls or falls behind | `reconnecting`, later `live` again |
| `stop()` | `stopped` (terminal) |

Retries wait `reconnect_initial_delay` (1 s), doubling up to
`reconnect_max_delay` (30 s), and go on until stopped, including when the
destination refuses the publish again. A connection that stayed live for
`reconnect_reset_after` (10 s) starts over from the initial delay. Each attempt
is a new pipeline and a new subscription, so it begins with the codec
configuration and a keyframe, with timestamps from zero. `reconnecting` can
repeat with the reason of the latest attempt. Only local problems that another
attempt cannot fix end a live session: an unusable audio configuration, or a
pipeline that cannot be created.

## Media path

GStreamer receives H.264 in AVCC format and raw AAC with codec configuration
from the media engine. `h264parse` and `aacparse` feed `flvmux` and then
`rtmp2sink`. The first keyframe defines the timestamp origin. All media queues
are local to the connection. The appsrc byte and buffered-duration limits end
the connection when the network cannot keep up.

The sink exposes connection counters after the destination acknowledges
publishing. The adapter waits until the sink has rendered a buffer and its
outbound bytes advance. Stop cancels a pending connection or sends EOS to an
established one.

## Keys

Adapter messages use fixed wording chosen from backend errors, never the
backend's text, and this module writes no log lines. It disables the `rtmp*` and
`amf*` debug categories, whose diagnostics can contain the publish name, and
`GST_ERROR_SYSTEM`, which logs the text of posted errors: rtmp2sink's text quotes
the server's reply, and a server can repeat the key in it. The last one is
process-wide, so `GST_DEBUG` does not show posted errors of other pipelines once
streaming has been used.

## Build and tests

GNOME SDK 51 provides GStreamer 1.28 with `rtmp2sink`. RTMPS also requires a
GLib TLS backend and uses system certificate verification by default.

Run `packaging/flatpak/dev.sh test --suite streaming --verbose`. Everything stays
on loopback and decodes what the test servers received. `streaming-rtmp` uses the
real media engine (acceptance, rejection, reconnection, a silent destination,
cancellation). `streaming-multi` uses a synthetic distributor for both canvases:
several destinations with one cut, backoff timing, stop in every state, a stalled
socket, destruction with many sessions, and a search for keys in events and logs.
`streaming-rtmps` puts a TLS terminator with a self-signed certificate in front of
the test server: media decodes through it when untrusted certificates are accepted,
and by default the connection is refused before `connect` or the key is sent.
Real streaming services, a publicly trusted certificate and publishing from an
installed package still need verification.
