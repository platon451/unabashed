== stdout 253
[hi] [a  *  b] [x  y z a  *  b!]
[] [a  *  b] [ ] [a=b,c]
[hi] [a  *  b] [x  y z a  *  b!]
[] [a  *  b] [ ] [a=b,c]
[hi] [a  *  b] [x  y z a  *  b!]
[] [a  *  b] [ ] [a=b,c]
0 a  *  b
0<>
[z] [z] [a	b] [z -n]
[] [1] [11]
7 a  *  b p 5
loc
fn hi
in
st=1

== stderr 67
++ echo hi
+ y=hi
+ set +x
bash: line 22: nosuch: unbound variable

== merged 320
[hi] [a  *  b] [x  y z a  *  b!]
[] [a  *  b] [ ] [a=b,c]
[hi] [a  *  b] [x  y z a  *  b!]
[] [a  *  b] [ ] [a=b,c]
[hi] [a  *  b] [x  y z a  *  b!]
[] [a  *  b] [ ] [a=b,c]
0 a  *  b
0<>
[z] [z] [a	b] [z -n]
[] [1] [11]
7 a  *  b p 5
loc
fn hi
++ echo hi
+ y=hi
+ set +x
in
bash: line 22: nosuch: unbound variable
st=1

== status 0
