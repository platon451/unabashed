== stdout 676
s=150
30 20 20 21
neg: 50
0
st=0
bash: line 8: a: bad array subscript
st=1
unset/empty: 7
1+1 i+2  7 010 0x1f 2#101
2 3 7 8 31 5
assoc: 14
nameref: 8 3
scalar: 42 0
1 2 3 1 2 
2 2 2 2 2 
0 2 1
6 12
6 12
6 12
6 12
6 12
0 0
0 0
0 0
0 0
0 0
9 18
9 18
9 18
9 18
9 18
7 8
w=0 6 0
tot=6
cmp 1 0 0 1 36 4
short 0 1 0 1
elem-name 5 7 2 2
subscript-text 0 9
min -9223372036854775808 0
bash: line 31: y [1]: arithmetic syntax error: invalid arithmetic operator (error token is "[1]")
st=1
bash: line 32: ((: y[1]**=2 : arithmetic syntax error: operand expected (error token is "=2 ")
st=1
y=3 18 0
bash: line 35: u: unbound variable
st=1
0
st=0
bash: line 37: zz: unbound variable
st=1

== stderr 37
bash: line 7: a: bad array subscript

== merged 713
s=150
30 20 20 21
neg: 50
bash: line 7: a: bad array subscript
0
st=0
bash: line 8: a: bad array subscript
st=1
unset/empty: 7
1+1 i+2  7 010 0x1f 2#101
2 3 7 8 31 5
assoc: 14
nameref: 8 3
scalar: 42 0
1 2 3 1 2 
2 2 2 2 2 
0 2 1
6 12
6 12
6 12
6 12
6 12
0 0
0 0
0 0
0 0
0 0
9 18
9 18
9 18
9 18
9 18
7 8
w=0 6 0
tot=6
cmp 1 0 0 1 36 4
short 0 1 0 1
elem-name 5 7 2 2
subscript-text 0 9
min -9223372036854775808 0
bash: line 31: y [1]: arithmetic syntax error: invalid arithmetic operator (error token is "[1]")
st=1
bash: line 32: ((: y[1]**=2 : arithmetic syntax error: operand expected (error token is "=2 ")
st=1
y=3 18 0
bash: line 35: u: unbound variable
st=1
0
st=0
bash: line 37: zz: unbound variable
st=1

== status 0
