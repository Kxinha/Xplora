#!/bin/bash
# Installs each package from dist/ in a clean container of its distro, starts
# Xplora on a virtual X server (Xvfb) and checks over D-Bus that it really runs
# (window, folder listing, Windows icons, Selawik font) without loading a GL driver.
# Needs podman, no root.
#   tests/packages.sh [arch fedora opensuse debian ubuntu24 ubuntu26 appimage]
# Also opens a WebM, MP4, MP3 and PDF in Quick Look and runs 7z and pdftocairo,
# which must work right after installing (they come in as dependencies). Needs ffmpeg.
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
DIST="$TOP/dist"
CHECK='
set -e
export XDG_RUNTIME_DIR=/tmp/rt; mkdir -p -m700 $XDG_RUNTIME_DIR
useradd -m tester 2>/dev/null || true
mkdir -p /home/tester/Documents /home/tester/Media && echo hi > /home/tester/Documents/a.txt
cp /media/* /home/tester/Media/ && chown -R tester /home/tester
cat > /tmp/run.sh <<"IN"
export HOME=/home/tester
Xvfb :9 -screen 0 1280x800x24 >/dev/null 2>&1 & sleep 1
export DISPLAY=:9 GDK_BACKEND=x11 GTK_A11Y=none
$XP > /tmp/xp.log 2>&1 &
for i in $(seq 100); do gdbus introspect --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 >/dev/null 2>&1 && break; sleep 0.1; done
sleep 1
gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate go "[<\"file:///home/tester/Documents\">]" "{}" >/dev/null
sleep 1
gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate test-dump "[<false>]" "{}" >/dev/null
sleep 0.5
grep XPDUMP /tmp/xp.log | tail -1
# Quick Look right after installing: video and music really play, PDF pages render
A="gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate"
$A go "[<\"file:///home/tester/Media\">]" "{}" >/dev/null; sleep 1
for f in clip.webm clip.mp4 song.mp3 doc.pdf; do
  $A test-select "[<\"$f\">]" "{}" >/dev/null; sleep 0.3; $A quick-look "[]" "{}" >/dev/null
  for i in $(seq 50); do sleep 0.4; $A test-dump "[<false>]" "{}" >/dev/null; sleep 0.1
    grep XPDUMP /tmp/xp.log | tail -1 | grep -Eq "qlmedia=pdf:page|qlmedia=[^ ]*:v.a.t[1-9]|qlmedia=[^ ]*:error|qlmedia=gst-1.28" && break; done
  echo "QL $f $(grep XPDUMP /tmp/xp.log | tail -1 | grep -o "qlkind=[^ ]* qlmedia=[^ ]*")"
  [ -z "$XP_DEBUG" ] || [ "$f" != doc.pdf ] || { ls -la /tmp/xplora-pdf-*; ps -ef | grep -v grep | grep -E "pdf|defunct"; }
  $A quick-look "[]" "{}" >/dev/null; sleep 0.3
  pgrep -x xplora >/dev/null || { echo "XPLORA DIED after $f"; grep -v XPDUMP /tmp/xp.log | tail -8; break; }
done
[ -z "$XP_DEBUG" ] || { echo "dumps: $(grep -c XPDUMP /tmp/xp.log)"; grep -v XPDUMP /tmp/xp.log | tail -30; ps -o pid,stat,wchan:20,cmd -C xplora; ls -la /tmp/xplora-pdf-* 2>&1 | head; for b in /tmp/appimage_extracted_*/usr/lib/xplora/bin/pdftocairo; do [ -e "$b" ] && { $b -png -singlefile /home/tester/Media/doc.pdf /tmp/dbgp; echo "rc=$? $b"; }; done; }
echo "RSS_KB $(awk "/^VmRSS/{print \$2}" /proc/$(pgrep -n xplora)/status 2>/dev/null)"
echo "GLMAPS $(grep -cE "libLLVM|libgallium|_dri\.so|libnvidia|libvulkan_" /proc/$(pgrep -n xplora)/maps 2>/dev/null)"
grep -E "CRITICAL|error while loading|Gtk-WARNING" /tmp/xp.log | head -5
IN
chmod +x /tmp/run.sh; chown tester /tmp/run.sh
mkdir -p -m700 /tmp/rt-tester; chown tester /tmp/rt-tester
su tester -c "XDG_RUNTIME_DIR=/tmp/rt-tester GDK_DEBUG=no-portals XP_DEBUG=\"$XP_DEBUG\" XP=\"$XP\" dbus-run-session -- sh /tmp/run.sh"
# the helper programs 7z files and PDF pages need
if [ -e /tmp/x.AppImage ]; then cd /tmp && /tmp/x.AppImage --appimage-extract >/dev/null 2>&1; T=/tmp/squashfs-root/usr/lib/xplora/bin; else T=/usr/bin; fi
$T/7z a -pX /tmp/t.7z /home/tester/Documents/a.txt >/dev/null 2>&1 && $T/7z t -pX /tmp/t.7z >/dev/null 2>&1 && echo "TOOL 7z ok"
$T/pdftocairo -png -singlefile /home/tester/Media/doc.pdf /tmp/p >/dev/null 2>&1 && [ -s /tmp/p.png ] && echo "TOOL pdftocairo ok"
ET=$(command -v exiftool 2>/dev/null || ([ -x /usr/bin/vendor_perl/exiftool ] && echo /usr/bin/vendor_perl/exiftool) || ([ -x "$T/exiftool" ] && echo "$T/exiftool"))
[ -n "$ET" ] && "$ET" -ver >/dev/null 2>&1 && echo "TOOL exiftool ok"
'
run() { # name image install-commands XP
  local name=$1 image=$2 inst=$3 xp=$4
  local out; out=$(podman run --rm -v "$DIST:/dist:ro,Z" -v "$MEDIA:/media:ro,Z" -e XP="$xp" -e XP_DEBUG="${XP_DEBUG:-}" "$image" bash -c "$inst >/tmp/inst.log 2>&1 || { tail -20 /tmp/inst.log; exit 1; }; $CHECK" 2>&1)
  if echo "$out" | grep -q "XPDUMP.*cur=file:///home/tester/Documents .*items=1 .*font=Selawik icons=Xplora-Windows"; then
    echo "PASS $name  $(echo "$out" | grep -o 'svg=[0-9] gdk=[^ ]*') $(echo "$out" | grep RSS_KB)"
    # GDK_DISABLE (GTK 4.16+) or GDK_DEBUG (4.14) kept the GL driver out of the process
    if echo "$out" | grep -q "^GLMAPS 0$"; then echo "PASS $name  no GL driver loaded"
    else echo "FAIL $name  GL driver loaded: $(echo "$out" | grep ^GLMAPS)"; FAILS=$((FAILS+1)); fi
    media "$name" "$out"; [ -z "${XP_DEBUG:-}" ] || echo "$out" | grep -v "^XPDUMP"
  else
    echo "FAIL $name"; echo "$out" | tail -15; FAILS=$((FAILS+1))
  fi
  echo "$out" | grep -E "CRITICAL|error while|Gtk-WARNING" | sed "s/^/  [$name] /" || true
}
media() { # name output: what Quick Look and the helper programs did right after installing
  local name=$1 out=$2 c
  for c in "QL clip.webm .*qlmedia=[^ ]*:v1a1t[1-9]|video plays" "QL song.mp3 .*qlmedia=([^ ]*:v0a1t[1-9]|gst-1.28-mp3-bug)|music plays" \
           "QL doc.pdf .*qlmedia=pdf:page|PDF page shows" "TOOL 7z ok|7z works" "TOOL pdftocairo ok|pdftocairo works" "TOOL exiftool ok|exiftool works"; do
    if echo "$out" | grep -Eq "^${c%|*}"; then echo "PASS $name  ${c##*|}"
    else echo "FAIL $name  ${c##*|}"; echo "$out" | grep -E "^QL |^TOOL" | sed 's/^/    /'; FAILS=$((FAILS+1)); fi
  done
  echo "$out" | grep -q "^QL song.mp3 .*gst-1.28-mp3-bug" && echo "NOTE $name  MP3 shown as details: this GStreamer aborts on MP3s (fixed in 1.28.9)"
  # H.264 is patent encumbered and Fedora and openSUSE ship a reduced FFmpeg, so there it is only reported
  if echo "$out" | grep -Eq "^QL clip.mp4 .*:v1a1t[1-9]"; then echo "PASS $name  clip.mp4 (H.264) plays"
  else case $name in fedora*|opensuse*) echo "NOTE $name  clip.mp4 (H.264) $(echo "$out" | grep '^QL clip.mp4' | cut -d' ' -f3-)" ;;
       *) echo "FAIL $name  clip.mp4 (H.264)"; FAILS=$((FAILS+1)) ;; esac; fi
}
# media the checks open: VP9+Opus WebM, H.264+AAC MP4, MP3, a 1 page PDF
MEDIA=$(mktemp -d /tmp/xplora-media.XXXX); trap 'rm -rf "$MEDIA"' EXIT
ffmpeg -loglevel error -f lavfi -i testsrc=size=320x240:rate=15 -f lavfi -i sine=frequency=440 -t 3 -c:v libvpx-vp9 -c:a libopus -shortest "$MEDIA/clip.webm" </dev/null
ffmpeg -loglevel error -f lavfi -i testsrc=size=320x240:rate=15 -f lavfi -i sine=frequency=330 -t 3 -c:v libx264 -pix_fmt yuv420p -c:a aac -shortest "$MEDIA/clip.mp4" </dev/null
ffmpeg -loglevel error -f lavfi -i sine=frequency=550 -t 3 -c:a libmp3lame "$MEDIA/song.mp3" </dev/null
python3 -I - "$MEDIA/doc.pdf" <<'PY'
import sys
objs = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>"]
st = b"BT /F1 24 Tf 40 100 Td (Xplora) Tj ET"
objs.append(b"<< /Length %d >>\nstream\n" % len(st) + st + b"\nendstream")
objs.append(b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>")
out = bytearray(b"%PDF-1.4\n"); offs = []
for i, o in enumerate(objs, 1):
    offs.append(len(out)); out += b"%d 0 obj\n" % i + o + b"\nendobj\n"
x = len(out); out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
for o in offs: out += b"%010d 00000 n \n" % o
out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, x)
open(sys.argv[1], "wb").write(out)
PY
chmod 644 "$MEDIA"/*; chmod 755 "$MEDIA"
FAILS=0
want=("$@"); [ ${#want[@]} -gt 0 ] || want=(arch fedora opensuse debian ubuntu24 ubuntu26 appimage)
for w in "${want[@]}"; do case $w in
  arch) run arch docker.io/archlinux/archlinux:base \
    'pacman -Sy --noconfirm --needed xorg-server-xvfb dbus >/dev/null && pacman -U --noconfirm /dist/xplora-*.pkg.tar.zst' xplora ;;
  fedora) run fedora44 registry.fedoraproject.org/fedora:44 \
    'dnf -y -q install xorg-x11-server-Xvfb dbus-daemon procps-ng util-linux shadow-utils /dist/xplora-*.x86_64.rpm' xplora ;;
  opensuse) run opensuse-tumbleweed registry.opensuse.org/opensuse/tumbleweed:latest \
    'zypper -q -n refresh && zypper -q -n install --allow-unsigned-rpm xorg-x11-server-Xvfb dbus-1 dbus-1-daemon procps shadow util-linux glib2-tools gawk /dist/xplora-*.x86_64.rpm' xplora ;;
  debian) run debian13 docker.io/library/debian:trixie \
    'apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq xvfb dbus-daemon procps libglib2.0-bin /dist/xplora_*_amd64.deb' xplora ;;
  ubuntu24) run ubuntu24.04 docker.io/library/ubuntu:24.04 \
    'apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq xvfb dbus-daemon procps libglib2.0-bin /dist/xplora_*_amd64.deb' xplora ;;
  ubuntu26) run ubuntu26.04 docker.io/library/ubuntu:26.04 \
    'apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq xvfb dbus-daemon procps libglib2.0-bin /dist/xplora_*_amd64.deb' xplora ;;
  appimage) # a system with no GTK at all: only the X server, D-Bus, fonts and the MIME database every desktop has
    run appimage-debian13-noGTK docker.io/library/debian:trixie \
    'apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends xvfb dbus-daemon dbus-bin procps libglib2.0-bin fontconfig fonts-dejavu-core libwayland-client0 libharfbuzz0b libfribidi0 libegl1 libgl1 shared-mime-info && ! ldconfig -p | grep -q libgtk-4 && cp /dist/Xplora-*.AppImage /tmp/x.AppImage && chmod 755 /tmp/x.AppImage' \
    'env APPIMAGE_EXTRACT_AND_RUN=1 /tmp/x.AppImage' ;;
esac; done
echo "RESULT failed=$FAILS"; exit $((FAILS > 0))
