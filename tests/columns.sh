# 1.7.0 column manager: customizable blank/spacer column, metadata and note columns,
# reordering, width persistence and reset. Sourced inside the sandbox:
#   FX_OUT=/tmp/xplora-meta-test tests/sandbox.sh -w 1400x860 'export PATH=/out/et:$PATH; source tests/columns.sh; kill $XP_PID'
source /proj/tests/drive.sh
PASS=0; FAIL=0
ok()    { if eval "$2"; then echo "PASS $1"; PASS=$((PASS+1)); else echo "FAIL $1"; FAIL=$((FAIL+1)); dump | cut -c1-380; fi; }
field() { dump | grep -o " $1=[^ ]*" | head -1 | cut -d= -f2-; }
xset()  { python3 -I -c "import os,sys; os.setxattr(sys.argv[1], sys.argv[2], sys.argv[3].encode())" "$1" "$2" "$3"; }

T=$HOME/cols
mkdir -p "$T"
ET=$(command -v exiftool)
ffmpeg -y -v error -f lavfi -i color=c=dodgerblue:s=320x240:d=0.1 -frames:v 1 "$T/landscape.jpg"
"$ET" -q -overwrite_original -Artist="Alice" -Title="Blue Sky" "$T/landscape.jpg"
xset "$T/landscape.jpg" user.xdg.comment "Favourite photo"
echo "hello" > "$T/readme.txt"
xset "$T/readme.txt" user.xdg.comment "Project notes"

start_xplora "file://$T"
act view-mode '<6>'; sleep 0.5
ok "default columns" '[ "$(field cols)" = "Name|Date_modified|Type|Size|" ]'

# 1. One-click Add empty column
act col-add-blank; sleep 0.5
ok "blank column added after Name" '[ "$(field cols)" = "Name|(blank)|Date_modified|Type|Size|" ]'
ok "blank column default width 120" 'dump | grep -q "colw=[^ ]*blank:1:120|"'
shot cols-blank 0.5

# 2. Column manager dialog
act cols-manage; sleep 0.6
ok "Column Manager dialog opens" 'dump | grep -q "dialog=Manage Columns"'
shot cols-manager 0.6
act test-dialog '<"=Close">'; sleep 0.4

# 3. Customize blank column: rename, resize wider, resize narrower, reorder
act test-cols '<"rename|blank:1|Spacer">'; sleep 0.3
ok "blank column renamed" '[ "$(field cols)" = "Name|Spacer|Date_modified|Type|Size|" ]'
act test-cols '<"width|blank:1|240">'; sleep 0.3
ok "blank column resized wider (240)" 'dump | grep -q "colw=[^ ]*blank:1:240|"'
act test-cols '<"width|blank:1|80">'; sleep 0.3
ok "blank column resized narrower (80)" 'dump | grep -q "colw=[^ ]*blank:1:80|"'
act test-cols '<"move|blank:1|down">'; sleep 0.3
ok "blank column moved right" '[ "$(field cols)" = "Name|Date_modified|Spacer|Type|Size|" ]'

# 4. Add a second blank column (truly blank header), plus Note and Metadata columns
act test-cols '<"add-blank||110">'; sleep 0.3
act test-cols '<"add-note|Note|150">'; sleep 0.3
act test-cols '<"add-meta|Artist|Artist|120">'; sleep 0.3
act test-cols '<"add-meta|Dimensions|Composite:ImageSize|110">'; sleep 1.2
ok "all custom columns visible in order" '[ "$(field cols)" = "Name|(blank)|Date_modified|Spacer|Type|Size|Note|Artist|Dimensions|" ]'
shot cols-rich 0.6

# Open Column Manager again to inspect all custom rows visually
act cols-manage; sleep 0.6
shot cols-manager-rich 0.6
act test-dialog '<"=Close">'; sleep 0.4

# 5. Toggle extra column off and back on
act col-toggle-extra '<"blank:1">'; sleep 0.3
ok "toggle hides custom column" '[ "$(field cols)" = "Name|(blank)|Date_modified|Type|Size|Note|Artist|Dimensions|" ]'
act col-toggle-extra '<"blank:1">'; sleep 0.3
ok "toggle shows custom column again" '[ "$(field cols)" = "Name|(blank)|Date_modified|Spacer|Type|Size|Note|Artist|Dimensions|" ]'

# 6. Persistence across restart
kill $XP_PID; sleep 0.8
ok "settings.ini saved extra_cols, col_order, col_widths" 'grep -q "^extra_cols=" $HOME/.config/xplora/settings.ini && grep -q "^col_order=" $HOME/.config/xplora/settings.ini && grep -q "^col_widths=" $HOME/.config/xplora/settings.ini'
start_xplora "file://$T"
act view-mode '<6>'; sleep 0.8
ok "custom columns and order persisted after restart" '[ "$(field cols)" = "Name|(blank)|Date_modified|Spacer|Type|Size|Note|Artist|Dimensions|" ]'
ok "custom column width persisted after restart" 'dump | grep -q "colw=[^ ]*blank:1:80|" && dump | grep -q "colw=[^ ]*blank:2:110|"'

# 7. Remove one custom column, then Reset defaults
act test-cols '<"remove|blank:2">'; sleep 0.3
ok "removed blank:2" '[ "$(field cols)" = "Name|Date_modified|Spacer|Type|Size|Note|Artist|Dimensions|" ]'
act test-cols '<"reset">'; sleep 0.4
ok "reset restores default columns" '[ "$(field cols)" = "Name|Date_modified|Type|Size|" ] && [ "$(field sized)" = 0 ]'
ok "no GTK criticals in log" '! grep -q "CRITICAL" /out/xplora.log'

echo "RESULT columns: $PASS passed, $FAIL failed"
