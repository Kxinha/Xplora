#!/usr/bin/env bash
# Xplora installer, https://github.com/Kxinha/Xplora
#
#   curl -fsSL https://raw.githubusercontent.com/Kxinha/Xplora/main/install.sh | bash
#
# It installs the package for this distro (.pkg.tar.zst with pacman, .deb with
# apt, .rpm with dnf, zypper or rpm-ostree) after checking its sha256 against the
# release's SHA256SUMS, so updates and removal are the usual package manager
# ones. Root is asked for once, with sudo in a terminal and pkexec otherwise.
# Running it again updates Xplora.
#
# Arguments go after "bash -s --":
#   curl -fsSL .../install.sh | bash -s -- --user        AppImage for this user only, no root
#   curl -fsSL .../install.sh | bash -s -- --uninstall   remove Xplora (package or AppImage)
#   curl -fsSL .../install.sh | bash -s -- --no-rar      skip RAR for Linux (see below)
#
# RAR: making .rar files needs RAR for Linux, which is closed source shareware by
# RARLAB and can't be shipped inside Xplora. The installer downloads the official,
# unmodified rarlinux tarball from rarlab.com, checks its sha256 and unpacks it to
# ~/.local/share/xplora/rar (for your user, no root). Its license.txt applies
# (40 day trial, then a license is needed for RAR, extracting stays free).
# --no-rar skips it; Xplora can still fetch it later from Options.
#
# Options go on the bash side of the pipe, for example "| XPLORA_MIRROR=gitlab bash":
#   XPLORA_VERSION=1.0.0    that release instead of the latest one
#   XPLORA_MIRROR=gitlab    download from GitLab instead of GitHub
#   XPLORA_FORMAT=deb       force the type (arch, deb, rpm or appimage)
#   XPLORA_RELEASE_URL=...  any other folder with the release files (also file://)
#
# Distros without pacman, apt, dnf or zypper get the AppImage for the user.
set -euo pipefail

GITHUB="https://github.com/Kxinha/Xplora"
GITLAB="https://gitlab.com/kxinha/Xplora"
APP_ID="io.github.kxinha.Xplora"

msg()  { printf '\033[1;32m==>\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m!!\033[0m %s\n' "$*" >&2; }
die()  { printf '\033[1;31mxx\033[0m %s\n' "$*" >&2; exit 1; }

# where the AppImage install puts things (all inside the user's home)
DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
AI_DIR="$DATA_HOME/xplora-appimage"
AI_FILE="$AI_DIR/Xplora.AppImage"
AI_BIN="$HOME/.local/bin/xplora"
AI_DESKTOP="$DATA_HOME/applications/$APP_ID.desktop"
AI_ICON="$DATA_HOME/icons/hicolor/scalable/apps/$APP_ID.svg"
AI_MARK="# installed by the Xplora installer (AppImage)"
RAR_DIR="$DATA_HOME/xplora/rar"
# the same file and checksum Xplora itself asks for (src/archive.c)
RAR_URL="${XPLORA_RAR_URL:-https://www.rarlab.com/rar/rarlinux-x64-723.tar.gz}"
RAR_SHA256="${XPLORA_RAR_SHA256:-759b4b6aa0d9f77131882162951193f3a0e54bf60e1d8dc4255aa308accab588}"

release_url() {
    local version="${XPLORA_VERSION:-latest}" mirror="${XPLORA_MIRROR:-github}"
    version="${version#v}"
    if [ -n "${XPLORA_RELEASE_URL:-}" ]; then
        printf '%s\n' "${XPLORA_RELEASE_URL%/}"
        return
    fi
    case "$mirror:$version" in
        gitlab:latest) echo "$GITLAB/-/releases/permalink/latest/downloads" ;;
        gitlab:*)      echo "$GITLAB/-/releases/v$version/downloads" ;;
        github:latest) echo "$GITHUB/releases/latest/download" ;;
        github:*)      echo "$GITHUB/releases/download/v$version" ;;
        *)             die "XPLORA_MIRROR must be github or gitlab" ;;
    esac
}

is_ostree() { command -v rpm-ostree >/dev/null && [ -e /run/ostree-booted ]; }

# the package manager decides, not the distro name, and pacman comes first
# because Arch can have dpkg and rpm installed as tools
detect_format() {
    if [ -n "${XPLORA_FORMAT:-}" ]; then
        case "$XPLORA_FORMAT" in
            arch|pacman) echo arch ;;
            deb|rpm|appimage) echo "$XPLORA_FORMAT" ;;
            *) die "XPLORA_FORMAT must be arch, deb, rpm or appimage" ;;
        esac
        return
    fi
    if command -v pacman >/dev/null; then echo arch
    elif command -v apt-get >/dev/null && command -v dpkg >/dev/null; then echo deb
    elif is_ostree; then echo rpm
    elif command -v dnf >/dev/null || command -v zypper >/dev/null || command -v yum >/dev/null; then echo rpm
    else echo appimage
    fi
}

package_pattern() {
    case "$1" in
        arch)     echo 'xplora-[0-9][0-9.]*-[0-9]+-x86_64\.pkg\.tar\.zst' ;;
        deb)      echo 'xplora_[0-9][0-9.]*-[0-9]+_amd64\.deb' ;;
        rpm)      echo 'xplora-[0-9][0-9.]*-[0-9]+\.x86_64\.rpm' ;;
        appimage) echo 'Xplora-[0-9][0-9.]*-x86_64\.AppImage' ;;
    esac
}

# root for one command: already root, sudo when there is a terminal to type the
# password in (or sudo needs none), pkexec otherwise (a desktop dialog)
as_root() {
    if [ "$(id -u)" -eq 0 ]; then
        "$@"
    elif [ -n "${XPLORA_SUDO:-}" ]; then
        $XPLORA_SUDO "$@"
    elif command -v sudo >/dev/null && { sudo -n true 2>/dev/null || ( : </dev/tty ) 2>/dev/null; }; then
        sudo "$@"
    elif command -v pkexec >/dev/null; then
        pkexec "$@"
    else
        die "this needs root: run it as root, install sudo, or use the AppImage with: bash -s -- --user"
    fi
}

install_package() {
    local format="$1" file="$2"
    case "$format" in
        arch) as_root pacman -U --noconfirm --needed "$file" ;;
        # apt resolves the dependencies; the path has a slash so it is read as a file
        deb)  as_root apt-get install -y "$file" ;;
        rpm)
            if is_ostree; then
                as_root rpm-ostree install -y "$file"; OSTREE=1
            elif command -v dnf >/dev/null; then
                as_root dnf install -y "$file"
            elif command -v zypper >/dev/null; then
                as_root zypper --non-interactive install --allow-unsigned-rpm "$file"
            else
                as_root yum install -y "$file"
            fi ;;
    esac
}

# the update button of a copy built from source (meson install in ~/.local or
# /usr/local): it would keep opening instead of the package, so it becomes a link
replace_copy() {
    local old="${XPLORA_REPLACE:-}"
    old="${old% (deleted)}"
    [ -x /usr/bin/xplora ] && [ -f "$old" ] && [ ! -L "$old" ] || return 0
    case "$old" in
        /usr/bin/xplora) ;;
        "$HOME"/*/bin/xplora) ln -s /usr/bin/xplora "$old.new" && mv -fT "$old.new" "$old" || warn "could not replace $old" ;;
        /usr/local/bin/xplora) as_root ln -sf /usr/bin/xplora "$old" || warn "could not replace $old" ;;
    esac
}

refresh_menus() {
    command -v update-desktop-database >/dev/null && update-desktop-database -q "$DATA_HOME/applications" 2>/dev/null || true
    command -v gtk-update-icon-cache >/dev/null && gtk-update-icon-cache -q -t "$DATA_HOME/icons/hicolor" 2>/dev/null || true
    command -v kbuildsycoca6 >/dev/null && kbuildsycoca6 >/dev/null 2>&1 || true
}

install_appimage() {
    local file="$1"
    # the update button of an AppImage kept elsewhere: only that file is replaced
    if [ -n "${XPLORA_REPLACE:-}" ] && [ -f "$XPLORA_REPLACE" ] && [ "$(readlink -f "$XPLORA_REPLACE")" != "$(readlink -f "$AI_FILE")" ]; then
        local target; target=$(readlink -f "$XPLORA_REPLACE")
        case "$target" in
            *.[Aa]pp[Ii]mage)
                if { install -m755 "$file" "$target.new" && mv -f "$target.new" "$target"; } 2>/dev/null; then
                    msg "$target updated"
                    return
                fi
                rm -f "$target.new" 2>/dev/null || true
                warn "could not write $target, installing in $AI_DIR instead" ;;
        esac
    fi
    [ "$(id -u)" -ne 0 ] || warn "installing the AppImage for root only; run it as your normal user to get it in your menu"
    mkdir -p "$AI_DIR" "$(dirname "$AI_BIN")" "$(dirname "$AI_DESKTOP")" "$(dirname "$AI_ICON")"
    install -m755 "$file" "$AI_FILE.new" && mv -f "$AI_FILE.new" "$AI_FILE"
    # the icon comes out of the AppImage itself, nothing else is downloaded
    ( cd "$tmp" && APPIMAGE_EXTRACT_AND_RUN= "$AI_FILE" --appimage-extract "$APP_ID.svg" >/dev/null 2>&1 ) || true
    [ -f "$tmp/squashfs-root/$APP_ID.svg" ] && install -m644 "$tmp/squashfs-root/$APP_ID.svg" "$AI_ICON"
    # a small launcher: without FUSE the AppImage is unpacked to /tmp and run from there
    rm -f "$AI_BIN"   # it may be a running program or a link
    cat > "$AI_BIN" <<LAUNCHER
#!/bin/sh
$AI_MARK
if ! command -v fusermount3 >/dev/null 2>&1 && ! command -v fusermount >/dev/null 2>&1; then
    export APPIMAGE_EXTRACT_AND_RUN=1
fi
exec "$AI_FILE" "\$@"
LAUNCHER
    chmod 755 "$AI_BIN"
    cat > "$AI_DESKTOP" <<DESKTOP
[Desktop Entry]
Type=Application
Name=Xplora
GenericName=File Explorer
Comment=Windows style file explorer for Linux, light and with nothing hidden
Exec="$AI_BIN" %U
Icon=$APP_ID
Terminal=false
Categories=System;FileTools;FileManager;GTK;
MimeType=inode/directory;
Keywords=files;folders;explorer;file manager;windows;
StartupNotify=true
StartupWMClass=$APP_ID
X-Xplora-AppImage=true
DESKTOP
    refresh_menus
    case ":$PATH:" in *":$HOME/.local/bin:"*) ;; *) warn "$HOME/.local/bin is not in your PATH, open Xplora from the menu or run $AI_BIN" ;; esac
}

# RAR for Linux by RARLAB, unmodified, for this user (never fatal: Xplora works without it)
install_rar() {
    if [ -x "$RAR_DIR/rar" ] || command -v rar >/dev/null; then msg "RAR support already there"; return; fi
    msg "downloading RAR for Linux from rarlab.com (closed source shareware by RARLAB, not part of Xplora; skip with --no-rar)"
    if ! curl -fsSL "$RAR_URL" -o "$tmp/rarlinux.tar.gz"; then warn "could not download RAR, Xplora works without it (Options > Get RAR support)"; return; fi
    if ! ( cd "$tmp" && printf '%s  rarlinux.tar.gz\n' "$RAR_SHA256" | sha256sum --quiet -c - ) 2>/dev/null; then
        warn "the RAR file's sha256 is not the expected one, it was not installed"; return
    fi
    mkdir -p "$tmp/rarx" "$(dirname "$RAR_DIR")"
    tar -xzf "$tmp/rarlinux.tar.gz" -C "$tmp/rarx" || { warn "could not unpack RAR"; return; }
    [ -x "$tmp/rarx/rar/rar" ] || { warn "the RAR package has no rar program, it was not installed"; return; }
    rm -rf "$RAR_DIR" && mv "$tmp/rarx/rar" "$RAR_DIR"
    msg "RAR for Linux installed in $RAR_DIR (its license: $RAR_DIR/license.txt)"
}

package_installed() {
    if command -v pacman >/dev/null; then pacman -Q xplora >/dev/null 2>&1 && echo arch && return; fi
    if command -v dpkg-query >/dev/null; then
        [ "$(dpkg-query -W -f '${Status}' xplora 2>/dev/null || true)" = "install ok installed" ] && echo deb && return
    fi
    if command -v rpm >/dev/null; then rpm -q xplora >/dev/null 2>&1 && echo rpm && return; fi
    return 0
}

uninstall() {
    local did=0 pkg
    if [ -d "$RAR_DIR" ]; then rm -rf "$RAR_DIR"; rmdir "$(dirname "$RAR_DIR")" 2>/dev/null || true; msg "RAR for Linux removed"; fi
    if [ -f "$AI_BIN" ] && grep -qF "$AI_MARK" "$AI_BIN"; then
        rm -f "$AI_BIN" "$AI_FILE" "$AI_DESKTOP" "$AI_ICON"
        rmdir "$AI_DIR" 2>/dev/null || true
        refresh_menus
        msg "AppImage removed"; did=1
    fi
    pkg=$(package_installed)
    case "$pkg" in
        arch) as_root pacman -R --noconfirm xplora; did=1 ;;
        deb)  as_root apt-get remove -y xplora; did=1 ;;
        rpm)
            if is_ostree; then as_root rpm-ostree uninstall xplora
            elif command -v dnf >/dev/null; then as_root dnf remove -y xplora
            elif command -v zypper >/dev/null; then as_root zypper --non-interactive remove xplora
            else as_root yum remove -y xplora
            fi; did=1 ;;
    esac
    [ "$did" = 1 ] && msg "Xplora removed. Your settings stay in ~/.config/xplora" || msg "Xplora is not installed"
}

main() {
    local mode=install rar=1
    [ "${XPLORA_NO_RAR:-0}" = 1 ] && rar=0
    for a in "$@"; do
        case "$a" in
            --no-rar) rar=0 ;;
            --user|--appimage) XPLORA_FORMAT=appimage ;;
            --uninstall|--remove) mode=uninstall ;;
            -h|--help) echo "usage: install.sh [--user] [--no-rar] | --uninstall   (see the top of the script for options)"; exit 0 ;;
            *) die "unknown argument $a (use --user, --no-rar or --uninstall)" ;;
        esac
    done
    [ "$(uname -s)" = Linux ] || die "Xplora is for Linux"
    if [ "$mode" = uninstall ]; then uninstall; return; fi
    [ "$(uname -m)" = x86_64 ] || die "the release files are for x86_64. On $(uname -m) build from source: $GITHUB#build-and-run"
    command -v curl >/dev/null || die "curl not found"
    command -v sha256sum >/dev/null || die "sha256sum not found (coreutils)"

    local format url pattern name
    format=$(detect_format)
    url=$(release_url)
    pattern=$(package_pattern "$format")
    # global, the EXIT trap runs after main has returned
    tmp=$(mktemp -d)
    trap 'rm -rf "${tmp:-}"' EXIT
    # apt reads local packages as its _apt user, so the folder must be readable
    chmod 755 "$tmp"

    msg "release files from $url"
    curl -fsSL "$url/SHA256SUMS" -o "$tmp/SHA256SUMS" || die "could not download SHA256SUMS from $url"
    name=$(grep -oE "  $pattern\$" "$tmp/SHA256SUMS" | sed 's/^  //' | head -1 || true)
    [ -n "$name" ] || die "the release has no $format file"
    msg "downloading $name"
    curl -fL --progress-bar "$url/$name" -o "$tmp/$name" || die "could not download $name"
    chmod 644 "$tmp/$name"
    # only this file's line (plain shell, minimal systems may lack awk)
    ( cd "$tmp" && while read -r sum file; do if [ "$file" = "$name" ]; then printf '%s  %s\n' "$sum" "$file"; fi; done < SHA256SUMS \
        | sha256sum --quiet -c - ) \
        || die "sha256 does not match SHA256SUMS, nothing was installed"
    msg "sha256 checked"

    if [ "$format" = appimage ]; then
        install_appimage "$tmp/$name"
        [ "$rar" = 1 ] && install_rar
        msg "Xplora installed for $(id -un). Open it from the menu or run: xplora"
        msg "To remove it later: curl -fsSL https://raw.githubusercontent.com/Kxinha/Xplora/main/install.sh | bash -s -- --uninstall"
        return
    fi

    msg "installing with the package manager (asks for root once)"
    install_package "$format" "$tmp/$name"
    [ "$rar" = 1 ] && [ "$(id -u)" -ne 0 ] && install_rar
    if [ "${OSTREE:-0}" = 1 ]; then
        msg "done. Reboot to finish (rpm-ostree), then open Xplora from the menu"
        return
    fi
    replace_copy
    # an AppImage or ~/.local copy would come first in PATH and hide the package
    if [ -x "$AI_BIN" ] && [ "$(id -u)" -ne 0 ] && [ "$(readlink -f "$AI_BIN")" != /usr/bin/xplora ]; then
        warn "$AI_BIN is another Xplora that comes first in your PATH; remove it to use the package"
    fi
    case "$format" in
        arch) msg "Xplora installed. Open it from the menu or run: xplora. To remove it: sudo pacman -R xplora" ;;
        deb)  msg "Xplora installed. Open it from the menu or run: xplora. To remove it: sudo apt remove xplora" ;;
        rpm)  msg "Xplora installed. Open it from the menu or run: xplora. To remove it: sudo dnf remove xplora" ;;
    esac
}

main "$@"
