# A $(...) that comes round again, its parse kept: line numbers,
# messages, traps and state as the first time
f() { echo "$LINENO $BASH_SUBSHELL $1"; }
for i in 1 2 3; do
    echo "$(echo $LINENO $i) $(f $i)"
    x=$(nosuch_$i) ; echo "st=$?"
    x=$(echo ${u?unset}) ; echo "st=$?"
    y=$(y=in; echo $y); echo "$y ${y/in/$(echo out)}"
done 2>&1
for i in 1 2 3; do
    case $i in
    2) shopt -s extglob; trap 'echo "err $LINENO"' ERR; set -E ;;
    3) trap - ERR; set -e; trap 'echo "bye $LINENO"' EXIT ;;
    esac
    echo "$(false) [$?] $(false; echo after)"
    echo "$(echo "$(echo nested $i)") $(exit $i; echo no)" || :
done 2>&1
g() { local v=local; z=$(trap 'echo "exit $v"' EXIT; false; echo no); echo "$z"; }
v=global; g; g
