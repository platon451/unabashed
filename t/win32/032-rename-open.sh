# A history file that another descriptor holds open is still replaced:
# the new file is renamed over it with POSIX semantics (Windows 10
# 1607, NTFS), where MoveFileExW is refused, and the holder keeps the
# old file
HISTFILE=$PWD/hist
echo 'echo old' >hist
exec 3<hist
history -s 'echo new'
history -w; echo "write $?"
cat hist
cat <&3
exec 3<&-
set -- hist*; echo "left: $*"
