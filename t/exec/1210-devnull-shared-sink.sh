# personality: msys
# Write-only opens of /dev/null may share one handle in the Windows modes. Check
# repeated, append, read-write, read, numbered and closed descriptors, noclobber,
# and writes from jobs, subshells, pipelines, substitutions and functions.
for i in 1 2 3; do echo a >/dev/null; echo b 2>/dev/null; done
echo loop ok
echo app >>/dev/null
echo rw >/dev/null
read -r x <>/dev/null; echo "rw read status $? [$x]"
read -r y </dev/null; echo "read status $? [$y]"
exec {fd}>/dev/null
echo to-fd >&$fd
echo "fd $fd"
exec {fd}>&-
exec {fd}>/dev/null
echo "reuse $fd"
exec {fd}>&-
exec 3>/dev/null
echo hi >&3
exec 3>&-
echo hi >&3
echo "closed status $?"
exec 4>/dev/null
exec 4>&-
echo x >/dev/null; echo "ok after close"
g() { echo "g $1"; }
for i in 1 2; do g $i >/dev/null; done; echo "function done"
(echo sub) >/dev/null; echo "subshell done"
echo pipe | echo piped >/dev/null; echo "pipeline done"
v=$(echo cs >/dev/null; echo sub-out)
echo "$v"
echo bg >/dev/null & wait; echo "job done"
set -o noclobber
echo nc >/dev/null; echo "noclobber status $?"
echo clobber >| /dev/null; echo "clobber status $?"
printf '%s\n' a b >/dev/null; echo "printf status $?"
set +o noclobber
echo both &>/dev/null; echo both2 &>>/dev/null; echo old >&/dev/null; echo "amp status $?"
exec 3>/dev/null 4>&3; exec 3>&-; echo dup4 >&4; echo "dup status $?"; exec 4>&-
exec 3>/dev/null; exec 4>/dev/null; exec 3>&-; echo k4 >&4; echo "second status $?"; exec 4>&-
exec 3>/dev/null; f() { echo fn >&3; }; f; (echo sj >&3) & wait; echo "fd3 status $?"; exec 3>&-
cat <<E >/dev/null
hidden
E
echo "heredoc status $?"
echo a |& cat >/dev/null; echo "pipe-amp status $?"
exec 5>/dev/null; read -r z <&5; echo "read sink status $? [$z]"; exec 5>&-
