#!/bin/bash
# Installs each package from dist/ in a clean container of its distro, starts
# Xplora on a virtual X server (Xvfb) and checks over D-Bus that it really runs
# (window, folder listing, Windows icons, Selawik font). Needs podman, no root.
#   tests/packages.sh [arch fedora debian ubuntu24 ubuntu26 appimage]
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
DIST="$TOP/dist"
CHECK='
set -e
export XDG_RUNTIME_DIR=/tmp/rt; mkdir -p -m700 $XDG_RUNTIME_DIR
useradd -m tester 2>/dev/null || true
mkdir -p /home/tester/Documents && echo hi > /home/tester/Documents/a.txt && chown -R tester /home/tester
cat > /tmp/run.sh <<"IN"
export HOME=/home/tester
Xvfb :9 -screen 0 1280x800x24 >/dev/null 2>&1 & sleep 1
export DISPLAY=:9 GDK_BACKEND=x11 GTK_A11Y=none
$XP > /tmp/xp.log 2>&1 &
for i in $(seq 100); do gdbus introspect --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 >/dev/null 2>&1 && break; sleep 0.1; done
sleep 1
gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate go "[<\"file:///home/tester/Documents\">]" "{}" >/dev/null
sleep 1
gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate test-dump "[<false>]" "{}" >/dev/null
sleep 0.5
grep XPDUMP /tmp/xp.log | tail -1
echo "RSS_KB $(awk "/^VmRSS/{print \$2}" /proc/$(pgrep -n xplora)/status 2>/dev/null)"
grep -E "CRITICAL|error while loading|Gtk-WARNING" /tmp/xp.log | head -5
IN
chmod +x /tmp/run.sh; chown tester /tmp/run.sh
mkdir -p -m700 /tmp/rt-tester; chown tester /tmp/rt-tester
su tester -c "XDG_RUNTIME_DIR=/tmp/rt-tester GDK_DEBUG=no-portals XP=\"$XP\" dbus-run-session -- sh /tmp/run.sh"
'
run() { # name image install-commands XP
  local name=$1 image=$2 inst=$3 xp=$4
  local out; out=$(podman run --rm -v "$DIST:/dist:ro,Z" -e XP="$xp" "$image" bash -c "$inst >/tmp/inst.log 2>&1 || { tail -20 /tmp/inst.log; exit 1; }; $CHECK" 2>&1)
  if echo "$out" | grep -q "XPDUMP.*cur=file:///home/tester/Documents .*items=1 .*font=Selawik icons=Xplora-Windows"; then
    echo "PASS $name  $(echo "$out" | grep -o 'svg=[0-9] gdk=[^ ]*') $(echo "$out" | grep RSS_KB)"
  else
    echo "FAIL $name"; echo "$out" | tail -15; FAILS=$((FAILS+1))
  fi
  echo "$out" | grep -E "CRITICAL|error while|Gtk-WARNING" | sed "s/^/  [$name] /" || true
}
FAILS=0
want=("$@"); [ ${#want[@]} -gt 0 ] || want=(arch fedora debian ubuntu24 ubuntu26 appimage)
for w in "${want[@]}"; do case $w in
  arch) run arch docker.io/archlinux/archlinux:base \
    'pacman -Sy --noconfirm --needed xorg-server-xvfb dbus >/dev/null && pacman -U --noconfirm /dist/xplora-*.pkg.tar.zst' xplora ;;
  fedora) run fedora44 registry.fedoraproject.org/fedora:44 \
    'dnf -y -q install xorg-x11-server-Xvfb dbus-daemon procps-ng util-linux shadow-utils /dist/xplora-*.x86_64.rpm' xplora ;;
  debian) run debian13 docker.io/library/debian:trixie \
    'apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq xvfb dbus-daemon procps libglib2.0-bin /dist/xplora_*_amd64.deb' xplora ;;
  ubuntu24) run ubuntu24.04 docker.io/library/ubuntu:24.04 \
    'apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq xvfb dbus-daemon procps libglib2.0-bin /dist/xplora_*_amd64.deb' xplora ;;
  ubuntu26) run ubuntu26.04 docker.io/library/ubuntu:26.04 \
    'apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq xvfb dbus-daemon procps libglib2.0-bin /dist/xplora_*_amd64.deb' xplora ;;
  appimage) # a system with no GTK at all: only the X server, D-Bus, fonts and the MIME database every desktop has
    run appimage-debian13-noGTK docker.io/library/debian:trixie \
    'apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends xvfb dbus-daemon dbus-bin procps libglib2.0-bin fontconfig fonts-dejavu-core libwayland-client0 libharfbuzz0b libfribidi0 libegl1 libgl1 shared-mime-info && ! ldconfig -p | grep -q libgtk-4 && cp /dist/Xplora-*.AppImage /tmp/x.AppImage && chmod 755 /tmp/x.AppImage' \
    'env APPIMAGE_EXTRACT_AND_RUN=1 /tmp/x.AppImage' ;;
esac; done
echo "RESULT failed=$FAILS"; exit $((FAILS > 0))
