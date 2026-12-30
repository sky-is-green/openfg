#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Remove the per-user OpenFG install (layer, CLI, scaler/tools and GUI).
# User config, saved games, profiles, themes and state are kept unless
# --purge is passed.
set -euo pipefail

usage() {
    cat <<'EOF'
usage: scripts/uninstall-local.sh [--purge]

Removes the per-user OpenFG binaries, Vulkan layer manifest, docs/licenses
and desktop GUI files from the prefix (OPENFG_PREFIX or ~/.local), including
CMake-installed GUI files, plus legacy XDG data installs. Running Vulkan
applications should be restarted to unload the layer.

  --purge   also remove ~/.config/openfg, the OpenFG state directory
            (benchmark files, support bundles, logs, status/control) and
            the runtime helper directory
  -h, --help
EOF
}

purge=0
for arg in "$@"; do
    case "$arg" in
        --purge) purge=1 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "error: unknown option '$arg'" >&2; usage >&2; exit 2 ;;
    esac
done

prefix="${OPENFG_PREFIX:-$HOME/.local}"
data_home="${XDG_DATA_HOME:-$HOME/.local/share}"
config_root="${XDG_CONFIG_HOME:-$HOME/.config}"
state_root="${XDG_STATE_HOME:-$HOME/.local/state}"
runtime_root="${XDG_RUNTIME_DIR:-}"

removed=0

remove_file() {
    if [ -e "$1" ] || [ -L "$1" ]; then
        rm -f -- "$1"
        echo "removed $1"
        removed=$((removed + 1))
    fi
}

remove_tree() {
    if [ -d "$1" ]; then
        rm -rf -- "$1"
        echo "removed $1"
        removed=$((removed + 1))
    fi
}

remove_empty_dir() {
    if [ -d "$1" ]; then
        rmdir -- "$1" 2>/dev/null && echo "removed empty $1" || true
    fi
}

for name in fg-lab scaler-gpu openfg-cli openfg-gpu-probe \
            openfg-gate-test openfg-scaler openfg-gui openfg-tray \
            openfg-osd openfg-cli-ui; do
    remove_file "$prefix/bin/$name"
done
remove_file "$prefix/lib/libopenfg-layer.so"
remove_file \
    "$prefix/share/vulkan/implicit_layer.d/VkLayer_OPENFG_frame_generation.json"
remove_empty_dir "$prefix/share/vulkan/implicit_layer.d"
remove_tree "$prefix/share/doc/openfg"
remove_tree "$prefix/share/licenses/openfg"

# CMake-installed GUI files, launchers, desktop entries and icon.
remove_tree "$prefix/share/openfg/gui"
remove_tree "$prefix/share/openfg/include"
remove_empty_dir "$prefix/share/openfg"
remove_file "$prefix/share/applications/openfg-gui.desktop"
remove_file "$prefix/share/applications/openfg-tray.desktop"
remove_empty_dir "$prefix/share/applications"
remove_file "$prefix/share/icons/hicolor/scalable/apps/openfg.svg"

# Legacy install-gui.sh paths under XDG_DATA_HOME (normally ~/.local/share).
for name in openfg-gui.py openfg-tray.py openfg-osd.py \
            openfg-cli-ui.py openfg_cli_plain.py openfg_tui.py \
            openfg_cli_common.py openfg_shared.py openfg_config.py \
            openfg_scaler.py openfg_games.py openfg_profiles.py \
            openfg_diagnostics.py openfg_steam.py openfg.svg \
            chevron-down.svg chevron-up.svg check.svg; do
    remove_file "$data_home/openfg/gui/$name"
done
remove_empty_dir "$data_home/openfg/gui"
remove_empty_dir "$data_home/openfg"
remove_file "$data_home/applications/openfg-gui.desktop"
remove_file "$data_home/applications/openfg-tray.desktop"
remove_file "$data_home/icons/hicolor/scalable/apps/openfg.svg"

if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$prefix/share/applications" >/dev/null 2>&1 || true
    update-desktop-database "$data_home/applications" >/dev/null 2>&1 || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q "$prefix/share/icons/hicolor" >/dev/null 2>&1 || true
    gtk-update-icon-cache -q "$data_home/icons/hicolor" >/dev/null 2>&1 || true
fi
for k in kbuildsycoca6 kbuildsycoca5; do
    if command -v "$k" >/dev/null 2>&1; then
        "$k" --noincremental >/dev/null 2>&1 && break || true
    fi
done

desktop_dir="$(xdg-user-dir DESKTOP 2>/dev/null || true)"
[ -n "${desktop_dir:-}" ] || desktop_dir="$HOME/Desktop"
shortcut="$desktop_dir/openfg-gui.desktop"
if [ -f "$shortcut" ] && grep -q "openfg" "$shortcut" 2>/dev/null; then
    remove_file "$shortcut"
fi

config_dir="$config_root/openfg"
state_dir="$state_root/openfg"
runtime_dir="${runtime_root:+$runtime_root/openfg}"

if [ "$purge" -eq 1 ]; then
    remove_tree "$config_dir"
    remove_tree "$state_dir"
    [ -n "$runtime_dir" ] && remove_tree "$runtime_dir"
else
    if [ -d "$config_dir" ] || [ -d "$state_dir" ]; then
        echo
        echo "Preserved user data (use --purge to remove):"
        [ -d "$config_dir" ] && echo "  config : $config_dir"
        [ -d "$state_dir" ] && echo "  state  : $state_dir"
    fi
fi

echo
if [ "$removed" -eq 0 ]; then
    echo "No OpenFG installation files were found under $prefix or $data_home."
else
    echo "Removed $removed OpenFG installation item(s)."
fi
echo "Restart running Vulkan applications to unload libopenfg-layer.so."
