#!/bin/bash
# Runs as the normal user "tester" inside the test VM (see tests/vm-mount.sh).
# Drives the installed Xplora on Xvfb through its test actions, like a click.
# usage: user.sh <distro> <server url> <A|B|C>
#   A: no password window can be shown (no polkit agent): clear message, nothing changed
#   B: allowed (as after typing the password): mount with write access and fstab
#   C: after the restart: what fstab mounted, and "Stop mounting at every start"
D=$1 URL=$2 PH=$3
# the session bus of the user's systemd (root.sh turns lingering on)
export XDG_RUNTIME_DIR=/run/user/$(id -u) DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$(id -u)/bus
post() { curl -fsS -m 30 -X POST --data-binary @- "$URL/r/$1" >/dev/null 2>&1 || true; }
say() { echo "$*" | post "$D.log"; }
res() { say "RESULT|$1|$2|${3:-}"; }
chk() { if eval "$2"; then res "$1" ok "${3:-}"; else res "$1" fail "${3:-} | $(dump | grep -o ' cur=[^ ]*\| mstat=[^ ]*\| vols=[^ ]*' | tr '\n' ' ')"; fi; }
LOG=/tmp/xp-$PH.log
act() { gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 \
          --method org.gtk.Actions.Activate "$1" "[${2:-}]" '{}' >/dev/null 2>&1; }
dump() { act test-dump '<true>'; sleep 0.3; grep XPDUMP $LOG | tail -1; }
field() { dump | grep -o " $1=[^ ]*" | head -1 | cut -d= -f2-; }
vol() { field vols | tr ';' '\n' | grep "^$1,"; }      # dev,label,fstype,mount,boot
mnt() { vol $1 | cut -d, -f4; }
boot() { vol $1 | cut -d, -f5; }
waitfor() { for i in $(seq $(( ${2:-20} * 2 ))); do eval "$1" && return 0; sleep 0.5; done; return 1; }
shot() { [ "$D" = ubuntu ] && xwd -root -silent -display :7 | post "$D-$PH-$1.xwd"; }

Xvfb :7 -screen 0 1280x800x24 >/dev/null 2>&1 & sleep 1
export DISPLAY=:7 GDK_BACKEND=x11 GTK_A11Y=none
command -v openbox >/dev/null && { openbox >/dev/null 2>&1 & sleep 0.5; }
xplora >$LOG 2>&1 &
waitfor 'dump | grep -q XPDUMP' 30 || { res "Xplora $PH starts" fail "$(tail -c 300 $LOG)"; exit 1; }
chk "Xplora talks to UDisks2 ($PH)" "waitfor '[ \"\$(field udisks)\" = 1 ]' 20"
say "vols $PH: $(field vols)"

case $PH in
A)
  chk "lists Novo Volume (NTFS) as not mounted" "[ \"\$(vol /dev/vdb1)\" = '/dev/vdb1,Novo_Volume,ntfs,-,0' ]"
  chk "lists PENDRIVE (exFAT) as not mounted" "[ \"\$(vol /dev/vdb2)\" = '/dev/vdb2,PENDRIVE,exfat,-,0' ]"
  chk "lists Dados Linux (ext4) as not mounted" "[ \"\$(vol /dev/vdb3)\" = '/dev/vdb3,Dados_Linux,ext4,-,0' ]"
  chk "unlabeled NTFS named like Dolphin (partition name)" "[ \"\$(vol /dev/vdb5)\" = '/dev/vdb5,Basic_data_partition,ntfs,-,0' ]"
  chk "EFI partition not listed" "[ -z \"\$(vol /dev/vdb4)\" ]"
  chk "Windows recovery partition not listed" "[ -z \"\$(vol /dev/vdb6)\" ]"
  chk "sidebar marks them (4 or more rows)" "[ \"\$(field sideunmounted)\" -ge 4 ]" "rows $(field sideunmounted)"
  act go '<"xplora:thispc">'; sleep 1.5; shot thispc
  act mount-vol '<"/dev/vdb3">'; sleep 1.5; shot dialog
  act test-dialog '<"=Mount">'
  chk "says no password window could be shown" "waitfor '[[ \"\$(field mstat)\" == No_password_window* ]]' 40" "$(field mstat)"
  shot noagent
  act test-dialog '<"=Cancel">'; sleep 0.5
  chk "drive still not mounted" "[ \"\$(mnt /dev/vdb3)\" = - ]"
  K=/lib/modules/$(uname -r)
  if ! { grep -qw ntfs3 /proc/filesystems || [ -d $K/kernel/fs/ntfs3 ] || grep -qs /ntfs3.ko $K/modules.builtin ||
         command -v ntfs-3g >/dev/null || [ -x /usr/sbin/ntfs-3g ] || [ -x /usr/bin/ntfs-3g ]; }; then
    say "no NTFS driver on this system yet"
    act mount-vol '<"/dev/vdb1">'; sleep 1; act test-dialog '<"=Mount">'
    chk "no NTFS driver: says to install ntfs-3g" "waitfor '[[ \"\$(field mstat)\" == This_system_cannot_open_NTFS* ]]' 10" "$(field mstat)"
    act test-dialog '<"=Cancel">'; sleep 0.5
  fi
  ;;
B)
  # NTFS: the defaults (write access, every start)
  act mount-vol '<"/dev/vdb1">'; sleep 1; act test-dialog '<"=Mount">'
  chk "NTFS mounted in /mnt/Novo_Volume" "waitfor '[ \"\$(mnt /dev/vdb1)\" = /mnt/Novo_Volume ]' 60" "$(field mstat)"
  chk "NTFS marked for every start" "[ \"\$(boot /dev/vdb1)\" = 1 ]"
  chk "the tab opened the drive" "waitfor '[ \"\$(field cur)\" = file:///mnt/Novo_Volume ]' 5" "cur $(field cur)"
  chk "NTFS writable by the user" "touch /mnt/Novo_Volume/novo.txt && rm /mnt/Novo_Volume/novo.txt && [ -f /mnt/Novo_Volume/leia.txt ]" "$(findmnt -no FSTYPE,OPTIONS /mnt/Novo_Volume)"
  shot ntfs
  # exFAT: only now, not at every start
  act mount-vol '<"/dev/vdb2">'; sleep 1; act test-dialog '<"-Mount it at every start|=Mount">'
  chk "exFAT mounted for the user (no fstab)" "waitfor '[[ \"\$(mnt /dev/vdb2)\" == */PENDRIVE ]]' 60" "$(mnt /dev/vdb2) $(field mstat)"
  chk "exFAT not marked for every start" "[ \"\$(boot /dev/vdb2)\" = 0 ]"
  P=$(mnt /dev/vdb2)
  chk "exFAT writable by the user" "touch '$P/x.txt' && rm '$P/x.txt'" "$(findmnt -no OPTIONS "$P")"
  # ext4 owned by root, with "also the files already on it"
  act mount-vol '<"/dev/vdb3">'; sleep 1; act test-dialog '<"+Also the files and folders already on it|=Mount">'
  chk "ext4 mounted in /mnt/Dados_Linux" "waitfor '[ \"\$(mnt /dev/vdb3)\" = /mnt/Dados_Linux ]' 60" "$(field mstat)"
  chk "ext4 top folder is the user's" "waitfor '[ \"\$(stat -c %U /mnt/Dados_Linux)\" = tester ]' 20" "$(stat -c %U /mnt/Dados_Linux)"
  chk "ext4 old files are the user's too" "waitfor '[ \"\$(stat -c %U /mnt/Dados_Linux/old/file.txt)\" = tester ]' 10"
  chk "ext4 writable by the user" "touch /mnt/Dados_Linux/novo.txt && echo y >> /mnt/Dados_Linux/old/file.txt"
  # menu "Mount at every start" on a drive that stays unmounted, off and on again
  act boot-mount '<"/dev/vdb5">'
  chk "menu: unlabeled NTFS set for every start" "waitfor '[ \"\$(boot /dev/vdb5)\" = 1 ]' 30"
  chk "it stays unmounted now" "[ \"\$(mnt /dev/vdb5)\" = - ]"
  act boot-mount '<"/dev/vdb5">'
  chk "menu: Stop mounting at every start" "waitfor '[ \"\$(boot /dev/vdb5)\" = 0 ]' 30"
  act boot-mount '<"/dev/vdb5">'
  waitfor '[ "$(boot /dev/vdb5)" = 1 ]' 30
  # unmount through UDisks
  act go '<"xplora:thispc">'; sleep 1
  act unmount-vol '<"/dev/vdb2">'
  chk "Unmount" "waitfor '[ \"\$(mnt /dev/vdb2)\" = - ]' 30"
  chk "sidebar marks PENDRIVE again" "waitfor '[ \"\$(field sideunmounted)\" -ge 2 ]' 5" "rows $(field sideunmounted)"
  sleep 1; shot thispc-after
  chk "no GTK warnings ($PH)" "! grep -E 'CRITICAL|WARNING' $LOG | grep -v -e portal -e gdk_frame_timings_submitted" "$(grep -E 'CRITICAL|WARNING' $LOG | grep -v -e portal -e gdk_frame_timings_submitted | head -2)"
  ;;
C)
  chk "after restart: Novo Volume mounted and marked" "[ \"\$(vol /dev/vdb1 | cut -d, -f4,5)\" = /mnt/Novo_Volume,1 ]"
  chk "after restart: Dados Linux mounted and marked" "[ \"\$(vol /dev/vdb3 | cut -d, -f4,5)\" = /mnt/Dados_Linux,1 ]"
  chk "after restart: unlabeled NTFS mounted" "[ \"\$(vol /dev/vdb5 | cut -d, -f4,5)\" = /mnt/Basic_data_partition,1 ]"
  chk "after restart: PENDRIVE still offered" "[ \"\$(mnt /dev/vdb2)\" = - ]"
  act boot-mount '<"/dev/vdb5">'
  chk "Stop mounting at every start on a mounted drive" "waitfor '[ \"\$(boot /dev/vdb5)\" = 0 ]' 30"
  chk "no GTK warnings ($PH)" "! grep -E 'CRITICAL|WARNING' $LOG | grep -v -e portal -e gdk_frame_timings_submitted" "$(grep -E 'CRITICAL|WARNING' $LOG | grep -v -e portal -e gdk_frame_timings_submitted | head -2)"
  ;;
L)
  # lightness: the same Xplora with and without the drive list (XPLORA_NO_UDISKS), This PC open, 4 drives listed
  measure() {
    act go '<"xplora:thispc">'; sleep 4
    local pid; pid=$(pgrep -n -x xplora)
    local t0; t0=$(awk '{print $14+$15}' /proc/$pid/stat); sleep 10
    local t1; t1=$(awk '{print $14+$15}' /proc/$pid/stat)
    local pss; pss=$(awk '/^Pss:/{print $2}' /proc/$pid/smaps_rollup)
    local thr; thr=$(ls /proc/$pid/task | wc -l)
    echo "pss_kb=$pss idle_ticks_10s=$((t1 - t0)) threads=$thr"
  }
  # alternate, so a warm cache or the first start does not favour one side
  restart() {
    pkill -x xplora; sleep 1
    env "$@" xplora >$LOG.2 2>&1 &
    waitfor 'gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Describe go >/dev/null 2>&1' 20
    sleep 1
  }
  for round in 1 2 3; do
    [ $round = 1 ] || restart XP_X=1
    say "LIGHT|with drive list|$(measure)"
    restart XPLORA_NO_UDISKS=1
    say "LIGHT|without (XPLORA_NO_UDISKS)|$(measure)"
  done
  pkill -x xplora
  ;;
esac
pkill -x xplora; kill %3 %2 %1 2>/dev/null
exit 0
