# Logical offsets must survive a buffer boundary, a second descriptor,
# intervening writes, a child reading the same handle, and a short tail.
for ((i=0; i<5000; i++)); do printf '%04d\n' "$i"; done >lines
{
    for ((i=0; i<3276; i++)); do read -r line; done
    read -r boundary <&3
    echo "$line $boundary"
    read -r next
    echo "$next"
    "$U" -c 'read -r line; echo "child $line"'
    read -r next <&3
    echo "parent $next"
    mapfile -t rest
    echo "${#rest[@]} ${rest[0]} ${rest[-1]}"
} <lines 3<&0
printf 'abc\ndef\nghi' >short
{
    read -r a
    read -N 2 b
    read -r c
    read -r d
    echo "$a $b $c $d $?"
} <short
