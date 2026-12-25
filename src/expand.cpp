// Word expansion
//
// Expansion works on the parser's word text, as bash does. One pass
// handles tilde, parameter, command and arithmetic expansion and quote
// removal, building each field as bytes plus a parallel flag per byte:
// XF_QUOTED bytes are not special to splitting or globbing, and
// XF_SPLIT bytes came from an unquoted expansion so IFS may split them.
// Field splitting and pathname expansion then work from the flags.
//
// This is free and unencumbered software released into the public domain.

// XF_NULL marks a placeholder byte for a quoted null ("" or '') in a
// word that will be split, so that it survives as an empty field next
// to a delimiter, as in ""$v. It is removed after splitting.
// XF_KEEP bytes are never split: unquoted $* or $@ elements expanded
// while IFS was null. XF_UNSET bytes were expanded while IFS was unset.
enum : u8 {
    XF_QUOTED = 1<<0, XF_SPLIT = 1<<1, XF_NULL = 1<<2, XF_KEEP = 1<<3,
    XF_UNSET  = 1<<4,
};

enum : i32 {  // expansion contexts
    XC_DQUOTE  = 1<<0,  // inside double quotes
    XC_HEREDOC = 1<<1,  // here-document body: quotes are literal
    XC_PARAM   = 1<<2,  // the word inside ${...}
    XC_ASSIGN  = 1<<3,  // assignment value: tildes after = and :
    XC_ARITH   = 1<<4,  // $((...)) text: double quotes are removed
    XC_PATTERN = 1<<5,  // a pattern: backslash-quote the result
    XC_ASSIGNW = 1<<6,  // looks like an assignment: XC_ASSIGN after =
    XC_NOPSUB  = 1<<7,  // <(...) and >(...) are plain text
    XC_SUBQ    = 1<<8,  // array subscripts expand once, quoted (as in arithmetic)
    XC_PROMPT  = 1<<9,  // prompt string: as in double quotes, but " is literal
    XC_LITANSI = 1<<10, // a pattern within a quoted operator word: $'...'
                        // is literal, as bash in a here-document
    XC_KEEPDS  = 1<<11, // with XC_PROMPT: \$ stays \$, as busybox's PSSYNTAX
    XC_CONDQ   = 1<<12, // a [[ ]] arithmetic or -v operand, or a quoted
                        // part of arithmetic text bash expands: a double
                        // quoted part is a word of its own, its \" left
                        // as quoting, as bash's Q_ARITH
};

enum : i32 {  // expandwords flags
    XW_NOSPLIT = 1<<0,
    XW_NOGLOB  = 1<<1,
    XW_NOBRACE = 1<<2,
    XW_ASSIGN  = 1<<3,
    XW_SUBQ    = 1<<4,  // subscripts expand once, quoted (unset name[sub])
};

struct XField {
    Str data;
    Str flags;
    b32 quoted;  // had quotes: kept even when empty
};

struct X {
    Shell        *sh;
    Arena        *a;
    Buf           data;
    Buf           flags;
    b32           quoted;
    b32           atempty;  // "$@" with no parameters in this word
    Slice<XField> done;
    b32           nosplit;  // $@ and $* join instead of breaking fields
    b32           nullmark; // mark quoted nulls with XF_NULL bytes
    b32           splitspace;  // unquoted $* with IFS unset: see putlist
    Str           text;     // the text being expanded, for bad substitutions
    b32           textdq;   // text is a double-quoted part
    Str           dqword;   // and the text it is a part of
};

// The runner side: defined with the executor.
static Str  runcapture(Shell *, Arena *, Str src, b32 backquote);
static Str  procsubst(Shell *, Arena *, Str body, b32 output);
static void expansionerror(Shell *, Arena, Str msg, b32 internal = 0);
static void reportederror(Shell *, Arena, Str msg, b32 posixends = 0);
static void fatalerror(Shell *, Arena, Str msg);
static Arith evalarith(Shell *, Arena *, Str);
static Slice<Str> expandwords(Shell *, Arena *, Word *, i32 flags, Slice<Str> = {});
static Arith evalinteger(Shell *, Arena *, Str);
static Arith arithraw(Shell *, Arena *, Str);
static void checkstack(Shell *);

static X *newx(Shell *sh, Arena *a, iz cap = 64)
{
    X *x = alloc<X>(a);
    x->sh    = sh;
    x->a     = a;
    x->data  = Buf(a, cap);
    x->flags = Buf(a, cap);
    return x;
}

struct ByteStops {
    u8 stop[256] = {};

    constexpr ByteStops(char const *chars)
    {
        for (; *chars; chars++) stop[(u8)*chars] = 1;
        stop[0] = 1;
    }
};

// Does the word expand to itself, one field, under any flags? None of
// its bytes starts an expansion, quotes, a tilde, a brace expansion, a
// pattern (extglob too) or a procsub, and none is a CR, which native
// mode's splitting treats specially. Literal text is never split.
static b32 literalword(Str s)
{
    for (iz i = 0; i < s.len; i++) {
        switch (s[i]) {
        case '$': case '`': case '\'': case '"': case '\\': case '~':
        case '*': case '?': case '[': case '{': case '}': case '(':
        case ')': case '\r':
            return 0;
        }
    }
    return 1;
}

static void xput(X *x, Str s, u8 flag)
{
    print(&x->data, s);
    reserve(&x->flags, s.len);
    __builtin_memset(x->flags.data+x->flags.len, flag, (uz)s.len);
    x->flags.len += s.len;
}

static void xputc(X *x, u8 c, u8 flag)
{
    putbyte(&x->data, c);
    putbyte(&x->flags, flag);
}

// End the current field (for "$@") and start another.
// A quoted null: marked when the word will be split.
static void xnull(X *x)
{
    x->quoted = 1;
    if (x->nullmark) {
        xputc(x, 0, XF_QUOTED|XF_NULL);
    }
}

static void xbreak(X *x)
{
    XField f = {};
    f.data   = clone(x->a, finish(&x->data));
    f.flags  = clone(x->a, finish(&x->flags));
    f.quoted = x->quoted;
    x->done  = push(x->a, x->done, f);
    x->data.len  = 0;
    x->flags.len = 0;
    x->quoted    = 0;
}

static XField xfinish(X *x)
{
    XField f = {};
    f.data   = finish(&x->data);
    f.flags  = finish(&x->flags);
    f.quoted = x->quoted;
    return f;
}


// Scanning helpers

static void reportmessages(Shell *, Lexer *, Str iname = {});

// A command substitution's text that does not parse, found as it is
// expanded (one that does not end, or bash's printed text that does
// not parse again): reported as bash's parse of it reports it, not
// interactive, as the command substitution's, numbered on from the
// current line; the command is then abandoned. In a prompt, the error
// is only reported, and the substitution comes to nothing.
static void comsuberror(Shell *sh, Lexer *L, b32 fatal)
{
    for (Message *m = L->msgs; m; m = m->next) {
        m->line += sh->line;
    }
    L->lineno += sh->line;  // where set -e's exit leaves LINENO
    flushbout(sh);
    reportmessages(sh, L, "command substitution");
    if (!fatal) return;
    if (L->nestfail && !sh->interactive) {
        // One nested in it failed in bash's parse_comsub, which ends a
        // non-interactive shell, with the syntax error's status: 2, or
        // 257 within eval or source (1 as an exit status); 127 from -c,
        // as its other fatal errors
        sh->status = sh->evaldepth || sh->sourcedepth ? 1 : 2;
        escape(sh, ESC_FATAL);
    }
    sh->status = 1;
    escape(sh, ESC_DISCARD);
}

// Index just past a ${...} or $(...) starting at s[i] (the $).
// An unterminated $( whose scan left no message (comsuberror): in a
// here-document, the command is abandoned. The line counts on through
// the rest of the text.
// Elsewhere (a $( in a quoted ${...} word, for instance), the parse of
// its text hits the end in a quote, or one line further on, at the
// missing parenthesis. In a prompt, the error is only reported, and
// the substitution comes to nothing.
static void comsubeof(Shell *sh, Arena scratch, Str rest, b32 hd = 1,
                      b32 fatal = 1)
{
    i32 line = sh->line + 1;
    for (iz i = 0; i < rest.len; i++) line += rest[i]=='\n';
    u8 quote = 0;
    for (iz i = 2; !hd && i < rest.len; i++) {
        u8 c = rest[i];
        if (quote == '\'') {
            quote = c=='\'' ? 0 : quote;
        } else if (c == '\\') {
            i++;
        } else if (quote) {
            quote = c=='"' ? 0 : quote;
        } else if (c=='\'' || c=='"') {
            quote = c;
        }
    }
    line += !hd && !quote;
    flushbout(sh);
    Buf b(&scratch, 128);
    print(&b, errname(sh));
    print(&b, ": command substitution: line ");
    print(&b, (i64)line);
    print(&b, ": unexpected EOF while looking for matching `");
    putbyte(&b, quote ? quote : ')');
    print(&b, "'\n");
    fdwrite(sh, 2, finish(&b));
    if (!fatal) return;
    sh->status = 1;
    escape(sh, ESC_DISCARD);
}

// Index just past the ${...} at s[i] if it holds nothing that quotes,
// escapes or nests, as most do: then it ends at the first }, where
// lexing it would end too. Otherwise -1.
static iz skipplainbrace(Str s, iz i)
{
    if (i+2>=s.len || s[i+1]!='{' || funsubchar(s[i+2])) return -1;
    for (iz j = i+2; j < s.len; j++) {
        u8 c = s[j];
        if (c == '}') return j + 1;
        if (c<' ' || c=='\\' || c=='\'' || c=='"' || c=='`' || c=='$' ||
                c=='<' || c=='>') {
            return -1;
        }
    }
    return -1;
}

static iz skipdollar(Shell *sh, Arena *a, Str s, iz i, b32 dquote = 0, b32 *ended = 0,
                     Lexer **failed = 0, b32 *deep = 0)
{
    iz plain = skipplainbrace(s, i);
    if (plain >= 0) {
        if (ended) *ended = 1;
        return plain;
    }
    if (i+2<s.len && s[i+1]=='(' && s[i+2]=='(') {
        // $((...)): the matching )) at depth zero
        i32 depth = 0;
        for (iz j = i+1; j < s.len; j++) {
            u8 c = s[j];
            if (c == '\\') {
                j++;
            } else if (c == '\'') {
                for (j++; j<s.len && s[j]!='\''; j++) {}
            } else if (c == '"') {
                for (j++; j<s.len && s[j]!='"'; j++) {
                    if (s[j] == '\\') j++;
                }
            } else if (c == '(') {
                depth++;
            } else if (c == ')') {
                if (!--depth) return j + 1;
            }
        }
        if (ended) *ended = 0;
        return s.len;
    }
    // The scan parses the text only to find its end, which is the same
    // for the same text each time a loop comes by
    Sched *sc    = sh->sched;
    Str    rest  = cuthead(s, i);
    u32    flags = 1 | !!dquote<<1 | !!sh->shopt[S_EXTGLOB]<<2 | !!sh->opt[O_POSIX]<<3 |
                   !!sh->shopt[S_EXTQUOTE]<<4;
    for (iz k = 0; k < countof(sc->scans); k++) {
        ScanMemo *m = sc->scans + k;
        if (m->flags==flags && startswith(rest, {m->text, m->len})) {
            if (ended) *ended = 1;
            return i + m->len;
        }
    }

    Lexer *L = newlexer(a, {});
    L->extglob = sh->shopt[S_EXTGLOB];
    L->posix   = sh->opt[O_POSIX];
    L->extquote = sh->shopt[S_EXTQUOTE];
    // The scan parses nested substitutions by recursion, within the
    // shell's own stack limit. Nested deeper, the substitution counts
    // as unterminated (where bash crashes on $( and reports ${ as a
    // bad substitution). *deep tells it from text that is unclosed.
    L->stacktop = sh->stacktop;
    L->stackmax = sh->stackmax;
    if (jmpset(L->jmp)) {  // only an overflow fails the scan's parse
        if (ended) *ended = 0;
        if (deep)  *deep  = 1;
        return s.len;
    }
    b32 found = 0;
    iz  e     = skipexpansion(L, s, i, dquote, &found, failed);
    if (ended) *ended = found;
    Str text = {s.data+i, e-i};
    if (found && text.len<=(iz)sizeof(sc->scans[0].text) && find(text, "<<")<0) {
        // A here-document's body can follow the end: not remembered
        ScanMemo *m = sc->scans + sc->scannext++%countof(sc->scans);
        m->len   = (i32)text.len;
        m->flags = flags;
        copybytes(m->text, text.data, text.len);
    }
    return e;
}

// Is the $((...)) from s[i] to s[e] arithmetic? Otherwise it is a
// command substitution starting with a subshell, as in $((a) 2>&1),
// where the parentheses inside do not balance before the final )).
static b32 isarith(Str s, iz i, iz e)
{
    if (i+4>=e || s[i+2]!='(' || s[e-1]!=')' || s[e-2]!=')') return 0;
    i32 depth = 0;
    for (iz j = i+3; j < e-2; j++) {
        u8 c = s[j];
        if (c == '\\') {
            j++;
        } else if (c == '\'') {
            for (j++; j<e-2 && s[j]!='\''; j++) {}
        } else if (c == '"') {
            for (j++; j<e-2 && s[j]!='"'; j++) {
                if (s[j] == '\\') j++;
            }
        } else if (c == '(') {
            depth++;
        } else if (c==')' && --depth<0) {
            return 0;
        }
    }
    return 1;
}

// Index just past the closing backquote for one at s[i], or -1.
static iz skipbackquote(Str s, iz i)
{
    for (iz j = i+1; j < s.len; j++) {
        if (s[j] == '\\') {
            j++;
        } else if (s[j] == '`') {
            return j + 1;
        }
    }
    return -1;
}

// The body of a backquoted command: backslash removed before $ ` and
// \, and also before " inside double quotes.
static Str backquotebody(Arena *a, Str s, b32 dquote)
{
    Buf b(a, s.len);
    for (iz i = 0; i < s.len; i++) {
        if (s[i]=='\\' && i+1<s.len) {
            u8 n = s[i+1];
            if (n=='$' || n=='`' || n=='\\' || (dquote && n=='"')) {
                i++;
            }
        }
        putbyte(&b, s[i]);
    }
    return finish(&b);
}


// Parameters

// IFS's value, allocated in a only through a nameref to a dynamic
// variable.
static Str ifsvalue(Shell *sh, Arena *a, b32 *set)
{
    // Unset leaves a variable's entry in place, so IFS's is looked up
    // once per table
    Var   *e = sh->ifs ? sh->ifs : (sh->ifs = findvar(sh, "IFS"));
    Value *v = e ? e->top : 0;
    Got    g = v && (v->attrs&V_NAMEREF) ? getplain(sh, a, "IFS")
             :                             getvalue(sh, a, v);
    *set = g.set;
    return g.set ? g.value : Str(" \t\n");
}

static Str joinparams(Arena *a, Args args, Str sep)
{
    Buf b(a, 64);
    for (iz i = 0; i < args.n; i++) {
        if (i) print(&b, sep);
        print(&b, args.v[i]);
    }
    return finish(&b);
}

// The separator for "$*": the first character of IFS.
static Str starsep(Shell *sh, Arena *a)
{
    b32 set;
    Str ifs = ifsvalue(sh, a, &set);
    if (!set) return " ";
    if (!ifs.len) return "";
    iz  i = 0;
    if (sh->utf8) {
        utf8decode(ifs, &i);
    } else {
        i = 1;
    }
    return takehead(ifs, i);
}

static Str flagstring(Arena *a, Shell *sh)
{
    Buf b(a, 16);
    // bash orders $- by its flag table, then c and s
    static u8 order[] = "abefhikmnprtuvxBCEHPT";
    for (iz k = 0; order[k]; k++) {
        if (order[k]=='r' && sh->restricted) putbyte(&b, 'r');
        if (order[k]=='i' && sh->interactive) putbyte(&b, 'i');
        for (i32 i = 0; i < O_COUNT; i++) {
            if (setoptions[i].letter==order[k] && sh->opt[i]) {
                putbyte(&b, order[k]);
            }
        }
    }
    if (sh->cflag) putbyte(&b, 'c');
    if (sh->sflag) putbyte(&b, 's');
    return finish(&b);
}

struct Param {
    Str  value;
    b32  set;
    b32  list;      // $@, $*, ${a[@]}, ${a[*]}: a list of values
    b32  star;      // * rather than @
    b32  array;     // the list is an array's elements
    b32  bad;       // a bad subscript, already reported
    Str *lv;        // the list
    i64 *li;        // array: element indices (positions if associative)
    iz   ln;
};

static Param getelems(X *, Str name, Str sub, b32 length = 0);

static Param getparam(X *x, Str name)
{
    Shell *sh = x->sh;
    Param  r  = {};
    if (name.len == 1) {
        switch (name[0]) {
        case '*': r.star = 1;  // fallthrough
        case '@':
            r.list = 1;
            r.set  = sh->args.n>0;
            r.lv   = sh->args.v;
            r.ln   = sh->args.n;
            return r;
        case '#': r.value = fmti64(x->a, sh->args.n); r.set = 1; return r;
        case '?': r.value = fmti64(x->a, sh->status); r.set = 1; return r;
        case '$': r.value = fmti64(x->a, sh->pid); r.set = 1; return r;
        case '!':
            if (sh->lastbg) {
                r.value = fmti64(x->a, sh->lastbg);
                r.set   = 1;
            }
            return r;
        case '-': r.value = flagstring(x->a, sh); r.set = 1; return r;
        case '0': r.value = dollar0(sh); r.set = 1; return r;
        }
    }
    if (digit(name[0])) {
        i64 n = 0;
        for (iz i = 0; i < name.len && n < 1<<30; i++) {
            n = n*10 + (name[i] - '0');
        }
        if (n>=1 && n<=sh->args.n) {
            r.value = sh->args.v[n-1];
            r.set   = 1;
        }
        return r;
    }
    Value *v = rawlookup(sh, name);
    if (v && (v->attrs & V_NAMEREF)) {
        // A nameref to arr[@] expands like "${arr[@]}" (but see
        // joinedref for braces)
        Ref ref = resolveref(sh, name);
        if (ref.hassub) return getelems(x, ref.name, ref.sub);
        v = !ref.name.data ? 0
          : ref.global     ? globalvalue(sh, ref.name)
          :                  rawlookup(sh, ref.name);
    }
    Got g = getvalue(sh, x->a, v);
    r.value = g.value;
    r.set   = g.set;
    return r;
}

// In braces a nameref to arr[@] or arr[*] is no list: bash finds no
// variable of that name and expands the reference for one word, the
// elements joined as ${arr[@]} joins them (by the first character of
// IFS, else a space, and by a space where nothing splits), or arr[*]
// quoted as "$*"; unset if there are none.
static Param joinedref(X *x, Param p, i32 ctx)
{
    b32 dq  = ctx & (XC_DQUOTE|XC_HEREDOC);
    Str sep = starsep(x->sh, x->a);
    if (!p.star || !(dq || x->nosplit)) {
        if (x->nosplit || !sep.len) sep = " ";
    }
    Param r = {};
    r.value = joinparams(x->a, Args{p.lv, p.ln}, sep);
    r.set   = p.ln > 0;
    return r;
}

// Is name a nameref to an array reference, arr[sub]? Then bash finds
// no variable for ${name@a} or ${name@A}.
static b32 refsarray(Shell *sh, Str name)
{
    Value *v = identstart(name[0]) ? rawlookup(sh, name) : 0;
    return v && (v->attrs & V_NAMEREF) && resolveref(sh, name, 0, 1).hassub;
}

static void unbound(X *x, Str name)
{
    Shell *sh = x->sh;
    Arena  a  = *x->a;
    Str msg = concat(&a, name, ": unbound variable");
    fatalerror(sh, a, msg);
}

// Append a parameter's value: split-able when unquoted.
static void putvalue(X *x, Str v, i32 ctx)
{
    u8 flag = XF_QUOTED;
    if (!(ctx & (XC_DQUOTE|XC_HEREDOC))) {
        b32 set;
        ifsvalue(x->sh, x->a, &set);
        flag = set ? XF_SPLIT : XF_SPLIT|XF_UNSET;
    }
    xput(x, v, flag);
}

// Append $@ or $*, or a list of values derived from them.
static void putlist(X *x, Str *v, iz n, b32 star, i32 ctx)
{
    Shell *sh = x->sh;
    b32 dq = ctx & (XC_DQUOTE|XC_HEREDOC);
    if (dq && star) {
        Args a = {v, n};
        xput(x, joinparams(x->a, a, starsep(sh, x->a)), XF_QUOTED);
        return;
    }
    if (x->nosplit) {
        Args a = {v, n};
        Str  sep = star ? starsep(sh, x->a) : Str(" ");
        xput(x, joinparams(x->a, a, sep), dq ? XF_QUOTED : XF_SPLIT);
        return;
    }
    if (!dq && !star && n && (ctx & XC_PARAM)) {
        // As bash (POSIX interp 888): an unquoted $@ in an operator's
        // word, IFS set and not starting with a space, is the
        // parameters joined by spaces as if quoted, so not split
        b32 set;
        Str ifs = ifsvalue(sh, x->a, &set);
        if (set && ifs.len && ifs[0]!=' ') {
            Args a = {v, n};
            xput(x, joinparams(x->a, a, " "), XF_QUOTED);
            x->quoted = 1;
            return;
        }
    }
    if (dq && !n) {
        // "$@" vanishes, though not inside an operator's word
        x->atempty = !(ctx & XC_PARAM);
        return;
    }
    // Unquoted with a non-empty IFS, the parameters are joined by its
    // first character and split again, which keeps empty ones when
    // that character is not whitespace. With a null IFS they are
    // separate fields, never split, and the word splits only on the
    // spaces of what was expanded while IFS was unset, whatever IFS is
    // by then: unset IFS; $v${IFS=}$*.
    b32 set;
    Str ifs = ifsvalue(sh, x->a, &set);
    Str sep = !dq && (!set || ifs.len) ? starsep(sh, x->a) : Str{};
    u8  vflag = dq ? XF_QUOTED : !set ? XF_SPLIT|XF_UNSET
              : !ifs.len ? XF_SPLIT|XF_KEEP : XF_SPLIT;
    x->splitspace |= !dq && set && !ifs.len;
    for (iz i = 0; i < n; i++) {
        if (i && sep.len) {
            xput(x, sep, set ? XF_SPLIT : XF_SPLIT|XF_UNSET);
        } else if (i) {
            xbreak(x);
        }
        xput(x, v[i], vflag);
        if (dq && !v[i].len) {
            xnull(x);
        } else if (dq) {
            x->quoted = 1;
        }
    }
}


// ${...}

static void expandinto(X *x, Str s, i32 ctx);

// Expand an operator's word into one field (no splitting).
static XField expandfield(X *x, Str word, i32 ctx)
{
    X *y = newx(x->sh, x->a);
    y->nosplit = 1;
    expandinto(y, word, ctx);
    return xfinish(y);
}

// Expand an operator's word into a plain string (no splitting).
static Str expandword(X *x, Str word, i32 ctx)
{
    return expandfield(x, word, ctx).data;
}

// Does a pattern word unquoted expand to itself? As literalword, but
// with pattern characters, which stay as they are.
static b32 literalpatword(Str s)
{
    for (iz i = 0; i < s.len; i++) {
        switch (s[i]) {
        case '$': case '`': case '\'': case '"': case '\\': case '~':
        case '{': case '}': case '(': case ')': case '\r':
            return 0;
        }
    }
    return 1;
}

// Expand a pattern: quoted characters are backslash-escaped.
static Str expandpat(X *x, Str word, i32 ctx)
{
    if (literalword(word)) return word;  // nothing quoted to escape
    if (!(ctx & (XC_DQUOTE|XC_HEREDOC)) && literalpatword(word)) return word;
    X *y = newx(x->sh, x->a);
    y->nosplit = 1;
    expandinto(y, word, ctx | XC_PATTERN);
    XField f = xfinish(y);
    Buf b(x->a, f.data.len*2);
    for (iz i = 0; i < f.data.len; i++) {
        u8 c = f.data[i];
        if (f.flags[i] & XF_QUOTED) {
            if (c=='*' || c=='?' || c=='[' || c==']' || c=='\\' || c=='(' ||
                    c==')' || c=='|' || c=='+' || c=='@' || c=='!' || c=='^' ||
                    c=='-') {
                putbyte(&b, '\\');
            }
        }
        putbyte(&b, c);
    }
    return finish(&b);
}

static i32 patflags(Shell *sh)
{
    i32 f = 0;
    if (sh->shopt[S_EXTGLOB]) f |= PM_EXTGLOB;
    if (sh->utf8) f |= PM_UTF8;
    return f;
}

static Str dqextract(Shell *, Arena *, Str);

// Like bash, report the whole text being expanded at this level: the
// word, a double-quoted part (as it was extracted, its \" unescaped), or
// an operator's word. An unknown transform of a value is fatal, as an
// unset ${x?} is.
static void badsubst(X *x, Str whole, b32 fatal = 0)
{
    Arena a = *x->a;
    Str   s = x->text.data ? x->text : concat3(&a, "${", whole, "}");
    if (x->text.data && x->textdq) s = dqextract(x->sh, &a, s);
    Str msg = concat(&a, s, ": bad substitution");
    if (fatal) fatalerror(x->sh, a, msg);
    x->sh->status = 1;
    reportederror(x->sh, a, msg, 1);
}

// Index of the first unquoted c in s at the outer level, or -1. For
// the colon of ${x:off:len} (arith), skip parentheses and let each ?
// claim the next colon.
static iz findunquoted(Str s, u8 c, b32 arith = 0)
{
    i32 parens  = 0;
    i32 pending = 0;
    for (iz i = 0; i < s.len; i++) {
        u8 b = s[i];
        if (arith && b=='(') {
            parens++;
        } else if (arith && b==')') {
            parens -= parens > 0;
        } else if (arith && parens) {
            // inside parentheses
        } else if (arith && b=='?') {
            pending++;
        } else if (arith && b==':' && pending) {
            pending--;
        } else if (b == '\\') {
            i++;
        } else if (b == '\'') {
            for (i++; i<s.len && s[i]!='\''; i++) {}
        } else if (b == '"') {
            for (i++; i<s.len && s[i]!='"'; i++) {
                if (s[i] == '\\') i++;
            }
        } else if (b=='$' && i+1<s.len && (s[i+1]=='{' || s[i+1]=='(')) {
            i32 depth = 0;
            u8  open  = s[i+1];
            u8  close = open=='{' ? '}' : ')';
            for (i++; i < s.len; i++) {
                if (s[i] == '\\') { i++; continue; }
                if (s[i] == open) depth++;
                if (s[i]==close && !--depth) break;
            }
        } else if (b == '`') {
            for (i++; i<s.len && s[i]!='`'; i++) {
                if (s[i] == '\\') i++;
            }
        } else if (b == c) {
            return i;
        }
    }
    return -1;
}

// ^ uppercases, , lowercases, and ~ toggles; doubled, every character
// (in UTF-8 a whole character, as towupper and towlower map it). With a
// pattern, only the characters it matches change.
static Str casemod(Arena *a, Str v, Str op, Str pat, i32 pflags, b32 utf8)
{
    i32 mode = op[0]=='^' ? CM_UPPER : op[0]==',' ? CM_LOWER : CM_TOGGLE;
    b32 all  = op.len == 2;
    Buf b(a, v.len + 8);
    iz  i = 0;
    while (i < v.len) {
        iz  beg = i;
        i32 c   = utf8 ? utf8strict(v, &i) : v[i++];
        Str one = span(v.data+beg, v.data+i);
        i32 t   = c<0 || (!utf8 && c>=0x80) ? c : casecp(c, mode);
        if (t!=c && (!pat.len || patmatch(pat, one, pflags, *a))) {
            u8 enc[4];
            print(&b, Str{enc, utf8 ? utf8encode(enc, t) : (enc[0] = (u8)t, 1)});
        } else {
            print(&b, one);
        }
        if (!all) break;
    }
    print(&b, cuthead(v, i));
    return finish(&b);
}

// Single-quote a string for reuse as input, as ${x@Q} does.
static Str quoteforreuse(Arena *a, Str s)
{
    b32 plain = 1;
    for (iz i = 0; i < s.len; i++) {
        if (s[i]<0x20 || s[i]>0x7e) plain = 0;
    }
    if (!plain) {
        return ansicquote(a, s);
    }
    return singlequote(a, s);
}

static b32 transformop(u8 c)
{
    switch (c) {
    case 'Q': case 'E': case 'P': case 'A': case 'K': case 'a': case 'k':
    case 'U': case 'u': case 'L':
        return 1;
    }
    return 0;
}

static Str basename(Str path)
{
    iz i = path.len;
    while (i>0 && path[i-1]!='/') i--;
    return cuthead(path, i);
}

// How much of path is HOME, which a prompt or a job's directory shows
// as ~: all of home up to a slash, ignoring case in the Windows modes
// (msys2.md, pitfall 9), or -1 if not there.
static iz homeprefix(Shell *sh, Str path, Str home)
{
    if (!home.len || path.len<home.len) return -1;
    Str head = takehead(path, home.len);
    b32 same = sh->pathmode==PM_POSIX ? head==home : equalfold(head, home);
    if (!same || (path.len>home.len && path[home.len]!='/')) return -1;
    return home.len;
}

// Prompt text from outside the prompt (names, directories): control
// characters made visible as ^X, then, when the prompt will be expanded,
// backslash-quoted for double quotes, as bash does.
static void promptput(Buf *b, Str s, b32 vis, b32 quote)
{
    for (iz i = 0; i < s.len; i++) {
        u8 c = s[i];
        if (vis && (c<0x20 || c==0x7f)) {
            putbyte(b, '^');
            c = c==0x7f ? '?' : (u8)(c | 0x40);
        }
        if (quote && (c=='$' || c=='`' || c=='"' || c=='\\')) {
            putbyte(b, '\\');
        }
        putbyte(b, c);
    }
}

static PfZone *shellzone(Shell *, Arena *);  // exec.cpp
static i64     histnumber(Shell *);          // history.cpp

// Is the prompt decoding taken for PS0, PS1 or PS2 (k = 3, 1, 2)? As
// bash compares pointers: ${x@P} outside a prompt passes for any of them
// unset, and in a non-interactive shell for all.
static b32 promptis(Shell *sh, Arena scratch, i32 k)
{
    if (sh->promptkind) return sh->promptkind == k;
    if (!sh->interactive) return 1;
    return !getplain(sh, &scratch, k==3 ? Str("PS0") : k==1 ? Str("PS1") : "PS2").set;
}

// \! in a prompt: the number the next entry gets in PS1 (and in PS2
// without cmdhist), the current one elsewhere.
static i64 prompthistnum(Shell *sh, Arena scratch)
{
    i64 n = histnumber(sh);
    if (n==1 || promptis(sh, scratch, 1)) return n;
    if (promptis(sh, scratch, 2) && !sh->shopt[S_CMDHIST]) return n;
    return n - 1;
}

// Expand a decoded prompt as if in double quotes. As in bash, an
// expansion error, even one that would end the shell, is reported and
// the decoded text kept, and the command goes on (but see fatalerror
// for set -e). Neither $? nor the status of an assignment sees its
// command substitutions, as bash restores both.
static Str promptexpand(X *x, Str r, i32 ctx)
{
    Shell *sh = x->sh;
    Escape e;
    escenter(sh, &e);
    i32 status   = sh->status;
    u32 nsubst   = sh->nsubst;
    if (!jmpset(e.jmp)) {
        Str v = expandword(x, r, ctx);
        escleave(sh, &e);
        sh->status = status;
        sh->nsubst = nsubst;
        return v;
    }
    if (e.why!=ESC_DISCARD && e.why!=ESC_FATAL && e.why!=ESC_ABORT) {
        escleave(sh, &e);
        escape(sh, e.why);
    }
    escresume(sh, &e);
    sh->status    = status;
    sh->nsubst    = nsubst;
    return r;
}

static Str ownuser(Shell *, Arena *);

// Decode the backslash escapes of a prompt string. With expand, what
// they give is quoted for the expansion that follows. With bb, as
// busybox's line editor decodes a prompt after expanding it: \t, \T,
// \@ and \A are all HH:MM, \x takes hex, \b and \f are control
// characters, and an unknown escape is its character; the escapes it
// lacks or mishandles (\v) keep bash's meaning.
static Str promptescapes(X *x, Str s, b32 expand, b32 bb)
{
    Shell *sh = x->sh;
    Arena *a  = x->a;
    b32 editing = sh->opt[O_EMACS] || sh->opt[O_VI];
    Buf b(a, s.len+16);
    PfZone *zone = 0;
    for (iz i = 0; i < s.len; i++) {
        u8 c = s[i];
        if (c=='!' && sh->opt[O_POSIX] && !bb) {
            // the history number, or ! for !!
            if (i+1<s.len && s[i+1]=='!') {
                putbyte(&b, '!');
                i++;
            } else {
                print(&b, prompthistnum(sh, *a));
            }
            continue;
        }
        if (c!='\\' || i+1==s.len) {
            putbyte(&b, c);
            continue;
        }
        c = s[++i];
        if (bb) {
            b32 done = 1;
            switch (c) {
            case 'b': putbyte(&b, '\b'); break;
            case 'f': putbyte(&b, '\f'); break;
            case 't': case 'T': case '@': case 'A': {
                if (!zone) zone = shellzone(sh, a);
                PfTm tm = localtm(os_now(sh->os)/1000000000, zone);
                PfTout t = {};
                fmttime(&t, "%H:%M", &tm);
                print(&b, Str{t.data, t.len});
            } break;
            case 'x': case 'X': {
                i32 v = 0;
                iz  k = i + 1;
                for (; k<s.len && k<i+3; k++) {
                    u8 d = s[k];
                    i32 h = d>='0' && d<='9' ? d-'0'
                          : (d|0x20)>='a' && (d|0x20)<='f' ? (d|0x20)-'a'+10
                          : -1;
                    if (h < 0) break;
                    v = v*16 + h;
                }
                if (k == i+1) {
                    putbyte(&b, c);  // no digits: the letter, as busybox
                } else {
                    putbyte(&b, v ? (u8)v : '?');
                    i = k - 1;
                }
            } break;
            default:
                done = 0;
            }
            if (done) continue;
        }
        switch (c) {
        case 'a':  putbyte(&b, 7);  break;
        case 'e':  putbyte(&b, 27); break;
        case 'r':  putbyte(&b, '\r'); break;
        case '\\': putbyte(&b, '\\'); break;
        case 'n':  print(&b, editing ? Str("\r\n") : Str("\n")); break;
        case '[':  if (editing) putbyte(&b, 1); break;
        case ']':  if (editing) putbyte(&b, 2); break;
        case '$':
            if (expand && sh->euid) putbyte(&b, '\\');
            putbyte(&b, sh->euid ? '$' : '#');
            break;
        case '!':  print(&b, prompthistnum(sh, *a)); break;
        case '#':
            print(&b, sh->cmdnumber - !(promptis(sh, *a, 1) || promptis(sh, *a, 2) ||
                                        promptis(sh, *a, 3)));
            break;
        case 's':  promptput(&b, basename(shellnameof(sh)), 1, expand); break;
        case 'j': {
            i64 n = 0;
            for (Job *j = sh->jobs; j; j = j->next) n++;
            print(&b, n);
        } break;
        case 'l':  print(&b, "tty"); break;
        case 'v':  print(&b, "5.3"); break;
        case 'V':  print(&b, "5.3.0"); break;
        // As bash, the names the shell found, not HOSTNAME's and USER's
        case 'H':  promptput(&b, sh->host, 0, expand); break;
        case 'h':  promptput(&b, cut(sh->host, '.').head, 0, expand); break;
        case 'u':  promptput(&b, ownuser(sh, a), 0, expand); break;
        case 'w':
        case 'W': {
            Str pwd  = getplain(sh, a, "PWD").value;
            Got home = getplain(sh, a, "HOME");
            iz  n    = home.set ? homeprefix(sh, pwd, home.value) : -1;
            b32 athome = home.set && n==pwd.len;
            if (c=='W' && !athome) {
                if (pwd!="/" && pwd!="//") pwd = basename(pwd);
            } else if (n >= 0) {
                pwd = concat(a, "~", cuthead(pwd, n));
            }
            promptput(&b, pwd, 1, expand);
        } break;
        case 'd': case 't': case 'T': case '@': case 'A': case 'D': {
            Str f = {};
            switch (c) {
            case 'd': f = "%a %b %d";  break;
            case 't': f = "%H:%M:%S";  break;
            case 'T': f = "%I:%M:%S";  break;
            case '@': f = "%I:%M %p";  break;
            case 'A': f = "%H:%M";     break;
            }
            if (c == 'D') {
                if (i+1>=s.len || s[i+1]!='{') {
                    putbyte(&b, '\\');
                    putbyte(&b, c);
                    break;
                }
                iz k = i + 2;
                for (; k<s.len && s[k]!='}'; k++) {}
                f = span(s.data+i+2, s.data+k);
                f = f.len ? f : Str("%X");
                i = k<s.len ? k : s.len-1;
            }
            if (!zone) zone = shellzone(sh, a);
            PfTm tm = localtm(os_now(sh->os)/1000000000, zone);
            PfTout t = {};
            fmttime(&t, f, &tm);
            Str r = t.full ? Str{} : Str{t.data, t.len};
            promptput(&b, r, 0, c=='D' && expand);
        } break;
        default:
            if (c>='0' && c<='7') {
                i32 v = 0;
                iz  k = i;
                for (; k<s.len && k<i+3 && s[k]>='0' && s[k]<='7'; k++) {
                    v = v*8 + (s[k] - '0');
                }
                putbyte(&b, (u8)v);
                i = k - 1;
            } else if (bb) {
                putbyte(&b, c);
            } else {
                putbyte(&b, '\\');
                putbyte(&b, c);
            }
        }
    }
    return finish(&b);
}

// Decode the backslash escapes of a prompt string, as ${x@P} does,
// then expand it as if in double quotes when promptvars is on.
static Str promptdecode(X *x, Str s)
{
    Shell *sh = x->sh;
    b32 expand = sh->shopt[S_PROMPTVARS] || sh->opt[O_POSIX];
    Str r = promptescapes(x, s, expand, 0);
    return expand ? promptexpand(x, r, XC_DQUOTE|XC_PROMPT) : r;
}

// A native-mode PS1 or PS2, in busybox's order: expanded first, as if
// in double quotes but keeping \$, then its backslash escapes decoded,
// including those that its expansions produce.
static Str nativeprompt(Shell *sh, Arena *a, Str s)
{
    // A copy of the variable's value: after an expansion error, which
    // may follow code that assigned it, the text itself is decoded
    s = clone(a, s);
    X *x = newx(sh, a);
    if (sh->shopt[S_PROMPTVARS] || sh->opt[O_POSIX]) {
        s = promptexpand(x, s, XC_DQUOTE|XC_PROMPT|XC_KEEPDS);
    }
    return promptescapes(x, s, 0, 1);
}

// One value transformed by ${name@t}, except for @A and @a.
static Str transform(X *x, Str name, Str v, u8 t)
{
    (void)name;
    switch (t) {
    case 'Q':
    case 'K':
    case 'k': return quoteforreuse(x->a, v);
    case 'E': return ansiexpand(x->a, v, x->sh->utf8);
    case 'P': return promptdecode(x, v);
    case 'U': return casemod(x->a, v, "^^", {}, 0, x->sh->utf8);
    case 'L': return casemod(x->a, v, ",,", {}, 0, x->sh->utf8);
    case 'u': return casemod(x->a, v, "^", {}, 0, x->sh->utf8);
    }
    return v;
}

// ${name@A}: an assignment, as a declare command when attributes are set.
static Str assignform(X *x, Str name, Str v)
{
    name = tempname(x->sh, name);  // what a nameref names
    Value *val = lookup(x->sh, name);
    u32    at  = val ? val->attrs : 0;
    Str    let = attrletters(x->a, at & ~(V_LOCAL|V_TEMP));
    Buf b(x->a, v.len+name.len+16);
    if (let.len) {
        print(&b, "declare -");
        print(&b, let);
        putbyte(&b, ' ');
    } else if (at & V_LOCAL) {
        print(&b, "declare ");
    }
    print(&b, name);
    putbyte(&b, '=');
    print(&b, quoteforreuse(x->a, v));
    return finish(&b);
}

// The replacement word for ${x/p/r} under patsub_replacement: quoted
// backslashes and ampersands are backslash-escaped, so that unescaped
// & stands for the match.
static Str ampquote(Arena *a, XField f)
{
    Buf b(a, f.data.len*2);
    for (iz i = 0; i < f.data.len; i++) {
        u8 c = f.data[i];
        if ((f.flags[i] & XF_QUOTED) && (c=='\\' || c=='&')) {
            putbyte(&b, '\\');
        }
        putbyte(&b, c);
    }
    return finish(&b);
}

// Append rep with & replaced by the match, \& a literal &, and \\ one
// backslash. With amp off, rep is used as is.
static void putrep(Buf *b, Str rep, b32 amp, Str m)
{
    if (!amp) {
        print(b, rep);
        return;
    }
    for (iz i = 0; i < rep.len; i++) {
        u8 c = rep[i];
        if (c=='\\' && i+1<rep.len && (rep[i+1]=='&' || rep[i+1]=='\\')) {
            putbyte(b, rep[++i]);
        } else if (c == '&') {
            print(b, m);
        } else {
            putbyte(b, c);
        }
    }
}

static Str patreplace(X *x, Str v, Str pat, Str rep, b32 amp, i32 mode, b32 all, i32 pflags)
{
    Arena    *a  = x->a;
    PatSearch ps = {};
    if (all && mode==PF_FIRST) {
        ps = patsearch(pat, v, pflags, a);
    }
    Buf b(a, v.len + rep.len);
    iz from = 0;
    for (;;) {
        PatSpan m = ps.s.data ? searchnext(&ps, from, *a)
                  :             patfind(pat, v, from, mode, pflags, *a);
        if (!m.ok) break;
        print(&b, span(v.data+from, v.data+m.beg));
        putrep(&b, rep, amp, span(v.data+m.beg, v.data+m.end));
        if (m.end == m.beg) {
            if (m.end == v.len) { from = v.len; break; }
            // Copy one character, as bash does: a whole valid one in a
            // UTF-8 locale, else one byte
            iz clen = pflags&PM_UTF8 ? glibclen(v, m.end) : 1;
            clen = clen ? clen : 1;
            print(&b, span(v.data+m.end, v.data+m.end+clen));
            from = m.end + clen;
        } else {
            from = m.end;
        }
        if (!all || mode!=PF_FIRST || from>=v.len) break;  // while text remains
    }
    print(&b, cuthead(v, from<v.len ? from : v.len));
    return finish(&b);
}

// Evaluate the offset or length of ${name:off:len}. An error names
// the parameter.
static Arith substrarith(X *x, Str name, Str expr)
{
    Arith r = arithraw(x->sh, x->a, expandword(x, expr, XC_ARITH|XC_DQUOTE));
    if (!r.ok) {
        Arena a = *x->a;
        Str msg = concat3(&a, name, ": ", r.err);
        expansionerror(x->sh, a, msg, 1);
    }
    return r;
}

// Skip n characters (n < 0: all) from byte offset k, ASCII 8 bytes a
// step: where that ends, and how many there were.
struct Skip {
    iz  at;
    i64 n;
};

static Skip utf8skip(Str v, iz k, i64 n)
{
    Skip r = {k, 0};
    while (r.at<v.len && r.n!=n) {
        if ((n<0 || n-r.n>=8) && v.len-r.at>=8) {
            u64 w;
            __builtin_memcpy(&w, v.data+r.at, 8);
            if (!(w & 0x8080808080808080ull)) {
                r.at += 8;
                r.n  += 8;
                continue;
            }
        }
        utf8decode(v, &r.at);
        r.n++;
    }
    return r;
}

static void substrnegative(X *x, Str len)
{
    Arena a = *x->a;
    Str msg = concat(&a, len, ": substring expression < 0");
    shellerror(x->sh, a, msg);
    x->sh->status = 1;
    escape(x->sh, ESC_DISCARD);  // bash's expand_wdesc_error, POSIX or not
}

// ${v:off:len} in a UTF-8 locale, counting characters, and the whole
// value only when an offset or length counts from its end.
static Str utf8substring(X *x, Str name, Str v, i64 off, Str len, b32 haslen)
{
    i64  n = -1;  // characters, once counted
    i64  start;
    Skip b;
    if (off < 0) {
        n     = utf8skip(v, 0, -1).n;
        start = n + off;
        if (start < 0) return Str{v.data, 0};
        b = utf8skip(v, 0, start);
    } else {
        start = off;
        // Only remember an owned scalar, never a temporary expansion.
        // Store recycling and subshell rollback invalidate the cursor.
        Store *st = x->sh->store;
        Value *val = v.len>=256 ? rawlookup(x->sh, name) : 0;
        b32 keep = val && !val->dyn && !val->arr && val->str.data==v.data && val->str.len==v.len;
        if (keep && st->cursor.data==v.data && st->cursor.len==v.len && start>=st->charpos) {
            b = utf8skip(v, st->bytepos, start-st->charpos);
            b.n += st->charpos;
        } else {
            b = utf8skip(v, 0, start);
        }
        if (b.n < start) return Str{v.data, 0};
        if (keep) {
            st->cursor = v;
            st->charpos = start;
            st->bytepos = b.at;
        }
    }
    iz lim = v.len;
    if (haslen) {
        Arith l = substrarith(x, name, len);
        if (l.value < 0) {
            n = n<0 ? start+utf8skip(v, b.at, -1).n : n;
            i64 end = n + l.value;
            if (end < start) substrnegative(x, len);
            lim = utf8skip(v, b.at, end>start ? end-start : 0).at;
        } else {
            lim = utf8skip(v, b.at, l.value).at;
        }
    }
    return span(v.data+b.at, v.data+lim);
}

static Str applysubstring(X *x, Str name, Str v, Str off, Str len, b32 haslen)
{
    Arith o = substrarith(x, name, off);
    if (x->sh->utf8) {
        return utf8substring(x, name, v, o.value, len, haslen);
    }
    i64 n = v.len;
    i64 start = o.value<0 ? n + o.value : o.value;
    if (start<0 || start>n) {
        return Str{v.data, 0};
    }
    i64 end = n;
    if (haslen) {
        Arith l = substrarith(x, name, len);
        if (l.value < 0) {
            end = n + l.value;
            if (end < start) substrnegative(x, len);
        } else {
            end = start+l.value<n ? start+l.value : n;
        }
    }
    return span(v.data+start, v.data+end);
}

// Arrays

static b32 allsub(Str sub)
{
    return sub=="@" || sub=="*";
}

// An indexed subscript's value: the text expanded, then evaluated.
static i64 subindex(X *x, Str sub)
{
    // As bash, an error abandons any -c, eval or source text too
    return evalinteger(x->sh, x->a, expandword(x, sub, XC_ARITH|XC_DQUOTE)).value;
}

// An associative subscript: the text expanded, quotes removed.
static Str subkey(X *x, Str sub)
{
    return clone(x->a, expandword(x, sub, 0));
}

static Str *onevalue(Arena *a, Str v)
{
    Str *r = alloc<Str>(a);
    *r = v;
    return r;
}

// ${name[sub]}: one element, or for @ and * all of them. A scalar acts
// as an array of one element.
// A bad subscript: reported, and for ${#name[sub]} the command ends.
static void badelem(X *x, Str name, Str sub, b32 length)
{
    Arena a = *x->a;
    if (length) {
        Str msg = concat3(&a, "[", sub, "]: bad array subscript");
        reportederror(x->sh, a, msg);
    }
    Str msg = concat(&a, name, ": bad array subscript");
    shellerror(x->sh, a, msg);
    reportexit(x->sh);  // as bash's err_badarraysub, under set -e
}

static Param getelems(X *x, Str name, Str sub, b32 length)
{
    Shell *sh = x->sh;
    Param  r  = {};
    Array *arr = varray(sh, x->a, lookup(sh, name));
    if (allsub(sub)) {
        r.list  = 1;
        r.star  = sub=="*";
        r.array = 1;
        if (arr && length) {
            r.ln = acount(arr);  // only counted: no list
        } else if (arr) {
            AList l = alist(x->a, arr, 0);
            r.lv = l.vals;
            r.li = l.idx;
            r.ln = l.n;
        } else {
            // As bash, a subscripted nameref to an element is unset
            Got g = getplain(sh, x->a, name);
            if (g.set) {
                r.lv = onevalue(x->a, g.value);
                r.li = alloc<i64>(x->a);
                r.ln = 1;
            }
        }
        r.set = r.ln > 0;
        return r;
    }
    if (arr && arr->bucket) {
        Str key = subkey(x, sub);
        if (!key.len) {
            badelem(x, name, sub, length);
            r.bad = 1;
            return r;
        }
        // The subscript may have run code (${ cmd; }, a[1]=7) that unset
        // or replaced it, or in a subshell copied it to write it
        arr = varray(sh, x->a, lookup(sh, name));
        HItem *t = arr && arr->bucket ? hfind(arr, key) : 0;
        if (t) {
            r.value = t->val;
            r.set   = 1;
        }
        return r;
    }
    i64 idx = subindex(x, sub);
    arr = varray(sh, x->a, lookup(sh, name));  // as above
    if (arr && arr->bucket) return r;
    if (idx < 0) {
        // counting back from the end of an array; a scalar has none
        idx = (i64)((u64)idx + (arr ? (u64)amax(arr)+1 : 0));  // wraps, as bash
        if (idx < 0) {
            badelem(x, name, sub, length);
            r.bad = 1;
            return r;
        }
    }
    if (arr) {
        Str *e = aget(arr, idx);
        if (e) {
            r.value = *e;
            r.set   = 1;
        }
    } else if (!idx) {
        Got g = getplain(sh, x->a, name);  // as above
        r.value = g.value;
        r.set   = g.set;
    }
    return r;
}

// ${name[sub]} for one element, as a nameref to it reads. The name and
// subscript may be the nameref's text, which the subscript can free.
static Got getelem(Shell *sh, Arena *a, Str name, Str sub)
{
    X    *x = newx(sh, a);
    storehold(sh->store);
    Param p = getelems(x, name, sub);
    storeunhold(sh->store);
    Got   r = {};
    if (p.list) {
        r.value = joinparams(a, Args{p.lv, p.ln}, p.star ? starsep(sh, a) : Str(" "));
        r.set   = p.ln > 0;
    } else {
        r.value = p.value;
        r.set   = p.set;
    }
    return r;
}

// Does the variable have a value, or for an array, has it been assigned?
static b32 valuevisible(Value *v)
{
    return v && (v->str.data || v->hasnum || v->dyn || (v->arr && v->arr->isset));
}

// Is the variable associative: an array with keys, one declared -A
// without any, or BASH_ALIASES and BASH_CMDS, built only when read?
static b32 isassoc(Value *v)
{
    return v && ((v->arr && v->arr->bucket) || (v->attrs & V_ASSOC));
}

static b32 varvisible(Shell *sh, Str name)
{
    return valuevisible(lookup(sh, name));
}

// Names of the set variables starting with prefix, sorted.
static void prefixnames(Var *v, Str prefix, Slice<Str> *out, Arena *a)
{
    if (!v) return;
    if (v->top && startswith(v->name, prefix)) {
        if (valuevisible(v->top)) {
            *out = push(a, *out, v->name);
        }
    }
    for (i32 i = 0; i < 4; i++) prefixnames(v->child[i], prefix, out, a);
}

static b32 strless(Str *, Str *);

// ${!name[@]}: the keys or indices.
static Param getkeys(X *x, Str name, b32 star)
{
    Shell *sh = x->sh;
    Param  r  = {};
    Array *arr = varray(sh, x->a, lookup(sh, name));
    r.list = 1;
    r.star = star;
    if (arr) {
        AList l = alist(x->a, arr, 1);
        r.lv = l.keys;
        r.ln = l.n;
    } else if (getplain(sh, x->a, name).set) {  // as getelems
        r.lv = onevalue(x->a, "0");
        r.ln = 1;
    }
    r.set = r.ln > 0;
    return r;
}

// Parse "name[sub]" (an indirect target); false if it is not one.
static b32 splitref(Str s, Str *name, Str *sub)
{
    Cut c = cut(s, '[');
    if (!c.ok || !validvarname(c.head) || !s.len || s[s.len-1]!=']') return 0;
    iz e = skipsubscript(s, c.head.len);
    if (e != s.len-1) return 0;
    *name = c.head;
    *sub  = span(s.data+c.head.len+1, s.data+e);
    return 1;
}

// splitref, and under assoc_expand_once, name[key] for an associative
// array whose key holds brackets: the key then runs to the last ].
static b32 splitrefassoc(Shell *sh, Str s, Str *name, Str *sub)
{
    if (!sh->shopt[S_ASSOC_EXPAND_ONCE] || !s.len) return 0;
    Cut c = cut(s, '[');
    if (!c.ok || !validvarname(c.head) || s[s.len-1]!=']') return 0;
    Value *v = lookup(sh, c.head);
    if (!v || !v->arr || !v->arr->bucket) return 0;
    *name = c.head;
    *sub  = span(s.data+c.head.len+1, s.data+s.len-1);
    return 1;
}

// As declare parses name[key] under assoc_expand_once: the key ends
// at the first ], brackets in it not nesting.
static b32 splitrefflat(Shell *sh, Str s, Str *name, Str *sub)
{
    Cut c = cut(s, '[');
    if (!sh->shopt[S_ASSOC_EXPAND_ONCE] || !c.ok || !validvarname(c.head)) return 0;
    if (cut(c.tail, ']').head.len != c.tail.len-1) return 0;
    *name = c.head;
    *sub  = cuttail(c.tail, 1);
    return 1;
}

// Is s an unquoted name[sub] argument of the running builtin, which
// assoc_expand_once takes as it is?
static b32 onewordarg(Shell *sh, Str s)
{
    if (!sh->shopt[S_ASSOC_EXPAND_ONCE]) return 0;
    for (iz i = 0; i < sh->nbltargs; i++) {
        if (sh->bltargs[i].data==s.data && i<sh->compargs.len && sh->compargs[i]==3) {
            return 1;
        }
    }
    return 0;
}

// Is s an argument of the running builtin, whose subscript then is not
// expanded again under array_expand_once?
static b32 builtinarg(Shell *sh, Str s)
{
    if (!sh->shopt[S_ARRAY_EXPAND_ONCE]) return 0;
    for (iz i = 0; i < sh->nbltargs; i++) {
        if (sh->bltargs[i].data == s.data) return 1;
    }
    return 0;
}

static b32 splitrefonce(Shell *sh, Str s, Str *name, Str *sub)
{
    if (splitref(s, name, sub)) return 1;
    return onewordarg(sh, s) && splitrefassoc(sh, s, name, sub);
}

// May read, printf -v or wait -p assign to s: a name, or an element
// with a subscript (bash's valid_array_reference: a[] is no element)?
static b32 assignablename(Shell *sh, Str s)
{
    Str rn, rs;
    return validvarname(s) || (splitrefonce(sh, s, &rn, &rs) && rs.len);
}

// The list for ${name[@]@A}: declare, its options, and the assignment.
static iz assignwords(X *x, Str name, Str *out)
{
    Shell *sh  = x->sh;
    name = tempname(sh, name);  // what a nameref names
    Value *val = lookup(sh, name);
    if (!val) return 0;
    Str let = attrletters(x->a, val->attrs & ~(V_LOCAL|V_TEMP));
    iz  n   = 0;
    out[n++] = "declare";
    out[n++] = concat(x->a, "-", let.len ? let : Str("-"));
    Array *arr = varray(sh, x->a, val);
    if (arr && !(arr->len || arr->n) && !arr->isset) {
        out[n++] = name;  // declared, never assigned
    } else if (arr) {
        out[n++] = concat3(x->a, name, "=", arrayassign(x->a, arr));
    } else {
        Got g = getvar(sh, x->a, name);
        out[n++] = concat3(x->a, name, "=", quoteforreuse(x->a, g.value));
    }
    return n;
}

static b32 assignelem(Shell *, Arena, Str name, Str sub, Str lhs, Str value, i32 flags);

static Str singlequote(Arena *, Str);

// Translate the $'...' in ${...} text the parser left alone, as in a
// pattern in a here-document, as bash would have parsed it: a name
// with extquote as the bare text, elsewhere single-quoted.
static Str translateansi(X *x, Str s)
{
    Shell *sh = x->sh;
    Buf b(x->a, s.len*2);
    i32 depth = 0;
    for (iz i = 0; i < s.len; i++) {
        u8 c = s[i];
        if (c == '\\' && i+1<s.len) {
            putbyte(&b, c);
            putbyte(&b, s[++i]);
        } else if (c == '\'') {
            iz e = i + 1;
            for (; e<s.len && s[e]!='\''; e++) {}
            print(&b, span(s.data+i, s.data+(e<s.len ? e+1 : e)));
            i = e;
        } else if (c=='$' && i+1<s.len && s[i+1]=='{') {
            depth++;
            print(&b, "${");
            i++;
        } else if (c=='}' && depth) {
            depth--;
            putbyte(&b, c);
        } else if (c=='$' && i+1<s.len && s[i+1]=='\'' && !depth) {
            iz e = i + 2;
            for (; e<s.len && s[e]!='\''; e++) {
                if (s[e]=='\\' && e+1<s.len) e++;
            }
            if (e == s.len) {
                print(&b, cuthead(s, i));
                break;
            }
            Str t = ansiexpand(x->a, span(s.data+i+2, s.data+e), sh->utf8);
            if (i==0 && sh->shopt[S_EXTQUOTE]) {
                print(&b, t);  // the name
            } else if (i) {
                print(&b, singlequote(x->a, t));
            } else {
                print(&b, span(s.data, s.data+e+1));
            }
            i = e;
        } else {
            putbyte(&b, c);
        }
    }
    return finish(&b);
}

// The expansion ${whole}. An unclosed one, which only a here-document
// can hold, has all the rest of the text in whole.
static void expandbraced(X *x, Str whole, i32 ctx, b32 unclosed = 0)
{
    Shell *sh = x->sh;
    Str    s  = whole;
    iz     i  = 0;
    b32    length   = 0;
    b32    indirect = 0;

    b32 quoted = ctx & (XC_DQUOTE|XC_HEREDOC|XC_LITANSI);
    if ((ctx & XC_PARAM) && !quoted && find(s, "$'")>=0) {
        Str t = translateansi(x, s);
        if (x->text.data==s.data-2 && x->text.len==s.len+3) {
            x->text = concat3(x->a, "${", t, "}");  // for messages
        }
        s = whole = t;
    }

    if (s.len>1 && s[0]=='#') {
        // ${#name}, unless # is the name followed by an operator. With
        // one character after #, it is always a length: ${#-} ${#/}.
        u8 n = s[1];
        b32 opnext = n==':' || n=='-' || n=='=' || n=='?' || n=='+' ||
                     n=='%' || n=='/' || n=='^' || n==',' || n=='#' ||
                     n=='@';
        if (s.len==2 || !opnext) {
            length = 1;
            i = 1;
        }
    } else if (s.len>1 && s[0]=='!') {
        // ${!name}, unless ! is the name: ${!-word} ${!:0}, and in
        // POSIX mode ${!?word} ${!#}, as bash
        u8  n = s[1];
        b32 special = n=='@' || n=='*' || (!sh->opt[O_POSIX] && (n=='#' || n=='?'));
        if (identstart(n) || digit(n) || special) {
            indirect = 1;
            i = 1;
        }
    }

    iz nb = i;
    if (i<s.len && identstart(s[i])) {
        for (i++; i<s.len && identchar(s[i]); i++) {}
    } else if (i<s.len && digit(s[i])) {
        for (i++; i<s.len && digit(s[i]); i++) {}
    } else if (i<s.len && (s[i]=='@' || s[i]=='*' || s[i]=='#' || s[i]=='?' ||
                            s[i]=='-' || s[i]=='$' || s[i]=='!')) {
        i++;
    } else {
        badsubst(x, whole);
    }
    Str name = span(s.data+nb, s.data+i);

    Str sub = {};
    b32 hassub = 0;
    if (i<s.len && s[i]=='[' && identstart(name[0])) {
        iz e = skipsubscript(s, i);
        if (e==s.len && !length && x->textdq && x->dqword.data) {
            // bash extracts a double-quoted ${...} from the word with
            // the subscript skipped, past the }, so finds no closing }
            Arena a = *x->a;
            Str msg = concat(&a, "bad substitution: no closing `}' in ", x->dqword);
            expansionerror(sh, a, msg);
        }
        if (e==s.len || e==i+1) badsubst(x, whole);  // nor ${a[]}
        sub    = span(s.data+i+1, s.data+e);
        hassub = 1;
        i = e + 1;
    }
    Str rest  = cuthead(s, i);
    Str uname = hassub ? span(name.data, s.data+i) : name;  // for errors
    if (rest.len && (length || find(":-=?+#%/^,~@", takehead(rest, 1))<0) &&
            !(indirect && rest=="*")) {
        // As bash, a name with no operator after it is checked before
        // its subscript, value or indirection is read
        badsubst(x, whole);
    }
    if (unclosed && !rest.len) badsubst(x, whole);  // ${a ending the text

    Param p = {};
    Param q = {};  // the indirection's own value
    b32 got = 0;
    b32 noname = 0;  // an indirection whose value is unset
    if (indirect && rest.len==1 && (rest[0]=='*' || rest[0]=='@') &&
            !hassub && identstart(name[0])) {
        // ${!prefix*} and ${!prefix@}: variable names
        Slice<Str> names = {};
        prefixnames(sh->vars, name, &names, x->a);
        sort(names.data, names.len, strless, *x->a);
        putlist(x, names.data, names.len, rest[0]=='*', ctx);
        return;
    } else if (indirect && hassub && allsub(sub) && !rest.len) {
        // ${!name[@]}: the keys (with an operator, an indirection)
        p = getkeys(x, name, sub=="*");
        got = 1;
        indirect = 0;
    } else if (indirect && !hassub && identstart(name[0]) &&
               (rawlookup(sh, name) ? rawlookup(sh, name)->attrs & V_NAMEREF : 0)) {
        // ${!ref} names the variable a nameref refers to; a chain that
        // loops or is too deep, or ends unset, names none: an error,
        // without resolveref's warning
        Ref ref = resolveref(sh, name, 0, 1);
        if (ref.loop || !ref.last || !ref.last->str.data) {
            Arena a = *x->a;
            Str msg = concat(&a, uname, ": invalid indirect expansion");
            reportederror(sh, a, msg);
        }
        p.value = ref.last ? ref.last->str : Str{};
        p.set   = !!p.value.data;
        got = 1;
        indirect = 0;
    } else if (indirect) {
        if (rest.len && find(":-=?+#%/^,~@", takehead(rest, 1))<0) {
            badsubst(x, whole);  // checked before the indirection
        }
        q = hassub ? getelems(x, name, sub) : getparam(x, name);
        if (q.bad) return;
        if (!q.set && !q.list) {
            // As bash: only a missing variable (not one declared and
            // unset), or an element of a missing array, is an error; an
            // unset positional, special or element names nothing, and
            // expands as unset
            b32 ident = identstart(name[0]);
            if ((ident || hassub) && !lookup(sh, name)) {
                Arena a = *x->a;
                Str msg = concat(&a, uname, ": invalid indirect expansion");
                reportederror(sh, a, msg);
            }
            uname    = concat(x->a, "!", uname);
            got      = 1;
            indirect = 0;
            hassub   = 0;
            noname   = 1;
        }
    }
    Str iname = name, isub = sub;  // the indirection, for := to resolve
    b32 ihassub = hassub;          // again
    if (indirect) {
        if (q.list && !q.ln) {
            if (hassub && !lookup(sh, name)) {  // a missing array, as above
                Arena a = *x->a;
                Str msg = concat(&a, uname, ": invalid indirect expansion");
                reportederror(sh, a, msg);
            }
            return;  // nothing to name a variable
        }
        if (q.list) {
            q.value = joinparams(x->a, Args{q.lv, q.ln}, " ");
        }
        // The value must name a variable, an array element, a
        // positional or a special
        Str  v  = q.value;
        Str  rn = {}, rs = {};
        b32  ok = validvarname(v) || (v.len==1 && find("@*#?-$!0", v)>=0);
        for (iz k = 0; !ok && k < v.len && digit(v[k]); k++) {
            ok = k == v.len-1;
        }
        if (!ok && splitref(v, &rn, &rs) && rs.len) {
            ok     = 1;
            v      = rn;
            sub    = rs;
            hassub = 1;
        } else {
            hassub = 0;
        }
        if (!ok) {
            Arena a = *x->a;
            Str msg = concat(&a, v, ": invalid variable name");
            reportederror(sh, a, msg);
        }
        uname = concat(x->a, "!", uname);
        name  = v;
    }

    if (length && hassub && !got && sh->opt[O_NOUNSET]) {
        // As bash's array_length_reference: a name that is no array
        // (unset, or a scalar) is unbound before its subscript is read,
        // fatally unless that is @ or *
        Value *v = lookup(sh, name);
        if (!valuevisible(v) || !(v->attrs & (V_ARRAY|V_ASSOC))) {
            if (allsub(sub)) {
                Arena a = *x->a;
                reportederror(sh, a, concat(&a, name, ": unbound variable"), 1);
            }
            unbound(x, uname);
        }
    }
    if (length && hassub && !got && !valuevisible(lookup(sh, name))) {
        got = 1;  // as bash's array_length_reference: 0, its subscript unread
    }
    if (!got) {
        p = hassub ? getelems(x, name, sub, length) : getparam(x, name);
    }
    if (unclosed && rest.len) {
        // An unclosed ${ (a here-document's) whose operator bash's
        // extract_dollar_brace_string reads a word for, to the end;
        // elsewhere (${x@P}) only a bad substitution
        if (!(ctx & XC_HEREDOC)) badsubst(x, whole);
        Arena a = *x->a;
        Str msg = concat(&a, "bad substitution: no closing `}' in ", x->text);
        expansionerror(sh, a, msg);
    }
    // Only a length counts a nameref's elements (see joinedref)
    b32 reflist = p.list && p.array && !hassub;
    if (reflist && !length) p = joinedref(x, p, ctx);
    // The operator's words may change the variable, as (x=1) or
    // ${ unset x; } do, freeing the value: the expansion holds the store,
    // so the value stays as it was until the word is done
    b32 elem = hassub && !allsub(sub);  // a single array element

    if (length) {
        if (rest.len) badsubst(x, whole);
        i64 n = 0;
        // A nameref to arr[@] counts as ${#arr[@]}, naming arr
        Str target = reflist && sh->opt[O_NOUNSET] ? resolveref(sh, name, 0, 1).name : name;
        if ((hassub || reflist) && !p.set && sh->opt[O_NOUNSET] && !varvisible(sh, target)) {
            // not fatal, unlike other unbound variables
            Arena a = *x->a;
            Str msg = concat(&a, allsub(sub) || reflist ? target : uname, ": unbound variable");
            reportederror(sh, a, msg, 1);
        }
        if (p.list) {
            n = p.ln;
        } else {
            if (!hassub && !p.set && sh->opt[O_NOUNSET] && !(name=="@" || name=="*")) {
                unbound(x, uname);
            }
            if (sh->utf8) {
                for (iz k = 0; k < p.value.len;) {
                    utf8decode(p.value, &k);
                    n++;
                }
            } else {
                n = p.value.len;
            }
        }
        putvalue(x, fmti64(x->a, n), ctx);
        return;
    }

    if (!rest.len) {
        if (!p.set && !p.list && sh->opt[O_NOUNSET]) {
            unbound(x, uname);
        }
        if (p.list) {
            putlist(x, p.lv, p.ln, p.star, ctx);
        } else {
            putvalue(x, p.value, ctx);
        }
        return;
    }

    u8 op = rest[0];
    b32 colon = op==':' && rest.len>1 &&
                (rest[1]=='-' || rest[1]=='=' || rest[1]=='?' || rest[1]=='+');
    if (colon) {
        rest = cuthead(rest, 1);
        op = rest[0];
    }
    i32 wctx = (ctx & (XC_DQUOTE|XC_HEREDOC|XC_LITANSI)) | XC_PARAM;
    i32 pctx = XC_PARAM;  // patterns and replacements: as if unquoted
    b32 nestq = (ctx & XC_PARAM) && (ctx & (XC_DQUOTE|XC_HEREDOC));
    pctx |= nestq ? XC_LITANSI : ctx&XC_LITANSI;

    if (op=='-' || op=='=' || op=='?' || op=='+') {
        Str word = cuthead(rest, 1);
        b32 isset = p.list ? p.ln>0 : p.set;
        // A list is null when its values joined are empty
        Str sep   = p.star ? starsep(sh, x->a) : Str(" ");
        b32 null  = p.list ? !joinparams(x->a, Args{p.lv, p.ln}, sep).len : !p.value.len;
        b32 use   = colon ? isset && !null : isset;
        if (op == '+') {
            if (use) {
                expandinto(x, word, wctx);
            } else if (p.list && !p.star && !isset && (ctx & XC_DQUOTE)) {
                x->atempty = 1;  // "${@+word}" vanishes like "$@"
            }
            return;
        }
        if (use) {
            if (p.list) {
                putlist(x, p.lv, p.ln, p.star, ctx);
            } else {
                putvalue(x, p.value, ctx);
            }
            return;
        }
        if (op == '-') {
            expandinto(x, word, wctx);
        } else if (op == '=') {
            Str v = {};
            if (noname) {
                // as bash, nothing to assign through
                Arena a = *x->a;
                reportederror(sh, a, concat(&a, uname, ": invalid indirect expansion"));
            }
            if (indirect) {
                // As bash, the word first, then the indirection again,
                // as the word may have changed it: it must name a variable
                v = expandword(x, word, wctx);
                Param r = ihassub ? getelems(x, iname, isub) : getparam(x, iname);
                if (r.list) r.value = joinparams(x->a, Args{r.lv, r.ln}, " ");
                if (!r.value.len || !validvarname(r.value)) {
                    Arena a = *x->a;
                    Str   m = !r.value.len ? concat(&a, uname, ": invalid indirect expansion")
                            : concat(&a, r.value, ": invalid variable name");
                    reportederror(sh, a, m);
                }
                name   = r.value;
                hassub = elem = 0;
            }
            // an associative array takes @ and * as keys
            Value *av   = hassub && !elem ? lookup(sh, name) : 0;
            b32    akey = av && av->arr && av->arr->bucket;
            if (hassub && !elem && !akey) {
                // as bash's assign_array_element
                Arena a = *x->a;
                reportederror(sh, a, concat(&a, uname, ": bad array subscript"), 1);
            }
            if (!validvarname(name)) {
                Arena a = *x->a;
                Str   m = concat3(&a, "$", hassub ? uname : name, ": cannot assign in this way");
                sh->status = 1;
                reportederror(sh, a, m);
            }
            if (!indirect) v = expandword(x, word, wctx);
            Value *self = elem ? 0 : rawlookup(sh, name);
            b32 refself = self && (self->attrs & V_NAMEREF) && !self->str.len;
            b32 ok = akey ? setelem(sh, *x->a, name, 0, sub, v)
                   : elem ? assignelem(sh, *x->a, name, sub, uname, v, 0)
                   :        setvar(sh, *x->a, name, v);
            if (!ok) {
                // A readonly variable: status 2, or fatal in POSIX mode
                if (sh->opt[O_POSIX] && !sh->interactive) {
                    sh->status = 1;
                    escape(sh, ESC_FATAL);
                }
                sh->status = 2;
                escape(sh, ESC_DISCARD);
            }
            if (refself) {
                putvalue(x, v, ctx);  // it gave the nameref its value
            } else {
                Param q = elem || akey ? getelems(x, name, sub) : getparam(x, name);
                if (q.list) {
                    putlist(x, q.lv, q.ln, q.star, ctx);
                } else {
                    putvalue(x, q.value, ctx);
                }
            }
        } else {
            // As bash, the word expands as an unquoted string even
            // in double quotes: split, unglobbed, joined by spaces;
            // and $? there is already 1
            Str msg = colon ? Str("parameter null or not set")
                    :         Str("parameter not set");
            sh->status = 1;
            if (word.len) {
                Word one = {};
                one.text = word;
                Slice<Str> f = expandwords(sh, x->a, &one, XW_NOGLOB|XW_NOBRACE);
                Buf b(x->a, 16);
                for (iz i = 0; i < f.len; i++) {
                    if (i) putbyte(&b, ' ');
                    print(&b, f[i]);
                }
                msg = finish(&b);
            }
            Arena a = *x->a;
            Str msg2 = concat3(&a, uname, ": ", msg);
            fatalerror(sh, a, msg2);
        }
        return;
    }

    if (!p.set && !p.list && sh->opt[O_NOUNSET] && rest!=":") {
        // As bash: a non-empty array's @a and @A are not unbound for
        // want of element 0, and ${x:} is a bad substitution first
        Value *val  = op=='@' && identstart(name[0]) ? lookup(sh, name) : 0;
        Array *arr  = varray(sh, x->a, val);
        b32 exempt  = arr && acount(arr) && (rest=="@a" || rest=="@A");
        if (!exempt) unbound(x, uname);
    }

    // As bash, the pattern operators read the positional parameters, or
    // an array's elements, again once their words are expanded, though a
    // scalar or one element keeps the value it had before them
    b32 relist = p.list && (!p.array || (hassub && varray(sh, x->a, lookup(sh, name))));

    // As bash, these operators leave their words unexpanded for a
    // parameter with no value: # and % for a null one (a list joined by
    // spaces, so any two elements are not null), the others for an unset
    // one or an empty list
    b32 null  = p.list ? p.ln<2 && (!p.ln || !p.lv[0].len) : !p.value.len;
    b32 unset = p.list ? !p.ln : !p.set;
    if (op=='#' || op=='%' ? null : (op=='/' || op=='^' || op==',' || op=='~') && unset) {
        if (p.list) {
            putlist(x, p.lv, p.ln, p.star, ctx);
        } else {
            putvalue(x, p.value, ctx);
        }
        return;
    }

    if (op=='#' || op=='%') {
        b32 longest = rest.len>1 && rest[1]==op;
        Str patword = cuthead(rest, longest ? 2 : 1);
        Str pat     = expandpat(x, patword, pctx);
        if (relist) p = hassub ? getelems(x, name, sub) : getparam(x, name);
        i32 mode    = op=='#' ? (longest ? PF_LONGPREFIX : PF_SHORTPREFIX)
                              : (longest ? PF_LONGSUFFIX : PF_SHORTSUFFIX);
        i32 pf = patflags(sh);
        if (p.list) {
            Str *v = alloc<Str>(x->a, p.ln);
            for (iz k = 0; k < p.ln; k++) {
                Str a = p.lv[k];
                PatSpan m = patfind(pat, a, 0, mode, pf, *x->a);
                v[k] = !m.ok ? a : op=='#' ? cuthead(a, m.end) : takehead(a, m.beg);
            }
            putlist(x, v, p.ln, p.star, ctx);
        } else {
            Str a = p.value;
            PatSpan m = patfind(pat, a, 0, mode, pf, *x->a);
            putvalue(x, !m.ok ? a : op=='#' ? cuthead(a, m.end) : takehead(a, m.beg), ctx);
        }
        return;
    }

    if (op == '/') {
        Str body = cuthead(rest, 1);
        i32 mode = PF_FIRST;
        b32 all  = 0;
        if (body.len && body[0]=='/') {
            all = 1;
            body = cuthead(body, 1);
        } else if (body.len && body[0]=='#') {
            mode = PF_ANCHORSTART;
            body = cuthead(body, 1);
        } else if (body.len && body[0]=='%') {
            mode = PF_ANCHOREND;
            body = cuthead(body, 1);
        }
        // As bash, a pattern may start with the slash after ${x//
        iz  off   = all && body.len && body[0]=='/';
        iz  slash = findunquoted(cuthead(body, off), '/');
        slash += slash<0 ? 0 : off;
        Str patword = slash<0 ? body : takehead(body, slash);
        Str repword = slash<0 ? Str{} : cuthead(body, slash+1);
        Str pat = expandpat(x, patword, pctx);
        b32 amp = sh->shopt[S_PATSUB_REPLACEMENT];
        XField rf = expandfield(x, repword, pctx);
        Str rep = amp ? ampquote(x->a, rf) : rf.data;
        if (relist) p = hassub ? getelems(x, name, sub) : getparam(x, name);
        i32 pf  = patflags(sh);
        if (sh->shopt[S_NOCASEMATCH]) pf |= PM_NOCASE;  // unlike # and %
        if (!pat.len && mode==PF_FIRST) {
            // An empty pattern replaces nothing
            if (p.list) putlist(x, p.lv, p.ln, p.star, ctx);
            else putvalue(x, p.value, ctx);
            return;
        }
        if (p.list) {
            Str *v = alloc<Str>(x->a, p.ln);
            for (iz k = 0; k < p.ln; k++) {
                v[k] = patreplace(x, p.lv[k], pat, rep, amp, mode, all, pf);
            }
            putlist(x, v, p.ln, p.star, ctx);
        } else {
            putvalue(x, patreplace(x, p.value, pat, rep, amp, mode, all, pf), ctx);
        }
        return;
    }

    if (op=='^' || op==',' || op=='~') {
        b32 all = rest.len>1 && rest[1]==op;
        Str opstr = takehead(rest, all ? 2 : 1);
        Str pat = expandpat(x, cuthead(rest, opstr.len), pctx);
        if (relist) p = hassub ? getelems(x, name, sub) : getparam(x, name);
        b32 utf8 = sh->utf8;
        i32 pf = patflags(sh);
        if (p.list) {
            Str *v = alloc<Str>(x->a, p.ln);
            for (iz k = 0; k < p.ln; k++) {
                v[k] = casemod(x->a, p.lv[k], opstr, pat, pf, utf8);
            }
            putlist(x, v, p.ln, p.star, ctx);
        } else {
            putvalue(x, casemod(x->a, p.value, opstr, pat, pf, utf8), ctx);
        }
        return;
    }

    if (op == ':') {
        Str body = cuthead(rest, 1);
        iz  c2   = findunquoted(body, ':', 1);
        if (!body.len) badsubst(x, whole);
        Str off  = c2<0 ? body : takehead(body, c2);
        Str len  = c2<0 ? Str{} : cuthead(body, c2+1);
        if (!p.set && !(p.list && !p.array)) {
            // as bash, an unset parameter's offset is not expanded
            if (p.list) {
                putlist(x, 0, 0, p.star, ctx);
            } else {
                putvalue(x, {}, ctx);
            }
            return;
        }
        Value *val = p.array ? lookup(sh, name) : 0;
        Array *arr = varray(sh, x->a, val);  // dynamic arrays too
        if (p.list && p.array && !arr) {
            // a scalar's ${s[@]:off:len} is a substring
            Str v = p.ln ? p.lv[0] : Str{};
            putvalue(x, applysubstring(x, uname, v, off, len, c2>=0), ctx);
            return;
        }
        if (p.list && p.array) {
            // ${a[@]:off:len} selects elements from index off on. As
            // bash (verify_substring_values), a negative offset counts
            // back from the end the offset's own expansion left (a[9]=7,
            // ${ a=(x y); }), an offset past it selects nothing and leaves
            // the length unexpanded, and the elements are the array's
            // once the length is known. An associative array counts its
            // elements from 1, though 0 is the first too, and a length of
            // 0 still takes the first (assoc_subrange's loop).
            b32 assoc = arr && arr->bucket;
            Arith o = substrarith(x, uname, off);
            p = hassub ? getelems(x, name, sub) : getparam(x, name);
            i64 e1  = o.value;
            i64 top = assoc ? p.ln : p.ln ? p.li[p.ln-1] : -1;
            // the count wraps for the largest index, as bash's
            i64 lim = (i64)((u64)top + (e1 < 0));
            if (e1 < 0) e1 = (i64)((u64)e1 + (u64)lim);
            if (e1<0 || e1>lim) {
                putlist(x, 0, 0, p.star, ctx);
                return;
            }
            i64 count = p.ln;
            if (c2 >= 0) {
                count = substrarith(x, uname, len).value;
                if (count < 0) substrnegative(x, len);
                p = hassub ? getelems(x, name, sub) : getparam(x, name);
            }
            iz from = p.ln;
            if (assoc) {
                from = e1-1 < p.ln ? (iz)(e1>1 ? e1-1 : 0) : p.ln;
            } else {
                for (from = 0; from<p.ln && p.li[from]<e1; from++) {}
            }
            iz end = count < p.ln-from ? from+(iz)count : p.ln;
            if (assoc && end==from && from<p.ln) end++;
            putlist(x, p.lv+from, end-from, p.star, ctx);
            return;
        }
        if (p.list) {
            // ${@:off:len} selects parameters; offset 0 is $0. As for an
            // array, the end a negative offset counts from, and the last
            // a length reaches, are the parameters' after the offset's
            // expansion; they are read once the length's is done
            Arith o = substrarith(x, name, off);
            i64 e1  = o.value;
            i64 lim = sh->args.n + 1 + (e1 == 0);
            if (e1 < 0) e1 += lim;
            if (e1<0 || e1>lim) {
                putlist(x, 0, 0, p.star, ctx);
                return;
            }
            i64 e2 = lim;
            if (c2 >= 0) {
                i64 l = substrarith(x, name, len).value;
                if (l < 0) substrnegative(x, len);
                e2 = l < lim-e1 ? e1+l : lim;
            }
            iz n = sh->args.n + 1;
            Str *all = alloc<Str>(x->a, n);
            all[0] = dollar0(sh);
            for (iz k = 0; k < sh->args.n; k++) all[k+1] = sh->args.v[k];
            if (e1 > n) e1 = n;
            if (e2 > n) e2 = n;
            putlist(x, all+e1, (iz)(e2-e1), p.star, ctx);
            return;
        }
        putvalue(x, applysubstring(x, uname, p.value, off, len, c2>=0), ctx);
        return;
    }

    if (op=='@' && (rest=="@a" || rest=="@A") && !hassub && refsarray(sh, name)) {
        return;
    }
    if (op=='@' && rest=="@A" && p.list && p.array) {
        // An array variable's declaration even when it has no elements;
        // a scalar's assignment, as ${name@A}
        Value *val = lookup(sh, name);
        if (val && (val->arr || (val->attrs & (V_ARRAY|V_ASSOC)))) {
            Str v[3];
            iz  n = assignwords(x, name, v);
            putlist(x, v, n, p.star, ctx);
        } else if (p.ln) {
            putvalue(x, assignform(x, name, p.lv[0]), ctx);
        } else if (val) {
            Str let = attrletters(x->a, val->attrs & ~(V_LOCAL|V_TEMP));
            if (let.len) {
                putvalue(x, concat3(x->a, "declare -", let, concat(x->a, " ", name)), ctx);
            }
        }
        return;
    }
    if (op=='@' && p.list && !p.ln) {
        // No values: nothing to transform, nor to check, except that a
        // variable with attributes still reports them
        Value *val = identstart(name[0]) ? lookup(sh, name) : 0;
        Str    let = val ? attrletters(x->a, val->attrs & ~(V_LOCAL|V_TEMP)) : Str{};
        if (let.len && rest=="@a") {
            putvalue(x, let, ctx);
        } else if (let.len && rest=="@A") {
            putvalue(x, concat3(x->a, "declare -", let, concat(x->a, " ", name)), ctx);
        }
        return;
    }
    if (op=='@' && rest.len==2 && transformop(rest[1])) {
        u8 t = rest[1];
        Value *val = lookup(sh, name);
        Array *arr = varray(sh, x->a, val);
        if (p.list && p.array && t=='A') {
            Str v[3];
            iz  n = assignwords(x, name, v);
            putlist(x, v, n, p.star, ctx);
        } else if (p.list && t=='A') {
            // "set --" then each parameter quoted, as separate words
            iz   n = p.ln;
            Str *v = alloc<Str>(x->a, n+2);
            v[0] = "set";
            v[1] = "--";
            for (iz k = 0; k < n; k++) {
                v[k+2] = quoteforreuse(x->a, p.lv[k]);
            }
            putlist(x, v, n ? n+2 : 0, p.star, ctx);
        } else if (p.list && p.array && t=='K' && arr) {
            putvalue(x, arraykv(x->a, arr), ctx);
        } else if (p.list && p.array && t=='k' && arr) {
            AList l = alist(x->a, arr, 1);
            Str *v = alloc<Str>(x->a, 2*l.n);
            for (iz k = 0; k < l.n; k++) {
                v[2*k]   = l.keys[k];
                v[2*k+1] = l.vals[k];
            }
            putlist(x, v, 2*l.n, p.star, ctx);
        } else if (p.list) {
            u32 at = val ? val->attrs & ~(V_LOCAL|V_TEMP) : 0;
            Str *v = alloc<Str>(x->a, p.ln);
            for (iz k = 0; k < p.ln; k++) {
                v[k] = t=='a' ? (p.array ? attrletters(x->a, at) : Str{})
                     : transform(x, name, p.lv[k], t);
            }
            putlist(x, v, p.ln, p.star, ctx);
        } else if (t == 'a') {
            u32 at = val ? val->attrs & ~(V_LOCAL|V_TEMP) : 0;
            putvalue(x, attrletters(x->a, at), ctx);
        } else if (t == 'A') {
            if (p.set && identstart(name[0])) {
                putvalue(x, assignform(x, name, p.value), ctx);
            } else if (val && identstart(name[0])) {
                // an array without the element, or a variable with
                // attributes but no value: declared alone
                Str let = attrletters(x->a, val->attrs & ~(V_LOCAL|V_TEMP));
                if (let.len) {
                    putvalue(x, concat3(x->a, "declare -", let, concat(x->a, " ", name)), ctx);
                }
            }
        } else if (p.set) {
            putvalue(x, transform(x, name, p.value, t), ctx);
        }
        return;
    }
    if (op=='@' && !p.list && !p.set) {
        return;  // as bash, an unset value is not transformed, nor checked
    }
    badsubst(x, whole, op=='@');
}


// Tilde expansion

// A user's home directory from the password file, as getpwnam does, or
// with a null name the shell's own user's (getpwuid): null if none.
// Windows has no such file, and so no other users' homes.
template<i32 own = 0>
static Str readwholefile(Shell *, Arena *, Str, i32 *);
static b32 parsei64(Str, i64 *);

// The password file's field (0 the name, 5 the home) of the entry for
// user, or with a null name the shell's own user's: null if none.
static Str pwfield(Shell *sh, Arena *a, Str user, i32 field)
{
    if (sh->win32) return {};
    i32 err = 0;
    Str pw  = readwholefile<OF_OWN>(sh, a, "/etc/passwd", &err);
    for (Cut c = {{}, pw, 1}; c.ok;) {
        c = cut(c.tail, '\n');
        Str f[6] = {};
        Cut d    = {{}, c.head, 1};
        i32 n    = 0;
        for (; n<6 && d.ok; n++) {
            d    = cut(d.tail, ':');
            f[n] = d.head;
        }
        if (n<6 || !d.ok) continue;  // name:pw:uid:gid:gecos:home:shell
        i64 uid;
        if (user.data ? f[0]==user : parsei64(f[2], &uid) && uid==sh->uid) {
            return f[field];
        }
    }
    return {};
}

static Str userhome(Shell *sh, Arena *a, Str user)
{
    return pwfield(sh, a, user, 5);
}

// The shell's own user's name, as bash's \u takes it from getpwuid,
// on first use, and not from USER: from the platform's user database,
// with bash's stand-in where it lacks the account; else from the
// password file, else (Windows) the name the environment gave.
static Str ownuser(Shell *sh, Arena *a)
{
    if (!sh->ownnamed) {
        UserName u    = os_username(sh->os, a);
        Str      name = u.name;
        if (u.err == E_NOENT) {
            name = "I have no name!";
        } else if (u.err) {
            name = pwfield(sh, a, {}, 0);
            if (!name.data) name = sh->user;
        }
        sh->ownname  = sclone(sh->store, name);
        sh->ownnamed = 1;
    }
    return sh->ownname;
}

static Str tildeprefix(X *x, Str prefix, b32 *ok)
{
    Shell *sh = x->sh;
    *ok = 1;
    if (!prefix.len) {
        Got g = getplain(sh, x->a, "HOME");
        if (g.set) return g.value;
        Str h = userhome(sh, x->a, {});
        if (h.data) return h;
        *ok = 0;
        return {};
    }
    if (prefix == "+") {
        Got g = getplain(sh, x->a, "PWD");
        if (g.set) return g.value;
    } else if (prefix == "-") {
        Got g = getplain(sh, x->a, "OLDPWD");
        if (g.set) return g.value;
    } else {
        // ~N, ~+N, ~-N: the directory stack, else a user's home
        Str d = dirtilde(sh, prefix);
        if (d.data) return d;
        d = userhome(sh, x->a, prefix);
        if (d.data) return d;
    }
    *ok = 0;
    return {};
}


// The scanner

// Append the expansion of s (word text) in context ctx.
// The ']' closing the subscript opened at s[i], skipping quotes and
// expansions, or -1.
static iz skiprawsub(Shell *sh, Arena *a, Str s, iz i)
{
    i32 depth = 0;
    for (iz e = i; e < s.len; e++) {
        u8 c = s[e];
        if (c == '\\') {
            e++;
        } else if (c == '\'') {
            for (e++; e<s.len && s[e]!='\''; e++) {}
        } else if (c == '"') {
            for (e++; e<s.len && s[e]!='"'; e++) {
                if (s[e] == '\\') {
                    e++;
                } else if (s[e]=='$' && e+1<s.len && (s[e+1]=='(' || s[e+1]=='{')) {
                    e = skipdollar(sh, a, s, e, 1) - 1;
                }
            }
        } else if (c=='$' && e+1<s.len && (s[e+1]=='(' || s[e+1]=='{')) {
            e = skipdollar(sh, a, s, e) - 1;
        } else if (c == '`') {
            iz end = skipbackquote(s, e);
            if (end < 0) return -1;
            e = end - 1;
        } else if (c == '[') {
            depth++;
        } else if (c==']' && !--depth) {
            return e;
        }
    }
    return -1;
}

// Is the word as written an array reference, name[sub]? For unset, as
// bash, its subscript expands once and is not expanded again.
static b32 arrayrefword(Shell *sh, Arena a, Str t)
{
    if (!t.len || !identstart(t[0])) return 0;
    iz i = 1;
    for (; i<t.len && identchar(t[i]); i++) {}
    return i<t.len && t[i]=='[' && skiprawsub(sh, &a, t, i)==t.len-1;
}

// An array subscript in arithmetic text (bash 5.2 and later): expanded
// now as a word of its own, with its quotes removed, and the result's
// special characters backslash-quoted so that evaluating the reference
// expands it to itself rather than a second time. Returns the index
// past the ']', or 0 when the subscript is malformed or empty.
static iz arithsubscript(X *x, Str s, iz i)
{
    iz e = skiprawsub(x->sh, x->a, s, i);
    if (e<0 || e==i+1) return 0;
    // Each byte keeps its flags, so that the result splits as it would
    // have (for unset)
    XField v = expandfield(x, span(s.data+i+1, s.data+e), XC_NOPSUB);
    xputc(x, '[', 0);
    for (iz k = 0; k < v.data.len; k++) {
        u8 c = v.data[k];
        u8 f = v.flags[k] & ~XF_NULL;
        // brackets written as they are stay: $(( a[a[0]] ))
        b32 bracket = (c=='[' || c==']') && f;
        if (bracket || c=='$' || c=='`' || c=='~' || c=='\\' || c=='\'' || c=='"') {
            xputc(x, '\\', f);
        }
        xputc(x, c, f);
    }
    xputc(x, ']', 0);
    return e + 1;
}

// The text of an arithmetic expansion whose only expansions are $name,
// as $((i+1)) or $(($n*2)), without the general machinery: no quotes,
// escapes, command substitutions, subscripts (arithsubscript) or other
// parameters. A null string declines.
static Str arithtext(Shell *sh, Arena *a, Str body)
{
    b32 dollars = 0;
    for (iz i = 0; i < body.len; i++) {
        switch (body[i]) {
        case '`': case '\\': case '\'': case '"': case '[':
            return {};
        case '$':
            if (i+1==body.len || !identstart(body[i+1])) return {};
            dollars = 1;
        }
    }
    if (!dollars) return body;
    Buf b(a, body.len + 16);
    for (iz i = 0; i < body.len;) {
        if (body[i] != '$') {
            putbyte(&b, body[i++]);
            continue;
        }
        iz e = i + 1;
        for (; e<body.len && identchar(body[e]); e++) {}
        Value *v = rawlookup(sh, span(body.data+i+1, body.data+e));
        if (v && (v->attrs & V_NAMEREF)) return {};
        Got g = getvalue(sh, a, v);
        if (!g.set && sh->opt[O_NOUNSET]) return {};  // full path reports it
        print(&b, g.value);
        i = e;
    }
    return finish(&b);
}

// Whether bash expands arithmetic text as a word (expand_arith_string):
// only text with a $, ` or ~ in it. Other text only loses its quotes.
static b32 arithexpands(Str s)
{
    for (iz i = 0; i < s.len; i++) {
        if (s[i]=='$' || s[i]=='`' || s[i]=='~') return 1;
    }
    return 0;
}

// A double-quoted part as bash's string_extract_double_quoted takes it:
// \" loses its backslash, even in backquotes, while other escapes and
// the $(...) and ${...} in it stay as they are.
static Str dqextract(Shell *sh, Arena *a, Str s)
{
    if (find(s, "\\\"") < 0) return s;
    Buf b(a, s.len);
    for (iz i = 0; i < s.len;) {
        iz e = i + 1;
        if (s[i]=='\\' && i+1<s.len) {
            e = i + 2;
            i += s[i+1]=='"';
        } else if (s[i]=='$' && i+1<s.len && (s[i+1]=='(' || s[i+1]=='{')) {
            e = skipdollar(sh, a, s, i, 1);
        }
        print(&b, span(s.data+i, s.data+e));
        i = e;
    }
    return finish(&b);
}

// Expand s from byte from on: an assignment word's value is expanded
// as part of the word, which bash's messages name whole.
static void expandtext(X *x, Str s, i32 ctx, iz from = 0)
{
    Shell *sh = x->sh;
    if (ctx & XC_ASSIGNW) {
        ctx &= ~XC_ASSIGNW;
        iz eq = assignment(s, 0);
        if (eq) {
            expandinto(x, takehead(s, eq+1), ctx);
            expandtext(x, s, ctx|XC_ASSIGN, eq+1);
            return;
        }
    }
    b32 dq   = ctx & XC_DQUOTE;
    b32 hd   = ctx & XC_HEREDOC;
    u8  lit  = dq||hd ? XF_QUOTED : ctx&XC_PARAM ? XF_SPLIT : 0;
    if (lit == XF_SPLIT) {
        b32 set;
        ifsvalue(sh, x->a, &set);
        lit |= set ? 0 : XF_UNSET;
    }
    b32 tildeok = !(ctx & (XC_DQUOTE|XC_HEREDOC|XC_ARITH));
    Str outer   = x->text;
    b32 outerdq = x->textdq;
    x->text   = s;
    x->textdq = dq && !hd && !(ctx & (XC_PARAM|XC_ARITH|XC_PROMPT));
    b32 inner   = 0;  // between toggling quotes inside ${...} in quotes
    // Arithmetic text bash expands as a word, where a quoted part is a
    // word of its own (Q_ARITH), as in a [[ ]] operand (XC_CONDQ)
    b32 aword   = (ctx & XC_ARITH) && ((ctx & XC_CONDQ) || arithexpands(s));

    for (iz i = from; i < s.len;) {
        u8 c = s[i];

        if (tildeok && c=='~') {
            // A tilde prefix: unquoted characters up to / (or : in an
            // assignment value)
            iz e = i + 1;
            b32 plain = 1;
            for (; e < s.len; e++) {
                u8 d = s[e];
                if (d=='/' || ((ctx & XC_ASSIGN) && d==':')) break;
                if (d=='\\' || d=='\'' || d=='"' || d=='$' || d=='`') {
                    plain = 0;
                    break;
                }
            }
            if (plain) {
                b32 ok;
                Str home = tildeprefix(x, span(s.data+i+1, s.data+e), &ok);
                if (ok) {
                    xput(x, home, XF_QUOTED);
                    x->quoted = 1;  // an empty result is still a field
                    i = e;
                    tildeok = 0;
                    continue;
                }
            }
        }
        tildeok = 0;

        if (c=='[' && ((ctx & XC_SUBQ) || aword)) {
            iz e = arithsubscript(x, s, i);
            if (e) {
                i = e;
                continue;
            }
        }

        if (c=='\'' && !dq && !hd) {
            iz e = i + 1;
            for (; e<s.len && s[e]!='\''; e++) {}
            xput(x, span(s.data+i+1, s.data+e), XF_QUOTED);
            x->quoted = 1;
            if (e == i+1) xnull(x);
            i = e<s.len ? e+1 : e;
            continue;
        }

        b32 litdq = (ctx & XC_PROMPT) && !(ctx & XC_PARAM);
        if (c=='"' && (!hd || (ctx & XC_PARAM)) && !litdq) {
            b32 word = !inner && !(ctx & XC_PARAM) && (aword || (ctx & XC_CONDQ));
            if ((dq || hd) && !word) {
                // Inside ${...} in double quotes: quotes toggle, and
                // between them a backslash quotes any character
                inner = !inner;
                i++;
                continue;
            }
            if ((ctx & XC_ARITH) && !word) {
                i++;
                continue;
            }
            // Find the closing quote, skipping nested expansions
            iz e = i + 1;
            for (; e < s.len && s[e] != '"'; e++) {
                if (s[e] == '\\') {
                    e++;
                } else if (s[e]=='$' && e+1<s.len && (s[e+1]=='(' || s[e+1]=='{')) {
                    e = skipdollar(sh, x->a, s, e, 1) - 1;
                } else if (s[e] == '`') {
                    iz end = skipbackquote(s, e);
                    e = end<0 ? s.len-1 : end-1;
                }
            }
            Buf  savedata  = x->data;
            iz   before    = x->data.len;
            b32  wasquoted = x->quoted;
            b32  wasempty  = x->atempty;
            x->atempty = 0;
            Str part = span(s.data+i+1, s.data+(e<s.len?e:s.len));
            if (word) part = dqextract(sh, x->a, part);  // its \" is quoting
            Str dqword = x->dqword;
            x->dqword = s;
            expandinto(x, part, (ctx & ~XC_PARAM) | XC_DQUOTE | (word ? XC_CONDQ : 0));
            x->dqword = dqword;
            if (x->atempty && x->data.len==before && x->done.len==0) {
                x->quoted = wasquoted;  // "$@" with no parameters vanishes
            } else if (x->data.len == before) {
                xnull(x);
            } else {
                x->quoted = 1;
            }
            x->atempty = wasempty || x->atempty;
            (void)savedata;
            i = e<s.len ? e+1 : e;
            continue;
        }

        if (c == '\\') {
            if (i+1 == s.len) {
                // Only brace expansion leaves one here. Unquoted it
                // becomes a quoted null; in double quotes it stays.
                if (dq || hd) {
                    xputc(x, '\\', lit|XF_QUOTED);
                } else {
                    x->quoted = 1;
                }
                i++;
                continue;
            }
            u8 n = s[i+1];
            if (n=='$' && (ctx & XC_KEEPDS) && dq && !inner) {
                xputc(x, '\\', XF_QUOTED);
                xputc(x, '$', XF_QUOTED);
                i += 2;
                continue;
            }
            if ((hd || dq) && (!inner || (ctx & XC_ARITH))) {
                // (arithmetic's quotes only go: bash's string_quote_removal)
                b32 special = n=='$' || n=='`' || n=='\\' || n=='\n' ||
                              (n=='"' && (!hd || (ctx & XC_PARAM))) || ((ctx & XC_PARAM) && n=='}');
                if (!special) {
                    xputc(x, '\\', XF_QUOTED);
                    i++;
                    continue;
                }
                if (n != '\n') xputc(x, n, XF_QUOTED);
                i += 2;
                continue;
            }
            xputc(x, n, XF_QUOTED);
            x->quoted = 1;
            i += 2;
            continue;
        }

        if (c == '`') {
            iz e = skipbackquote(s, i);
            if (e<0 && i+1==s.len) {
                xputc(x, c, lit);  // a lone backquote ending the word
                i++;
                continue;
            } else if (e < 0) {
                Arena scratch = *x->a;
                Str   msg = concat(&scratch, "bad substitution: no closing \"`\" in ", cuthead(s, i));
                sh->status = 1;
                reportederror(sh, scratch, msg);
            }
            Str body = span(s.data+i+1, s.data+e-1);
            Str out = runcapture(sh, x->a, backquotebody(x->a, body, dq), 1);
            putvalue(x, out, ctx);
            i = e;
            continue;
        }

        if (c=='$' && i+1<s.len && s[i+1]=='\'' && !dq && !hd && !(ctx & XC_LITANSI)) {
            // $'...' the parser left alone: a pattern in a here-document
            iz e = i + 2;
            for (; e<s.len && s[e]!='\''; e++) {
                if (s[e]=='\\' && e+1<s.len) e++;
            }
            Str t = ansiexpand(x->a, span(s.data+i+2, s.data+e), sh->utf8);
            xput(x, t, XF_QUOTED);
            x->quoted = 1;
            i = e<s.len ? e+1 : e;
            continue;
        }

        if (c=='$' && i+1<s.len && s[i+1]=='"' && !dq && !hd) {
            i++;  // $"..." the parser left alone, as $'...' above
            continue;
        }

        if (c=='$' && i+1<s.len) {
            u8 n = s[i+1];
            if (n=='(' && i+2==s.len) {
                // A bare $( closing the text, as from shell-expand-line
                // or ${x@P}: bash takes it for nothing at all
                i = s.len;
                continue;
            }
            if (n == '(') {
                b32    ended  = 1;
                Lexer *failed = 0;
                iz  e = skipdollar(sh, x->a, s, i, dq||hd, &ended, &failed);
                if (!ended && s[i+2]=='(' && hd) {
                    // an unclosed $(( in a here-document: bash's
                    // extract_delimited_string reports it (elsewhere,
                    // as in ${x@P}, it is nothing)
                    Arena a = *x->a;
                    Str msg = concat(&a, "bad substitution: no closing `)' in ", s);
                    expansionerror(sh, a, msg);
                }
                if (!ended && s[i+2]!='(') {
                    // Parsed only now, as in bash
                    b32 fatal = !(ctx & XC_PROMPT);
                    if (failed && failed->msgs) {
                        comsuberror(sh, failed, fatal);
                    } else {
                        comsubeof(sh, *x->a, cuthead(s, i), hd, fatal);
                    }
                    i = s.len;
                    continue;
                }
                if (isarith(s, i, e)) {
                    Str body = span(s.data+i+3, s.data+(e>=i+5 ? e-2 : e));
                    Str text = arithtext(sh, x->a, body);
                    if (!text.data) text = expandword(x, body, XC_ARITH|XC_DQUOTE);
                    Arith r  = evalarith(sh, x->a, text);
                    if (r.ok) putvalue(x, fmti64(x->a, r.value), ctx);
                } else {
                    Str body = span(s.data+i+2, s.data+(e>i+2 ? e-1 : e));
                    Str out  = runcapture(sh, x->a, body, 0);
                    putvalue(x, out, ctx);
                }
                i = e;
                continue;
            }
            if (n == '{') {
                b32    ended  = 1;
                b32    deep   = 0;
                Lexer *failed = 0;
                iz e = skipdollar(sh, x->a, s, i, dq||hd, &ended, &failed, &deep);
                if (!ended && failed && failed->comsubfail && failed->msgs) {
                    // A command substitution in it that does not parse,
                    // as bash's scan for the end finds it, with all the
                    // text that follows
                    comsuberror(sh, failed, !(ctx & XC_PROMPT));
                }
                // Unclosed (in a here-document), all the rest is in it.
                // Too deep to scan is not unclosed: it goes on as
                // before, to the stack limit.
                b32 unclosed = !ended && !deep;
                Str inner = span(s.data+i+2, s.data+(!unclosed && e>i+2 ? e-1 : e));
                if (inner.len && funsubchar(inner[0])) {
                    // ${ cmd; } and ${| cmd; }: run in the current shell
                    Str out = runcapture(sh, x->a, inner, 2);
                    putvalue(x, out, ctx);
                } else {
                    expandbraced(x, inner, ctx, unclosed);
                }
                i = e;
                continue;
            }
            if (n == '[') {
                // $[expr], the old arithmetic form
                iz e = skipsubscript(s, i+1);
                Str body = span(s.data+i+2, s.data+(e<s.len ? e : s.len));
                Str text = expandword(x, body, XC_ARITH|XC_DQUOTE);
                Arith r  = evalarith(sh, x->a, text);
                if (r.ok) putvalue(x, fmti64(x->a, r.value), ctx);
                i = e<s.len ? e+1 : e;
                continue;
            }
            if (identstart(n)) {
                iz e = i + 1;
                for (; e<s.len && identchar(s[e]); e++) {}
                Str name = span(s.data+i+1, s.data+e);
                Param p = getparam(x, name);
                if (!p.set && !p.list && sh->opt[O_NOUNSET]) unbound(x, name);
                if (p.list) {
                    putlist(x, p.lv, p.ln, p.star, ctx);
                } else {
                    putvalue(x, p.value, ctx);
                }
                i = e;
                continue;
            }
            if (digit(n) || n=='@' || n=='*' || n=='#' || n=='?' || n=='-' ||
                    n=='$' || n=='!') {
                Str name = span(s.data+i+1, s.data+i+2);
                Param p = getparam(x, name);
                if (p.list) {
                    putlist(x, sh->args.v, sh->args.n, p.star, ctx);
                } else {
                    if (!p.set && sh->opt[O_NOUNSET] && n!='@' && n!='*') {
                        unbound(x, concat(x->a, "$", name));
                    }
                    putvalue(x, p.value, ctx);
                }
                i += 2;
                continue;
            }
        }

        if ((c=='<' || c=='>') && i+1<s.len && s[i+1]=='(' && !dq && !hd &&
                !(ctx & (XC_ARITH|XC_NOPSUB))) {
            // Process substitution: the parser kept <(...) only where
            // it is one
            iz  e    = skipdollar(sh, x->a, s, i);
            Str body = span(s.data+i+2, s.data+(e>i+2 ? e-1 : e));
            xput(x, procsubst(sh, x->a, body, c=='>'), XF_QUOTED);
            x->quoted = 1;
            i = e;
            continue;
        }

        if ((ctx & XC_ASSIGN) && !dq && c==':' && i+1<s.len && s[i+1]=='~') {
            xputc(x, c, lit);
            i++;
            tildeok = 1;
            continue;
        }

        // This byte is literal. Batch the following bytes up to anything
        // special in any context, including subscripts and :~ assignments.
        static constexpr ByteStops special("$`'\"\\[<>:~");
        iz beg = i++;
        while (i<s.len && !special.stop[s[i]]) i++;
        if (i==beg+1) xputc(x, c, lit);
        else xput(x, span(s.data+beg, s.data+i), lit);
    }
    x->text   = outer;
    x->textdq = outerdq;
}

// Expand text into x. Views of store memory taken meanwhile stay valid
// while the code they lead to runs, as ${x:(x=5)} or a value that is
// an expression assigning itself: the store is held. Each nested word
// comes through here, so words nested deep enough to exhaust the stack
// kill this level, as by bash's crash, before they overflow it.
static void expandinto(X *x, Str s, i32 ctx)
{
    checkstack(x->sh);
    Store *st = x->sh->store;
    storehold(st);
    expandtext(x, s, ctx);
    storeunhold(st);
}


// Field splitting

// IFS whitespace: any space-class character, as in POSIX 2024
static b32 ifswhite(u8 c)
{
    return c==' ' || (c>='\t' && c<='\r');
}

// The length of the character at s[i]: in a UTF-8 locale a valid
// sequence, else (and for an invalid byte) one byte.
static iz charlen(Str s, iz i, b32 utf8)
{
    if (!utf8 || s[i]<0x80) return 1;
    iz j = i;
    utf8strict(s, &j);
    return j - i;
}

// Does the character at i split? IFS is taken a character at a time,
// as bash in a multibyte locale: € in IFS splits on the whole of it,
// and a lone byte of IFS never inside a valid character.
// The length of the IFS character at s[i], else 0. A byte below 0x80
// (or any byte outside UTF-8) can only be a one-byte IFS character,
// so only a multibyte character needs the comparison.
static iz ifsmatch(Str ifs, Str s, iz i, b32 utf8)
{
    u8 b = s[i];
    if (!utf8 || b<0x80) {
        for (iz k = 0; k < ifs.len; k++) {
            if (ifs[k] == b) return 1;
        }
        return 0;
    }
    iz  n = charlen(s, i, utf8);
    Str c = {s.data+i, n};
    for (iz k = 0; k < ifs.len;) {
        iz m = charlen(ifs, k, utf8);
        if (Str{ifs.data+k, m} == c) return n;
        k += m;
    }
    return 0;
}

static b32 isdelim(XField *f, Str ifs, iz i, b32 utf8)
{
    if ((f->flags[i] & (XF_SPLIT|XF_QUOTED|XF_KEEP)) != XF_SPLIT) return 0;
    return ifsmatch(ifs, f->data, i, utf8) > 0;
}

static b32 iswhitedelim(XField *f, Str ifs, iz i, b32 utf8)
{
    return isdelim(f, ifs, i, utf8) && ifswhite(f->data[i]);
}

static b32 splitbyte(XField *f, iz i)
{
    return (f->flags[i] & (XF_SPLIT|XF_QUOTED|XF_KEEP)) == XF_SPLIT;
}

// Native mode, as busybox-w32: where an expansion is split, its CR LF
// becomes LF, whatever IFS holds.
static XField dropsplitcr(Arena *a, XField f)
{
    iz n = f.data.len;
    iz k = 0;
    for (; k < n-1; k++) {
        if (f.data[k]=='\r' && f.data[k+1]=='\n' &&
            splitbyte(&f, k) && splitbyte(&f, k+1)) {
            break;
        }
    }
    if (k >= n-1) return f;

    XField r = f;
    r.data  = {alloc<u8>(a, n), 0};
    r.flags = {alloc<u8>(a, n), 0};
    for (iz i = 0; i < n; i++) {
        if (f.data[i]=='\r' && i+1<n && f.data[i+1]=='\n' &&
            splitbyte(&f, i) && splitbyte(&f, i+1)) {
            continue;
        }
        r.data[r.data.len++]   = f.data[i];
        r.flags[r.flags.len++] = f.flags[i];
    }
    return r;
}

static void splitfield(X *x, XField f, Str ifs, Slice<XField> *out)
{
    Arena *a    = x->a;
    b32    utf8 = x->sh->utf8;
    iz n      = f.data.len;
    iz before = out->len;
    iz i      = 0;
    while (i<n && iswhitedelim(&f, ifs, i, utf8)) i++;
    while (i < n) {
        iz start = i;
        while (i<n && !isdelim(&f, ifs, i, utf8)) i += charlen(f.data, i, utf8);
        XField g = {};
        g.data   = span(f.data.data+start, f.data.data+i);
        g.flags  = span(f.flags.data+start, f.flags.data+i);
        g.quoted = 1;
        *out = push(a, *out, g);
        if (i < n) {
            if (iswhitedelim(&f, ifs, i, utf8)) {
                while (i<n && iswhitedelim(&f, ifs, i, utf8)) i++;
                if (i<n && isdelim(&f, ifs, i, utf8)) i += charlen(f.data, i, utf8);
            } else {
                i += charlen(f.data, i, utf8);
            }
            while (i<n && iswhitedelim(&f, ifs, i, utf8)) i++;
        }
    }
    if (out->len==before && f.quoted) {
        XField g = {};
        g.data.data  = f.data.data;
        g.flags.data = f.flags.data;
        g.quoted     = 1;
        *out = push(a, *out, g);
    }
}


// Pathname expansion

static b32 globchar(u8 c, b32 extglob)
{
    return c=='*' || c=='?' || c=='[' || (extglob && (c=='+' || c=='@' || c=='!'));
}

// The field as a pattern, with quoted characters backslash-escaped.
// Returns a null string if it has no unquoted glob characters.
static Str globpattern(Arena *a, XField f, b32 extglob)
{
    // As bash decides: [ counts only with an unquoted ] after it (and
    // no / between), and an unquoted backslash, which can only come
    // from an expansion, protects the next character.
    b32 any  = 0;
    b32 open = 0;
    for (iz i = 0; i<f.data.len && !any; i++) {
        if (f.flags[i] & XF_QUOTED) continue;
        switch (f.data[i]) {
        case '*':
        case '?':  any = 1; break;
        case '[':  open = 1; break;
        case ']':  any = open; break;
        case '/':  open = 0; break;
        case '\\': i++; break;
        case '+':
        case '@':
        case '!':  any = extglob && i+1<f.data.len && f.data[i+1]=='('; break;
        }
    }
    if (!any) return {};
    Buf b(a, 2*f.data.len);
    for (iz i = 0; i < f.data.len; i++) {
        u8 c = f.data[i];
        if ((f.flags[i] & XF_QUOTED) && (globchar(c, 1) || c=='\\' || c==']' ||
                                         c=='(' || c==')' || c=='|' || c=='-' ||
                                         c=='!' || c=='^')) {
            putbyte(&b, '\\');
        } else if (!(f.flags[i] & XF_QUOTED) && c=='\\' && (f.flags[i] & XF_SPLIT)) {
            // a backslash from an unquoted expansion stays a backslash
        }
        putbyte(&b, c);
    }
    return finish(&b);
}

static Slice<Str> glob(Shell *, Arena *, Str pat);  // glob.cpp

static b32 strless(Str *a, Str *b)
{
    return compare(*a, *b) < 0;
}

static Str joinpath(Arena *a, Str dir, Str name)
{
    if (!dir.len) return name;
    Buf b(a, dir.len+name.len+1);
    print(&b, dir);
    if (dir[dir.len-1] != '/') putbyte(&b, '/');
    print(&b, name);
    return finish(&b);
}

// Is a path absolute as cd and PWD take it? In the Windows modes, as
// in Cygwin's bash, a drive ("C:", even "C:x") or either separator.
static b32 isabsolute(Shell *sh, Str path)
{
    if (path.len && path[0]=='/') return 1;
    if (sh->pathmode != PM_POSIX) {
        return (path.len && path[0]=='\\') || hasdrive(path);
    }
    return 0;
}

// The separator of PATH, CDPATH and the like: ';' in native mode,
// where ':' follows a drive letter.
static u8 listsep(Shell *sh)
{
    return sh->pathmode==PM_NATIVE ? ';' : ':';
}

// Does a command name contain a directory part, so PATH is not used?
static b32 haspath(Shell *sh, Str name)
{
    b32 win = sh->pathmode != PM_POSIX;
    for (iz i = 0; i < name.len; i++) {
        if (name[i]=='/' || (win && name[i]=='\\')) return 1;
    }
    return win && hasdrive(name);
}

// The drives' working directories in the =X: entries a parent passed
// (cmd.exe's convention), which cd keeps up to date: canonical, null
// where unknown.
static void drivecwds(Shell *sh, Arena *a, Str *dirs)
{
    for (iz i = 0; i < sh->nbadenv; i++) {
        Str e = sh->badenv[i];
        if (e.len>4 && e[0]=='=' && letter(e[1]) && e[2]==':' && e[3]=='=') {
            Str d = winnorm(a, cuthead(e, 4), "C:/");
            if (d.data && hasdrive(d)) dirs[upcase(e[1])-'A'] = d;
        }
    }
}

// The path context now: the startup mount table with the shell's mode
// and native working directory, and for a drive-relative path ("C:x",
// native mode) the drives' directories.
static PathCtx pathctx(Shell *sh, Arena *a, Str path)
{
    PathCtx c = *sh->paths;
    c.mode    = sh->pathmode;
    c.cwd     = sh->cwd.len ? sh->cwd : c.cwd;  // startup's, before sh->cwd
    c.bashpid = sh->bashpid;
    if (c.mode==PM_NATIVE && hasdrive(path) && (path.len==2 || !pathsep(path[2]))) {
        c.drivecwd = alloc<Str>(a, 26);
        drivecwds(sh, a, c.drivecwd);
    }
    return c;
}

// Resolve a path as the platform will see it (paths.cpp's topath). In
// msys mode a relative path starts from the logical directory, so that
// "dev" in / and "self" in /proc find the virtual files. An msys name
// Win32 would alter (a trailing dot) is made literal with //?/.
static PathRes resolve(Shell *sh, Arena *a, Str path)
{
    PathCtx c = pathctx(sh, a, path);
    if (c.mode==PM_MSYS && path.len && !pathsep(path[0]) && !hasdrive(path)
            && startswith(sh->wd, "/")) {
        path = joinposix(a, sh->wd, slashify(a, path, '/'));
    }
    PathRes r = topath(&c, a, path);
    if (c.mode==PM_MSYS && r.ok && r.kind==PK_FILE && find(path, "dev")>=0
            && pathsep(path[0])) {
        Str p = posixnorm(a, slashify(a, path, '/'));
        if (p=="/dev" || p=="/dev/") {
            r = {};  // the virtual /dev directory
            r.ok   = 1;
            r.kind = PK_DEV;
        }
    }
    if (r.literal && hasdrive(r.native)) {
        r.native = concat(a, "//?/", r.native);
    }
    return r;
}

// The path to give the platform for a file the shell opens or runs:
// absolute, and canonical and native in the Windows modes. A virtual
// file that has no native path comes back as typed, which the platform
// will not find.
static Str absolute(Shell *sh, Arena *a, Str path)
{
    if (sh->pathmode == PM_POSIX) {
        if (isabsolute(sh, path)) return path;
        return joinpath(a, sh->cwd, path.len ? path : Str("."));
    }
    PathRes r = resolve(sh, a, path.len ? path : Str("."));
    return r.native.data ? r.native : path;
}

// bash's full_pathname: a relative path joined to the logical working
// directory, less one leading "./" (sh_makepath's MP_RMDOT)
static Str fullpathname(Shell *sh, Arena *a, Str path)
{
    if (isabsolute(sh, path)) return path;
    if (!isabsolute(sh, sh->wd)) return absolute(sh, a, path);
    if (startswith(path, "./")) path = cuthead(path, 2);
    return joinpath(a, sh->wd, path);
}

// A command lookup can retain the selected file for the imminent spawn.
struct Located {
    Str  native;
    Str  ext;     // extension the lookup appended, if any
    Stat st;
    i32  err;
};

static Stat pathstat(Shell *, Arena, Str, b32, Located * = 0, Arena * = 0);  // exec.cpp

// Is a resolved /proc entry ours: /proc/self or /proc/$$?
static b32 procself(Shell *sh, PathRes r)
{
    return r.num<0 || r.num==sh->pid || r.num==sh->bashpid;
}

// The fixed entries of Cygwin's /proc, as Git Bash lists them
// (msys2-runtime 3.6.9), and which are directories. Of their contents
// the shell has none (notes/issues.md).
static struct { Str name; b32 dir; } procnames[] = {
    {"codesets", 0}, {"cpuinfo", 0}, {"cygdrive", 1}, {"devices", 0},
    {"filesystems", 0}, {"loadavg", 0}, {"locales", 0}, {"meminfo", 0},
    {"misc", 0}, {"mounts", 0}, {"net", 1}, {"partitions", 0},
    {"registry", 1}, {"registry32", 1}, {"registry64", 1}, {"self", 1},
    {"stat", 0}, {"swaps", 0}, {"sys", 1}, {"sysvipc", 1},
    {"uptime", 0}, {"version", 0},
};

// A fixed /proc entry's type, or FT_NONE.
static i32 proctype(Str name)
{
    for (iz i = 0; i < countof(procnames); i++) {
        if (procnames[i].name == name) return procnames[i].dir ? FT_DIR : FT_FILE;
    }
    return FT_NONE;
}

// The working directory a program starts in: in a virtual msys
// directory (/proc), the root; on POSIX, empty for the process's own.
static Str spawncwd(Shell *sh, Arena *a)
{
    if (sh->cwd.len || sh->pathmode==PM_POSIX) return sh->cwd;
    Str root = rootnative(sh->paths);
    return root.len==2 ? concat(a, root, "/") : root;
}

// Record a native directory as its drive's working directory, in the
// =X: entry children inherit.
static void setdrivecwd(Shell *sh, Arena scratch, Str dir)
{
    if (!hasdrive(dir)) return;
    Buf b(&scratch, dir.len+5);
    putbyte(&b, '=');
    putbyte(&b, upcase(dir[0]));
    print(&b, ":=");
    print(&b, slashify(&scratch, dir, '\\'));
    Str e = finish(&b);
    iz  n = sh->nbadenv;
    iz  k = n;
    for (iz i = 0; i < n; i++) {
        Str o = sh->badenv[i];
        if (o.len>3 && o[0]=='=' && upcase(o[1])==e[1] && o[2]==':' && o[3]=='=') k = i;
    }
    if (k<n && sh->badenv[k]==e) return;
    Str *v = (Str *)salloc(sh->store, (n+1)*(iz)sizeof(Str));
    for (iz i = 0; i < n; i++) v[i] = sh->badenv[i];
    v[k] = sclone(sh->store, e);
    sh->badenv  = v;
    sh->nbadenv = k<n ? n : n+1;
}


// Entry points

// After $* with a null IFS (see putlist): only XF_UNSET bytes split.
static b32 unsetonly(Arena *a, XField *f)
{
    b32 any = 0;
    for (iz i = 0; i < f->flags.len; i++) any |= f->flags[i] & XF_UNSET;
    if (!any) return 0;
    Str flags = {alloc<u8>(a, f->flags.len), f->flags.len};
    for (iz i = 0; i < flags.len; i++) {
        u8 c = f->flags[i];
        flags[i] = c&XF_UNSET ? c : c&~XF_SPLIT;
    }
    f->flags = flags;
    return 1;
}

static XField stripnulls(Arena *a, XField f)
{
    iz n = 0;
    for (iz i = 0; i < f.flags.len; i++) n += !(f.flags[i] & XF_NULL);
    if (n == f.flags.len) return f;
    XField r = f;
    r.data  = Str{alloc<u8>(a, n), n};
    r.flags = Str{alloc<u8>(a, n), n};
    for (iz i = 0, j = 0; i < f.flags.len; i++) {
        if (!(f.flags[i] & XF_NULL)) {
            r.data[j]  = f.data[i];
            r.flags[j] = f.flags[i];
            j++;
        }
    }
    return r;
}

static Str fieldstr(XField f)
{
    return f.data;
}

// The name in a word that is exactly $name, ${name}, "$name" or
// "${name}", with a valid identifier (not a special or positional).
struct SimpleParam {
    Str name;
    Str word;    // after the operator
    u8  op;      // 0, '-' or '+'
    b32 colon;   // :- or :+, where empty counts as unset
    b32 quoted;
    b32 ok;
};

// Does the word of ${x:-word} stand for itself: no expansion, quote,
// escape, tilde or brace?
static b32 plainopword(Str s)
{
    for (iz i = 0; i < s.len; i++) {
        u8 c = s[i];
        if (c<' ' || c=='$' || c=='`' || c=='\\' || c=='\'' || c=='"' ||
                c=='~' || c=='{' || c=='}') {
            return 0;
        }
    }
    return 1;
}

// $name or ${name}, perhaps double-quoted, or ${name-word} with any of
// - :- + :+ and a plain word.
static SimpleParam simpleparam(Str s)
{
    SimpleParam r = {};
    if (s.len>=3 && s[0]=='"' && s[s.len-1]=='"') {
        r.quoted = 1;
        s = takehead(cuthead(s, 1), s.len-2);
    }
    if (s.len<2 || s[0]!='$') return r;
    s = cuthead(s, 1);
    if (s[0] == '{') {
        if (s.len<3 || s[s.len-1]!='}') return r;
        s = takehead(cuthead(s, 1), s.len-2);
        iz n = 0;
        for (; n<s.len && identchar(s[n]); n++) {}
        Str rest = cuthead(s, n);
        s = takehead(s, n);
        if (rest.len) {
            r.colon = rest[0] == ':';
            rest    = cuthead(rest, r.colon);
            if (!rest.len || (rest[0]!='-' && rest[0]!='+')) return r;
            r.op   = rest[0];
            r.word = cuthead(rest, 1);
            if (!plainopword(r.word)) return r;
        }
    }
    if (!validident(s)) return r;
    r.name = s;
    r.ok   = 1;
    return r;
}

// Might simpleparam take the word? A quick test for callers that would
// otherwise pay a failed call on every word, as for $((n+1)).
static b32 maybesimple(Str s)
{
    iz i = s.len && s[0]=='"';
    return s.len>i+1 && s[i]=='$' && (s[i+1]=='{' || identstart(s[i+1]));
}

// The value of a word simpleparam takes, its operator applied. Not ok
// for a nameref, or unbound under set -u: the full path handles those.
struct SimpleValue {
    Str value;
    b32 set;
    b32 quoted;
    b32 ok;
};

static SimpleValue simplevalue(Shell *sh, Arena *a, Str text)
{
    SimpleValue r = {};
    SimpleParam p = simpleparam(text);
    if (!p.ok) return r;
    Value *v = rawlookup(sh, p.name);
    if (v && (v->attrs & V_NAMEREF)) return r;
    Got g = getvalue(sh, a, v);
    if (p.op) {
        b32 has = g.set && (!p.colon || g.value.len);
        if (p.op=='+' || !has) {
            g.value = p.op=='-' || has ? p.word : Str("");
        }
        g.set = 1;  // neither form is ever unbound
    }
    if (!g.set && sh->opt[O_NOUNSET]) return r;
    r.value  = g.value;
    r.set    = g.set;
    r.quoted = p.quoted;
    r.ok     = 1;
    return r;
}

// Expand a simple parameter word without the general machinery, when
// the result is plainly at most one field: quoted, or unquoted with no
// byte that splitting or globbing would act on. Returns 0 to decline.
static b32 simpleexpand(Shell *sh, Arena *a, Str text, Slice<Str> *out)
{
    SimpleValue s = simplevalue(sh, a, text);
    if (!s.ok) {
        return 0;
    } else if (!s.set) {
        if (s.quoted) *out = push(a, *out, Str(""));
        return 1;
    }
    if (!s.quoted) {
        if (!s.value.len) return 1;  // unquoted empty: removed
        b32 ifsset;
        Str ifs = ifsvalue(sh, a, &ifsset);
        static constexpr ByteStops usual("*?[(\\\r \t\n");
        u8 custom[256];
        u8 const *stop = usual.stop;
        if (ifs != " \t\n") {
            static constexpr ByteStops fixed("*?[(\\\r");
            __builtin_memcpy(custom, fixed.stop, sizeof(custom));
            for (iz i = 0; i < ifs.len; i++) custom[ifs[i]] = 1;
            stop = custom;
        }
        for (iz i = 0; i < s.value.len; i++) {
            if (stop[s.value[i]]) return 0;
        }
    }
    // Copy: a later statement may release the variable's buffer while
    // the fields live on (a for loop's word list)
    *out = push(a, *out, clone(a, s.value));
    return 1;
}

// Does a backslash in double quotes escape c, rather than stand for
// itself?
static b32 dqescaped(u8 c)
{
    return c=='$' || c=='`' || c=='"' || c=='\\';
}

// A word of literal text, quotes and escapes, holding no expansion, as
// "test\n" or 'a b'c or a\ b: one field, its text with the quoting
// removed. Unquoted text is as literalword allows. A backslash before a
// newline, or before a carriage return outside quotes, declines, as
// does anything else unusual: returns 0.
static b32 quotedliteral(Arena *a, Str s, Str *out)
{
    b32 quotes = 0;
    for (iz i = 0; i < s.len; i++) {
        u8 c = s[i];
        if (c == '\'') {
            for (i++; i<s.len && s[i]!='\''; i++) {}
            if (i == s.len) return 0;
            quotes = 1;
            continue;
        } else if (c == '"') {
            for (i++; i<s.len && s[i]!='"'; i++) {
                if (s[i]=='$' || s[i]=='`') return 0;
                if (s[i] == '\\') {
                    if (i+1==s.len || s[i+1]=='\n') return 0;
                    i++;  // past what it escapes, perhaps a quote
                }
            }
            if (i == s.len) return 0;
            quotes = 1;
            continue;
        } else if (c == '\\') {
            if (i+1==s.len || s[i+1]=='\n' || s[i+1]=='\r') return 0;
            i++;
            quotes = 1;
            continue;
        }
        switch (c) {
        case '$': case '`': case '~':
        case '*': case '?': case '[': case '{': case '}': case '(':
        case ')': case '\r':
            return 0;
        }
    }
    if (!quotes) return 0;
    Buf b(a, s.len);
    for (iz i = 0; i < s.len; i++) {
        u8 c = s[i];
        if (c == '\'') {
            for (i++; s[i] != '\''; i++) putbyte(&b, s[i]);
        } else if (c == '"') {
            for (i++; s[i] != '"'; i++) {
                i += s[i]=='\\' && dqescaped(s[i+1]);
                putbyte(&b, s[i]);
            }
        } else {
            i += c == '\\';
            putbyte(&b, s[i]);
        }
    }
    *out = finish(&b);
    return 1;
}

// A word that looks like an assignment gets tilde expansion after its
// first = and each :, outside posix mode.
static i32 wordctx(Shell *sh, Word *w)
{
    return w->flags&W_ASSIGNMENT && !sh->opt[O_POSIX] ? XC_ASSIGNW : 0;
}

// Expand a list of words into fields, with brace expansion, splitting
// and pathname expansion as the flags allow.
// They go after those in out.
static Slice<Str> expandwords(Shell *sh, Arena *a, Word *words, i32 flags, Slice<Str> out)
{
    b32 braces = sh->opt[O_BRACEEXPAND] && !(flags & XW_NOBRACE);
    b32 split  = !(flags & XW_NOSPLIT);
    b32 doglob = !(flags & XW_NOGLOB) && !sh->opt[O_NOGLOB];
    b32 ifsset;
    b32 extglob = sh->shopt[S_EXTGLOB];

    // Per-text working memory is reused from one text to the next, so
    // that a long brace expansion such as {1..5000} costs little more
    // than its resulting fields: the fields' bytes stay in x->data.
    X            *x      = 0;
    Slice<XField> fields = {};
    Slice<XField> split2 = {};
    for (Word *w = words; w; w = w->next) {
        if (literalword(w->text)) {
            out = push(a, out, w->text);
            continue;
        }
        Str lit;
        if (!(flags & XW_SUBQ) && quotedliteral(a, w->text, &lit)) {
            out = push(a, out, lit);
            continue;
        }
        if (maybesimple(w->text) && simpleexpand(sh, a, w->text, &out)) {
            continue;
        }
        Slice<Str> texts = {};
        if (braces && !(w->flags & W_NOBRACE) && hasbrace(w->text)) {
            texts = braceexpand(a, w->text);
        } else {
            texts = push(a, texts, w->text);
        }
        // As bash, a declaration's assignment that brace expansion
        // changed is an assignment no longer: split, globbed and with
        // no tilde after =
        b32 plain = (flags & XW_ASSIGN) && (w->flags & W_ASSIGNMENT) &&
                    (texts.len>1 || texts[0]!=w->text);
        u32 wflags = plain ? w->flags & ~(W_ASSIGNMENT|W_NOSPLIT|W_NOGLOB) : w->flags;
        b32 wsplit = split || plain;
        b32 wglob  = doglob || (plain && !sh->opt[O_NOGLOB]);
        for (iz t = 0; t < texts.len; t++) {
            if (!x) {
                x = newx(sh, a);
            } else {
                Buf flagbuf = x->flags;
                flagbuf.len = 0;
                *x = X{};
                x->sh    = sh;
                x->a     = a;
                x->data  = Buf(a, 16);
                x->flags = flagbuf;
            }
            x->nosplit = !wsplit || (wflags & W_NOSPLIT);
            x->nullmark = wsplit && !(wflags & W_NOSPLIT);
            // A declaration builtin's assignment argument gets tilde
            // expansion after = even in posix mode
            i32 ctx = flags&XW_ASSIGN && wflags&W_ASSIGNMENT ? XC_ASSIGNW : plain ? 0 : wordctx(sh, w);
            ctx |= flags&XW_SUBQ ? XC_SUBQ : 0;
            expandinto(x, texts[t], ctx);
            fields.len = 0;
            for (iz k = 0; k < x->done.len; k++) {
                fields = push(a, fields, x->done[k]);
            }
            fields = push(a, fields, xfinish(x));

            // Split with IFS as it is now, after any ${IFS=...}
            Str ifs = ifsvalue(sh, a, &ifsset);
            split2.len = 0;
            for (iz k = 0; k < fields.len; k++) {
                XField f = fields[k];
                b32 dosplit = wsplit && !(wflags & W_NOSPLIT);
                Str sifs    = ifs;
                if (dosplit && sh->pathmode==PM_NATIVE) {
                    f = dropsplitcr(a, f);  // even with a null IFS
                }
                if (dosplit && x->splitspace) {
                    dosplit = unsetonly(a, &f);
                    sifs    = " ";
                } else if (!ifs.len) {
                    dosplit = 0;
                }
                if (dosplit) {
                    splitfield(x, f, sifs, &split2);
                } else if (f.data.len || f.quoted) {
                    split2 = push(a, split2, f);
                } else {
                    // unquoted empty: removed
                    b32 any = 0;
                    for (iz j = 0; j < f.flags.len; j++) any |= f.flags[j];
                    (void)any;
                }
            }
            for (iz k = 0; k < split2.len; k++) {
                XField f = x->nullmark ? stripnulls(a, split2[k]) : split2[k];
                Str pat = wglob && !(wflags & W_NOGLOB) ? globpattern(a, f, extglob) : Str{};
                if (pat.data) {
                    if constexpr (LIBMODE) lib_globrefused(sh->os);
                    Slice<Str> m = glob(sh, a, pat);
                    if constexpr (LIBMODE) {
                        // UB_LOUD: a refusal with a reason fails the glob
                        if (i32 e = lib_globrefused(sh->os)) {
                            Str msg = concat3(a, fieldstr(f), ": ", errtext(e));
                            reportederror(sh, *a, msg);
                        }
                    }
                    if (m.len) {
                        for (iz j = 0; j < m.len; j++) out = push(a, out, m[j]);
                        continue;
                    }
                    if (sh->shopt[S_FAILGLOB]) {
                        Str msg = concat(a, "no match: ", fieldstr(f));
                        sh->status = 1;
                        reportederror(sh, *a, msg);
                    }
                    if (sh->shopt[S_NULLGLOB]) continue;
                }
                out = push(a, out, fieldstr(f));
            }
        }
    }
    return out;
}

// The value of a word that is exactly $((...)), when arithtext takes
// its text and the parentheses inside balance, as in $(($n+1)). Then
// expandinto would find the same body. A null string declines.
static Str simplearith(Shell *sh, Arena *a, Str s)
{
    if (s.len<6 || s[0]!='$' || s[1]!='(' || s[2]!='(' ||
            s[s.len-2]!=')' || s[s.len-1]!=')') {
        return {};
    }
    Str body  = takehead(cuthead(s, 3), s.len-5);
    i32 depth = 0;
    for (iz i = 0; i < body.len; i++) {
        depth += body[i] == '(';
        if (body[i]==')' && --depth<0) return {};
    }
    if (depth) return {};
    Str text = arithtext(sh, a, body);
    if (!text.data) return {};
    Arith r = evalarith(sh, a, text);  // returns only when ok
    return fmti64(a, r.value);
}

// Expand a word to a single string, without splitting or globbing.
static Str expandstring(Shell *sh, Arena *a, Str text, i32 ctx = 0)
{
    if (literalword(text)) return text;  // in any context
    if (!(ctx & ~(XC_ASSIGN|XC_ASSIGNW|XC_NOPSUB))) {
        // Where quotes are quotes, a simple arithmetic expansion or
        // parameter is its value (a variable's copied, as the variable
        // may change while the value is in use)
        Str r = simplearith(sh, a, text);
        if (r.data) return r;
        if (maybesimple(text)) {
            SimpleValue s = simplevalue(sh, a, text);
            if (s.ok) return clone(a, s.value);
        }
    }
    X *x = newx(sh, a);
    x->nosplit = 1;
    expandinto(x, text, ctx);
    return finish(&x->data);
}

// Expand a word as a pattern: quoted characters are escaped.
static Str expandpattern(Shell *sh, Arena *a, Str text, i32 ctx = 0)
{
    if (literalword(text)) return text;  // nothing quoted to escape
    X *x = newx(sh, a);
    return expandpat(x, text, ctx);
}

// Is byte k of a field the unquoted character c?
static b32 unquotedat(XField f, iz k, u8 c)
{
    return k<f.data.len && f.data[k]==c && !(f.flags[k] & XF_QUOTED);
}

static b32 erespecial(u8 c)
{
    switch (c) {
    case '.': case '[': case '\\': case '(': case ')': case '*': case '+':
    case '?': case '{': case '|': case '^': case '$':
        return 1;
    }
    return 0;
}

// Expand the right side of =~ as bash's quote_string_for_globbing does
// for a regular expression: a quoted character special in an ERE gets
// a backslash, except inside a bracket expression, where quoted
// characters are left as they are. Its class, equivalence class and
// collating symbol states carry from one bracket to the next, as in
// bash, and a bracket without its ] is rescanned as plain text. A [
// just after a \001 byte opens no bracket (bash sees it quoted).
static Str expandregex(Shell *sh, Arena *a, Str text, i32 ctx = 0)
{
    X *x = newx(sh, a);
    x->nosplit = 1;
    expandinto(x, text, ctx | XC_PATTERN);
    XField f = xfinish(x);
    Str    d = f.data;
    Buf    b(a, d.len*2);
    b32    cclass = 0, equiv = 0, collsym = 0;
    for (iz i = 0; i < d.len; i++) {
        u8  c = d[i];
        b32 q = f.flags[i] & XF_QUOTED;
        if (q) {
            if (erespecial(c)) putbyte(&b, '\\');
            putbyte(&b, c);
            continue;
        }
        if (c!='[' || (i && d[i-1]==1)) {
            putbyte(&b, c);
            continue;
        }

        // Copy a bracket expression through its ], if it has one
        iz mark = b.len;
        iz j    = i + 1;
        putbyte(&b, '[');
        if (unquotedat(f, j, '^')) putbyte(&b, d[j++]);
        if (unquotedat(f, j, ']')) putbyte(&b, d[j++]);
        b32 closed = 0;
        for (; j < d.len; j++) {
            u8 e = d[j];
            if (f.flags[j] & XF_QUOTED) {
                putbyte(&b, e);
            } else if (e == ']') {
                closed = 1;
                break;
            } else if (e=='[' && unquotedat(f, j+1, ':')) {
                print(&b, "[:");
                j++;
                cclass = 1;
            } else if (cclass && e==':' && unquotedat(f, j+1, ']')) {
                print(&b, ":]");
                j++;
                cclass = 0;
            } else if (e=='[' && (unquotedat(f, j+1, '=') || unquotedat(f, j+1, '.'))) {
                putbyte(&b, e);
                putbyte(&b, d[++j]);
                if (d[j] == '=') equiv = 1; else collsym = 1;
                if (unquotedat(f, j+1, ']')) putbyte(&b, d[++j]);
            } else if ((equiv && e=='=' && unquotedat(f, j+1, ']')) ||
                       (collsym && e=='.' && unquotedat(f, j+1, ']'))) {
                putbyte(&b, e);
                putbyte(&b, d[++j]);
                if (e == '=') equiv = 0; else collsym = 0;
            } else {
                putbyte(&b, e);
            }
        }
        if (closed) {
            putbyte(&b, ']');
            i = j;
        } else {
            b.len = mark + 1;  // just the [, and on from there
        }
    }
    return finish(&b);
}

// Expand a here-document body.
static Str expandheredoc(Shell *sh, Arena *a, Str body)
{
    // Unlike a word, quotes and glob characters in the body are literal.
    iz i = 0;
    while (i<body.len && body[i]!='$' && body[i]!='`' && body[i]!='\\') i++;
    if (i==body.len) return body;
    X *x = newx(sh, a, body.len>64 ? body.len : 64);
    x->nosplit = 1;
    expandinto(x, body, XC_HEREDOC);
    return finish(&x->data);
}

// Expand a startup file name, such as BASH_ENV: as in double quotes,
// with " literal.
static Str expandfilename(Shell *sh, Arena *a, Str text)
{
    X *x = newx(sh, a);
    x->nosplit = 1;
    expandinto(x, text, XC_DQUOTE|XC_PROMPT);
    return finish(&x->data);
}

// A leading tilde prefix of a file name, expanded.
static Str tildefilename(Shell *sh, Arena *a, Str name)
{
    if (!name.len || name[0]!='~') return name;
    X  *x      = newx(sh, a);
    Str prefix = cut(cuthead(name, 1), '/').head;
    b32 ok;
    Str home   = tildeprefix(x, prefix, &ok);
    return ok ? concat(a, home, cuthead(name, 1+prefix.len)) : name;
}


// Array assignments

struct Sub {
    i64 idx;
    Str key;
    b32 ok;
};

static void badarraysub(Shell *sh, Arena a, Str word)
{
    skipmsg(&a, word);  // callers build it as they call
    Str msg = concat(&a, word, ": bad array subscript");
    shellerror(sh, a, msg);
    reportexit(sh);
}

// Evaluate the subscript of name[sub] for an assignment: a key if the
// array is associative, else an index, negative ones counting back
// from the end. word is the text for error messages.
// Remove quotes and backslashes, expanding nothing.
static Str unquote(Arena *a, Str s)
{
    Buf b(a, s.len);
    u8  q = 0;
    for (iz i = 0; i < s.len; i++) {
        u8 c = s[i];
        if (c=='\\' && q!='\'' && i+1<s.len) {
            putbyte(&b, s[++i]);
        } else if ((c=='\'' || c=='"') && (!q || q==c)) {
            q = q ? 0 : c;
        } else {
            putbyte(&b, c);
        }
    }
    return finish(&b);
}

static Sub evalsub(Shell *sh, Arena *a, Str name, Str sub, Str word, b32 raw = 0)
{
    Sub    r = {};
    Value *v = lookup(sh, name);
    X     *x = newx(sh, a);
    if (isassoc(v)) {
        r.key = raw ? sub : subkey(x, sub);
        if (!r.key.len) {
            if (word.data) badarraysub(sh, *a, word);
            return r;
        }
        r.ok = 1;
        return r;
    }
    if (!sub.len || allsub(sub)) {
        if (word.data) badarraysub(sh, *a, word);
        return r;
    }
    if (raw) {
        // array_expand_once in a builtin: quotes removed but nothing
        // expanded, then evaluated; an error abandons the command and
        // any -c text, as in bash
        r.idx = evalinteger(sh, a, unquote(a, sub)).value;
    } else {
        r.idx = subindex(x, sub);
    }
    if (r.idx < 0) {
        v = lookup(sh, name);  // the subscript may have run code
        i64 top = v && v->arr ? amax(v->arr) : v && (v->str.data || v->hasnum) ? 0 : -1;
        r.idx = (i64)((u64)r.idx + (u64)top + 1);  // wraps, as bash
        if (r.idx < 0) {
            if (word.data) badarraysub(sh, *a, word);
            return r;
        }
    }
    r.ok = 1;
    return r;
}

static b32 assignelem(Shell *sh, Arena scratch, Str name, Str sub, Str word, Str value, i32 flags)
{
    // A readonly array is reported by the name as written (setelem)
    b32 byref = !(flags & SV_NOREF);
    Str who   = name;
    if (byref) name = arraytarget(sh, scratch, name, &flags);
    if (!name.data) return 0;
    // Copies of what may be a nameref's text: the subscript may run
    // code that frees it, and so may an integer's value, evaluated
    // before a raw key is stored
    name = clone(&scratch, name);
    sub  = clone(&scratch, sub);
    if (!byref) who = name;
    Sub s = evalsub(sh, &scratch, name, sub, word, flags & SV_RAWKEY);
    if (!s.ok) return 0;
    return setelem(sh, scratch, name, s.idx, s.key, value, flags & ~SV_RAWKEY, who);
}

// Assign to NAME or NAME[SUB], the left side of an assignment.
static b32 assignto(Shell *sh, Arena scratch, Str lhs, Str value, i32 flags = 0)
{
    Str name, sub;
    if (splitrefonce(sh, lhs, &name, &sub)) {
        flags |= builtinarg(sh, lhs) ? SV_RAWKEY : 0;
        return assignelem(sh, scratch, name, sub, lhs, value, flags);
    }
    return setvar(sh, scratch, lhs, value, flags);
}

// Split the list of a compound assignment into its words, as written.
static Slice<Str> compoundwords(Shell *sh, Arena *a, Str s)
{
    Slice<Str> r = {};
    iz i = 0;
    for (;;) {
        for (; i<s.len && (s[i]==' ' || s[i]=='\t' || s[i]=='\n'); i++) {}
        if (i == s.len) break;
        if (s[i] == '#') {
            for (; i<s.len && s[i]!='\n'; i++) {}
            continue;
        }
        iz start = i;
        if (s[i] == '[') {
            // A subscript may hold blanks
            iz e = skipsubscript(s, i);
            if (e+1<s.len && (s[e+1]=='=' || (s[e+1]=='+' && e+2<s.len && s[e+2]=='='))) {
                i = e + 1;
            }
        }
        while (i<s.len && s[i]!=' ' && s[i]!='\t' && s[i]!='\n') {
            u8 c = s[i];
            if (c == '\\') {
                i += 2;
            } else if (c == '\'') {
                for (i++; i<s.len && s[i]!='\''; i++) {}
                i++;
            } else if (c=='$' && i+1<s.len && s[i+1]=='\'') {
                for (i += 2; i<s.len && s[i]!='\''; i++) {
                    if (s[i] == '\\') i++;
                }
                i++;
            } else if (c == '"') {
                for (i++; i<s.len && s[i]!='"'; i++) {
                    if (s[i] == '\\') {
                        i++;
                    } else if (s[i]=='$' && i+1<s.len && (s[i+1]=='(' || s[i+1]=='{')) {
                        i = skipdollar(sh, a, s, i, 1) - 1;
                    } else if (s[i] == '`') {
                        iz e = skipbackquote(s, i);
                        i = e<0 ? s.len : e-1;
                    }
                }
                i++;
            } else if (c=='$' && i+1<s.len && (s[i+1]=='(' || s[i+1]=='{')) {
                i = skipdollar(sh, a, s, i);
            } else if (c == '`') {
                iz e = skipbackquote(s, i);
                i = e<0 ? s.len : e;
            } else if ((c=='<' || c=='>') && i+1<s.len && s[i+1]=='(') {
                i32 depth = 0;
                for (i++; i < s.len; i++) {
                    if (s[i] == '(') depth++;
                    if (s[i]==')' && !--depth) break;
                }
                i++;
            } else {
                i++;
            }
        }
        i = i<s.len ? i : s.len;
        r = push(a, r, span(s.data+start, s.data+i));
    }
    return r;
}

struct CItem {      // an element of a compound assignment
    Str word;       // as written, for messages
    Str key;        // the subscript or key, expanded
    Str val;
    u8  hassub;
    u8  append;
    u8  badsub;     // as written: 1 for @ or *, 2 for empty
};

// While the list for a new local expands, the binding it hides shows:
// local -a arr=("${arr[@]}") copies the caller's array. (An escape
// during the expansion leaves the local hidden, which only drops it.)
struct Hidden {
    Var   *var;
    Value *top;
};

static Hidden hidelocal(Shell *sh, Str name, i32 flags)
{
    Hidden r = {};
    if (!(flags & SV_NEWLOCAL)) return r;
    r.var = findvar(sh, name);
    r.top = r.var ? r.var->top : 0;
    if (!r.top) return {};
    r.var->top = r.top->below;
    return r;
}

// What was visible meanwhile is what the local now hides: the code the
// expansion ran may have unset the old binding and freed it.
static void unhide(Hidden h)
{
    if (h.var) {
        h.top->below = h.var->top;
        h.var->top   = h.top;
    }
}

// The table an associative append goes to, looked up again after each
// expansion: code run there (${ cmd; }) may unset or replace the
// variable, and then the rest goes to a table of our own that replaces
// whatever is there at the end. A hidden binding is out of its reach.
static Array *appendtarget(Shell *sh, Arena scratch, Str name, i32 flags, Hidden hid, Array *dst, Array **own)
{
    if (hid.var || *own) return dst;
    Value *v = assignslot(sh, scratch, name, flags|SV_FORCE);
    if (v && v->arr && v->arr->bucket) return v->arr;
    *own = newassoc(sh->store, ASSOC_BUCKETS);
    return *own;
}

// One word of an associative compound assignment, expanded: [key]=value,
// or else (from declare, for xtrace and its message) a bare value.
static CItem assocword(Shell *sh, Arena *a, Str w, b32 decl)
{
    CItem it = {};
    it.word = w;
    iz eq = assignment(w, 1);
    if (!eq) {
        if (decl) it.val = expandstring(sh, a, w, XC_ASSIGN);
        return it;
    }
    Str lhs = takehead(w, eq);
    it.hassub = 1;
    it.append = lhs.len && lhs[lhs.len-1]=='+';
    if (it.append) lhs = cuttail(lhs, 1);
    X *x   = newx(sh, a);
    it.key = subkey(x, span(lhs.data+1, lhs.data+lhs.len-1));
    if (decl || it.key.len) {
        // bash does not expand a bad key's value, except from declare
        it.val = expandstring(sh, a, cuthead(w, eq+1), XC_ASSIGN);
    }
    return it;
}

// Discard the rest of the command after a failed compound assignment.
[[noreturn]] static void compoundfail(Shell *sh)
{
    sh->status = 1;
    escape(sh, ESC_DISCARD);
}

static void traceline(Shell *, Arena, Str);  // exec.cpp

// One word of a declaration's name=(...) as bash's xtrace shows it,
// expanded and requoted: 'value', or ['sub']='value'.
static Str traceitem(Arena *a, b32 hassub, Str sub, b32 append, Str value)
{
    if (!hassub) return singlequote(a, value);
    Str head = concat3(a, "[", singlequote(a, sub), append ? Str("]+=") : Str("]="));
    return concat(a, head, singlequote(a, value));
}

// The xtrace line bash prints as it assigns a declaration's name=(...)
// (declcompound), before the command's own.
static void tracecompound(Shell *sh, Arena *a, Str name, b32 append, Slice<Str> items)
{
    Buf b(a, name.len+64);
    print(&b, name);
    print(&b, append ? Str("+=(") : Str("=("));
    for (iz i = 0; i < items.len; i++) {
        if (i) putbyte(&b, ' ');
        print(&b, items[i]);
    }
    putbyte(&b, ')');
    Str line = finish(&b);
    traceline(sh, *a, line);
}

// The words of name=(...) for an indexed array, every one expanded:
// [sub]=value as an assignment, any other split and globbed.
static Slice<CItem> indexeditems(Shell *sh, Arena *a, Slice<Str> words)
{
    Slice<CItem> items = {};
    for (iz k = 0; k < words.len; k++) {
        Str w  = words[k];
        iz  eq = assignment(w, 1);
        if (eq) {
            CItem it = {};
            Str lhs = takehead(w, eq);
            it.append = lhs.len && lhs[lhs.len-1]=='+';
            if (it.append) lhs = cuttail(lhs, 1);
            it.word   = w;
            Str raw   = span(lhs.data+1, lhs.data+lhs.len-1);
            it.hassub = 1;
            it.badsub = allsub(raw) ? 1 : !raw.len ? 2 : 0;
            // Unlike a[sub]=v, quotes in the subscript are removed.
            // bash then removes them once more, which drops each
            //  (its internal escape) before the next byte. As in
            // bash, the subscript expands with the words, before any
            // is evaluated: [n=1]=a [$n]=b uses the old n.
            X  *x   = newx(sh, a);
            Str sub = expandword(x, raw, 0);
            if (find(sub, "") >= 0) {
                Buf b(a, sub.len);
                for (iz i = 0; i < sub.len; i++) {
                    if (sub[i]==1 && i+1<sub.len) i++;
                    putbyte(&b, sub[i]);
                }
                sub = finish(&b);
            }
            it.key = sub;
            it.val = expandstring(sh, a, cuthead(w, eq+1), XC_ASSIGN);
            items = push(a, items, it);
            continue;
        }
        Word one = {};
        one.text = w;
        Slice<Str> f = expandwords(sh, a, &one, 0);
        for (iz j = 0; j < f.len; j++) {
            CItem it = {};
            it.word = w;
            it.val  = f[j];
            items = push(a, items, it);
        }
    }
    return items;
}

// A declaration's expanded word in a key-value list: [key]=value as
// bash then sees it, requoted and expanded again.
static Str kvword(Arena *a, CItem it)
{
    if (!it.hassub) return it.val;
    Str lhs = concat3(a, "[", it.key, it.append ? Str("]+=") : Str("]="));
    return concat(a, lhs, it.val);
}

// Assign name=(body). From declare (decl 1, or 2 without -A), words in
// messages appear quoted, as bash shows them after requoting, and xtrace
// shows them so.
static b32 assigncompound(Shell *sh, Arena scratch, Str name, Str body, i32 flags, i32 decl = 0)
{
    Arena *a  = &scratch;
    Store *st = sh->store;
    Str    given = name;
    b32    trace = decl && sh->opt[O_XTRACE];
    Slice<Str> traced = {};
    Slice<Str> words = compoundwords(sh, a, body);
    if (!(flags & SV_NOREF)) {
        // A copy: the nameref's value it points into may change while
        // the words expand
        name = arraytarget(sh, scratch, name, &flags, 1);
        if (name.data) name = clone(a, name);
    }
    if (!name.data) compoundfail(sh);

    Var   *var = findvar(sh, name);
    Value *cur = var ? var->top : 0;
    if (flags & SV_GLOBAL) {
        while (cur && cur->depth) cur = cur->below;
    }
    if (cur && (cur->attrs & V_READONLY) && !(flags & SV_FORCE)) {
        // named as written, not as a nameref resolves, as bash
        readonlyerror(sh, scratch, given);
        return 0;
    }
    if (cur && (cur->attrs & V_NOASSIGN)) return 1;
    b32 append = flags & SV_APPEND;
    i32 eflags = (flags & ~SV_APPEND) | SV_FORCE;

    if (!decl && !(flags & SV_NEWLOCAL) && !(cur && cur->arr)) {
        // As bash's find_or_make_array_variable, a plain name=(...)
        // makes or converts the array before its words expand, and an
        // expansion error leaves it so
        Value *val = assignslot(sh, scratch, name, flags|SV_FORCE);
        toarray(sh, val);
        if (!cur) val->arr->isset = 1;
        cur = val;
    }
    if (!(cur && cur->arr && cur->arr->bucket)) {
        // Indexed: expand every word first
        Hidden hid = hidelocal(sh, name, flags);
        Slice<CItem> items = indexeditems(sh, a, words);
        if (trace) {
            for (iz k = 0; k < items.len; k++) {
                CItem it = items[k];
                traced = push(a, traced, traceitem(a, it.hassub, it.key, it.append, it.val));
            }
            tracecompound(sh, a, given, append, traced);
        }
        unhide(hid);
        Value *val = assignslot(sh, scratch, name, flags|SV_FORCE);
        toarray(sh, val);
        if (!append) aclear(st, val->arr);
        val->arr->isset = 1;
        // Indices wrap past the largest, as bash's, to a bad subscript
        i64 ind = append ? (i64)((u64)amax(val->arr) + 1) : 0;
        for (iz k = 0; k < items.len; k++) {
            CItem it = items[k];
            if (it.hassub) {
                if (it.badsub == 1) {
                    shellerror(sh, scratch, concat(a, it.word, ": cannot assign to non-numeric index"));
                    compoundfail(sh);
                }
                if (it.badsub == 2) {
                    badarraysub(sh, scratch, it.word);
                    compoundfail(sh);
                }
                ind = evalarith(sh, a, it.key).value;
                if (ind < 0) {
                    Value *v = lookup(sh, name);
                    ind = (i64)((u64)ind + (u64)(v && v->arr ? amax(v->arr) : -1) + 1);
                }
                if (ind < 0) {
                    badarraysub(sh, scratch, it.word);
                    compoundfail(sh);
                }
            } else if (ind < 0) {
                Str sub = concat3(a, "[", fmti64(a, ind), "]");
                badarraysub(sh, scratch, concat(a, name, sub));
                compoundfail(sh);
            }
            setelem(sh, scratch, name, ind, {}, it.val, eflags|(it.append ? SV_APPEND : 0));
            ind = (i64)((u64)ind + 1);
        }
        assigned(sh, assignslot(sh, scratch, name, flags|SV_FORCE), name, flags|SV_ELEMENT);
        return 1;
    }

    // Associative: build the new table while the old stays visible. An
    // append goes to the live table, its words expanded as they come, so
    // later ones see earlier elements. From declare they all expand first,
    // as bash's, and xtrace shows them before any message.
    Value *val = assignslot(sh, scratch, name, flags|SV_FORCE);
    Array *dst = append ? val->arr : newassoc(st, val->arr->nbuckets);
    Array *own = append ? 0 : dst;
    u32    at  = val->attrs;
    b32    failed = 0;
    Hidden hid = hidelocal(sh, name, flags);
    // From declare every word expands first, as bash's expand_oneword:
    // as an indexed array's (split, globbed, and an empty unquoted one
    // dropped) unless the declaration says -A (decl 2).
    Slice<CItem> items = {};
    b32 kvpair = 0;
    if (decl == 2) {
        items  = indexeditems(sh, a, words);
        kvpair = items.len && !items[0].hassub;
    } else {
        kvpair = words.len && !assignment(words[0], 1) && !startswith(words[0], "[");
        for (iz k = 0; decl && k < words.len; k++) {
            if (!kvpair) {
                items = push(a, items, assocword(sh, a, words[k], 1));
                continue;
            }
            CItem it = {};
            it.word = words[k];
            it.val  = expandstring(sh, a, words[k], XC_ASSIGN);
            items = push(a, items, it);
        }
    }
    if (trace) {
        for (iz k = 0; k < items.len; k++) {
            CItem it = items[k];
            traced = push(a, traced, traceitem(a, it.hassub, it.key, it.append, it.val));
        }
        tracecompound(sh, a, given, append, traced);
    }
    iz n = decl ? items.len : words.len;
    if (kvpair) {
        // key value key value ..., each word expanded as an assignment
        // value is: no splitting, no globbing. As in bash, they expand
        // pair by pair, a bad key reported and its value skipped.
        for (iz k = 0; k < n; k += 2) {
            Str key = decl ? kvword(a, items[k]) : expandstring(sh, a, words[k], XC_ASSIGN);
            if (!key.len) {
                // declare shows the word requoted
                badarraysub(sh, scratch, decl ? singlequote(a, key) : words[k]);
                continue;
            }
            Str v = Str("");
            if (k+1 < n) {
                v = decl ? kvword(a, items[k+1]) : expandstring(sh, a, words[k+1], XC_ASSIGN);
            }
            if (append) dst = appendtarget(sh, scratch, name, flags, hid, dst, &own);
            v = assignedvalue(sh, a, at, {}, v, 0);
            if (append && (at & V_INTEGER)) {
                // the evaluation may have run code too
                dst = appendtarget(sh, scratch, name, flags, hid, dst, &own);
            }
            hput(st, dst, key, sclone(st, v));
        }
    } else {
        for (iz k = 0; k < n; k++) {
            CItem it = decl ? items[k] : assocword(sh, a, words[k], 0);
            if (!it.hassub) {
                Str shown = decl ? singlequote(a, it.val) : it.word;
                Str msg = concat(a, concat3(a, name, ": ", shown),
                                 ": must use subscript when assigning associative array");
                shellerror(sh, scratch, msg);
                failed = 1;
                break;
            }
            Str key = it.key;
            Str v   = it.val;
            if (append) dst = appendtarget(sh, scratch, name, flags, hid, dst, &own);
            if (!key.len) {
                Str shown = it.word;
                if (decl) {
                    shown = concat3(a, "[", singlequote(a, key), "]=");
                    shown = concat(a, shown, singlequote(a, v));
                }
                badarraysub(sh, scratch, shown);
                failed = 1;
                break;
            }
            HItem *t = hfind(dst, key);
            v = assignedvalue(sh, a, at, t ? t->val : Str{}, v, it.append ? SV_APPEND : 0);
            if (append && (at & V_INTEGER)) {
                dst = appendtarget(sh, scratch, name, flags, hid, dst, &own);
            }
            hput(st, dst, key, sclone(st, v));
        }
    }
    unhide(hid);
    val = assignslot(sh, scratch, name, flags|SV_FORCE);
    if (!(val->arr && val->arr->bucket)) {
        // the expansions unset or replaced it
        if (val->arr) {
            afree(st, val->arr);
            val->arr    = 0;
            val->attrs &= ~V_ARRAY;
        }
        toassoc(sh, val, 0);
    }
    if (dst != val->arr) {
        afree(st, val->arr);
        val->arr = dst;
    }
    dst->isset = 1;
    assigned(sh, val, name, flags|SV_ELEMENT);
    if (failed) compoundfail(sh);
    return 1;
}
