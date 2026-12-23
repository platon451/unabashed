# A shell started without a console, as an agent or a service starts it,
# gives its programs one without a window: from Windows 11 24H2 the same
# for all of them, before that (and with UNABASHED_XPIO) one each. For
# the shell itself there is still no terminal, and Ctrl-C from a program
# on that console does not end it.
M=$BIN/conmode.exe
export M
ver=$(cmd //c ver)
ver=${ver##*10.0.}
ver=${ver%%.*}
shares=0
[ "${ver//[0-9]/}" = "" ] && [ "${ver:-0}" -ge 26100 ] && [ -z "${UNABASHED_XPIO-}" ] && shares=1
less() { "$BIN/stdrun.exe" -d 0 1 1 -- "$U" "$@"; }

echo "== programs"
less -c '"$M" 1 >a; echo "first $?"; "$M" >b; echo "second $?"'
read -r a <a
read -r b <b
[ $a = 1 ]; echo "set $?"
[ $b = 1 ]; [ $? != $shares ]; echo "shared as expected $?"

echo "== no terminal"
less -c '
    try() {
        { : </dev/tty; } 2>/dev/null; echo "$1: read $?"
        { : >/dev/tty; } 2>/dev/null; echo "$1: write $?"
        { : <CONIN\$; } 2>/dev/null; echo "$1: CONIN\$ $?"
        [ -t 0 ]; echo "$1: stdin $?"
    }
    try before
    "$M" >/dev/null
    try after
    { : </dev/tty; } 2>&1'

echo "== Ctrl-C"
less -c '
    trap "echo trapped" INT
    "$M" >/dev/null; "$M" ctrl-c >/dev/null; echo "status $?"
    "$M" >/dev/null; echo "still here $?"'
less -c '"$M" ctrl-c >/dev/null; "$M" ctrl-c >/dev/null; echo "no trap $?"'

echo "== kinds"
less -c '("$M" 1 >c; "$M" >d; echo "background $?") & wait; echo "wait $?"'
[ -s c ] && [ -s d ]; echo "ran $?"
less -c '"$U" -c "\"\$M\" >/dev/null; echo nested \$?"'
less -c 'echo a b | "$BIN/argv.exe" x y | "$M" >/dev/null; echo "pipe ${PIPESTATUS[*]}"'
less -c 'exec "$BIN/argv.exe" last' | while IFS= read -r l; do
    case $l in *last*) echo "exec: argument" ;; esac
done

echo "== busybox applets"
cp "$BB" busybox.exe
cp busybox.exe cat.exe
cp busybox.exe xargs.exe
echo text >t
less -c './cat.exe t; echo "cat $?"; ./cat.exe <t; ./cat.exe <&-; echo "closed $((!!$?))"
         echo t | ./xargs.exe ./cat.exe; echo "xargs $?"'
