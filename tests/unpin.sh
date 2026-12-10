#!/bin/bash
# Real clicks (xdotool, X11 + Openbox in the Fedora 44 image from tests/themes.sh):
# right click a pinned folder in the sidebar, Unpin from Quick access. Up to 1.7.3 the
# sidebar refresh (gtk_list_box_remove_all) spun forever on the still parented menu.
# Screenshots in /tmp/xplora-test/unpin-*.png. ROW= / ITEM= override coordinates.
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
OUT=/tmp/xplora-test; mkdir -p "$OUT"
IMG=localhost/xplora-theme-test
podman image exists $IMG || THEMES=Adwaita "$TOP/tests/themes.sh" >/dev/null || exit 1
D=$(mktemp -d /tmp/xplora-unpin.XXXX); chmod 755 "$D"
cat > $D/in.sh <<'IN'
H=$HOME; mkdir -p $H/PinA $H/PinB ~/.config/xplora /tmp/shots
Xvfb :5 -screen 0 1366x768x24 >/dev/null 2>&1 & sleep 1; export DISPLAY=:5 GDK_BACKEND=x11 GTK_A11Y=none
eval $(dbus-launch --sh-syntax); openbox >/dev/null 2>&1 & sleep 0.5
pass=0; fail=0
ok() { if eval "$2"; then echo "PASS $1"; pass=$((pass+1)); else echo "FAIL $1"; fail=$((fail+1)); fi; }
act() { timeout 5 gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate "$1" "[${2:-}]" '{}' >/dev/null; }
alive() { act test-dump '<true>'; }
shot() { import -window root /tmp/shots/unpin-$1.png; }
printf "[general]\ncheck_updates=false\npins=file://$H/PinA;file://$H/PinB;\n[window]\nwin_w=1200\nwin_h=700\n" > ~/.config/xplora/settings.ini
xplora xplora:thispc > /tmp/xp.log 2>&1 & XP=$!; sleep 3
W=$(xdotool search --name Xplora | tail -1); xdotool windowmove $W 0 0; sleep 0.6; shot 0
ROW="${ROW:-60 260}"; ITEM="${ITEM:-}"
xdotool mousemove $ROW click 3; sleep 0.8; shot 1
if [ -z "$ITEM" ]; then set -- $ROW; ITEM="$(( $1 + 40 )) $(( $2 + 104 ))"; fi
xdotool mousemove $ITEM click 1; sleep 1.5; shot 2
ok "Xplora still answers after Unpin" 'alive'
cpu() { awk "{print \$14+\$15}" /proc/$XP/stat; }
c0=$(cpu); sleep 1; ok "main thread not spinning" "[ \$(( \$(cpu) - c0 )) -lt 50 ]"
ok "PinA unpinned, PinB kept" 'grep -q "^pins=file://$H/PinB;$" ~/.config/xplora/settings.ini'
ok "no non-child warning" '! grep -q "non-child" /tmp/xp.log'
kill $XP 2>/dev/null; sleep 0.5; kill -9 $XP 2>/dev/null
echo "RESULT pass=$pass fail=$fail"
IN
chmod 644 $D/in.sh
podman run --rm -v $D:/x:Z -v "$TOP:/src:ro,Z" -v "$OUT:/out:Z" $IMG bash -c '
rpm -q xdotool python3-pillow libarchive-devel >/dev/null 2>&1 || dnf -y -q install xdotool python3-pillow libarchive-devel >/dev/null 2>&1
cp -r /src /tmp/s && cd /tmp/s && rm -rf build* dist && meson setup b --prefix=/usr >/dev/null && ninja -C b install >/dev/null || exit 1
su tester -c "bash /x/in.sh" 2>&1 | grep -v Gizmo; cp /tmp/shots/*.png /out/'
rm -rf "$D"
