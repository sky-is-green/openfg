# Arch/CachyOS package

The `PKGBUILD` builds the current git tree and installs the Vulkan layer,
`fg-lab`, `openfg-cli`, `openfg-gpu-probe`, `openfg-scaler`, GUI helpers and
launchers, desktop entries, icon and docs through CMake.

Runtime dependencies include the optional scaler libraries (`sdl3`,
`libpipewire`, `dbus`, `wayland`, `libx11`, `libxext`, `libdrm`) and Python;
`pyside6`, `python-dbus` and `python-gobject` are optional for the GUI and
portal hotkeys.

```sh
cd packaging
makepkg -si
```

For a per-user install without building a package, use
`scripts/install-local.sh` from the repository root.

`makepkg -f` builds the package without installing it. The package name is
`openfg-git`; a tagged release package should use `openfg`.

After installing, create a per-user config and enable it:

```sh
openfg-cli init
$EDITOR ~/.config/openfg/conf.toml
openfg-cli validate
openfg-gpu-probe
```

The GUI is optional (`pyside6`); the layer and CLI work without it. The
package installs the GUI files and desktop entries via CMake, so they do not
need to be listed manually in `package()`.

## Publishing to the AUR

The `openfg-git` name is currently free. Publishing needs the maintainer's
AUR account and an SSH key registered at <https://aur.archlinux.org>:

```sh
ssh-keygen -t ed25519 -f ~/.ssh/aur -C "your AUR email"
# add ~/.ssh/aur.pub at https://aur.archlinux.org/account/
git clone ssh://aur@aur.archlinux.org/openfg-git.git
cp PKGBUILD .SRCINFO openfg-git/
cd openfg-git
git add PKGBUILD .SRCINFO
git commit -m "Initial import"
git push
```

Check the `# Maintainer:` line in `PKGBUILD` first. Re-run
`makepkg --printsrcinfo > .SRCINFO` after every PKGBUILD change. The package
installs the layer, CLI, probe, fg-lab, GUI and docs from the current git
tree; it is not a tagged-release package.
