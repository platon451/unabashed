# set -a exports what scalar assignments set, not arrays an element or
# list assignment creates; op= keeps the element a negative subscript
# counted to when its value was read
set -a
x[1]=2; declare -a y; y[0]=1; read -a z <<<q; ((w[2]=1)); mapfile n <<<m
declare -p x y z w n
e=1; e[1]=2; s=(1); s=7; t=1; t+=(2); declare -p e s t
u=(1); u[1]=5; declare -A h=([a]=1); declare -a q=(1); declare -p u h q
declare -i i=1; printf -v p %s z; declare -p i p
f() { local -a l=(1); local m; m=(2); declare -p l m; }; f
declare -a b c d; ((b++)); let c=1; declare d=1; ((n2=1)); declare -p b c d n2
declare -a f g; f=1; read g <<<2; declare -p f g
declare -A j=([0]=1) k=([0]=1); ((j++)); declare k=2; declare -p j k
set +a
export v=1; v=(3); declare -p v
a=(1 2 3); ((a[-1]>>=--a[9])); echo ${!a[@]}: ${a[@]}
a=(1 2 3); ((a[-1]+=(a[9]=5))); echo ${!a[@]}: ${a[@]}
a=(1 2 3); ((a[-1]=(a[9]=5))); echo ${!a[@]}: ${a[@]}
a=(1 2 3); declare -n r=a; ((r[-2]*=(r[9]=5))); echo ${!a[@]}: ${a[@]}
a=(1 2); ((a[-1]++, a[2]=9, a[-1]++)); echo ${a[@]}
a=(1 2); ((a[-5]+=1)); echo $? ${a[@]}
set -u; a=([2]=1 [5]=1); ((a[-2]++)); echo $? ${!a[@]}
