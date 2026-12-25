# ${#a[@]} counts elements without listing them
a=(x y z); echo ${#a[@]} ${#a[*]} "${#a[@]}"
a[100]=q; unset 'a[1]'; echo ${#a[@]}
declare -A m=([k]=1 [l]=2 ['a b']=3); echo ${#m[@]} ${#m[*]}; unset 'm[k]'; echo ${#m[@]}
declare -n r=a rm=m; echo ${#r[@]} ${#rm[*]}
declare -n ra='a[@]'; echo ${#ra}
e=(); echo ${#e[@]}; declare -a d; echo ${#d[@]} ${#none[@]}
s=scalar; echo ${#s[@]} ${#s[*]}; n=; echo ${#n[@]}
true | false | true; echo ${#PIPESTATUS[@]}
f() { echo ${#FUNCNAME[@]} ${#BASH_LINENO[@]}; local a=(1); echo ${#a[@]}; }; f
for ((i = 0; i < ${#a[@]}; i++)); do a+=(n); ((i == 3)) && break; done; echo $i ${#a[@]}
(a=(1 2); echo ${#a[@]}); echo ${#a[@]}
echo $((${#a[@]} * 2)); [[ ${#a[@]} -gt 2 ]] && echo more
(set -u; echo ${#e[@]}; echo ${#none[@]}; echo on); echo $?
echo ${#a[@]:1}; echo $?
