# Walks through the busy corners (disk usage, search left halfway, previews,
# duplicates, Properties, dual pane, closing windows with things open) and
# checks Xplora survives. Best with a sanitizer build:
#   meson setup build-asan -Db_sanitize=address -Db_lundef=false && ninja -C build-asan
#   XP_BIN=/proj/build-asan/xplora ... source tests/stress.sh
source /proj/tests/drive.sh
PASS=0; FAIL=0
alive() { sleep "${2:-0.5}"; if kill -0 $XP_PID 2>/dev/null; then echo "PASS $1"; PASS=$((PASS+1)); else echo "FAIL $1"; FAIL=$((FAIL+1)); echo "RESULT stress: $PASS passed, $FAIL failed"; exit 1; fi; }
D=$HOME/Documents; P=$HOME/Pictures
mkdir -p $D/deep/a/b/c $D/many $D/dup; for i in $(seq 400); do echo $i > $D/many/f$i.log; done
head -c 200000 /dev/urandom > $D/dup/one.bin; cp $D/dup/one.bin $D/dup/two.bin; ln $D/dup/one.bin $D/dup/hard.bin
printf 'caf\xe9 com \xc3\xa9 acentu\xc3\xa7\xc3\xa3o palavra' > $D/latin.txt
printf 'x' > "$D/$(printf 'bad\xffname.txt')"
head -c 600000 /dev/zero | tr '\0' 'a' > $D/seam.txt; printf 'agulha\xc3\xa7' | dd of=$D/seam.txt bs=1 seek=262140 conv=notrunc 2>/dev/null
ffmpeg -y -v error -f lavfi -i "color=c=red:s=80x100" -f lavfi -i "color=c=blue:s=80x100" -filter_complex hstack -frames:v 1 $P/turned.jpg
exiftool -q -overwrite_original -Orientation#=6 $P/turned.jpg
ffmpeg -y -v error -f lavfi -i "color=c=red:s=80x100" -f lavfi -i "color=c=blue:s=80x100" -filter_complex hstack -frames:v 1 $P/plain.jpg
echo notapicture > $P/broken.jpg
XP_BIN=${XP_BIN:-} start_xplora "file://$D"
# the icons and the font written to the run time folder must not be empty
n=$(find $XDG_RUNTIME_DIR/xplora -name '*.svg' -size +0 | wc -l); f=$(find $XDG_RUNTIME_DIR/xplora -name '*.ttf' -size +0 | wc -l); z=$(find $XDG_RUNTIME_DIR/xplora -type f -size 0 | wc -l)
if [ $n -ge 30 ] && [ $f = 3 ] && [ $z = 0 ]; then echo "PASS icons and font written"; PASS=$((PASS+1)); else echo "FAIL icons and font written ($n $f $z)"; FAIL=$((FAIL+1)); fi
act toggle-preview
for f in "file://$P" "file://$HOME/Videos" "file://$HOME/Music" "file://$D"; do
  act go "<\"$f\">"; sleep 0.5; act select-all; sleep 0.3
  for n in plain.jpg turned.jpg broken.jpg clip.mp4 song.mp3 report.pdf notes.txt latin.txt; do act test-select "<\"$n\">"; sleep 0.25; done
done; alive "previews"
act go "<\"file://$P\">"; act view-mode '<3>'; sleep 0.3; act test-select '<"turned.jpg">'; shot stress-turned 1.5
act test-select '<"broken.jpg">'; act quick-look; sleep 1; dump | grep -o "ql[a-z]*=[^ ]*" | tr '\n' ' '; alive "broken picture in Quick Look"
act quick-look; act test-select '<"turned.jpg">'; act quick-look; shot stress-ql 1.2; act quick-look
act image '<"rotate-right">'; alive "rotate" 1.5; shot stress-rotated 1
act go "<\"file://$HOME/Videos\">"; sleep 0.5; act test-select '<"clip.mp4">'; act toggle-preview; alive "preview hidden while it plays" 3
act go "<\"file://$D\">"; sleep 0.4
n_of() { dump | sed 's/.* items=\([0-9]*\).*/\1/'; }
q() { act go "<\"xplora:search?root=file%3A%2F%2F${D//\//%2F}&q=$1\">"; sleep 1.4; n_of; }
want() { local g; g=$(q "$2"); if [ "$g" = "$3" ]; then echo "PASS search $1"; PASS=$((PASS+1)); else echo "FAIL search $1: got $g"; FAIL=$((FAIL+1)); fi; }
want "by name" 'f39' 11
want "in the text, over the seam of two pieces" 'content%3Aagulha' 1
want "accents in a file that is not UTF-8" 'content%3Aacentu%C3%A7%C3%A3o' 1
want "accents on the seam" 'content%3Aagulha%C3%A7' 1
want "broken regex finds nothing" 'regex%3A%5B' 0
want "regex" 'regex%3A%5Ef1.%5C.log%24' 10
for i in 1 2 3 4; do act go '<"xplora:search?root=file%3A%2F%2F%2Fusr&q=a">'; sleep 0.15; act go "<\"file://$D\">"; sleep 0.1; done; alive "search left halfway" 2
act go "<\"xplora:du?file://$D\">"; alive "disk usage" 1.2
act zoom-in 2>/dev/null; act go '<"xplora:du?file:///usr/share">'; sleep 0.1; act go "<\"xplora:du?file://$D\">"; alive "two scans in a row" 1.5; shot stress-du
act go-new-tab '<"xplora:du?file:///usr">'; sleep 0.1; act close-tab; alive "closed while scanning" 2
act go "<\"file://$D\">"; sleep 0.4; act find-dupes; alive "duplicates" 1.5; act test-dialog '<"=Keep newest">'; alive "duplicates picked" 0.4
act select-all; act properties; sleep 0.3; act test-dialog '<"#Metadata">'; alive "Properties of everything"
act test-select '<"notes.txt">'; act properties; sleep 0.2; for t in Permissions Hashes Metadata Details; do act test-dialog "<\"#$t\">"; done; alive "Properties pages" 1
act options; sleep 0.4; alive "Options"
act select-all; act bulk-rename; alive "bulk rename with a name that is not UTF-8" 0.8
act dual-pane; sleep 0.4; act dual-pane; act dual-pane; sleep 0.2; act close-tab; alive "dual pane on and off"
act go-new-tab "<\"file://$P\">"; act go-new-tab "<\"file://$D/many\">"; sleep 0.3; act tree-expand-all; act select-all; act prev-tab; act close-tab; alive "tabs"
act new-window; sleep 0.6; act new-text; sleep 0.2; act undo; sleep 0.3; act redo; alive "undo and redo"
act quit 2>/dev/null || true; for i in $(seq 60); do kill -0 $XP_PID 2>/dev/null || break; sleep 0.1; done
if wait $XP_PID; then echo "PASS closes clean"; PASS=$((PASS+1)); else echo "FAIL closes clean ($?)"; FAIL=$((FAIL+1)); fi
for w in CRITICAL WARNING "runtime error" AddressSanitizer; do grep -h "$w" /out/xplora.log /out/asan* 2>/dev/null | grep -v GVFS | sort | uniq -c | sed 's/^/LOG /' | head -8; done
echo "RESULT stress: $PASS passed, $FAIL failed"
