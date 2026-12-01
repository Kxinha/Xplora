# Archive checks: compress to every format, passwords, extract three ways, RAR
# through the official rarlab package (served from /out as file://), browsing
# inside an archive, zip slip. Sourced inside the sandbox (tests/sandbox.sh).
#   needs /out/rarlinux-x64-723.tar.gz (the unmodified file from rarlab.com)
source /proj/tests/drive.sh
H="file://$HOME"
PASS=0; FAIL=0
ok()   { if eval "$2"; then echo "PASS $1"; PASS=$((PASS+1)); else echo "FAIL $1"; FAIL=$((FAIL+1)); fi; }
waitfor() { for i in $(seq ${3:-80}); do eval "$1" && return 0; sleep 0.1; done; return 1; }
go()  { act go "<\"$1\">"; sleep 0.7; }
sel() { act test-select "<\"$1\">"; sleep 0.3; }
dlg() { act test-dialog "<\"$1\">"; sleep 0.4; }
items() { act test-dump '<true>'; sleep 0.3; awk '/^XPDUMP/{buf=""} {buf=buf $0 "\n"} END{printf "%s", buf}' /out/xplora.log; }
title() { dump | grep -o 'dialog=.*' | sed 's/dialog=//; s/ dual=.*//; s/ svg=.*//'; }
D=$HOME/Documents
export XPLORA_RAR_URL=file:///out/rarlinux-x64-723.tar.gz

# a bigger tree so progress has something to show
mkdir -p $D/Projects/big; head -c 6000000 /dev/urandom > $D/Projects/big/blob.bin
echo "ção ü 日本" > "$D/Projects/ünïcode name.txt"

XP_BIN=${XP_BIN:-} start_xplora
sleep 1
go "$H/Documents"

for f in zip:Projects.zip 7z:Projects.7z tgz:Projects.tar.gz txz:Projects.tar.xz tzst:Projects.tar.zst; do
  fmt=${f%%:*}; out=${f#*:}
  sel Projects; act compress-to "<\"$fmt\">"
  ok "compress to $fmt" "waitfor \"[ -f $D/$out ] && bsdtar -tf $D/$out 2>/dev/null | grep -q 'ünïcode name.txt'\" 400"
done
ok "zip holds the big file intact" 'bsdtar -xOf $D/Projects.zip Projects/big/blob.bin | cmp -s - $D/Projects/big/blob.bin'
ok "tar.zst holds the big file intact" 'bsdtar -xOf $D/Projects.tar.zst Projects/big/blob.bin | cmp -s - $D/Projects/big/blob.bin'
ok "7z holds the big file intact" '7z x -so $D/Projects.7z Projects/big/blob.bin 2>/dev/null | cmp -s - $D/Projects/big/blob.bin'
act undo
ok "undo trashes the last archive" 'waitfor "[ ! -e $D/Projects.tar.zst ]"'

# Additional options: 7z with password and hidden names (7z program)
sel Projects; act compress-dialog; sleep 0.6
ok "options dialog opens" '[ "$(title)" = Compress ]'
dlg "~0:1|secret|pw1|pw1|=Create"
ok "encrypted 7z made" 'waitfor "[ -f $D/secret.7z ]" 150'
ok "7z names are hidden without password" '! 7z l -p $D/secret.7z </dev/null 2>/dev/null | grep -q blob.bin'
ok "7z opens with the password" '7z t -ppw1 $D/secret.7z >/dev/null 2>&1'
# ZIP with AES (libarchive)
sel notes.txt; act compress-dialog; sleep 0.6
dlg "~0:0|zsecret|pw2|pw2|=Create"
ok "AES zip made" 'waitfor "[ -f $D/zsecret.zip ]"'
ok "AES zip needs the password" '! 7z t -pnope $D/zsecret.zip >/dev/null 2>&1 && 7z t -ppw2 $D/zsecret.zip >/dev/null 2>&1'
ok "AES zip method" '7z l -slt $D/zsecret.zip | grep -q "Method = AES-256"'
# ZipCrypto
sel notes.txt; act compress-dialog; sleep 0.6
dlg "~2:1|zc|pw2|pw2|=Create"
ok "ZipCrypto zip made" 'waitfor "[ -f $D/zc.zip ]" && 7z l -slt $D/zc.zip | grep -q "Method = ZipCrypto"'
# mismatching passwords keep Create disabled
sel notes.txt; act compress-dialog; sleep 0.6
dlg "~0:0|bad|aaa|bbb|=Create"
ok "mismatching passwords block Create" '[ "$(title)" = Compress ] && [ ! -e $D/bad.zip ]'
dlg "=Cancel"

# RAR: first use offers the rarlab download
sel Projects; act compress-to '<"rar">'; sleep 0.6
ok "RAR asks to get RAR" '[ "$(title)" = "Get RAR support" ]'
dlg "=Download"
ok "RAR installed from the official package" 'waitfor "[ -x $HOME/.local/share/xplora/rar/rar ] && [ -f $HOME/.local/share/xplora/rar/license.txt ]" 100'
ok "RAR file made after the download" 'waitfor "[ -f $D/Projects.rar ] && 7z l $D/Projects.rar | grep -q blob.bin" 200'
sel notes.txt; act compress-dialog; sleep 0.6
dlg "~0:6|rsecret|pw3|pw3|=Create"
ok "encrypted RAR made" 'waitfor "[ -f $D/rsecret.rar ]" 100'
ok "RAR names hidden" '! 7z l -p $D/rsecret.rar </dev/null 2>/dev/null | grep -q notes.txt'

# extracting
mkdir -p $HOME/Downloads/x; cp $D/Projects.zip $D/zsecret.zip $D/secret.7z $D/rsecret.rar $D/Projects.tar.xz $HOME/Downloads/x/
go "$H/Downloads/x"
sel Projects.zip; act extract
ok "extract to folder: single top folder is not doubled" 'waitfor "[ -f $HOME/Downloads/x/Projects/big/blob.bin ] && [ ! -e $HOME/Downloads/x/Projects/Projects ]" 150'
ok "extracted file intact" 'cmp -s $HOME/Downloads/x/Projects/big/blob.bin $D/Projects/big/blob.bin'
sel Projects.tar.xz; act extract-here
ok "extract here keeps both (Projects (2))" 'waitfor "[ -f \"$HOME/Downloads/x/Projects (2)/big/blob.bin\" ]" 150'
ok "no temp folder left" '! ls -A $HOME/Downloads/x | grep -q xplora-extract'
# password: wrong then right
sel zsecret.zip; act extract; sleep 1
ok "zip password asked" '[ "$(title)" = "Enter password" ]'
dlg "wrong|=OK"; sleep 1
ok "wrong password asks again" '[ "$(title)" = "Enter password" ] && [ ! -e $HOME/Downloads/x/notes.txt ]'
dlg "pw2|=OK"
ok "zip extracted with the password" 'waitfor "[ -f $HOME/Downloads/x/notes.txt ] && cmp -s $HOME/Downloads/x/notes.txt $D/notes.txt"'
sel secret.7z; act extract; sleep 1.5
ok "7z password asked" '[ "$(title)" = "Enter password" ]'
dlg "pw1|=OK"
ok "encrypted 7z extracted" 'waitfor "[ -f $HOME/Downloads/x/Projects\ \(3\)/big/blob.bin ]" 150'
sel rsecret.rar; act extract; sleep 1.5
ok "rar password asked" '[ "$(title)" = "Enter password" ]'
dlg "pw3|=OK"
ok "encrypted RAR extracted" 'waitfor "[ -f \"$HOME/Downloads/x/notes (2).txt\" ]" 100'
# Extract all... to a chosen folder, opens it in a new tab
sel Projects.zip; act extract-all; sleep 0.6
ok "Extract all dialog" '[ "$(title)" = "Extract all" ]'
dlg "$HOME/Downloads/chosen/place|=Extract"
ok "extract all to a new folder" 'waitfor "[ -f $HOME/Downloads/chosen/place/Projects/big/blob.bin ]" 150'
ok "extract all shows the files" 'waitfor "dump | grep -q \"tabs=2 cur=file://$HOME/Downloads/chosen/place \""'
act close-tab; sleep 0.4
# several archives at once
go "$H/Downloads/x"; sel "Projects.zip|Projects.tar.xz"; act extract-all; sleep 0.6
dlg "$HOME/Downloads/multi|-Show extracted files when complete|=Extract"
ok "several archives each to its own folder" 'waitfor "[ -f $HOME/Downloads/multi/Projects/Projects/big/blob.bin ] && [ -f \"$HOME/Downloads/multi/Projects (2)/Projects/big/blob.bin\" ]" 200'

# single compressed file and zip slip
gzip -k $D/plan.md; mv $D/plan.md.gz $HOME/Downloads/x/
python3 -I -c "
import zipfile
z = zipfile.ZipFile('$HOME/Downloads/x/evil.zip', 'w')
z.writestr('../../evil.txt', 'pwned'); z.writestr('/abs.txt', 'abs'); z.writestr('ok.txt', 'fine'); z.close()"
go "$H/Downloads/x"; sel plan.md.gz; act extract-here
ok "single .gz file extracts to plan.md" 'waitfor "[ -f $HOME/Downloads/x/plan.md ] && cmp -s $HOME/Downloads/x/plan.md $D/plan.md"'
sel evil.zip; act extract
ok "zip slip blocked, good entries extracted" 'waitfor "[ -f $HOME/Downloads/x/evil/ok.txt ]" && [ ! -e $HOME/Downloads/evil.txt ] && [ ! -e $HOME/evil.txt ] && [ -f $HOME/Downloads/x/evil/abs.txt ]'

# browse inside an archive
go "$H/Downloads/x"; sel Projects.zip; act open
ok "zip opens as a folder" 'waitfor "dump | grep -q \"cur=file://$HOME/.cache/xplora/archives/[0-9a-f]* \"" 100'
ok "archive view lists the top folder" 'items | grep -q "ITEM Projects$"'
shot arc-browse 0.5
act go "<\"$HOME/Downloads/x/Projects.zip/Projects/big\">"; sleep 0.8
ok "address bar path inside an archive" 'items | grep -q "ITEM blob.bin"'
act up; sleep 0.6; act up; sleep 0.6; act up; sleep 0.8
ok "up from the archive goes next to it" 'dump | grep -q "cur=file://$HOME/Downloads/x " && dump | grep -q "sel=Projects.zip|"'

grep -iE "critical|warning" /out/xplora.log | grep -v "Theme parser" | head -5
ls -la $HOME/Downloads/x > /out/archives-ls.txt
echo "RESULT pass=$PASS fail=$FAIL"
