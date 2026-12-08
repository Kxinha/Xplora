# Runs inside the sandbox (tests/sandbox.sh): This PC, the sidebar and the mount
# window with a pretend UDisks2 on a private system bus. Screenshots only.
source /proj/tests/drive.sh
dbus-daemon --session --address=unix:path=/tmp/fakesys --fork --nopidfile
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/tmp/fakesys
python3 -I /proj/tests/fake-udisks.py & sleep 0.5
start_xplora
act go '<"xplora:thispc">'; shot mount-01-thispc 1
act mount-vol '<"/dev/sdb1">'; shot mount-02-dialog-ntfs 1
act test-dialog '<"=Mount">'; shot mount-03-no-agent 1.5
act test-dialog '<"=Cancel">'
act mount-vol '<"/dev/sdc1">'; shot mount-04-dialog-ext4 1
act test-dialog '<"=Cancel">'
dump | grep -o ' mstat=[^ ]*\| udisks=[^ ]*\| vols=[^ ]*\| sideunmounted=[^ ]*'
kill $XP_PID
