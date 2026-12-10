# Update bar. Sourced inside the sandbox (no network): the "latest release" is a
# file:// JSON and the installer a fake script, through XPLORA_UPDATE_URL and
# XPLORA_INSTALLER_URL.   tests/sandbox.sh -w 1400x860 'source tests/update.sh'
source /proj/tests/drive.sh
pass=0; fail=0
ok() { if eval "$2"; then echo "PASS $1"; pass=$((pass+1)); else echo "FAIL $1"; fail=$((fail+1)); fi; }
bar() { dump | grep -o "update_bar=[01]" | cut -d= -f2; }
ini=~/.config/xplora/settings.ini; st=~/.local/state/xplora/update
mkdir -p ~/.config/xplora
printf '{"url":"x","tag_name":"v9.9.9","name":"Xplora 9.9.9"}' > /tmp/latest.json
cat > /tmp/fake-install.sh <<'IN'
echo "args=$* replace=$XPLORA_REPLACE version=$XPLORA_VERSION tty=$( ( : </dev/tty ) 2>/dev/null && echo yes || echo no)" > /tmp/installed
printf '\033[1;32m==>\033[0m Xplora %s installed\n' "$XPLORA_VERSION"
IN
export XPLORA_RESTART_PROG=/tmp/new-xplora XPLORA_UPDATE_URL=file:///tmp/latest.json XPLORA_INSTALLER_URL=file:///tmp/fake-install.sh

start_xplora; sleep 2
ok "newer release shows the bar" '[ "$(bar)" = 1 ]'
ok "check saved in the state file" 'grep -q "latest=9.9.9" $st'
shot upd-bar 0.3
app_act update-skip; sleep 0.3
ok "Skip this version hides the bar" '[ "$(bar)" = 0 ]'
ok "skipped version saved" 'grep -q "skip_version=9.9.9" $ini'
kill $XP_PID; sleep 0.5

start_xplora; sleep 2
ok "skipped version stays hidden after restart" '[ "$(bar)" = 0 ]'
app_act update-check; sleep 1.5
ok "Check now shows a skipped version again" '[ "$(bar)" = 1 ]'
app_act update-now; sleep 1.5
ok "Update now ran the installer for that version" 'grep -q "version=9.9.9" /tmp/installed'
ok "installer had no terminal (pkexec path)" 'grep -q "tty=no" /tmp/installed'
ok "bar stays to say it is installed" '[ "$(bar)" = 1 ]'
shot upd-done 0.3
cat > /tmp/new-xplora <<'IN'
#!/bin/bash
echo "pid=$$ again=$XPLORA_RESTARTED" > /tmp/restarted
exec /proj/build/xplora "$@"
IN
chmod 755 /tmp/new-xplora
ok "installer got the running program's path" 'grep -q "replace=/proj/build/xplora" /tmp/installed'
ok "installer not asked for RAR" 'grep -q "args=--no-rar" /tmp/installed'
app_act update-dismiss; sleep 0.3
ok "close hides the bar" '[ "$(bar)" = 0 ]'
app_act update-now; sleep 1.5
app_act update-now; sleep 3
ok "Restart now runs the new program in the same process" 'grep -q "pid=$XP_PID again=1" /tmp/restarted'
ok "Xplora is back with a window" 'gdbus introspect --session --dest $APP --object-path /io/github/kxinha/Xplora/window/1 >/dev/null 2>&1'
kill $XP_PID; sleep 0.5

echo 'echo "E: something broke"; exit 3' > /tmp/fake-install.sh
sed -i '/skip_version/d' $ini
start_xplora; sleep 0.5; app_act update-check; sleep 1.5
app_act update-now; sleep 1.5
ok "failed update keeps the bar" '[ "$(bar)" = 1 ]'
shot upd-failed 0.3
kill $XP_PID; sleep 0.5

sed -i 's/^check_updates=.*/check_updates=false/' $ini
rm -f $st
start_xplora; sleep 2
ok "turned off in Options: no bar" '[ "$(bar)" = 0 ]'
ok "turned off in Options: no check at all" '[ ! -e $st ]'
act options; shot upd-options 1
kill $XP_PID; sleep 0.5

sed -i 's/^check_updates=.*/check_updates=true/' $ini
printf '{"tag_name":"v0.1.0"}' > /tmp/latest.json
start_xplora; sleep 2
ok "older or same release: no bar" '[ "$(bar)" = 0 ]'
kill $XP_PID; sleep 0.5

export XPLORA_UPDATE_URL=file:///tmp/missing.json
rm -f $st
start_xplora; sleep 2
ok "unreachable: no bar, no crash" '[ "$(bar)" = 0 ] && kill -0 $XP_PID'
kill $XP_PID
grep -E "CRITICAL|WARNING" /out/xplora.log | grep -v GtkGizmo | head -3
echo "RESULT pass=$pass fail=$fail"
