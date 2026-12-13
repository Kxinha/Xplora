# Properties (1.9.0): free space for folders, drives and several items, the
# real btrfs size of SFTP folders asked on the server over ssh, and View > Size.
# The server is faked: a folder named like a gvfs FUSE mount and an ssh that
# runs the remote command here with fake stat/id/sudo/compsize/findmnt.
# Sourced inside the sandbox:
#   FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/props-free-sftp.sh; kill $XP_PID'
source /proj/tests/drive.sh
PASS=0; FAIL=0
ok() { if eval "$2"; then echo "PASS $1"; PASS=$((PASS+1)); else echo "FAIL $1 | ${3:-}"; FAIL=$((FAIL+1)); fi; }
waitfor() { for i in $(seq $2); do eval "$1" && return 0; sleep 0.1; done; return 1; }
props() { dump | grep -o ' props=.*' | cut -d= -f2-; }
pfree() { dump | grep -o ' pfree=[^ ]*' | cut -d= -f2-; }
closeprops() { sleep 0.2; }   # Properties windows stay open; the dump reads the newest

# ---------------------------------------------------------------- fake server
FB=/tmp/fakebin; mkdir -p $FB
cat > /tmp/fakessh <<'EOF'
#!/bin/sh
echo "$@" > /tmp/ssh-args
for a; do last=$a; done
[ -f /tmp/fake-down ] && { echo "Permission denied (publickey)." >&2; exit 255; }
PATH=/tmp/fakebin:$PATH exec sh -c "$last"
EOF
cat > $FB/stat <<'EOF'
#!/bin/sh
[ "$1" = -f ] && { cat /tmp/fake-fs; exit 0; }
exec /usr/bin/stat "$@"
EOF
cat > $FB/id <<'EOF'
#!/bin/sh
[ "$1" = -u ] && { cat /tmp/fake-uid; exit 0; }
exec /usr/bin/id "$@"
EOF
cat > $FB/sudo <<'EOF'
#!/bin/sh
[ -f /tmp/fake-sudo ] || exit 1
shift; exec "$@"
EOF
cat > $FB/findmnt <<'EOF'
#!/bin/sh
echo "rw,relatime,compress=zstd:3,ssd,space_cache=v2,subvol=/home"
EOF
cat > $FB/compsize <<'EOF'
#!/bin/sh
echo "$@" > /tmp/compsize-args
cat <<'T'
Processed 120 files, 140 regular extents (140 refs), 3 inline.
Type       Perc     Disk Usage   Uncompressed Referenced
TOTAL       40%     41943040    104857600    104857600
none       100%     10485760     10485760     10485760
zstd        33%     31457280     94371840     94371840
T
EOF
chmod +x /tmp/fakessh $FB/*
export XPLORA_TEST_SSH=/tmp/fakessh XPLORA_TEST_REMOTE_HELPERS=/nonexistent/xplora-fscomp

S="$HOME/gvfs/sftp:host=nas.lan,user=bob,port=2222/home/bob/data"
mkdir -p "$S/sub"; echo hello > "$S/a.txt"
start_xplora "file://$HOME"

remote_props() { act properties-at "<\"file://$S\">"; }

# ---------------------------------------------------------------- free space
act properties-at "<\"file://$HOME/Documents\">"
ok "folder: free space with total and bar" 'waitfor "[[ \"\$(pfree)\" == *_free_of_*_used*\|1 ]]" 50' "$(pfree)"
shot props-free 0.3
closeprops
act properties-at "<\"file://$HOME/Documents/notes.txt\">"
ok "file: free space where it is" 'waitfor "[[ \"\$(pfree)\" == *_free_of_* ]]" 50' "$(pfree)"
closeprops
act properties-at "<\"file:///usr\">"
ok "drive (read-only /usr bind): free space" 'waitfor "[[ \"\$(pfree)\" == *_free_of_*\|1 ]]" 50' "$(pfree)"
closeprops
act properties-at "<\"file:///proc\">"
ok "virtual file system (proc): answers, no hang" 'waitfor "[[ \"\$(pfree)\" != Checking* && -n \"\$(pfree)\" ]]" 50' "$(pfree)"
closeprops

# ---------------------------------------------------------------- SFTP, btrfs, logged in as root
echo btrfs > /tmp/fake-fs; echo 0 > /tmp/fake-uid; rm -f /tmp/fake-sudo /tmp/fake-down
remote_props
ok "SFTP root: compsize numbers on the server" 'waitfor "[[ \"\$(props)\" == zstd_on_btrfs_on_nas.lan:_90.0_MB_of_data_takes_30.0_MB,_saves_67%,_120_files* ]]" 50' "$(props)"
ok "SFTP root: size on disk is the server's real size" '[[ "$(props)" == *40.0_MB*after_btrfs_compression* ]]' "$(props)"
ok "ssh gets user, port, host, BatchMode" 'grep -q -- "-o BatchMode=yes" /tmp/ssh-args && grep -q -- "-p 2222 -l bob -- nas.lan" /tmp/ssh-args' "$(cat /tmp/ssh-args | cut -c1-200)"
ok "server path from the gvfs mount" 'grep -q -- "-b /home/bob/data" /tmp/compsize-args' "$(cat /tmp/compsize-args)"
shot props-sftp-root 0.3
closeprops

# ---------------------------------------------------------------- not root: button, then sudo -n
echo 1000 > /tmp/fake-uid
remote_props
ok "SFTP user: says root is needed, offers the button" 'waitfor "[[ \"\$(props)\" == zstd_level_3_on_btrfs_on_nas.lan*needs_root_there*\|1 ]]" 50' "$(props)"
act test-props-ask
ok "button without sudo rights: clear answer" 'waitfor "[[ \"\$(props)\" == *sudo_without_a_password* ]]" 50' "$(props)"
closeprops
touch /tmp/fake-sudo
remote_props; sleep 1; act test-props-ask
ok "button with sudo -n: real size" 'waitfor "[[ \"\$(props)\" == zstd_on_btrfs_on_nas.lan:_90.0_MB* ]]" 50' "$(props)"
closeprops

# ---------------------------------------------------------------- other cases
echo ext2/ext3 > /tmp/fake-fs
remote_props
ok "server drive not btrfs: says so" 'waitfor "[[ \"\$(props)\" == None_\(ext2/ext3_on_nas.lan\)* ]]" 50' "$(props)"
closeprops
touch /tmp/fake-down
remote_props
ok "no SSH key login: explains ssh-copy-id" 'waitfor "[[ \"\$(props)\" == *ssh-copy-id* ]]" 50' "$(props)"
closeprops
rm -f /tmp/fake-down

# ---------------------------------------------------------------- View > Size

act ui-size '<1>'; sleep 0.5
ok "Smaller saved" 'grep -q "^ui_size=1" $HOME/.config/xplora/settings.ini' "$(grep ui_size $HOME/.config/xplora/settings.ini)"
shot size-smaller 0.3
act ui-size '<2>'; sleep 0.5
ok "Smallest saved" 'grep -q "^ui_size=2" $HOME/.config/xplora/settings.ini'
shot size-smallest 0.3
act ui-size '<0>'; sleep 0.5
ok "back to Normal" 'grep -q "^ui_size=0" $HOME/.config/xplora/settings.ini'

echo "RESULT props-free-sftp: $PASS passed, $FAIL failed"
