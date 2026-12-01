#!/bin/bash
# Runs inside ubuntu:24.04 (GTK 4.14, glibc 2.39: the oldest base Xplora supports,
# so one binary runs on every newer distro). Called by packaging/build.sh with
# /w holding the source tarball; leaves /w/stage (make install) and /w/AppDir.squashfs.
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends meson ninja-build gcc libc6-dev pkg-config libgtk-4-dev \
  libfontconfig-dev libarchive-dev libglib2.0-dev-bin squashfs-tools patchelf dpkg-dev file librsvg2-common \
  libgdk-pixbuf2.0-bin gvfs >/dev/null
cd /w
tar -xzf src.tar.gz
cd src
meson setup /w/b --prefix=/usr --buildtype=release >/dev/null
ninja -C /w/b >/dev/null
DESTDIR=/w/stage ninja -C /w/b install >/dev/null
strip --strip-all /w/stage/usr/bin/xplora

# Debian dependencies, worked out from the libraries the binary links to
mkdir -p /w/shl/debian && cd /w/shl
printf 'Source: xplora\n\nPackage: xplora\nArchitecture: amd64\n' > debian/control
# libarchive is opened at run time (dlopen), so dpkg-shlibdeps can't see it
dpkg-shlibdeps -O /w/stage/usr/bin/xplora 2>/dev/null | sed 's/^shlibs:Depends=//; s/$/, libarchive13t64 | libarchive13/' > /w/deb-depends
objdump -T /w/stage/usr/bin/xplora | grep -oE 'GLIBC_[0-9]+\.[0-9]+' | sed 's/GLIBC_//' | sort -V | tail -1 > /w/glibc-min

# ---------------------------------------------------------------- AppDir
A=/w/AppDir
LIBDIR=/usr/lib/x86_64-linux-gnu
cp -a /w/stage "$A"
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
for f in "$A"/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders/*.so "$A"/usr/lib/gio/modules/*.so "$A"/usr/lib/*.so*; do bundle "$f"; done
for f in "$A"/usr/lib/*.so*; do bundle "$f"; done
patchelf --set-rpath '$ORIGIN/../lib' "$A/usr/bin/xplora"
for f in "$A"/usr/lib/*.so*; do patchelf --set-rpath '$ORIGIN' "$f"; done
for f in "$A"/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders/*.so; do patchelf --set-rpath '$ORIGIN/../../../' "$f"; done
for f in "$A"/usr/lib/gio/modules/*.so; do patchelf --set-rpath '$ORIGIN/../../' "$f"; done
strip --strip-unneeded "$A"/usr/lib/*.so* "$A"/usr/lib/*/*.so "$A"/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders/*.so 2>/dev/null || true
GDK_PIXBUF_MODULEDIR="$A/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders" $LIBDIR/gdk-pixbuf-2.0/gdk-pixbuf-query-loaders \
  | sed "s|$A|@APPDIR@|g" > "$A/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders.cache.in"
cp /usr/share/glib-2.0/schemas/org.gtk.gtk4.*.xml "$A/usr/share/glib-2.0/schemas/"
glib-compile-schemas "$A/usr/share/glib-2.0/schemas"
ls "$A/usr/lib" > /w/appimage-libs.txt
mksquashfs "$A" /w/AppDir.squashfs -root-owned -noappend -comp zstd -Xcompression-level 19 -quiet -no-progress >/dev/null   # times come from SOURCE_DATE_EPOCH
