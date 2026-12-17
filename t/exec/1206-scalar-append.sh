# Grow through several size classes, then append in nested scopes.
s=123456789012345
s+=x
s+=$s
s+=y
echo "$s"
( s+=child; ( s+=nested; echo "$s" ); echo "$s" )
f() { local s=$s; local -n ref=s; ref+=local; echo "$s"; }
f
echo "$s"
unset s
s+=''
echo "${s+set}:${#s}"
for i in {1..257}; do s+=abc; done
echo "${#s}:${s:254:7}:${s: -5}"
