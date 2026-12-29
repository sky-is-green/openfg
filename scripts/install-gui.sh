#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Install the openfg control panel for the current user.
set -euo pipefail

dev=0
case "${1:-}" in
    "") ;;
    --dev|--symlink) dev=1 ;;
    *) echo "usage: $0 [--dev]" >&2; exit 2 ;;
esac

repo="$(cd "$(dirname "$0")/.." && pwd)"
datadir="${XDG_DATA_HOME:-$HOME/.local/share}"
appdir="$datadir/openfg/gui"
bindir="$HOME/.local/bin"
icondir="$datadir/icons/hicolor/scalable/apps"
appl="$datadir/applications"

if ! python3 -c 'import PySide6' >/dev/null 2>&1; then
    echo "error: PySide6 is required (CachyOS: sudo pacman -S pyside6)" >&2
    exit 1
fi

if ! python3 -c 'import dbus, dbus.mainloop.glib; from gi.repository import GLib' >/dev/null 2>&1; then
    echo "note: python-dbus and python-gobject are optional; install them to enable global hotkeys through the desktop portal." >&2
fi

mkdir -p "$appdir" "$bindir" "$icondir" "$appl"
if [ "$dev" -eq 1 ]; then
    ln -sfn "$repo/gui/openfg-gui.py" "$appdir/openfg-gui.py"
    ln -sfn "$repo/gui/openfg-tray.py" "$appdir/openfg-tray.py"
    ln -sfn "$repo/gui/openfg-osd.py" "$appdir/openfg-osd.py"
    ln -sfn "$repo/gui/openfg-cli-ui.py" "$appdir/openfg-cli-ui.py"
    ln -sfn "$repo/gui/openfg_cli_plain.py" "$appdir/openfg_cli_plain.py"
    ln -sfn "$repo/gui/openfg_tui.py" "$appdir/openfg_tui.py"
    ln -sfn "$repo/gui/openfg_cli_common.py" "$appdir/openfg_cli_common.py"
    ln -sfn "$repo/gui/openfg_config.py" "$appdir/openfg_config.py"
    ln -sfn "$repo/gui/openfg_scaler.py" "$appdir/openfg_scaler.py"
    ln -sfn "$repo/gui/openfg_shared.py" "$appdir/openfg_shared.py"
    ln -sfn "$repo/gui/openfg_games.py" "$appdir/openfg_games.py"
    ln -sfn "$repo/gui/openfg_profiles.py" "$appdir/openfg_profiles.py"
    ln -sfn "$repo/gui/openfg_diagnostics.py" "$appdir/openfg_diagnostics.py"
    ln -sfn "$repo/gui/openfg_steam.py" "$appdir/openfg_steam.py"
else
    install -m 0755 "$repo/gui/openfg-gui.py" "$appdir/openfg-gui.py"
    install -m 0755 "$repo/gui/openfg-tray.py" "$appdir/openfg-tray.py"
    install -m 0755 "$repo/gui/openfg-osd.py" "$appdir/openfg-osd.py"
    install -m 0755 "$repo/gui/openfg-cli-ui.py" "$appdir/openfg-cli-ui.py"
    install -m 0644 "$repo/gui/openfg_cli_plain.py" "$appdir/openfg_cli_plain.py"
    install -m 0644 "$repo/gui/openfg_tui.py" "$appdir/openfg_tui.py"
    install -m 0644 "$repo/gui/openfg_cli_common.py" "$appdir/openfg_cli_common.py"
    install -m 0644 "$repo/gui/openfg_config.py" "$appdir/openfg_config.py"
    install -m 0644 "$repo/gui/openfg_scaler.py" "$appdir/openfg_scaler.py"
    install -m 0644 "$repo/gui/openfg_shared.py" "$appdir/openfg_shared.py"
    install -m 0644 "$repo/gui/openfg_games.py" "$appdir/openfg_games.py"
    install -m 0644 "$repo/gui/openfg_profiles.py" "$appdir/openfg_profiles.py"
    install -m 0644 "$repo/gui/openfg_diagnostics.py" "$appdir/openfg_diagnostics.py"
    install -m 0644 "$repo/gui/openfg_steam.py" "$appdir/openfg_steam.py"
fi
install -m 0644 "$repo/gui/openfg.svg" "$icondir/openfg.svg"
install -m 0644 "$repo/gui/openfg.svg" "$appdir/openfg.svg"
install -m 0644 "$repo/gui/chevron-down.svg" "$appdir/chevron-down.svg"
install -m 0644 "$repo/gui/chevron-up.svg" "$appdir/chevron-up.svg"
install -m 0644 "$repo/gui/check.svg" "$appdir/check.svg"

cat > "$bindir/openfg-gui" <<EOF
#!/usr/bin/env bash
exec python3 "$appdir/openfg-gui.py" "\$@"
EOF
chmod 0755 "$bindir/openfg-gui"

cat > "$bindir/openfg-tray" <<EOF
#!/usr/bin/env bash
exec python3 "$appdir/openfg-tray.py" "\$@"
EOF
chmod 0755 "$bindir/openfg-tray"

cat > "$bindir/openfg-osd" <<EOF
#!/usr/bin/env bash
exec python3 "$appdir/openfg-osd.py" "\$@"
EOF
chmod 0755 "$bindir/openfg-osd"

cat > "$bindir/openfg-cli-ui" <<EOF
#!/usr/bin/env bash
exec python3 "$appdir/openfg-cli-ui.py" "\$@"
EOF
chmod 0755 "$bindir/openfg-cli-ui"

cat > "$appl/openfg-gui.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=openfg Control
GenericName=Frame Generation Control
Comment=Configure openfg frame generation (GPU, multiplier, processes)
Exec=python3 $appdir/openfg-gui.py
Icon=openfg
Terminal=false
Categories=Settings;
Keywords=openfg;frame;generation;gpu;vulkan;
StartupNotify=true
StartupWMClass=openfg-gui
EOF

cat > "$appl/openfg-tray.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=openfg Status
GenericName=Frame Generation Status
Comment=Show whether openfg frame generation is active
Exec=python3 $appdir/openfg-tray.py
Icon=openfg
Terminal=false
Categories=Utility;
Keywords=openfg;frame;generation;status;tray;
StartupNotify=false
EOF

command -v update-desktop-database >/dev/null && update-desktop-database "$appl" 2>/dev/null || true
command -v gtk-update-icon-cache >/dev/null && gtk-update-icon-cache -q "$datadir/icons/hicolor" 2>/dev/null || true
for k in kbuildsycoca6 kbuildsycoca5; do
    command -v "$k" >/dev/null && "$k" --noincremental >/dev/null 2>&1 && break
done

desktop_dir="$(xdg-user-dir DESKTOP 2>/dev/null || true)"
[ -n "${desktop_dir:-}" ] || desktop_dir="$HOME/Desktop"
if [ -d "$desktop_dir" ]; then
    install -m 0755 "$appl/openfg-gui.desktop" "$desktop_dir/openfg-gui.desktop"
    echo "Installed desktop shortcut: $desktop_dir/openfg-gui.desktop"
fi

echo
echo "Installed GUI:"
echo "  launcher : $bindir/openfg-gui"
echo "  tray     : $bindir/openfg-tray"
echo "  osd      : $bindir/openfg-osd"
echo "  cli ui   : $bindir/openfg-cli-ui"
echo "  desktop  : $appl/openfg-gui.desktop"
echo "  status   : $appl/openfg-tray.desktop"
echo "  icon     : $icondir/openfg.svg"
if [ "$dev" -eq 1 ]; then
    echo "  mode     : dev symlink -> $repo/gui/openfg-gui.py"
    echo "             edits apply on the next launch"
fi
echo
echo "Run 'openfg-gui' or find \"openfg Control\" in the application menu."
