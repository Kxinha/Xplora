#!/bin/bash
# Real mouse test (xdotool) of the Disk usage Tree columns, in an isolated
# Fedora X11 + Openbox container (no compositor, like LXQt/Openbox users):
#  - dragging a border moves that border and only that column changes, the
#    others keep their place (before, Share grew by eating Name and its
#    border stayed put); the list scrolls sideways when too wide
#  - the first drag does not make Name jump (title narrower than its column),
#    same check in the Details view
#  - widths are remembered across restarts, header right click "Size columns
#    to fit" goes back to stretching
#  - cells line up with the header (rows had the plain list margin)
#  - switching views keeps the bar height and leaves no bits of old text
#    (Selawik hinted by cairo under X11 drew 1 px above what GTK repaints)
#  - menus have no black frame without a compositor; the row menu is whole
# usage: tests/du-cols.sh   (needs the localhost/xplora-theme-test image of tests/themes.sh)
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${FX_OUT:-/tmp/xplora-test}"; mkdir -p "$OUT"
IMG=localhost/xplora-theme-test
podman image exists $IMG || { echo "SKIP $IMG not built"; exit 0; }
W=$(mktemp -d); chmod 755 "$W"
cat > "$W/in.sh" <<'IN'
H=$HOME; mkdir -p ~/.config/xplora /tmp/shots
for d in "a very long folder name that should get ellipsized nicely" b c d e; do
  mkdir -p "$H/T/$d/sub"; head -c $(( (${#d} + 3) * 300000 )) /dev/zero > "$H/T/$d/file.bin"
  for i in 1 2 3; do echo $i > "$H/T/$d/sub/$i.txt"; done
done
Xvfb :5 -screen 0 1366x768x24 >/dev/null 2>&1 & sleep 1; export DISPLAY=:5 GDK_BACKEND=x11 GTK_A11Y=none
eval $(dbus-launch --sh-syntax); openbox >/dev/null 2>&1 & sleep 0.5
pass=0; fail=0
ok() { if eval "$2"; then echo "PASS $1"; pass=$((pass+1)); else echo "FAIL $1 | ${3:-}"; fail=$((fail+1)); fi; }
act() { gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate "$1" "[${2:-}]" '{}' >/dev/null; }
dud() { act test-du '<"dump">'; sleep 0.3; grep '^XPDU ' /tmp/xp.log | tail -1; }
f() { dud | grep -o " $1=[^ ]*" | head -1 | cut -d= -f2-; }
shot() { import -window root /tmp/shots/ducols-$1.png; }
drag() {
  xdotool mousemove $1 $2; sleep 0.2; xdotool mousedown 1; sleep 0.1
  for s in 1 2 3 4 5 6 7 8 9 10; do xdotool mousemove $(( $1 + ($3 - $1) * s / 10 )) $(( $2 + ($4 - $2) * s / 10 )); sleep 0.03; done
  sleep 0.15; xdotool mouseup 1; sleep 0.6; }
# x of the column borders drawn in the header row at height $1 (from a fresh screenshot)
seps() { import -window root /tmp/s.png; python3 -I - "$1" <<'PY'
import sys
from PIL import Image
y = int(sys.argv[1]); im = Image.open('/tmp/s.png').convert('RGB'); px = im.load()
bg = px[700, y - 9]
xs = [x for x in range(240, 1195) if all(abs(px[x, yy][i] - bg[i]) > 12 for yy in (y - 6, y + 6) for i in range(3))
      and sum(px[x, y - 6]) < sum(bg) and all(abs(px[x, y - 6][i] - px[x, y + 6][i]) < 8 for i in range(3))]
out = []
for x in xs:
  if not out or x - out[-1] > 3: out.append(x)
print(' '.join(map(str, out)))
PY
}
dark_strip() { import -window root /tmp/s.png; python3 -I -c "
from PIL import Image
im = Image.open('/tmp/s.png').convert('RGB').crop((900, 176, 1195, 200)); px = im.load()
print(sum(1 for x in range(im.size[0]) for y in range(im.size[1]) if sum(px[x, y]) < 600))"; }
start() {
  xplora "file://$H/T" > /tmp/xp.log 2>&1 & XP=$!; sleep 3
  WID=$(xdotool search --name Xplora | tail -1); xdotool windowmove $WID 0 0; sleep 0.6
}
printf "[general]\ncheck_updates=false\n[window]\nwin_w=1200\nwin_h=700\n[view]\ndu_view=1\n" > ~/.config/xplora/settings.ini
start
act du-at "<\"file://$H/T\">"; sleep 2
CW=$(f cw); echo "start cw=$CW"
IFS=, read N S P Z I LW <<< "${CW%/*}"
ok "columns fill the list before any drag" '[ $(f sized) = 0 ] && [ $(( LW - (N + S + P + Z + I) )) -ge 95 ] && [ $(( LW - (N + S + P + Z + I) )) -le 115 ]' "$CW"
PAD=$(( (LW - (N + S + P + Z + I)) / 5 ))
ok "the row shown selected at start is the one menus act on ($(f sel))" '[ "$(f sel)" != "-" ]'
B0=$(seps 232); echo "borders $B0"
read B1 B2 B3 B4 _ <<< "$B0"
shot start
# Share's right border to the right: Share grows, Name and the border before it stay
drag $B2 232 $((B2 + 100)) 232
CW2=$(f cw); IFS=, read N2 S2 P2 Z2 I2 _ <<< "${CW2%/*}"
ok "Share border follows the mouse (+100)" '[ $((S2 - S)) -ge 95 ] && [ $((S2 - S)) -le 105 ]' "$CW -> $CW2"
ok "Name keeps its width on the first drag (no jump)" '[ "$N2" -ge $((N - 2)) ] && [ "$N2" -le $((N + 2)) ]' "$N -> $N2"
read C1 C2 _ <<< "$(seps 232)"
ok "on screen: Name border still at $B1, Share border at $((B2 + 100))" '[ $((C1 - B1)) -ge -2 ] && [ $((C1 - B1)) -le 2 ] && [ $((C2 - B2 - 100)) -ge -3 ] && [ $((C2 - B2 - 100)) -le 3 ]' "$(seps 232)"
ok "list scrolls sideways when wider than the window" '[ $(f sized) = 1 ]'
shot wide
# Name narrower
drag $C1 232 $((C1 - 150)) 232
CW3=$(f cw); IFS=, read N3 S3 _ <<< "${CW3%/*}"
ok "Name border follows the mouse (-150), Share unchanged" '[ $((N2 - N3)) -ge 145 ] && [ $((N2 - N3)) -le 155 ] && [ "$S3" = "$S2" ]' "$CW2 -> $CW3"
shot narrow
sleep 1.5
SAVED=$(grep '^du_cols=' ~/.config/xplora/settings.ini | cut -d= -f2)
ok "widths saved (du_cols=$SAVED)" '[ "$(echo $SAVED | cut -d, -f1)" = $((N3 + PAD)) ] && [ "$(echo $SAVED | cut -d, -f2)" = $((S3 + PAD)) ]'
# cells line up with the header: the root row's % text ends left of the % border
read D1 D2 D3 _ <<< "$(seps 232)"
import -window root /tmp/s.png
TXTEND=$(python3 -I -c "
from PIL import Image
im = Image.open('/tmp/s.png').convert('RGB'); px = im.load()
xs = [x for x in range($D2, $D3 + 12) if any(sum(px[x, y]) < 250 for y in range(256, 272))]
print(max(xs) if xs else 0)")
ok "cells line up with the header (% text ends at $TXTEND, border $D3)" '[ "$TXTEND" -gt 0 ] && [ "$TXTEND" -lt "$D3" ] && [ $((D3 - TXTEND)) -le 12 ]'
# restart: same widths
kill $XP; sleep 1; start
act du-at "<\"file://$H/T\">"; sleep 2
CW4=$(f cw)
ok "widths come back after a restart" '[ "${CW4%%/*}" = "${CW3%%/*}" ] && [ $(f sized) = 1 ]' "$CW3 vs $CW4"
# header menu: Size columns to fit
xdotool mousemove 400 232 click 3; sleep 0.8; shot header-menu
xdotool mousemove 460 253 click 1; sleep 0.8
CW5=$(f cw); IFS=, read N5 S5 P5 Z5 I5 LW5 <<< "${CW5%/*}"
ok "Size columns to fit stretches again" '[ $(f sized) = 0 ] && [ "${CW5%%/*}" = "${CW%%/*}" ]' "$CW5 vs $CW"
sleep 1.5
ok "and forgets the saved widths" 'grep -q "^du_cols=$" ~/.config/xplora/settings.ini'
# row menu: whole (Properties is its last item), no black frame
xdotool mousemove 400 330 click 3; sleep 0.8; shot row-menu
import -window root /tmp/s.png
MENU=$(python3 -I -c "
from PIL import Image
im = Image.open('/tmp/s.png').convert('RGB'); px = im.load()
# the menu is the light box right of the click; find its lowest row and any black pixel around it
col = [y for y in range(335, 699) if sum(px[460, y]) > 700]
bottom = max(col) if col else 0
black = sum(1 for x in range(380, 640) for y in range(300, min(bottom + 12, 699)) if sum(px[x, y]) < 30)
print(bottom, black)")
read MB MBLACK <<< "$MENU"
ok "row menu is whole (bottom at $MB > 600) and has no black frame ($MBLACK)" '[ "$MB" -gt 600 ] && [ "$MBLACK" -lt 20 ]'
xdotool key Escape; sleep 0.4
# view switches: same bar height, no leftover text
H0=""; LEFT=0
for v in 0 1 2 3 0 1; do
  act test-du "<\"view $v\">"; sleep 0.8
  h=$(f vbh); [ -z "$H0" ] && H0=$h
  [ "$h" != "$H0" ] && LEFT=-1
  [ $v = 1 ] && [ $LEFT -ge 0 ] && LEFT=$(dark_strip)
done
ok "view switches keep the bar height ($H0)" '[ "$LEFT" -ge 0 ]'
ok "no bits of old text left after hiding the map tools ($LEFT dark px)" '[ "$LEFT" = 0 ]'
act test-du '<"view 0">'; sleep 0.6; act test-du '<"less">'; sleep 0.6; act test-du '<"more">'; sleep 0.6
import -window root /tmp/s.png
STRAY=$(python3 -I -c "
from PIL import Image
im = Image.open('/tmp/s.png').convert('RGB').crop((900, 178, 1000, 186)); px = im.load()
print(sum(1 for x in range(im.size[0]) for y in range(im.size[1]) if sum(px[x, y]) < 600))")
ok "changing the levels text leaves nothing above it ($STRAY)" '[ "$STRAY" = 0 ]'
shot views
# Tree and map: the same columns, dragging works there too
act test-du '<"view 0">'; sleep 0.8
read E1 E2 _ <<< "$(seps 232)"
drag $E2 232 $((E2 - 40)) 232
read G1 G2 _ <<< "$(seps 232)"
ok "Tree and map: Share border follows (-40), Name stays" '[ $((G1 - E1)) -ge -2 ] && [ $((G1 - E1)) -le 2 ] && [ $((E2 - 40 - G2)) -ge -3 ] && [ $((E2 - 40 - G2)) -le 3 ]' "$E1 $E2 -> $G1 $G2"
shot treemap
# list/map divider: 45% of the height, keeps the share the hand gave it when the window changes
SP=$(f split); POS=${SP%%/*}
ok "divider starts near 45% ($SP)" '[ "${SP##*/}" = 0 ] && [ "$POS" -ge 150 ]'
WIN=$(xdotool search --name Xplora | tail -1)
xdotool windowsize $WIN 1200 760; sleep 1; SP2=$(f split)
ok "taller window, list grows with it ($SP -> $SP2)" '[ "${SP2%%/*}" -gt "$POS" ]'
xdotool windowsize $WIN 1200 700; sleep 1
ok "back to the same place ($(f split))" '[ "$(f split | cut -d/ -f1)" = "$POS" ]'
drag 700 $((219 + POS)) 700 $((219 + POS - 50)); SP3=$(f split)
ok "dragging the divider sets its share ($SP3)" '[ "${SP3##*/}" -gt 10 ] && [ "${SP3##*/}" -lt 40 ]'
xdotool windowsize $WIN 1200 760; sleep 1; xdotool windowsize $WIN 1200 700; sleep 1
ok "and the window change keeps it ($(f split))" '[ "$(f split | cut -d/ -f1)" = "${SP3%%/*}" ]'
# narrowest window: the list scrolls by itself and the page asks for little width
xdotool windowsize $WIN 560 600; sleep 1.2; MW=$(f minw)
ok "narrow window: page needs $(echo $MW | cut -d, -f1) px, list $(echo $MW | cut -d, -f5) px" '[ "$(echo $MW | cut -d, -f1)" -le 440 ] && [ "$(echo $MW | cut -d, -f5)" -le 120 ]' "$MW"
shot narrow
xdotool windowsize $WIN 1200 700; sleep 1.2
# a border pushed onto the one before stops at a width that still fits the title;
# one dragged far past the window edge stops at the width of the list
read L1 L2 _ <<< "$(seps 232)"
drag $L2 232 $((L1 + 2)) 232; sleep 0.5
SH=$(grep '^du_cols=' ~/.config/xplora/settings.ini | cut -d= -f2 | cut -d, -f2)
ok "Share can not get narrower than its title ($SH)" '[ "$SH" -ge 60 ] && [ "$SH" -le 64 ]'
LAST=$(seps 232 | awk '{print $(NF-1)}')
drag $LAST 232 1350 232; sleep 0.5
SZ=$(grep '^du_cols=' ~/.config/xplora/settings.ini | cut -d= -f2 | cut -d, -f4)
LWN=$(f cw | cut -d/ -f2)
ok "dragging past the window edge stops at the list width ($SZ <= $LWN)" '[ "$SZ" -le "$LWN" ] && [ "$SZ" -ge 300 ]'
shot limits
# Details view: the first drag of a border does not make Name jump either
xdotool key ctrl+Page_Up; sleep 0.8
act view-mode '<6>'; sleep 0.8
read F1 F2 _ <<< "$(seps 155)"
drag $F2 155 $((F2 + 60)) 155
read K1 K2 _ <<< "$(seps 155)"
ok "Details: first drag keeps Name's border ($F1 -> $K1), moved border follows ($F2 -> $K2)" '[ $((K1 - F1)) -ge -2 ] && [ $((K1 - F1)) -le 2 ] && [ $((K2 - F2 - 60)) -ge -3 ] && [ $((K2 - F2 - 60)) -le 3 ]'
shot details
ok "no GTK criticals" '! grep -q "CRITICAL" /tmp/xp.log' "$(grep CRITICAL /tmp/xp.log | head -2)"
kill $XP
echo "RESULT du-cols: $pass passed, $fail failed"
IN
podman run --rm -v "$W:/x:Z" -v "$TOP:/src:ro,Z" -v "$OUT:/out:Z" $IMG bash -c '
rpm -q xdotool python3-pillow libarchive-devel >/dev/null 2>&1 || dnf -y -q install xdotool python3-pillow libarchive-devel >/dev/null 2>&1
cp -r /src /tmp/s && cd /tmp/s && rm -rf build* dist bench && meson setup b --prefix=/usr >/dev/null && ninja -C b install >/dev/null || exit 1
su tester -c "bash /x/in.sh" 2>&1 | grep -v Gizmo; cp /tmp/shots/*.png /out/'
rm -rf "$W"
