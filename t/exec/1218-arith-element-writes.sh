# Element writes in (( )): a[i]=, op=, ++ and --, and what must fall back
a=(1 2 3)
for i in 0 1 2 3 4; do
    ((a[0]=i, 0)); ((a[1]+=i)); ((a[2]++)); ((++a[3])); ((a[4]--)); ((--a[5]))
    echo "${a[@]}"
done
((a[9]=7)); ((a[i*2]<<=2)); ((a[a[0]]-=1)); echo "${!a[@]} = ${a[@]}"
x=$((a[1]++)); y=$((++a[1])); z=$((a[1]+=10)); echo "$x $y $z ${a[1]}"
((a[1]/=0)); echo "st=$? ${a[1]}"
((a[1]%=0)); echo "st=$? ${a[1]}"
((a[-1]+=1)); echo "${a[@]}"
((a[-20]=1)); echo "st=$? ${a[@]}"
s=(); ((s[3]+=2)); ((s[0]++)); echo "${!s[@]} = ${s[@]}"
e=('' 08 '1+1' x); x=5
for i in 0 1 2 3; do ((e[$i]++)); echo "st=$? ${e[i]}"; done
r=(1 2); readonly r; ((r[0]=9)); echo "st=$? ${r[@]}"
declare -ia n=(1 2); ((n[0]+=4)); ((n[1]++)); declare -p n
declare -a u; ((u[1]=3)); declare -p u
declare -A m=([0]=1); w=(1); ((w[0]++)); unset w; declare -A w=([0]=4); ((w[0]++)); echo ${w[0]}
v=(1); ((v[0]++)); unset v; v=5; ((v[0]++)); declare -p v
f() { local a=(10 20); ((a[0]++)); echo "in ${a[@]}"; }; f; echo "out ${a[0]}"
q=(1 1); (((q[0]=5))); ( ((q[0]++)); ((q[1]+=3)); echo "sub ${q[@]}" ); echo "top ${q[@]}"
t=(0 0); k=1; ((t[k]=k>0 ? 4 : 5)); ((k ? t[0]++ : t[1]++)); ((t[0]&&t[1]++)); echo "${t[@]}"
set -u; nu=(1); ((nu[0]++)); ( ((nu[5]++)); echo no ) ; echo "st=$? ${nu[@]}"; set +u
