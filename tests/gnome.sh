#!/bin/bash
# Real GNOME Shell (headless) in a Fedora 44 container booted with systemd (GNOME
# needs logind), with the .rpm installed. Runs Xplora on Wayland and on X11
# (Xwayland), sets a desktop background, and saves screenshots to /tmp/xplora-test/gnome-*.png.
# The temporary image and container are removed at the end.
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
OUT=/tmp/xplora-test; mkdir -p "$OUT"
IMG=localhost/xplora-gnome-test; CT=xplora-gnome-test
cleanup() { podman rm -f $CT >/dev/null 2>&1; podman rmi -f $IMG >/dev/null 2>&1; }
trap cleanup EXIT
cleanup
podman run --name $CT-build -v "$TOP/dist:/dist:ro,Z" registry.fedoraproject.org/fedora:44 bash -c '
dnf -y -q install systemd gnome-shell xorg-x11-server-Xwayland dbus-daemon procps-ng shadow-utils util-linux /dist/xplora-*.x86_64.rpm >/tmp/dnf.log 2>&1 || { tail /tmp/dnf.log; exit 1; }
useradd -m tester; mkdir -p /home/tester/Documents; echo hello > /home/tester/Documents/notes.txt; cp "$(find /usr/share -name "*.png" -size +2k | head -1)" /home/tester/Documents/pic.png; chown -R tester /home/tester
dnf clean all >/dev/null' || exit 1
podman commit -q $CT-build $IMG >/dev/null; podman rm $CT-build >/dev/null
podman run -d --name $CT --systemd=always -v "$OUT:/out:Z" $IMG /sbin/init >/dev/null
sleep 4
podman exec $CT bash -c 'rpm -q xplora gnome-shell gtk4; loginctl enable-linger tester; systemctl start user@$(id -u tester).service; sleep 2; ls -ld /run/user/$(id -u tester)'
cat > /tmp/xplora-gnome-in.sh <<"IN"
export XDG_RUNTIME_DIR=/run/user/$(id -u) XDG_CURRENT_DESKTOP=GNOME XDG_SESSION_TYPE=wayland GTK_A11Y=none
export DBUS_SESSION_BUS_ADDRESS=unix:path=$XDG_RUNTIME_DIR/bus
gsettings set org.gnome.shell welcome-dialog-last-shown-version "999"
gnome-shell --headless --wayland --virtual-monitor 1400x860 --unsafe-mode > /tmp/shell.log 2>&1 &
for i in $(seq 150); do [ -S $XDG_RUNTIME_DIR/wayland-0 ] && break; sleep 0.2; done
sleep 4
gdbus call --session --dest org.gnome.Shell --object-path /org/gnome/Shell --method org.gnome.Shell.Eval "Main.overview.hide()" >/dev/null
sleep 1
shot() { gdbus call --session --dest org.gnome.Shell.Screenshot --object-path /org/gnome/Shell/Screenshot --method org.gnome.Shell.Screenshot.Screenshot false false "/tmp/$1.png" >/dev/null && echo "shot $1"; }
act() { gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate "$1" "[$2]" "{}" >/dev/null; }
run() { # backend theme
  printf "[theme]\ntheme=%s\n" $2 > ~/.config/xplora/settings.ini
  if [ $1 = x11 ]; then
    export DISPLAY=$(systemctl --user show-environment | sed -n "s/^DISPLAY=//p")
    export XAUTHORITY=$(systemctl --user show-environment | sed -n "s/^XAUTHORITY=//p")
    [ -n "$DISPLAY" ] || export DISPLAY=$(ls /tmp/.X11-unix 2>/dev/null | sed -n 1p | sed s/X/:/)
    echo "DISPLAY=$DISPLAY XAUTHORITY=$XAUTHORITY"
  fi
  WAYLAND_DISPLAY=wayland-0 GDK_BACKEND=$1 GDK_DEBUG=no-portals xplora > /tmp/xp-$1.log 2>&1 &
  for i in $(seq 100); do gdbus introspect --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 >/dev/null 2>&1 && break; sleep 0.1; done
  sleep 1.5
  act go "<\"file:///home/tester/Documents\">"; sleep 1; act test-select "<\"notes.txt\">"; sleep 0.5
  act test-dump "<false>"; sleep 1
  echo "GNOME-$1 $(grep XPDUMP /tmp/xp-$1.log | tail -1)"
  shot gnome-$1-theme$2
  if [ $1 = wayland ]; then   # Set as desktop background goes to GSettings on GNOME
    act test-select "<\"pic.png\">"; sleep 0.5; act wallpaper "<int32 -1>"; sleep 1.5
    W=$(gsettings get org.gnome.desktop.background picture-uri); WD=$(gsettings get org.gnome.desktop.background picture-uri-dark)
    case "$W$WD" in *Documents/pic.png*Documents/pic.png*) echo "PASS GNOME background set ($W)";; *) echo "FAIL GNOME background: $W $WD";; esac
    act select-none; sleep 0.3; shot gnome-wallpaper
  fi
  grep -E "CRITICAL|Gtk-WARNING" /tmp/xp-$1.log | head -3
  pkill -x xplora; sleep 1
}
mkdir -p ~/.config/xplora
run wayland 1
run x11 2
grep -E "CRITICAL|Abort|free\(\)" /tmp/shell.log | head -5
IN
podman cp /tmp/xplora-gnome-in.sh $CT:/tmp/in.sh
podman exec $CT bash -c 'chmod 755 /tmp/in.sh; su tester -c "bash /tmp/in.sh"' 2>&1 | grep -vE "^$"
for f in gnome-wayland-theme1 gnome-x11-theme2 gnome-wallpaper; do podman cp $CT:/tmp/$f.png "$OUT/" 2>/dev/null; done
rm -f /tmp/xplora-gnome-in.sh
