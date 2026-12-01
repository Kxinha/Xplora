# Third tour: dialogs and themes. Sourced inside the sandbox.
source /proj/tests/drive.sh
H="file://$HOME"
start_xplora
act go "<\"$H/Documents\">"; act search-options; shot t01-search-options 1
act focus-search; sleep 0.2
act go "<\"$H\">"; act du-at "<\"$H/Videos\">"; shot t02-du-videos 2
act go "<\"$H\">"; act du-at "<\"$H\">"; shot t03-du-home 2
act go "<\"$H/Documents\">"; act shortcuts; shot t04-shortcuts 1
act go "<\"$H/Desktop\">"; act test-select '<"notes-link.txt">'; act properties; shot t05-props-link 1.2
