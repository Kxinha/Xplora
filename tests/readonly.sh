#!/bin/bash
# Read-only in Properties, clicked with a real mouse (xdotool) on X11 with Openbox
# in a Fedora 44 container, checked with stat: one file (644 <-> 444, 755 <-> 555),
# several files at once (mixed box), a folder alone or with everything inside,
# Cancel in the folder question, and the Permissions tab following the box.
# Builds this tree; screenshots go to /tmp/xplora-test/ro-*.png.
# Uses the image from tests/themes.sh (built on first use there).
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
OUT=/tmp/xplora-test; mkdir -p "$OUT"
IMG=localhost/xplora-theme-test
podman image exists $IMG || THEMES=Adwaita "$TOP/tests/themes.sh" >/dev/null || exit 1
X=$(mktemp -d); chmod 755 $X
cat > $X/in.sh <<'IN'
H=$HOME; umask 022; mkdir -p $H/Docs/Proj/sub ~/.config/xplora /tmp/shots
cd $H/Docs; echo x > notes.txt; echo x > run.sh; chmod 755 run.sh; echo x > Proj/inner.txt; echo x > Proj/sub/deep.txt
echo x > m1.txt; echo x > m2.txt; chmod 444 m2.txt; echo x > other.txt
Xvfb :5 -screen 0 1366x768x24 >/dev/null 2>&1 & sleep 1; export DISPLAY=:5 GDK_BACKEND=x11 GTK_A11Y=none
eval $(dbus-launch --sh-syntax); openbox >/dev/null 2>&1 & sleep 0.5
pass=0; fail=0
ok() { if eval "$2"; then echo "PASS $1"; pass=$((pass+1)); else echo "FAIL $1"; fail=$((fail+1)); fi; }
act() { gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate "$1" "[${2:-}]" '{}' >/dev/null; }
shot() { import -window root /tmp/shots/ro-$1.png; }
m() { stat -c %a "$@" | tr '\n' ' ' | sed 's/ $//'; }
printf "[general]\ncheck_updates=false\n[window]\nwin_w=1200\nwin_h=700\n" > ~/.config/xplora/settings.ini
xplora "$H/Docs" > /tmp/xp.log 2>&1 & XP=$!; sleep 3
W=$(xdotool search --name Xplora | tail -1); xdotool windowmove $W 0 0; sleep 0.6
# the Properties window is moved to 0,0; Read-only sits lower for folders (Contains row)
props() { act test-select "<\"$1\">"; sleep 0.5; act properties; sleep 1.5
  P=$(xdotool search --name "Properties" | tail -1); xdotool windowmove $P 0 0; sleep 0.8; }
FILE_RO="115 401"; DIR_RO="115 384"; MULTI_RO="115 262"; OK="326 614"; APPLY="474 614"
click() { xdotool mousemove $1 $2 click 1; sleep 0.4; }
# folder question: buttons are the bottom row of the active window, Cancel | This folder only | everything
ask() { sleep 1; eval $(xdotool getactivewindow getwindowgeometry --shell); shot ask-$1
  case $1 in cancel) n=1;; only) n=3;; all) n=5;; esac
  xdotool mousemove $((X + WIDTH * n / 6)) $((Y + HEIGHT - 18)) click 1; sleep 1; }
gone() { [ "$(xdotool search --name "$1 Properties" 2>/dev/null | wc -l)" = 0 ]; }

props notes.txt; shot file; click $FILE_RO; click $OK; sleep 0.5
ok "file: Read-only + OK makes 644 into 444 ($(m notes.txt))" '[ "$(m notes.txt)" = 444 ] && gone notes.txt'
ok "and it really cannot be written" '! sh -c "echo y > notes.txt" 2>/dev/null'
props notes.txt; shot file-ro; click $FILE_RO; click $OK; sleep 0.5
ok "file: unticking gives 644 back ($(m notes.txt))" '[ "$(m notes.txt)" = 644 ]'
props run.sh; click $FILE_RO; click $APPLY; sleep 0.5
ok "program: Apply makes 755 into 555, run bit kept ($(m run.sh))" '[ "$(m run.sh)" = 555 ]'
click $FILE_RO; click $APPLY; sleep 0.5
ok "and Apply again gives 755 back ($(m run.sh))" '[ "$(m run.sh)" = 755 ]'
xdotool key Escape; sleep 0.5
# the Permissions tab follows the box and the box follows the tab
props other.txt; click $FILE_RO; click 134 41; sleep 0.6; shot perms-follow
ok "the Permissions tab follows the box before OK (Read ticked, Write not)" "python3 -I /x/px.py /tmp/shots/ro-perms-follow.png"
click 326 614; sleep 0.5
ok "Read-only ticked then OK from the Permissions tab: 444 ($(m other.txt))" '[ "$(m other.txt)" = 444 ]'

props "m1.txt|m2.txt"; shot multi
click $MULTI_RO; shot multi-click; click $OK; sleep 0.5
ok "two files, one read-only: the half ticked box ticks both ($(m m1.txt m2.txt))" '[ "$(m m1.txt m2.txt)" = "444 444" ]'
props "m1.txt|m2.txt"; click $MULTI_RO; click $OK; sleep 0.5
ok "and unticking frees both ($(m m1.txt m2.txt))" '[ "$(m m1.txt m2.txt)" = "644 644" ]'

props Proj; click $DIR_RO; click $OK; ask cancel
ok "folder: Cancel in the question changes nothing ($(m Proj Proj/inner.txt))" '[ "$(m Proj Proj/inner.txt)" = "755 644" ] && ! gone Proj'
xdotool key Escape; sleep 0.5
props Proj; click $DIR_RO; click $OK; ask only
ok "folder only: the folder is 555, the file in it stays 644 ($(m Proj Proj/inner.txt))" '[ "$(m Proj Proj/inner.txt)" = "555 644" ] && gone Proj'
ok "and nothing can be added in it" '! touch Proj/new 2>/dev/null'
props Proj; click $DIR_RO; click $OK; ask only
ok "folder only, off again: 755 ($(m Proj))" '[ "$(m Proj)" = 755 ]'
props Proj; click $DIR_RO; click $OK; ask all
ok "folder, subfolders and files: everything read-only ($(m Proj Proj/sub Proj/inner.txt Proj/sub/deep.txt))" '[ "$(m Proj Proj/sub Proj/inner.txt Proj/sub/deep.txt)" = "555 555 444 444" ]'
props Proj; shot folder-ro; click $DIR_RO; click $OK; ask all
ok "and everything back the same way ($(m Proj Proj/sub Proj/inner.txt Proj/sub/deep.txt))" '[ "$(m Proj Proj/sub Proj/inner.txt Proj/sub/deep.txt)" = "755 755 644 644" ]'
grep -E "CRITICAL" /tmp/xp.log | head -3
ok "Xplora still running, no criticals" 'kill -0 $XP && ! grep -q CRITICAL /tmp/xp.log'
kill $XP
echo "RESULT pass=$pass fail=$fail"
IN
# ticked boxes are filled with the accent blue: Read column ticked, Write column not
cat > $X/px.py <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
def blue(x, y):  # most of a ticked box is accent blue (the tick itself is white)
    px = [im.getpixel((x + dx, y + dy)) for dx in range(-7, 8) for dy in range(-7, 8)]
    return sum(p[2] > 150 and p[0] < 80 for p in px) > 60
sys.exit(0 if all(blue(131, y) and not blue(181, y) for y in (183, 206, 229)) else 1)
PY
podman run --rm -v $X:/x:Z -v "$TOP:/src:ro,Z" -v "$OUT:/out:Z" $IMG bash -c '
rpm -q xdotool python3-pillow libarchive-devel >/dev/null 2>&1 || dnf -y -q install xdotool python3-pillow libarchive-devel >/dev/null 2>&1
cp -r /src /tmp/s && cd /tmp/s && rm -rf build* && meson setup b --prefix=/usr >/dev/null && ninja -C b install >/dev/null || exit 1
su tester -c "bash /x/in.sh" 2>&1 | grep -v Gizmo; cp /tmp/shots/*.png /out/'
rm -rf $X
