# Sourced inside the sandbox. Helpers to drive Xplora through its D-Bus actions.
APP=io.github.kxinha.Xplora
start_xplora() {
  "${XP_BIN:-/proj/build/xplora}" "$@" >/out/xplora.log 2>&1 &
  XP_PID=$!
  for i in $(seq 100); do
    gdbus introspect --session --dest $APP --object-path /io/github/kxinha/Xplora/window/1 >/dev/null 2>&1 && break
    sleep 0.1
  done
  sleep 0.8
}
act() { # act NAME [gvariant-param] [window]
  local p="[]"; [ -n "${2:-}" ] && p="[$2]"
  gdbus call --session --dest $APP --object-path /io/github/kxinha/Xplora/window/${3:-1} \
    --method org.gtk.Actions.Activate "$1" "$p" '{}' >/dev/null
}
app_act() {
  local p="[]"; [ -n "${2:-}" ] && p="[$2]"
  gdbus call --session --dest $APP --object-path /io/github/kxinha/Xplora \
    --method org.gtk.Actions.Activate "$1" "$p" '{}' >/dev/null
}
shot() { sleep "${2:-0.6}"; python3 -I /proj/tests/shot.py "/out/$1.png"; }
dump() { act test-dump '<true>'; sleep 0.3; grep XPDUMP /out/xplora.log | tail -1; }
