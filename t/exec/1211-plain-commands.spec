== stdout 456
true 0
[ 0
function true a
true 3
[ 0
true 127
[ 0
true 0
[ 0
true 0
function [ 1 -lt 2 ]
[ 4
one 1
1
x=2
debug: one $k x=1
one 2
debug: false $k
debug: : $k
debug: printf '%s\n' $k x=2
2
x=2
debug: for k in 1 2 3 4 5 6
debug: case $k in 
debug: trap - DEBUG
+ one 3 x=1
+ echo one 3
one 3
+ false 3
+ : 3
+ printf '%s\n' 3 x=2
3
x=2
+ for k in 1 2 3 4 5 6
+ case $k in
+ set +x
one 4
err: false $k 20
4
x=2
one 5
5
one 6
6
x=2
x 1 builtin
x 2 builtin
set

== stderr 36
bash: line 26: n: parameter not set

== merged 492
true 0
[ 0
function true a
true 3
[ 0
true 127
[ 0
true 0
[ 0
true 0
function [ 1 -lt 2 ]
[ 4
one 1
1
x=2
debug: one $k x=1
one 2
debug: false $k
debug: : $k
debug: printf '%s\n' $k x=2
2
x=2
debug: for k in 1 2 3 4 5 6
debug: case $k in 
debug: trap - DEBUG
+ one 3 x=1
+ echo one 3
one 3
+ false 3
+ : 3
+ printf '%s\n' 3 x=2
3
x=2
+ for k in 1 2 3 4 5 6
+ case $k in
+ set +x
one 4
err: false $k 20
4
x=2
one 5
5
one 6
6
x=2
x 1 builtin
x 2 builtin
set
bash: line 26: n: parameter not set

== status 127
