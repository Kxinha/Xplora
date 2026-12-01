source /proj/tests/drive.sh
H="file://$HOME"
start_xplora
shot d01-home 1
act go "<\"$H/Pictures/Trip\">"; act view-mode "<2>"; act test-select '<"photo_03.jpg">'; shot d02-large-preview 1.5
act go "<\"$H/Desktop\">"; act view-mode "<6>"; shot d03-desktop-links
act go '<"xplora:trash">'; shot d04-trash
act go "<\"$H/Documents\">"; act test-select '<"notes.txt">'; act context-menu; shot d05-context-menu 0.8
act go "<\"$H/Documents\">"
act options; shot d06-options 1
