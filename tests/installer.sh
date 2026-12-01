#!/usr/bin/env bash
# Runs install.sh in clean distro containers (podman, no root on the host):
# install, run again (update), check the binary and the menu entry, uninstall.
#   tests/installer.sh                 local dist/ files (file:// release)
#   LIVE=1 tests/installer.sh debian   the real one-liner from GitHub
# Names: arch fedora debian-sudo ubuntu suse appimage
# RAR for Linux comes from $RARDL (default /tmp/rardl) holding the unmodified
# rarlinux-x64-723.tar.gz from rarlab.com, served as file://
set -uo pipefail
TOP=$(cd "$(dirname "$0")/.." && pwd)
DIST="$TOP/dist"
LIVE=${LIVE:-0}
FAILS=0

# runs inside the container; $PREP installs what a desktop would already have
BODY='
set -e
check() { if eval "$2"; then echo "PASS $1"; else echo "FAIL $1"; fi; }
if [ "$LIVE" = 1 ]; then
  get() { curl -fsSL https://raw.githubusercontent.com/Kxinha/Xplora/main/install.sh | bash -s -- "$@"; }
else
  get() { XPLORA_RELEASE_URL=file:///dist XPLORA_RAR_URL=file:///rardl/rarlinux-x64-723.tar.gz bash /src/install.sh "$@"; }
fi
run() { if [ -n "$AS" ]; then su "$AS" -c "LIVE=$LIVE; $(declare -f get); get $*"; else get "$@"; fi; }
set +e
run $ARGS > /tmp/i1.log 2>&1; r1=$?
run $ARGS > /tmp/i2.log 2>&1; r2=$?
tail -3 /tmp/i1.log | sed "s/^/  | /"
check "install exit 0" "[ $r1 = 0 ]"
check "second run (update) exit 0" "[ $r2 = 0 ]"
check "sha256 checked" "grep -q \"sha256 checked\" /tmp/i1.log"
if [ "$ARGS" = --user ]; then
  H=/home/$AS
  check "launcher in ~/.local/bin" "[ -x $H/.local/bin/xplora ]"
  check "menu entry points to it" "grep -q \"Exec=\\\"$H/.local/bin/xplora\\\"\" $H/.local/share/applications/io.github.kxinha.Xplora.desktop"
  check "icon taken from the AppImage" "grep -q \"<svg\" $H/.local/share/icons/hicolor/scalable/apps/io.github.kxinha.Xplora.svg"
  check "AppImage starts (no FUSE here)" "su $AS -c \"$H/.local/bin/xplora --appimage-version\" 2>&1 | grep -qi version"
  check "nothing outside the home" "[ ! -e /usr/bin/xplora ]"
fi
if [ -n "$AS" ]; then
  R=/home/$AS/.local/share/xplora/rar
  check "RAR for Linux unpacked for the user, with its license" "[ -x $R/rar ] && [ -f $R/license.txt ] && [ \"\$(stat -c %U $R/rar)\" = $AS ]"
  check "the RAR notice is shown" "grep -q \"not part of Xplora\" /tmp/i1.log"
fi
if [ "$ARGS" != --user ]; then
  check "binary installed" "[ -x /usr/bin/xplora ]"
  check "menu entry installed" "[ -f /usr/share/applications/io.github.kxinha.Xplora.desktop ]"
  check "binary links" "! ldd /usr/bin/xplora | grep -q \"not found\""
fi
run --uninstall > /tmp/u.log 2>&1; ru=$?
tail -1 /tmp/u.log | sed "s/^/  | /"
check "uninstall exit 0" "[ $ru = 0 ]"
check "gone after uninstall" "[ ! -e /usr/bin/xplora ] && [ ! -e /home/${AS:-none}/.local/bin/xplora ] && [ ! -e /home/${AS:-none}/.local/share/xplora/rar ]"
'

t() { # name image prep user args
  local name=$1 image=$2 prep=$3 as=$4 args=$5 out
  out=$(podman run --rm -v "$DIST:/dist:ro,Z" -v "$TOP:/src:ro,Z" -v "${RARDL:-/tmp/rardl}:/rardl:ro,Z" -e LIVE="$LIVE" -e AS="$as" -e ARGS="$args" \
        "$image" bash -c "{ $prep; } >/tmp/prep.log 2>&1 || { tail /tmp/prep.log; exit 1; }; $BODY" 2>&1)
  echo "== $name"; echo "$out" | grep -E '^(PASS|FAIL|  \|)' || echo "$out" | tail -15
  echo "$out" | grep -q '^PASS' && ! echo "$out" | grep -q '^FAIL' || FAILS=$((FAILS+1))
}
USER_PREP='useradd -m tester'
SUDO_PREP='useradd -m tester && echo "tester ALL=(ALL) NOPASSWD: ALL" > /etc/sudoers.d/t'
want=("$@"); [ ${#want[@]} -gt 0 ] || want=(arch fedora debian-sudo ubuntu suse appimage)
for w in "${want[@]}"; do case $w in
  arch)   t arch docker.io/archlinux/archlinux:base 'pacman -Sy --noconfirm >/dev/null' '' '' ;;
  fedora) t fedora44 registry.fedoraproject.org/fedora:44 'true' '' '' ;;
  debian|debian-sudo) t debian13-sudo docker.io/library/debian:trixie \
            "apt-get update -qq && apt-get install -y -qq curl ca-certificates sudo && $SUDO_PREP" tester '' ;;
  ubuntu) t ubuntu24.04 docker.io/library/ubuntu:24.04 'apt-get update -qq && apt-get install -y -qq curl ca-certificates' '' '' ;;
  suse)   t opensuse-tumbleweed registry.opensuse.org/opensuse/tumbleweed:latest 'zypper -q -n refresh && zypper -q -n install curl' '' '' ;;
  appimage) t appimage-user-debian13 docker.io/library/debian:trixie \
            "apt-get update -qq && apt-get install -y -qq curl ca-certificates && $USER_PREP" tester '--user' ;;
esac; done
echo "RESULT failed=$FAILS"; exit $((FAILS > 0))
