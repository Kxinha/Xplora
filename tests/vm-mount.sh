#!/usr/bin/env bash
# Mounting drives that are not mounted yet (1.5.1), checked in real VMs (KVM):
# real kernel, real UDisks2 and polkit, real /etc/fstab and real restarts.
#
# Every VM gets the same extra disk, made once like a PC that also has Windows:
# NTFS "Novo Volume", exFAT "PENDRIVE", ext4 "Dados Linux" (files owned by
# root), an unlabeled NTFS, an EFI partition and a Windows recovery partition.
# Each distro then starts 3 times:
#   1. installs the package from dist/, mounts through Xplora (first with no
#      password window possible, then allowed), writes the fstab lines
#   2. after a restart: fstab mounted them and the user can write
#   3. started without the extra disk: the PC still starts normally
# The installed packages are the release files in dist/ (run packaging/build.sh).
# Official cloud images, checked against the distro's checksum file.
#
#   tests/vm-mount.sh [ubuntu fedora debian arch suse]
#   results: /tmp/xplora-test/vm/results.tsv, logs and screenshots next to it
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}/xplora-vm"
OUT=/tmp/xplora-test/vm
mkdir -p "$CACHE" "$OUT"
DISTROS=("${@:-ubuntu fedora debian arch suse}"); DISTROS=(${DISTROS[*]})
V=$(grep -m1 "version:" "$TOP/meson.build" | grep -o "[0-9][0-9.]*")
[ -f "$TOP/dist/xplora_${V}-1_amd64.deb" ] || { echo "no dist/ for $V: run packaging/build.sh"; exit 2; }

image() {
  case $1 in
    ubuntu) echo noble-server-cloudimg-amd64.img ;;
    fedora) echo Fedora-Cloud-Base-Generic-45-1.4.x86_64.qcow2 ;;
    debian) echo debian-13-generic-amd64.qcow2 ;;
    arch)   echo Arch-Linux-x86_64-cloudimg.qcow2 ;;
    suse)   echo openSUSE-Tumbleweed-Minimal-VM.x86_64-Cloud.qcow2 ;;
  esac
}
fetch_images() {
  cd "$CACHE"
  local F=https://download.fedoraproject.org/pub/fedora/linux/releases/45/Cloud/x86_64/images
  local D=https://cloud.debian.org/images/cloud/trixie/latest
  local A=https://geo.mirror.pkgbuild.com/images/latest
  local O=https://download.opensuse.org/tumbleweed/appliances
  local U=https://cloud-images.ubuntu.com/noble/current
  # <url> <file> <check command>: the checksum file is fetched first; a cached
  # image that no longer matches ("latest" moved on) is downloaded again
  getv() {
    [ -s "$2" ] && eval "$3" 2>/dev/null && return 0
    curl -fsSL -o "$2" "$1" && eval "$3"
  }
  curl -fsSL -o ubuntu.SHA256SUMS $U/SHA256SUMS
  getv $U/$(image ubuntu) $(image ubuntu) "grep ' \\*$(image ubuntu)\$' ubuntu.SHA256SUMS | sha256sum --quiet -c" || return 1
  for d in "${DISTROS[@]}"; do case $d in
    fedora) curl -fsSL -o fedora.CHECKSUM $F/Fedora-Cloud-45-1.4-x86_64-CHECKSUM
            getv $F/$(image fedora) $(image fedora) "grep -E '^SHA256 \($(image fedora)\)' fedora.CHECKSUM | sed -E 's/SHA256 \((.*)\) = (.*)/\2  \1/' | sha256sum --quiet -c" || return 1 ;;
    debian) curl -fsSL -o debian.SHA512SUMS $D/SHA512SUMS
            getv $D/$(image debian) $(image debian) "grep ' $(image debian)\$' debian.SHA512SUMS | sha512sum --quiet -c" || return 1 ;;
    arch)   curl -fsSL -o arch.SHA256 $A/$(image arch).SHA256
            getv $A/$(image arch) $(image arch) "sha256sum --quiet -c arch.SHA256" || return 1 ;;
    suse)   curl -fsSL -o suse.sha256 $O/$(image suse).sha256
            getv $O/$(image suse) $(image suse) "sha256sum --quiet -c suse.sha256" || return 1 ;;
  esac; done
  cd - >/dev/null
}

freeport() { python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])'; }
# one VM run: <name> <phase> <work dir> <extra disk or -> <port>
# The same work dir keeps the same port and cloud-init instance, so a later run
# of the same VM goes on with xptest.service instead of starting over.
boot_vm() {
  local name=$1 phase=$2 work=$3 disk=$4 port=$5
  mkdir -p "$work/www/seed" "$work/www/files"
  cp "$TOP/tests/vm/root.sh" "$TOP/tests/vm/user.sh" "$work/www/files/"
  [ -s "$work/www/seed/meta-data" ] || printf 'instance-id: xp-%s-%s\nlocal-hostname: xptest\n' "$name" "$(date +%s%N)" > "$work/www/seed/meta-data"
  : > "$work/www/seed/vendor-data"
  cat > "$work/www/seed/user-data" <<EOF
#cloud-config
users:
  - name: tester
    uid: 1000
    shell: /bin/bash
    lock_passwd: true
runcmd:
  - [bash, -c, "curl -fsS -o /root/xptest.sh http://10.0.2.2:$port/files/root.sh && bash /root/xptest.sh $name http://10.0.2.2:$port $phase"]
EOF
  python3 -I "$TOP/tests/vm/server.py" "$work/www" "$OUT" "$port" &
  local srv=$!
  local drives=(-drive file="$work/os.qcow2",if=virtio)
  [ "$disk" != - ] && drives+=(-drive file="$disk",if=virtio)
  timeout 1500 qemu-system-x86_64 -enable-kvm -cpu host -smp 4 -m 3072 -display none \
      "${drives[@]}" -nic user,model=virtio-net-pci \
      -smbios type=1,serial=ds="nocloud;s=http://10.0.2.2:$port/seed/" \
      -serial file:"$OUT/$name-console-$phase.log" || echo "  qemu exited with $?"
  kill $srv 2>/dev/null; wait $srv 2>/dev/null
}

fetch_images || { echo "image checksum failed"; exit 1; }
WORK="$(mktemp -d /tmp/xp-vm.XXXX)"; trap 'kill $(jobs -p) 2>/dev/null; rm -rf "$WORK"' EXIT

# the test disk, made once in an Ubuntu VM
if [ ! -s "$CACHE/testdisk.qcow2" ]; then
  echo "making the test disk"
  rm -f "$OUT/mkdisk.log"
  qemu-img create -q -f qcow2 -F qcow2 -b "$CACHE/$(image ubuntu)" "$WORK/os.qcow2" 10G
  qemu-img create -q -f qcow2 "$WORK/testdisk.qcow2" 4G
  boot_vm mkdisk mkdisk "$WORK" "$WORK/testdisk.qcow2" "$(freeport)"
  grep -q MKDISK_DONE "$OUT/mkdisk.log" 2>/dev/null || { echo "test disk failed, see $OUT/mkdisk-console-mkdisk.log"; exit 1; }
  cat "$OUT/mkdisk.log"
  mv "$WORK/testdisk.qcow2" "$CACHE/testdisk.qcow2"
  rm -f "$WORK/os.qcow2"
fi

for d in "${DISTROS[@]}"; do
  start=$(date +%s)
  rm -f "$OUT/$d".* "$OUT/$d"-*
  W="$WORK/$d"; mkdir -p "$W/www/files"
  case $d in
    ubuntu|debian) cp "$TOP/dist/xplora_${V}-1_amd64.deb" "$W/www/files/xplora.deb" ;;
    fedora|suse)   cp "$TOP/dist/xplora-${V}-1.x86_64.rpm" "$W/www/files/xplora.rpm" ;;
    arch)          cp "$TOP/dist/xplora-${V}-1-x86_64.pkg.tar.zst" "$W/www/files/xplora.pkg.tar.zst" ;;
  esac
  qemu-img create -q -f qcow2 -F qcow2 -b "$CACHE/$(image $d)" "$W/os.qcow2" 12G
  qemu-img create -q -f qcow2 -F qcow2 -b "$CACHE/testdisk.qcow2" "$W/disk.qcow2"
  echo "== $d: install, mount, restart"
  P=$(freeport)
  boot_vm $d first "$W" "$W/disk.qcow2" $P    # powers off after the 2nd start
  echo "== $d: start without the test disk"
  boot_vm $d first "$W" - $P                  # cloud-init ran already: xptest.service goes on
  grep '^RESULT|' "$OUT/$d.log" 2>/dev/null | while IFS='|' read -r _ c s det; do printf '%s\t%s\t%s\t%s\n' "$d" "$c" "$s" "$det"; done >> "$OUT/results.tsv"
  grep -q '^DONE' "$OUT/$d.log" 2>/dev/null || printf '%s\t%s\t%s\t%s\n' "$d" "ran to the end" fail "see $OUT/$d-console-first.log" >> "$OUT/results.tsv"
  echo "   $(grep -c '|ok|' "$OUT/$d.log" 2>/dev/null) ok, $(grep -c '|fail|' "$OUT/$d.log" 2>/dev/null) failed ($(( $(date +%s) - start )) s)"
  grep '|fail|' "$OUT/$d.log" 2>/dev/null | sed 's/^/   /'
  for x in "$OUT"/$d-*.xwd; do [ -f "$x" ] && python3 -I "$TOP/tests/vm/xwd2png.py" "$x" "${x%.xwd}.png" && rm -f "$x"; done
done
