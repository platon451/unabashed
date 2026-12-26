== stdout 692
x y|x y z|/h|*|5||unset
1|1 2|/h|*|5||unset
bash: line 4: local: `q r': not a valid identifier
1 b c
bash: line 4: local: `q r': not a valid identifier
1 b c
declare -- a="1"
declare -- b="x y"
declare -- a="2"
declare -a a=([1]="x" [2]="y")
declare -a a=([1]="x" [3]="y")
declare -x E1="1"
declare -x E2="2 3"
declare -x E3="a"
declare -x E4="b"
bash: line 8: declare: R: readonly variable
1
bash: line 8: declare: R: readonly variable
1
declare -a arr=([0]="a" [1]="1" [2]="b1")
declare -a arr=([0]="a" [1]="2" [2]="b2")
127
0
alias al1='echo a'
alias al2='echo a'
alias al1='echo a'
alias al2='echo a'
2 2 /h a:/h
2 2 /h a:/h
1
0
2
0
a b
unset
a b
unset
declare -a arr=([1]="q" [2]="r")
0

== stderr 0

== merged 692
x y|x y z|/h|*|5||unset
1|1 2|/h|*|5||unset
bash: line 4: local: `q r': not a valid identifier
1 b c
bash: line 4: local: `q r': not a valid identifier
1 b c
declare -- a="1"
declare -- b="x y"
declare -- a="2"
declare -a a=([1]="x" [2]="y")
declare -a a=([1]="x" [3]="y")
declare -x E1="1"
declare -x E2="2 3"
declare -x E3="a"
declare -x E4="b"
bash: line 8: declare: R: readonly variable
1
bash: line 8: declare: R: readonly variable
1
declare -a arr=([0]="a" [1]="1" [2]="b1")
declare -a arr=([0]="a" [1]="2" [2]="b2")
127
0
alias al1='echo a'
alias al2='echo a'
alias al1='echo a'
alias al2='echo a'
2 2 /h a:/h
2 2 /h a:/h
1
0
2
0
a b
unset
a b
unset
declare -a arr=([1]="q" [2]="r")
0

== status 0
