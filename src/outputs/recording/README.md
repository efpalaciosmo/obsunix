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

The writer checks available space before creating a file and once a second
while writing. At 512 MiB or less the studio warns the user. At 64 MiB or
less the writer refuses a new recording or detaches an active one, drains its
queue and attempts to finalize it. An early stop reports a partial path even
when finalization succeeds. The reserve is a threshold, not a disk allocation:
other writers can still exhaust it, and some portal mounts do not report space.

## Recover an interrupted recording

Choose a writable **Save to** folder, click **Recover…**, then select the
interrupted `.mkv`. The CLI equivalent, `obsunix --recover FILE`, writes
beside the input. Both create a distinct `OBSUnix-Recovered-*.mkv`, leaving
the original intact. GStreamer remuxes the available H.264 and AAC packets
without re-encoding and writes a new duration and seek index. Recovery needs
readable track headers, a video keyframe and audio. Missing footage cannot
be recreated. Allow space for a copy of the original plus the reserve.

## Verification

```sh
packaging/flatpak/dev.sh test --suite recording --suite ui --verbose
```

The test makes a three-second 320×180 red-to-green scene with a 440 Hz stereo
tone. Tests decode the recovered video and audio after truncation to 60% of
the file and after `SIGKILL` of a separate writer process before EOS. They
also cover invalid inputs, low-space thresholds with simulated free space,
distinct filenames, directory errors, slow disks, write failures and shutdown.

For desktop acceptance, open the installed Flatpak on niri and select a
screen using the share picker. Under **Save to**, choose **Browse…** and
select a folder outside the sandbox. Record a clip, stop, and play the file
from the selected folder. Repeat and verify that the first file remains.
Check that canceling **Browse…** retains the location. This requires the
desktop FileChooser portal with directory selection and a writable document
grant. Try **Recover…** with a previous recording and verify the new file
opens from the selected folder.
