== stdout 392
5 1 3 1 1
bash: line 6: nosuch_1: command not found
st=127
bash: line 7: u: unset
st=1
in out
5 2 3 1 2
bash: line 6: nosuch_2: command not found
st=127
bash: line 7: u: unset
st=1
in out
5 3 3 1 3
bash: line 6: nosuch_3: command not found
st=127
bash: line 7: u: unset
st=1
in out
 [1] after
nested 1 
err 15 [1] err 15
after
nested 2 
 [1] after
nested 3 
no
exit local
no
exit local
bye 1

== stderr 0

== merged 392
5 1 3 1 1
bash: line 6: nosuch_1: command not found
st=127
bash: line 7: u: unset
st=1
in out
5 2 3 1 2
bash: line 6: nosuch_2: command not found
st=127
bash: line 7: u: unset
st=1
in out
5 3 3 1 3
bash: line 6: nosuch_3: command not found
st=127
bash: line 7: u: unset
st=1
in out
 [1] after
nested 1 
err 15 [1] err 15
after
nested 2 
 [1] after
nested 3 
no
exit local
no
exit local
bye 1

== status 0
