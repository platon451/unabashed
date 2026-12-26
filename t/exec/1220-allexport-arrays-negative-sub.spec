== stdout 664
declare -a x=([1]="2")
declare -a y=([0]="1")
declare -a z=([0]="q")
declare -a w=([2]="1")
declare -a n=([0]=$'m\n')
declare -ax e=([0]="1" [1]="2")
declare -ax s=([0]="7")
declare -ax t=([0]="1" [1]="2")
declare -a u=([0]="1" [1]="5")
declare -A h=([a]="1" )
declare -a q=([0]="1")
declare -ix i="1"
declare -x p="z"
declare -a l=([0]="1")
declare -a m=([0]="2")
declare -a b=([0]="1")
declare -a c=([0]="1")
declare -a d=([0]="1")
declare -x n2="1"
declare -ax f=([0]="1")
declare -ax g=([0]="2")
declare -Ax j=([0]="2" )
declare -A k=([0]="2" )
declare -ax v=([0]="3")
0 1 2 9: 1 2 0 -1
0 1 2 9: 1 2 8 5
0 1 2 9: 1 2 3 5
0 1 2 9: 1 10 3 5
1 3 10
0 1 2
1 2 4 5

== stderr 80
bash: line 21: a: bad array subscript
bash: line 21: a[-5]: bad array subscript

== merged 744
declare -a x=([1]="2")
declare -a y=([0]="1")
declare -a z=([0]="q")
declare -a w=([2]="1")
declare -a n=([0]=$'m\n')
declare -ax e=([0]="1" [1]="2")
declare -ax s=([0]="7")
declare -ax t=([0]="1" [1]="2")
declare -a u=([0]="1" [1]="5")
declare -A h=([a]="1" )
declare -a q=([0]="1")
declare -ix i="1"
declare -x p="z"
declare -a l=([0]="1")
declare -a m=([0]="2")
declare -a b=([0]="1")
declare -a c=([0]="1")
declare -a d=([0]="1")
declare -x n2="1"
declare -ax f=([0]="1")
declare -ax g=([0]="2")
declare -Ax j=([0]="2" )
declare -A k=([0]="2" )
declare -ax v=([0]="3")
0 1 2 9: 1 2 0 -1
0 1 2 9: 1 2 8 5
0 1 2 9: 1 2 3 5
0 1 2 9: 1 10 3 5
1 3 10
bash: line 21: a: bad array subscript
bash: line 21: a[-5]: bad array subscript
0 1 2
1 2 4 5

== status 0
