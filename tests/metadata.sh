# 1.7.0 metadata viewer, editor and batch removal. Sourced inside the sandbox:
#   FX_OUT=/tmp/xplora-meta-test tests/sandbox.sh -w 1400x860 'PATH=/out/et:$PATH; source tests/metadata.sh; kill $XP_PID'
source /proj/tests/drive.sh
PASS=0; FAIL=0
ok()      { if eval "$2"; then echo "PASS $1"; PASS=$((PASS+1)); else echo "FAIL $1"; FAIL=$((FAIL+1)); dump | cut -c1-350; fi; }
waitfor() { for i in $(seq ${2:-120}); do eval "$1" && return 0; sleep 0.1; done; return 1; }
field()   { dump | grep -o " $1=[^ ]*" | head -1 | cut -d= -f2-; }
xget()    { python3 -I -c "import os,sys
try: print(os.getxattr(sys.argv[1], sys.argv[2]).decode())
except OSError: pass" "$1" "$2"; }
xset()    { python3 -I -c "import os,sys; os.setxattr(sys.argv[1], sys.argv[2], sys.argv[3].encode())" "$1" "$2" "$3"; }

T=$HOME/meta
mkdir -p "$T"
ET=$(command -v exiftool)
[ -x "$ET" ] || { echo "FAIL exiftool not in PATH"; exit 1; }

# create real media files (JPEG, PNG, MP3 with cover art, FLAC, MP4, MKV, TXT)
ffmpeg -y -v error -f lavfi -i color=c=crimson:s=160x120:d=0.1 -frames:v 1 "$T/photo.jpg"
ffmpeg -y -v error -f lavfi -i color=c=teal:s=120x120:d=0.1 -frames:v 1 "$T/pic.png"
ffmpeg -y -v error -f lavfi -i color=c=gold:s=64x64:d=0.1 -frames:v 1 "$T/cover.jpg"
ffmpeg -y -v error -f lavfi -i sine=frequency=440:duration=0.4 -i "$T/cover.jpg" \
  -map 0:a -map 1:v -c:a libmp3lame -q:a 7 -c:v mjpeg -disposition:v:0 attached_pic \
  -metadata title="Old Song" -metadata artist="Old Band" -metadata album="Old Album" -metadata comment="secret" \
  "$T/song.mp3"
rm -f "$T/cover.jpg"
ffmpeg -y -v error -f lavfi -i sine=frequency=520:duration=0.3 -c:a flac \
  -metadata title="Flac Tune" -metadata artist="Flac Artist" "$T/track.flac"
ffmpeg -y -v error -f lavfi -i color=c=navy:s=64x64:d=0.4 -f lavfi -i sine=frequency=330:duration=0.4 \
  -c:v libx264 -c:a aac -metadata title="Home Video" -metadata artist="Cam" -metadata comment="private" "$T/clip.mp4"
ffmpeg -y -v error -f lavfi -i color=c=green:s=64x64:d=0.4 -c:v libx264 \
  -metadata title="Secret Movie" -metadata comment="leak" "$T/movie.mkv"
echo "hello world" > "$T/notes.txt"

# populate rich EXIF/XMP/PNG metadata and Linux xattrs
"$ET" -q -overwrite_original -Artist="Alice" -ImageDescription="Beach trip" -UserComment="Remove me" \
  -Orientation#=6 -GPSLatitude=23.5505 -GPSLatitudeRef=S -GPSLongitude=46.6333 -GPSLongitudeRef=W "$T/photo.jpg"
"$ET" -q -overwrite_original -Title="Teal Square" -Author="Bob" -Description="PNG desc" "$T/pic.png"
xset "$T/photo.jpg" user.xdg.comment "Vacation note"
xset "$T/photo.jpg" user.xdg.origin.url "https://example.invalid/secret.jpg"
xset "$T/notes.txt" user.xdg.comment "Initial note"
xset "$T/notes.txt" user.secret "top-secret"
# set a fixed past mtime so we can verify "Keep date modified"
touch -d "2024-06-15 12:00:00" "$T/photo.jpg" "$T/pic.png" "$T/song.mp3" "$T/track.flac" "$T/movie.mkv" "$T/notes.txt"
MT_PHOTO=$(stat -c %Y "$T/photo.jpg")
MT_SONG=$(stat -c %Y "$T/song.mp3")

start_xplora "file://$T"
act view-mode '<6>'; sleep 0.5

# 1. View & edit JPEG metadata
act test-select '<"photo.jpg">'; sleep 0.3
act metadata-edit
waitfor 'dump | grep -q " meta=ready,"' 100
ok "JPEG editor loads (et_w=1)" 'dump | grep -q " meta=ready,.*et_w=1"'
shot meta-jpg 0.8
act test-meta '<"Title=Sunset">'
act test-meta '<"Artist=Carol">'
act test-meta '<"user.xdg.comment=Updated note">'
act test-meta '<"+XMP-dc:Creator=Dave">'
act test-meta '<"-UserComment">'
act test-meta '<"!save">'
sleep 0.4
waitfor 'dump | grep -q " meta=ready,"' 100
ok "JPEG Title and Artist saved" '[ "$("$ET" -s3 -Title "$T/photo.jpg")" = "Sunset" ] && [ "$("$ET" -s3 -Artist "$T/photo.jpg")" = "Carol" ]'
ok "JPEG added XMP-dc:Creator saved" '[ "$("$ET" -s3 -XMP-dc:Creator "$T/photo.jpg")" = "Dave" ]'
ok "JPEG deleted UserComment removed" '[ -z "$("$ET" -s3 -UserComment "$T/photo.jpg")" ]'
ok "JPEG Note xattr saved" '[ "$(xget "$T/photo.jpg" user.xdg.comment)" = "Updated note" ]'
ok "no exiftool temp ghost in file list" '[ "$(field items)" = 7 ]'
act test-dialog '<"=Close">'; sleep 0.4

# 2. View & edit MP3 metadata (FFmpeg copy path)
act test-select '<"song.mp3">'; sleep 0.3
act metadata-edit
waitfor 'dump | grep -q " meta=ready,"' 100
ok "MP3 editor loads (ff_w=1)" 'dump | grep -q " meta=ready,.*ff_w=1"'
shot meta-mp3 0.8
act test-meta '<"title=New Song">'
act test-meta '<"artist=New Band">'
act test-meta '<"!save">'
sleep 0.4
waitfor 'dump | grep -q " meta=ready,"' 100
ok "MP3 tags saved via FFmpeg" '[ "$(ffprobe -v error -show_entries format_tags=title -of default=nw=1:nk=1 "$T/song.mp3")" = "New Song" ] && [ "$(ffprobe -v error -show_entries format_tags=artist -of default=nw=1:nk=1 "$T/song.mp3")" = "New Band" ]'
ok "MP3 audio stream still valid" 'ffprobe -v error -select_streams a:0 -show_entries stream=codec_name -of default=nw=1:nk=1 "$T/song.mp3" | grep -q mp3'
act test-dialog '<"=Close">'; sleep 0.4

# 3. View & edit plain text (xattrs only)
act test-select '<"notes.txt">'; sleep 0.3
act metadata-edit
waitfor 'dump | grep -q " meta=ready,"' 100
ok "TXT editor loads (et_w=0, ff_w=0)" 'dump | grep -q " meta=ready,.*et_w=0,ff_w=0"'
act test-meta '<"user.xdg.comment=Edited txt note">'
act test-meta '<"+user.tag=work">'
act test-meta '<"!save">'
sleep 0.4
waitfor 'dump | grep -q " meta=ready,"' 100
ok "TXT xattrs saved" '[ "$(xget "$T/notes.txt" user.xdg.comment)" = "Edited txt note" ] && [ "$(xget "$T/notes.txt" user.tag)" = "work" ]'
act test-dialog '<"=Close">'; sleep 0.4

# restore fixed mtime before removal tests
touch -d "@$MT_PHOTO" "$T/photo.jpg"
touch -d "@$MT_SONG" "$T/song.mp3"

# 4. Batch remove (clean copies) on 3 files: photo.jpg, song.mp3, clip.mp4
act test-select '<"photo.jpg|song.mp3|clip.mp4">'; sleep 0.3
act metadata-remove; sleep 0.6
shot meta-remove-dlg 0.6
act test-dialog '<"+Create a copy with all possible properties removed|=Remove">'
waitfor 'grep -q "XPMETARM " /out/xplora.log' 150
ok "clean copy batch done=3 failed=0" 'grep "XPMETARM " /out/xplora.log | tail -1 | grep -q "done=3 skipped=0 failed=0"'
ok "clean copies created" '[ -f "$T/photo (no metadata).jpg" ] && [ -f "$T/song (no metadata).mp3" ] && [ -f "$T/clip (no metadata).mp4" ]'
ok "original photo kept its metadata" '[ "$("$ET" -s3 -Artist "$T/photo.jpg")" = "Carol" ]'
ok "clean photo stripped GPS, Artist, xattrs" '[ -z "$("$ET" -s3 -Artist "$T/photo (no metadata).jpg")" ] && [ -z "$("$ET" -s3 -GPSLatitude "$T/photo (no metadata).jpg")" ] && [ -z "$(xget "$T/photo (no metadata).jpg" user.xdg.origin.url)" ]'
ok "clean photo kept Orientation (keep_look)" '[ "$("$ET" -s3 -n -Orientation "$T/photo (no metadata).jpg")" = "6" ]'
ok "clean song stripped tags and kept cover art" '[ -z "$(ffprobe -v error -show_entries format_tags=title -of default=nw=1:nk=1 "$T/song (no metadata).mp3")" ] && ffprobe -v error -select_streams v -show_entries stream=codec_name -of default=nw=1:nk=1 "$T/song (no metadata).mp3" | grep -q mjpeg'
ok "clean mp4 stripped title and comment" '[ -z "$("$ET" -s3 -Title "$T/clip (no metadata).mp4")" ] && [ -z "$("$ET" -s3 -Comment "$T/clip (no metadata).mp4")" ]'

# 5. Batch remove (in-place) on 6 files, stripping cover art too, keeping mtime
rm -f "$T/"*"(no metadata)"*
sleep 0.3
LINES_BEFORE=$(grep -c "XPMETARM " /out/xplora.log || true)
act test-select '<"photo.jpg|pic.png|song.mp3|track.flac|movie.mkv|notes.txt">'; sleep 0.3
act metadata-remove; sleep 0.5
act test-dialog '<"-Keep the cover art of songs|=Remove">'
waitfor '[ "$(grep -c "XPMETARM " /out/xplora.log || true)" -gt "$LINES_BEFORE" ]' 150
ok "in-place batch 6 files done=6 failed=0" 'grep "XPMETARM " /out/xplora.log | tail -1 | grep -q "done=6 skipped=0 failed=0"'
ok "in-place photo clean and mtime kept" '[ -z "$("$ET" -s3 -Artist "$T/photo.jpg")" ] && [ -z "$(xget "$T/photo.jpg" user.xdg.comment)" ] && [ "$(stat -c %Y "$T/photo.jpg")" = "$MT_PHOTO" ]'
ok "in-place png clean" '[ -z "$("$ET" -s3 -Title "$T/pic.png")" ] && [ -z "$("$ET" -s3 -Author "$T/pic.png")" ]'
ok "in-place mp3 tags + cover stripped and mtime kept" '[ -z "$(ffprobe -v error -show_entries format_tags=title -of default=nw=1:nk=1 "$T/song.mp3")" ] && [ -z "$(ffprobe -v error -select_streams v -show_entries stream=codec_name -of default=nw=1:nk=1 "$T/song.mp3")" ] && [ "$(stat -c %Y "$T/song.mp3")" = "$MT_SONG" ]'
ok "in-place flac clean" '[ -z "$(ffprobe -v error -show_entries format_tags=title -of default=nw=1:nk=1 "$T/track.flac")" ]'
ok "in-place mkv clean" '[ -z "$(ffprobe -v error -show_entries format_tags=title -of default=nw=1:nk=1 "$T/movie.mkv")" ]'
ok "in-place txt xattrs removed" '[ -z "$(xget "$T/notes.txt" user.xdg.comment)" ] && [ -z "$(xget "$T/notes.txt" user.secret)" ]'

# 6. Properties > Metadata tab
act test-select '<"pic.png">'; sleep 0.3
act properties; sleep 0.8
act test-dialog '<"#Metadata">'   # read only when the page is opened
waitfor 'dump | grep -q " meta=ready,"' 100
ok "Properties loads Metadata tab" 'dump | grep -q " meta=ready,.*et_w=1"'
ok "no GTK criticals in log" '! grep -q "CRITICAL" /out/xplora.log'

echo "RESULT metadata: $PASS passed, $FAIL failed"
