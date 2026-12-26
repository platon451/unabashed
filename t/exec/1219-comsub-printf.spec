== stdout 289
[a  b] [a,b,] [a-1]
[x	y
z	] [pct % \ end] [42|-7]
[one<two three><>] [] [;] [0]
[lit] [trail] [-n]
[a  b] [a,b,] [a-2]
[x	y
z	] [pct % \ end] [42|-7]
[one<two three><>] [] [;] [0]
[lit] [trail] [-n]
<7> 0
<0> 1
<0> 1
<    a|> 0
<aA> 0
<> 2
<> 0
<a!b!> 0
<*nomatch*> 0
<[a:b]>
<mine>
st=1

== stderr 215
bash: line 12: printf: abc: invalid number
bash: line 13: printf: : invalid number
bash: line 16: printf: -%: invalid option
printf: usage: printf [-v var] format [arguments]
bash: line 22: nosuch: unbound variable

== merged 504
[a  b] [a,b,] [a-1]
[x	y
z	] [pct % \ end] [42|-7]
[one<two three><>] [] [;] [0]
[lit] [trail] [-n]
[a  b] [a,b,] [a-2]
[x	y
z	] [pct % \ end] [42|-7]
[one<two three><>] [] [;] [0]
[lit] [trail] [-n]
<7> 0
bash: line 12: printf: abc: invalid number
<0> 1
bash: line 13: printf: : invalid number
<0> 1
<    a|> 0
<aA> 0
bash: line 16: printf: -%: invalid option
printf: usage: printf [-v var] format [arguments]
<> 2
<> 0
<a!b!> 0
<*nomatch*> 0
<[a:b]>
<mine>
bash: line 22: nosuch: unbound variable
st=1

== status 0
