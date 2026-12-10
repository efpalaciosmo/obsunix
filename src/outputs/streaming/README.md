# P5 streaming

`obsunix_streaming_dep` exposes `obsunix::streaming::make_rtmp_streaming(PacketDistributor&)`.
The app passes this factory to `CompositionOptions::make_streaming`. The adapter
uses contract `obsunix-contract/1`. Its distributor and event sink must outlive
the active adapter session.

GStreamer receives H.264 in AVCC format and raw AAC with codec configuration
from the media engine. `h264parse` and `aacparse` feed `flvmux` and then
`rtmp2sink`. The first keyframe defines the timestamp origin. All media queues
are local to the streaming output. The appsrc byte and buffered-duration
limits fail streaming when the network cannot keep up.

The sink exposes connection counters after the destination acknowledges
publishing. The adapter waits until the sink has rendered a buffer and its
outbound bytes advance. Stop cancels a pending connection or sends EOS to an
established one. After a terminal event the user can start a new session.
Adapter errors use fixed wording derived from backend errors. RTMP plugin
debug categories are disabled because their AMF diagnostics can contain the
publish name.

GNOME SDK 51 provides GStreamer 1.28 with `rtmp2sink`. RTMPS also requires a
GLib TLS backend and uses system certificate verification by default.

Run `packaging/flatpak/dev.sh test --suite streaming --verbose`. The loopback
fixture exercises rejection, retry, disconnect, a silent destination and
cancellation while connecting. It decodes what the destination received and
checks the synthetic red video and microphone tone. RTMPS certificate exchange
and publishing from an installed package still need verification.
