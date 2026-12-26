# What tests say of files, the same whether Windows is asked by name
# (GetFileInformationByName, 11 24H2) or by opening them (the XP run)
mkdir dir; echo text >file; : >empty; echo ro >ro; chmod a-w ro
printf '#!/bin/sh\n' >script; cp "$U" prog.exe; cp "$U" plain
cmd //c 'mklink /J jun dir' >/dev/null; echo in >dir/in
cmd //c 'mklink /H hard file' >/dev/null
cmd //c 'mklink /J gone nodir' >/dev/null
t() { r=; for o in e f d s r w x h p c; do [ -$o "$1" ] && r=$r$o; done; echo "$1: $r"; }
for f in dir dir/ file file/ file/x empty ro script prog.exe plain jun jun/ jun/in \
         hard gone gone/x none none/x nul ./dir/../file C:/ c:/windows Q:/x; do t "$f"; done
[ file -ef hard ] && echo same; [ file -ef empty ] || echo other
[ dir -ef jun ] && echo same; [ dir/in -ef jun/in ] && echo same
touch -d '2020-01-01 00:00' file; [ empty -nt file ] && echo newer; [ hard -ot empty ] && echo older
cd jun && echo in && cd ..; cd gone 2>/dev/null || echo no; cd file 2>/dev/null || echo no
command -v prog none ./prog ./script
echo *; echo d*/ j*/ e*/
