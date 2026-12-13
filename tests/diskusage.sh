# Disk usage (1.8.0): sizes like du, the four views, boxes and cushions, the
# Overview, zoom, finding a file from the Overview, the result kept for a quick
# Back and dropped (memory given back) after the tab stayed elsewhere.
# Sourced inside the sandbox:
#   FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/diskusage.sh; kill $XP_PID'
source /proj/tests/drive.sh
PASS=0; FAIL=0
ok() { if eval "$2"; then echo "PASS $1"; PASS=$((PASS+1)); else echo "FAIL $1 | ${3:-} | $(du_dump | cut -c1-400)"; FAIL=$((FAIL+1)); fi; }
du_dump() { act test-du '<"dump">'; sleep 0.3; grep '^XPDU ' /out/xplora.log | tail -1; }
f() { du_dump | grep -o " $1=[^ ]*" | head -1 | cut -d= -f2-; }
waitfor() { for i in $(seq $2); do eval "$1" && return 0; sleep 0.1; done; return 1; }
near() { awk -v a="$1" -v b="$2" -v p="${3:-1}" 'BEGIN{d=a-b; if(d<0)d=-d; exit !(d <= b*p/100 + 65536)}'; }
pss() { awk '/^Pss:/{printf "%d", $2}' /proc/$XP_PID/smaps_rollup; }

# a known tree: a big sparse file, a hard link, many small files, a deep folder
M=$HOME/Documents/dutest
mkdir -p $M/deep/a/b/c $M/many $M/media
truncate -s 1G $M/media/sparse.img
head -c 3000000 /dev/urandom > $M/media/movie.mkv
ln $M/media/movie.mkv $M/media/movie-link.mkv
for i in $(seq 300); do echo "line $i" > $M/many/f$i.txt; done
head -c 500000 /dev/urandom > $M/deep/a/b/c/hidden-deep.bin

export XPLORA_TEST_DU_KEEP=3
start_xplora "file://$HOME"
P0=$(pss)
act du-at "<\"file://$M\">"
ok "scan finishes" 'waitfor "[ \"\$(f done)\" = 1 ]" 200'
ok "not a compressing drive: no Real size switch" '[ "$(f realvis) $(f fskind)" = "0 0" ]'
DU=$(du -sB1 $M | cut -f1); S=$(f size)
ok "size on disk = du (hard link once, sparse file empty)" 'near $S $DU 1' "xplora $S du $DU"
AP=$(find $M -type f -links 1 -printf '%s\n' | awk '{s+=$1} END{print s + 3000000}')
ok "apparent size = files (hard link once)" '[ "$(f apparent)" = "$AP" ]' "xplora $(f apparent) find $AP"
ok "files counted" '[ "$(f files)" = "$(find $M ! -type d | wc -l)" ]' "xplora $(f files) find $(find $M ! -type d | wc -l)"

# views
act test-du '<"view 0">'; sleep 0.5
ok "Tree and map: list and map" '[ "$(f page) $(f list) $(f map)" = "result 1 1" ]'
shot du-treemap 0.5
act test-du '<"view 1">'; sleep 0.5
ok "Tree: list only" '[ "$(f page) $(f list) $(f map)" = "result 1 0" ]'
act test-du '<"view 2">'; sleep 0.8
ok "Map: map only" '[ "$(f page) $(f list) $(f map)" = "result 0 1" ]'
ok "map drawn with boxes" '[ "$(f rects)" -gt 300 ]' "rects $(f rects)"
shot du-map-boxes 0.5
act test-du '<"style 1">'; sleep 0.8
ok "cushions drawn" '[ "$(f style)" = 1 ] && [ "$(f rects)" -gt 300 ]' "rects $(f rects)"
shot du-map-cushions 0.5
act test-du '<"style 0">'; sleep 0.5
act test-du '<"view 3">'; sleep 0.8
OV=$(f ov)
ok "Overview page" '[ "$(f page)" = overview ] && [ "$(f ovrows)" -ge 5 ]' "rows $(f ovrows)"
ok "Overview: drive bar, sparse saving, kinds, biggest folders and files" \
   '[[ "$OV" == *Free* && "$OV" == *Space_saved* && "$OV" == *Kinds_of_files* && "$OV" == *Biggest_folders_here* && "$OV" == *Biggest_files* && "$OV" == *movie*.mkv* ]]' "$(echo $OV | cut -c1-300)"
shot du-overview 0.5
# a file from the Overview is found in the last map view
act test-du '<"ovactivate hidden-deep.bin">'; sleep 0.8
ok "Overview row opens the map at the file" '[ "$(f sel)" = hidden-deep.bin ] && [ "$(f page)" = result ] && [ "$(f view)" = 2 ]' "sel $(f sel) view $(f view)"
act test-du '<"zoom deep">'; sleep 0.5
ok "zoom into a folder" '[ "$(f zoom)" = deep ]'
ok "views and style saved" 'grep -q "^du_view=2" $HOME/.config/xplora/settings.ini && grep -q "^du_style=0" $HOME/.config/xplora/settings.ini' "$(grep du_ $HOME/.config/xplora/settings.ini | tr '\n' ' ')"

# leaving: Back within the time keeps the result, later it is dropped
N=$(f scans)
act go "<\"file://$HOME\">"; sleep 0.5
act back; sleep 0.4
ok "Back right away: the same result, no new scan" '[ "$(f done) $(f size) $(f scans)" = "1 $S $N" ]' "scans $N -> $(f scans)"
act du-at '<"file:///usr">'
ok "a big folder (/usr)" 'waitfor "[ \"\$(f done)\" = 1 ]" 300'
P1=$(pss)
act go "<\"file://$HOME\">"
sleep 5.5   # 3 s to keep, then the memory goes back (trim after 1.2 s)
ok "dropped after the tab stayed elsewhere" '[ "$(f done)" = -1 ]'
P2=$(pss)
# (a sanitizer build keeps freed memory on purpose)
[[ "${XP_BIN:-}" == *asan* ]] || ok "memory given back (PSS $((P0/1024)) MB before, $((P1/1024)) with /usr, $((P2/1024)) after)" '[ $((P2 - P0)) -lt $(( (P1 - P0) / 2 )) ]'
act back
ok "coming back scans again" 'waitfor "[ \"\$(f done)\" = 1 ]" 300'
# idle on the page
sleep 1; t0=$(awk '{print $14+$15}' /proc/$XP_PID/stat); sleep 5; t1=$(awk '{print $14+$15}' /proc/$XP_PID/stat)
ok "no CPU while idle on Disk usage" '[ $((t1 - t0)) -le 1 ]' "ticks $((t1 - t0))"
ok "no GTK criticals" '! grep -E "CRITICAL|Gtk-WARNING" /out/xplora.log' "$(grep -E 'CRITICAL|Gtk-WARNING' /out/xplora.log | head -2)"
echo "RESULT diskusage: $PASS passed, $FAIL failed"
