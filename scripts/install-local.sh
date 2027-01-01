#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build and install openfg into a per-user prefix (~/.local by default).
set -euo pipefail

usage() {
    cat <<'EOF'
usage: scripts/install-local.sh [options]

Builds openfg from this checkout and installs the layer, CLI, probe, scaler,
docs and (when enabled) the Python GUI helpers into a per-user prefix.

Options:
  --prefix DIR       install prefix (default: $OPENFG_PREFIX or ~/.local)
  --build-dir DIR    CMake build directory (default: $OPENFG_BUILD_DIR or ./build)
  --no-gui           do not install GUI files, launchers or desktop entries
  --dev              symlink the installed GUI helpers to this checkout
  --no-probe         skip the post-install openfg-gpu-probe smoke check
  -h, --help         show this help

Environment:
  OPENFG_PREFIX      default install prefix
  OPENFG_BUILD_DIR   default build directory
  OPENFG_CONFIG      config file used for the post-install check/init
EOF
}

repo="$(cd "$(dirname "$0")/.." && pwd)"
prefix="${OPENFG_PREFIX:-$HOME/.local}"
build="${OPENFG_BUILD_DIR:-$repo/build}"
install_gui=1
dev=0
run_probe=1

while [ "$#" -gt 0 ]; do
    case "$1" in
        --prefix)
            [ "$#" -ge 2 ] || { echo "error: --prefix needs a value" >&2; exit 2; }
            prefix="$2"
            shift 2
            ;;
        --prefix=*)
            prefix="${1#*=}"
            shift
            ;;
        --build-dir)
            [ "$#" -ge 2 ] || { echo "error: --build-dir needs a value" >&2; exit 2; }
            build="$2"
            shift 2
            ;;
        --build-dir=*)
            build="${1#*=}"
            shift
            ;;
        --no-gui)
            install_gui=0
            shift
            ;;
        --dev)
            dev=1
            shift
            ;;
        --no-probe)
            run_probe=0
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "error: unknown option '$1'" >&2
            usage >&2
            exit 2
            ;;
    esac
done

case "$prefix" in
    /*) ;;
    *)
        echo "error: --prefix must be an absolute path (got '$prefix')" >&2
        exit 2
        ;;
esac
if [ "$dev" -eq 1 ] && [ "$install_gui" -eq 0 ]; then
    echo "error: --dev cannot be combined with --no-gui" >&2
    exit 2
fi
if [ "$dev" -eq 1 ] && [ "$prefix" != "$HOME/.local" ]; then
    echo "error: --dev requires the default ~/.local prefix" >&2
    exit 2
fi

dependency_hint() {
    local os_id="unknown"
    if [ -r /etc/os-release ]; then
        # shellcheck disable=SC1091
        os_id="$(. /etc/os-release; printf '%s %s' "${ID:-}" "${ID_LIKE:-}")"
    fi
    case " ${os_id,,} " in
        *" arch "*|*" cachyos "*|*" manjaro "*|*" endeavouros "*)
            cat <<'EOF'
  Arch/CachyOS: sudo pacman -S --needed base-devel cmake ninja shaderc glslang python pkgconf \
      sdl3 libpipewire dbus wayland libx11 libxext libdrm \
      pyside6 python-dbus python-gobject
EOF
            ;;
        *" debian "*|*" ubuntu "*|*" linuxmint "*)
            cat <<'EOF'
  Debian/Ubuntu: sudo apt install build-essential cmake ninja-build glslc glslang-tools \
      python3 pkg-config libsdl3-dev libpipewire-0.3-dev libdbus-1-dev \
      libwayland-dev libx11-dev libxext-dev libdrm-dev \
      python3-pyside6.qtwidgets python3-dbus python3-gi
EOF
            ;;
        *" fedora "*|*" rhel "*|*" centos "*)
            cat <<'EOF'
  Fedora: sudo dnf install gcc-c++ cmake ninja-build shaderc glslang python3 pkgconf-pkg-config \
      SDL3-devel pipewire-devel dbus-devel wayland-devel \
      libX11-devel libXext-devel libdrm-devel \
      python3-pyside6 python3-dbus python3-gobject
EOF
            ;;
        *" opensuse "*|*" suse "*)
            cat <<'EOF'
  openSUSE: sudo zypper install gcc-c++ cmake ninja shaderc glslang python3 pkg-config \
      SDL3-devel libpipewire-0_3-devel dbus-1-devel wayland-devel \
      libX11-devel libXext-devel libdrm-devel \
      python3-PySide6 python3-dbus-python python3-gobject
EOF
            ;;
        *)
            cat <<'EOF'
  Install a C++20 compiler, CMake >= 3.20, Ninja, shaderc/glslc, glslang,
  Python 3 and pkg-config. Optional packages: SDL3, PipeWire + D-Bus,
  wayland-client, X11/xext, libdrm, PySide6, python-dbus, python-gobject.
EOF
            ;;
    esac
}

have_command() {
    command -v "$1" >/dev/null 2>&1
}

missing=()
have_command cmake || missing+=("cmake")
have_command ninja || missing+=("ninja")
have_command python3 || missing+=("python3")
have_command glslc || missing+=("glslc (shaderc)")
if ! have_command glslangValidator && ! have_command glslang; then
    missing+=("glslangValidator/glslang")
fi
if ! have_command c++ && ! have_command g++ && ! have_command clang++; then
    missing+=("C++ compiler")
fi
if [ "${#missing[@]}" -gt 0 ]; then
    echo "error: missing build dependencies: ${missing[*]}" >&2
    echo "Install them, for example:" >&2
    dependency_hint >&2
    exit 1
fi

pkg_has() {
    have_command pkg-config && pkg-config --exists "$@"
}

sdl3=0; pkg_has sdl3 && sdl3=1
pipewire=0; pkg_has libpipewire-0.3 dbus-1 && pipewire=1
wayland=0; pkg_has wayland-client && wayland=1
x11=0; pkg_has x11 xext && x11=1
libdrm=0; pkg_has libdrm && libdrm=1
ncnn=0; pkg_has ncnn && ncnn=1
pyside6=0; python3 -c 'import PySide6' >/dev/null 2>&1 && pyside6=1
hotkeys=0; python3 -c 'import dbus, dbus.mainloop.glib; from gi.repository import GLib' >/dev/null 2>&1 && hotkeys=1

feature_line() {
    if [ "$2" -eq 1 ]; then
        printf '  [yes] %s\n' "$1"
    else
        printf '  [no ] %s\n' "$1"
    fi
}

echo "Optional features detected:"
feature_line "SDL3 presenter (openfg-scaler window/fullscreen)" "$sdl3"
feature_line "PipeWire capture (openfg-scaler --source pipewire)" "$pipewire"
feature_line "Wayland click-through" "$wayland"
feature_line "X11 click-through" "$x11"
feature_line "DRM syncobj explicit sync" "$libdrm"
feature_line "ncnn validation backend" "$ncnn"
feature_line "GUI/tray/OSD (PySide6)" "$pyside6"
feature_line "Global hotkeys (python-dbus + python-gobject)" "$hotkeys"

if [ "$dev" -eq 1 ] && [ "$pyside6" -eq 0 ]; then
    echo "error: --dev needs PySide6 for the GUI helpers" >&2
    dependency_hint >&2
    exit 1
fi
if [ "$install_gui" -eq 1 ] && [ "$pyside6" -eq 0 ]; then
    echo "note: GUI files will be installed, but PySide6 is needed to run"
    echo "      openfg-gui/openfg-tray/openfg-osd. The CLI/TUI still work."
fi

gui_cmake=ON
[ "$install_gui" -eq 1 ] || gui_cmake=OFF

echo
echo "Configuring $repo -> $build"
cmake -S "$repo" -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DOPENFG_INSTALL_GUI="$gui_cmake"

echo "Building openfg"
cmake --build "$build" -j"$(nproc)"

echo "Installing to $prefix"
# Stage the install and replace each destination file with an atomic rename.
# Overwriting libopenfg-layer.so in place while a process has it mapped (for
# example a running desktop app that uses Vulkan) corrupts its pages and
# crashes that process; rename keeps the old inode alive until it exits.
stage="$(mktemp -d "${TMPDIR:-/tmp}/openfg-install.XXXXXX")"
trap 'rm -rf -- "$stage"' EXIT
DESTDIR="$stage" cmake --install "$build" --prefix "$prefix" >/dev/null
staged_root="$stage$prefix"
if [ "$prefix" = "/" ]; then
    staged_root="$stage"
fi
if [ -d "$staged_root" ]; then
    while IFS= read -r -d '' rel; do
        rel="${rel#./}"
        src="$staged_root/$rel"
        dst="$prefix/$rel"
        mkdir -p "$(dirname "$dst")"
        tmp="$(dirname "$dst")/.$(basename "$dst").openfg-tmp.$$"
        rm -f -- "$tmp"
        cp -a -- "$src" "$tmp"
        mv -f -- "$tmp" "$dst"
    done < <(cd "$staged_root" && find . \( -type f -o -type l \) -print0)
fi
rm -rf -- "$stage"
trap - EXIT

if [ "$dev" -eq 1 ]; then
    "$repo/scripts/install-gui.sh" --dev
fi

config="${OPENFG_CONFIG:-${XDG_CONFIG_HOME:-$HOME/.config}/openfg/conf.toml}"
if [ ! -f "$config" ]; then
    "$prefix/bin/openfg-cli" init
fi
if ! "$prefix/bin/openfg-cli" validate; then
    echo "warning: openfg-cli validate reported an error; run '$prefix/bin/openfg-cli validate' for details" >&2
fi

if [ "$run_probe" -eq 1 ] && [ -x "$prefix/bin/openfg-gpu-probe" ]; then
    echo
    echo "Checking Vulkan support with openfg-gpu-probe"
    if ! "$prefix/bin/openfg-gpu-probe"; then
        echo "warning: openfg-gpu-probe reported a problem; check your Vulkan driver/setup" >&2
    fi
fi

if [ "$install_gui" -eq 1 ] && [ "$dev" -eq 0 ] && [ "$pyside6" -eq 1 ]; then
    desktop_dir="$(xdg-user-dir DESKTOP 2>/dev/null || true)"
    [ -n "${desktop_dir:-}" ] || desktop_dir="$HOME/Desktop"
    desktop_entry="$prefix/share/applications/openfg-gui.desktop"
    if [ -d "$desktop_dir" ] && [ -f "$desktop_entry" ]; then
        shortcut="$desktop_dir/openfg-gui.desktop"
        if [ ! -e "$shortcut" ] || [ -w "$shortcut" ]; then
            sed "s|^Exec=openfg-gui|Exec=$prefix/bin/openfg-gui|" \
                "$desktop_entry" > "$shortcut"
            chmod 0755 "$shortcut"
            echo "Installed desktop shortcut: $shortcut"
        fi
    fi
fi

echo
echo "Installed openfg under $prefix:"
echo "  layer    : $prefix/lib/libopenfg-layer.so"
echo "  manifest : $prefix/share/vulkan/implicit_layer.d/VkLayer_OPENFG_frame_generation.json"
echo "  cli      : $prefix/bin/openfg-cli"
echo "  probe    : $prefix/bin/openfg-gpu-probe"
echo "  scaler   : $prefix/bin/openfg-scaler"
if [ "$install_gui" -eq 1 ]; then
    echo "  gui      : $prefix/bin/openfg-gui"
    echo "  tray     : $prefix/bin/openfg-tray"
    echo "  osd      : $prefix/bin/openfg-osd"
    echo "  cli ui   : $prefix/bin/openfg-cli-ui"
    echo "  desktop  : $prefix/share/applications/openfg-gui.desktop"
else
    echo "  gui      : skipped (--no-gui)"
fi
echo "  config   : $config"
echo
if [ "$sdl3" -eq 0 ] || [ "$pipewire" -eq 0 ]; then
    echo "Note: openfg-scaler was built without some capture/present support;"
    echo "      see the optional-feature list above and reinstall after adding"
    echo "      the missing development packages."
    echo
fi
if [ "$install_gui" -eq 1 ] && [ "$pyside6" -eq 0 ]; then
    echo "To enable Control/tray/OSD, install PySide6 and rerun this installer."
    echo
fi
case ":$PATH:" in
    *":$prefix/bin:"*) ;;
    *)
        echo "Note: $prefix/bin is not in PATH; add it to use the launchers and"
        echo "      desktop entries by name, or run them with their full path."
        echo
        ;;
esac
echo "Next steps:"
echo "  $prefix/bin/openfg-cli show"
if [ "$install_gui" -eq 1 ]; then
    echo "  $prefix/bin/openfg-gui        # needs PySide6"
fi
echo "  $prefix/bin/openfg-cli ui     # terminal UI, no PySide6 needed"
echo "  DISABLE_OPENFG=1 <game>       # bypass the layer for one process"
echo "  $repo/scripts/uninstall-local.sh"
echo
echo "The layer is loaded by every Vulkan application; the config decides"
echo "whether it is active."
