# personality: msys
# Hand-checked baseline, not recorded from an oracle.
# Small programs in-process (src/applets.cpp): what they do, and which
# commands are left to the program itself. The trace names both.
export UNABASHED_APPLETS=trace
stages() { eval "$1" 2>err; sort err >&2; }  # the trace in one order
echo "== done here"
cat >f <<'E'
one
two
three
E
cat f; echo "status $?"
stages 'cat f f | head -4'
head -n 1 f; head -n2 <f; head -c 5 f; echo
{ head -n 1 >/dev/null; cat; } <f
wc -l <f; wc -c f
x=$(cat f); echo "${#x}"
basename /a/b/c.txt .txt; dirname /a/b/c.txt
mkdir d && mkdir -p d/e/f d; echo "status $?"
touch d/new; [ -f d/new ] && echo made
rm d/new; rm -f d/new; echo "status $?"; [ -e d/new ] || echo gone
FOO=1 cat f >g; cat <g
stages '( cat f ) | cat | wc -l'
stages '/usr/bin/cat f | wc -c'
stages 'cat f | head -n 1 | cat'
stages 'x=$(cat f | head -n 1); echo "$x"'
stages 'cat f | ( head -n 1 )'
echo "== started"
# head loses what it has read past its lines: not where others read on
stages 'cat f | { head -n 1; cat; }'
stages 'cat f | { ( head -n 1 ); cat; }'
stages 'cat f | while :; do head -n 1; break; done'
stages 'head -n 1 < <(cat f)'
stages 'cat -n f | head -1'
cat nosuch; echo "status $?"
head -n -1 f
wc f
mkdir d; echo "status $?"
rm d; echo "status $?"
rm nosuch; echo "status $?"
basename; echo "status $?"
cat f &
wait $!; echo "status $?"
trap 'echo int' INT; cat f; trap - INT
( exec cat f )
exec 3>&1 >&-; cat f; echo "status $?" >&3; exec >&3 3>&-
UNABASHED_APPLETS=0 cat f
echo "== not at all"
cat() { echo "function $1"; }
cat f; command cat f; unset -f cat
type cat; type -t head
alias head='echo alias'; shopt -s expand_aliases
head f
