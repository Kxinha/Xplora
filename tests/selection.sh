#!/bin/bash
# 1.5.0 with real mouse input (xdotool) on X11 with Openbox in a Fedora 44
# container: Ctrl/Shift picking in Home > Recent files and their preview, the
# column menu on the column titles, a selection box started on the empty part
# of a Details row (Ctrl adds), thumbnails and Ctrl+wheel icon size in Details,
# Quick Look full screen, the typed volume of media previews and the "?" help
# in Options. Builds this tree; screenshots go to /tmp/xplora-test/sel-*.png.
# Uses the image from tests/themes.sh (built on first use there).
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
OUT=/tmp/xplora-test; mkdir -p "$OUT"
IMG=localhost/xplora-theme-test
podman image exists $IMG || THEMES=Adwaita "$TOP/tests/themes.sh" >/dev/null || exit 1
W=$(mktemp -d); chmod 755 "$W"
cat > "$W/in.sh" <<'IN'
H=$HOME; mkdir -p $H/Docs/PastaA $H/Pics $H/Desktop ~/.config/xplora ~/.local/share /tmp/shots
for f in a b c d e f g; do echo x > $H/Docs/$f.txt; done
python3 -I - <<'P'
from PIL import Image
import os, wave, struct, math
h = os.path.expanduser("~")
for i, c in enumerate([(220, 40, 40), (40, 180, 60), (40, 80, 220)]):
    Image.new("RGB", (800, 500), c).save(f"{h}/Pics/pic{i+1}.png")
w = wave.open(f"{h}/Pics/tone.wav", "wb"); w.setnchannels(1); w.setsampwidth(2); w.setframerate(22050)
w.writeframes(b"".join(struct.pack("<h", int(8000 * math.sin(i / 10))) for i in range(22050 * 3))); w.close()
P
{ echo '<?xml version="1.0" encoding="UTF-8"?><xbel version="1.0" xmlns:bookmark="http://www.freedesktop.org/standards/desktop-bookmarks" xmlns:mime="http://www.freedesktop.org/standards/shared-mime-info">'
  for p in Docs/a.txt:10 Docs/b.txt:09 Pics/pic1.png:08 Pics/pic2.png:07; do f=${p%:*}; hh=${p#*:}
  echo "<bookmark href=\"file://$H/$f\" added=\"2026-11-29T$hh:00:00Z\" modified=\"2026-11-29T$hh:00:00Z\" visited=\"2026-11-29T$hh:00:00Z\"><info><metadata owner=\"http://freedesktop.org\"><mime:mime-type type=\"text/plain\"/><bookmark:applications><bookmark:application name=\"x\" exec=\"x\" modified=\"2026-11-29T$hh:00:00Z\" count=\"1\"/></bookmark:applications></metadata></info></bookmark>"; done
  echo "</xbel>"; } > ~/.local/share/recently-used.xbel
Xvfb :5 -screen 0 1366x768x24 >/dev/null 2>&1 & sleep 1; export DISPLAY=:5 GDK_BACKEND=x11 GTK_A11Y=none
eval $(dbus-launch --sh-syntax); openbox >/dev/null 2>&1 & sleep 0.5
pass=0; fail=0
ok() { if eval "$2"; then echo "PASS $1"; pass=$((pass+1)); else echo "FAIL $1"; fail=$((fail+1)); dump | cut -c1-400; fi; }
act() { gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate "$1" "[${2:-}]" '{}' >/dev/null; }
dump() { act test-dump '<true>'; sleep 0.3; grep XPDUMP /tmp/xp.log | tail -1; }
field() { dump | grep -o " $1=[^ ]*" | head -1 | cut -d= -f2-; }
shot() { import -window root /tmp/shots/sel-$1.png; }
click() { xdotool mousemove $1 $2 click 1; sleep ${3:-0.6}; }
mclick() { xdotool mousemove $2 $3 keydown $1 click 1 keyup $1; sleep 0.6; }
drag() { # drag x1 y1 x2 y2 [modifier]
  [ -n "${5:-}" ] && xdotool keydown $5
  xdotool mousemove $1 $2; sleep 0.15; xdotool mousedown 1
  for s in 1 2 3 4 5 6 7 8; do xdotool mousemove $(( $1 + ($3 - $1) * s / 8 )) $(( $2 + ($4 - $2) * s / 8 )); sleep 0.03; done
  sleep 0.2; xdotool mouseup 1; [ -n "${5:-}" ] && xdotool keyup $5; sleep 0.6; }
printf "[general]\ncheck_updates=false\npins=file://$H/Desktop;\n[view]\npreview_pane=true\n[window]\nwin_w=1200\nwin_h=700\n" > ~/.config/xplora/settings.ini
xplora > /tmp/xp.log 2>&1 & XP=$!; sleep 3
WID=$(xdotool search --name Xplora | tail -1); xdotool windowmove $WID 0 0; sleep 0.6
# Home: Recent files rows a.txt 306, b.txt 332, pic1.png 358, pic2.png 384
click 300 306; mclick ctrl 300 358
ok "Ctrl+click picks a second recent file" '[ "$(field pvfiles)" = "a.txt|pic1.png|" ]'
shot recent-ctrl
click 300 332; mclick shift 300 384
ok "Shift+click picks a range of recent files" '[ "$(field pvfiles)" = "b.txt|pic1.png|pic2.png|" ]'
click 300 358 1.5
ok "one recent picture shows in the preview pane" '[ "$(field pvfiles)" = "pic1.png|" ] && [ "$(field prevkind)" = image ]'
ok "and the picked row is still on Home (nothing opened)" '[ "$(field cur)" = "" ] || dump | grep -q "cur=xplora:home"'
shot recent-preview
act quick-look; sleep 1.2
ok "Quick Look opens the picked recent file" 'dump | grep -q " ql=pic1.png "'
xdotool key Down; sleep 1
ok "Down in Quick Look moves to the next recent file" 'dump | grep -q " ql=pic2.png "'
act quick-look; sleep 0.5

# Details in Docs: rows PastaA 184, a 208, b 232, c 256, d 280, e 304, f 328, g 352; Name column x 236..594
act go '<"file://'$H'/Docs">'; act view-mode '<6>'; act sort-by '<"name">'; sleep 1
xdotool mousemove 600 155 click 3; sleep 1.5; shot header-menu
click 652 203
ok "column menu on the titles hides Type" '[ "$(field cols)" = "Name|Date_modified|Size|" ] && grep -q "show_type_col=false" ~/.config/xplora/settings.ini'
xdotool mousemove 600 155 click 3; sleep 1; click 652 203
ok "and shows it again" '[ "$(field cols)" = "Name|Date_modified|Type|Size|" ]'
xdotool mousemove 300 155 click 3; sleep 1; shot header-menu2; xdotool key Escape; sleep 0.4
drag 450 208 450 256
ok "a drag from the empty part of a row draws a selection box" '[ "$(field sel)" = "a.txt|b.txt|c.txt|" ] && [ -e $H/Docs/a.txt ]'
shot box1
drag 450 304 450 328 ctrl
ok "Ctrl+drag adds a second box to the selection" '[ "$(field sel)" = "a.txt|b.txt|c.txt|e.txt|f.txt|" ]'
shot box2
drag 283 280 290 184
ok "a drag on a file name still moves the file (d.txt into PastaA)" '[ -e $H/Docs/PastaA/d.txt ] && [ ! -e $H/Docs/d.txt ]'
click 700 500
xdotool mousemove 600 300 keydown ctrl click 4 keyup ctrl; sleep 0.6
ok "Ctrl+wheel up in Details makes the icons bigger" '[ "$(field dicon)" = 24 ] && [ "$(field mode)" = 6 ]'
xdotool mousemove 600 300 keydown ctrl click 4 click 4 click 4 keyup ctrl; sleep 0.6
ok "up to 64 px, still Details" '[ "$(field dicon)" = 64 ] && [ "$(field mode)" = 6 ]'
shot zoom64
xdotool mousemove 600 300 keydown ctrl click 4 keyup ctrl; sleep 0.6
ok "one more notch moves on to the List view" '[ "$(field mode)" = 5 ]'
xdotool mousemove 600 300 keydown ctrl click 5 click 5 click 5 click 5 click 5 keyup ctrl; sleep 0.6
ok "Ctrl+wheel down goes back to Details and shrinks to 18 px" '[ "$(field mode)" = 6 ] && [ "$(field dicon)" = 18 ]'

# Pics: thumbnails in Details, Quick Look full screen, typed volume
act go '<"file://'$H'/Pics">'; act view-mode '<6>'; sleep 2
ok "at the default 18 px Details shows type icons, no thumbnail work" '[ "$(field dthumbs)" = 0 ]'
xdotool mousemove 600 300 keydown ctrl click 4 click 4 keyup ctrl; sleep 2
ok "from 32 px on pictures show thumbnails in Details" '[ "$(field dicon)" = 32 ] && [ "$(field dthumbs)" = 3 ]'
shot thumbs
xdotool mousemove 600 300 keydown ctrl click 5 keyup ctrl; sleep 1
ok "back to 24 px the type icons return" '[ "$(field dicon)" = 24 ] && [ "$(field dthumbs)" = 0 ]'
act test-select '<"pic1.png">'; sleep 0.5; act quick-look; sleep 1.5
Q=$(xdotool search --name '^pic1.png$' | tail -1)
eval $(xdotool getwindowgeometry --shell $Q)
xdotool mousemove $((X + WIDTH / 2)) $((Y + HEIGHT / 2)) click --repeat 2 --delay 80 1; sleep 1.2
ok "a double click on the picture fills the screen" '[ "$(field qlfs)" = 1 ]'
shot ql-full
xdotool key Escape; sleep 0.8
ok "Esc leaves full screen and keeps Quick Look open" '[ "$(field qlfs)" = 0 ] && dump | grep -q " ql=pic1.png "'
xdotool key Escape; sleep 0.6
ok "a second Esc closes Quick Look" 'dump | grep -q " ql=- "'
act test-select '<"tone.wav">'; sleep 1.5
ok "a sound shows the media preview at 100%" '[ "$(field prevkind)" = media ] && [ "$(field prevvol)" = 1.00 ]'
xdotool mousemove 1072 341 click --repeat 3 --delay 60 1; sleep 0.3; xdotool type 2; xdotool key Return; sleep 1.2
ok "typing 2 and Enter sets the volume to 2%" '[ "$(field prevvol)" = 0.02 ] && grep -q "media_volume=2$" ~/.config/xplora/settings.ini'
shot volume
act test-select '<"pic2.png">'; sleep 0.8; act test-select '<"tone.wav">'; sleep 1.2
ok "the next media preview starts at 2%" '[ "$(field prevvol)" = 0.02 ]'

# Options > View: every option has its "?"
act options; sleep 1.5
O=$(xdotool search --name 'Xplora Options' | tail -1); xdotool windowmove $O 0 0; sleep 0.5
eval $(xdotool getwindowgeometry --shell $O)
xdotool mousemove 95 20 click 1; sleep 0.8; shot options-view
grep -E "CRITICAL" /tmp/xp.log | head -3
kill $XP
echo "RESULT pass=$pass fail=$fail"
IN
podman run --rm -v "$W:/x:Z" -v "$TOP:/src:ro,Z" -v "$OUT:/out:Z" $IMG bash -c '
rpm -q xdotool python3-pillow libarchive-devel >/dev/null 2>&1 || dnf -y -q install xdotool python3-pillow libarchive-devel >/dev/null 2>&1
cp -r /src /tmp/s && cd /tmp/s && rm -rf build* && meson setup b --prefix=/usr >/dev/null && ninja -C b install >/dev/null || exit 1
su tester -c "bash /x/in.sh" 2>&1 | grep -v Gizmo; cp /tmp/shots/*.png /out/'
rm -rf "$W"
