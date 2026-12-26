# The small programs configure scripts and agents run most: a file from
# a here-document, then cat, basename, dirname, head, wc, mkdir, touch
# and rm. In a directory of its own under TMPDIR.
d=${TMPDIR:-/tmp}/ub-b17-$$
mkdir "$d" || exit 1
cd "$d" || exit 1
for ((i=0; i<20; i++)); do
    cat >conf.c <<EOF
#define TRY $i
int main(void) { return 0; }
EOF
    x=$(cat conf.c)
    n=$(wc -l <conf.c)
    h=$(head -n 1 conf.c)
    b=$(basename usr/lib/libfoo-$i.so .so)
    p=$(dirname usr/lib/libfoo-$i.so)
    mkdir -p sub/dir && touch sub/dir/stamp
    rm -f conf.c conf.o sub/dir/stamp
    [ ! -e conf.c ] && echo "${#x}" $n "$h" "$b" "$p"
done
cd / && rm -rf "$d"
