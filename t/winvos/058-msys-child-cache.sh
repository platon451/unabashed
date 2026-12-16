# personality: msys
# Native child environment conversion must follow temporary assignments,
# rollback and edits to files used for .exe completion. hash -p supplies
# the path for _ even when the command name is absent from PATH.
export ARGV_SHOW='FOO SHELL _' FOO=/c/one SHELL=/c/probe
hash -p /c/w64/bin/argv show
{
    show
    show
    > /c/probe.exe
    command show
    FOO=/c/temp show
    ( export FOO=/c/inner; show )
    show
    export FOO=/c/next
    show
} >log
grep -E '^(FOO|SHELL|_)=' log
