# Windows 11 look: own icons + Selawik, light and dark, then the Linux look. Sourced inside the sandbox.
source /proj/tests/drive.sh
H="file://$HOME"
mkdir -p "$HOME/.config/xplora"
printf '[theme]\ntheme=1\n' > "$HOME/.config/xplora/settings.ini"
start_xplora
act go "<\"$H\">"; sleep 0.8; act test-select '<"Documents">'
shot look-win-light 0.8; echo "LIGHT $(dump | head -1)"
act go "<\"$H/Documents\">"; shot look-win-light-docs 0.8
act go '<"xplora:thispc">'; shot look-win-light-thispc 0.8
kill $XP_PID; sleep 0.5
printf '[theme]\ntheme=2\n' > "$HOME/.config/xplora/settings.ini"
start_xplora
act go "<\"$H\">"; sleep 0.8; act test-select '<"Documents">'
shot look-win-dark 0.8; echo "DARK $(dump | head -1)"
act go "<\"$H/Documents\">"; shot look-win-dark-docs 0.8
kill $XP_PID; sleep 0.5
printf '[theme]\ntheme=1\nlook=1\n' > "$HOME/.config/xplora/settings.ini"
start_xplora
act go "<\"$H\">"; sleep 0.8
shot look-linux-light 0.8; echo "LINUX $(dump | head -1)"
kill $XP_PID
grep -iE "critical|warning" /out/xplora.log | head
ls -la $XDG_RUNTIME_DIR/xplora/icons/ $XDG_RUNTIME_DIR/xplora/fonts | head -20
