# t="$t..." and t=${t}... take an in-place append fast path. Results must
# match the general path: accumulation, expansions in the rest, and the
# cases that decline (integer, case conversion, arrays, nameref, readonly,
# set -u, temporary bindings, expansions that assign).
t=a
for i in 1 2 3; do t="$t-$i"; done; echo "$t"
t=${t}x; t=$t${i}y; t=$t"q $i"; echo "$t"
t=$t\ z; t=$t$t; echo "$t"
t=$t~; echo "$t"
f() { local t=L; t=$t+; (t=$t-sub; echo "sub $t"); echo "fn $t"; }
f; echo "outer ${t:0:4}"
declare -i n=5; n=$n+1; echo "int $n"
declare -l lo=AB; lo="$lo"CD; echo "lower $lo"
declare -u up=ab; up=${up}cd; echo "upper $up"
arr=(x y); arr=$arr-z; echo "array ${arr[@]}"
r=base; declare -n nr=r; nr=$nr+1; echo "nameref $r"
readonly ro=R; (ro=$ro+; echo "not reached"); echo "ro status $?"
(set -u; gone=$gone+; echo "not reached"); echo "unbound status $?"
tt=T; tt=$tt.x eval 'echo "temp $tt"'; echo "after temp $tt"
ex=E; export ex=$ex+; echo "export $ex"
cnt=1; cnt=$cnt$((cnt=cnt+1)); echo "cnt $cnt $?"
u=; u=$u${u:=w}; echo "assign-expansion [$u]"
v=V; v=${v=z}; echo "default $v"
set -x; xt=X; xt=$xt+1; xt="$xt"2; set +x
echo "xtrace $xt"
e=; e="$e"; echo "empty [$e]"
s=ab; s2=$s; s=$s+; echo "$s2 $s"
big=; n=0; while [ $n -lt 300 ]; do big=$big.; n=$((n+1)); done; echo "${#big}"
set -- '$x' 'y z'; w=W; w=$w$1; w=$w"$2"; echo "[$w]"
t2=a; t2=$t2:~nosuchuser_zz=~nosuchuser_zz; echo "[$t2]"
IFS=' '; sp=a; sp=$sp:; echo "[$sp]"; IFS=$' \t\n'
