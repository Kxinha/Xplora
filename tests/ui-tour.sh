# Runs inside the sandbox: walks through every screen and saves screenshots.
source /proj/tests/drive.sh
H="file://$HOME"
start_xplora
shot 01-home 1
act go "<\"$H/Documents\">"; shot 02-documents
act toggle-hidden; act col-perms; act col-owner; shot 03-documents-hidden
act go "<\"$H/Desktop\">"; shot 04-desktop-special
act go '<"xplora:thispc">'; shot 05-thispc
act go "<\"$H\">"; act test-select '<"Documents">'; shot 06-home-folder-selected 0.3
act go "<\"xplora:search?root=$(python3 -I -c 'import urllib.parse,sys;print(urllib.parse.quote(sys.argv[1],safe=""))' "$H")&q=kind%3Aimage\">"; shot 07-search-images 1.5
dump
act go "<\"xplora:search?root=$(python3 -I -c 'import urllib.parse,sys;print(urllib.parse.quote(sys.argv[1],safe=""))' "$H")&q=content%3Apineapple\">"; shot 08-search-content 1.5
dump
act du-at "<\"$H\">"; shot 09-diskusage 2.5
act go "<\"$H/Documents\">"; act test-select '<"notes.txt">'; act properties; shot 10-properties 1.2
act close-tab 2>/dev/null || true
