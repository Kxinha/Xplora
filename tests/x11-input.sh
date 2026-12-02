#!/bin/bash
# Real mouse input (xdotool) on X11 with Openbox in a Fedora 44 container: one
# click selects and a double click opens on the Home and This PC pages and in
# folders (unless Single click is on), and dragging column borders resizes only
# that column, and menu items really run when clicked. Builds this tree; screenshots go to /tmp/xplora-test/input-*.png.
# Uses the image from tests/themes.sh (built on first use there).
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
OUT=/tmp/xplora-test; mkdir -p "$OUT"
IMG=localhost/xplora-theme-test
podman image exists $IMG || THEMES=Adwaita "$TOP/tests/themes.sh" >/dev/null || exit 1
cat > /tmp/xplora-input-in.sh <<'IN'
H=$HOME; mkdir -p $H/Docs/PastaA $H/Desktop ~/.config/xplora ~/.local/share /tmp/shots
for f in a.txt b.txt; do echo x > $H/Docs/$f; done
{ echo '<?xml version="1.0" encoding="UTF-8"?><xbel version="1.0" xmlns:bookmark="http://www.freedesktop.org/standards/desktop-bookmarks" xmlns:mime="http://www.freedesktop.org/standards/shared-mime-info">'
  echo "<bookmark href=\"file://$H/Docs/a.txt\" added=\"2026-11-29T10:00:00Z\" modified=\"2026-11-29T10:00:00Z\" visited=\"2026-11-29T10:00:00Z\"><info><metadata owner=\"http://freedesktop.org\"><mime:mime-type type=\"text/plain\"/><bookmark:applications><bookmark:application name=\"x\" exec=\"x\" modified=\"2026-11-29T10:00:00Z\" count=\"1\"/></bookmark:applications></metadata></info></bookmark></xbel>"; } > ~/.local/share/recently-used.xbel
Xvfb :5 -screen 0 1366x768x24 >/dev/null 2>&1 & sleep 1; export DISPLAY=:5 GDK_BACKEND=x11 GTK_A11Y=none
eval $(dbus-launch --sh-syntax); openbox >/dev/null 2>&1 & sleep 0.5
pass=0; fail=0
ok() { if eval "$2"; then echo "PASS $1"; pass=$((pass+1)); else echo "FAIL $1"; fail=$((fail+1)); fi; }
act() { gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate "$1" "[${2:-}]" '{}' >/dev/null; }
dump() { act test-dump '<true>'; sleep 0.3; grep XPDUMP /tmp/xp.log | tail -1; }
cur() { dump | sed 's/.* cur=\([^ ]*\).*/\1/'; }
shot() { import -window root /tmp/shots/input-$1.png; }
start() { # single_click
  printf "[general]\ncheck_updates=false\nsingle_click=$1\n${EXTRA:-}pins=file://$H/Desktop;\n[window]\nwin_w=1200\nwin_h=700\n" > ~/.config/xplora/settings.ini
  xplora ${2:+"$2"} > /tmp/xp.log 2>&1 & XP=$!; sleep 3
  W=$(xdotool search --name Xplora | tail -1); xdotool windowmove $W 0 0; sleep 0.6
}
# coordinates (window at 0,0, 1200x700): first Quick access card, first recent row, first file row
CARD="400 205"; RECENT="320 305"; ROW="400 185"
drag() { xdotool mousemove $1 155; sleep 0.2; xdotool mousedown 1; for s in 1 2 3 4 5 6 7 8 9 10; do xdotool mousemove $(( $1 + ($2 - $1) * s / 10 )) 155; sleep 0.04; done; sleep 0.2; xdotool mouseup 1; sleep 0.5; }
border() { # x of the right border of the header title named $1, from the screenshot
  python3 -I /x/col.py /tmp/shots/input-$2.png "$1"; }

start false
ok "Home first" '[ "$(cur)" = xplora:home ]'
xdotool mousemove $CARD click 1; sleep 1
ok "one click on a Quick access card does not open it" '[ "$(cur)" = xplora:home ]'
shot card-picked
xdotool mousemove $RECENT click 1; sleep 1
ok "one click on a recent file does not open it" '[ "$(cur)" = xplora:home ] && ! grep -q "opened" /tmp/xp.log'
shot recent-picked
xdotool mousemove $CARD click --repeat 2 --delay 80 1; sleep 1
ok "double click on the card opens it" '[ "$(cur)" = file://$H/Desktop ]'
act go '<"file://'$H'/Docs">'; sleep 1
xdotool mousemove $ROW click 1; sleep 1
ok "one click on a folder selects it" '[ "$(cur)" = file://$H/Docs ] && dump | grep -q "sel=PastaA|"'
xdotool mousemove $ROW click --repeat 2 --delay 80 1; sleep 1
ok "double click on a folder opens it" '[ "$(cur)" = file://$H/Docs/PastaA ]'
act go '<"xplora:thispc">'; sleep 1; shot thispc
act go '<"file://'$H'/Docs">'; sleep 1; shot cols0
kill $XP; sleep 0.5

start true
xdotool mousemove $CARD click 1; sleep 1
ok "Single click on: one click on a card opens it" '[ "$(cur)" = file://$H/Desktop ]'
act go '<"file://'$H'/Docs">'; sleep 1
xdotool mousemove $ROW click 1; sleep 1
ok "Single click on: one click on a folder opens it" '[ "$(cur)" = file://$H/Docs/PastaA ]'
kill $XP; sleep 0.5

start false "$H/Docs"; shot r0
read n0 d0 t0 s0 <<< "$(python3 -I /x/col.py /tmp/shots/input-r0.png)"
drag $n0 $((n0 - 250)); shot r1
read n1 d1 t1 s1 <<< "$(python3 -I /x/col.py /tmp/shots/input-r1.png)"
ok "Name border dragged left: Name 250 px narrower ($n0 -> $n1)" '[ $((n0 - n1)) -ge 240 ] && [ $((n0 - n1)) -le 260 ]'
ok "and Date keeps its width" '[ $(( (d1 - n1) - (d0 - n0) )) -ge -2 ] && [ $(( (d1 - n1) - (d0 - n0) )) -le 2 ]'
drag $t1 $((t1 - 60)); shot r2
read n2 d2 t2 s2 <<< "$(python3 -I /x/col.py /tmp/shots/input-r2.png)"
ok "Type border dragged left: Type 60 px narrower, Name and Date stay" '[ $n2 = $n1 ] && [ $d2 = $d1 ] && [ $((t1 - t2)) -ge 55 ] && [ $((t1 - t2)) -le 65 ]'
drag $n2 $((n2 + 120)); shot r3
read n3 d3 t3 s3 <<< "$(python3 -I /x/col.py /tmp/shots/input-r3.png)"
ok "Name border dragged right: Name 120 px wider, the rest moves along" '[ $((n3 - n2)) -ge 115 ] && [ $((n3 - n2)) -le 125 ] && [ $(( (t3 - d3) - (t2 - d2) )) -le 2 ]'
ok "dragging borders did not change the sort" 'dump | grep -q "items=3"; [ "$(dump | grep -o "sel=[^ ]*")" = "sel=" ]'
# keyboard: Space is Quick Look, arrows move, Space closes
field() { dump | grep -o " $1=[^ ]*" | head -1 | cut -d= -f2-; }
act sort-by '<"name">'; sleep 0.5
xdotool mousemove $ROW click 1; sleep 0.6; xdotool key Down; sleep 0.4
ok "keyboard picks a.txt" 'dump | grep -q "sel=a.txt|"'
xdotool key space; sleep 1.2; shot ql-key
ok "Space opens Quick Look" '[ "$(field ql)" = a.txt ] && [ "$(field qlkind)" = text ]'
xdotool key Right; sleep 0.8
ok "Right arrow shows the next file" '[ "$(field ql)" = b.txt ] && dump | grep -q "sel=b.txt|"'
xdotool key space; sleep 0.8
ok "Space closes Quick Look" '[ "$(field ql)" = - ]'
# (function keys sent by xdotool never reach GTK under Xvfb, not even F11; F3/F5/F6 are covered by features.sh)
# the wheel on a list that cannot scroll further costs (almost) nothing: GTK's edge glow
# used to be redrawn for every notch, about 4 ms of CPU each (1.2.3: 240 ms for 60 notches)
ticks() { awk '{print $14+$15}' /proc/$XP/stat; }
xdotool mousemove 650 400; sleep 0.5; t0=$(ticks)
for i in $(seq 60); do xdotool click 5; sleep 0.03; done; sleep 1.5
ok "60 wheel notches on a short list: $(( ($(ticks) - t0) * 10 )) ms of CPU (under 100)" '[ $(( ($(ticks) - t0) * 10 )) -lt 100 ]'
# menu items really run when clicked (1.2.x removed the menu before GTK ran the item: Properties
# and Analyze disk usage did nothing)
wins() { xdotool search --name "$1" 2>/dev/null | wc -l; }
xdotool mousemove 400 209 click 1; sleep 0.5; xdotool click 3; sleep 1; shot ctx-menu
xdotool mousemove 448 495 click 1; sleep 1.5; shot ctx-props
ok "right click > Properties opens Properties" '[ "$(wins Properties)" -ge 1 ]'
xdotool key Escape; sleep 0.8
xdotool mousemove 474 115 click 1; sleep 1; shot more-menu
xdotool mousemove 425 442 click 1; sleep 1.5
ok "... > Analyze disk usage opens it" '[ "$(cur)" = "xplora:du?file://$H/Docs" ]'
act go '<"file://'$H'/Docs">'; sleep 1
xdotool mousemove 70 261 click 3; sleep 1; shot side-menu
xdotool mousemove 73 421 click 1; sleep 1.5
ok "sidebar right click > Analyze disk usage opens it" '[ "$(cur)" = "xplora:du?file://$H/Desktop" ]'
xdotool mousemove 70 261 click 3; sleep 1
xdotool mousemove 48 477 click 1; sleep 1.5
ok "sidebar right click > Properties opens Properties" '[ "$(wins "Desktop Properties")" -ge 1 ]'
kill $XP; sleep 0.5
# a quick drag on a file moves the file, like Windows (GTK only lets a file drag start
# 100 ms after the press, so the selection box used to win unless you held the button)
qdrag() { # x1 y1 x2 y2: press, reach the target in 40 ms, wiggle there, release
  xdotool mousemove $1 $2; sleep 0.3; xdotool mousedown 1
  for s in 1 2 3 4; do xdotool mousemove $(( $1 + ($3 - $1) * s / 4 )) $(( $2 + ($4 - $2) * s / 4 )); sleep 0.01; done
  for s in 1 2 3 4 5 6; do xdotool mousemove_relative -- $(( s % 2 * 2 - 1 )) 0; sleep 0.08; done
  xdotool mouseup 1; sleep 1; }
echo y > $H/Docs/c.txt; echo y > $H/Docs/d.txt
start false "$H/Docs"; act sort-by '<"name">'; sleep 0.5; shot qdrag0
# rows: PastaA 185, a.txt 209, b.txt 233, c.txt 257, d.txt 281
qdrag 400 257 400 185; shot qdrag1
ok "a quick drag of c.txt onto PastaA moves it there" '[ -e $H/Docs/PastaA/c.txt ] && [ ! -e $H/Docs/c.txt ]'
qdrag 900 500 300 200; shot qdrag2
ok "a quick drag from empty space draws a selection box" 'dump | grep -q "sel=[^ ]*a.txt|"'
grep -E "CRITICAL" /tmp/xp.log | head -3
kill $XP; sleep 0.5
EXTRA="drag_hold=true\n" start false "$H/Docs"; act sort-by '<"name">'; sleep 0.5
qdrag 400 257 400 185; shot qdrag3
ok "with Hold before dragging on, a quick drag on d.txt selects instead" '[ -e $H/Docs/d.txt ] && [ ! -e $H/Docs/PastaA/d.txt ]'
grep -E "CRITICAL" /tmp/xp.log | head -3
kill $XP
echo "RESULT pass=$pass fail=$fail"
IN
cat > /tmp/xplora-col.py <<'PY'
# prints the x of the right border of the first four header titles of a details
# view at window 0,0: 1 px separator lines that run through the whole header
# (checked above and below the text, so letters don't count)
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
px = lambda x, y: im.getpixel((x, y))
far = lambda p, q: sum(abs(a - b) for a, b in zip(p, q)) > 20
line = lambda x, y: far(px(x, y), px(x - 2, y)) and far(px(x, y), px(x + 2, y))
xs = [x for x in range(240, 1196) if line(x, 145) and line(x, 166)]
print(" ".join(str(v) for v in (xs + [0, 0, 0, 0])[:4]))
PY
mkdir -p /tmp/xplora-input && cp /tmp/xplora-input-in.sh /tmp/xplora-input/in.sh && cp /tmp/xplora-col.py /tmp/xplora-input/col.py
podman run --rm -v /tmp/xplora-input:/x:Z -v "$TOP:/src:ro,Z" -v "$OUT:/out:Z" $IMG bash -c '
rpm -q xdotool python3-pillow libarchive-devel >/dev/null 2>&1 || dnf -y -q install xdotool python3-pillow libarchive-devel >/dev/null 2>&1
cp -r /src /tmp/s && cd /tmp/s && rm -rf build* && meson setup b --prefix=/usr >/dev/null && ninja -C b install >/dev/null || exit 1
su tester -c "bash /x/in.sh" 2>&1 | grep -v Gizmo; cp /tmp/shots/*.png /out/'
rm -rf /tmp/xplora-input /tmp/xplora-input-in.sh /tmp/xplora-col.py
