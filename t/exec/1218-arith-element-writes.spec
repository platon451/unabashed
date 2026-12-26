== stdout 352
0 2 4 1 -1 -1
1 3 5 2 -2 -2
2 5 6 3 -3 -3
3 8 7 4 -4 -4
4 12 8 5 -5 -5
0 1 2 3 4 5 8 9 = 4 12 8 5 -6 -5 0 7
12 14 24 24
st=1 24
st=1 24
4 24 8 5 -6 -5 0 8
st=0 4 24 8 5 -6 -5 0 8
0 3 = 1 2
st=1 1
st=1 08
st=0 3
st=0 6
st=1 1 2
declare -ai n=([0]="5" [1]="3")
declare -a u=([1]="3")
5
declare -a v=([0]="6")
in 11 20
out 4
sub 6 4
top 5 1
1 5
no
st=0 2

== stderr 274
bash: line 9: ((: a[1]/=0: division by 0 (error token is "0")
bash: line 10: ((: a[1]%=0: division by 0 (error token is "0")
bash: line 12: a[-20]: bad array subscript
bash: line 15: ((: 08: value too great for base (error token is "08")
bash: line 16: r: readonly variable

== merged 626
0 2 4 1 -1 -1
1 3 5 2 -2 -2
2 5 6 3 -3 -3
3 8 7 4 -4 -4
4 12 8 5 -5 -5
0 1 2 3 4 5 8 9 = 4 12 8 5 -6 -5 0 7
12 14 24 24
bash: line 9: ((: a[1]/=0: division by 0 (error token is "0")
st=1 24
bash: line 10: ((: a[1]%=0: division by 0 (error token is "0")
st=1 24
4 24 8 5 -6 -5 0 8
bash: line 12: a[-20]: bad array subscript
st=0 4 24 8 5 -6 -5 0 8
0 3 = 1 2
st=1 1
bash: line 15: ((: 08: value too great for base (error token is "08")
st=1 08
st=0 3
st=0 6
bash: line 16: r: readonly variable
st=1 1 2
declare -ai n=([0]="5" [1]="3")
declare -a u=([1]="3")
5
declare -a v=([0]="6")
in 11 20
out 4
sub 6 4
top 5 1
1 5
no
st=0 2

== status 0
