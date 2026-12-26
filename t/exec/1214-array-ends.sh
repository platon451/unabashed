# Indexed arrays changed at both ends and in the middle
q=()
for i in {0..20}; do q+=($i); done
for i in {0..14}; do unset "q[i]"; q+=($((i+100))); done
echo "${!q[@]}"; echo "${q[@]}"
echo ${q[15]} ${q[35]} ${q[3]-unset}
for ((i=30; i>=0; i-=2)); do r[i]=$i; done
for ((i=1; i<30; i+=4)); do r[i]=x$i; done
echo "${!r[@]}"; echo "${r[@]}"
unset 'r[0]' 'r[1]' 'r[14]' 'r[30]' 'r[4]'
r[0]=a r[3]=b r[40]=c
declare -p r
a=()
for i in {1..30}; do a[100-i]=p$i; a[100+i]=s$i; done
for i in {70..95}; do unset "a[i]"; done
(a[1]=sub; unset 'a[96]'; echo ${#a[@]} ${a[@]:0:3})
echo ${#a[@]} ${a[@]:0:3}
b=("${a[@]}"); unset 'b[0]'; b[0]=again; echo ${#b[@]} ${b[0]} ${b[1]}
a=(n e w); a[9]=z; unset 'a[0]'; a[0]=o; declare -p a
for i in "${!a[@]}"; do unset "a[i]"; done; a[5]=f a[2]=t; declare -p a
