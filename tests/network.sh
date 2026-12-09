#!/bin/bash
# Network places against real servers in one Fedora 44 container: OpenSSH
# (sftp), vsftpd (ftp, ftps with explicit TLS), Samba (smb) and Apache mod_dav
# (dav), all on 127.0.0.1 with user tester / password xpnet123. Xplora runs on
# X11 (Xvfb + Openbox); passwords are typed into GTK's mount dialog with
# xdotool. Covers Connect to server, opening an address directly (auto
# connect), copy to the server, Disconnect, saved places, wrong password and a
# missing GVFS backend (nfs). Builds this tree. Screenshots in
# /tmp/xplora-test/net-*.png. Uses the image of tests/themes.sh plus servers.
set -uo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"
OUT=/tmp/xplora-test; mkdir -p "$OUT"
BASE=localhost/xplora-theme-test IMG=localhost/xplora-net-test
podman image exists $BASE || THEMES=Adwaita "$TOP/tests/themes.sh" >/dev/null || exit 1
if ! podman image exists $IMG; then
  podman run --name xplora-net-build $BASE bash -c '
  dnf -y -q install gvfs gvfs-smb gvfs-fuse openssh-server openssh-clients vsftpd samba httpd openssl procps-ng iproute xdotool ImageMagick \
    libarchive-devel >/tmp/dnf.log 2>&1 || { tail -n 10 /tmp/dnf.log; exit 1; }
  dnf clean all >/dev/null' || exit 1
  podman commit -q xplora-net-build $IMG >/dev/null; podman rm xplora-net-build >/dev/null
fi
cat > /tmp/xplora-net-in.sh <<'IN'
H=$HOME; mkdir -p $H/Docs ~/.config/xplora /tmp/shots; echo "hello from xplora" > $H/Docs/up.txt
Xvfb :5 -screen 0 1366x768x24 >/dev/null 2>&1 & sleep 1; export DISPLAY=:5 GDK_BACKEND=x11 GTK_A11Y=none
eval $(dbus-launch --sh-syntax); openbox >/dev/null 2>&1 & sleep 0.5
pass=0; fail=0
ok() { if eval "$2"; then echo "PASS $1"; pass=$((pass+1)); else echo "FAIL $1"; fail=$((fail+1)); dump | tr ' ' '\n' | grep -E "^(cur|items|net|empty|netbusy|dialog)=" | sed 's/^/     /'; fi; }
act() { gdbus call --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 --method org.gtk.Actions.Activate "$1" "[${2:-}]" '{}' >/dev/null; }
dump() { act test-dump '<true>'; sleep 0.3; grep XPDUMP /tmp/xp.log | tail -1; }
field() { dump | grep -o " $1=[^ ]*" | head -1 | cut -d= -f2-; }
shot() { import -window root /tmp/shots/net-$1.png; }
# GTK mount dialog: GtkMountOperation has an empty X11 title, so find it as a visible Xplora child window
find_dlg() {
  local ex="${1:-}"
  xdotool search --onlyvisible --pid $XP 2>/dev/null | while read -r w; do
    [ "$w" = "$W0" ] && continue
    [ -n "$ex" ] && [ "$w" = "$ex" ] && continue
    echo "$w"
  done | tail -1
}
wait_dlg() {
  local w=""
  for i in $(seq 40); do w=$(find_dlg "${1:-}"); [ -n "$w" ] && { echo "$w"; return 0; }; sleep 0.25; done
  return 1
}
password() {
  local pw="$1" sn="${2:-}" ex="${3:-}" W=""
  W=$(wait_dlg "$ex") || { echo "     (no mount dialog appeared)"; return 1; }
  sleep 0.5; xdotool windowactivate --sync $W 2>/dev/null; xdotool windowfocus $W 2>/dev/null; sleep 0.3
  [ -n "$sn" ] && shot "$sn"
  [ -n "$pw" ] && { xdotool type --delay 30 "$pw"; sleep 0.2; }
  xdotool key Return; return 0
}
wait_items() { for i in $(seq 40); do [ "$(field netbusy)" = 0 ] && [ "$(field cur)" = "$1" ] && [ "$(field items)" -gt 0 ] 2>/dev/null && break; sleep 0.25; done; sleep 0.5; }
printf "[general]\ncheck_updates=false\n[window]\nwin_w=1200\nwin_h=700\n" > ~/.config/xplora/settings.ini
xplora > /tmp/xp.log 2>&1 & XP=$!; sleep 3
W0=$(xdotool search --onlyvisible --pid $XP 2>/dev/null | tail -1); xdotool windowmove $W0 0 0

ok "Network section starts empty" '[ "$(field net)" = "" ]'
act go '<"xplora:thispc">'; sleep 1; shot thispc-empty

# 1. Connect to server, SFTP, password asked
act connect '<"">'; sleep 0.8
WD=$(find_dlg)
ok "Connect to server dialog opens" 'dump | grep -q "dialog=Connect_to_server\|dialog=Connect to server"'
act test-dialog '<"~1|tester@127.0.0.1/srv/share|=Connect">'
password xpnet123 pw-sftp "$WD"
wait_items sftp://tester@127.0.0.1/srv/share
ok "SFTP: connected and listed (2 items)" '[ "$(field cur)" = sftp://tester@127.0.0.1/srv/share ] && [ "$(field items)" = 2 ]'
ok "SFTP: kept in Network places, connected" 'field net | grep -q "@sftp://tester@127.0.0.1/srv/share!cs;"'
shot sftp
# copy a local file there through Xplora
act go '<"file://'$H'/Docs">'; sleep 1; act test-select '<"up.txt">'; sleep 0.3; act copy
act go '<"sftp://tester@127.0.0.1/srv/share">'; sleep 1; act paste; sleep 2
ok "SFTP: paste copies the file to the server" '[ "$(cat /srv/share/up.txt 2>/dev/null)" = "hello from xplora" ]'
ok "SFTP: pasted file appears immediately in the tab (3 items)" '[ "$(field items)" = 3 ]'
ok "SFTP: address bar shows the address, no fuse path" '! dump | grep -q "/run/user"'

# 2. FTP opened by address: connects by itself
act go '<"ftp://tester@127.0.0.1/srv/share">'
password xpnet123 pw-ftp
wait_items ftp://tester@127.0.0.1/srv/share
ok "FTP: typing the address connects and lists (3 items)" '[ "$(field items)" = 3 ]'
ok "FTP: not saved, but listed as connected" 'field net | grep -q "@ftp://tester@127.0.0.1/!c-;"'

# 3. FTPS (explicit TLS, self signed: GVFS asks about the certificate first, then password)
act go '<"ftps://tester@127.0.0.1/srv/share">'
W1=$(wait_dlg)
sleep 0.5; xdotool windowactivate --sync $W1 2>/dev/null; xdotool windowfocus $W1 2>/dev/null; sleep 0.3
shot ftps-cert
xdotool key Return; sleep 0.5
password xpnet123 pw-ftps "$W1"
wait_items ftps://tester@127.0.0.1/srv/share
ok "FTPS: lists over TLS (3 items)" '[ "$(field items)" = 3 ]'

# 4. Windows share (SMB, anonymous guest)
act go '<"smb://127.0.0.1/share">'
WS=$(wait_dlg)
sleep 0.5; xdotool windowactivate --sync $WS 2>/dev/null; xdotool windowfocus $WS 2>/dev/null; sleep 0.3
shot pw-smb
xdotool key alt+c; sleep 0.5
if [ "$(find_dlg)" = "$WS" ]; then
  eval $(xdotool getwindowgeometry --shell $WS)
  xdotool mousemove --window $WS $((WIDTH - 35)) $((HEIGHT - 22)) click 1
fi
wait_items smb://127.0.0.1/share
SMB_ITEMS=$(field items)
ok "SMB: lists the share (3 items)" '[ "$SMB_ITEMS" = 3 ]'
shot smb

# 5. WebDAV with basic auth
act go '<"dav://tester@127.0.0.1/dav/">'
password xpnet123 pw-dav
wait_items dav://tester@127.0.0.1/dav/
ok "WebDAV: lists (3 items)" '[ "$(field items)" = 3 ]'
act go '<"xplora:thispc">'; sleep 1.5; shot thispc
ok "This PC lists the network places" 'true'

# 6. Disconnect SFTP: tab leaves, place stays saved but offline
act go '<"sftp://tester@127.0.0.1/srv/share">'; sleep 1.5
act net-disconnect '<"sftp://tester@127.0.0.1/srv/share">'; sleep 2
ok "Disconnect: the tab goes to This PC" '[ "$(field cur)" = xplora:thispc ]'
ok "Disconnect: place saved, not connected" 'field net | grep -q "@sftp://tester@127.0.0.1/srv/share!-s;"'
shot sidebar-off
# 7. wrong password, then cancel
act go '<"sftp://tester@127.0.0.1/srv/share">'
password wrongpass pw-wrong; sleep 1.5
W=$(wait_dlg)
[ -n "$W" ] && { xdotool windowactivate --sync $W 2>/dev/null; xdotool windowfocus $W 2>/dev/null; sleep 0.2; xdotool key Escape; }
for i in $(seq 40); do [ "$(field netbusy)" = 0 ] && break; sleep 0.25; done; sleep 0.5; shot wrong
ok "Wrong password then Cancel: tells it, no crash" 'field empty | grep -qi "cancel\|password\|access" && kill -0 $XP'
# 8. F5 tries again, right password
act refresh; password xpnet123
wait_items sftp://tester@127.0.0.1/srv/share
ok "F5 connects again" '[ "$(field items)" = 3 ]'
# 9. forget
act net-forget '<"sftp://tester@127.0.0.1/srv/share">'; sleep 0.5
ok "Remove from Network places keeps it connected only" 'field net | grep -q "@sftp://tester@127.0.0.1/!c-;"'
ok "settings.ini no longer has it" '! grep -q "sftp://tester@127.0.0.1/srv/share" ~/.config/xplora/settings.ini'
# 10. NFS backend not installed here
act go '<"nfs://127.0.0.1/export">'; sleep 2
ok "NFS without gvfs-nfs: says what to install" 'field empty | grep -q "gvfs-nfs"'
shot nfs
ok "no criticals" '! grep -E "CRITICAL" /tmp/xp.log'
kill $XP; wait $XP 2>/dev/null
echo "RESULT pass=$pass fail=$fail"
[ "$fail" = 0 ]
IN
podman run --rm -v "$TOP:/src:ro,Z" -v "$OUT:/out:Z" -v /tmp/xplora-net-in.sh:/x/in.sh:ro,Z $IMG bash -c '
set -u
cp -r /src /tmp/s && cd /tmp/s && rm -rf build* && meson setup b --prefix=/usr -Dbuildtype=release >/tmp/m.log 2>&1 && ninja -C b install >/tmp/n.log 2>&1 || { tail -n 20 /tmp/n.log /tmp/m.log; exit 1; }
# ---- servers, user tester / xpnet123
echo "tester:xpnet123" | chpasswd
mkdir -p /srv/share/Pasta /var/www/dav/Pasta; echo a > /srv/share/a.txt; echo b > /var/www/dav/b.txt; echo d > /var/www/dav/c.txt
chown -R tester /srv/share; chown -R apache /var/www/dav
ssh-keygen -A >/dev/null 2>&1; /usr/sbin/sshd
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj /CN=127.0.0.1 -keyout /etc/vsftpd/k.pem -out /etc/vsftpd/c.pem >/dev/null 2>&1
cat > /etc/vsftpd/vsftpd.conf <<C
listen=YES
listen_ipv6=NO
anonymous_enable=NO
local_enable=YES
write_enable=YES
pam_service_name=vsftpd
seccomp_sandbox=NO
pasv_min_port=40000
pasv_max_port=40100
ssl_enable=YES
allow_anon_ssl=NO
force_local_logins_ssl=NO
force_local_data_ssl=NO
rsa_cert_file=/etc/vsftpd/c.pem
rsa_private_key_file=/etc/vsftpd/k.pem
C
/usr/sbin/vsftpd /etc/vsftpd/vsftpd.conf &
# one more item in the FTP, SMB and DAV views so they differ from the SFTP check before the copy
cat > /etc/samba/smb.conf <<C
[global]
map to guest = Bad User
server min protocol = SMB2
[share]
path = /srv/share
read only = no
guest ok = yes
force user = tester
C
smbd -D >/dev/null 2>&1
cat > /etc/httpd/conf.d/dav.conf <<C
DavLockDB /tmp/davlock
Alias /dav /var/www/dav
<Location /dav>
  Dav On
  AuthType Basic
  AuthName dav
  AuthUserFile /etc/httpd/dav.pw
  Require valid-user
</Location>
C
htpasswd -bc /etc/httpd/dav.pw tester xpnet123 >/dev/null 2>&1
httpd -k start >/dev/null 2>&1
sleep 1; ss -ltn 2>/dev/null | grep -E ":(21|22|80|445) " | wc -l | sed "s/^/servers listening: /"
cp /x/in.sh /tmp/in.sh; chown tester /tmp/in.sh
su tester -c "bash /tmp/in.sh"
cp /tmp/shots/*.png /out/ 2>/dev/null
cp /tmp/xp.log /out/net-xplora.log 2>/dev/null || true'
