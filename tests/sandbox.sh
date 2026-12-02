#!/bin/bash
# Run a command inside an isolated box: no network, empty home, read-only /usr,
# private D-Bus and a nested virtual KWin (nothing shows on the real screen).
# usage: tests/sandbox.sh [-w WxH] 'shell command run inside the box'
#   env FX_HOMESEED=dir copies dir into the fake home first
#   env FX_OUTPUTS=2 gives the nested KWin two screens side by side
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
W=1600; H=1000
if [ "${1:-}" = "-w" ]; then W="${2%x*}"; H="${2#*x}"; shift 2; fi
OUT="${FX_OUT:-/tmp/xplora-test}"
mkdir -p "$OUT"
FX_XWL=""; [ -n "${FX_X11:-}" ] && FX_XWL=--xwayland
INNER=$(cat <<IN
set -e
export XDG_RUNTIME_DIR=/run/user/$(id -u) XDG_SESSION_TYPE=wayland XDG_CURRENT_DESKTOP=KDE
export KWIN_SCREENSHOT_NO_PERMISSION_CHECKS=1
mkdir -p \$XDG_RUNTIME_DIR && chmod 700 \$XDG_RUNTIME_DIR
mkdir -p \$HOME/.config; mkdir -p /tmp/.X11-unix && chmod 1777 /tmp/.X11-unix
[ -d /seed ] && cp -a /seed/. \$HOME/ || true
kwin_wayland --virtual $FX_XWL ${FX_OUTPUTS:+--output-count $FX_OUTPUTS} --no-lockscreen --no-global-shortcuts --socket wayland-xp --width $W --height $H >/out/kwin.log 2>&1 &
for i in \$(seq 100); do [ -S \$XDG_RUNTIME_DIR/wayland-xp ] && break; sleep 0.05; done
export WAYLAND_DISPLAY=wayland-xp QT_QPA_PLATFORM=wayland GDK_BACKEND=wayland GDK_DEBUG=no-portals GTK_A11Y=none
unset DISPLAY
if [ -n "${FX_X11:-}" ]; then
  for i in \$(seq 100); do ls /tmp/.X11-unix/X* >/dev/null 2>&1 && break; sleep 0.1; done
  export DISPLAY=:\$(ls /tmp/.X11-unix | head -1 | tr -dc 0-9) GDK_BACKEND=x11 XDG_SESSION_TYPE=x11
fi
cd /proj
$*
IN
)
SEED=()
GPU=()
if [ "${FX_GPU:-1}" = 1 ]; then for d in /dev/dri /dev/nvidia*; do [ -e "$d" ] && GPU+=(--dev-bind "$d" "$d"); done; fi
[ -n "${FX_HOMESEED:-}" ] && SEED=(--ro-bind "$FX_HOMESEED" /seed)
# FX_USER: pretend to be another user (README screenshots without the real name)
if [ -n "${FX_USER:-}" ]; then
  PW="$OUT/.passwd"; { grep -v "^$(id -un):" /etc/passwd; echo "$FX_USER:x:$(id -u):$(id -g):$FX_USER:${FX_HOME:-/home/$FX_USER}:/bin/bash"; } > "$PW"
  SEED+=(--ro-bind "$PW" /etc/passwd)
fi
exec nice -n 19 bwrap --unshare-all --die-with-parent --new-session \
  --ro-bind /usr /usr --symlink usr/lib /lib --symlink usr/lib /lib64 \
  --symlink usr/bin /bin --symlink usr/bin /sbin --ro-bind /etc /etc \
  --ro-bind-try /var/cache/fontconfig /var/cache/fontconfig \
  --proc /proc --dev /dev --ro-bind /sys /sys \
  --perms 1777 --tmpfs /tmp --perms 1777 --tmpfs /dev/shm \
  --tmpfs /run --tmpfs "${FX_HOME:-$HOME}" --setenv HOME "${FX_HOME:-$HOME}" --setenv USER "${FX_USER:-$USER}" \
  --bind "$ROOT" /proj --bind "$OUT" /out "${SEED[@]}" "${GPU[@]}" \
  dbus-run-session -- bash -c "$INNER"
