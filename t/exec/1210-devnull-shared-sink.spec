== stdout 320
b
b
b
loop ok
rw read status 1 []
read status 1 []
fd 10
reuse 10
closed status 1
ok after close
function done
subshell done
pipeline done
sub-out
job done
noclobber status 0
clobber status 0
printf status 0
amp status 0
dup status 0
second status 0
fd3 status 0
heredoc status 0
pipe-amp status 0
read sink status 1 []

== stderr 94
bash: line 21: 3: Bad file descriptor
bash: line 47: read: 0: read error: Bad file descriptor

== merged 414
b
b
b
loop ok
rw read status 1 []
read status 1 []
fd 10
reuse 10
bash: line 21: 3: Bad file descriptor
closed status 1
ok after close
function done
subshell done
pipeline done
sub-out
job done
noclobber status 0
clobber status 0
printf status 0
amp status 0
dup status 0
second status 0
fd3 status 0
heredoc status 0
pipe-amp status 0
bash: line 47: read: 0: read error: Bad file descriptor
read sink status 1 []

== status 0
