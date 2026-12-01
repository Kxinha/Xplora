"$@" >/out/app.log 2>&1 &
P=$!; sleep 4
echo "$FX_TAG $(awk '/^(Rss|Pss):/{printf "%s %.1fMB  ",$1,$2/1024}' /proc/$P/smaps_rollup) cpu_ticks=$(awk '{print $14+$15}' /proc/$P/stat)"; kill $P
