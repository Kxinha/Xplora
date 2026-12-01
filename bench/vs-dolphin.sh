# Xplora vs Dolphin, same box, same folders, cold thumbnail cache each run.
# Sourced inside tests/sandbox.sh. Prints one line per app and folder.
#   memory  = PSS of the app plus every process it started (kioworkers, thumbnailers)
#   cpu     = CPU time used from launch until 4 s after the window is up
#   idle    = CPU time used in the next 10 s doing nothing
XP=${XP:-/proj/build-user/xplora}
HZ=$(getconf CLK_TCK)
tree() { echo "$1"; local c; for c in $(cat /proc/$1/task/*/children 2>/dev/null); do tree "$c"; done; }
pss() { local s=0 p v; for p in $(tree "$1"); do v=$(awk '/^Pss:/{print $2}' /proc/$p/smaps_rollup 2>/dev/null); s=$((s+${v:-0})); done; echo $((s/1024)); }
uss() { local s=0 p v; for p in $(tree "$1"); do v=$(awk '/^Private_(Clean|Dirty):/{t+=$2} END{print t}' /proc/$p/smaps_rollup 2>/dev/null); s=$((s+${v:-0})); done; echo $((s/1024)); }
rss() { awk '/^VmRSS/{print int($2/1024)}' /proc/$1/status; }
nproc_tree() { tree "$1" | wc -l; }
ticks() { local s=0 p; for p in $(tree "$1"); do s=$((s+$(awk '{print $14+$15+$16+$17}' /proc/$p/stat 2>/dev/null || echo 0))); done; echo $s; }
# up: the main window object is on the session bus (both export one when the window is created)
up() { case $1 in
  xplora)  gdbus introspect --session --dest io.github.kxinha.Xplora --object-path /io/github/kxinha/Xplora/window/1 2>/dev/null | grep -q org.gtk.Actions ;;
  dolphin) gdbus introspect --session --dest org.kde.dolphin-$2 --object-path /dolphin/Dolphin_1 2>/dev/null | grep -q 'interface org' ;;
esac; }
one() { # app dir label
  local app=$1 dir=$2 label=$3 pid t0 t1 ms i c0 c1
  rm -rf "$HOME/.cache/thumbnails"
  t0=$(date +%s%N)
  if [ $app = xplora ]; then "$XP" "$dir" >/dev/null 2>&1 & else dolphin --new-window "$dir" >/dev/null 2>&1 & fi
  pid=$!
  for i in $(seq 200); do up $app $pid && break; sleep 0.05; done
  t1=$(date +%s%N); ms=$(( (t1-t0)/1000000 ))
  # Dolphin shows image previews by default, so Xplora gets its large icons view there too
  if [ $app = xplora ] && [ "$label" = photos ]; then act view-mode '<2>' || true; fi
  sleep 4
  c0=$(ticks $pid)
  printf '%-8s %-14s start=%5sms  uss=%4sMB  pss=%4sMB  rss_main=%4sMB  procs=%s  cpu_load=%4sms' \
    $app "$label" $ms "$(uss $pid)" "$(pss $pid)" "$(rss $pid)" "$(nproc_tree $pid)" $((c0*1000/HZ))
  sleep 10; c1=$(ticks $pid)
  printf '  idle_10s=%sms  thumbs=%s\n' $(( (c1-c0)*1000/HZ )) "$(find $HOME/.cache/thumbnails -name '*.png' 2>/dev/null | wc -l)"
  [ "$label" = photos ] && [ "${round:-1}" = 1 ] && shot "vs-$app-photos" 0.1 >/dev/null 2>&1
  for p in $(tree $pid | tac); do kill $p 2>/dev/null; done; sleep 1.5
}
source /proj/tests/drive.sh 2>/dev/null; mkdir -p "$HOME/.config"
for round in 1 2; do
  for app in xplora dolphin; do
    [ -n "${ONLY:-}" ] && { one $app "$HOME/Pictures/Trip" photos; continue; }
    one $app "$HOME" home
    one $app "$HOME/Pictures/Trip" photos
    one $app /usr/bin usr-bin
    one $app /usr/share/icons/breeze/actions/16 icons-16
  done
done 2>&1 | tee /out/vs-dolphin.txt
echo "files: usr-bin=$(ls /usr/bin | wc -l) icons-16=$(ls /usr/share/icons/breeze/actions/16 | wc -l) photos=$(ls $HOME/Pictures/Trip | wc -l)"
