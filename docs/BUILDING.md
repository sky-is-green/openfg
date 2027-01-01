# Build and install

The per-user installer stages files and replaces them with atomic renames, so
reinstalling while a Vulkan app is running does not overwrite the mapped
`libopenfg-layer.so` in place; running apps keep the old mapping until they
restart and new apps load the new build.

Requirements: C++20 compiler, CMake 3.20+, Ninja, `glslc` (shaderc),
`glslangValidator` (glslang), Vulkan headers (vendored) and Python 3 for
shader embedding. The scaler's optional dependencies are SDL3 (window
presenter), `libpipewire-0.3` + `dbus-1` (capture), `wayland-client`
(mouse click-through) and `ncnn` (optional neural validation backend); a build
without them is headless/test-pattern only. The native `.ofg` neural path
needs only Vulkan; ncnn is required only for `.param` models.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"

# per-user, no root; builds, installs and runs the basic checks
scripts/install-local.sh
# skip GUI files/desktop entries:
scripts/install-local.sh --no-gui
# custom prefix or build directory:
scripts/install-local.sh --prefix "$HOME/.local" --build-dir build

# remove the per-user install (keeps config/state; --purge removes them too)
scripts/uninstall-local.sh
# scripts/uninstall-local.sh --purge

# or system-wide
sudo cmake --install build --prefix /usr/local
```

The build produces:

- `libopenfg-layer.so` and the implicit-layer manifest
- `openfg-cli`, `openfg-gpu-probe`, `fg-lab`, `fg-cross-lab`, `scaler-gpu`
- `openfg-scaler` (headless without SDL3/PipeWire; full capture/present with
  them)
- optional `openfg-gui`, `openfg-tray` and `openfg-osd` (PySide6; global
  shortcuts also use `python-dbus` and `python-gobject` when available)

Arch/CachyOS users can build `packaging/PKGBUILD` with `makepkg -si`; the
package installs the layer, tools, scaler, GUI helpers and desktop entries via
CMake. AUR and Flatpak packages are not published yet.
