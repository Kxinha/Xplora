# 1.7.0 expandable folders in Details. Sourced inside the sandbox (tests/sandbox.sh):
#   tests/sandbox.sh -w 1400x860 'source tests/tree.sh; kill $XP_PID'
source /proj/tests/drive.sh
PASS=0; FAIL=0
ok()   { if eval "$2"; then echo "PASS $1"; PASS=$((PASS+1)); else echo "FAIL $1"; FAIL=$((FAIL+1)); dump | cut -c1-300; fi; }
waitfor() { for i in $(seq ${2:-80}); do eval "$1" && return 0; sleep 0.1; done; return 1; }
field() { dump | grep -o " $1=[^ ]*" | head -1 | cut -d= -f2-; }
items() { dump | grep -o ' items=[0-9]*' | cut -d= -f2; }
T=$HOME/tree
mkdir -p $T/Alpha/One/Deep/Deeper $T/Alpha/Two $T/Beta/Inner $T/Gamma
for d in Alpha Alpha/One Alpha/One/Deep Alpha/One/Deep/Deeper Alpha/Two Beta Beta/Inner; do echo x > "$T/$d/file-$(basename $d).txt"; done
echo top > $T/top.txt
ln -s .. $T/Beta/loop           # a link back up: Expand all must not run around in circles
start_xplora "file://$T"
act view-mode '<6>'; sleep 0.5
ok "tree on in Details"          '[ "$(field tree)" = 1 ]'
ok "4 items at the top"          '[ "$(items)" = 4 ]'
shot tree-closed
act tree-expand-all
waitfor '[ "$(field treedepth)" = 4 ]' 60
ok "Expand all opens 4 levels"   '[ "$(field treedepth)" = 4 ]'
sleep 1
ok "every item shows (17)"       '[ "$(items)" = 17 ]'
ok "link folder not opened"      '[ "$(field treedepth)" = 4 ] && [ "$(items)" = 17 ]'
shot tree-open
act tree-classic; sleep 0.6
ok "classic look"                '[ "$(field treestyle)" = 1 ]'
shot tree-classic
act tree-classic; sleep 0.3
# work on an item inside an opened folder: delete goes to the Recycle Bin
act test-select '<"file-Deeper.txt">'; sleep 0.3
ok "nested item selected"        '[ "$(field sel)" = "file-Deeper.txt|" ]'
act delete; sleep 1.2
ok "nested item deleted"         '[ ! -e $T/Alpha/One/Deep/Deeper/file-Deeper.txt ] && ls $HOME/.local/share/Trash/files | grep -q file-Deeper'
ok "row gone from the tree"      '[ "$(items)" = 16 ]'
# new file in an opened folder shows up (folders are watched)
echo y > $T/Beta/Inner/new.txt
waitfor '[ "$(items)" = 17 ]' 40
ok "new file shows in open folder" '[ "$(items)" = 17 ]'
act tree-collapse-all; sleep 0.5
ok "Collapse all"                '[ "$(items)" = 4 ] && [ "$(field treeopen)" = 0 ]'
act test-select '<"Alpha">'; act tree-expand-selection
waitfor '[ "$(field treedepth)" = 3 ]' 60
ok "* opens only Alpha"          '[ "$(items)" = 12 ]'
act view-mode '<3>'; sleep 0.5
ok "icons: no tree, 4 items"     '[ "$(field tree)" = 0 ] && [ "$(items)" = 4 ]'
act view-mode '<6>'; sleep 0.5
ok "back in Details closed"      '[ "$(field tree)" = 1 ] && [ "$(items)" = 4 ]'
act tree; sleep 0.4
ok "option off: no tree"         '[ "$(field tree)" = 0 ]'
grep -q "tree=false" $HOME/.config/xplora/settings.ini && echo "PASS setting saved" && PASS=$((PASS+1)) || { echo "FAIL setting saved"; FAIL=$((FAIL+1)); }
act tree; sleep 0.3
echo "RESULT tree: $PASS passed, $FAIL failed"
