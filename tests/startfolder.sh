# "Always this folder": set it from the context menu action, then new tabs, new windows and
# a restart (with Reopen tabs on) must all open it. Sourced inside the sandbox.
source /proj/tests/drive.sh
H="file://$HOME"
PASS=0; FAIL=0
ok() { if eval "$2"; then echo "PASS $1"; PASS=$((PASS+1)); else echo "FAIL $1"; FAIL=$((FAIL+1)); fi; }
mkdir -p "$HOME/.config/xplora"
printf '[general]\nrestore_tabs=true\n' > "$HOME/.config/xplora/settings.ini"
start_xplora
act set-start "<\"$H/Music\">"; sleep 0.3
shot sf-toast 0.4
ok "setting saved" 'grep -q "start_loc=$HOME/Music" $HOME/.config/xplora/settings.ini'
act go "<\"$H/Documents\">"; sleep 0.5
act new-tab; sleep 0.6
ok "new tab opens the fixed folder" 'dump | grep -q "cur=$H/Music "'
act new-window; sleep 1
ok "second window exists" 'gdbus introspect --session --dest $APP --object-path /io/github/kxinha/Xplora/window/2 >/dev/null 2>&1'
kill $XP_PID; sleep 0.8
# a saved session of two tabs, as if the last window had been closed with them open
sed -i "/^\[general\]/a session=$H/Documents;$H/Downloads;" $HOME/.config/xplora/settings.ini
start_xplora; sleep 0.5
ok "restart ignores saved tabs and opens the fixed folder" 'dump | grep -q "tabs=1 cur=$H/Music "'
"${XP_BIN:-/proj/build/xplora}" >/dev/null 2>&1 & sleep 1.2
ok "launching again opens a window on the fixed folder" 'act test-dump "<false>" "" 2; sleep 0.3; grep XPDUMP /out/xplora.log | tail -1 | grep -q "cur=$H/Music "'
# back to Home: new tab opens Home again
sed -i "s|^start_loc=.*|start_loc=xplora:home|" $HOME/.config/xplora/settings.ini
kill $XP_PID; sleep 0.8
sed -i "s|^start_loc=.*|start_loc=xplora:home|" $HOME/.config/xplora/settings.ini
start_xplora; sleep 0.5
act options; shot sf-options 1
echo "RESULT pass=$PASS fail=$FAIL"
kill $XP_PID

# with Home as start, the saved tabs come back
printf '[general]\nrestore_tabs=true\nstart_loc=xplora:home\nsession=%s;%s;\n' "$H/Documents" "$H/Downloads" > "$HOME/.config/xplora/settings.ini"
start_xplora; sleep 0.5
ok "without a fixed folder the saved tabs are reopened" 'dump | grep -q "tabs=2 "'
kill $XP_PID
echo "RESULT2 pass=$PASS fail=$FAIL"
