# Same app under X11 (Xwayland inside the nested KWin). Sourced inside the sandbox with FX_X11=1.
source /proj/tests/drive.sh
H="file://$HOME"
echo "DISPLAY=$DISPLAY GDK_BACKEND=$GDK_BACKEND"
start_xplora
act go "<\"$H/Documents\">"; sleep 0.6; act test-select '<"notes.txt">'
shot x11-docs 0.8
echo "X11 $(dump | head -1)"
act toggle-preview; shot x11-preview 0.8
act du-at "<\"$H\">"; shot x11-du 2
act options; shot x11-options 1
grep -q "Gdk-Message.*x11\|x11" /out/xplora.log; grep -iE "critical|error" /out/xplora.log | head -5
xprop -root _NET_ACTIVE_WINDOW 2>/dev/null | head -1
ls /proc/$XP_PID/fd -l 2>/dev/null | grep -c X11-unix
kill $XP_PID
