#!/bin/bash
# Real clicks (xdotool, X11 + Openbox in the Fedora 44 image from tests/themes.sh):
# the chevron headings on This PC and Home hide their section, the choice is saved
# and comes back after a restart, like Windows 11. Screenshots in /tmp/xplora-test/sec-*.png.
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
OUT=/tmp/xplora-test; mkdir -p "$OUT"
IMG=localhost/xplora-theme-test
podman image exists $IMG || THEMES=Adwaita "$TOP/tests/themes.sh" >/dev/null || exit 1
D=$(mktemp -d /tmp/xplora-sec.XXXX); chmod 755 "$D"
cat > $D/in.sh <<'IN'
H=$HOME; mkdir -p $H/Desktop ~/.config/xplora /tmp/shots
Xvfb :5 -screen 0 1366x768x24 >/dev/null 2>&1 & sleep 1; export DISPLAY=:5 GDK_BACKEND=x11 GTK_A11Y=none
eval $(dbus-launch --sh-syntax); openbox >/dev/null 2>&1 & sleep 0.5
pass=0; fail=0
ok() { if eval "$2"; then echo "PASS $1"; pass=$((pass+1)); else echo "FAIL $1"; fail=$((fail+1)); fi; }
act() { gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate "$1" "[${2:-}]" '{}' >/dev/null; }
dump() { act test-dump '<true>'; sleep 0.3; grep XPDUMP /tmp/xp.log | tail -1; }
cur() { dump | sed 's/.* cur=\([^ ]*\).*/\1/'; }
shot() { import -window root /tmp/shots/sec-$1.png; }
start() {
  xplora xplora:thispc > /tmp/xp.log 2>&1 & XP=$!; sleep 3
  W=$(xdotool search --name Xplora | tail -1); xdotool windowmove $W 0 0; sleep 0.6
}
printf "[general]\ncheck_updates=false\n[window]\nwin_w=1200\nwin_h=700\n" > ~/.config/xplora/settings.ini
HEAD="${HEAD:-290 162}"; FIRST="${FIRST:-400 205}"; DRIVE="${DRIVE:-400 270}"
start; shot 0
ok "This PC first" '[ "$(cur)" = xplora:thispc ]'
xdotool mousemove $HEAD click 1; sleep 0.8; shot 1
ok "clicking Folders saves it hidden" 'grep -q "^collapsed=folders;" ~/.config/xplora/settings.ini'
xdotool mousemove $DRIVE click --repeat 2 --delay 80 1; sleep 1
ok "drives moved up into the Folders place (double click opens the drive)" '[ "$(cur)" = file:///src ]'
act go '<"xplora:thispc">'; sleep 1
act new-tab; sleep 0.6; act go '<"xplora:thispc">'; sleep 1; shot 2
xdotool mousemove $DRIVE click --repeat 2 --delay 80 1; sleep 1
ok "a new tab keeps Folders hidden" '[ "$(cur)" = file:///src ]'
kill $XP; sleep 0.6
start; shot 3
xdotool mousemove $DRIVE click --repeat 2 --delay 80 1; sleep 1
ok "after a restart Folders is still hidden" '[ "$(cur)" = file:///src ]'
act go '<"xplora:thispc">'; sleep 1
xdotool mousemove $HEAD click 1; sleep 0.8; shot 4
ok "clicking it again shows it and saves that" 'grep -q "^collapsed=$" ~/.config/xplora/settings.ini'
xdotool mousemove $FIRST click --repeat 2 --delay 80 1; sleep 1
ok "first card is the home folder again" '[ "$(cur)" = file://$H ]'
act go '<"xplora:home">'; sleep 1
xdotool mousemove $HEAD click 1; sleep 0.8; shot 5
ok "Home: Quick access hides too" 'grep -q "^collapsed=quick;" ~/.config/xplora/settings.ini'
kill $XP; sleep 0.5
echo "RESULT pass=$pass fail=$fail"
IN
chmod 644 $D/in.sh
podman run --rm -v $D:/x:Z -v "$TOP:/src:ro,Z" -v "$OUT:/out:Z" $IMG bash -c '
rpm -q xdotool python3-pillow libarchive-devel >/dev/null 2>&1 || dnf -y -q install xdotool python3-pillow libarchive-devel >/dev/null 2>&1
cp -r /src /tmp/s && cd /tmp/s && rm -rf build* dist && meson setup b --prefix=/usr >/dev/null && ninja -C b install >/dev/null || exit 1
su tester -c "bash /x/in.sh" 2>&1 | grep -v Gizmo; cp /tmp/shots/*.png /out/'
rm -rf "$D"
