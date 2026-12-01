# Xplora

A file explorer for Linux that looks and behaves like the Windows 11 File Explorer, written in C with GTK 4.
Made for people coming from Windows: the same shortcuts, the same address bar tricks (`C:\`, `%APPDATA%`,
`shell:desktop`, `This PC`), the same Recycle Bin and conflict dialogs. Nothing is hidden from you: hidden
files, special files, permissions, owners, ACLs, xattrs, capabilities and every timestamp are one click away.

![Xplora in the Windows 11 light look](docs/screenshots/home.png)

| | |
|---|---|
| ![Dark look with the preview pane](docs/screenshots/dark.png) | ![Large icons with thumbnails](docs/screenshots/pictures.png) |
| ![Search by kind](docs/screenshots/search.png) | ![Disk usage with a treemap](docs/screenshots/diskusage.png) |

## Install

One line in a terminal, on any distro:

```sh
curl -fsSL https://raw.githubusercontent.com/Kxinha/Xplora/main/install.sh | bash
```

It picks the right package for your system (pacman, apt, dnf, zypper or rpm-ostree), checks its sha256 against
the release and installs it with your package manager, asking for your password once. Run it again to update.

| You want | Command |
|---|---|
| No root, just for your user (AppImage in `~/.local`) | `curl -fsSL https://raw.githubusercontent.com/Kxinha/Xplora/main/install.sh \| bash -s -- --user` |
| Remove Xplora | `curl -fsSL https://raw.githubusercontent.com/Kxinha/Xplora/main/install.sh \| bash -s -- --uninstall` |
| Download from GitLab instead | `curl -fsSL https://gitlab.com/kxinha/Xplora/-/raw/main/install.sh \| XPLORA_MIRROR=gitlab bash` |

Or download a file yourself from the [latest release](https://github.com/Kxinha/Xplora/releases/latest)
(the same files are on [GitLab](https://gitlab.com/kxinha/Xplora/-/releases)):

| System | File | Command |
|---|---|---|
| Arch, Manjaro, EndeavourOS, CachyOS | `xplora-1.1.1-1-x86_64.pkg.tar.zst` | `sudo pacman -U xplora-1.1.1-1-x86_64.pkg.tar.zst` |
| Debian 13+, Ubuntu 24.04+, Mint 22+, Pop!_OS | `xplora_1.1.1-1_amd64.deb` | `sudo apt install ./xplora_1.1.1-1_amd64.deb` |
| Fedora 40+, openSUSE Tumbleweed | `xplora-1.1.1-1.x86_64.rpm` | `sudo dnf install ./xplora-1.1.1-1.x86_64.rpm` |
| Any other (glibc 2.38+) | `Xplora-1.1.1-x86_64.AppImage` | `chmod +x Xplora-*.AppImage && ./Xplora-*.AppImage` |

Check the download with `sha256sum -c SHA256SUMS --ignore-missing`. The packages need GTK 4.14 or newer (already
there on any of the systems above); the AppImage brings its own GTK and only needs FUSE, which desktops have.

Works on **KDE Plasma and GNOME, on Wayland and on X11**. Each release is tested on all four combinations
(KDE in a nested KWin, GNOME Shell 50 headless) and installed in clean Arch, Fedora 44, Debian 13,
Ubuntu 24.04 and 26.04 systems, see [Tests](#tests).

## Features

* **Windows 11 layout**: tabs in the title bar, command bar, breadcrumb address bar, sidebar with Home, Quick access
  (pin any folder), This PC, drives and Recycle Bin, status bar, details/preview pane.
* **Home**: pinned folders and recent files (can be turned off and cleared in Options > Privacy).
* **Start folder** of your choice: Home, This PC, where you left off, or **always the same folder** (right click any
  folder > Always open Xplora here). New windows and new tabs open it too. Tabs can be restored on start.
* **Views**: extra large, large, medium and small icons, list, details, tiles, content. Image thumbnails shared
  with Dolphin, Gwenview and Nautilus (`~/.cache/thumbnails`). Natural sort, folders first.
* **Windows 11 look** in light and dark (the default): Xplora's own colourful folder, drive and file icons, the
  Segoe UI font when you have it or [Selawik](https://github.com/microsoft/Selawik) (Microsoft's open font with the
  same metrics, bundled), and Explorer's light blue selection. Prefer your desktop? Options > Appearance > Style >
  Linux desktop uses your icon theme and font instead.
* **Themes**: follow the system, light, dark or true black; Windows blue, KDE accent or any colour; compact mode;
  your own CSS (Options > Appearance > Edit custom CSS).
* **File operations** in the background with progress, speed and time left, cancel, a Windows style conflict
  dialog (Replace, Skip, Keep both, for all), `name - Copy.ext` naming, undo/redo of copy, move, rename, new,
  recycle and links, cut/copy/paste that works with Dolphin and Nautilus, drag and drop (Ctrl/Shift/Alt to force
  copy/move/link), Recycle Bin with restore on every drive, compress to ZIP and extract.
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

* **Disk usage** (like WinDirStat/QDirStat): size sorted tree with share bars and a squarified, colour coded treemap.
  Click to find, double click to zoom, right click to open, recycle or delete. Stays on one drive unless you ask.
* **Properties** that show everything: General (rename, opens with, folder size, read-only, hidden), Permissions
  (rwx grid, setuid/setgid/sticky, chmod number, group, recursive apply, ACL, your effective access), Details
  (inode, blocks, sparse files, device, nanosecond times including birth time, MIME by content and by name,
  lsattr flags, capabilities, xattrs, which processes have it open), Hashes (MD5, SHA-1, SHA-256, SHA-512 with compare).
* **Update notice**: once a day Xplora asks GitHub (GitLab as fallback) for the latest version number and shows a bar
  with Update now (runs the one-line installer for that version, the password is asked once with a desktop dialog;
  AppImage copies update in ~/.local without root), What's new, Skip this version and close. Turn it off in
  Options > General > Updates, or press Check now there. Only the version number is fetched.

## Keyboard shortcuts

Press **F1** in the app for the full sheet. The main ones:

| Keys | Action |
|---|---|
| Alt+Left / Backspace, Alt+Right, Alt+Up | Back, forward, up |
| Ctrl+L / Alt+D / F4 | Type an address |
| Ctrl+F / Ctrl+E / F3, Ctrl+Shift+F | Search, advanced search |
| Ctrl+T, Ctrl+W, Ctrl+Shift+T, Ctrl+Tab | New tab, close tab, reopen closed tab, next tab |
| Ctrl+N | New window |
| Ctrl+C, Ctrl+X, Ctrl+V, Ctrl+Shift+C | Copy, cut, paste, copy as path |
| F2, Delete, Shift+Delete | Rename, Recycle Bin, delete permanently |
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

Needs GTK 4.14 or newer, GLib 2.76 or newer, fontconfig, meson and ninja. Optional at run time: `bsdtar` (libarchive) for
compress/extract, `7z` for more archive formats.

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
renderers load the GPU driver and cost about 300 MB more RAM for no visible gain in a file manager. Programs you
open from Xplora do not inherit that setting.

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

Memory goes back down when you leave a big folder.

## Tests

Nothing touches your real session or files. The app tests run in a bubblewrap sandbox with a nested
`kwin_wayland --virtual`, a throwaway home and no network:

```sh
tests/make-seed.sh                                   # builds /tmp/xplora-seed
FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/fileops.sh; kill $XP_PID'
FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/startfolder.sh'
FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/look.sh'
FX_X11=1 FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/x11.sh'   # KDE on X11 (Xwayland)
tests/sandbox.sh -w 1400x860 'source tests/update.sh'   # update bar with a file:// release and a fake installer
tests/x11-input.sh      # real mouse (xdotool) on X11: one click selects, double click opens, column borders
TAG=-new tests/themes.sh   # Fedora + Openbox on X11 with Breeze, Adwaita, adw-gtk3, Arc (like LXQt)
tests/packages.sh       # installs dist/ packages in clean Arch, Fedora, Debian, Ubuntu containers (Xvfb)
tests/gnome.sh          # GNOME Shell 50 headless in a Fedora container, Wayland and X11
tests/installer.sh      # install.sh in clean Arch, Fedora, Debian (sudo), Ubuntu, openSUSE; --user and --uninstall
```

| Check | What it proves |
|---|---|
| `fileops.sh` (20 checks) | copy, move, undo/redo, Recycle Bin and restore, conflicts, zip, links, checked on the real file system |
| `startfolder.sh` (6 checks) | "Always this folder" for new windows, new tabs and restarts, saved tabs still work without it |
| `update.sh` (15 checks) | update bar shows for a newer release only, Skip, Check now, Update now runs the installer without a terminal, failure message, turned off means no request at all |
| `x11-input.sh` (13 checks) | with a real mouse: Home cards, recent files and folders open on double click (one click with Single click on), dragging a column border changes only that column |
| `themes.sh` | readable on third party GTK themes (Breeze on LXQt, adw-gtk3, Arc) |
| `look.sh`, `x11.sh`, `gnome.sh` | Windows icons and Selawik really in use (asked from the running app), light and dark, Wayland and X11 |
| `packages.sh` | each package installs and runs on its distro; the AppImage runs on a system without GTK |
| `installer.sh` | the curl one-liner installs, updates and removes on each distro, refuses a file whose sha256 differs |

The UI tours (`ui-tour*.sh`) and the checks above save screenshots to `/tmp/xplora-test/`.

## Licence

GPL-3.0-or-later. The bundled Selawik font is © Microsoft, under the SIL Open Font License 1.1
(`data/fonts/OFL.txt`). Xplora's icons are original drawings made by `tools/gen-win-icons.py`, no Microsoft
artwork is included.
