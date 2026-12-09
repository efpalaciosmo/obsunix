# OBSUnix project instructions

Read [the agent handbook](docs/AGENTS.md) and [the work packet index](docs/work-packets.md) before implementing an assigned packet. Follow its file ownership, shared contract revision, and verification criteria.

Keep the core independent of the Wayland/EGL UI and local platform adapters. Coordinate changes to shared contracts and root build files with the integration owner. Use the [parallel CLI guide](docs/parallel-cli.md) when working alongside other agents.

## Build environment

Build, test, and run inside the Flatpak SDK (`org.gnome.Sdk//51`), the same one the package is built with: `packaging/flatpak/dev.sh test` (see [packaging/flatpak/README.md](packaging/flatpak/README.md)). It provides GStreamer with the H.264 and AAC encoders, PipeWire, Wayland, and EGL, so nothing is installed on the host and a result here is the result in the package. Only the final desktop checks (picker, window, devices) need a person at the desktop.
