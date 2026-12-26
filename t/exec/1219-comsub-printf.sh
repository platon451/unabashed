# $(printf ...) of a literal format with %s, %d and a few escapes runs
# without a subshell; everything else takes the usual way
v='a  b' n=42 neg=-7 e= z=007
set -- one 'two three' ''
for i in 1 2; do
    echo "[$(printf '%s' "$v")]" "[$(printf '%s,' $v)]" "[$(printf '%s-%d\n' a $i)]"
    echo "[$(printf "%s\t%s\n" x y z)]" "[$(printf 'pct %% \\ end')]" "[$(printf '%d|%d' $n $neg)]"
    echo "[$(printf '%s<%s>' "$@")]" "[$(printf '%s' "$e")]" "[$(printf '%s;' $e)]" "[$(printf '%d')]"
    echo "[$(printf 'lit' a b)]" "[$(printf '%s\n\n\n' trail)]" "[$(printf '%s' -n)]"
done
x=$(printf '%d' $z); echo "<$x> $?"
x=$(printf '%d' abc) ; echo "<$x> $?"
x=$(printf '%d' ""); echo "<$x> $?"
x=$(printf '%5s|' a); echo "<$x> $?"
x=$(printf 'a\x41'); echo "<$x> $?"
x=$(printf '-%s' a); echo "<$x> $?"
x=$(printf -v q '%s' a); echo "<$x> $?"
f='%s!'; x=$(printf "$f" a b); echo "<$x> $?"
x=$(printf '%s' *nomatch*); echo "<$x> $?"
IFS=:; x=$(printf '[%s]' a:b); echo "<$x>"; unset IFS
printf() { echo mine; }; x=$(printf '%s' a); echo "<$x>"; unset -f printf
set -u; x=$(printf '%s' "$nosuch"); echo "st=$?"
