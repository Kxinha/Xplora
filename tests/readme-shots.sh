# Screenshots for the README, with a made up user (run with FX_HOME=/home/alex FX_USER=alex).
source /proj/tests/drive.sh
H="file://$HOME"
mkdir -p "$HOME/.config/xplora"
printf '[theme]\ntheme=1\n' > "$HOME/.config/xplora/settings.ini"
start_xplora
sleep 1; shot readme-home 0.8
act go "<\"$H/Pictures/Trip\">"; sleep 0.5; act view-mode '<2>'; shot readme-pictures 2
act go '<"xplora:thispc">'; shot readme-thispc 0.8
act du-at "<\"$H\">"; sleep 2; act test-du '<"view 2">'; shot readme-diskusage 1.5
act test-du '<"view 3">'; shot readme-du-overview 1.5; act test-du '<"view 0">'
kill $XP_PID; sleep 0.5
printf '[theme]\ntheme=2\n' > "$HOME/.config/xplora/settings.ini"
start_xplora
act go "<\"$H/Documents\">"; sleep 0.6; act test-select '<"notes.txt">'; act toggle-preview; shot readme-dark 1
act go "<\"xplora:search?root=$(python3 -I -c 'import urllib.parse,sys;print(urllib.parse.quote(sys.argv[1],safe=""))' "$H")&q=kind%3Aimage%20hidden%3Ano\">"; shot readme-search 1.5
act toggle-preview; act du-at "<\"$H\">"; sleep 2; act test-du '<"view 0">'; shot readme-du-dark 1.5
kill $XP_PID
