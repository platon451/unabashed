# Indexed arrays at their ends: a queue (append, take from the front), a
# fill from the last element down, and prepending
n=20000
q=(); s=0 h=0
for ((i=0; i<n; i++)); do q+=("$i"); done
while ((${#q[@]})); do
    ((s += q[h])); unset "q[h]"; ((h++))
done
echo $s
for ((i=n; i>=0; i--)); do r[i]=$i; done
echo ${#r[@]} ${r[0]} ${r[n]}
