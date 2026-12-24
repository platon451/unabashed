# Declaration commands as they come round again
f() { local a=$1 b="$1 $2" c=~ d=*; local -i n=2+3 m; local e; echo "$a|$b|$c|$d|$n|$m|${e-unset}"; }
HOME=/h; f 'x y' z; f 1 2
g() { local 'a=b c' $1 "q r" 2>&1; echo "$? ${a-no}"; }; g v=1; g v=2
h() { local "$@"; declare -p "${1%%=*}"; }; h a=1; h 'b=x y'; h a=2
i() { local a[1]=x a[$1]=y; declare -p a; }; i 2; i 3
export E1=1 E2='2 3' $k; for k in E3=a 'E4=b c'; do export $k; done; declare -p E1 E2 E3 E4
readonly R=1; for k in 1 2; do readonly R; declare R=2; echo $?; done 2>&1
for k in 1 2; do declare arr=(a "$k" b$k); declare -p arr; done
enable -n local; j() { local a=~ b; }; j 2>/dev/null; echo $?; enable local; j; echo $?
for k in 1 2; do alias al$k='echo a' al$k; done; alias
x=1 y=2; for k in 1 2; do x=$y y=$x z=~ w=a:~; echo $x $y $z $w; done
for k in 1 2; do v=$(exit $k); echo $?; v=1; echo $?; done
set -k; for k in 1 2; do echo a K=$k b; echo ${K-unset}; done; set +k
printf -v 'arr[1]' %s q; read 'arr[2]' <<<r; unset 'arr[0]'; declare -p arr; [ -v arr[1] ]; echo $?
