#!/bin/bash
# Runs as root inside the test VM (see tests/vm-fscomp.sh).
# usage: fscomp-root.sh <fedora|ubuntu> <server url>
#   fedora: btrfs with zstd (the cloud image's own root), the helper against compsize
#   ubuntu: ZFS with zstd and F2FS with zstd, both in files on the root drive
D=$1 URL=$2
LOG=/var/log/xptest.log
post() { curl -fsS -m 20 -X POST --data-binary @- "$URL/r/$1" >/dev/null 2>&1 || true; }
say() { echo "$*" | tee -a $LOG | post "$D.log"; }
res() { say "RESULT|$1|$2|${3:-}"; }
chk() { if eval "$2"; then res "$1" ok "${3:-}"; else res "$1" fail "${3:-}"; fi; }
fetch() { curl -fsS -m 300 -o "$2" "$URL/files/$1"; }
H=/usr/libexec/xplora-fscomp
EXP=/opt/xptest/expect
as_tester() { su - tester -c "bash /opt/xptest/fscomp-user.sh $D $URL $*" 2>&1 | post $D-user.log; }

# the same files everywhere: text and zeros that shrink a lot, random data that
# does not, tiny files (inline on btrfs), a hard link, a copy sharing its data
# (reflink) and two things only root may read
mkdata() {
  local C=$1
  mkdir -p $C/text $C/bin $C/small $C/refl
  seq 1 3000000 > $C/text/nums.txt
  yes "Xplora shows what the drive really keeps" | head -c 16M > $C/text/lines.txt
  head -c 12M /dev/zero > $C/bin/zeros.bin
  head -c 8M /dev/urandom > $C/bin/random.bin
  for i in $(seq 40); do echo "small file $i" > $C/small/s$i.txt; done
  ln $C/text/nums.txt $C/text/nums-hardlink.txt
  cp --reflink=auto $C/text/lines.txt $C/refl/lines-copy.txt
  chown -R tester:tester $C
  seq 1 1000000 > $C/secret.txt; chmod 600 $C/secret.txt
  mkdir -m 700 $C/rootdir; seq 1 500000 > $C/rootdir/hidden.txt
  sync
}
# "disk uncompressed" of one method from compsize -b, or "0 0"
cs() { local a=$1; shift; compsize -b "$@" 2>/dev/null | awk -v a=$a '$1==a{print $3" "$4; f=1} END{if(!f) print "0 0"}'; }
# the same from the helper's sum output on stdin
hs() { awk -v a=$1 '$1=="algo" && $2==a{print $3" "$4; f=1} END{if(!f) print "0 0"}'; }
add2() { echo "$1 $2" | awk '{print $1+$3" "$2+$4}'; }

say "== $D: $(uname -r)"
mkdir -p -m 755 /opt/xptest
fetch fscomp-user.sh /opt/xptest/fscomp-user.sh; chmod 755 /opt/xptest/fscomp-user.sh
loginctl enable-linger tester

case $D in
fedora)
  fetch xplora.rpm /tmp/xplora.rpm
  dnf -y -q install compsize xorg-x11-server-Xvfb /tmp/xplora.rpm > /tmp/inst.log 2>&1
  dnf -y -q install xwd openbox >> /tmp/inst.log 2>&1   # screenshots only
  for i in $(seq 60); do [ -S /run/user/1000/bus ] && break; sleep 1; done
  chk "install Xplora, compsize, Xvfb" "command -v xplora >/dev/null && command -v compsize >/dev/null && command -v Xvfb >/dev/null" "$(tail -c 300 /tmp/inst.log | tr '\n' ' ')"
  chk "helper installed, root's, nobody else may change it" "[ \"\$(stat -c %U:%a $H)\" = root:755 ]" "$(stat -c %U:%a $H 2>&1)"
  chk "polkit action installed" "[ -f /usr/share/polkit-1/actions/io.github.kxinha.Xplora.policy ]"
  say "home: $(findmnt -no FSTYPE,OPTIONS /home), polkit $(pkcheck --version 2>/dev/null), SELinux $(getenforce 2>/dev/null)"
  if ! findmnt -no OPTIONS /home | grep -q compress; then
    mount -o remount,compress=zstd:1 /home; say "turned on compress=zstd:1"
  fi
  C=/home/tester/cdata
  mkdata $C
  btrfs filesystem sync /home >/dev/null 2>&1; sync
  say "compsize (root, everything):"; compsize $C 2>&1 | post $D.log

  # 1. as root, everything: the same numbers as compsize
  OUT=$($H sum $C)
  say "helper as root: $(echo "$OUT" | tr '\n' ';')"
  for a in zstd none; do
    chk "root: $a disk and uncompressed = compsize" "[ \"\$(echo \"\$OUT\" | hs $a)\" = \"\$(cs $a $C)\" ]" "helper $(echo "$OUT" | hs $a), compsize $(cs $a $C)"
  done
  chk "root: zstd really used (saves more than half)" "echo \"\$OUT\" | hs zstd | awk '{exit !(\$1 > 0 && \$1 * 2 < \$2)}'"
  chk "root: nothing denied" "echo \"\$OUT\" | grep -qx 'denied 0'"
  F=$C/text/nums.txt
  chk "root: one file = compsize" "[ \"\$($H sum $F | hs zstd)\" = \"\$(cs zstd $F)\" ]" "helper $($H sum $F | hs zstd), compsize $(cs zstd $F)"

  # 2. with the user's identity (what pkexec gives): what the user may not read
  #    is not looked into, the secret file counts with its plain size
  READ="$C/text $C/bin $C/small $C/refl"
  SB=$(( $(stat -c %b $C/secret.txt) * 512 )); SS=$(stat -c %s $C/secret.txt)
  UOUT=$(PKEXEC_UID=1000 $H sum $C)
  say "helper as the user: $(echo "$UOUT" | tr '\n' ';')"
  chk "user: zstd = compsize of what the user can read" "[ \"\$(echo \"\$UOUT\" | hs zstd)\" = \"\$(cs zstd $READ)\" ]" "helper $(echo "$UOUT" | hs zstd), compsize $(cs zstd $READ)"
  chk "user: none = compsize of the readable + the secret file's plain size" "[ \"\$(echo \"\$UOUT\" | hs none)\" = \"\$(add2 \"\$(cs none $READ)\" \"$SB $SS\")\" ]" "helper $(echo "$UOUT" | hs none), expected $(add2 "$(cs none $READ)" "$SB $SS")"
  chk "user: the secret file and root's folder denied" "echo \"\$UOUT\" | grep -qx 'denied 2'"
  chk "user: root's folder alone tells nothing" "[ -z \"\$(PKEXEC_UID=1000 $H sum $C/rootdir | grep ^algo)\" ]"
  chk "user: root's file alone tells no compression" "PKEXEC_UID=1000 $H sum $C/secret.txt | grep -q '^algo none $SB $SS' && ! PKEXEC_UID=1000 $H sum $C/secret.txt | grep -q '^algo zstd'"

  # 3. through pkexec as the user, allowed by a rule (a desktop session gets the
  #    same from allow_active=yes; su gives no active session)
  cat > /etc/polkit-1/rules.d/49-xptest.rules <<'EOF'
polkit.addRule(function(action, subject) {
  if (action.id == "io.github.kxinha.Xplora.fscomp" && subject.user == "tester") return polkit.Result.YES;
});
EOF
  sleep 2
  POUT=$(su - tester -c "pkexec $H sum $C" 2>&1)
  chk "pkexec as the user = the user's identity above" "[ \"\$POUT\" = \"\$UOUT\" ]" "$(echo "$POUT" | tr '\n' ';')"
  chk "pkexec: PKEXEC_UID=0 set by the user does not give root's view" "[ -z \"\$(su - tester -c 'PKEXEC_UID=0 pkexec $H sum $C/rootdir' 2>&1 | grep ^algo)\" ]"
  chk "pkexec: /root stays closed" "su - tester -c 'pkexec $H sum /root' 2>&1 | grep -qx 'denied 1'"
  chk "helper refuses relative paths" "! su - tester -c 'cd /home/tester && pkexec $H sum cdata' >/dev/null 2>&1"
  chk "run without root: no crash, plain sizes" "su - tester -c '$H sum $C' | grep -q '^ok' && ! su - tester -c '$H sum $C' | grep -q '^algo zstd'"

  # what Disk usage must show (tree mode: hard links once, a reflink copy counts
  # again for its own folder, like du), for the GUI checks
  E1=$(cs zstd $C/text $C/bin $C/small); E2=$(cs zstd $C/refl)
  N1=$(cs none $C/text $C/bin $C/small); N2=$(cs none $C/refl)
  cat > $EXP <<EOF
C=$C
EZ="$(add2 "$E1" "$E2")"
EN="$(add2 "$N1" "$N2")"
SB=$SB
EOF
  chmod 644 $EXP
  say "expected for Disk usage: $(tr '\n' ' ' < $EXP)"
  as_tester BTRFS
  # 4. no rule and no password window possible: a clear message, plain sizes
  rm -f /etc/polkit-1/rules.d/49-xptest.rules; sleep 2
  NOUT=$(su - tester -c "pkexec $H sum $C" 2>&1); st=$?
  chk "pkexec without the rule: refused, nothing told" "[ $st = 126 ] || [ $st = 127 ]" "exit $st $(echo "$NOUT" | head -c 200)"
  as_tester NORULE

  # 5. the same folder seen over SFTP (1.9.0): the "server" is this VM through
  #    real ssh with tester's key. A bind mount named like gvfs's FUSE mount
  #    stands for the SFTP folder; Xplora must ask the server over ssh.
  systemctl start sshd >/dev/null 2>&1
  su - tester -c "mkdir -p -m 700 ~/.ssh && ssh-keygen -q -t ed25519 -N '' -f ~/.ssh/id_ed25519 && ssh-keyscan -t ed25519 localhost > ~/.ssh/known_hosts 2>/dev/null"
  mkdir -p -m 700 /root/.ssh
  cat /home/tester/.ssh/id_ed25519.pub >> /root/.ssh/authorized_keys; chmod 600 /root/.ssh/authorized_keys
  cat /home/tester/.ssh/id_ed25519.pub > /home/tester/.ssh/authorized_keys
  chown tester:tester /home/tester/.ssh/authorized_keys; chmod 600 /home/tester/.ssh/authorized_keys
  restorecon -R /root/.ssh /home/tester/.ssh >/dev/null 2>&1
  chk "ssh with the key to root@localhost works" "su - tester -c 'ssh -o BatchMode=yes root@localhost id -u' 2>/dev/null | grep -qx 0"
  GR="/run/user/1000/gvfs/sftp:host=localhost,user=root$C"
  GT="/run/user/1000/gvfs/sftp:host=localhost,user=tester$C"
  mkdir -p "$GR" "$GT"; mount --bind $C "$GR"; mount --bind $C "$GT"
  ROOTDISK=$($H sum $C | awk '$1=="algo"{s+=$3} END{print s}')
  printf 'GR="%s"\nGT="%s"\nROOTDISK=%s\n' "$GR" "$GT" "$ROOTDISK" >> $EXP
  say "SFTP: root's real size on disk $ROOTDISK"
  echo 'tester ALL=(root) NOPASSWD: /usr/libexec/xplora-fscomp' > /etc/sudoers.d/xptest; chmod 440 /etc/sudoers.d/xptest
  as_tester SFTP
  umount "$GR" "$GT"
  rm -f /etc/sudoers.d/xptest
  ;;

ubuntu)
  fetch xplora.deb /tmp/xplora.deb
  apt-get update -qq
  DEBIAN_FRONTEND=noninteractive apt-get install -y -qq zfsutils-linux f2fs-tools xvfb x11-apps openbox libglib2.0-bin \
      "linux-modules-extra-$(uname -r)" /tmp/xplora.deb > /tmp/inst.log 2>&1
  for i in $(seq 60); do [ -S /run/user/1000/bus ] && break; sleep 1; done
  chk "install Xplora, ZFS, F2FS tools" "command -v xplora >/dev/null && command -v zpool >/dev/null && command -v mkfs.f2fs >/dev/null" "$(tail -c 300 /tmp/inst.log | tr '\n' ' ')"
  modprobe zfs; modprobe f2fs
  # ZFS: a pool in a file, zstd
  truncate -s 2G /var/zp.img
  zpool create -f -O compression=zstd -O mountpoint=/mnt/zp zp /var/zp.img
  chk "ZFS pool with zstd" "[ \"\$(zfs get -H -o value compression zp)\" = zstd ]"
  mkdata /mnt/zp/cdata; zpool sync zp; sleep 6
  # F2FS: compression on, .txt files compressed with zstd
  truncate -s 1G /var/f2.img; mkfs.f2fs -q -f -O extra_attr,compression /var/f2.img
  mkdir -p /mnt/f2; mount -o loop,compress_algorithm=zstd,compress_extension=txt /var/f2.img /mnt/f2
  chk "F2FS mounted with compression" "findmnt -no OPTIONS /mnt/f2 | grep -q compress_algorithm=zstd" "$(findmnt -no OPTIONS /mnt/f2)"
  mkdata /mnt/f2/cdata; sync
  # what F2FS says per file, and that "saved" really is space F2FS can give back
  cat > /opt/xptest/f2.py <<'EOF'
import fcntl, os, struct, sys
GET = (2 << 30) | (8 << 16) | (0xf5 << 8) | 17      # _IOR(0xf5, 17, __u64)
REL = (2 << 30) | (8 << 16) | (0xf5 << 8) | 18      # _IOR(0xf5, 18, __u64)
GETFLAGS = 0x80086601
def blocks(p, req=GET):
    fd = os.open(p, os.O_RDWR if req == REL else os.O_RDONLY)
    try: return struct.unpack("Q", fcntl.ioctl(fd, req, b"\0" * 8))[0]
    finally: os.close(fd)
if sys.argv[1] == "count":   # compressed files, blocks saved, readable by the user
    n = s = 0; seen = set()     # a hard link is the same file: count it once
    for root, dirs, files in os.walk(sys.argv[2]):
        for f in files:
            p = os.path.join(root, f)
            st = os.lstat(p)
            if (st.st_dev, st.st_ino) in seen: continue
            seen.add((st.st_dev, st.st_ino))
            fd = os.open(p, os.O_RDONLY)
            fl = struct.unpack("i", fcntl.ioctl(fd, GETFLAGS, b"\0" * 4))[0]
            os.close(fd)
            if fl & 0x4: n += 1; s += blocks(p)
    print(n, s)
else:                       # release: free space must grow by what GET said
    p = sys.argv[2]
    before = blocks(p)
    st = os.statvfs(p); f0 = st.f_bfree
    got = blocks(p, REL)
    st = os.statvfs(p); f1 = st.f_bfree
    print(before, got, f1 - f0)
EOF
  cp /mnt/f2/cdata/text/nums.txt /mnt/f2/rel.txt; sync
  R=$(python3 -I /opt/xptest/f2.py release /mnt/f2/rel.txt 2>&1)
  say "F2FS release check (saved, released, free blocks gained): $R"
  chk "F2FS: the saved blocks are real (release frees exactly them)" "echo '$R' | awk '{exit !(\$1 > 0 && \$1 == \$2 && \$2 == \$3)}'" "$R"
  # what the user may read (the secret file and root's folder are not counted)
  mv /mnt/f2/cdata/secret.txt /mnt/f2/secret-out.txt; mv /mnt/f2/cdata/rootdir /mnt/f2/rootdir-out
  F2=$(python3 -I /opt/xptest/f2.py count /mnt/f2/cdata)
  mv /mnt/f2/secret-out.txt /mnt/f2/cdata/secret.txt; mv /mnt/f2/rootdir-out /mnt/f2/cdata/rootdir
  say "F2FS compressed files and saved blocks the user can read: $F2"
  cat > $EXP <<EOF
F2N=${F2% *}
F2S=${F2#* }
EOF
  chmod 644 $EXP
  as_tester ZFS
  as_tester F2FS
  ;;
esac
say "DONE"
poweroff
