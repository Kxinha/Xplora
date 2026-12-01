# 1.2 features: folder sizes, Quick Look, Bulk rename, Open with, dual pane,
# image tools, duplicates, File Locksmith. Sourced inside the sandbox
# (tests/sandbox.sh); each check looks at the real files afterwards.
source /proj/tests/drive.sh
H="file://$HOME"
PASS=0; FAIL=0
ok()   { if eval "$2"; then echo "PASS $1"; PASS=$((PASS+1)); else echo "FAIL $1"; FAIL=$((FAIL+1)); fi; }
waitfor() { for i in $(seq ${2:-80}); do eval "$1" && return 0; sleep 0.1; done; return 1; }
go()  { act go "<\"$1\">"; sleep 0.7; }
sel() { act test-select "<\"$1\">"; sleep 0.3; }
dlg() { act test-dialog "<\"$1\">"; sleep 0.4; }
items() { act test-dump '<true>'; sleep 0.3; awk '/^XPDUMP/{buf=""} {buf=buf $0 "\n"} END{printf "%s", buf}' /out/xplora.log; }
title() { dump | grep -o 'dialog=.*' | sed 's/dialog=//; s/ dual=.*//'; }
field() { dump | grep -o " $1=[^ ]*" | head -1 | cut -d= -f2-; }
png_size() { python3 -I -c "import struct,sys; d=open(sys.argv[1],'rb').read(24); print('%dx%d' % struct.unpack('>II', d[16:24]))" "$1"; }
D=$HOME/Documents

# ---------------------------------------------------------------- fixtures
mkdir -p $HOME/fs/a_small $HOME/fs/z_big $HOME/fs/m_mid
head -c 1000 /dev/urandom > $HOME/fs/a_small/f; head -c 5000000 /dev/urandom > $HOME/fs/z_big/f
head -c 300000 /dev/urandom > $HOME/fs/m_mid/f
mkdir -p $HOME/ql
python3 -I - "$HOME/ql/doc.pdf" <<'PY'
import sys
objs = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>"]
for t in (b"Page one", b"Page two"):
    objs.append(b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Contents %d 0 R /Resources << /Font << /F1 7 0 R >> >> >>" % (len(objs) + 3))
for t in (b"Page one", b"Page two"):
    s = b"BT /F1 24 Tf 40 100 Td (" + t + b") Tj ET"
    objs.append(b"<< /Length %d >>\nstream\n" % len(s) + s + b"\nendstream")
objs.append(b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>")
out = bytearray(b"%PDF-1.4\n"); offs = []
for i, o in enumerate(objs):
    offs.append(len(out)); out += b"%d 0 obj\n" % (i + 1) + o + b"\nendobj\n"
x = len(out)
out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
for o in offs: out += b"%010d 00000 n \n" % o
out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, x)
open(sys.argv[1], "wb").write(out)
PY
ffmpeg -loglevel error -f lavfi -i testsrc=size=320x240:rate=10 -t 2 -pix_fmt yuv420p $HOME/ql/clip.webm </dev/null
ffmpeg -loglevel error -f lavfi -i sine=frequency=440 -t 2 $HOME/ql/tone.ogg </dev/null
ffmpeg -loglevel error -f lavfi -i testsrc=size=1600x1200 -frames:v 1 $HOME/ql/big.png </dev/null
printf 'hello quick look\nline two\n' > $HOME/ql/a.txt
mkdir -p $HOME/br; for i in 1 2 3; do echo $i > "$HOME/br/Photo $i.TXT"; done
mkdir -p $HOME/dup/sub $HOME/dup/other
echo "same bytes here" > $HOME/dup/a.txt; cp $HOME/dup/a.txt $HOME/dup/sub/b.txt; cp $HOME/dup/a.txt $HOME/dup/other/c.txt
echo "diff bytes here" > $HOME/dup/d.txt   # same size, other content
touch -d '2020-01-01' $HOME/dup/a.txt; touch -d '2022-01-01' $HOME/dup/sub/b.txt; touch -d '2024-01-01' $HOME/dup/other/c.txt
head -c 200000 /dev/urandom > $HOME/dup/big1.bin; cp $HOME/dup/big1.bin $HOME/dup/sub/big2.bin
# a fake app for "Open with"
mkdir -p $HOME/.local/share/applications $HOME/.local/bin
printf '#!/bin/sh\necho "$1" >> %s/opened.txt\n' "$HOME" > $HOME/.local/bin/fakeedit; chmod +x $HOME/.local/bin/fakeedit
printf '[Desktop Entry]\nType=Application\nName=Fake Editor\nExec=%s/.local/bin/fakeedit %%f\nMimeType=text/plain;\n' "$HOME" \
  > $HOME/.local/share/applications/fakeedit.desktop
update-desktop-database $HOME/.local/share/applications 2>/dev/null
head -c 4096 /dev/urandom > $HOME/ql/mystery.qqzz

XP_BIN=${XP_BIN:-} start_xplora
sleep 1

# ------------------------------------------------------------ folder sizes
go "$H/fs"; act view-mode '<6>'; sleep 0.3
act sort-by '<"size">'; act sort-desc '<true>'
ok "folder sizes: biggest folder first" 'waitfor "items | grep ITEM | head -1 | grep -q z_big" 60'
ok "folder sizes: smallest last" 'items | grep ITEM | tail -1 | grep -q a_small'
shot feat-foldersizes 0.8
act sort-desc '<false>'
ok "folder sizes: ascending" 'waitfor "items | grep ITEM | head -1 | grep -q a_small" 40'
act sort-by '<"name">'

# ------------------------------------------------------------- quick look
go "$H/ql"; sel a.txt; act quick-look; sleep 0.8
ok "quick look shows text" '[ "$(field qlkind)" = text ] && [ "$(field ql)" = a.txt ]'
shot feat-ql-text
act quick-look; sleep 0.4
ok "quick look closes again" '[ "$(field ql)" = - ]'
sel doc.pdf; act quick-look
ok "quick look shows a PDF" 'waitfor "[ \"\$(field qlkind)\" = pdf ]" 40'
shot feat-ql-pdf 1.2
act quick-look; sel big.png; act quick-look; sleep 0.8
ok "quick look shows an image" '[ "$(field qlkind)" = image ]'
act quick-look; sel clip.webm; act quick-look; sleep 0.8
ok "quick look plays video" '[ "$(field qlkind)" = media ]'
ok "the video really plays (GStreamer)" 'waitfor "field qlmedia | grep -Eq \":v1a[01]t[1-9]\"" 60'
shot feat-ql-video 1
act quick-look; sel tone.ogg; act quick-look; sleep 0.8
ok "quick look plays audio" '[ "$(field qlkind)" = media ]'
ok "the song really plays" 'waitfor "field qlmedia | grep -Eq \":v0a1t[1-9]\"" 60'
act quick-look; sleep 0.3
# media and PDF in the preview pane
act toggle-preview; sel doc.pdf; shot feat-preview-pdf 1.5; act toggle-preview

# ------------------------------------------------------------ bulk rename
go "$H/br"; sel "Photo 1.TXT|Photo 2.TXT|Photo 3.TXT"; act rename; sleep 0.6
ok "F2 on several items opens Bulk rename" '[ "$(title)" = "Bulk rename" ]'
dlg 'Photo \\d|trip_${n}|3|2|+Use regular expressions'; sleep 0.5
shot feat-bulkrename 0.3
dlg "~0:0|~1:1|=Rename"
ok "bulk rename with regex and numbering" 'waitfor "[ -f $HOME/br/trip_03.txt ] && [ -f $HOME/br/trip_04.txt ] && [ -f $HOME/br/trip_05.txt ]"'
ok "nothing else left" '[ "$(ls $HOME/br | wc -l)" = 3 ]'
act undo
ok "undo puts every name back" 'waitfor "[ -f \"$HOME/br/Photo 1.TXT\" ] && [ -f \"$HOME/br/Photo 3.TXT\" ] && [ ! -e $HOME/br/trip_03.txt ]"'
sel "Photo 1.TXT|Photo 2.TXT"; act bulk-rename; sleep 0.6
dlg "Photo 1|Photo 3|-Use regular expressions"; sleep 0.5
dlg "=Rename"; sleep 0.5
ok "a name that already exists blocks Rename" '[ "$(title)" = "Bulk rename" ] && [ -f "$HOME/br/Photo 1.TXT" ]'
dlg "=Cancel"

# --------------------------------------------------------------- open with
go "$H/Documents"; sel notes.txt; act open-with-other; sleep 0.8
ok "Choose another app opens" '[ "$(title)" = "Open with" ]'
shot feat-openwith 0.3
dlg "Fake Editor"; sleep 0.6
dlg "=Always"
ok "the chosen app opened the file" 'waitfor "grep -q notes.txt $HOME/opened.txt" 50'
ok "Always made it the default for text" 'grep -q "text/plain=fakeedit.desktop" $HOME/.config/mimeapps.list'
act open
ok "Open now uses the new default" 'waitfor "[ \$(grep -c notes.txt $HOME/opened.txt) -ge 2 ]" 50'
go "$H/ql"; sel mystery.qqzz; act open; sleep 0.8
ok "a file with no app asks which app" '[ "$(title)" = "Open with" ]'
dlg "Fake Editor"; sleep 0.6; dlg "=Just once"
ok "Just once opens it" 'waitfor "grep -q mystery.qqzz $HOME/opened.txt" 50'

# --------------------------------------------------------------- dual pane
go "$H/Documents"; act dual-pane; sleep 0.8
ok "dual pane opens on the same folder" '[ "$(field dual)" = 1 ] && [ "$(field pane)" = 1 ] && [ "$(field pane2)" = "$H/Documents" ]'
go "$H/Downloads"
ok "the right pane navigates on its own" '[ "$(field pane2)" = "$H/Downloads" ] && [ "$(field cur)" = "$H/Downloads" ]'
shot feat-dual 0.5
sel archive.zip; act pane-copy
ok "F5 copies to the other pane" 'waitfor "[ -f $D/archive.zip ] && [ -f $HOME/Downloads/archive.zip ]"'
echo move-me > $HOME/Downloads/move-me.txt; sleep 0.8; sel move-me.txt; act pane-move
ok "F6 moves to the other pane" 'waitfor "[ -f $D/move-me.txt ] && [ ! -e $HOME/Downloads/move-me.txt ]"'
act close-tab; sleep 0.5
ok "Ctrl+W in the right pane closes only the pane" '[ "$(field dual)" = 0 ] && dump | grep -q "tabs=1 cur=$H/Documents "'
act pane-copy; sleep 0.5
ok "F5 with one pane still refreshes (nothing copied)" '[ "$(ls $D | grep -c archive)" = 1 ]'

# ------------------------------------------------------------- image tools
go "$H/ql"; sel big.png; act image '<"resize-small">'
ok "resize to Small fits 854x480 keeping the shape" 'waitfor "[ -f \"$HOME/ql/big (Small).png\" ]" && [ "$(png_size "$HOME/ql/big (Small).png")" = 640x480 ]'
sel big.png; act image '<"resize-phone">'
ok "Phone preset turns its box to match the picture" 'waitfor "[ -f \"$HOME/ql/big (Phone).png\" ]" && [ "$(png_size "$HOME/ql/big (Phone).png")" = 427x320 ]'
sleep 0.8; act undo
ok "undo removes the resized copy" 'waitfor "[ ! -e \"$HOME/ql/big (Phone).png\" ]"'
sel big.png; act image '<"to-webp">'
ok "convert to WebP" 'waitfor "[ -f $HOME/ql/big.webp ] && file $HOME/ql/big.webp | grep -qi webp"'
sel big.png; act image '<"to-jpg">'
ok "convert to JPG" 'waitfor "[ -f $HOME/ql/big.jpg ] && file $HOME/ql/big.jpg | grep -qi jpeg"'
sel big.png; act image '<"rotate-right">'
ok "rotate right turns the picture in place" 'waitfor "[ \"\$(png_size $HOME/ql/big.png)\" = 1200x1600 ]"'
ok "no temp file left" '! ls -A $HOME/ql | grep -q xplora-rotate'

# --------------------------------------------------------------- duplicates
go "$H/dup"; act select-none; act find-dupes; sleep 0.6
ok "Find duplicate files opens" '[ "$(title)" = "Find duplicate files" ]'
sleep 1.5; shot feat-dupes 0.3
dlg "=Keep newest"; sleep 0.3
dlg "=Move checked to Recycle Bin"
ok "older copies go to the Recycle Bin, newest stays" 'waitfor "[ ! -e $HOME/dup/a.txt ] && [ ! -e $HOME/dup/sub/b.txt ] && [ -f $HOME/dup/other/c.txt ]"'
ok "same size but other bytes is not a duplicate" '[ -f $HOME/dup/d.txt ]'
ok "one copy of the big pair stays" '[ -f $HOME/dup/big1.bin ] || [ -f $HOME/dup/sub/big2.bin ]'
ok "the trashed copies can come back" 'ls $HOME/.local/share/Trash/files | grep -q "^a.txt$"'
dlg "=Close"

# ---------------------------------------------------------------- locksmith
sleep 600 < $D/plan.md & HOLD=$!
lock_has() { grep '^XPLOCK' /out/xplora.log | tail -1 | grep -q "[=|]$HOLD|"; }
lock_none() { grep '^XPLOCK' /out/xplora.log | tail -1 | grep -q "n=0 "; }
go "$H/Documents"; sel plan.md; act locksmith
ok "What's using this lists the program" 'waitfor lock_has 50'
shot feat-locksmith 0.3
dlg "=End task"
ok "End task stops it" 'waitfor "! kill -0 $HOLD 2>/dev/null" 50'
ok "the list refreshes to nothing" 'waitfor lock_none 50'
dlg "=Close"

grep -iE "critical|warning" /out/xplora.log | grep -v "Theme parser\|GVFS\|UDisks" | head -8
echo "RESULT pass=$PASS fail=$FAIL"
