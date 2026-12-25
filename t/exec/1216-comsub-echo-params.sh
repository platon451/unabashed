# $(echo ...) of plain variables, positional parameters and their
# splitting, empty values and options, without a subshell
v='a  b' w=word e= n=5 o=-n lead=' a b '
set -- one 'two three' '' four
for i in 1 2 3; do
    echo "[$(echo $v)]" "[$(echo $w)]" "[$(echo ${v})]" "[$(echo ${w}_x)]"
    echo "[$(echo "$v")]" "[$(echo "$e")]" "[$(echo $e)]" "[$(echo x $e)]"
    echo "[$(echo $n)]" "[$(echo "$n")]" "[$(echo $o)]" "[$(echo $o z)]"
    echo "[$(echo $1)]" "[$(echo "$1")]" "[$(echo $2)]" "[$(echo "$3" x)]"
    echo "[$(echo x $3)]" "[$(echo "${1}x")]" "[$(echo $10)]" "[$(echo ${10})]"
done
x=$(echo $lead); echo "<$x> $?"
x=$(echo $nosuch); echo "<$x> $?"
IFS=:; x=$(echo a:b); echo "<$x>"; unset IFS
g='a*b'; x=$(echo "$g"); echo "<$x>"
x=$(echo "a b"$w); echo "<$x>"
x=$(echo $w" a b"); echo "<$x>"
