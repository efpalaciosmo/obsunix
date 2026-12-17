# OBSUnix

A small, native studio for recording and live streaming on Linux.

I wanted something like [MiduLive](https://github.com/midudev/midulive) on my own desktop: open one window, pick what to show, and go live. OBSUnix is my take on that for Wayland, written in C++23 with GStreamer and PipeWire.

It's young and changes often. I develop and use it on niri, so expect rough edges elsewhere.

## What it does

- Captures a screen or a single window, your camera, your microphone and desktop audio.
- Scenes you can switch while you're live, with layers and overlays you drag around on the preview.
- A horizontal (16:9) and a vertical (9:16) canvas, each with its own layout.
- Streams to several RTMP/RTMPS destinations at once: YouTube, Twitch, Facebook or your own server.
- Records to MKV, with or without streaming, and can recover a recording that was interrupted.
- Noise suppression for the microphone, running locally with [DeepFilterNet](https://github.com/Rikorose/DeepFilterNet).
- Twitch and YouTube chat inside the studio. You bring your own API credentials ([how to set them up](src/platform/accounts/README.md)).

## Requirements

- Linux with a Wayland session. There is no X11 support.
- PipeWire.
- `xdg-desktop-portal` with a backend that supports screen sharing.

niri is the only compositor I test on. GNOME, KDE and others might work; if you try one, I'd like to know how it went.

## Install

You need Flatpak. Then it's one command:

```sh
flatpak install --user https://efpalaciosmo.github.io/obsunix/obsunix.flatpakref
```

Open OBSUnix from your launcher or run `flatpak run org.obsunix.OBSUnix`. New versions arrive with `flatpak update`. To remove it, `flatpak uninstall --user org.obsunix.OBSUnix`.

The package is built for x86_64. If something doesn't work, `flatpak run org.obsunix.OBSUnix --backends` shows what the app can find on your system.

### From source

You'll need Flatpak Builder:

```sh
flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo
flatpak install --user flathub org.flatpak.Builder
```

Then:

```sh
git clone https://github.com/efpalaciosmo/obsunix.git
cd obsunix
packaging/flatpak/build.sh
```

This builds your checkout and installs it for your user, pulling the GNOME 51 runtime and SDK if you don't have them.

## Hacking on it

Everything builds and tests inside the Flatpak SDK, so you don't need to install compilers or libraries on your machine:

```sh
packaging/flatpak/dev.sh test            # build and run the tests
packaging/flatpak/dev.sh run --backends  # run your build
packaging/flatpak/dev.sh                 # shell inside the SDK
```

Where to read next:

- [Architecture and contracts](docs/contracts.md), for how the pieces fit together
- [Product spec](docs/product-spec.md), for how features are meant to behave
- [Flatpak notes](packaging/flatpak/README.md), for packaging and permissions

## Credits

Inspired by [MiduLive](https://github.com/midudev/midulive) by [@midudev](https://github.com/midudev). Thanks for building it in the open.

## License

[The Unlicense](LICENSE). It's public domain, do whatever you want with it. Third-party components keep their own licenses.
