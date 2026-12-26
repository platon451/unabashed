# Prefix and suffix removal where one fixed-width or single-star pattern decides the span.
# Covers lengths past the end, empty and unset values, brackets, escapes, extglob and arrays.
show() { printf '[%s]' "$@"; echo; }
t=abcdef
show "${t%?????}" "${t#??}" "${t%%??}" "${t##????}"
show "${t%abcdefgh}" "${t#abcdefgh}" "${t%abcdef}" "${t#abcdef}"
e=
show "${e%?}" "${e#?}" "${e%*}" "${e##*x}"
u=
unset u
echo "${u%?}:${e%?}:${u+y}:${e+y}:${u-d}:${e-d}"
show "${t%*.c}" "${t##a*}" "${t%%*f}" "${t#*/}"
f=main.c
show "${f%*.c}" "${f%.c}" "${f%%.*}" "${f#*.}" "${f##*.}"
show "${t#a*c}" "${t%c*f}" "${t%*b*}" "${t##*b*e}"
show "${t%[d-f]}" "${t%[!x]}" "${t#[[:alpha:]]}" "${t%?[[:digit:]]}"
n=a1b2
show "${n%[[:digit:]]}" "${n%%[[:digit:]]?}" "${n#[!a]}"
s='a*b?c'
show "${s%\?c}" "${s#\a}" "${s%"*"}" "${s#"a*"}"
shopt -s extglob
show "${t%@(ef|de)}" "${t%?(f)}" "${t#@(ab)}" "${t%+(f)}"
shopt -u extglob
shopt -s nocasematch nocaseglob
show "${t%F}" "${t#A}" "${t%%?}"
shopt -u nocasematch nocaseglob
a=(abc def)
show "${a[@]%?}" "${a[@]#*b}"
set -- xyz hello
show "${@#?}" "${@%%l*}"
show "${t/??/r}" "${t//?/-}" "${t/%??/!}"
b=$'\xff\xfe'
show "${b%?}" "${b#?}"
q='a\b\'
show "${q%*'\'}" "${q#*'\'}" "${q%'\'}" "${q#'\'}"
LC_ALL=C.UTF-8
m='aéb€c'
show "${m%€c}" "${m#aé}" "${m%?€c}" "${m%%???}" "${m%?*}" "${m##??b}" "${m%?????}"
LC_ALL=C
