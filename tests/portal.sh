#!/usr/bin/env bash
# Usage: tests/portal.sh ./build/xplora [/usr/lib/xdg-desktop-portal]
# Needs Xvfb, xprop, the portal frontend, Python PyGObject and libXtst.
set -euo pipefail
bin=$(realpath "${1:?pass the built xplora executable}")
frontend=${2:-/usr/lib/xdg-desktop-portal}
if [[ ! -x "$frontend" && $# -lt 2 ]]; then frontend=/usr/libexec/xdg-desktop-portal; fi
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
export XDG_CONFIG_HOME="$root/config" XDG_DATA_HOME="$root/data" XDG_RUNTIME_DIR="$root/run"
export XDG_CURRENT_DESKTOP=XploraTest GDK_BACKEND=x11 GTK_A11Y=none
export XDG_DESKTOP_PORTAL_DIR="$root/portals"
mkdir -m 700 -p "$XDG_RUNTIME_DIR" \
  "$XDG_DATA_HOME/dbus-1/services" "$XDG_DESKTOP_PORTAL_DIR"
cp "$(dirname "$0")/../data/xplora.portal" "$XDG_DESKTOP_PORTAL_DIR/"
sed "s|@XPLORA_BIN@|$bin|" "$(dirname "$0")/../data/org.freedesktop.impl.portal.desktop.xplora.service.in" \
  > "$XDG_DATA_HOME/dbus-1/services/org.freedesktop.impl.portal.desktop.xplora.service"
printf '[preferred]\norg.freedesktop.impl.portal.FileChooser=xplora\n' \
  > "$XDG_DESKTOP_PORTAL_DIR/portals.conf"
export XP_TEST_ROOT="$root"
xvfb-run -a -s "-screen 0 1280x800x24" dbus-run-session -- bash -c '
  "$1" --replace --verbose > "$XP_TEST_ROOT/portal.log" 2>&1 &
  frontend_pid=$!
  trap '\''kill "$frontend_pid" 2>/dev/null || true'\'' EXIT
  python "$2" || { cat "$XP_TEST_ROOT/portal.log"; exit 1; }
' bash "$frontend" "$(dirname "$0")/portal.py"
