#!/bin/bash
# 1.7.0 real mouse test (xdotool) in isolated Fedora X11+Openbox container:
# proves a customizable empty column can be dragged wider and narrower by its
# header border, and dragging inside its empty cells draws a selection box.
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${FX_OUT:-/tmp/xplora-meta-test}"; mkdir -p "$OUT"
IMG=localhost/xplora-theme-test
podman image exists $IMG || { echo "SKIP $IMG not built"; exit 0; }
W=$(mktemp -d); chmod 755 "$W"
cat > "$W/in.sh" <<'IN'
H=$HOME; mkdir -p $H/Docs ~/.config/xplora /tmp/shots
for f in a b c d e; do echo x > $H/Docs/$f.txt; done
Xvfb :5 -screen 0 1366x768x24 >/dev/null 2>&1 & sleep 1; export DISPLAY=:5 GDK_BACKEND=x11 GTK_A11Y=none
eval $(dbus-launch --sh-syntax); openbox >/dev/null 2>&1 & sleep 0.5
pass=0; fail=0
ok() { if eval "$2"; then echo "PASS $1"; pass=$((pass+1)); else echo "FAIL $1"; fail=$((fail+1)); dump | cut -c1-400; fi; }
act() { gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate "$1" "[${2:-}]" '{}' >/dev/null; }
dump() { act test-dump '<true>'; sleep 0.3; grep XPDUMP /tmp/xp.log | tail -1; }
field() { dump | grep -o " $1=[^ ]*" | head -1 | cut -d= -f2-; }
colw() { field colw | tr '|' '\n' | grep "^$1:" | sed 's/.*://'; }
shot() { import -window root /tmp/shots/cdrag-$1.png; }
drag() {
  xdotool mousemove $1 $2; sleep 0.2; xdotool mousedown 1; sleep 0.1
  for s in 1 2 3 4 5 6 7 8 9 10; do xdotool mousemove $(( $1 + ($3 - $1) * s / 10 )) $(( $2 + ($4 - $2) * s / 10 )); sleep 0.03; done
  sleep 0.15; xdotool mouseup 1; sleep 0.6; }

printf "[general]\ncheck_updates=false\npins=file://$H/Docs;\n[window]\nwin_w=1200\nwin_h=700\n" > ~/.config/xplora/settings.ini
xplora "file://$H/Docs" > /tmp/xp.log 2>&1 & XP=$!; sleep 3
WID=$(xdotool search --name Xplora | tail -1); xdotool windowmove $WID 0 0; sleep 0.6
act view-mode '<6>'; act sort-by '<"name">'; sleep 0.6

# Add blank column right after Name (at fixed width 120) and freeze Name at 230 so border x is deterministic
act col-add-blank; sleep 0.5
act test-cols '<"width|name|230">'; sleep 0.6
W0=$(colw blank:1)
ok "blank column starts at 120 px" '[ "$W0" = 120 ]'
shot start
# Sidebar ends at x=235, Name is 230 px -> blank:1 starts at x=465, ends at x=585; header y is 155
# Drag blank:1 right border from x=585 to x=705 (+120 px)
drag 585 155 705 155
W1=$(colw blank:1)
ok "real mouse drag makes blank column wider ($W0 -> $W1)" '[ -n "$W1" ] && [ "$W1" -gt 180 ]'
shot wide
# Drag blank:1 right border back left by ~150 px
BX=$((465 + W1))
drag $BX 155 $((BX - 150)) 155
W2=$(colw blank:1)
ok "real mouse drag makes blank column narrower ($W1 -> $W2)" '[ -n "$W2" ] && [ "$W2" -lt "$((W1 - 80))" ]'
shot narrow
# Drag inside the blank column rows (x=480, y=190..260) draws a selection box without moving files
drag 480 190 480 260
ok "drag inside empty column draws selection box" 'dump | grep -q "sel=[^ ]*a.txt|" && [ -e $H/Docs/a.txt ]'
shot box
# The empty column is dead space: no highlight, no select, no open, no item menu
px() { import -window root -crop 1x1+$1+$2 -depth 8 txt:- 2>/dev/null | grep -o '#[0-9A-Fa-f]\{6\}' | tail -1; }
G=$((465 + W2 / 2)); EMPTY=$(px $G 600)
xdotool mousemove 900 600; sleep 0.4
ok "highlight skips the empty column" '[ -n "$EMPTY" ] && [ "$(px $G 190)" = "$EMPTY" ] && [ "$(px 440 190)" != "$EMPTY" ]'
xdotool mousemove 300 190 click 1; sleep 0.5
ok "click on a name selects it" 'dump | grep -q "sel=[^ ]*a.txt|"'
xdotool mousemove $G 215; sleep 0.3
ok "no hover highlight from the empty column" '[ "$(px 440 215)" = "$EMPTY" ]'
xdotool click 1; sleep 0.5
ok "click in the empty column only clears the selection" '! dump | grep -q "sel=[^ ]*txt"'
mkdir -p $H/Docs/0dir; sleep 1.2
L0=$(field cur); xdotool mousemove $G 190 click --repeat 2 --delay 80 1; sleep 1
ok "double click in the empty column opens nothing ($L0)" '[ -n "$L0" ] && [ "$(field cur)" = "$L0" ] && ! dump | grep -q "sel=[^ ]*0dir"'
xdotool mousemove 300 190 click 1; sleep 0.4; xdotool mousemove $G 215 keydown ctrl click 1 keyup ctrl; sleep 0.5
ok "Ctrl+click in the empty column keeps the selection" 'dump | grep -q "sel=0dir| "'
xdotool mousemove $G 215 click 3; sleep 0.8; shot menu
ok "right click there is the folder menu" '! dump | grep -q "sel=[^ ]*txt\|sel=[^ ]*0dir"'
xdotool key Escape; sleep 0.4
xdotool mousemove 300 190 click 1; sleep 0.4; xdotool key Down; sleep 0.5; shot focus
# The same with the empty column first, at the left edge
act test-cols '<"width|blank:1|40">'; act test-cols '<"move|blank:1|up">'; sleep 0.8
drag 250 190 250 260; shot left
ok "box from an empty column at the left edge selects" 'dump | grep -q "cols=(blank)|Name" && dump | grep -q "sel=[^ ]*a.txt|"'
ok "highlight skips it at the left edge too" '[ "$(px 250 190)" = "$EMPTY" ] && [ "$(px 450 190)" != "$EMPTY" ]'
xdotool mousemove 250 190 click 1; sleep 0.5
ok "click there clears" '! dump | grep -q "sel=[^ ]*txt"'
drag 236 300 336 300; xdotool mousemove 900 600; sleep 0.4; shot paned
ok "the sidebar border still resizes the sidebar" '[ "$(px 300 250)" != "$(px 900 600)" ] || ! cmp -s /tmp/shots/cdrag-left.png /tmp/shots/cdrag-paned.png'
drag 336 300 236 300
act test-cols '<"width|blank:1|'$W2'">'; sleep 0.5
# Wait for debounced save and check settings.ini
sleep 0.6
ok "dragged blank column width saved to settings.ini" 'grep -q "blank:1=$W2" ~/.config/xplora/settings.ini'
ok "no GTK criticals" '! grep -q "CRITICAL" /tmp/xp.log'
kill $XP
echo "RESULT cols-drag: $pass passed, $fail failed"
IN
podman run --rm -v "$W:/x:Z" -v "$TOP:/src:ro,Z" -v "$OUT:/out:Z" $IMG bash -c '
rpm -q xdotool python3-pillow libarchive-devel >/dev/null 2>&1 || dnf -y -q install xdotool python3-pillow libarchive-devel >/dev/null 2>&1
cp -r /src /tmp/s && cd /tmp/s && rm -rf build* && meson setup b --prefix=/usr >/dev/null && ninja -C b install >/dev/null || exit 1
su tester -c "bash /x/in.sh" 2>&1 | grep -v Gizmo; cp /tmp/shots/*.png /out/'
rm -rf "$W"
