# Array element reads in (( )) and $(( )): loops, subscripts, odd elements,
# assoc and namerefs, type changes after caching, writes, and set -u.
a=(10 20 30 40 50)
s=0; for ((i=0; i<5; i++)); do ((s+=a[i])); done; echo "s=$s"
i=1; echo "$((a[i+1])) $((a[i%3])) $((a[i]++)) ${a[1]}"
echo "neg: $((a[-1]))"
( echo "$((a[-9]))" ); echo "st=$?"
(( a[-9] )) 2>&1; echo "st=$?"
b=([2]=7 [4]=); echo "unset/empty: $((b[0] + b[2] + b[4] + b[9]))"
c[0]='1+1'; c[1]='i+2'; c[2]=' 7'; c[3]=010; c[4]=0x1f; c[5]=2#101
echo "${c[0]} ${c[1]} ${c[2]} ${c[3]} ${c[4]} ${c[5]}"
echo "$((c[0])) $((c[1])) $((c[2])) $((c[3])) $((c[4])) $((c[5]))"
declare -A m=([k]=5 [1]=9)
echo "assoc: $((m[k] + m[1]))"
r=(3 4); declare -n nr=r; echo "nameref: $((nr[1] * 2)) $((nr[0]))"
sc=42; echo "scalar: $((sc[0])) $((sc[1]))"
t=(1 2 3); for ((j=0; j<5; j++)); do echo -n "$((t[j%3])) "; done; echo
for k in 1 2 3 4 5; do echo -n "$((t[1])) "; done; echo
t=scalar; echo "$((t[0])) $((t[1])) $((t[0]+1))"
q=(5 6 7); f() { echo "$((q[1])) $((q[0]+q[2]))"; }
for k in 1 2 3 4 5; do f; done; unset q; q=scalar; for k in 1 2 3 4 5; do f; done
q=(8 9 10); for k in 1 2 3 4 5; do f; done
t=(7 8); echo "$((t[0])) $((t[1]))"
w=(0 0 0); ((w[1]++, w[1]+=5)); echo "w=${w[*]}"
x=(2 3 4); tot=0; ((tot+=x[0], tot+=x[x[0]])); echo "tot=$tot"
y=(3 9 0); echo "cmp $((y[0]>=3)) $((y[0]<=2)) $((y[0]!=3)) $((y[1]==9)) $((y[1]<<2)) $((y[1]>>1))"
echo "short $((0 && y[-9])) $((1 || y[-9])) $((0 ? y[-9] : y[2])) $((y[0] && y[1]))"
p=(b 2); b=5; echo "elem-name $((p[0])) $((p[0]+p[1])) $((p[ 1 ])) $((p[p[1]-1]))"
i='1+1'; echo "subscript-text $((y[i])) $((y[y[2]+1]))"
m2=(-9223372036854775808 -1); echo "min $((m2[0]/m2[1])) $((m2[0]%m2[1]))"
( echo "$((y[ 1 ]))" "$((y [1]))" ) 2>&1; echo "st=$?"
( (( y[1]**=2 )) ) 2>&1; echo "st=$?"
(( y[1]<<=1 )); echo "y=${y[*]}"
set -u
( echo "$((u[0]))" ) 2>&1; echo "st=$?"
v=(1 2); ( echo "$((v[5]))" ) 2>&1; echo "st=$?"
( echo "$((v[zz]))" ) 2>&1; echo "st=$?"
