source /proj/tests/drive.sh
m() { echo "$1 $(awk '/^(Rss|Pss):/{printf "%s %.1fMB  ",$1,$2/1024}' /proc/$XP_PID/smaps_rollup) cpu_ticks=$(awk '{print $14+$15}' /proc/$XP_PID/stat)"; }
start_xplora; sleep 2; m start-home
act go "<\"file://$HOME/Documents/Projects\">"; sleep 1; m details-41
act go "<\"file://$HOME/Pictures/Trip\">"; act view-mode '<2>'; sleep 2; m thumbs
act go "<\"file:///usr/bin\">"; act view-mode '<6>'; sleep 3; m usr-bin
act go "<\"file:///usr/share/icons\">"; sleep 1; t0=$(awk '{print $14+$15}' /proc/$XP_PID/stat); sleep 5; t1=$(awk '{print $14+$15}' /proc/$XP_PID/stat); echo "idle_ticks_5s=$((t1-t0))"
echo "usr-bin items: $(ls /usr/bin | wc -l)"
act go "<\"file://$HOME\">"; sleep 2; m back-home
