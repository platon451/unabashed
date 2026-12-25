# [[ == ]] and case with literal text, quoted or not, between stars
m() { local r=; [[ $1 == *$2* ]] && r+=1; [[ $1 == *"$2"* ]] && r+=2; [[ $1 == "$2"* ]] && r+=3
    [[ $1 == *"$2" ]] && r+=4; [[ $1 == "$2" ]] && r+=5
    case $1 in *"$2"*) r+=6;; esac; case $1 in *$2*) r+=7;; esac; echo "${r:-none}"; }
m 'one two three' ' '; m 'one two' two; m 'one two' one; m abc abc; m abc abcd; m abc ''; m '' ''; m '' a
m 'a*b' '*'; m ab '*'; m 'a?b' '?'; m ab '?'; m 'a[b]' '[b]'; m ab '[b]'; m 'a(b)' '(b)'
m 'a\b' '\'; m 'a\' '\'; m 'x\' 'x\'; m ab 'a\'; m 'a/.b' /.; m $'a\nb' $'\n'
m 'aab' ab; m 'aaab' aab; m 'x@(a|b)y' '@(a|b)'; m xay '@(a|b)'
[[ 'a*' == *\* ]] && echo 1; [[ a == *\* ]] || echo 2; [[ 'a*b' == *\** ]] && echo 3; [[ ab == ** ]] && echo 4
[[ '\' == *\\ ]] && echo 5; [[ 'a\b' == *\\* ]] && echo 6; [[ abc == a*c* ]] && echo 7; [[ abc == *b*d* ]] || echo 8
shopt -s nocasematch; m 'One Two' two; m ABC b
