# Plain local NAME[=value] takes the fast path; shadowing, readonly,
# inherited attributes and options still behave as declare does
f() {
    local a b=2 c=3
    a=4
    echo "0:[$a][$b][$c][${a-x}][${b-x}]"
    local a
    echo "1:[$a]"
    local a=5
    echo "2:[$a]"
    local x=1 x=2
    echo "3:[$x]"
    local e=
    echo "4:[${e-x}][${#e}]"
    local u
    echo "5:[${u-x}][${u+y}][${u-z}]"
}
f
G=global
g() { local G; echo "g:[$G]"; }; g; echo "after:[$G]"
export E=exported
h() { local E=local; declare -p E; }; h; echo "after:[$E]"
r() { local v=outer; inner() { local v=inner; echo "in:[$v]"; }; inner; echo "out:[$v]"; }; r
ro() { local ro=1; readonly ro; inner2() { local ro=2; echo "ro:[$ro]"; }; inner2; echo "ro2:[$ro]"; }; ro
G=glob
inh() { shopt -s localvar_inherit; local G; echo "inh:[$G]"; shopt -u localvar_inherit; }; inh
temp() { V=temp local v; echo "temp:[$v]"; }; temp 2>/dev/null; echo st=$?
opt() { local -; local a=1; echo "opt:[$a]"; }; opt
bad() { local 1x=2; }; bad 2>/dev/null; echo st=$?
arr() { local a[1]=x; declare -p a; }; arr
nr() { local v=1; local -n nr=v; echo "nr:[$nr]"; }; nr
tw() { local a; echo "tw:[$a]"; }; a=outer; a=temp tw; echo "tw2:[$a]"
tw2() { local a=value; echo "tw2:[$a]"; }; a=outer; a=temp tw2; echo "tw3:[$a]"
