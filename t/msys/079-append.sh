# What MSYS2 programs write to a file opened to append goes to its end,
# also where descriptors share the file and with other writers between
echo one >f
tr a-z A-Z <f >>out; echo "status $?"
tr a-z A-Z <f >>out; echo "status $?"
{ tr o 0 <f; echo two; tr n N <f; echo three; } >>out
sed p f nosuch >>out 2>&1; echo "status $?"
exec 3>>out
tr e E <f >&3; echo four >&3; tr e E <f >&3
exec 3>&-
sort -r out >>out
tr x y <f >>new; echo "status $?"
od -c new
cat out
