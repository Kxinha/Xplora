# Xplora

A file explorer for Linux that looks and behaves like the Windows 11 File Explorer, written in C with GTK 4.
Made for people coming from Windows: the same shortcuts, the same address bar tricks (`C:\`, `%APPDATA%`,
`shell:desktop`, `This PC`), the same Recycle Bin and conflict dialogs. Nothing is hidden from you: hidden
files, special files, permissions, owners, ACLs, xattrs, capabilities and every timestamp are one click away.

![Xplora in the Windows 11 light look](docs/screenshots/home.png)

| | |
|---|---|
| ![Dark look with the preview pane](docs/screenshots/dark.png) | ![Large icons with thumbnails](docs/screenshots/pictures.png) |
| ![Search by kind](docs/screenshots/search.png) | ![Disk usage map with folder boxes and names](docs/screenshots/diskusage.png) |
| ![Disk usage Overview: drive, space saved, kinds of files](docs/screenshots/diskusage-overview.png) | ![Disk usage, tree and map in the dark look](docs/screenshots/diskusage-dark.png) |

## Install

One line in a terminal, on any distro:

```sh
curl -fsSL https://raw.githubusercontent.com/Kxinha/Xplora/main/install.sh | bash
```

It picks the right package for your system (pacman, apt, dnf, zypper or rpm-ostree), checks its sha256 against
the release and installs it with your package manager, asking for your password once. Run it again to update.

> **About RAR.** Making `.rar` files needs *RAR for Linux*, which is closed source shareware by RARLAB, so it is
> **not part of Xplora** and is not in the packages. The installer downloads the official, unmodified
> `rarlinux-x64-723.tar.gz` from [rarlab.com](https://www.rarlab.com/download.htm), checks its sha256 and unpacks it
> to `~/.local/share/xplora/rar` for your user. RARLAB's `license.txt` there applies: a 40 day trial, after that RAR
> needs a license from RARLAB to keep creating archives. Opening and extracting RAR files does not need it (7-Zip
> does that). Add `--no-rar` to skip it (`... | bash -s -- --no-rar`); Xplora can still fetch it later from
> Options > General > Archives or the first time you pick Compress to > RAR File. `--uninstall` removes it too.

| You want | Command |
|---|---|
| No root, just for your user (AppImage in `~/.local`) | `curl -fsSL https://raw.githubusercontent.com/Kxinha/Xplora/main/install.sh \| bash -s -- --user` |
| Without RAR for Linux | `curl -fsSL https://raw.githubusercontent.com/Kxinha/Xplora/main/install.sh \| bash -s -- --no-rar` |
| Remove Xplora | `curl -fsSL https://raw.githubusercontent.com/Kxinha/Xplora/main/install.sh \| bash -s -- --uninstall` |
| Download from GitLab instead | `curl -fsSL https://gitlab.com/kxinha/Xplora/-/raw/main/install.sh \| XPLORA_MIRROR=gitlab bash` |

Or download a file yourself from the [latest release](https://github.com/Kxinha/Xplora/releases/latest)
(the same files are on [GitLab](https://gitlab.com/kxinha/Xplora/-/releases)):

| System | File | Command |
|---|---|---|
| Arch, Manjaro, EndeavourOS, CachyOS | `xplora-1.7.4-1-x86_64.pkg.tar.zst` | `sudo pacman -U xplora-1.7.4-1-x86_64.pkg.tar.zst` |
| Debian 13+, Ubuntu 24.04+, Mint 22+, Pop!_OS | `xplora_1.7.4-1_amd64.deb` | `sudo apt install ./xplora_1.7.4-1_amd64.deb` |
| Fedora 40+, openSUSE Tumbleweed | `xplora-1.7.4-1.x86_64.rpm` | `sudo dnf install ./xplora-1.7.4-1.x86_64.rpm` |
| Any other (glibc 2.38+) | `Xplora-1.7.4-x86_64.AppImage` | `chmod +x Xplora-*.AppImage && ./Xplora-*.AppImage` |

Check the download with `sha256sum -c SHA256SUMS --ignore-missing`. The packages need GTK 4.14 or newer (already
there on any of the systems above); the AppImage brings its own GTK and only needs FUSE, which desktops have.

**What comes along, so nothing is missing later.** The packages pull in 7-Zip, poppler (PDF pages), GStreamer with
its good plugins and the FFmpeg decoders (gst-libav), ExifTool and FFmpeg, all from your distro's own repositories,
so 7z files, PDF pages, videos, music in Quick Look and full metadata editing/removal work right after installing.
The AppImage carries the same things inside it (including ExifTool and a decoders only FFmpeg built from Ubuntu's own
source package; the list of bundled packages is in `usr/share/doc/xplora/bundled-packages.txt`). GStreamer 1.28.0 to
1.28.8 crash on some MP3 files (fixed in 1.28.9), so with those versions Xplora shows an MP3's details instead of playing it.

Works on **KDE Plasma and GNOME, on Wayland and on X11**. Each release is tested on all four combinations
(KDE in a nested KWin, GNOME Shell 50 headless) and installed in clean Arch, Fedora 44, Debian 13,
Ubuntu 24.04 and 26.04 systems, see [Tests](#tests).

## Use Xplora to browse, open, and save files

Set Xplora as your default file manager in your desktop settings, or run:

```sh
xdg-mime default io.github.kxinha.Xplora.desktop inode/directory
```

To use Xplora for **Open File** and **Save As** in apps that use the desktop portal:

1. Install the Arch, Debian, or RPM package and make sure `xdg-desktop-portal` is installed.
2. Open your active portal configuration under `~/.config/xdg-desktop-portal/`. If you
   have no override, copy the distribution's desktop-specific configuration from
   `/usr/share/xdg-desktop-portal/` to that directory with the same name, such as
   `kde-portals.conf` on Plasma or `gnome-portals.conf` on GNOME.
3. In the `[preferred]` section, add or replace this key, keeping the other settings:

   ```ini
   org.freedesktop.impl.portal.FileChooser=xplora
   ```

4. Sign out and back in. To switch back, restore the previous value or remove
   the added line, then sign out and back in again.

The selector opens the full Xplora window with its tabs, Quick access, views and Options. Use the controls at the bottom to open or save from the active tab.
Apps with their own file chooser continue to use it. The AppImage supports
the default file manager setting. The portal registration is included in the
native packages and in source installs to a prefix your portal scans.

### Replacing Dolphin completely on KDE Plasma

Even after setting Xplora as the default file manager and configuring `kde-portals.conf`, three things on KDE Plasma can still open Dolphin or KDE's Dolphin-style file dialog (`KFileWidget`):

* **Native Qt6 and GTK3 apps** outside Flatpak (such as Kate, Gwenview, VLC, PrismLauncher, or custom Qt6 apps) ignore the desktop portal by default and open KDE's built-in KIO file dialog or GTK3's built-in dialog.
* **"Show in folder" requests** from browsers, Steam, Discord, and other apps call the `org.freedesktop.FileManager1` D-Bus service, which activates Dolphin when Dolphin is still installed.
* **The `Meta+E` shortcut** is bound directly to Dolphin in Plasma's shortcuts.

To replace all of them (everything stays in `~/.config` and `~/.local`, no root required):

1. **Default file manager and FileChooser portal.** Follow the two steps in the section above (`xdg-mime` for `inode/directory` and `org.freedesktop.impl.portal.FileChooser=xplora` in `~/.config/xdg-desktop-portal/kde-portals.conf`).

2. **Route native Qt6 and GTK3 file dialogs through the portal.** Create `~/.config/environment.d/90-xplora-portal.conf`:

   ```sh
   mkdir -p ~/.config/environment.d
   cat > ~/.config/environment.d/90-xplora-portal.conf <<'EOF'
   PLASMA_INTEGRATION_USE_PORTAL=1
   GTK_USE_PORTAL=1
   EOF
   ```

   `PLASMA_INTEGRATION_USE_PORTAL=1` tells Plasma's Qt6 platform theme (`plasma-integration`) to route `Open` / `Save As` dialogs through `xdg-desktop-portal` to Xplora while keeping KDE's Breeze theme, icons, colours and menus untouched. `GTK_USE_PORTAL=1` does the same for native GTK3 apps (and does not affect GTK4 apps such as Xplora itself).

   Sign out and back in, or apply to newly launched apps in the current session right away:

   ```sh
   systemctl --user set-environment PLASMA_INTEGRATION_USE_PORTAL=1 GTK_USE_PORTAL=1
   dbus-update-activation-environment --systemd PLASMA_INTEGRATION_USE_PORTAL=1 GTK_USE_PORTAL=1
   ```

3. **Route "Show in folder" (`org.freedesktop.FileManager1`) to Xplora.** Override Dolphin's D-Bus service in your user session (requires PyGObject: `python-gobject` on Arch, `python3-gi` on Debian/Ubuntu, `python3-gobject` on Fedora/openSUSE):

   ```sh
   mkdir -p ~/.local/libexec ~/.local/share/dbus-1/services
   cat > ~/.local/libexec/xplora-file-manager <<'EOF'
   #!/usr/bin/env python3
   """Route org.freedesktop.FileManager1 requests to Xplora."""
   import os, shutil
   from gi.repository import Gio, GLib

   IFACE = "org.freedesktop.FileManager1"
   PATH = "/org/freedesktop/FileManager1"
   XML = (
       f'<node><interface name="{IFACE}">'
       '<method name="ShowFolders"><arg type="as" direction="in"/><arg type="s" direction="in"/></method>'
       '<method name="ShowItems"><arg type="as" direction="in"/><arg type="s" direction="in"/></method>'
       '<method name="ShowItemProperties"><arg type="as" direction="in"/><arg type="s" direction="in"/></method>'
       '</interface></node>'
   )
   loop = GLib.MainLoop()

   def handle(conn, sender, path, iface, method, params, inv):
       uris, startup_id = params.unpack()
       xplora = shutil.which("xplora") or os.path.expanduser("~/.local/bin/xplora")
       try:
           if uris:
               launcher = Gio.SubprocessLauncher.new(Gio.SubprocessFlags.NONE)
               if startup_id:
                   launcher.setenv("DESKTOP_STARTUP_ID", startup_id, True)
               launcher.spawnv([xplora, "--", *uris])
       except GLib.Error as err:
           inv.return_dbus_error(f"{IFACE}.LaunchFailed", err.message)
       else:
           inv.return_value(None)

   info = Gio.DBusNodeInfo.new_for_xml(XML)
   owner = Gio.bus_own_name(
       Gio.BusType.SESSION, IFACE, Gio.BusNameOwnerFlags.NONE,
       lambda conn, _: conn.register_object(PATH, info.interfaces[0], handle),
       None, lambda *_: loop.quit(),
   )
   loop.run()
   Gio.bus_unown_name(owner)
   EOF
   chmod +x ~/.local/libexec/xplora-file-manager

   cat > ~/.local/share/dbus-1/services/org.freedesktop.FileManager1.service <<EOF
   [D-BUS Service]
   Name=org.freedesktop.FileManager1
   Exec=$HOME/.local/libexec/xplora-file-manager
   EOF
   ```

   Because Xplora opens a file's parent folder and selects the file when given a file URI, `ShowItems` ("Show in folder") highlights the item just like Explorer.

4. **Rebind `Meta+E`.** Open **System Settings > Keyboard > Shortcuts**, clear `Meta+E` from Dolphin, and assign `Meta+E` to **Xplora**.

5. **Sign out and back in** so D-Bus and every part of the session pick up all changes. Optionally, you can uninstall Dolphin afterwards (e.g. `sudo pacman -R dolphin` on Arch; on Debian, Ubuntu or Fedora check what your package manager wants to remove first in case a Plasma metapackage depends on it).

To switch back to Dolphin later:

```sh
rm -f ~/.config/environment.d/90-xplora-portal.conf \
      ~/.local/share/dbus-1/services/org.freedesktop.FileManager1.service \
      ~/.local/libexec/xplora-file-manager
xdg-mime default org.kde.dolphin.desktop inode/directory
```

Then remove or revert `org.freedesktop.impl.portal.FileChooser=xplora` in `~/.config/xdg-desktop-portal/kde-portals.conf`, rebind `Meta+E` if needed, and sign out and back in.

## Features

* **Windows 11 layout**: tabs in the title bar, command bar, breadcrumb address bar, sidebar with Home, Quick access
  (pin any folder), This PC, drives and Recycle Bin, status bar, details/preview pane.
* **Home**: pinned folders and recent files (can be turned off and cleared in Options > Privacy). Pick several
  recent files with Ctrl or Shift, see the selected one in the preview pane, Space opens it in Quick Look.
* **Drives that are not mounted yet**, like Dolphin: a Windows partition or a second disk shows in This PC and the
  sidebar with an orange mark. Open it, type your password once and it opens. Two things Dolphin does not do:
  **Let me write to it** (on by default) mounts NTFS, exFAT and FAT as yours and makes you the owner of ext4,
  btrfs or xfs drives, so you can save there right away; **Mount it at every start** writes the `/etc/fstab` line
  for you (`/mnt/<name>`, with `nofail` so the PC still starts when the drive is missing). Right click a drive to
  turn that on or off later. Works through UDisks2 and polkit, the same as Dolphin and GNOME Files, so it is the
  same on every distro.
* **Network places**, like Nautilus: browse the local network (`network:///`) and connect to **Windows shares (SMB)**,
  **SSH (SFTP)**, **FTP**, **FTPS** (explicit and implicit TLS), **WebDAV** (HTTP and HTTPS), **NFS** and **AFP**
  through GVFS. Use **Connect to server** from the Network section in the sidebar, This PC or the `...` menu, or type
  any address (`sftp://user@server/folder`, `smb://server/share`, `\\server\share`) straight into the address bar.
  Passwords and TLS certificates are handled through GTK's mount dialog (with optional keyring saving); saved and
  connected places appear in the sidebar and on This PC with Disconnect, Keep/Remove and Copy address, and clear
  messages when a GVFS backend package is missing.
* **Hide sections** like Windows 11: click a heading on Home or This PC (Quick access, Recent files, Folders,
  Devices and drives, Network locations) to hide it, click again to show it. Xplora remembers it in new tabs and after a restart.
* **Start folder** of your choice: Home, This PC, where you left off, or **always the same folder** (right click any
  folder > Always open Xplora here). New windows and new tabs open it too. Tabs can be restored on start.
* **Views**: extra large, large, medium and small icons, list, details, tiles, content. Image thumbnails shared
  with Dolphin, Gwenview and Nautilus (`~/.cache/thumbnails`). Ctrl + mouse wheel in Details makes the icons
  bigger (18 to 64 px, Options > View remembers it) before it moves on to the other views; from 32 px on Details
  shows thumbnails too. Natural sort, folders first.
* **Expandable folder tree in Details**: click the arrow next to any folder to peek inside subfolders in place
  without leaving the current folder. `Ctrl+Shift+Right` expands all, `Ctrl+Shift+Left` collapses all, `*` expands
  everything inside the selected folders, and `Right`/`Left` toggles one folder. Choose between the **modern arrows**
  look and the **classic dotted lines and `+/-` boxes** look (View > Folder tree or Options > View).
* **Column manager & customizable columns**: right click a column title (or View > Columns) to toggle Date modified,
  Type, Size, Date created, Permissions and Owner, **Add empty column** (a blank resizable spacer column you can
  drag wider or narrower, rename and move anywhere), or open **Manage columns…** to reorder columns, set exact
  widths and add **Note** (`user.xdg.comment`) or any **ExifTool metadata** column (Dimensions, Duration, Artist,
  Album, Camera, Rating, etc.). A selection box starts anywhere on a row except the icon and name (those drag the
  file), Ctrl + box adds to the selection.
* **Metadata viewer, editor and batch removal**: right click any file > **Metadata > View and edit all metadata…**
  (or the **Metadata** tab in Properties) to view, filter, add, edit or delete every metadata tag of images, videos,
  audio, PDFs and Linux extended attributes (ExifTool + lossless FFmpeg stream copy). Select one or many files >
  **Metadata > Remove all metadata…** to strip every tag in place or create clean copies, with options to keep photo
  orientation/color profile, song cover art, date modified and/or strip extended attributes.
* **Windows 11 look** in light and dark (the default): Xplora's own colourful folder, drive and file icons, the
  Segoe UI font when you have it or [Selawik](https://github.com/microsoft/Selawik) (Microsoft's open font with the
  same metrics, bundled), and Explorer's light blue selection. Prefer your desktop? Options > Appearance > Style >
  Linux desktop uses your icon theme and font instead.
* **Themes**: follow the system, light, dark or true black; Windows blue, KDE accent or any colour; compact mode;
  your own CSS (Options > Appearance > Edit custom CSS).
* **File operations** in the background with progress, speed and time left, cancel, a Windows style conflict
  dialog (Replace, Skip, Keep both, for all), `name - Copy.ext` naming, undo/redo of copy, move, rename, new,
  recycle and links, cut/copy/paste that works with Dolphin and Nautilus, drag and drop (Ctrl/Shift/Alt to force
  copy/move/link), Recycle Bin with restore on every drive.
* **Archives built in** (libarchive, no extra program for the common formats): right click > **Compress to** ZIP,
  7z, TAR.GZ, TAR.XZ, TAR.ZST or RAR, **Other formats** (TAR.BZ2, TAR.LZ4, TAR.LZ, TAR.LZMA, TAR, CPIO, ISO 9660
  with long names, WIM) or **This file alone** (GZ, BZ2, XZ, ZST, LZ4, LZ, the way a single log or image is
  usually packed). **Additional options** picks the format, the level, the method inside a ZIP (Deflate, BZip2,
  LZMA, XZ, Zstandard) or a 7z (LZMA2, LZMA, PPMd, BZip2, Deflate, Zstandard, Store) and a password (AES-256 ZIP or
  ZipCrypto for old Windows, 7z with hidden file names, RAR). **Extract all...** to a folder you choose,
  **Extract here**, **Extract to "name\"** (a single top folder is never doubled), several archives at once, password
  prompt, progress with cancel, protection against `../` paths. **ZIP, 7z, RAR, TAR, ISO, CPIO, .deb, .rpm, .zipx
  and the rest open like folders**, as in Windows: browse, preview, copy files out (Options > General can turn that
  off). It also reads Brotli (`.br`, `.tar.br`), LZO (`.lzo`, `.tar.lzo`), plain `.lz` and `.lz4`, CAB, LHA, XAR,
  ARJ, AR and WIM.

  | Kind | Make | Open |
  |---|---|---|
  | ZIP (Deflate, BZip2, LZMA, XZ, Zstandard), 7z (LZMA2, LZMA, PPMd, BZip2, Deflate, Zstandard), RAR | yes | yes |
  | TAR with gz, xz, zst, bz2, lz4, lz, lzma, or none | yes | yes |
  | One file: gz, bz2, xz, zst, lz4, lz | yes | yes |
  | ISO 9660, CPIO, WIM | yes | yes |
  | Brotli, LZO, .zipx, .deb, .rpm, CAB, LHA, XAR, ARJ, AR | | yes |

* **Quick Look**: select a file and press **Space** for a big preview of images, PDFs (page by page), videos, music
  and text; arrows go to the next file, Space or Esc closes, Enter opens it. F11 or a double click fills the
  screen. Videos, music and PDFs also show in the preview pane (Alt+P), with a button for the bigger view. Type the
  volume in percent (2, 70...), it is kept for the next file.
* **Options** explain themselves: every setting has a **?** button that says what it does.
* **Open with > Choose another app**, like Windows 11: search your apps, "Always use this app to open .ext files"
  sets the default for every program on your desktop (mimeapps.list). Files with no app ask instead of failing.
* **Bulk rename** (like PowerRename): select several items and press F2. Search and replace with or without regular
  expressions, `${n}` numbering with start and digits, name only or extension only, lower, UPPER, Sentence or
  Title case, live preview that flags clashes. One Ctrl+Z undoes all of it.
* **Folder sizes** in the Size column, worked out in the background, never on network drives (Options > View).
* **Dual pane**: F3 opens a second folder view beside the first, **F5** copies and **F6** moves the selection to the
  other pane (with one pane F5 still refreshes). Ctrl+W or F3 closes it.
* **Find duplicate files** (right click a folder or empty space): same size, then the first and last 64 KB, then a
  full SHA-256. Keep newest or Keep oldest checks the rest, they go to the Recycle Bin, one copy always stays.
* **Image tools** (right click images > Image): resize to Small, Medium, Large or Phone (fits the box, never bigger
  than the original, like PowerToys Image Resizer), rotate left or right in place, convert to JPG, PNG or WebP.
* **Set as desktop background** (right click a picture), like Windows. With more than one screen on KDE Plasma
  or Xfce it asks which one: This screen, Screen 2... or All screens. GNOME, Cinnamon, MATE and Budgie get it on
  the whole desktop through their own settings, any other desktop through the XDG desktop portal.
* **What's using this?** (like PowerToys File Locksmith): the programs holding a file or anything inside a folder
  open (open files, working folder, the program itself, mapped libraries), with End task and Force end.
* **Search as strong as KFind**: multithreaded, results stream in, plus an Advanced search panel (Ctrl+Shift+F).
  Tokens you can type in the search box:

  | Token | Example |
  |---|---|
  | wildcards / extension | `*.pdf`, `ext:jpg,png` |
  | kind | `kind:image`, `kind:folder`, `kind:broken`, `kind:special` |
  | size | `size:>100MB`, `size:10MB..1GB`, `size:empty`, `size:huge` |
  | modified | `modified:today`, `modified:week`, `modified:3d`, `modified:2026-01-01..2026-06-30` |
  | text inside files | `content:"some text"` (binary files skipped unless `binary:yes`) |
  | regex on the name | `regex:^IMG_\d+` |
  | owner / permissions | `owner:root`, `perm:suid`, `perm:world-writable`, `perm:755` |
  | other | `depth:2`, `hidden:no`, `empty:yes`, `case:yes`, `system:yes` |

* **Disk usage** (like WinDirStat, QDirStat and SpaceSniffer): four views. **Overview** shows the folder on its
  drive (this folder, the rest, free), what compression or sparse files save, kinds of files, the biggest folders
  and the biggest files. **Tree and map**, **Tree** and **Map**: a size sorted tree with share bars and a squarified,
  colour coded map, drawn as **boxes with names** (every folder a frame with its name and size, files inside, like
  SpaceSniffer) or **cushions**. Hover to see, click to find, double click to zoom, back button or the mouse's
  back key to zoom out, right click to open, recycle or delete. Stays on one drive unless you ask.
  Like SpaceSniffer, a whole drive shows its **free space** as one more dashed box, **−** / **+** draw fewer or
  more **levels** of folders inside each other, and right click **Hide contents in map** closes a folder into one
  box or **Hide in map** takes it out, so a full drive stays readable; **Show everything hidden** brings it all back.
  Results are **remembered** like in Baobab (gzipped in `~/.cache/xplora/du`, the newest 12 folders): coming back,
  another tab or the next start shows the last result at once, which matters on network drives. **Scan again**
  reads the drive anew. The tree's column borders follow the mouse and are remembered; right click a title for
  **Size columns to fit**.
* **Real size of compressed files**: on btrfs with zstd, lzo or zlib (Fedora, openSUSE, many Arch setups) `du`
  and every file manager show the size before compression. Xplora shows what the drive really keeps, the same
  numbers `compsize` gives, in Disk usage, its Overview (saved per method) and Properties. btrfs tells that to
  root only, so the packages ship a tiny reader, `xplora-fscomp`, run through pkexec with your own file rights
  (it never looks into a file you could not read) and allowed for the person at the PC without a password. Turn
  it off with **Real size after compression** in Disk usage. ZFS, bcachefs and NTFS already count compression in
  the size on disk, Xplora names the method and what it saves; F2FS shows the compressed files and the space
  saved. The AppImage cannot run the reader (root cannot open its mount), it shows the sizes before compression.
* **Properties** that show everything: General (rename, opens with, folder size, hidden, and Read-only like Windows for one or many items; for a folder it asks whether it is the folder only or everything inside; chmod a-w, off gives write back by your umask), Permissions
  (rwx grid, setuid/setgid/sticky, chmod number, group, recursive apply, ACL, your effective access), Details
  (inode, blocks, sparse files, device, nanosecond times including birth time, MIME by content and by name,
  lsattr flags, capabilities, xattrs, which processes have it open), Hashes (MD5, SHA-1, SHA-256, SHA-512 with compare).
  On a compressing drive General also shows the method and the real size on disk.
* **Update notice**: once a day Xplora asks GitHub (GitLab as fallback) for the latest version number and shows a bar
  with Update now (downloads and installs it, the password is asked once with a desktop dialog, then Restart now opens it;
  AppImage copies replace their own file without root), What's new, Skip this version and close. Turn it off in
  Options > General > Updates, or press Check now there. Only the version number is fetched.

## Keyboard shortcuts

Press **F1** in the app for the full sheet. The main ones:

| Keys | Action |
|---|---|
| Alt+Left / Backspace, Alt+Right, Alt+Up | Back, forward, up |
| Ctrl+L / Alt+D / F4 | Type an address |
| Ctrl+F / Ctrl+E, Ctrl+Shift+F | Search, advanced search |
| Space | Quick Look |
| F3, F5, F6 | Dual pane, copy to the other pane, move to the other pane |
| Ctrl+Alt+Z, Ctrl+Alt+Shift+Z | Compress to ZIP, compress with options |
| Ctrl+Alt+X, Ctrl+Alt+Shift+X, Ctrl+Alt+E | Extract to a folder, extract here, extract all to... |
| Ctrl+T, Ctrl+W, Ctrl+Shift+T, Ctrl+Tab | New tab, close tab, reopen closed tab, next tab |
| Ctrl+N | New window |
| Ctrl+C, Ctrl+X, Ctrl+V, Ctrl+Shift+C | Copy, cut, paste, copy as path |
| F2, Delete, Shift+Delete | Rename (Bulk rename with several selected), Recycle Bin, delete permanently |
| Ctrl+Z, Ctrl+Y | Undo, redo |
| Ctrl+Shift+N | New folder |
| Alt+Enter | Properties |
| Ctrl+Shift+1 ... 8, Ctrl+wheel | View modes, icon size |
| Ctrl+H, Alt+P | Hidden items, details/preview pane |
| Ctrl+Shift+U, Ctrl+Alt+T | Disk usage, terminal here |
| Ctrl+comma | Options |

## Address bar aliases

| You type | You get |
|---|---|
| `This PC`, `Computer`, `shell:mycomputerfolder` | All drives |
| `Recycle Bin`, `Lixeira`, `shell:recyclebinfolder` | Recycle Bin |
| `C:\`, `C:\Users\you` | `/`, `/home/you` |
| `%USERPROFILE%`, `%APPDATA%`, `%LOCALAPPDATA%`, `%TEMP%` | `~`, `~/.config`, `~/.local/share`, `/tmp` |
| `%PROGRAMFILES%`, `%WINDIR%`, `%PROGRAMDATA%` | `/usr`, `/usr`, `/var/lib` |
| `shell:desktop`, `shell:downloads`, `shell:personal`, `shell:startup`, `shell:fonts` | The matching Linux folders |
| `\\server\share` | `smb://server/share` |
| `cmd`, `powershell`, `wt`, `terminal` | A terminal in this folder |
| `notepad`, `calc`, `mspaint`, `taskmgr`, `control` | The Linux equivalents |
| any program name | Runs it in this folder |

## Build and run

Needs GTK 4.14 or newer, GLib 2.76 or newer, fontconfig, libarchive 3.6 or newer (headers to build, the library at run
time), meson and ninja. At run time (the packages bring these): `7z` (7-Zip) for making and opening password protected
7z files and opening password protected RAR, poppler (`pdftocairo`) for PDF pages in Quick Look, GStreamer good plugins
and gst-libav for video and music. Optional: `ffmpeg` or webp-pixbuf-loader for Convert to WebP, RAR for Linux (see
[Install](#install)) for making RAR files.

```sh
meson setup build --buildtype=release
ninja -C build
./build/xplora                # or: ./build/xplora ~/Downloads
```

Install for your user only:

```sh
meson setup build --prefix=$HOME/.local --buildtype=release
ninja -C build install
```

Xplora uses GTK's cairo renderer on purpose (`GSK_RENDERER=cairo` unless you set another one): the GL/Vulkan
renderers load the GPU driver and cost about 300 MB more RAM for no visible gain in a file manager. On X11 GTK would
still open a GL context at startup (about 55 MB of Mesa/LLVM and a dozen threads), so Xplora turns GL and Vulkan off
in GDK too. Programs you open from Xplora do not inherit any of these settings.

The release files come from `packaging/build.sh` (needs podman, bsdtar, dpkg-deb and rpmbuild, no root): it compiles
once in an Ubuntu 24.04 container, the oldest GTK Xplora supports, and puts that same binary in every package.

## Memory and CPU

Measured in the isolated test session (nested KWin, 1400x860), RSS / PSS:

| Situation | Xplora | Dolphin (same session) |
|---|---|---|
| Home, just opened | 62 MB / 31 MB | 113 MB RSS |
| 3000 files in details view | 80 MB / 49 MB |  |
| /usr/bin (2833 programs) | 105 MB / 73 MB | 115 MB RSS |
| Idle | 0 CPU ticks in 5 s |  |

Memory goes back down when you leave a big folder. On X11 (Xvfb + Openbox, 1200x700, Fedora 44 container) Home uses
about 31 MB PSS with 12 threads since 1.2.4, it was about 84 MB with 45 threads before GL was turned off.
1.8.0 against 1.7.4 in the same session (3 runs each): Home 30.8 / 30.7 MB PSS, `/usr/bin` in Details 43.1 / 43.1 MB,
Disk usage of `/usr` 70.9 / 71.2 MB and 330 / 350 ms of CPU, 0 CPU when idle. Since 1.8.0 a Disk usage result is
dropped a minute after the tab went elsewhere, so that memory comes back (1.7.4 kept it until the tab closed).
1.5.0 was measured against 1.4.1 in the same container (Home, 10 000 files, 600 photos in Details and Large icons):
the same within 0.5 MB and 0 CPU when idle; the numbers are in [the release notes](docs/releases/v1.5.0.md).

## Tests

Nothing touches your real session or files. The app tests run in a bubblewrap sandbox with a nested
`kwin_wayland --virtual`, a throwaway home and no network:

```sh
tests/make-seed.sh                                   # builds /tmp/xplora-seed
FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/fileops.sh; kill $XP_PID'
cp rarlinux-x64-723.tar.gz /tmp/xplora-test/          # the unmodified file from rarlab.com, served as file://
FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/archives.sh; kill $XP_PID'
FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/features.sh; kill $XP_PID'
FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/diskusage.sh; kill $XP_PID'
FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/startfolder.sh'
FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/look.sh'
FX_X11=1 FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/x11.sh'   # KDE on X11 (Xwayland)
tests/sandbox.sh -w 1400x860 'source tests/update.sh'   # update bar with a file:// release and a fake installer
tests/x11-input.sh      # real mouse (xdotool) on X11: one click selects, double click opens, column borders
tests/selection.sh      # real mouse: Recent files picking, column menu, selection box, Details zoom, Quick Look full screen and volume
tests/sections.sh       # real mouse: hide Folders on This PC, kept in new tabs and after a restart
tests/readonly.sh       # real mouse: Read-only in Properties for a file, several files and folders, checked with stat
FX_OUTPUTS=2 tests/sandbox.sh -w 1200x800 'source tests/wallpaper.sh'   # real plasmashell on two screens
TAG=-new tests/themes.sh   # Fedora + Openbox on X11 with Breeze, Adwaita, adw-gtk3, Arc (like LXQt)
tests/packages.sh       # installs dist/ packages in clean Arch, Fedora, openSUSE, Debian, Ubuntu containers (Xvfb)
tests/gnome.sh          # GNOME Shell 50 headless in a Fedora container, Wayland and X11
tests/installer.sh      # install.sh in clean Arch, Fedora, Debian (sudo), Ubuntu, openSUSE; --user and --uninstall
tests/vm-mount.sh       # real VMs (KVM): mounting drives that are not mounted yet, fstab, restarts, on 5 distros
tests/vm-fscomp.sh      # real VMs (KVM): btrfs zstd real size against compsize, ZFS and F2FS with zstd
tests/network.sh        # real OpenSSH (sftp), vsftpd (ftp/ftps), Samba (smb) and Apache mod_dav (dav) in a Fedora container
tests/sandbox.sh -w 1300x800 'source tests/mount-shots.sh'   # screenshots of the mount window, pretend UDisks2 on a private bus
```

| Check | What it proves |
|---|---|
| `fileops.sh` (20 checks) | copy, move, undo/redo, Recycle Bin and restore, conflicts, zip, links, checked on the real file system |
| `archives.sh` (106 checks) | every Compress to format and method holds the files intact (checked with bsdtar, 7z, python zipfile, gzip, xz, zstd, lz4, lzip), ISO long names, one file alone, passwords (AES ZIP, ZipCrypto, 7z with hidden names, 7z PPMd, RAR), RAR fetched from the official package, extract three ways, wrong password asks again, several archives, Brotli, LZO (with and without checksums, broken files leave nothing), `.lz`, `.lz4`, `.zipx`, `.deb`, `.iso` and `.xar` as folders, zip slip blocked, browsing inside a ZIP |
| `features.sh` (43 checks) | folder sizes sort, Quick Look for text, PDF, image, video and audio (really playing), Bulk rename with regex and numbering plus undo, Open with and Always, dual pane F5/F6, image resize/convert/rotate, duplicates to the Recycle Bin, What's using this with End task |
| `du-cols.sh` (27 checks) | with a real mouse in the Disk usage tree: each border follows the mouse and only moves its own column, widths saved and restored, Size columns to fit, cells under their titles, a column stops at its title and at the list width, menus whole, nothing left behind after switching views, list and map divider keeps its share, a narrow window scrolls instead of cutting |
| `diskusage.sh` (37 checks) | sizes like `du` (hard links once, sparse files empty), the four views, boxes and cushions drawn, the Overview cards, a file found in the map from the Overview, zoom, views saved, Back right away keeps the result, after leaving the result is dropped and the memory given back (63 MB with `/usr` scanned, 36 MB after), coming back reads the remembered result and Scan again the drive, hide contents / hide / show everything, fewer and more levels, hidden items remembered across tabs, the free space box only on a whole drive, 0 CPU while idle |
| `startfolder.sh` (6 checks) | "Always this folder" for new windows, new tabs and restarts, saved tabs still work without it |
| `update.sh` (19 checks) | update bar shows for a newer release only, Skip, Check now, Update now runs the installer without a terminal, failure message, turned off means no request at all |
| `x11-input.sh` (25 checks) | with a real mouse and keyboard: Home cards, recent files and folders open on double click (one click with Single click on), dragging a column border changes only that column, Space opens Quick Look and arrows move in it, right click menu items (Properties, Analyze disk usage) really run when clicked, 60 wheel notches on a list that cannot scroll cost under 100 ms of CPU, a quick drag on a file moves it while a quick drag on empty space draws a selection box |
| `selection.sh` (24 checks) | with a real mouse: Ctrl and Shift picking in Recent files with the preview following, Quick Look from Home, the column title menu hides and shows Type, a box from the empty part of a row, Ctrl + box adds, a drag on the name still moves the file, Ctrl + wheel through the Details icon sizes, thumbnails in Details from 32 px only, Quick Look full screen on double click and Esc, typed volume 2% kept for the next file |
| `sections.sh` (8 checks) | with a real mouse: hiding Folders on This PC moves the drives up, stays hidden in a new tab and after a restart, shows again, Quick access on Home hides too |
| `readonly.sh` (16 checks) | with a real mouse: Read-only on a file (644 to 444 and back, 755 to 555 keeps run), two files with one already read-only, a folder alone or with everything inside, Cancel in the folder question, the Permissions tab following the box, all checked with stat |
| `wallpaper.sh` (7 checks) | Set as desktop background with a real plasmashell on two screens: the right screen only, all screens, the left screen only with a name that has spaces and accents, checked in Plasma's config and by the colour really shown on each screen; `gnome.sh` checks GNOME's setting |
| `themes.sh` | readable on third party GTK themes (Breeze on LXQt, adw-gtk3, Arc) |
| `look.sh`, `x11.sh`, `gnome.sh` | Windows icons and Selawik really in use (asked from the running app), light and dark, Wayland and X11 |
| `packages.sh` | each package installs and runs on Arch, Fedora, openSUSE, Debian, Ubuntu 24.04 and 26.04, and the AppImage on a system without GTK; then, right after installing, a WebM, an MP4 (H.264) and an MP3 really play in Quick Look, a PDF page renders and 7z makes and tests a password protected archive, and no GL driver (Mesa, LLVM, NVIDIA, Vulkan) is loaded |
| `vm-mount.sh` | in real Ubuntu 24.04, Fedora 45, Debian 13, Arch and openSUSE Tumbleweed VMs with a disk holding NTFS, exFAT, ext4, EFI and Windows recovery partitions: only the drives you would use are offered, a clear message when no password window can be shown (and nothing changed), each file system mounts writable for the user, ext4 files owned by root become the user's, the fstab lines are right, after a restart the drives are mounted and writable, and the PC still starts with the disk removed |
| `network.sh` (21 checks) | in an isolated Fedora container against real OpenSSH (SFTP), vsftpd (FTP and FTPS with explicit TLS), Samba (SMB) and Apache `mod_dav` (WebDAV): Connect to server dialog, password and self-signed TLS certificate prompts, pasting a local file to SFTP with immediate refresh, address bar with no FUSE path, live sidebar and This PC updates, Disconnect, wrong password + Cancel + F5 retry, forgetting saved places, missing `gvfs-nfs` message and zero GLib criticals |
| `vm-fscomp.sh` | in a real Fedora 45 VM on its own btrfs with zstd: the helper gives exactly the numbers of `compsize` as root, with the user's identity and through pkexec, never looks into a file or folder only root may read (a `PKEXEC_UID` set by the user changes nothing), Disk usage and Properties show the same exact sizes, switching it off gives `du`'s numbers, and without polkit's yes a clear message; in Ubuntu 24.04 a ZFS pool and an F2FS drive with zstd: method, sizes like `du`, and F2FS's saved space really is freed when released |
| `installer.sh` | the curl one-liner installs, updates and removes on each distro, refuses a file whose sha256 differs, puts RAR for Linux in the user's home and removes it again |

The UI tours (`ui-tour*.sh`) and the checks above save screenshots to `/tmp/xplora-test/`.

## Licence

GPL-3.0-or-later. The bundled Selawik font is © Microsoft, under the SIL Open Font License 1.1
(`data/fonts/OFL.txt`). Xplora's icons are original drawings made by `tools/gen-win-icons.py`, no Microsoft
artwork is included.
