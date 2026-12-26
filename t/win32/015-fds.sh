# Descriptors above 2 on real processes (M5a step 8): passed in the
# CRT's lpReserved2 blob to MSVCRT programs and to our own shell;
# inherited from busybox (a real CRT parent); procsubs read and written
# as named pipes from the msys persona (WORKDIR/bin/unabashed.exe) and the
# native one (a copy as sh.exe). Pipe names are normalized to @P, the
# test directory to @D.
D=$(pwd -W)
norm() {
    local l
    while IFS= read -r l; do
        l=${l//"${D//\//\\}"/@D}
        l=${l//"$D"/@D}
        case $l in  # a test directory with blanks quotes argv[0]
        'cmdline = <"@D\'*) l=${l/'<"@D\'/'<@D\'}; l=${l/'.exe" '/'.exe '} ;;
        esac
        printf '%s\n' "$l"
    done | "$BB" sed 's/unabashed-[0-9]*-[0-9a-f]*\.dll/@P/g'
}
cp "$BIN/argv.exe" .
cp "$U" sh.exe

echo "== to our own shell"
"$U" -c 'echo "u64 $#" >&3' 3>f1
"$U" -c '"$1" -c "echo nested >&5"' sh "$U" 5>>f1
"$U" -c 'echo pipe >&3' 3>&1 | cat
"$U" -c '[ -e /dev/fd/7 ] && echo has7; [ -e /dev/fd/8 ] || echo no8' 7</dev/null
"$U" -c 'exec 3>&-; echo closed >&3' 3>&1 2>&1 | norm
"$U" -c 'read -r x <&4; echo "read $x"' 4<f1
cat f1

echo "== to CRT programs"
ARGV_FD=3 ./argv 3>f2 | "$BB" grep '^fd'
"$U" -c 'ARGV_FD=4 ./argv 4>>f2' | "$BB" grep '^fd'
ARGV_FD=63 ./argv 63>>f2 | "$BB" grep '^fd'
ARGV_FD=1 ./argv 5>/dev/null | "$BB" grep '^fd'
ARGV_FD=5 ./argv | "$BB" grep '^fd'
"$BB" od -c f2 | "$BB" sed 's/  */ /g'
"$BB" sh -c 'echo "bb $0" >&3' fd3 3>f3
cat f3

echo "== from a CRT parent"
"$BB" sh -c 'exec 4>f4; "$1" -c "echo via-bb >&4"' sh "$U"
cat f4

echo "== procsubs to native programs"
"$BB" cat <(echo one) <(printf 'two\n')
"$BB" paste <(printf 'a\nb\n') <(printf 'c\nd\n')
# busybox diff stats both paths first, and busybox's stat reads a
# file's head unless its name ends in .dll, as the bridges' names do
TMP=$(pwd -W) "$BB" diff <(printf 'a\n') <(printf 'b\n') 2>&1 | norm
echo "diff status ${PIPESTATUS[0]}"
"$BB" cat <(for i in 1 2 3; do echo "loop $i"; done)
"$BB" wc -l <("$BB" seq 100000) | norm
"$BB" cat - <(echo second) <<<first
./argv --in=<(true) <(true) <(true) | norm
./argv never <(echo unread) >/dev/null
echo "unopened status $?"
echo tee | "$BB" tee >(cat >t1) >(read -r x; echo "shell got $x" >t2) >/dev/null
wait
cat t1 t2
./sh.exe -c '"$BB" cat <(echo native) && "$BB" tee >(cat) <<<native-tee >/dev/null; wait'
"$U" -c '"$BB" cat <(echo nested)'
./sh.exe -c 'read -r x <"$1"; echo "self $x"' sh <(echo direct)
"$BB" cat <(exit 3)
echo "empty status $?"
