== stdout 349
a-1-2-3
a-1-2-3x3yq 3
a-1-2-3x3yq 3 za-1-2-3x3yq 3 z
a-1-2-3x3yq 3 za-1-2-3x3yq 3 z~
sub L+-sub
fn L+
outer a-1-
int 6
lower abcd
upper ABCD
array x-z y
nameref base+1
ro status 1
unbound status 1
temp T.x
after temp T
export E+
cnt 12 0
assign-expansion [w]
default V
xtrace X+12
empty []
ab ab+
300
[W$xy z]
[a:~nosuchuser_zz=~nosuchuser_zz]
[a:]

== stderr 110
bash: line 17: ro: readonly variable
bash: line 18: gone: unbound variable
+ xt=X
+ xt=X+1
+ xt=X+12
+ set +x

== merged 459
a-1-2-3
a-1-2-3x3yq 3
a-1-2-3x3yq 3 za-1-2-3x3yq 3 z
a-1-2-3x3yq 3 za-1-2-3x3yq 3 z~
sub L+-sub
fn L+
outer a-1-
int 6
lower abcd
upper ABCD
array x-z y
nameref base+1
bash: line 17: ro: readonly variable
ro status 1
bash: line 18: gone: unbound variable
unbound status 1
temp T.x
after temp T
export E+
cnt 12 0
assign-expansion [w]
default V
+ xt=X
+ xt=X+1
+ xt=X+12
+ set +x
xtrace X+12
empty []
ab ab+
300
[W$xy z]
[a:~nosuchuser_zz=~nosuchuser_zz]
[a:]

== status 0
