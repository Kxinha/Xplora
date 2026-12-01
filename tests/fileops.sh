# File operation checks driven through D-Bus. Sourced inside the sandbox.
# Every step looks at the real file system afterwards and prints PASS or FAIL.
source /proj/tests/drive.sh
H="file://$HOME"
PASS=0; FAIL=0
ok()   { if eval "$2"; then echo "PASS $1"; PASS=$((PASS+1)); else echo "FAIL $1"; FAIL=$((FAIL+1)); fi; }
waitfor() { for i in $(seq 50); do eval "$1" && return 0; sleep 0.1; done; return 1; }
go()  { act go "<\"$1\">"; sleep 0.7; }
sel() { act test-select "<\"$1\">"; sleep 0.3; }
TRASH="$HOME/.local/share/Trash"

XP_BIN=${XP_BIN:-} start_xplora
sleep 1

# copy and paste into another folder, then undo
go "$H/Documents"; sel notes.txt; act copy; sleep 0.3
go "$H/Downloads"; act paste
ok "copy to other folder" 'waitfor "[ -f $HOME/Downloads/notes.txt ] && cmp -s $HOME/Downloads/notes.txt $HOME/Documents/notes.txt"'
act undo
ok "undo copy sends the copy to the Recycle Bin" 'waitfor "[ ! -e $HOME/Downloads/notes.txt ] && [ -f $TRASH/files/notes.txt ]"'
ok "original still there after undo" '[ -f $HOME/Documents/notes.txt ]'

# paste in the same folder makes a Windows style copy name
go "$H/Documents"; sel plan.md; act copy; sleep 0.3; act paste
ok "paste in same folder gives plan - Copy.md" 'waitfor "[ -f \"$HOME/Documents/plan - Copy.md\" ]"'
act paste
ok "second paste gives plan - Copy (2).md" 'waitfor "[ -f \"$HOME/Documents/plan - Copy (2).md\" ]"'

# cut and paste moves, undo moves it back
go "$H/Documents"; sel report.pdf; act cut; sleep 0.3
go "$H/Downloads"; act paste
ok "cut and paste moves" 'waitfor "[ -f $HOME/Downloads/report.pdf ] && [ ! -e $HOME/Documents/report.pdf ]"'
act undo
ok "undo move puts it back" 'waitfor "[ -f $HOME/Documents/report.pdf ] && [ ! -e $HOME/Downloads/report.pdf ]"'

# new folder, Escape keeps the default name
go "$H/Downloads"; act new-folder; sleep 0.8
ok "new folder created" 'waitfor "[ -d \"$HOME/Downloads/New folder\" ]"'
act new-folder; sleep 0.8
ok "second new folder gets (2)" 'waitfor "[ -d \"$HOME/Downloads/New folder (2)\" ]"'
act undo
ok "undo new folder" 'waitfor "[ ! -e \"$HOME/Downloads/New folder (2)\" ]"'
act redo
ok "redo new folder" 'waitfor "[ -d \"$HOME/Downloads/New folder (2)\" ]"'

# recycle and restore
go "$H/Documents"; sel plan.md; act delete
ok "delete sends to Recycle Bin" 'waitfor "[ ! -e $HOME/Documents/plan.md ] && [ -f $TRASH/files/plan.md ] && grep -q Path= $TRASH/info/plan.md.trashinfo"'
go "xplora:trash"; sleep 0.5; dump
sel plan.md; act restore
ok "restore from Recycle Bin" 'waitfor "[ -f $HOME/Documents/plan.md ] && [ ! -e $TRASH/files/plan.md ] && [ ! -e $TRASH/info/plan.md.trashinfo ]"'
go "$H/Documents"; sel "plan - Copy.md"; act delete; sleep 0.5
act undo
ok "undo delete restores" 'waitfor "[ -f \"$HOME/Documents/plan - Copy.md\" ]"'

# permanent delete asks first (the dialog cannot be clicked over D-Bus, so check it shows and nothing is gone yet)
sleep 0.6; sel "plan - Copy (2).md"
ok "selection lands on the asked file" 'dump | grep -q "sel=plan - Copy (2).md|"'
act delete-permanent; shot fo-confirm 0.8
ok "Shift+Delete waits for confirmation" '[ -f "$HOME/Documents/plan - Copy (2).md" ]'

# compress and extract
go "$H/Documents"; sel Projects; act compress
ok "compress folder to zip" 'waitfor "[ -f $HOME/Documents/Projects.zip ] && bsdtar -tf $HOME/Documents/Projects.zip | grep -q ^Projects/"'
go "$H/Downloads"; sel archive.zip; act extract
ok "extract archive to its own folder" 'waitfor "[ -d $HOME/Downloads/archive ] && [ -n \"\$(ls -A $HOME/Downloads/archive)\" ]"'

# symlink
go "$H/Documents"; sel notes.txt; act create-link
ok "create shortcut makes a symlink" 'waitfor "ls -l $HOME/Documents | grep -q \"^l.*notes\""'

# conflict dialog shows when pasting over an existing file
go "$H/Documents"; sel notes.txt; act copy; sleep 0.3
mkdir -p "$HOME/Downloads/c"; echo other > "$HOME/Downloads/c/notes.txt"
go "$H/Downloads/c"; act paste; sleep 1
shot fo-conflict 0.5
ok "conflict did not overwrite silently" 'grep -q other $HOME/Downloads/c/notes.txt'

ls -la "$HOME/Documents" "$HOME/Downloads" > /out/fileops-ls.txt
echo "RESULT pass=$PASS fail=$FAIL"
