# What a command is can change between two runs of the same one: with
# functions, enable, traps, options and the words' expansions
run() { true a; echo "true $?"; [ 1 -lt 2 ]; echo "[ $?"; }
run
true() { echo "function true $*"; return 3; }
run
unset -f true
enable -n true; hash -p /nowhere/true true 2>/dev/null; run 2>/dev/null; hash -r; enable true; run
[() { echo "function [ $*"; return 4; }
run; unset -f [
one() { echo one $1; }
for k in 1 2 3 4 5 6; do
    case $k in
    2) trap 'echo "debug: $BASH_COMMAND"' DEBUG ;;
    3) trap - DEBUG; set -x ;;
    4) set +x; trap 'echo "err: $BASH_COMMAND $LINENO"' ERR ;;
    5) trap - ERR; set -k ;;
    6) set +k; set -o posix ;;
    esac
    one $k x=1; false $k; : $k; printf '%s\n' $k x=2
done 2>&1
set +o posix
# arguments that change what runs them
e() { for i in 1 2; do echo $(enable -n echo) x "$i" ${y=$(type -t echo)}; done; }; e; enable echo
: ${z:=$(echo set)}; echo $z
: ${n?} ; echo "not reached"
