== stdout 264
0:[4][2][3][4][2]
1:[4]
2:[5]
3:[2]
4:[][0]
5:[x][][z]
g:[]
after:[global]
declare -x E="local"
after:[exported]
in:[inner]
out:[outer]
ro:[2]
ro2:[1]
inh:[glob]
temp:[]
st=0
opt:[1]
st=1
declare -a a=([1]="x")
nr:[1]
tw:[temp]
tw2:[outer]
tw2:[value]
tw3:[outer]

== stderr 0

== merged 264
0:[4][2][3][4][2]
1:[4]
2:[5]
3:[2]
4:[][0]
5:[x][][z]
g:[]
after:[global]
declare -x E="local"
after:[exported]
in:[inner]
out:[outer]
ro:[2]
ro2:[1]
inh:[glob]
temp:[]
st=0
opt:[1]
st=1
declare -a a=([1]="x")
nr:[1]
tw:[temp]
tw2:[outer]
tw2:[value]
tw3:[outer]

== status 0
