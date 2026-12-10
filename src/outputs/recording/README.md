# Local recording

`obsunix::recording::make_recording` creates the P4 adapter under
`obsunix-contract/1`. The application supplies a `PacketDistributor` and
passes the recording directory from the studio. The recording Meson
dependency is `obsunix_recording_dep`. GStreamer keeps H.264/AVC and raw AAC
on separate tracks in a Matroska file. Both tracks share the first video
keyframe as their timestamp origin.

The adapter claims a distinct filename with exclusive creation, queues media
on its own writer, and detaches the recording subscription before reporting
completion. It reports a file as saved after the muxer reaches EOS and closes
the file. On failure, it reports the partial path if bytes were written. An
empty file is removed. A disk or filesystem call blocked in the kernel can
delay recording teardown even after the muxer's EOS wait expires.

```sh
packaging/flatpak/dev.sh test --suite recording --suite ui --verbose
```

The test makes a three-second 320×180 red-to-green scene with a 440 Hz stereo
tone. The SDK decoded 91 frames and 2.987 s of audio with an RMS of 0.352 from
a 56,932-byte file. The tests also verify distinct filenames, directory errors,
local disk overflow, simulated write failures, normal shutdown and playback
of the first 60% of the fixture file. The truncation case is a recovery
measurement for one fixture. Actual process interruption remains to be tested.

For desktop acceptance, open the installed Flatpak on niri and select a
screen using the share picker. Under **Save to**, choose **Browse…** and
select a folder outside the sandbox. Record a clip, stop, and play the file
from the selected folder. Repeat and verify that the first file remains.
Check that canceling **Browse…** retains the location. This requires the
desktop FileChooser portal with directory selection and a writable document
grant. The chooser currently uses an empty parent window identifier, as the
studio has no Wayland export hook.
