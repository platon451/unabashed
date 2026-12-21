# conrun: sleep:100
# A shell whose output or errors go to a console asks it to interpret
# escape sequences, for itself and the programs it runs, and leaves it
# so at its exit: a job that outlives it may still be writing them. A
# console that refuses (before Windows 10) stays as it was, as does the
# console of a shell that writes elsewhere.
M=$BIN/conmode.exe
want=3
"$M" 7 >/dev/null 2>&1 && want=7
"$M" 3
"$U" -c '"$0"' "$M"
"$U" -c '"$0" >during' "$M" >/dev/tty
[ "$(cat during)" = $want ]; echo "output: its programs $?"
[ "$("$M")" = $want ]; echo "output: after it $?"
"$M" 3 >/dev/null
"$U" -c '"$0" >during' "$M" 2>/dev/tty
[ "$(cat during)" = $want ]; echo "errors: its programs $?"
[ "$("$M")" = $want ]; echo "errors: after it $?"
