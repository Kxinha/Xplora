# Xplora

A file explorer for Linux that looks and behaves like the Windows 11 File Explorer, written in C with GTK 4.
Made for people coming from Windows: the same shortcuts, the same address bar tricks (`C:\`, `%APPDATA%`,
`shell:desktop`, `This PC`), the same Recycle Bin and conflict dialogs. Nothing is hidden from you: hidden
files, special files, permissions, owners, ACLs, xattrs, capabilities and every timestamp are one click away.

## Features

* **Windows 11 layout**: tabs in the title bar, command bar, breadcrumb address bar, sidebar with Home, Quick access
  (pin any folder), This PC, drives and Recycle Bin, status bar, details/preview pane.
* **Home**: pinned folders and recent files (can be turned off and cleared in Options > Privacy).
* **Start folder** of your choice: Home, This PC, the last folder, or any folder. Tabs can be restored on start.
* **Views**: extra large, large, medium and small icons, list, details, tiles, content. Image thumbnails shared
  with Dolphin, Gwenview and Nautilus (`~/.cache/thumbnails`). Natural sort, folders first.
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

Needs GTK 4.12 or newer, GLib 2.76 or newer, meson and ninja. Optional at run time: `bsdtar` (libarchive) for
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
renderers load the GPU driver and cost about 300 MB more RAM for no visible gain in a file manager.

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

Everything runs in a bubblewrap sandbox with a nested `kwin_wayland --virtual`, a throwaway home and no network:

```sh
tests/make-seed.sh                                   # builds /tmp/xplora-seed
FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/fileops.sh; kill $XP_PID'
FX_HOMESEED=/tmp/xplora-seed tests/sandbox.sh -w 1400x860 'source tests/ui-tour.sh; kill $XP_PID'
```

`tests/fileops.sh` drives the app over D-Bus and checks the real file system after each step (20 checks).
The UI tours save screenshots to `/tmp/xplora-test/`.
