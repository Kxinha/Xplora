#!/bin/bash
# Runs inside ubuntu:24.04 (GTK 4.14, glibc 2.39: the oldest base Xplora supports,
# so one binary runs on every newer distro). Called by packaging/build.sh with
# /w holding the source tarball; leaves /w/stage (make install) and /w/AppDir.squashfs.
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
printf 'Acquire::ForceIPv4 "true";\nAcquire::By-Hash "force";\n' > /etc/apt/apt.conf.d/99net
apt-get update -qq
apt-get install -y -qq --no-install-recommends meson ninja-build gcc libc6-dev pkg-config libgtk-4-dev \
  libx11-dev libfontconfig-dev libarchive-dev libglib2.0-dev-bin squashfs-tools patchelf dpkg-dev file librsvg2-common \
  libgdk-pixbuf2.0-bin gvfs >/dev/null
# what the AppImage carries for Quick Look video, music and PDF, 7z files, WebP and metadata
apt-get install -y -qq --no-install-recommends libgtk-4-media-gstreamer gstreamer1.0-plugins-base \
  gstreamer1.0-plugins-good gstreamer1.0-libav gstreamer1.0-pulseaudio gstreamer1.0-alsa poppler-utils 7zip \
  webp-pixbuf-loader libimage-exiftool-perl >/dev/null

# Ubuntu's FFmpeg brings ~75 MB of encoders, filters and their libraries that a
# preview never uses. Build the same FFmpeg (Ubuntu's own source package, same
# version and library names) with decoders only, and put it in place of the full
# one, so the gst-libav plugin and the AppImage get the small one.
sed -i 's/^Types: deb$/Types: deb deb-src/' /etc/apt/sources.list.d/ubuntu.sources
apt-get update -qq
apt-get install -y -qq --no-install-recommends nasm libdav1d-dev >/dev/null
mkdir -p /w/ffsrc && cd /w/ffsrc && apt-get source -qq ffmpeg >/dev/null 2>&1
cd /w/ffsrc/ffmpeg-*/
DEC=h264,hevc,vp8,vp9,libdav1d,mpeg4,mpeg1video,mpeg2video,msmpeg4v1,msmpeg4v2,msmpeg4v3,h263,flv,wmv1,wmv2,wmv3,vc1
DEC=$DEC,mjpeg,theora,prores,aac,aac_latm,mp1,mp1float,mp2,mp2float,mp3,mp3float,ac3,eac3,dca,truehd,opus,vorbis
DEC=$DEC,flac,alac,wmav1,wmav2,wmapro,wmalossless,amrnb,amrwb,adpcm_ms,adpcm_ima_wav,gsm
PAR=h264,hevc,vp8,vp9,av1,mpeg4video,mpegvideo,mpegaudio,aac,aac_latm,ac3,dca,vc1,opus,vorbis,flac,mjpeg,h263
./configure --prefix=/w/ff --enable-shared --disable-static --disable-programs --disable-doc --disable-network \
  --disable-autodetect --disable-everything --disable-avdevice --enable-libdav1d --enable-decoder=$DEC \
  --enable-parser=$PAR >/dev/null
make -j"$(nproc)" >/dev/null 2>&1
make install >/dev/null
for f in /w/ff/lib/lib*.so.*.*.*; do
  n=$(basename "$f"); soname=${n%.*.*}             # libavcodec.so.60.31.102 -> libavcodec.so.60
  real=$(readlink -f "/usr/lib/x86_64-linux-gnu/$soname" 2>/dev/null) || continue
  [ -e "$real" ] && cp "$f" "$real"
done
ldconfig
cd /w
tar -xzf src.tar.gz
cd src
meson setup /w/b --prefix=/usr -Doptimization=2 -Ddebug=false -Db_ndebug=true -Db_lto=true >/dev/null
ninja -C /w/b >/dev/null
DESTDIR=/w/stage ninja -C /w/b install >/dev/null
strip --strip-all /w/stage/usr/bin/xplora /w/stage/usr/libexec/xplora-fscomp

# Debian dependencies, worked out from the libraries the binary links to
mkdir -p /w/shl/debian && cd /w/shl
printf 'Source: xplora\n\nPackage: xplora\nArchitecture: amd64\n' > debian/control
# libarchive is opened at run time (dlopen), so dpkg-shlibdeps can't see it; 7-Zip, poppler and
# GStreamer come along so 7z files, PDF pages, videos and music work right after installing
dpkg-shlibdeps -O /w/stage/usr/bin/xplora 2>/dev/null | sed 's/^shlibs:Depends=//; s/$/, libarchive13t64 | libarchive13, 7zip, poppler-utils, libgtk-4-media-gstreamer, gstreamer1.0-plugins-good, gstreamer1.0-libav, libimage-exiftool-perl, ffmpeg/' > /w/deb-depends
objdump -T /w/stage/usr/bin/xplora | grep -oE 'GLIBC_[0-9]+\.[0-9]+' | sed 's/GLIBC_//' | sort -V | tail -1 > /w/glibc-min

# ---------------------------------------------------------------- AppDir
A=/w/AppDir
LIBDIR=/usr/lib/x86_64-linux-gnu
cp -a /w/stage "$A"
# root cannot run a program from the user's FUSE mount: the btrfs helper is for the packages only
rm -rf "$A/usr/libexec" "$A/usr/share/polkit-1"
install -m755 /w/src/packaging/AppRun "$A/AppRun"
cp "$A/usr/share/applications/io.github.kxinha.Xplora.desktop" "$A/"
cp "$A/usr/share/icons/hicolor/scalable/apps/io.github.kxinha.Xplora.svg" "$A/"
ln -s io.github.kxinha.Xplora.svg "$A/.DirIcon"
mkdir -p "$A/usr/lib/gio/modules" "$A/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders" "$A/usr/share/glib-2.0/schemas"
# libraries every Linux desktop has (and must come from the system) stay out
EXCL=" $(grep -v '^#' /w/src/packaging/excludelist | sed 's/ *#.*//' | grep -v '^$' | tr '\n' ' ') "
bundle() { # copy the libraries a file needs, minus the excluded ones
  ldd "$1" | awk '/=> \//{print $1" "$3}' | while read -r name path; do
    case "$EXCL" in *" $name "*) continue ;; esac
    [ -e "$A/usr/lib/$name" ] || cp -L "$path" "$A/usr/lib/$name"
  done
}
cp -L $LIBDIR/gdk-pixbuf-2.0/2.10.0/loaders/*.so "$A/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders/"
# GIO side of gvfs only: trash, network places and drives come from the system gvfs daemons over D-Bus
cp -L $LIBDIR/gio/modules/libgvfsdbus.so $LIBDIR/gio/modules/libgioremote-volume-monitor.so "$A/usr/lib/gio/modules/"
cp -L $LIBDIR/gvfs/libgvfscommon.so "$A/usr/lib/"
bundle "$A/usr/bin/xplora"
cp -L $LIBDIR/libarchive.so.13 "$A/usr/lib/"   # dlopen()ed: ZIP, 7z, TAR, RAR reading
# Quick Look media: GTK's GStreamer module and only the GStreamer plugins a video
# or song needs (containers, decoders, sound output). AppRun points GTK and
# GStreamer here; Xplora takes those variables out for the programs it opens.
MED="$A/usr/lib/gtk-4.0/4.0.0/media" GST="$A/usr/lib/gstreamer-1.0" HB="$A/usr/lib/xplora/bin"
mkdir -p "$MED" "$GST" "$HB" "$A/usr/lib/gstreamer1.0"
cp -L $LIBDIR/gtk-4.0/4.0.0/media/libmedia-gstreamer.so "$MED/"
for p in coreelements typefindfunctions playback app autodetect audioconvert audioresample videoconvertscale \
         volume audiofx pulseaudio alsa audioparsers isomp4 matroska avi ogg vorbis opus theora flac mpg123 wavparse \
         id3demux apetag vpx libav gio pbtypes deinterlace videofilter; do
  cp -L "$LIBDIR/gstreamer-1.0/libgst$p.so" "$GST/"
done
cp -L $LIBDIR/gstreamer1.0/gstreamer-1.0/gst-plugin-scanner "$A/usr/lib/gstreamer1.0/"
# PDF pages (poppler), 7z (7-Zip, with the 7z.so it loads from its own folder) and ExifTool (pure Perl)
cp -L /usr/bin/pdftocairo /usr/bin/pdfinfo /usr/lib/7zip/7z /usr/lib/7zip/7z.so "$HB/"
for f in "$MED"/*.so "$GST"/*.so "$A/usr/lib/gstreamer1.0/gst-plugin-scanner" "$HB/pdftocairo" "$HB/pdfinfo" "$HB/7z" "$HB/7z.so"; do bundle "$f"; done
for f in "$A"/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders/*.so "$A"/usr/lib/gio/modules/*.so; do bundle "$f"; done
prev=0
while true; do
  cur=$(ls -1 "$A"/usr/lib/*.so* 2>/dev/null | wc -l)
  [ "$cur" -eq "$prev" ] && break
  prev=$cur
  for f in "$A"/usr/lib/*.so*; do bundle "$f"; done
done
patchelf --set-rpath '$ORIGIN/../lib' "$A/usr/bin/xplora"
for f in "$A"/usr/lib/*.so*; do patchelf --set-rpath '$ORIGIN' "$f"; done
for f in "$A"/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders/*.so; do patchelf --set-rpath '$ORIGIN/../../../' "$f"; done
for f in "$A"/usr/lib/gio/modules/*.so; do patchelf --set-rpath '$ORIGIN/../../' "$f"; done
for f in "$MED"/*.so; do patchelf --set-rpath '$ORIGIN/../../../' "$f"; done
for f in "$GST"/*.so; do patchelf --set-rpath '$ORIGIN/../' "$f"; done
patchelf --set-rpath '$ORIGIN/../' "$A/usr/lib/gstreamer1.0/gst-plugin-scanner"
for f in "$HB/pdftocairo" "$HB/pdfinfo" "$HB/7z" "$HB/7z.so"; do patchelf --set-rpath '$ORIGIN/../../' "$f"; done
strip --strip-unneeded "$A"/usr/lib/*.so* "$A"/usr/lib/*/*.so "$A"/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders/*.so \
  "$MED"/*.so "$HB/pdftocairo" "$HB/pdfinfo" "$HB/7z" "$HB/7z.so" "$A/usr/lib/gstreamer1.0/gst-plugin-scanner" 2>/dev/null || true
# ExifTool: pure Perl script + modules (wrapped so Debian's patched script finds $HB/lib)
cp -L /usr/bin/exiftool "$HB/exiftool.pl"
mkdir -p "$HB/lib/File" "$HB/lib/Time"
cp -a /usr/share/perl5/Image "$HB/lib/"
cp -a /usr/share/perl5/File/RandomAccess.pm "$HB/lib/File/"
for tl in /usr/share/perl/*/Time/Local.pm /usr/share/perl5/Time/Local.pm; do [ -e "$tl" ] && cp -L "$tl" "$HB/lib/Time/" && break; done
cat > "$HB/exiftool" <<'ETWRAP'
#!/bin/sh
HERE="$(dirname "$(readlink -f "$0")")"
exec perl -I"$HERE/lib" "$HERE/exiftool.pl" "$@"
ETWRAP
chmod 755 "$HB/exiftool"
# which Ubuntu 24.04 packages the bundled files come from, with versions (their sources: launchpad.net/ubuntu)
mkdir -p "$A/usr/share/doc/xplora"
find "$A/usr/lib" -type f \( -name '*.so*' -o \( -path '*/xplora/bin/*' -not -path '*/xplora/bin/lib/*' -not -name 'exiftool.pl' \) -o -name gst-plugin-scanner \) -printf '%f\n' | sort -u |
  while read -r n; do dpkg -S "*/$n" 2>/dev/null | head -1 | cut -d: -f1; done | sort -u |
  while read -r pkg; do dpkg-query -W -f '${Package} ${Version}\n' "$pkg"; done > "$A/usr/share/doc/xplora/bundled-packages.txt"
echo "FFmpeg libraries: built from Ubuntu's ffmpeg $(dpkg-query -W -f '${Version}' libavcodec60) source package, decoders only" \
  >> "$A/usr/share/doc/xplora/bundled-packages.txt"
GDK_PIXBUF_MODULEDIR="$A/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders" $LIBDIR/gdk-pixbuf-2.0/gdk-pixbuf-query-loaders \
  | sed "s|$A|@APPDIR@|g" > "$A/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders.cache.in"
cp /usr/share/glib-2.0/schemas/org.gtk.gtk4.*.xml "$A/usr/share/glib-2.0/schemas/"
glib-compile-schemas "$A/usr/share/glib-2.0/schemas"
ls "$A/usr/lib" > /w/appimage-libs.txt
mksquashfs "$A" /w/AppDir.squashfs -root-owned -noappend -comp zstd -Xcompression-level 19 -quiet -no-progress >/dev/null   # times come from SOURCE_DATE_EPOCH
