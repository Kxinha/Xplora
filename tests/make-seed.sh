#!/bin/bash
# Builds a fake home with every kind of file the explorer must show.
set -euo pipefail
S="${1:-/tmp/xplora-seed}"
rm -rf "$S"; mkdir -p "$S"
cd "$S"
mkdir -p Desktop Documents/Projects/xplora-demo Downloads Music Pictures/Trip Videos Templates Public .config .local/share
cat > .config/user-dirs.dirs <<'D'
XDG_DESKTOP_DIR="$HOME/Desktop"
XDG_DOCUMENTS_DIR="$HOME/Documents"
XDG_DOWNLOAD_DIR="$HOME/Downloads"
XDG_MUSIC_DIR="$HOME/Music"
XDG_PICTURES_DIR="$HOME/Pictures"
XDG_VIDEOS_DIR="$HOME/Videos"
XDG_TEMPLATES_DIR="$HOME/Templates"
XDG_PUBLICSHARE_DIR="$HOME/Public"
D
printf 'shopping list\nbanana\napple\n' > Documents/notes.txt
printf '# Plan\n\nThe secret word is pineapple.\n' > Documents/plan.md
printf '%%PDF-1.4\n%% fake pdf for tests\n' > Documents/report.pdf
printf 'int main(void){return 0;}\n' > Documents/Projects/xplora-demo/main.c
printf '#!/bin/sh\necho hello\n' > Documents/Projects/xplora-demo/run.sh; chmod +x Documents/Projects/xplora-demo/run.sh
printf 'hidden stuff\n' > Documents/.secret.txt
printf 'backup\n' > Documents/notes.txt~
printf 'Hello\n' > "Templates/Text file.txt"
python3 -I - <<'P'
from PIL import Image, ImageDraw
import colorsys
for i in range(8):
    w, h = (640, 420) if i % 2 == 0 else (420, 640)
    im = Image.new("RGB", (w, h))
    d = ImageDraw.Draw(im)
    for y in range(h):
        r, g, b = colorsys.hsv_to_rgb((i / 8 + y / h / 3) % 1, .6, .95)
        d.line([(0, y), (w, y)], fill=(int(r*255), int(g*255), int(b*255)))
    d.ellipse([w/4, h/4, w*3/4, h*3/4], fill=(255, 255, 255))
    im.save(f"Pictures/Trip/photo_{i+1:02d}.{'jpg' if i % 3 else 'png'}")
P
head -c 3000000 /dev/zero > Videos/clip.mp4
head -c 900000 /dev/urandom > Music/song.mp3
truncate -s 2G Downloads/sparse-disk.img
(cd Documents && bsdtar -a -cf ../Downloads/archive.zip notes.txt plan.md)
ln -s ../Documents/notes.txt Desktop/notes-link.txt
ln -s /nowhere/missing Desktop/broken-link
mkfifo Desktop/a-pipe
mkdir -p .local/share/Trash/files .local/share/Trash/info
printf 'old\n' > .local/share/Trash/files/old-file.txt
printf '[Trash Info]\nPath=%s/Documents/old-file.txt\nDeletionDate=2026-11-29T10:00:00\n' "$HOME" > .local/share/Trash/info/old-file.txt.trashinfo
for i in $(seq 1 40); do printf 'x%.0s' $(seq 1 $i) > "Documents/Projects/file_$i.log"; done
echo "seed ready in $S"
