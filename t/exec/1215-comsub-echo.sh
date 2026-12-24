# $(echo ...) of literals and plain variables, and what must not be
# taken for it
v='a  *  b' e= n=5
for i in 1 2 3; do
    echo "[$(echo hi)]" "[$(echo "$v")]" "[$(echo 'x  y' z "${v}!")]"
    echo "[$(echo)]" "[$(echo -n "$v")]" "[$(echo "$e" "$e")]" "[$( echo  a=b,c )]"
done
x=$(echo "$v"); echo "$? $x"
false; x=$(echo); echo "$?<$x>"
o=-n; echo "[$(echo "$o" z)]" "[$(echo "-n" z)]" "[$(echo -e 'a\tb')]" "[$(echo z -n)]"
echo "[$(echo "$unset")]" "[$(echo "$RANDOM" | grep -c .)]" "[$(echo "$LINENO")]"
declare -i k=7; declare -n ref=v; arr=(p q)
echo "$(echo "$k")" "$(echo "$ref")" "$(echo "$arr")" "$(echo "$n")"
f() { local v=loc; echo "$(echo "$v")"; }; f
echo() { builtin echo "fn $*"; }
builtin echo "$(echo hi)"
unset -f echo
set -x; y=$(echo hi); set +x
trap 'printf "trap\n"' EXIT
z=$(echo in); printf '%s\n' "$z"
trap - EXIT
set -u; w=$(echo "$nosuch"); echo "st=$?"
