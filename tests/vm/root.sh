#!/bin/bash
# Runs as root inside the test VM (see tests/vm-mount.sh).
# usage: root.sh <distro> <server url> <mkdisk|first|boot|missing>
D=$1 URL=$2 PH=$3
LOG=/var/log/xptest.log
post() { curl -fsS -m 20 -X POST --data-binary @- "$URL/r/$1" >/dev/null 2>&1 || true; }
say() { echo "$*" | tee -a $LOG | post "$D.log"; }
res() { say "RESULT|$1|$2|${3:-}"; }
chk() { if eval "$2"; then res "$1" ok "${3:-}"; else res "$1" fail "${3:-}"; fi; }
fetch() { curl -fsS -m 300 -o "$2" "$URL/files/$1"; }
DISK=/dev/vdb
# run user.sh as "tester"; openSUSE's SELinux refuses su (pam_selinux) from
# cloud-init and from a service, setpriv only changes the user there. UDisks,
# polkit and mount still run under SELinux enforcing as on a desktop.
as_tester() {
  if [ "$D" = suse ]; then
    env -i HOME=/home/tester USER=tester LOGNAME=tester PATH=/usr/local/bin:/usr/bin:/bin \
      setpriv --reuid=tester --regid=$(id -g tester) --init-groups /bin/bash /opt/xptest/user.sh "$@"
  else su - tester -c "bash /opt/xptest/user.sh $*"; fi
}

case $PH in
mkdisk)
  # the test disk, made once: what a PC that also has Windows looks like
  apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq ntfs-3g exfatprogs dosfstools >/dev/null
  sfdisk -q $DISK <<'EOF'
label: gpt
size=1GiB, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="Basic data partition"
size=512MiB, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="Basic data partition"
size=1GiB, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4
size=100MiB, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name="EFI system partition"
size=300MiB, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="Basic data partition"
size=200MiB, type=DE94BBA4-06D1-4D40-A16A-BFD50179D6AC, name="Microsoft recovery partition"
EOF
  udevadm settle
  mkntfs -Q -L "Novo Volume" ${DISK}1 >/dev/null
  mkfs.exfat -L PENDRIVE ${DISK}2 >/dev/null
  mkfs.ext4 -q -L "Dados Linux" ${DISK}3
  mkfs.vfat -F 32 -n EFI ${DISK}4 >/dev/null
  mkntfs -Q ${DISK}5 >/dev/null
  mkntfs -Q -L Recovery ${DISK}6 >/dev/null
  mkdir -p /m && mount ${DISK}3 /m && mkdir -p /m/old && echo old > /m/old/file.txt && umount /m
  mount -t ntfs-3g ${DISK}1 /m && echo leia > /m/leia.txt && umount /m
  sync
  lsblk -o NAME,FSTYPE,LABEL,PARTTYPE,SIZE $DISK | post mkdisk.log
  echo MKDISK_DONE | post mkdisk.log
  poweroff
  ;;

first)
  say "== $D first boot: $(uname -r)"
  mkdir -p -m 755 /opt/xptest; fetch user.sh /opt/xptest/user.sh; chmod 755 /opt/xptest/user.sh
  case $D in
    ubuntu|debian)
      fetch xplora.deb /tmp/xplora.deb
      apt-get update -qq
      # a desktop Ubuntu has the extra kernel modules (exfat...), the cloud image does not
      x=; [ $D = ubuntu ] && x="linux-modules-extra-$(uname -r)"
      DEBIAN_FRONTEND=noninteractive apt-get install -y -qq udisks2 xvfb x11-apps openbox libglib2.0-bin $x /tmp/xplora.deb > /tmp/inst.log 2>&1 ;;
    fedora)
      fetch xplora.rpm /tmp/xplora.rpm
      dnf -y -q install udisks2 xorg-x11-server-Xvfb /tmp/xplora.rpm > /tmp/inst.log 2>&1 ;;
    suse)
      fetch xplora.rpm /tmp/xplora.rpm
      zypper -n -q --gpg-auto-import-keys install --allow-unsigned-rpm udisks2 xorg-x11-server-Xvfb glib2-tools /tmp/xplora.rpm > /tmp/inst.log 2>&1 ;;
    arch)
      fetch xplora.pkg.tar.zst /tmp/xplora.pkg.tar.zst
      # keep the running kernel: a new one would take its modules (ntfs3, exfat) away until a restart
      { pacman -Syu --noconfirm --needed --ignore linux udisks2 xorg-server-xvfb && pacman -U --noconfirm /tmp/xplora.pkg.tar.zst; } > /tmp/inst.log 2>&1 ;;
  esac
  # the user's own session bus from systemd (works with dbus-daemon and dbus-broker alike)
  loginctl enable-linger tester
  for i in $(seq 60); do [ -S /run/user/1000/bus ] && break; sleep 1; done
  chk "install Xplora, udisks2, Xvfb" "command -v xplora >/dev/null && command -v Xvfb >/dev/null && command -v gdbus >/dev/null" "$(tail -c 300 /tmp/inst.log | tr '\n' ' ')"
  UDV=$(busctl get-property org.freedesktop.UDisks2 /org/freedesktop/UDisks2/Manager org.freedesktop.UDisks2.Manager Version 2>/dev/null)
  say "udisks $UDV, ntfs3 in kernel: $(grep -c ntfs3 /proc/filesystems; modinfo -n ntfs3 2>/dev/null | head -1), modules: $(for m in ntfs3 exfat; do modinfo -n $m >/dev/null 2>&1 && echo -n "$m "; done), ntfs-3g: $(command -v ntfs-3g || echo no), polkit: $(pkcheck --version 2>/dev/null), SELinux: $(getenforce 2>/dev/null || echo none)"
  sha256sum < /etc/fstab > /root/fstab.sum
  # A: as a user with no password window (su, no polkit agent): a clear error, nothing changed
  as_tester $D $URL A 2>&1 | post $D-user.log
  if ! { grep -qw ntfs3 /proc/filesystems || [ -d /lib/modules/$(uname -r)/kernel/fs/ntfs3 ] || command -v ntfs-3g >/dev/null; }; then
    case $D in
      suse) zypper -n -q install ntfs-3g ;; fedora) dnf -y -q install ntfs-3g ;;
      arch) pacman -S --noconfirm --needed ntfs-3g ;; *) DEBIAN_FRONTEND=noninteractive apt-get install -y -qq ntfs-3g ;;
    esac > /tmp/ntfs.log 2>&1
    chk "installed ntfs-3g as the message says" "command -v ntfs-3g >/dev/null"
  fi
  chk "nothing written to fstab without the password" "[ \"\$(sha256sum < /etc/fstab)\" = \"\$(cat /root/fstab.sum)\" ]"
  # B: the user is allowed, like after typing the password; every request is logged
  mkdir -p /etc/polkit-1/rules.d
  cat > /etc/polkit-1/rules.d/49-xptest.rules <<'EOF'
polkit.addRule(function(action, subject) {
  if (action.id.indexOf("org.freedesktop.udisks2.") == 0 && subject.user == "tester") {
    return polkit.Result.YES;
  }
});
EOF
  sleep 2
  as_tester $D $URL B 2>&1 | post $D-user.log
  say "fstab after B:"; grep -v '^#' /etc/fstab | grep . | post "$D.log"
  # the test disk's NTFS partitions share one serial number (like cloned disks), so not UUID= but the partition id
  chk "fstab line for Novo Volume (partition id as its UUID is shared, /mnt, nofail, uid)" "grep -E '^/dev/disk/by-partuuid/[0-9a-f-]+ /mnt/Novo_Volume (ntfs3|ntfs-3g) .*nofail.*uid=1000' /etc/fstab"
  chk "fstab line for Dados Linux (ext4)" "grep -E '^UUID=[0-9a-f-]+ /mnt/Dados_Linux ext4 .*nofail' /etc/fstab"
  chk "no fstab line for PENDRIVE (unticked)" "! grep -q PENDRIVE /etc/fstab"
  chk "fstab line for the unlabeled partition" "grep -q ' /mnt/Basic_data_partition ' /etc/fstab"
  # the next starts run this again from systemd
  cp "$0" /root/xptest.sh 2>/dev/null || fetch root.sh /root/xptest.sh
  cat > /etc/systemd/system/xptest.service <<EOF
[Unit]
After=local-fs.target network-online.target
Wants=network-online.target
[Service]
Type=simple
ExecStart=/bin/bash /root/xptest.sh $D $URL boot
[Install]
WantedBy=multi-user.target
EOF
  systemctl enable xptest.service 2>/dev/null
  echo 1 > /root/xptest.phase
  say "rebooting"
  sync; systemctl reboot
  ;;

boot)
  N=$(cat /root/xptest.phase 2>/dev/null || echo 1)
  echo $((N + 1)) > /root/xptest.phase
  if [ "$N" = 1 ]; then
    say "== $D second boot (drives should be mounted by fstab)"
    for m in Novo_Volume Dados_Linux Basic_data_partition; do
      chk "mounted at start: /mnt/$m" "findmnt -n /mnt/$m >/dev/null" "$(findmnt -no FSTYPE,OPTIONS /mnt/$m)"
      chk "user can write after start: /mnt/$m" "setpriv --reuid=tester --regid=$(id -g tester) --init-groups touch /mnt/$m/after-boot.txt && rm /mnt/$m/after-boot.txt"
    done
    chk "PENDRIVE not mounted at start" "! findmnt -n -S LABEL=PENDRIVE >/dev/null"
    as_tester $D $URL C 2>&1 | post $D-user.log
    as_tester $D $URL L 2>&1 | post $D-user.log
    say "boot time: $(systemd-analyze 2>/dev/null | head -1)"
    say "powering off, next start without the test disk"
    systemctl poweroff
  else
    say "== $D start without the test disk"
    s=$(systemctl is-system-running --wait 2>/dev/null)
    chk "PC starts normally with the drive missing" "[ \"$s\" = running ] || [ \"$s\" = degraded ]" "state $s, failed: $(systemctl --failed --plain --no-legend | awk '{print $1}' | tr '\n' ' ')"
    chk "no emergency mode" "! systemctl is-active -q emergency.target"
    say "boot time: $(systemd-analyze 2>/dev/null | head -1)"
    say "DONE"
    systemctl poweroff
  fi
  ;;
esac
