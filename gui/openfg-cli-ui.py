#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""OpenFG CLI UI launcher.

Uses the full-screen mouse-clickable terminal UI on an interactive terminal
and falls back to a line-oriented menu when piped or with --plain.
"""

import sys

import openfg_cli_common

USAGE = """usage: openfg-cli ui [--plain] [--no-clear]

Open the interactive terminal control panel for OpenFG. On a terminal it runs
a full-screen, mouse-clickable UI with tabs, panels and a live dashboard; it
edits the same conf.toml, profiles, games, themes and live control file as
openfg Control, and its top bar / menu can switch back to the GUI.

  --plain     use the line-oriented menu instead of the full-screen UI
  --no-clear  do not clear the terminal between line-menu screens
  --version   print the CLI UI version
  --help      show this help
"""


def main(argv=None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    if "-h" in args or "--help" in args:
        print(USAGE, end="")
        return 0
    if "--version" in args:
        print(f"openfg-cli-ui {openfg_cli_common.APP_VERSION}")
        return 0
    interactive = sys.stdin.isatty() and sys.stdout.isatty()
    use_plain = "--plain" in args or not interactive
    if use_plain:
        import openfg_cli_plain
        return openfg_cli_plain.main(args)
    import openfg_tui
    return openfg_tui.main(args)


if __name__ == "__main__":
    sys.exit(main())
