#!/bin/bash
# Third party GTK themes (Breeze as on Fedora LXQt, adw-gtk3, Arc...) on X11 in a
# Fedora 44 container with Openbox, like an LXQt session. Builds Xplora from SRC
# (default this tree) and saves Home screenshots, dark and light, per theme to
# /tmp/xplora-test/theme-<name>-<dark|light>.png. Nothing outside the container
# changes except that folder. Theme names with gtk-4.0 support only.
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${SRC:-$TOP}"; TAG="${TAG:-}"
OUT=/tmp/xplora-test; mkdir -p "$OUT"
IMG=localhost/xplora-theme-test
if ! podman image exists $IMG; then
  podman run --name xplora-theme-build registry.fedoraproject.org/fedora:44 bash -c '
  dnf -y -q install meson gcc gtk4-devel glib2-devel gdk-pixbuf2-devel fontconfig-devel libarchive-devel desktop-file-utils \
    xorg-x11-server-Xvfb openbox ImageMagick dbus-daemon dbus-x11 breeze-gtk-gtk4 adw-gtk3-theme arc-theme xdotool python3-pillow \
    shared-mime-info hicolor-icon-theme adwaita-icon-theme breeze-icon-theme >/tmp/dnf.log 2>&1 || { tail -n 10 /tmp/dnf.log; exit 1; }
  useradd -m tester; dnf clean all >/dev/null' || exit 1
  podman commit -q xplora-theme-build $IMG >/dev/null; podman rm xplora-theme-build >/dev/null
fi
podman run --rm -v "$SRC:/src:ro,Z" -v "$OUT:/out:Z" -e TAG="$TAG" -e THEMES="${THEMES:-Breeze Adwaita adw-gtk3-dark Arc-Dark}" $IMG bash -c '
set -u
rpm -q libarchive-devel >/dev/null 2>&1 || dnf -y -q install libarchive-devel >/dev/null 2>&1   # images made before 1.2.0
cp -r /src /tmp/s && cd /tmp/s && rm -rf build* && meson setup b --prefix=/usr -Dbuildtype=release >/tmp/m.log 2>&1 && ninja -C b install >/tmp/n.log 2>&1 || { tail -n 20 /tmp/n.log /tmp/m.log; exit 1; }
cat > /tmp/run.sh <<"IN"
H=$HOME; mkdir -p $H/Documents $H/Downloads ~/.config/xplora ~/.config/gtk-4.0 ~/.local/share
for f in buscar.png CurriculoDef.pdf notas.txt; do echo x > $H/Documents/$f; done
for f in setup.exe lib.jar; do echo x > $H/Downloads/$f; done
{ echo "<?xml version=\"1.0\" encoding=\"UTF-8\"?><xbel version=\"1.0\" xmlns:bookmark=\"http://www.freedesktop.org/standards/desktop-bookmarks\" xmlns:mime=\"http://www.freedesktop.org/standards/shared-mime-info\">"
  for p in Documents/buscar.png Documents/CurriculoDef.pdf Documents/notas.txt Downloads/setup.exe Downloads/lib.jar; do
    echo "<bookmark href=\"file://$H/$p\" added=\"2026-11-29T10:00:00Z\" modified=\"2026-11-29T10:00:00Z\" visited=\"2026-11-29T10:00:00Z\"><info><metadata owner=\"http://freedesktop.org\"><mime:mime-type type=\"text/plain\"/><bookmark:applications><bookmark:application name=\"x\" exec=\"x\" modified=\"2026-11-29T10:00:00Z\" count=\"1\"/></bookmark:applications></metadata></info></bookmark>"
  done; echo "</xbel>"; } > ~/.local/share/recently-used.xbel
Xvfb :5 -screen 0 1366x768x24 >/dev/null 2>&1 & sleep 1; export DISPLAY=:5 XDG_CURRENT_DESKTOP=LXQt GDK_BACKEND=x11 GTK_A11Y=none
eval $(dbus-launch --sh-syntax); openbox >/dev/null 2>&1 & sleep 0.5
for th in $THEMES; do for mode in 2 1; do
  printf "[Settings]\ngtk-theme-name=%s\ngtk-icon-theme-name=breeze\n" $th > ~/.config/gtk-4.0/settings.ini
  printf "[theme]\ntheme=%s\n" $mode > ~/.config/xplora/settings.ini
  xplora > /tmp/xp.log 2>&1 & P=$!; sleep 3
  n=theme-$th-$([ $mode = 2 ] && echo dark || echo light)$TAG
  mkdir -p /tmp/shots; import -window root /tmp/shots/$n.png && echo "shot $n"; grep -E "CRITICAL|Gtk-WARNING" /tmp/xp.log | head -2
  kill $P; wait $P 2>/dev/null
done; done
IN
chown -R tester /tmp/run.sh; su tester -c "THEMES=\"$THEMES\" TAG=$TAG bash /tmp/run.sh"; cp /tmp/shots/*.png /out/'
