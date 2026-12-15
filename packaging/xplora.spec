# Built by packaging/build.sh (rpmbuild -bb). The binary inside comes from the
# same Ubuntu 24.04 build as the .deb and the AppImage (Source1 = installed tree),
# so the rpm is the same program on every distro. No %%{?dist}: one rpm for all.
%global debug_package %{nil}
%global __brp_strip %{nil}

Name:           xplora
Version:        1.11.0
Release:        1
Summary:        Light file explorer that looks and works like Windows 11
License:        GPL-3.0-or-later AND OFL-1.1
URL:            https://github.com/Kxinha/Xplora
Source0:        %{name}-%{version}.tar.gz
Source1:        %{name}-%{version}-stage.tar
ExclusiveArch:  x86_64
Requires:       gtk4 >= 4.14
Requires:       fontconfig
Requires:       libarchive.so.13()(64bit)
# 7z files, PDF pages, videos and music work right after installing (Fedora and openSUSE names differ)
Requires:       /usr/bin/7z
Requires:       /usr/bin/pdftocairo
Requires:       /usr/bin/exiftool
Requires:       /usr/bin/ffmpeg
Requires:       (gstreamer1-plugins-good or gstreamer-plugins-good)
Requires:       (gstreamer1-plugin-libav or gstreamer-plugins-libav)
Recommends:     gvfs
Recommends:     udisks2
# pkexec: the real size of btrfs compressed files in Disk usage and Properties
Recommends:     polkit
Suggests:       webp-pixbuf-loader

%description
Xplora is a file explorer for people coming from Windows: the same layout,
shortcuts, address bar tricks (C:\, %%APPDATA%%, shell:downloads, This PC),
Recycle Bin and conflict dialogs. Windows 11 look in light and dark with its
own icons, tabs, Quick access, a KFind strength search, a WinDirStat style
disk usage view and properties that hide nothing. About 60 MB of memory.

%prep
%setup -q

%build

%install
mkdir -p %{buildroot}
tar -xf %{SOURCE1} -C %{buildroot}

%files
%license LICENSE
%{_bindir}/xplora
/usr/libexec/xplora-fscomp
%{_datadir}/polkit-1/actions/io.github.kxinha.Xplora.policy
%{_datadir}/applications/io.github.kxinha.Xplora.desktop
%{_datadir}/icons/hicolor/scalable/apps/io.github.kxinha.Xplora.svg
%{_datadir}/metainfo/io.github.kxinha.Xplora.metainfo.xml
%{_datadir}/dbus-1/services/org.freedesktop.impl.portal.desktop.xplora.service
%{_datadir}/xdg-desktop-portal/portals/xplora.portal
%{_datadir}/licenses/xplora/

%changelog
* Tue Dec 15 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.11.0-1
- Disk usage tree columns follow the mouse, are remembered, Size columns to fit in the header menu
- Columns stop at a width that fits their title and at the list width, titles end in an ellipsis
- List and map split by share of the height, Disk usage fits a narrow window
- No ghost text on X11, whole menus and padded tooltips without a compositor, Right/Left in the tree

* Sun Dec 13 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.10.0-1
- Disk usage remembers results (cache), Scan again reads the drive anew
- Map shows the free space of a drive, fewer or more levels, hide folders or their contents like SpaceSniffer
- Tree share bars fit their column

* Sun Dec 13 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.9.0-1
- Properties show the free space of the drive for folders, drives and several items, local, mounted, virtual or network
- Real btrfs size of SFTP folders, measured on the server over ssh with your keys
- View > Size of text and bars: Normal, Smaller, Smallest
- Search box magnifier drawn the right way round on every icon theme

* Sat Dec 12 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.8.0-1
- Compress to TAR.BZ2, TAR.LZ4, TAR.LZ, TAR.LZMA, ISO, CPIO, WIM and one file alone to GZ, BZ2, XZ, ZST, LZ4, LZ
- Pick the method inside ZIP (Deflate, BZip2, LZMA, XZ, Zstandard) and 7z (LZMA2, LZMA, PPMd, BZip2, Deflate, Zstandard)
- Open .br, .tar.br, .lzo, .tar.lzo, .lz, .tlz4, .zipx, .deb, .rpm, .ar, .wim, .squashfs, .dmg, .lha, .xar, .cab
- Real size of btrfs compressed files (zstd, lzo, zlib) in Disk usage and Properties, ZFS, F2FS, bcachefs and NTFS compression shown
- Disk usage overview, SpaceSniffer style map of named boxes, and Tree, Map or both views

* Thu Dec 10 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.7.4-1
- Unpinning a folder from the sidebar no longer freezes

* Wed Dec 09 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.7.3-1
- Update now installs on every kind of copy, then Restart now

* Wed Dec 09 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.7.2-1
- Empty columns are free space, not part of the rows

* Wed Dec 09 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.7.1-1
- Lighter: less memory and fewer threads, photos need no helper processes
- Crash fixes in disk usage, Quick Look, search, archives and closing windows
- Photos taken sideways show the right way up, hard links are not duplicates

* Wed Dec 09 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.7.0-1
- Expandable folder tree in Details view with arrows (modern look) or classic dotted lines and +/- boxes, Expand all / Collapse all shortcuts
- Column manager with customizable empty/spacer columns (draggable wider or narrower), Note and ExifTool metadata columns, column reordering and saved widths
- View and edit all metadata of any file (images, videos, audio, PDFs, extended attributes) and batch remove all metadata from one or many files at once (in place or clean copies)

* Wed Dec 09 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.6.0-1
- Network places like Nautilus: connect to SMB (Windows shares), SFTP (SSH), FTP, FTPS, WebDAV, NFS and AFP through GVFS
- Sidebar Network section and This PC Network locations with Connect to server, saved places, Disconnect and right click actions
- Typing a network address or \\server\share connects automatically with password and keyring prompts; remote folders refresh after file operations

* Tue Dec 08 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.5.1-1
- Drives that are not mounted are listed with an orange mark and mount with one click (UDisks2 and polkit), with write access and an optional fstab line for every start
- Quick Look no longer crashes when it moves on from a song or video that is still playing

* Tue Dec 08 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.5.0-1
- Thumbnails and icon size in Details, column header menu, box selection from empty row space, multi select and preview in Recent files, Quick Look full screen and typed volume, help buttons in Options

* Wed Dec 02 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.4.1-1
- Hide sections on Home and This PC with the chevron on their heading, remembered like Windows 11

* Wed Dec 02 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.4.0-1
- Set as desktop background on pictures, per screen on KDE Plasma and Xfce

* Wed Dec 02 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.3.2-1
- A quick drag on a file moves it at once, the selection box starts on empty space (Options can bring back hold to drag)

* Tue Dec 01 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.3.1-1
- Open and save from the full Xplora window, including tabs and Options

* Tue Dec 01 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.3.0-1
- Optional XDG portal backend for opening and saving files from other apps

* Tue Dec 01 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.2.4-1
- Less RAM on X11 (GL off), no CPU spent on the wheel at list edges, faster Analyze disk usage

* Tue Dec 01 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.2.3-1
- Read-only in Properties works like Windows: several items, folders ask folder only or everything inside

* Tue Dec 01 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.2.2-1
- Right click menu items (Properties, Analyze disk usage...) run again when clicked

* Tue Dec 01 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.2.1-1
- 7-Zip, poppler and GStreamer come with Xplora, so 7z files, PDF pages, videos and music work at once

* Tue Dec 01 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.2.0-1
- Compress to ZIP, 7z, TAR, RAR with passwords, Extract here/to folder, archives open as folders
- Quick Look, Choose another app, Bulk rename, folder sizes, dual pane, duplicates, image tools, What's using this

* Tue Dec 01 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.1.1-1
- Column borders resize only that column; Home and This PC open on double click

* Mon Nov 30 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.1.0-1
- Update notice with Update now, Skip this version and an option to turn it off

* Mon Nov 30 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.0.1-1
- Readable text with third party GTK themes (Breeze on LXQt, adw-gtk3, Arc)

* Mon Nov 30 2026 Kxinha <110578985+Kxinha@users.noreply.github.com> - 1.0.0-1
- First release
