#!/bin/bash
# Runs as the normal user "tester" inside the test VM (see tests/vm-fscomp.sh).
# Drives the installed Xplora on Xvfb through its test actions.
# usage: fscomp-user.sh <distro> <server url> <BTRFS|NORULE|ZFS|F2FS>
#   BTRFS:  the helper is allowed: Disk usage and Properties show the real size
#   NORULE: not allowed and no password window: clear message, plain sizes
#   ZFS, F2FS: what those report, no helper needed
D=$1 URL=$2 PH=$3
export XDG_RUNTIME_DIR=/run/user/$(id -u) DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$(id -u)/bus
post() { curl -fsS -m 30 -X POST --data-binary @- "$URL/r/$1" >/dev/null 2>&1 || true; }
say() { echo "$*" | post "$D.log"; }
res() { say "RESULT|$1|$2|${3:-}"; }
chk() { if eval "$2"; then res "$1" ok "${3:-}"; else res "$1" fail "${3:-} | $(du_dump | cut -c1-600)"; fi; }
LOG=/tmp/xp-$PH.log
act() { gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 \
          --method org.gtk.Actions.Activate "$1" "[${2:-}]" '{}' >/dev/null 2>&1; }
dump() { act test-dump '<false>'; sleep 0.3; grep XPDUMP $LOG | tail -1; }
du_dump() { act test-du '<"dump">'; sleep 0.3; grep '^XPDU ' $LOG | tail -1; }
du_f() { du_dump | grep -o " $1=[^ ]*" | head -1 | cut -d= -f2-; }
props() { dump | grep -o ' props=.*' | cut -d= -f2-; }
waitfor() { for i in $(seq $(( ${2:-20} * 2 ))); do eval "$1" && return 0; sleep 0.5; done; return 1; }
shot() { command -v xwd >/dev/null && xwd -root -silent -display :7 | post "$D-$PH-$1.xwd"; }
near() { awk -v a="$1" -v b="$2" -v p="${3:-1}" 'BEGIN{d=a-b; if(d<0)d=-d; exit !(d <= b*p/100 + 204800)}'; }
# "70.3_MB" (Xplora's sizes count 1024) to bytes
tobytes() { echo "$1" | awk -F_ '{m=1; if($2=="KB")m=1024; if($2=="MB")m=1048576; if($2=="GB")m=1073741824; printf "%d", $1*m}'; }
. /opt/xptest/expect

Xvfb :7 -screen 0 1400x900x24 >/dev/null 2>&1 & sleep 1
export DISPLAY=:7 GDK_BACKEND=x11 GTK_A11Y=none
command -v openbox >/dev/null && { openbox >/dev/null 2>&1 & sleep 0.5; }
xplora >$LOG 2>&1 &
waitfor 'dump | grep -q XPDUMP' 30 || { res "Xplora $PH starts" fail "$(tail -c 300 $LOG)"; exit 1; }

case $PH in
BTRFS)
  read -r EZD EZU <<< "$EZ"; read -r END ENU <<< "$EN"
  act du-at "<\"file://$C\">"
  chk "Disk usage finishes" "waitfor '[ \"\$(du_f done)\" = 1 ]' 60"
  chk "btrfs seen, helper used and worked" "[ \"\$(du_f fskind) \$(du_f use_helper) \$(du_f helper) \$(du_f err)\" = '1 1 1 -' ]"
  A=$(du_f algo)
  chk "zstd on disk = compsize (exact)" "[ \"\${A%%,*}\" = $EZD ]" "xplora $A, compsize $EZD"
  chk "zstd uncompressed = compsize (exact)" "[ \"\$(echo $A | cut -d, -f2)\" = $EZU ]" "xplora $A, compsize $EZU"
  S=$(du_f size)
  chk "total = compressed + plain + the unreadable file" "near $S $((EZD + END + SB)) 1" "size $S expected $((EZD + END + SB))"
  chk "method named (zstd)" "[[ \"\$(du_f method)\" == zstd* ]]" "$(du_f method)"
  chk "Real size switch shown and on" "[ \"\$(du_f realvis) \$(du_f real)\" = '1 1' ]"
  act test-du '<"view 3">'; sleep 1
  OV=$(du_f ov)
  chk "Overview: compression saves, per method" "[[ \"\$OV\" == *Compression_saves* && \"\$OV\" == *zstd* ]]" "$(echo "$OV" | cut -c1-300)"
  shot overview
  act test-du '<"view 2">'; sleep 1; shot map
  act test-du '<"view 0">'; sleep 1; shot treemap
  # plain sizes when switched off, like du
  act test-du '<"real 0">'
  chk "switched off: plain sizes" "waitfor '[ \"\$(du_f done) \$(du_f use_helper)\" = \"1 0\" ]' 60"
  P=$(du_f size); DU=$(( $(du -sB1 $C 2>/dev/null | cut -f1) ))
  chk "switched off: size = du" "near $P $DU 1" "xplora $P du $DU"
  chk "switched off: bigger than the real size" "[ $P -gt $S ]" "$P vs $S"
  act test-du '<"real 1">'
  chk "switched on again" "waitfor '[ \"\$(du_f done) \$(du_f use_helper) \$(du_f size)\" = \"1 1 $S\" ]' 60" "$(du_f size)"
  # Properties
  act properties-at "<\"file://$C\">"
  chk "Properties: zstd on btrfs with the real size" "waitfor '[[ \"\$(props)\" == zstd_on_btrfs* && \"\$(props)\" == *after_btrfs_compression* ]]' 30" "$(props)"
  sleep 0.5; shot props-folder
  act properties-at "<\"file://$C/text/lines.txt\">"
  chk "Properties of one file: saves most of it" "waitfor '[[ \"\$(props)\" =~ ^zstd_on_btrfs:.*saves_9[0-9]% ]]' 30" "$(props)"
  act properties-at "<\"file://$C/bin/random.bin\">"
  chk "Properties of random data: stored as it is" "waitfor '[[ \"\$(props)\" == None,_these_files_are_stored_as_they_are* ]]' 30" "$(props)"
  ;;
NORULE)
  act du-at "<\"file://$C\">"
  chk "no rule: Disk usage finishes anyway" "waitfor '[ \"\$(du_f done)\" = 1 ]' 60"
  chk "no rule: tried, not allowed, plain sizes" "[ \"\$(du_f use_helper) \$(du_f helper)\" = '1 0' ] && [[ \"\$(du_f err)\" == not_allowed* ]]" "$(du_f err)"
  P=$(du_f size); DU=$(( $(du -sB1 $C 2>/dev/null | cut -f1) ))
  chk "no rule: size = du" "near $P $DU 1" "xplora $P du $DU"
  act test-du '<"view 3">'; sleep 1
  OV=$(du_f ov)
  chk "no rule: Overview explains" "[[ \"\$OV\" == *not_allowed* ]]" "$(echo "$OV" | cut -c1-400)"
  shot overview
  act properties-at "<\"file://$C\">"
  chk "no rule: Properties says not allowed, offers the button" "waitfor '[[ \"\$(props)\" == *Not_allowed* && \"\$(props)\" == *\|1 ]]' 30" "$(props)"
  act test-props-ask
  chk "no rule: the button asks again, still a clear answer" "waitfor '[[ \"\$(props)\" == *Not_allowed* ]]' 30" "$(props)"
  sleep 0.5; shot props
  ;;
SFTP)
  # logged in as root: measured on the server right away
  act properties-at "<\"file://$GR\">"
  chk "SFTP as root: btrfs real size from the server" "waitfor '[[ \"\$(props)\" == zstd_on_btrfs_on_localhost:* && \"\$(props)\" == *after_btrfs_compression* ]]' 60" "$(props)"
  B=$(props | sed -n 's/.*|[0-9.]*_[KMG]B_(\([0-9,]*\)_bytes),_after.*/\1/p' | tr -d ,)
  chk "SFTP as root: size on disk = the helper as root, exact" "[ \"$B\" = $ROOTDISK ]" "xplora $B helper $ROOTDISK"
  chk "SFTP: free space of the server's drive shown" "waitfor '[[ \"\$(dump | grep -o \" pfree=[^ ]*\")\" == *_free_of_* ]]' 30" "$(dump | grep -o ' pfree=[^ ]*')"
  sleep 0.5; shot props-sftp-root
  # logged in as a user: the button, then sudo -n
  act properties-at "<\"file://$GT\">"
  chk "SFTP as user: needs root there, offers the button" "waitfor '[[ \"\$(props)\" == *on_btrfs_on_localhost*needs_root_there*\|1 ]]' 60" "$(props)"
  act test-props-ask
  chk "SFTP as user: the button uses sudo -n, real size" "waitfor '[[ \"\$(props)\" == zstd_on_btrfs_on_localhost:* && \"\$(props)\" == *after_btrfs_compression* ]]' 60" "$(props)"
  sleep 0.5; shot props-sftp-sudo
  ;;
ZFS)
  C=/mnt/zp/cdata
  act du-at "<\"file://$C\">"
  chk "ZFS: Disk usage finishes" "waitfor '[ \"\$(du_f done)\" = 1 ]' 60"
  chk "ZFS seen, no helper needed" "[ \"\$(du_f fskind) \$(du_f use_helper) \$(du_f realvis)\" = '2 0 0' ]"
  chk "ZFS: method named" "[[ \"\$(du_f method)\" == zstd* ]]" "$(du_f method)"
  P=$(du_f size); DU=$(( $(du -sB1 $C 2>/dev/null | cut -f1) )); AP=$(du_f apparent)
  chk "ZFS: size = du (already compressed)" "near $P $DU 1" "xplora $P du $DU"
  chk "ZFS: far below the plain size" "[ \$((P * 2)) -lt $AP ]" "size $P apparent $AP"
  act test-du '<"view 3">'; sleep 1; shot overview
  act properties-at "<\"file://$C\">"
  chk "ZFS: Properties says how much smaller" "waitfor '[[ \"\$(props)\" == zstd*smaller_on_disk* ]]' 30" "$(props)"
  SM=$(tobytes "$(props | sed -n 's/.*,_\([0-9.]*_[KMG]B\)_smaller_on_disk.*/\1/p')")
  chk "ZFS: Properties saved = plain size - size on disk (hard link once)" "near $SM $((AP - P)) 2" "xplora $SM expected about $((AP - P))"
  sleep 0.5; shot props
  ;;
F2FS)
  C=/mnt/f2/cdata
  act du-at "<\"file://$C\">"
  chk "F2FS: Disk usage finishes" "waitfor '[ \"\$(du_f done)\" = 1 ]' 60"
  chk "F2FS seen" "[ \"\$(du_f fskind) \$(du_f use_helper)\" = '3 0' ]"
  chk "F2FS: method named" "[[ \"\$(du_f method)\" == zstd* ]]" "$(du_f method)"
  act test-du '<"view 3">'; sleep 1; shot overview
  act properties-at "<\"file://$C\">"
  chk "F2FS: Properties counts the compressed files" "waitfor '[[ \"\$(props)\" == zstd*on_F2FS:_${F2N}_compressed_file* ]]' 30" "$(props) expected $F2N files, $F2S blocks"
  SV=$(tobytes "$(props | sed -n 's/.*files,_\([0-9.]*_[KMG]B\)_saved.*/\1/p')")
  chk "F2FS: Properties saved = what F2FS says (4 KB blocks)" "near $SV $((F2S * 4096)) 1" "xplora $SV f2fs $((F2S * 4096))"
  sleep 0.5; shot props
  ;;
esac
chk "no GTK warnings ($PH)" "! grep -E 'CRITICAL|WARNING' $LOG | grep -v -e portal -e gdk_frame_timings_submitted" "$(grep -E 'CRITICAL|WARNING' $LOG | grep -v -e portal -e gdk_frame_timings_submitted | head -2)"
pkill -x xplora; kill %2 %1 2>/dev/null
exit 0
