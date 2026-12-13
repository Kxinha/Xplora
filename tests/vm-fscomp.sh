#!/usr/bin/env bash
# The real size of compressed files (1.8.0), checked in real VMs (KVM): real
# kernel, real btrfs, ZFS and F2FS, real pkexec and polkit.
#   fedora: the cloud image's own btrfs with zstd. The xplora-fscomp helper
#           (as root, with the user's identity, through pkexec) must give the
#           very numbers compsize gives, never look into what the user may not
#           read, and Disk usage and Properties must show them; without polkit's
#           yes a clear message and plain sizes.
#   ubuntu: a ZFS pool and an F2FS drive with zstd (in files): method, sizes,
#           and that F2FS's "saved" space is real (releasing frees exactly it).
# The installed packages are the release files in dist/ (run packaging/build.sh).
#
#   tests/vm-fscomp.sh [fedora ubuntu]
#   results: /tmp/xplora-test/vm-fscomp/results.tsv, logs and screenshots next to it
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}/xplora-vm"
OUT=/tmp/xplora-test/vm-fscomp
mkdir -p "$CACHE" "$OUT"
DISTROS=("${@:-fedora ubuntu}"); DISTROS=(${DISTROS[*]})
V=$(grep -m1 "version:" "$TOP/meson.build" | grep -o "[0-9][0-9.]*")
[ -f "$TOP/dist/xplora_${V}-1_amd64.deb" ] || { echo "no dist/ for $V: run packaging/build.sh"; exit 2; }

image() {
  case $1 in
    ubuntu) echo noble-server-cloudimg-amd64.img ;;
    fedora) echo Fedora-Cloud-Base-Generic-45-1.4.x86_64.qcow2 ;;
  esac
}
fetch_images() {
  cd "$CACHE"
  local F=https://download.fedoraproject.org/pub/fedora/linux/releases/45/Cloud/x86_64/images
  local U=https://cloud-images.ubuntu.com/noble/current
  getv() {
    [ -s "$2" ] && eval "$3" 2>/dev/null && return 0
    curl -fsSL -o "$2" "$1" && eval "$3"
  }
  for d in "${DISTROS[@]}"; do case $d in
    fedora) curl -fsSL -o fedora.CHECKSUM $F/Fedora-Cloud-45-1.4-x86_64-CHECKSUM
            getv $F/$(image fedora) $(image fedora) "grep -E '^SHA256 \($(image fedora)\)' fedora.CHECKSUM | sed -E 's/SHA256 \((.*)\) = (.*)/\2  \1/' | sha256sum --quiet -c" || return 1 ;;
    ubuntu) curl -fsSL -o ubuntu.SHA256SUMS $U/SHA256SUMS
            getv $U/$(image ubuntu) $(image ubuntu) "grep ' \\*$(image ubuntu)\$' ubuntu.SHA256SUMS | sha256sum --quiet -c" || return 1 ;;
  esac; done
  cd - >/dev/null
}

freeport() { python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])'; }
boot_vm() {
  local name=$1 work=$2 port=$3
  mkdir -p "$work/www/seed" "$work/www/files"
  cp "$TOP/tests/vm/fscomp-root.sh" "$TOP/tests/vm/fscomp-user.sh" "$work/www/files/"
  printf 'instance-id: xpf-%s-%s\nlocal-hostname: xptest\n' "$name" "$(date +%s%N)" > "$work/www/seed/meta-data"
  : > "$work/www/seed/vendor-data"
  cat > "$work/www/seed/user-data" <<EOF
#cloud-config
users:
  - name: tester
    uid: 1000
    shell: /bin/bash
    lock_passwd: true
runcmd:
  - [bash, -c, "curl -fsS -o /root/xptest.sh http://10.0.2.2:$port/files/fscomp-root.sh && bash /root/xptest.sh $name http://10.0.2.2:$port"]
EOF
  python3 -I "$TOP/tests/vm/server.py" "$work/www" "$OUT" "$port" &
  local srv=$!
  timeout 1800 qemu-system-x86_64 -enable-kvm -cpu host -smp 4 -m 3072 -display none \
      -drive file="$work/os.qcow2",if=virtio -nic user,model=virtio-net-pci \
      -smbios type=1,serial=ds="nocloud;s=http://10.0.2.2:$port/seed/" \
      -serial file:"$OUT/$name-console.log" || echo "  qemu exited with $?"
  kill $srv 2>/dev/null; wait $srv 2>/dev/null
}

fetch_images || { echo "image checksum failed"; exit 1; }
WORK="$(mktemp -d /tmp/xp-vmf.XXXX)"; trap 'kill $(jobs -p) 2>/dev/null; rm -rf "$WORK"' EXIT
: > "$OUT/results.tsv"
for d in "${DISTROS[@]}"; do
  start=$(date +%s)
  rm -f "$OUT/$d".* "$OUT/$d"-*
  W="$WORK/$d"; mkdir -p "$W/www/files"
  case $d in
    ubuntu) cp "$TOP/dist/xplora_${V}-1_amd64.deb" "$W/www/files/xplora.deb" ;;
    fedora) cp "$TOP/dist/xplora-${V}-1.x86_64.rpm" "$W/www/files/xplora.rpm" ;;
  esac
  qemu-img create -q -f qcow2 -F qcow2 -b "$CACHE/$(image $d)" "$W/os.qcow2" 12G
  echo "== $d"
  boot_vm $d "$W" "$(freeport)"
  grep '^RESULT|' "$OUT/$d.log" 2>/dev/null | while IFS='|' read -r _ c s det; do printf '%s\t%s\t%s\t%s\n' "$d" "$c" "$s" "$det"; done >> "$OUT/results.tsv"
  grep -q '^DONE' "$OUT/$d.log" 2>/dev/null || printf '%s\t%s\t%s\t%s\n' "$d" "ran to the end" fail "see $OUT/$d-console.log" >> "$OUT/results.tsv"
  echo "   $(grep -c '|ok|' "$OUT/$d.log" 2>/dev/null) ok, $(grep -c '|fail|' "$OUT/$d.log" 2>/dev/null) failed ($(( $(date +%s) - start )) s)"
  grep '|fail|' "$OUT/$d.log" 2>/dev/null | sed 's/^/   /'
  for x in "$OUT"/$d-*.xwd; do [ -f "$x" ] && python3 -I "$TOP/tests/vm/xwd2png.py" "$x" "${x%.xwd}.png" && rm -f "$x"; done
done
