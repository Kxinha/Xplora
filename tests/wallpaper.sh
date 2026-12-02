# Set as desktop background, with a real plasmashell on two screens. Sourced inside
# the sandbox: FX_OUTPUTS=2 tests/sandbox.sh -w 1200x800 'source tests/wallpaper.sh'
source /proj/tests/drive.sh
pass=0; fail=0
ok() { if eval "$2"; then echo "PASS $1"; pass=$((pass+1)); else echo "FAIL $1"; fail=$((fail+1)); fi; }
RC=$HOME/.config/plasma-org.kde.plasma.desktop-appletsrc
mkdir -p "$HOME/Fotos"
# two plain pictures, red and green, so the screenshots show which screen got which
python3 -I - "$HOME/Fotos/praia de verão.png" "$HOME/Fotos/montanha.png" <<'PY'
import sys, zlib, struct
def png(path, rgb, w=320, h=200):
    raw = b"".join(b"\0" + bytes(rgb) * w for _ in range(h))
    ch = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + ch(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                           + ch(b"IDAT", zlib.compress(raw)) + ch(b"IEND", b""))
png(sys.argv[1], (220, 30, 30)); png(sys.argv[2], (30, 180, 60))
PY
# red, green or other: the desktop colour at x,y of a screenshot (left screen 0-1199, right 1200-2399)
col() { python3 -I -c "import sys
from PIL import Image
r,g,b=Image.open(sys.argv[1]).getpixel((int(sys.argv[2]),int(sys.argv[3])))[:3]
print('red' if r>180 and g<80 else 'green' if g>140 and r<80 else 'other')" "/out/$1.png" $2 $3; }
/usr/lib/kactivitymanagerd >/out/kam.log 2>&1 &   # plasmashell makes no desktops without an activity
KAM=$!; sleep 1.5
plasmashell --no-respawn >/out/plasma.log 2>&1 &
PL=$!
for i in $(seq 100); do
  [ "$(qdbus6 org.kde.plasmashell /PlasmaShell org.kde.PlasmaShell.evaluateScript 'var n=0,d=desktops(); for (var i=0;i<d.length;i++) if (d[i].screen>=0) n++; print(n)' 2>/dev/null | tr -dc 0-9)" = 2 ] && break
  sleep 0.2
done
geo() { qdbus6 org.kde.plasmashell /PlasmaShell org.kde.PlasmaShell.evaluateScript \
  'var ds=desktops(); for (var i=0;i<ds.length;i++) if (ds[i].screen>=0) { var g=screenGeometry(ds[i].screen); ds[i].currentConfigGroup=["Wallpaper","org.kde.image","General"]; print("|"+g.x+":"+ds[i].readConfig("Image")); }' | tr "|" "\n" | sed "s/ *$//"; }
echo "plasma: $(geo)"
ok "plasmashell runs with two desktops" '[ "$(geo | grep -c ":")" -ge 2 ]'
img_at() { geo | grep "^$1:" | head -1 | cut -d: -f2-; }
start_xplora "$HOME/Fotos"
act test-select '<"praia de verão.png">'; act context-menu; shot wall-menu 0.8
act test-select '<"praia de verão.png">'
act wallpaper '<int32 1>'; sleep 2.5
echo "after right: $(geo)"
ok "Screen 2 (the right one) shows the picture" 'img_at 1200 | grep -q "praia"'
ok "Screen 1 kept its own background" '! img_at 0 | grep -q "praia"'
shot wall-right 1.5
ok "and the right screen really turned red, the left did not" '[ "$(col wall-right 1800 400)" = red ] && [ "$(col wall-right 1150 15)" != red ]'
act test-select '<"montanha.png">'; act wallpaper '<int32 -1>'; sleep 2.5
echo "after all: $(geo)"
ok "All screens: both show the second picture" 'img_at 0 | grep -q montanha && img_at 1200 | grep -q montanha'
act test-select '<"praia de verão.png">'; act wallpaper '<int32 0>'; sleep 2.5
ok "Screen 1 alone, the name with spaces and accents" 'img_at 0 | grep -q "praia" && img_at 1200 | grep -q montanha'
shot wall-left 1.5
ok "and on screen the left is red, the right green" '[ "$(col wall-left 1150 15)" = red ] && [ "$(col wall-left 1800 400)" = green ]'
grep -E "CRITICAL|wallpaper" /out/xplora.log | head -5
kill $XP_PID $PL $KAM 2>/dev/null
echo "RESULT pass=$pass fail=$fail"
