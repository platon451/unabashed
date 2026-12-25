// Variables, functions and the environment
//
// A variable is a node in a hash trie in the store, holding a stack of
// bindings: global at the bottom, then one per function that declared
// it local, and temporary bindings from "NAME=value cmd" on top. Lookup
// is a single trie descent whatever the call depth. Bindings are copied
// before modification unless the current subshell level owns them, so
// that the journal only ever records pointer writes.
//
// This is free and unencumbered software released into the public domain.

enum : u32 {  // variable attributes
    V_EXPORT   = 1<<0,
    V_READONLY = 1<<1,
    V_INTEGER  = 1<<2,
    V_LOWER    = 1<<3,
    V_UPPER    = 1<<4,
    V_CAPITAL  = 1<<5,
    V_NAMEREF  = 1<<6,
    V_ARRAY    = 1<<7,
    V_ASSOC    = 1<<8,
    V_TRACE    = 1<<9,
    V_LOCAL    = 1<<10,
    V_TEMP     = 1<<11,  // NAME=value before a builtin or function
    V_NOASSIGN = 1<<12,  // assignments silently do nothing (GROUPS)
    V_EMPTYREF = 1<<13,  // a readonly nameref a failed assignment left
                         // naming "" (bash): +r then does nothing
};

enum : i32 {  // dynamic variables, computed when read
    DYN_NONE, DYN_LINENO, DYN_RANDOM, DYN_SRANDOM, DYN_SECONDS,
    DYN_EPOCHSECONDS, DYN_EPOCHREALTIME, DYN_BASHPID, DYN_BASH_SUBSHELL,
    DYN_FUNCNAME, DYN_BASH_COMMAND, DYN_HISTCMD, DYN_BASH_LINENO,
    DYN_BASH_SOURCE, DYN_BASH_ARGV0, DYN_PIPESTATUS, DYN_UNDERSCORE,
    DYN_BASH_ARGV, DYN_BASH_ARGC, DYN_DIRSTACK, DYN_BASH_ALIASES,
    DYN_BASH_CMDS, DYN_SHELLOPTS, DYN_BASHOPTS, DYN_COMP_WORDBREAKS,
    DYN_GROUPS, DYN_BASH_MONOSECONDS,
};

struct Value {
    Value *below;    // the binding this one shadows
    i32    depth;    // function depth of the binding, 0 for global
    u32    attrs;
    Str    str;      // null data: declared without a value (unless hasnum)
    Array *arr;      // V_ARRAY or V_ASSOC: the elements
    i32    dyn;
    u8     hasnum;   // 1: numeric value in num (str may be null until materialized)
    i64    base;     // DYN_SECONDS: assigned value's offset
    i64    num;      // native i64 when hasnum!=0 (only plain scalars: !dyn && !arr)
};

static Str fmti64(Arena *, i64);

static b32 valisset(Value *v)
{
    return v && (v->str.data || v->hasnum);
}

static Str valstr(Arena *a, Value *v)
{
    return v->hasnum && !v->str.data ? fmti64(a, v->num) : v->str;
}

static Str sclonei64(Store *st, i64 n)
{
    u8  buf[24];
    u8 *end = buf + countof(buf);
    u8 *beg = end;
    i64 t   = n<0 ? n : -n;
    do {
        *--beg = (u8)('0' - t%10);
    } while (t /= 10);
    if (n < 0) *--beg = '-';
    return sclone(st, span(beg, end));
}

// True if s is a canonical decimal i64 that fmti64() reproduces identically
// ("0", or "-?[1-9][0-9]*" fitting in i64).
static b32 parsecani64(Str s, i64 *out)
{
    if (!s.len || s.len > 19) return 0;
    iz  i   = 0;
    b32 neg = 0;
    if (s[0] == '-') {
        neg = 1;
        i   = 1;
        if (i == s.len) return 0;
    }
    u8 d0 = s[i];
    if (d0 == '0') {
        if (neg || s.len != 1) return 0;
        *out = 0;
        return 1;
    }
    if (d0 < '1' || d0 > '9') return 0;
    u64 n = (u64)(d0 - '0');
    for (i++; i < s.len; i++) {
        u8 c = s[i];
        if (c < '0' || c > '9') return 0;
        u64 d = (u64)(c - '0');
        if (n > 922337203685477580ULL) return 0;
        n = n * 10 + d;
    }
    if (neg) {
        if (n > 9223372036854775808ULL) return 0;
        *out = (i64)(0ULL - n);
    } else {
        if (n > 9223372036854775807ULL) return 0;
        *out = (i64)n;
    }
    return 1;
}

static b32 hasvarhook(Str name)
{
    switch (name.len ? name[0] : 0) {
    case '_': case 'B': case 'G': case 'H': case 'I':
    case 'L': case 'O': case 'P': case 'h':
        return 1;
    default:
        return 0;
    }
}

struct Var {
    Var   *child[4];
    Str    name;
    Value *top;
};

// A function body, deep-copied into one store block of its own so that
// redefinition can free it. A body still running, or still in the
// function table of another vproc, is freed when its last reference
// goes.
struct Code {
    Store *store;    // the vproc store holding it
    i32   refs;      // calls in progress, and other vprocs' tables
    b32   dead;      // replaced or unset in its own store's table
    iz    size;      // of the block, for sfree
    Node *body;
    Str   file;      // where it was defined, for messages
    Str   src;       // the same as BASH_SOURCE names it, empty for $0
    i32   line;      // where the definition starts, for declare -F
};

struct Func {
    Func *child[4];
    Str   name;
    Node *body;      // null once unset
    Code *code;
    uz    attrs;     // V_EXPORT V_READONLY V_TRACE, pointer-sized for jwrite
};

static Arith evalarith(Shell *, Arena *, Str);
static i64   histnumber(Shell *);  // history.cpp
static void  keepcmdtext(Shell *, byte *beg, byte *end);
static Arith evalinteger(Shell *, Arena *, Str);
static Arith evalintvalue(Shell *, Arena *, Str);

static b32 validvarname(Str s)
{
    if (!s.len || digit(s[0])) return 0;
    for (iz i = 0; i < s.len; i++) {
        if (!alnum(s[i]) && s[i]!='_') return 0;
    }
    return 1;
}

// May a function by this name go into the environment? As bash: not
// with a slash or an equals sign.
static b32 exportablefunc(Str name)
{
    for (iz i = 0; i < name.len; i++) {
        if (name[i]=='/' || name[i]=='=') return 0;
    }
    return 1;
}

// A restricted shell remembers a command's path only by a name PATH
// finds, as bash: a path with a slash is refused, a name PATH lacks
// not found. Reported by the builtin CMD, if any.
static b32 restrictedhash(Shell *sh, Arena scratch, Str cmd, Str path);

static Var *findvarhash(Shell *sh, Str name, u64 h)
{
    Var *v = sh->vars;
    for (; v; h <<= 2) {
        if (v->name == name) return v;
        v = v->child[h>>62];
    }
    return 0;
}

static Var *findvar(Shell *sh, Str name)
{
    return findvarhash(sh, name, hash(name));
}

static Var *upsertvar(Shell *sh, Str name)
{
    Store *st   = sh->store;
    Var  **slot = &sh->vars;
    for (u64 h = hash(name); *slot; h <<= 2) {
        if ((*slot)->name == name) return *slot;
        slot = &(*slot)->child[h>>62];
    }
    Var *v = (Var *)salloc(st, sizeof(Var));
    v->name = sclone(st, name);
    if (slot == &sh->vars) {
        *slot = v;  // the root lives in the Shell struct, not the store
    } else {
        jset(st, slot, v);
    }
    return v;
}

// The visible binding of a variable itself, or null, even a nameref.
static Value *rawlookup(Shell *sh, Str name)
{
    Var *v = findvar(sh, name);
    return v ? v->top : 0;
}


// Namerefs
//
// A nameref's value names another variable, or an array element, which
// stands in for it wherever the shell reads, assigns or unsets it by
// name. Chains are followed to a depth of 8.

enum { NAMEREF_MAX = 8 };

struct Ref {
    Str    name;     // the variable named at the end, null if none
    Str    sub;      // the element named, when hassub
    b32    hassub;
    Str    lastname; // the last nameref followed, if any
    Value *last;
    b32    loop;     // circular or too deep
    b32    global;   // circular inside a function: the global binding
};

static b32 splitref(Str s, Str *name, Str *sub);

static void refwarning(Shell *sh, Str name, Str msg)
{
    // Any lookup may warn, with no arena at hand, and a pool arena may
    // hold the caller's own data: the store's free end serves, as nothing
    // is allocated from the store until the message is written
    Arena a = sh->store->a;
    Str msg2 = concat3(&a, "warning: ", name, msg);
    shellerror(sh, a, msg2);
}

// Follow the namerefs from name, as bash does: a chain may not come
// back to where it started or name itself, and is at most 8 long.
static Value *globalvalue(Shell *, Str name);

// With global, only global bindings take part, as for declare -g. With
// quiet, a loop is not reported.
static Ref resolveref(Shell *sh, Str name, b32 global = 0, b32 quiet = 0)
{
    Ref    r = {};
    Value *v = global ? globalvalue(sh, name) : rawlookup(sh, name);
    r.name = name;
    for (i32 level = 0; v && (v->attrs & V_NAMEREF); level++) {
        if (level == NAMEREF_MAX) {
            if (!quiet) refwarning(sh, name, ": maximum nameref depth (8) exceeded");
            r.name = {};
            r.loop = 1;
            return r;
        }
        Str t = v->str;
        r.lastname = r.name;
        r.last     = v;
        if (!t.len) {
            r.name = {};
            return r;
        }
        Str rn, rs;
        if (!validvarname(t) && splitref(t, &rn, &rs)) {
            r.name   = rn;
            r.sub    = rs;
            r.hassub = 1;
            return r;
        }
        Value *n = global ? globalvalue(sh, t) : rawlookup(sh, t);
        if (n && (t==name || t==r.name)) {
            if (!quiet) refwarning(sh, name, ": circular name reference");
            r.loop = 1;
            if (sh->funcdepth && n->depth) {
                r.name   = t;
                r.global = 1;
            } else {
                r.name = {};
            }
            return r;
        }
        r.name = t;
        v = n;
    }
    return r;
}

// The binding at the bottom of a variable's stack (the global one).
static Value *globalvalue(Shell *sh, Str name)
{
    Value *v = rawlookup(sh, name);
    while (v && v->depth) v = v->below;
    return v;
}

// The binding of name made at function depth d (0 for global), or null.
static Value *bindingat(Shell *sh, Str name, i32 d)
{
    Value *v = rawlookup(sh, name);
    for (; v && (v->depth>d || (v->attrs & V_TEMP)); v = v->below) {}
    return v && v->depth==d ? v : 0;
}

// Is any binding in this stack a nameref?
static b32 anyref(Value *v)
{
    for (; v; v = v->below) {
        if (v->attrs & V_NAMEREF) return 1;
    }
    return 0;
}

// Where an assignment to name goes, as bash's bind_variable decides.
// A nameref found in a function's scope is followed scope by scope
// toward the global one, so that a chain that loops within a scope
// exceeds the maximum depth instead of being circular, and then the
// global variable of that name is assigned. A nameref without a value
// is itself assigned: the value names its target.
struct Bind {
    Str name;
    Str sub;
    b32 hassub;
    b32 self;      // assign name itself, a nameref
    b32 global;    // the global binding of name
    b32 fail;
    b32 local;     // decided in a function's scope
    i32 depth;     // else the binding of name at this function depth
};

static Bind assignref(Shell *sh, Str name)
{
    Bind   b = {};
    Value *v = rawlookup(sh, name);
    b.name = name;
    for (; v && (v->attrs & V_TEMP); v = v->below) {}
    if (v && v->depth) {
        // found in the scope of function d
        i32 d = v->depth;
        b.local = 1;
        if (!(v->attrs & V_NAMEREF)) return b;
        Value *nv = v;
        Str    nn = name;
        for (i32 c = d; c >= 0; c--) {
            for (i32 level = 1; nv->attrs & V_NAMEREF;) {
                if (++level > NAMEREF_MAX) {
                    refwarning(sh, name, ": maximum nameref depth (8) exceeded");
                    b.global = 1;
                    return b;
                }
                Value *n = nv->str.len ? bindingat(sh, nv->str, c) : 0;
                if (!n) break;
                nn = nv->str;
                nv = n;
            }
            if (!(nv->attrs & V_NAMEREF)) {
                // As bash, the binding seen from the nameref's scope,
                // even when a newer one shadows it
                b.name   = nn;
                b.global = !c;
                b.depth  = c;
                return b;
            }
        }
        // The last nameref names nothing that exists
        Str t = nv->str;
        Str rn, rs;
        if (!t.len) {
            b.name = nn;
            b.self = 1;
        } else if (!validvarname(t) && splitref(t, &rn, &rs)) {
            b.name   = rn;
            b.sub    = rs;
            b.hassub = 1;
        } else {
            b.name   = t;
            b.global = 1;
        }
        return b;
    }
    Value *g = rawlookup(sh, name);
    if (!g || !(g->attrs & V_NAMEREF)) return b;
    if (!g->str.len) {
        b.self = 1;
        return b;
    }
    Ref r = resolveref(sh, name);
    if (r.hassub) {
        b.name   = r.name;
        b.sub    = r.sub;
        b.hassub = 1;
    } else if (r.name.data) {
        b.name   = r.name;
        b.global = r.global;
    } else {
        b.fail = 1;
    }
    return b;
}

// The visible binding of a variable, after namerefs, or null.
static Value *lookup(Shell *sh, Str name)
{
    Value *v = rawlookup(sh, name);
    if (!v || !(v->attrs & V_NAMEREF)) return v;
    Ref r = resolveref(sh, name);
    if (!r.name.data || r.hassub) return 0;
    return r.global ? globalvalue(sh, r.name) : rawlookup(sh, r.name);
}

// A binding the current subshell level may modify in place. The slot is
// the pointer that refers to it, which is updated if a copy is made.
static Value *ownvalue(Shell *sh, Value **slot)
{
    Store *st = sh->store;
    Value *v  = *slot;
    if ((byte *)v >= st->mark) {
        return v;
    }
    Value *c = (Value *)salloc(st, sizeof(Value));
    *c = *v;
    c->str = sclone(st, v->str);
    if (v->arr) c->arr = acopy(st, v->arr, 1);
    jset(st, slot, c);
    return c;
}

static void freevalue(Shell *sh, Value *v)
{
    Store *st = sh->store;
    if ((byte *)v >= st->mark) {
        sfreestr(st, v->str);
        afree(st, v->arr);
        sfree(st, v, sizeof(Value));
    }
}

static i64 dynnow(Shell *sh)
{
    return os_now(sh->os);
}

// The high 64 bits of a 64x64-bit product.
static u64 mulhi64(u64 a, u64 b)
{
    u64 al = a & 0xffffffff, ah = a >> 32;
    u64 bl = b & 0xffffffff, bh = b >> 32;
    u64 ll = al*bl, lh = al*bh, hl = ah*bl;
    u64 mid = (ll>>32) + (lh & 0xffffffff) + (hl & 0xffffffff);
    return ah*bh + (lh>>32) + (hl>>32) + (mid>>32);
}

// Advance the state (the LCG with PCG's 128-bit multiplier), then
// permute it into 64 bits of output.
static u64 pcgnext(Pcg *g)
{
    u64 ml = 0x4385df649fccf645, mh = 0x2360ed051fc65da4;
    u64 hi = mulhi64(g->lo, ml) + g->lo*mh + g->hi*ml;
    u64 lo = g->lo*ml + g->inclo;
    hi += g->inchi + (lo < g->inclo);
    g->lo = lo;
    g->hi = hi;
    u64 x = hi ^ lo;
    i32 r = (i32)(hi >> 58);
    return x>>r | x<<(-r & 63);
}

// PCG's seeding: a starting state, and the stream to follow.
static Pcg pcgseed(u64 state, u64 stream)
{
    Pcg g = {};
    g.inclo = stream<<1 | 1;
    g.inchi = stream >> 63;
    pcgnext(&g);
    u64 lo = g.lo + state;
    g.hi += lo < state;
    g.lo  = lo;
    pcgnext(&g);
    return g;
}

// A generator for this BASHPID's own stream, from the process's random
// base: distinct in every subshell, vproc and process.
static Pcg freshpcg(Shell *sh, u64 salt)
{
    Sched *s = sh->sched;
    if (!s->entropy) s->entropy = os_entropy(sh->os) | 1;
    return pcgseed(s->entropy ^ salt, (u64)sh->bashpid);
}

// RANDOM: 15 bits, from a stream that assigning RANDOM seeds.
static i32 nextrandom(Shell *sh)
{
    if (sh->randompid != sh->bashpid) {
        sh->random    = freshpcg(sh, 0);
        sh->randompid = sh->bashpid;
    }
    return (i32)(pcgnext(&sh->random) >> 49);
}

// SRANDOM: 32 bits, from a stream that cannot be seeded.
static u32 nextsrandom(Shell *sh)
{
    if (sh->srandompid != sh->bashpid) {
        sh->srandom    = freshpcg(sh, 0x5352414e444f4d00);  // "SRANDOM"
        sh->srandompid = sh->bashpid;
    }
    return (u32)(pcgnext(&sh->srandom) >> 32);
}

static Str fmti64(Arena *a, i64 v)
{
    Buf b(a, 24);
    print(&b, v);
    return finish(&b);
}

static void checkstack(Shell *);

static void guardoverflow(void *ctx)
{
    checkstack((Shell *)ctx);
}

// For walking a tree within the shell's own stack limit: past it, this
// level dies as by checkstack.
static Stackguard shellguard(Shell *sh)
{
    Stackguard g = {};
    g.floor    = sh->stackmax ? sh->stacktop-sh->stackmax : 0;
    g.overflow = guardoverflow;
    g.ctx      = sh;
    return g;
}

static Printer *shellprinter(Shell *sh, Arena *a)
{
    Printer *p = newprinter(a);
    p->guard = shellguard(sh);
    return p;
}

// The simple command being run, or the last one, as BASH_COMMAND.
static Str cmdtext(Shell *sh, Arena *a)
{
    if (!sh->cmdnode) return sh->cmdtext.data ? sh->cmdtext : Str("");
    Node n = *sh->cmdnode;
    n.flags &= ~(CMD_INVERT|CMD_TIME|CMD_TIMEPOSIX);
    Printer *p = shellprinter(sh, a);
    printcmd(p, &n);
    return finish(&p->b);
}

// $0, which BASH_ARGV0 may have replaced, unlike the name in messages.
static Str dollar0(Shell *sh)
{
    return sh->argv0.data ? sh->argv0 : sh->name;
}

static Array *dynarray(Shell *, Arena *, Value *);

// The last pipeline's npstat statuses.
static u8 *pstatv(Shell *sh)
{
    return sh->pstatbig ? sh->pstatbig : sh->pstat;
}

// COMP_WORDBREAKS's default, with '@' unless hostname completion is off.
// Native mode leaves out ':', which there follows a drive letter, so
// d:/ completes on D: and not at the root of the current drive (/).
static Str wordbreaks(Shell *sh, b32 at)
{
    Str s = at ? Str(" \t\n\"'@><=;|&(:") : Str(" \t\n\"'><=;|&(:");
    if (sh->pathmode == PM_NATIVE) s.len--;
    return s;
}

// A dynamic variable bash computes when read, keeping the value (a
// scalar with a getter), as opposed to an array over the shell's state.
static b32 dyncellular(i32 dyn)
{
    switch (dyn) {
    case DYN_LINENO:   case DYN_RANDOM:    case DYN_SRANDOM:
    case DYN_SECONDS:  case DYN_EPOCHSECONDS: case DYN_EPOCHREALTIME:
    case DYN_BASHPID:  case DYN_BASH_SUBSHELL: case DYN_BASH_COMMAND:
    case DYN_HISTCMD:  case DYN_BASH_ARGV0: case DYN_COMP_WORDBREAKS:
    case DYN_BASH_MONOSECONDS:
        return 1;
    }
    return 0;
}

static void setdyncell(Shell *sh, i32 dyn, Str value)
{
    Store *st  = sh->store;
    Str    old = sh->dyncell[dyn];
    sh->dyncell[dyn] = value.data ? sclone(st, value) : Str{};
    if ((byte *)old.data >= st->mark) sfreestr(st, old);
}

static Str dyncompute(Shell *sh, Arena *a, Value *v);
static b32 parsei64(Str, i64 *);

static Str dynvalue(Shell *sh, Arena *a, Value *v)
{
    Str s = dyncompute(sh, a, v);
    if (!sh->listing && (v->attrs & V_EXPORT) && dyncellular(v->dyn)) {
        setdyncell(sh, v->dyn, s);
    }
    return s;
}

static Str dyncompute(Shell *sh, Arena *a, Value *v)
{
    switch (v->dyn) {
    case DYN_LINENO:   case DYN_RANDOM:    case DYN_SRANDOM:
    case DYN_SECONDS:  case DYN_EPOCHSECONDS: case DYN_EPOCHREALTIME:
    case DYN_BASHPID:  case DYN_BASH_SUBSHELL: case DYN_BASH_COMMAND:
    case DYN_HISTCMD:  case DYN_BASH_ARGV0: case DYN_COMP_WORDBREAKS:
    case DYN_BASH_MONOSECONDS:
        // bash computes these when read and keeps the value, so a
        // listing shows them valueless until then
        if (sh->listing && !(sh->dynread & (u64)1<<v->dyn)) return {};
        if (sh->listing && v->dyn==DYN_RANDOM) return fmti64(a, sh->lastrandom);
        if (sh->listing && v->dyn==DYN_LINENO) return fmti64(a, sh->lastlineno);
        sh->dynread |= (u64)1<<v->dyn;
        break;
    }
    switch (v->dyn) {
    case DYN_LINENO:        return fmti64(a, sh->lastlineno = sh->line);
    case DYN_RANDOM:        return fmti64(a, sh->lastrandom = nextrandom(sh));
    case DYN_SRANDOM:       return fmti64(a, nextsrandom(sh));
    case DYN_SECONDS:
        return fmti64(a, (dynnow(sh) - sh->start)/1000000000 + v->base);
    case DYN_EPOCHSECONDS:  return fmti64(a, dynnow(sh)/1000000000);
    case DYN_BASH_MONOSECONDS: return fmti64(a, os_monotime(sh->os)/1000000000);
    case DYN_EPOCHREALTIME: {
        i64 t = dynnow(sh);
        Buf b(a, 32);
        print(&b, t/1000000000);
        putbyte(&b, sh->radix ? sh->radix : '.');
        printpad(&b, t/1000%1000000, 6);
        return finish(&b);
    }
    case DYN_BASHPID:       return fmti64(a, sh->bashpid);
    case DYN_BASH_SUBSHELL:
        return fmti64(a, sh->subshell - sh->simplestages + sh->subshelladj);
    case DYN_FUNCNAME:
    case DYN_BASH_LINENO:
    case DYN_BASH_SOURCE:
    case DYN_BASH_ARGV:
    case DYN_BASH_ARGC: {
        Array *r = dynarray(sh, a, v);
        return r->len ? r->e[0].val : Str{};
    }
    case DYN_BASH_COMMAND:  return cmdtext(sh, a);
    case DYN_HISTCMD: {
        // less one while running a command, not while a prompt shows
        b32 prompt = sh->promptkind>=1 && sh->promptkind<=3;
        return fmti64(a, histnumber(sh) - !prompt);
    }
    case DYN_BASH_ARGV0:    return dollar0(sh);
    case DYN_PIPESTATUS:    return fmti64(a, sh->npstat ? pstatv(sh)[0] : 0);
    case DYN_UNDERSCORE:    return sh->lastarg.data ? sh->lastarg : Str("");
    case DYN_COMP_WORDBREAKS:  // as assigned, or else readline's
        return v->str.data ? v->str : wordbreaks(sh, 1);
    case DYN_DIRSTACK:
    case DYN_GROUPS: {
        Array *r = dynarray(sh, a, v);
        return r->len ? r->e[0].val : Str{};
    }
    case DYN_BASH_ALIASES:
    case DYN_BASH_CMDS: {  // as any associative array, the key "0"
        HItem *t = hfind(dynarray(sh, a, v), "0");
        return t ? t->val : Str{};
    }
    case DYN_SHELLOPTS:
    case DYN_BASHOPTS: {
        // the options on, colon-separated, in listing order
        b32  shopt = v->dyn == DYN_BASHOPTS;
        i32  n     = shopt ? (i32)S_COUNT : (i32)O_COUNT;
        Buf b(a, 256);
        for (i32 k = 0; k < n; k++) {
            if (!(shopt ? sh->shopt[k] : sh->opt[k])) continue;
            if (!(shopt ? hasshopt(sh, k) : hasoption(sh, k))) continue;
            if (b.len) putbyte(&b, ':');
            print(&b, shopt ? shoptnames[k] : setoptions[k].name);
        }
        return finish(&b);
    }
    }
    return v->str;
}

struct Got {
    Str value;
    b32 set;
};

static Got getelem(Shell *, Arena *, Str name, Str sub);  // expand.cpp

// A variable's value as a string, computing dynamic ones.
static Got getvalue(Shell *, Arena *, Value *);

static Got getvar(Shell *sh, Arena *a, Str name)
{
    Value *v = rawlookup(sh, name);
    if (v && (v->attrs & V_NAMEREF)) {
        Ref ref = resolveref(sh, name);
        if (ref.hassub) return getelem(sh, a, ref.name, ref.sub);
        v = !ref.name.data ? 0
          : ref.global     ? globalvalue(sh, ref.name)
          :                  rawlookup(sh, ref.name);
    }
    return getvalue(sh, a, v);
}

// A variable's value as the shell reads it for itself, as bash's
// get_string_value: a nameref naming an element reads as unset, its
// subscript never evaluated, so no commands run. Only a dynamic value
// is allocated.
static Got getplain(Shell *sh, Arena *a, Str name)
{
    return getvalue(sh, a, lookup(sh, name));
}

// A binding's value as a string, null when unset.
static Got getvalue(Shell *sh, Arena *a, Value *v)
{
    Got r = {};
    if (!v) return r;
    if (v->dyn) {
        r.value = dynvalue(sh, a, v);
        r.set   = 1;
        if (v->dyn==DYN_FUNCNAME || v->dyn==DYN_BASH_LINENO ||
                v->dyn==DYN_BASH_SOURCE || v->dyn==DYN_BASH_ARGV ||
                v->dyn==DYN_BASH_ALIASES || v->dyn==DYN_BASH_CMDS) {
            r.set = !!r.value.data;
        }
        return r;
    }
    if (v->arr) {
        // $a is ${a[0]}
        Str *e = 0;
        if (v->arr->bucket) {
            HItem *t = hfind(v->arr, "0");
            e = t ? &t->val : 0;
        } else {
            e = aget(v->arr, 0);
        }
        if (e) {
            r.value = *e;
            r.set   = 1;
        }
        return r;
    }
    if (v->hasnum && !v->str.data) {
        r.value = fmti64(a, v->num);
        r.set   = 1;
        return r;
    }
    r.value = v->str;
    r.set   = !!v->str.data;
    return r;
}

// Apply the case-conversion attributes to a value.
// Attribute letters in declare's order, as ${x@a} shows them.
static Str attrletters(Arena *a, u32 attrs)
{
    Buf b(a, 12);
    if (attrs & V_ARRAY)    putbyte(&b, 'a');
    if (attrs & V_ASSOC)    putbyte(&b, 'A');
    if (attrs & V_INTEGER)  putbyte(&b, 'i');
    if (attrs & V_NAMEREF)  putbyte(&b, 'n');
    if (attrs & V_READONLY) putbyte(&b, 'r');
    if (attrs & V_TRACE)    putbyte(&b, 't');
    if (attrs & V_EXPORT)   putbyte(&b, 'x');
    if (attrs & V_CAPITAL)  putbyte(&b, 'c');
    if (attrs & V_LOWER)    putbyte(&b, 'l');
    if (attrs & V_UPPER)    putbyte(&b, 'u');
    return finish(&b);
}

// declare -u, -l and -c: every character raised or lowered, or the
// first raised and the rest lowered (in UTF-8 whole characters).
static Str convertcase(Arena *a, Str s, u32 attrs, b32 utf8)
{
    if (!(attrs & (V_LOWER|V_UPPER|V_CAPITAL)) || !s.len) return s;
    Buf b(a, s.len + 8);
    for (iz i = 0; i < s.len;) {
        iz  beg  = i;
        i32 c    = utf8 ? utf8strict(s, &i) : s[i++];
        b32 up   = (attrs&V_UPPER) || ((attrs&V_CAPITAL) && beg==0);
        i32 t    = c<0 || (!utf8 && c>=0x80) ? c : up ? cpupper(c) : cplower(c);
        if (t == c) {
            print(&b, span(s.data+beg, s.data+i));
        } else {
            u8 enc[4];
            print(&b, Str{enc, utf8 ? utf8encode(enc, t) : (enc[0] = (u8)t, 1)});
        }
    }
    return finish(&b);
}

enum : i32 {  // setvar flags
    SV_APPEND = 1<<0,  // +=
    SV_GLOBAL = 1<<1,  // the bottom binding (declare -g)
    SV_QUIET  = 1<<2,  // no readonly message
    SV_FORCE  = 1<<3,  // ignore readonly (internal updates)
    SV_UNDERTEMP = 1<<4,  // the binding below any temporary ones
    SV_NOREF  = 1<<5,  // name itself, even a nameref
    SV_RAWKEY = 1<<6,  // an associative subscript used as it is
    SV_NEWLOCAL = 1<<7,  // a local just made: lists expand without it
    SV_ATDEPTH  = 1<<8,  // the binding at function depth flags>>16
    SV_NOHOOK   = 1<<9,  // no variable hook: the caller runs its own
    SV_EXPORT   = 1<<10, // also mark V_EXPORT
    SV_ELEMENT  = 1<<11, // an element or list assignment: set -a leaves it
    SV_ASSCALAR = 1<<12, // setelem for a scalar assignment to element 0
    // set -a exports no array through declare name=v, and no indexed one
    // through arithmetic
    SV_ARRAYSTAYS = 1<<13,
    SV_ARITH      = 1<<14,
};

static void varchanged(Shell *, Str name);

// The binding an assignment to v modifies, owned by the current
// subshell level and created unset if needed. Reports and returns null
// for a readonly variable.
static Value *assignvar(Shell *sh, Arena scratch, Var *v, i32 flags)
{
    Store  *st   = sh->store;
    Str     name = v->name;
    Value **slot = &v->top;
    if (flags & SV_GLOBAL) {
        while (*slot && (*slot)->depth) slot = &(*slot)->below;
    } else if (flags & SV_ATDEPTH) {
        while (*slot && (*slot)->depth>flags>>16) slot = &(*slot)->below;
    }
    if (flags & SV_UNDERTEMP) {
        while (*slot && ((*slot)->attrs & V_TEMP)) slot = &(*slot)->below;
    }
    if (*slot && ((*slot)->attrs & V_READONLY) && !(flags & SV_FORCE)) {
        if (!(flags & SV_QUIET)) readonlyerror(sh, scratch, name);
        return 0;
    }
    if (!*slot) {
        Value *n = (Value *)salloc(st, sizeof(Value));
        jset(st, slot, n);
    }
    return ownvalue(sh, slot);
}

// assignvar by name, entering a new name in the table.
static Value *assignslot(Shell *sh, Arena scratch, Str name, i32 flags)
{
    return assignvar(sh, scratch, upsertvar(sh, name), flags);
}

// The string an assignment stores, given the binding's attributes and
// the old value: integer evaluation, += and case conversion. As bash,
// the old value is evaluated first: the new one may assign the
// variable, which frees the old.
static Str assignedvalue(Shell *sh, Arena *scratch, u32 attrs, Str old, Str value, i32 flags)
{
    if (attrs & V_INTEGER) {
        Arena a = *scratch;
        i64 o = 0;
        if (flags & SV_APPEND) {
            Arith r = evalintvalue(sh, &a, old.data ? old : Str("0"));
            o = r.ok ? r.value : 0;
        }
        Arith r = evalintvalue(sh, &a, value);
        i64 n = (i64)((u64)r.value + (u64)o);
        value = fmti64(scratch, n);
    } else if (flags & SV_APPEND) {
        value = concat(scratch, old, value);
    }
    return convertcase(scratch, value, attrs, sh->utf8);
}

static void assigned(Shell *sh, Value *val, Str name, i32 flags = 0)
{
    // As bash, set -a exports what a scalar assignment sets, not what an
    // element or list assignment creates
    if ((sh->opt[O_ALLEXPORT] && !(flags & SV_ELEMENT)) || (flags & SV_EXPORT)) {
        val->attrs |= V_EXPORT;
        if (dyncellular(val->dyn)) {
            if (flags & SV_EXPORT) sh->envvalid &= ~((u32)1 << val->dyn);
            sh->dynexported = 1;
        }
    }
    if (val->attrs & V_EXPORT) {
        sh->exportgen++;
    }
    if ((flags & SV_EXPORT) && name.len==1 && name[0]=='_') {
        sh->lastargdirty = 1;
    }
    if (!(flags & SV_NOHOOK) || name=="_") {
        varchanged(sh, name);  // $_ is no longer dynamic regardless
    }
}

// Free positional parameters that set made (Shell.argsown). An
// expansion viewing them, whose ${ cmd; } runs set, holds the store,
// so they wait for it.
static void freeargs(Store *st, Args own)
{
    for (iz i = 0; i < own.n; i++) sfreestr(st, own.v[i]);
    sfree(st, own.v, (own.n ? own.n : 1)*(iz)sizeof(Str));
}

// Set the bottom of BASH_ARGV from the positional parameters, once:
// when first read by name outside functions, by source outside them,
// or when extdebug is turned on, as bash.
static void initbashargv(Shell *sh)
{
    if (sh->argvinit) return;
    Store *st = sh->store;
    iz     n  = sh->args.n;
    sh->argvbase.v = (Str *)salloc(st, (n ? n : 1)*(iz)sizeof(Str));
    sh->argvbase.n = n;
    for (iz i = 0; i < n; i++) sh->argvbase.v[i] = sclone(st, sh->args.v[i]);
    sh->argvinit = 1;
}

// BASH_ARGV (each frame's arguments, last first) and BASH_ARGC (their
// counts), innermost first: calls made under extdebug, sourced files
// (their arguments under extdebug, else the file's name when given
// none), then the bottom.
static Array *argvarray(Shell *sh, Arena *a, i32 d)
{
    if (!sh->argvinit && sh->listing) {
        Array *r = alloc<Array>(a);  // a listing does not set it up
        r->isset = 1;
        return r;
    }
    // As bash, a read in a function does not set it up either: until
    // then the bottom holds nothing, not even its count
    if (!sh->funcdepth || sh->shopt[S_EXTDEBUG]) initbashargv(sh);
    iz n = 1;
    for (Frame *f = sh->frame; f; f = f->up) n += f->argpushed ? f->args.n+1 : 0;
    for (Srcframe *s = sh->srcframes; s; s = s->up) n += s->argpushed ? s->args.n+1 : 0;
    n += sh->argvbase.n;
    Array *r = alloc<Array>(a);
    r->cap   = n;
    r->e     = alloc<Elem>(a, n);
    r->isset = 1;
    Frame    *f = sh->frame;
    Srcframe *s = sh->srcframes;
    for (;;) {
        Args args   = sh->argvbase;
        b32  pushed = sh->argvinit;
        b32  last   = 0;
        if (s && s->frame==f) {
            args   = s->args;
            pushed = s->argpushed;
            s      = s->up;
        } else if (f) {
            args   = f->args;
            pushed = f->argpushed;
            f      = f->up;
        } else {
            last = 1;
        }
        if (pushed && d==DYN_BASH_ARGC) {
            r->e[r->len].idx = r->len;
            r->e[r->len].val = fmti64(a, args.n);
            r->len++;
        } else if (pushed) {
            for (iz i = args.n-1; i >= 0; i--) {
                r->e[r->len].idx = r->len;
                r->e[r->len].val = args.v[i];
                r->len++;
            }
        }
        if (last) return r;
    }
}

enum { NALIASBUCKETS = 64 };  // bash's alias table

// As bash: no metacharacters, quotes, $, < or >, or slash
static b32 validaliasname(Str name)
{
    for (iz i = 0; i < name.len; i++) {
        switch (name[i]) {
        case ' ': case '\t': case '\n': case '(': case ')': case '<':
        case '>': case ';': case '&': case '|': case '"': case '\'':
        case '\\': case '`': case '$': case '/':
            return 0;
        }
    }
    return 1;
}

// Define an alias, or give it a new value.
static void defalias(Shell *sh, Str name, Str value)
{
    Store  *st   = sh->store;
    Alias **slot = &sh->aliases;
    for (u64 h = hash(name); *slot; h <<= 2) {
        if ((*slot)->name == name) break;
        slot = &(*slot)->child[h>>62];
    }
    if (!*slot) {
        Alias *a = (Alias *)salloc(st, sizeof(Alias));
        a->name = sclone(st, name);
        if (slot == &sh->aliases) *slot = a; else jset(st, slot, a);
    }
    Alias *a = *slot;
    if (!a->value.data) jwrite(st, &a->seq, ++sh->aliasseq);  // new again
    Str v = sclone(st, value);
    if (!v.data) v.data = (u8 *)"";
    jwrite(st, &a->value.data, (uz)v.data);
    jwrite(st, &a->value.len, (uz)v.len);
}

static void undefalias(Shell *sh, Alias *a)
{
    jwrite(sh->store, &a->value.data, 0);
    jwrite(sh->store, &a->value.len, 0);
}

// The defined aliases, oldest first.
static Slice<Alias *> aliasesbyage(Shell *sh, Arena *a)
{
    Slice<Alias *> all = {};
    Alias *stack[256];
    i32 top = 0;
    if (sh->aliases) stack[top++] = sh->aliases;
    while (top) {
        Alias *t = stack[--top];
        if (t->value.data) all = push(a, all, t);
        for (i32 k = 0; k < 4 && top < 252; k++) {
            if (t->child[k]) stack[top++] = t->child[k];
        }
    }
    for (iz k = 1; k < all.len; k++) {
        for (iz j = k; j>0 && all[j]->seq<all[j-1]->seq; j--) {
            Alias *t = all[j]; all[j] = all[j-1]; all[j-1] = t;
        }
    }
    return all;
}

// The directory stack


// Replace the directory stack with v (its strings already in the
// store). It is never changed in place, so that a subshell's changes
// roll back with its copy of the Shell.
static void putdirs(Shell *sh, Str *v, iz n)
{
    Store *st = sh->store;
    Str   *d  = (Str *)salloc(st, (n ? n : 1)*(iz)sizeof(Str));
    for (iz i = 0; i < n; i++) d[i] = v[i];
    sfree(st, sh->dirs, (sh->ndirs ? sh->ndirs : 1)*(iz)sizeof(Str));
    sh->dirs  = d;
    sh->ndirs = n;
}

// Where +N (sign 1) or -N (sign -1) is in the stack as dirs lists it,
// the working directory first: DIR_CWD, an index into sh->dirs, or
// DIR_NONE when out of range.
enum : iz { DIR_CWD = -1, DIR_NONE = -2 };

static iz dirindex(Shell *sh, i64 n, i32 sign)
{
    iz off = sh->ndirs;
    if (sign>0 && !n) return DIR_CWD;
    if (n == off) return sign>0 ? (iz)0 : (iz)DIR_CWD;
    if (n<0 || n>off) return DIR_NONE;
    return sign>0 ? off - (iz)n : (iz)n;
}

// DIRSTACK[n]=value: replaces an entry other than the first
static void setdirelem(Shell *sh, i64 n, Str value)
{
    iz i = dirindex(sh, n, 1);
    if (!n || i<0) return;
    Str *v = (Str *)salloc(sh->store, (sh->ndirs ? sh->ndirs : 1)*(iz)sizeof(Str));
    for (iz k = 0; k < sh->ndirs; k++) v[k] = sh->dirs[k];
    v[i] = sclone(sh->store, value);
    sfree(sh->store, sh->dirs, (sh->ndirs ? sh->ndirs : 1)*(iz)sizeof(Str));
    sh->dirs = v;
}

// The directory ~N, ~+N or ~-N names, or a null string
static Str dirtilde(Shell *sh, Str s)
{
    i32 sign = 1;
    if (s.len && (s[0]=='+' || s[0]=='-')) {
        sign = s[0]=='-' ? -1 : 1;
        s = cuthead(s, 1);
    }
    i64 n = 0;
    s = trim(s);
    b32 ok = s.len > 0;
    for (iz i = 0; i < s.len; i++) ok &= s[i]>='0' && s[i]<='9';
    if (!ok || s.len>18) return {};
    for (iz i = 0; i < s.len; i++) n = n*10 + (s[i] - '0');
    iz i = dirindex(sh, n, sign);
    if (i == DIR_NONE) return {};
    if (i == DIR_CWD) {
        Value *pwd = rawlookup(sh, "PWD");
        return pwd && pwd->str.data ? pwd->str : Str{};
    }
    return sh->dirs[i];
}

// DIRSTACK, BASH_ALIASES and BASH_CMDS, built as bash builds them when
// read: the directory stack (the working directory, then the stack from
// the top), and the alias and command tables walked in bash's bucket
// order into associative arrays of the same size. A listing shows them
// empty, as bash shows the values it built when created.
static Array *tablearray(Shell *sh, Arena *a, i32 d)
{
    Store st = {};
    st.a = *a;  // a scratch store, discarded with the scratch arena
    Array *r = 0;
    if (d == DYN_DIRSTACK) {
        r = newarray(&st);
        Value *pwd = rawlookup(sh, "PWD");
        if (!sh->listing) {
            aput(&st, r, 0, pwd && pwd->str.data ? pwd->str : sh->wd);
            for (iz i = 0; i < sh->ndirs; i++) {
                aput(&st, r, i+1, sh->dirs[sh->ndirs-1-i]);
            }
        }
    } else if (d == DYN_BASH_CMDS) {
        r = newassoc(&st, NHASHCMD);
        for (iz b = 0; sh->cmdhash && !sh->listing && b < NHASHCMD; b++) {
            for (HashCmd *h = sh->cmdhash[b]; h; h = h->next) {
                hput(&st, r, h->name, h->path);
            }
        }
    } else {
        r = newassoc(&st, NALIASBUCKETS);
        Slice<Alias *> all = sh->listing ? Slice<Alias *>{} : aliasesbyage(sh, &st.a);
        // bash's own table, 64 buckets with the newest first in each,
        // is walked into the array, which reverses each chain again
        for (iz b = 0; b < NALIASBUCKETS; b++) {
            for (iz k = all.len-1; k >= 0; k--) {
                if ((hashkey(all[k]->name) & (NALIASBUCKETS-1)) == (u32)b) {
                    hput(&st, r, all[k]->name, all[k]->value);
                }
            }
        }
    }
    *a = st.a;
    r->isset = 1;
    return r;
}

// The elements of FUNCNAME and BASH_LINENO, built in scratch from the
// call frames, with "main" at the bottom when running a script. Null
// for other variables.
static Array *dynarray(Shell *sh, Arena *a, Value *v)
{
    i32 d = v ? v->dyn : 0;
    if (d == DYN_PIPESTATUS) {
        Array *r = alloc<Array>(a);
        r->cap   = sh->npstat;
        r->e     = alloc<Elem>(a, r->cap);
        for (; r->len < sh->npstat; r->len++) {
            r->e[r->len].idx = r->len;
            r->e[r->len].val = fmti64(a, pstatv(sh)[r->len]);
        }
        r->isset = 1;
        return r;
    }
    if (d==DYN_BASH_ARGV || d==DYN_BASH_ARGC) return argvarray(sh, a, d);
    if (d==DYN_DIRSTACK || d==DYN_BASH_ALIASES || d==DYN_BASH_CMDS) {
        return tablearray(sh, a, d);
    }
    if (d == DYN_GROUPS) {
        // empty in a listing until read, as bash fills it in then
        Array *r = alloc<Array>(a);
        r->isset = 1;
        if (sh->listing && !(sh->dynread & (u64)1<<d)) return r;
        sh->dynread |= (u64)1<<d;
        r->cap = r->len = 1;
        r->e   = alloc<Elem>(a);
        r->e[0].val = fmti64(a, sh->gid);
        return r;
    }
    if (d!=DYN_FUNCNAME && d!=DYN_BASH_LINENO && d!=DYN_BASH_SOURCE) return 0;
    // A ${ cmd; } body's frame is not a call here, as in bash
    iz n = 0, nsrc = 0;
    for (Frame *f = sh->frame; f; f = f->up) n += !f->funsub;
    for (Srcframe *s = sh->srcframes; s; s = s->up) nsrc++;
    // FUNCNAME exists only inside functions, then with the sourced
    // files among them ("source")
    nsrc = n || d!=DYN_FUNCNAME ? nsrc : 0;
    b32 script = !sh->cflag && !sh->sflag && !sh->interactive;
    b32 main   = script && (n || d!=DYN_FUNCNAME);
    Array *r = alloc<Array>(a);
    r->cap = n + nsrc + main;
    r->e   = alloc<Elem>(a, r->cap);
    Frame    *f = sh->frame;
    Srcframe *s = nsrc ? sh->srcframes : 0;
    while (f || s) {
        if (f && f->funsub && !(s && s->frame==f)) {
            f = f->up;
            continue;
        }
        r->e[r->len].idx = r->len;
        if (s && (s->frame==f || !f)) {
            // started in this call (or outside any): the newer
            r->e[r->len].val = d==DYN_FUNCNAME   ? Str("source")
                             : d==DYN_BASH_LINENO ? fmti64(a, s->line)
                             :                      s->file;
            s = s->up;
        } else {
            r->e[r->len].val = d==DYN_FUNCNAME   ? f->name
                             : d==DYN_BASH_LINENO ? fmti64(a, f->line)
                             : f->src.len         ? f->src
                             :                      sh->name;
            f = f->up;
        }
        r->len++;
    }
    if (main) {
        r->e[r->len].idx = r->len;
        r->e[r->len].val = d==DYN_FUNCNAME   ? Str("main")
                         : d==DYN_BASH_LINENO ? Str("0")
                         :                      sh->name;
        r->len++;
    }
    r->isset = r->len || d!=DYN_FUNCNAME;
    return r;
}

// A binding's elements: its array, or a dynamic array built in scratch.
static Array *varray(Shell *sh, Arena *a, Value *v)
{
    return !v ? 0 : v->arr ? v->arr : dynarray(sh, a, v);
}

// PIPESTATUS: bash sets it after every pipeline, simple command, (( )),
// [[ ]] and subshell, but not after other compound commands. The
// statuses live in the Shell, so that setting it costs a few stores,
// and the variable is a dynamic array over them. An assignment or unset
// makes it an ordinary variable until the command ends, when bash
// recreates it.
static void restorepstat(Shell *sh)
{
    Store *st = sh->store;
    Var   *v  = upsertvar(sh, "PIPESTATUS");
    sh->pstatdirty = 0;
    if (v->top && v->top->dyn==DYN_PIPESTATUS && !v->top->arr) return;
    if (v->top && !v->top->dyn && !(v->top->attrs & (V_ARRAY|V_ASSOC))) {
        return;  // as bash, a scalar (inherited, or local) stays as it is
    }
    u32 keep = v->top ? v->top->attrs & V_EXPORT : 0;  // bash's array, updated
    while (v->top) {
        Value *t = v->top;
        jset(st, &v->top, t->below);
        freevalue(sh, t);
    }
    Value *n = (Value *)salloc(st, sizeof(Value));
    n->dyn   = DYN_PIPESTATUS;
    n->attrs = V_ARRAY | keep;
    jset(st, &v->top, n);
}

// Room for n new statuses, as bash has no limit on stages. Past the
// Shell's own array they get a fresh store buffer, never one rewritten
// in place: the level around a synchronous subshell gets its buffer
// back as it was, and sfree leaves that one alone.
static u8 *newpstat(Shell *sh, i32 n)
{
    if (sh->pstatdirty) restorepstat(sh);
    if (sh->pstatbig) {
        sfree(sh->store, sh->pstatbig, sh->npstat);
        sh->pstatbig = 0;
    }
    sh->npstat = n;
    if (n <= countof(sh->pstat)) return sh->pstat;
    sh->pstatbig = (u8 *)salloc(sh->store, n);
    return sh->pstatbig;
}

static void setpstat1(Shell *sh)
{
    newpstat(sh, 1)[0] = (u8)sh->status;
}

static void setpstat(Shell *sh, i32 *statuses, i32 n)
{
    u8 *p = newpstat(sh, n);
    for (i32 i = 0; i < n; i++) p[i] = (u8)statuses[i];
}

static b32 assignelem(Shell *, Arena, Str name, Str sub, Str lhs, Str value, i32 flags);
static void hashenter(Shell *, Str name, Str path, uz hits);  // exec.cpp
static Value *setattrs(Shell *, Str name, u32 on, u32 off);

// Can a nameref name this: a variable or an array element? As bash's
// valid_array_reference, a[] names no element.
static b32 validnameref(Str s)
{
    Str rn, rs;
    return validvarname(s) || (splitref(s, &rn, &rs) && rs.len);
}

// The variable an array assignment to name goes to, after namerefs, or
// null after an error. A nameref without a value, given a whole list,
// stops being a nameref; given an element, it is an error, as is a
// list for a nameref to an element. With SV_GLOBAL, the global's.
static Str arraytarget(Shell *sh, Arena scratch, Str name, i32 *flags, b32 list = 0)
{
    b32    global = !!(*flags & SV_GLOBAL);
    Value *v = global ? globalvalue(sh, name) : rawlookup(sh, name);
    if (!v || !(v->attrs & V_NAMEREF)) return name;
    Ref r = resolveref(sh, name, global);
    if (r.hassub) {
        Str msg = concat3(&scratch, "`", r.last->str, "': not a valid identifier");
        builtinerror(sh, scratch, sh->bltname, msg);
        return {};
    } else if (!r.name.data && r.last && !r.last->str.len && list) {
        Str msg = concat3(&scratch, "warning: ", name, ": removing nameref attribute");
        shellerror(sh, scratch, msg);
        Value *nv = setattrs(sh, name, 0, V_NAMEREF);
        nv->str = {};
        return name;
    } else if (!r.name.data && r.last && !r.last->str.len) {
        builtinerror(sh, scratch, sh->bltname, "`': not a valid identifier");
        return {};
    } else if (!r.name.data) {
        return name;
    }
    if (r.global) *flags |= SV_GLOBAL;
    *flags |= SV_NOREF;
    return r.name;
}

// Make an owned binding an indexed array, its value becoming element 0.
static void toarray(Shell *sh, Value *val)
{
    if (val->arr) return;
    Store *st = sh->store;
    val->arr = newarray(st);
    if (val->str.data) {
        aput(st, val->arr, 0, val->str);
        val->arr->isset = 1;
    } else if (val->hasnum) {
        aput(st, val->arr, 0, sclonei64(st, val->num));
        val->arr->isset = 1;
    }
    val->str    = {};
    val->hasnum = 0;
    val->num    = 0;
    val->dyn    = 0;
    val->attrs |= V_ARRAY;
}

// Make an owned binding associative, its value becoming key "0". A new
// variable gets bash's 1024 buckets, a converted one 128.
static void toassoc(Shell *sh, Value *val, b32 fresh)
{
    if (val->arr) return;
    Store *st = sh->store;
    val->arr = newassoc(st, fresh ? ASSOC_BUCKETS : ASSOC_CONVERTED);
    if (val->str.data) {
        hput(st, val->arr, "0", val->str);
        val->arr->isset = 1;
    } else if (val->hasnum) {
        hput(st, val->arr, "0", sclonei64(st, val->num));
        val->arr->isset = 1;
    }
    val->str    = {};
    val->hasnum = 0;
    val->num    = 0;
    val->dyn    = 0;
    val->attrs |= V_ASSOC;
}

// Assign one element of an array: by index, or by key when the array
// is associative. A scalar becomes an indexed array. As bash, a readonly
// array is reported by the name as written (who), not a nameref's target.
static b32 setelem(Shell *sh, Arena scratch, Str name, i64 idx, Str key, Str value,
                   i32 flags = 0, Str who = {})
{
    Store *st  = sh->store;
    if (!who.data) who = name;
    if (!(flags & SV_NOREF)) name = arraytarget(sh, scratch, name, &flags);
    if (!name.data) return 0;
    Var *var = upsertvar(sh, name);
    name = var->name;  // not a nameref's text, which evaluation may free
    Value *val = assignvar(sh, scratch, var, flags|SV_QUIET);
    if (!val) {
        if (!(flags & SV_QUIET)) readonlyerror(sh, scratch, who);
        return 0;
    }
    if (val->attrs & V_NOASSIGN) return 1;
    switch (val->dyn) {
    case DYN_BASH_ALIASES:
        if (!validaliasname(key)) {
            Str msg = concat3(&scratch, "`", key, "': invalid alias name");
            shellerror(sh, scratch, msg);
        } else {
            defalias(sh, key, value);
        }
        return 1;
    case DYN_BASH_CMDS:
        if (restrictedhash(sh, scratch, {}, value)) hashenter(sh, key, value, 0);
        return 1;
        case DYN_DIRSTACK:     setdirelem(sh, idx, value); return 1;
    }
    if (dyncellular(val->dyn)) {
        // As bash, the conversion reads the value anew for element 0,
        // RANDOM's twice
        if (val->dyn == DYN_RANDOM) dynvalue(sh, &scratch, val);
        Str now = dynvalue(sh, &scratch, val);
        Str old = val->str;
        val->str = sclone(st, now);
        if ((byte *)old.data >= st->mark) sfreestr(st, old);
    }
    toarray(sh, val);
    Array *arr = val->arr;
    Str old = {};
    if (arr->bucket) {
        HItem *t = hfind(arr, key);
        if (t) old = t->val;
    } else {
        Str *e = aget(arr, idx);
        if (e) old = *e;
    }
    if (val->attrs & V_INTEGER) {
        value = assignedvalue(sh, &scratch, val->attrs, old, value, flags);
        // The evaluation may have run code that unset the array, made
        // it readonly or assigned it anew: assign to it as it is now
        val = assignvar(sh, scratch, var, flags);
        if (!val) return 0;
        if (val->attrs & V_NOASSIGN) return 1;
        toarray(sh, val);
        arr = val->arr;
    } else {
        value = assignedvalue(sh, &scratch, val->attrs, old, value, flags);
    }
    if (arr->bucket) {
        hput(st, arr, key, sclone(st, value));
    } else {
        aput(st, arr, idx, sclone(st, value));
    }
    arr->isset = 1;
    b32 stays  = (flags & SV_ARRAYSTAYS) ||
                 ((flags & SV_ARITH) && !(val->attrs & V_ASSOC));
    b32 scalar = (flags & SV_ASSCALAR) && !stays;
    assigned(sh, val, name, scalar ? flags : flags|SV_ELEMENT);
    return 1;
}

// Assign a scalar, or element 0 of an array. Reports and returns false
// for a readonly variable.
static b32 setvar(Shell *sh, Arena scratch, Str name, Str value, i32 flags = 0)
{
    Store *st  = sh->store;
    Var   *var = findvar(sh, name);  // entries stay put: kept while name does
    Value *top = var ? var->top : 0;
    if ((flags & SV_GLOBAL) && !(flags & SV_NOREF)) {
        // declare -g: only global namerefs count
        Value *g = globalvalue(sh, name);
        if (g && (g->attrs & V_NAMEREF) && g->str.len) {
            Ref r = resolveref(sh, name, 1);
            if (r.hassub) {
                Str word = concat3(&scratch, r.name, "[", concat(&scratch, r.sub, "]"));
                return assignelem(sh, scratch, r.name, r.sub, word, value, flags|SV_NOREF);
            }
            if (!r.name.data) return 0;
            name = r.name;
            var  = 0;
        }
        flags |= SV_NOREF;
    }
    if (top && !(flags & SV_NOREF) && anyref(top)) {
        Bind b = assignref(sh, name);
        if (b.fail) return 0;
        if (b.hassub) {
            Str    word = concat3(&scratch, b.name, "[", concat(&scratch, b.sub, "]"));
            Value *base = rawlookup(sh, b.name);
            if (base && (base->attrs & V_NAMEREF) && b.local) {
                return assignelem(sh, scratch, b.name, b.sub, word, value, flags);
            } else if (base && (base->attrs & V_NAMEREF)) {
                // a nameref cannot be an array
                Str msg = concat3(&scratch, "warning: ", b.name, ": removing nameref attribute");
                shellerror(sh, scratch, msg);
                Value *nv = setattrs(sh, b.name, 0, V_NAMEREF);
                nv->str = {};
            }
            return assignelem(sh, scratch, b.name, b.sub, word, value, flags|SV_NOREF);
        }
        Value *self = b.self ? rawlookup(sh, b.name) : 0;
        if (self && (self->attrs & V_READONLY) && !(flags & SV_FORCE)) {
            return 0;  // bash finds no variable to assign, and says nothing
        }
        if (b.self && !validnameref(value)) {
            // A nameref without a value: the assignment gives it one
            Str msg = concat3(&scratch, "`", value, "': not a valid identifier");
            builtinerror(sh, scratch, sh->bltname, msg);
            return 0;
        }
        name   = b.name;
        var    = 0;
        flags |= SV_NOREF | (b.global ? SV_GLOBAL : 0);
        flags |= b.depth ? SV_ATDEPTH|b.depth<<16 : 0;
    }
    if (!var) var = upsertvar(sh, name);
    name = var->name;  // not a nameref's text, which evaluation may free
    Value *val = assignvar(sh, scratch, var, flags);
    if (!val) return 0;
    if (val->attrs & V_NOASSIGN) return 1;
    if (val->arr || val->dyn==DYN_BASH_ALIASES || val->dyn==DYN_BASH_CMDS) {
        // BASH_ALIASES=v defines the alias 0, as bash's assign_aliasvar
        return setelem(sh, scratch, name, 0, "0", value, flags|SV_FORCE|SV_ASSCALAR);
    }
    // Plain += can fill the unused tail of an owned store block. Stay
    // in its size class: sfreestr infers the class from the new length.
    if ((flags & SV_APPEND) && !val->dyn && !st->hold && val->str.data &&
            (byte *)val->str.data>=st->mark &&
            !(val->attrs & (V_INTEGER|V_LOWER|V_UPPER|V_CAPITAL|V_NAMEREF))) {
        i32 c = sizeclass(val->str.len);
        if (c<NFREE && (uz)value.len<=((uz)16<<c)-(uz)val->str.len) {
            copybytes(val->str.data+val->str.len, value.data, value.len);
            val->str.len += value.len;
            assigned(sh, val, name, flags);
            return 1;
        }
    }
    Str old = val->dyn && (flags & SV_APPEND) ? dynvalue(sh, &scratch, val) : valstr(&scratch, val);
    b32 ran = val->attrs & V_INTEGER;
    value = assignedvalue(sh, &scratch, val->attrs, old, value, flags);
    i64 n = 0;
    if (val->dyn==DYN_RANDOM || val->dyn==DYN_SECONDS) {
        Arena a = scratch;
        Arith r = evalarith(sh, &a, value);
        n   = r.ok ? r.value : 0;
        ran = 1;
    }
    if (ran) {
        // The evaluation may have run code (a subscript's ${ ...; })
        // that unset the variable, made it readonly or an array: assign
        // the result to it as it is now
        val = assignvar(sh, scratch, var, flags);
        if (!val) return 0;
        if (val->attrs & V_NOASSIGN) return 1;
        if (val->arr) {
            flags = (flags & ~SV_APPEND) | SV_FORCE | SV_ASSCALAR;
            return setelem(sh, scratch, name, 0, "0", value, flags);
        }
    }
    // As bash, most dynamic variables take an assignment through a
    // function of their own (hook), which leaves the environment as it
    // was made and may set the value cell; the others are bound plainly
    // and stay dynamic
    i32 dyn  = val->dyn;
    b32 hook = 1;
    i64 num  = 0;
    if (dyncellular(dyn)) sh->envvalid &= ~((u32)1 << dyn);
    if (dyn==DYN_LINENO || dyn==DYN_BASH_SUBSHELL) {
        if (!parsei64(trim(value), &num)) num = 0;  // valid_number
    }
    if (dyn == DYN_RANDOM) {
        // The same seed gives the same sequence, in this BASHPID
        sh->random    = pcgseed((u64)n, 0);
        sh->randompid = sh->bashpid;
        setdyncell(sh, dyn, fmti64(&scratch, n));
    } else if (dyn == DYN_SECONDS) {
        val->base = n - (dynnow(sh) - sh->start)/1000000000;
        setdyncell(sh, dyn, fmti64(&scratch, n));
    } else if (dyn == DYN_LINENO) {
        // As bash, its line_number, until the simple command ends
        sh->line = (i32)num;
        setdyncell(sh, dyn, fmti64(&scratch, num));
    } else if (dyn == DYN_BASH_SUBSHELL) {
        sh->subshelladj = num - (sh->subshell - sh->simplestages);
    } else if (dyn == DYN_BASH_ARGV0) {
        // $0 follows, and keeps the value if BASH_ARGV0 is unset
        Str prev = sh->argv0;
        sh->argv0 = sclone(st, value);
        if ((byte *)prev.data >= st->mark) sfreestr(st, prev);
    } else if (dyn==DYN_BASHPID || dyn==DYN_EPOCHSECONDS || dyn==DYN_EPOCHREALTIME ||
               dyn==DYN_FUNCNAME || dyn==DYN_BASH_LINENO || dyn==DYN_BASH_SOURCE ||
               dyn==DYN_BASH_ARGV || dyn==DYN_BASH_ARGC) {
        // bash ignores these assignments
    } else if (dyn==DYN_SRANDOM || dyn==DYN_HISTCMD || dyn==DYN_BASH_COMMAND ||
               dyn==DYN_BASH_MONOSECONDS) {
        hook = 0;
        setdyncell(sh, dyn, value);
    } else if (dyn == DYN_COMP_WORDBREAKS) {
        // kept below, in str, which it then reads, as bash's hook does
        // (sv_comp_wordbreaks looks it up)
        setdyncell(sh, dyn, value);
    } else {
        val->dyn = 0;
    }
    old = val->str;
    i64 cnum = 0;
    if (!val->dyn && !val->arr && !(val->attrs & (V_NAMEREF|V_LOWER|V_UPPER|V_CAPITAL)) &&
            parsecani64(value, &cnum)) {
        val->str    = {};
        val->num    = cnum;
        val->hasnum = 1;
    } else {
        val->str    = sclone(st, value);
        val->hasnum = 0;
        val->num    = 0;
    }
    if ((byte *)old.data >= st->mark) {
        sfreestr(st, old);
    }
    u64 gen = sh->exportgen;
    assigned(sh, val, name, flags);
    if (dyn && hook && !(flags & SV_EXPORT)) sh->exportgen = gen;
    return 1;
}

// Fast path for arithmetic assignments to plain scalars, avoiding fmti64 and
// store allocations when the target is an ordinary scalar variable.
static b32 setvarint(Shell *sh, Arena scratch, Str name, i64 num, i32 flags = 0)
{
    if (!(flags & (SV_APPEND|SV_GLOBAL|SV_ATDEPTH|SV_UNDERTEMP))) {
        Store *st  = sh->store;
        Var   *var = findvar(sh, name);
        Value *top = var ? var->top : 0;
        if (!top || (!top->dyn && !top->arr && !anyref(top) &&
                     !(top->attrs & (V_READONLY|V_NAMEREF|V_LOWER|V_UPPER|V_CAPITAL|V_NOASSIGN)))) {
            if (!var) var = upsertvar(sh, name);
            Value *val = top ? ownvalue(sh, &var->top) : (Value *)salloc(st, sizeof(Value));
            if (!top) jset(st, &var->top, val);
            Str old = val->str;
            val->str    = {};
            val->num    = num;
            val->hasnum = 1;
            if ((byte *)old.data >= st->mark) {
                sfreestr(st, old);
            }
            assigned(sh, val, var->name, flags);
            return 1;
        }
    }
    // Format first: the order of argument evaluation is unspecified, and
    // setvar's copy of scratch must not allocate over the text
    Str text = fmti64(&scratch, num);
    return setvar(sh, scratch, name, text, flags);
}

// Set attributes on the visible binding, creating it unset if needed.
// Turning on V_ARRAY or V_ASSOC converts the value.
static Value *setattrs(Shell *sh, Str name, u32 on, u32 off)
{
    Store *st = sh->store;
    Var   *v  = upsertvar(sh, name);
    b32 fresh = !v->top;
    if (!v->top) {
        Value *n = (Value *)salloc(st, sizeof(Value));
        jset(st, &v->top, n);
    }
    Value *val = ownvalue(sh, &v->top);
    if ((on & V_ASSOC) && !val->arr) {
        toassoc(sh, val, fresh);
    } else if ((on & V_ARRAY) && !val->arr && val->dyn!=DYN_PIPESTATUS) {
        toarray(sh, val);
    }
    if ((on & V_NAMEREF) && val->hasnum && !val->str.data) {
        val->str    = sclonei64(st, val->num);
        val->hasnum = 0;
        val->num    = 0;
    }
    val->attrs = (val->attrs | on) & ~off;
    if ((on|off) & V_EXPORT) {
        sh->exportgen++;
    }
    if ((on & V_EXPORT) && dyncellular(val->dyn)) {
        sh->envvalid &= ~((u32)1 << val->dyn);
        sh->dynexported = 1;
    }
    if (name.len==1 && name[0]=='_') {
        sh->lastargdirty = 1;  // readonly _ and the like: see bindlastarg
    }
    return val;
}

// Remove the visible binding. Returns false if it is readonly.
static b32 unsetvar(Shell *sh, Str name, b32 force = 0)
{
    Var *v = findvar(sh, name);
    if (!v || !v->top) return 1;
    Value *top = v->top;
    if ((top->attrs & V_READONLY) && !force) return 0;
    b32 here = top->depth==sh->funcdepth ||
               (sh->shopt[S_LOCALVAR_UNSET] && top->depth<sh->funcdepth);
    if (top->depth && here && !(top->attrs & V_TEMP)) {
        // A local at the current level (or, under localvar_unset, a
        // caller's) stays local, but loses its value
        Value *val = ownvalue(sh, &v->top);
        afree(sh->store, val->arr);
        val->str    = {};
        val->hasnum = 0;
        val->num    = 0;
        val->arr    = 0;
        val->dyn    = 0;
        // As bash, it keeps only an export it took over from a
        // temporary binding (v=t f, where f has local v)
        b32 tempexport = (val->attrs & V_EXPORT) && val->below &&
                         (val->below->attrs & V_TEMP) && (val->below->attrs & V_EXPORT);
        val->attrs &= V_LOCAL | (tempexport ? (u32)V_EXPORT : 0u);
    } else {
        if (top->attrs & V_EXPORT) sh->exportgen++;
        if (dyncellular(top->dyn)) sh->envvalid &= ~((u32)1 << top->dyn);
        jset(sh->store, &v->top, top->below);
        freevalue(sh, top);
    }
    varchanged(sh, name);
    return 1;
}

// Make a variable local to the current function. Returns its binding.
// With inherit (declare -I), it takes the value and attributes it hides.
static Value *makelocal(Shell *sh, Arena *scratch, Str name, b32 inherit = 0)
{
    Store *st = sh->store;
    Var   *v  = upsertvar(sh, name);
    if (v->top && v->top->depth==sh->funcdepth && !(v->top->attrs & V_TEMP)) {
        return ownvalue(sh, &v->top);
    }
    Value *n = (Value *)salloc(st, sizeof(Value));
    n->below = v->top;
    n->depth = sh->funcdepth;
    n->attrs = V_LOCAL;
    Value *t = v->top;
    if (t && (sh->shopt[S_LOCALVAR_INHERIT] || inherit)) {
        n->str    = sclone(st, t->str);
        n->hasnum = t->hasnum;
        n->num    = t->num;
        if (t->arr) n->arr = acopy(st, t->arr, 0);
        n->attrs |= t->attrs & ~(V_READONLY|V_TEMP);
    } else if (t) {
        // As bash: the export attribute carries over, and the value of
        // a temporary binding made for this very call
        n->attrs |= t->attrs & V_EXPORT;
        if ((t->attrs & V_TEMP) && t->depth>=sh->funcdepth) {
            n->str    = sclone(st, t->str);  // or for the declaring builtin
            n->hasnum = t->hasnum;
            n->num    = t->num;
        }
    }
    jset(st, &v->top, n);

    // The list outlives the declaring builtin's scratch: keep it in the
    // store until the function returns
    Frame *f = sh->frame;
    if (f && name=="OPTIND" && !f->optsaved) {
        // As bash, the function's return restores getopts' position
        f->optsaved = 1;
        f->optchar  = sh->optchar;
    }
    if (f) {
        if (f->nlocals == f->caplocals) {
            iz    cap = f->caplocals ? 2*f->caplocals : 8;
            Var **na  = (Var **)salloc(st, cap*(iz)sizeof(Var *));
            for (iz i = 0; i < f->nlocals; i++) na[i] = f->locals[i];
            sfree(st, f->locals, f->caplocals*(iz)sizeof(Var *));
            f->locals    = na;
            f->caplocals = cap;
        }
        f->locals[f->nlocals++] = v;
    }
    (void)scratch;
    return n;
}

// Pop the bindings a returning function made.
static void poplocals(Shell *sh, Frame *f)
{
    for (iz i = f->nlocals-1; i >= 0; i--) {
        Var *v = f->locals[i];
        Value **slot = &v->top;
        while (*slot && (*slot)->depth>sh->funcdepth) {
            slot = &(*slot)->below;  // a deeper binding left behind
        }
        Value *top = *slot;
        if (top && top->depth==sh->funcdepth && !(top->attrs & V_TEMP)) {
            if (top->attrs & V_EXPORT) sh->exportgen++;
            jset(sh->store, slot, top->below);
            freevalue(sh, top);
            varchanged(sh, v->name);
        }
    }
    if (f->optsaved) {
        sh->optchar = f->optchar;
        f->optsaved = 0;
    }
    sfree(sh->store, f->locals, f->caplocals*(iz)sizeof(Var *));
    f->locals    = 0;
    f->nlocals   = 0;
    f->caplocals = 0;
}

// The binding just beneath the temporary binding t, owned, made global
// if there is none (var=x export var).
static Value *belowtemp(Shell *sh, Str name, Value *t)
{
    Store  *st   = sh->store;
    Var    *v    = findvar(sh, name);
    Value **slot = &v->top;
    while (*slot != t) slot = &(*slot)->below;
    slot = &ownvalue(sh, slot)->below;
    if (!*slot) {
        Value *n = (Value *)salloc(st, sizeof(Value));
        jset(st, slot, n);
    }
    return ownvalue(sh, slot);
}

// Push a temporary binding (NAME=value before a builtin or function).
// The variable a temporary binding of name binds: what a nameref names.
static Str tempname(Shell *sh, Str name)
{
    Value *t = rawlookup(sh, name);
    if (!t || !(t->attrs & V_NAMEREF)) return name;
    Ref r = resolveref(sh, name);
    return r.name.data && !r.hassub ? r.name : name;
}

// With noexport, it stays out of the environment (BASH_TRAPSIG).
// As bash (assign_in_env), no temporary binding for the arrays it
// ignores assignments to: neither the command nor a program sees one.
static b32 tempignored(Value *v)
{
    if (!v) return 0;
    i32 d = v->dyn;
    return (v->attrs & V_NOASSIGN) || d==DYN_FUNCNAME || d==DYN_BASH_SOURCE ||
           d==DYN_BASH_LINENO || d==DYN_BASH_ARGV || d==DYN_BASH_ARGC;
}

static b32 pushtemp(Shell *sh, Arena scratch, Str name, Str value, b32 noexport = 0)
{
    Store *st = sh->store;
    name = tempname(sh, name);
    Var   *v  = upsertvar(sh, name);
    if (v->top && (v->top->attrs & V_READONLY)) {
        Str msg = concat(&scratch, name, ": readonly variable");
        shellerror(sh, scratch, msg);
        return 0;
    }
    if (tempignored(v->top)) return 1;
    Value *n = (Value *)salloc(st, sizeof(Value));
    n->below = v->top;
    n->depth = sh->funcdepth + 1;
    // As bash, a new variable exported and nothing more: its value is
    // the text, which only += computed with the old one's attributes
    n->attrs = V_TEMP | (noexport ? 0u : (u32)V_EXPORT);
    jset(st, &v->top, n);
    n->str = sclone(st, value);
    sh->exportgen++;
    varchanged(sh, name);
    return 1;
}

static void poptemp(Shell *sh, Str name)
{
    name = tempname(sh, name);
    Var *v = findvar(sh, name);
    if (!v) return;
    Value **slot = &v->top;
    while (*slot && !((*slot)->attrs & V_TEMP)) slot = &(*slot)->below;
    if (*slot) {
        Value *t = *slot;
        jset(sh->store, slot, t->below);
        freevalue(sh, t);
        sh->exportgen++;
        varchanged(sh, name);
    }
}


// Functions

static Func *findfunc(Shell *sh, Str name)
{
    Func *f = sh->funcs;
    for (u64 h = hash(name); f; h <<= 2) {
        if (f->name == name) return f->body ? f : 0;
        f = f->child[h>>62];
    }
    return 0;
}

static void freecode(Shell *sh, Code *c)
{
    keepcmdtext(sh, (byte *)c, (byte *)c+c->size);
    sfree(c->store, c, c->size);
}

// The function table entry f lets go of its body.
static void releasecode(Shell *sh, Func *f)
{
    Store *st = sh->store;
    Code  *c  = f->code;
    if (!c || (byte *)f<st->mark) {
        return;  // a subshell's change, which rollback reverses
    }
    if (c->store != st) {
        // another vproc's: shared by reference
        if (!--c->refs && c->dead) freecode(sh, c);
    } else if (c->refs) {
        c->dead = 1;
    } else {
        freecode(sh, c);
    }
}

// Copy a body into a block of the size it needs, as nodebytes bounds it
// (counting is cheaper than the trial copy this once made).
static Code *newcode(Shell *sh, Arena, Node *body, i32 line)
{
    // alloc refuses the final object of a full arena, so leave room for
    // one more of the largest type
    Stackguard g = shellguard(sh);
    iz size = (iz)(sizeof(Code) + alignof(Code)) + nodebytes(body, &g) +
              (iz)sizeof(Node) + (iz)sizeof(Redir);
    // As bash 5.3 names its origin: a sourced file, "environment" for
    // an import, "main" when interactive, else $0 (empty)
    Str src = sh->srcname.len ? sh->srcname
            : sh->defsrc.len  ? sh->defsrc
            : sh->interactive ? Str("main")
            :                   Str{};
    // and its messages name a sourced file or the environment, as bash's
    // get_name_for_error takes BASH_SOURCE[0]
    Str file = sh->srcname.len ? sh->srcname : sh->defsrc;
    size += file.len + src.len;

    Arena block = {};
    block.beg = salloc(sh->store, size);
    block.end = block.beg + size;
    Code *c = alloc<Code>(&block);
    c->store = sh->store;
    c->size  = size;
    c->body = copynode(&block, body, &g);
    c->file = clone(&block, file);
    c->src  = clone(&block, src);
    c->line = line;
    return c;
}

static void definefunc(Shell *sh, Arena scratch, Str name, Node *body, i32 line)
{
    Store *st   = sh->store;
    Func **slot = &sh->funcs;
    for (u64 h = hash(name); *slot; h <<= 2) {
        if ((*slot)->name == name) break;
        slot = &(*slot)->child[h>>62];
    }
    Code *code = newcode(sh, scratch, body, line);
    if (!*slot) {
        Func *f = (Func *)salloc(st, sizeof(Func));
        f->name = sclone(st, name);
        f->body = code->body;
        f->code = code;
        if (slot == &sh->funcs) *slot = f; else jset(st, slot, f);
    } else {
        Func *f = *slot;
        releasecode(sh, f);
        jset(st, &f->body, code->body);
        jset(st, &f->code, code);
    }
}

static void unsetfunc(Shell *sh, Str name)
{
    Func *f = sh->funcs;
    for (u64 h = hash(name); f; h <<= 2) {
        if (f->name == name) {
            releasecode(sh, f);
            jset(sh->store, &f->body, (Node *)0);
            jset(sh->store, &f->code, (Code *)0);
            jwrite(sh->store, &f->attrs, 0);
            return;
        }
        f = f->child[h>>62];
    }
}


// Environment

// Take the exported dynamic variables' values for programs, as bash
// makes its environment: only once an exported variable has changed
// since the last time (Shell.dyncell). As bash, the parent does so
// before it starts a program, a pipeline or a command substitution.
static void refreshenv(Shell *sh)
{
    if (sh->envgen == sh->exportgen) return;
    sh->envgen = sh->exportgen;
    if (!sh->dynexported) return;  // nothing to take, as nearly always
    byte  mem[256];  // LINENO and the EPOCH ones
    Arena scratch = {mem, mem+sizeof(mem)};
    static struct { i32 dyn; Str name; } const vars[] = {
        {DYN_LINENO, "LINENO"}, {DYN_RANDOM, "RANDOM"}, {DYN_SRANDOM, "SRANDOM"},
        {DYN_SECONDS, "SECONDS"}, {DYN_EPOCHSECONDS, "EPOCHSECONDS"},
        {DYN_EPOCHREALTIME, "EPOCHREALTIME"}, {DYN_BASHPID, "BASHPID"},
        {DYN_BASH_SUBSHELL, "BASH_SUBSHELL"}, {DYN_BASH_COMMAND, "BASH_COMMAND"},
        {DYN_HISTCMD, "HISTCMD"}, {DYN_BASH_ARGV0, "BASH_ARGV0"},
        {DYN_COMP_WORDBREAKS, "COMP_WORDBREAKS"},
        {DYN_BASH_MONOSECONDS, "BASH_MONOSECONDS"},
    };
    Store *st = sh->store;
    for (iz i = 0; i < countof(vars); i++) {
        i32    dyn = vars[i].dyn;
        Value *v   = lookup(sh, vars[i].name);
        Str    s   = {};
        u32    bit = (u32)1 << dyn;
        if (v && v->dyn==dyn && (v->attrs & V_EXPORT)) {
            b32 regen = dyn==DYN_LINENO || dyn==DYN_EPOCHSECONDS || dyn==DYN_EPOCHREALTIME;
            if (!regen && (sh->envvalid & bit)) continue;
            s = regen ? dynvalue(sh, &scratch, v) : sh->dyncell[dyn];
        }
        sh->envvalid = s.data ? sh->envvalid|bit : sh->envvalid&~bit;
        Str old = sh->envsnap[dyn];
        sh->envsnap[dyn] = s.data ? sclone(st, s) : Str{};
        if ((byte *)old.data >= st->mark) sfreestr(st, old);
    }
}

// declare -x or export: as bash's, which looks the variable up, so
// computes a dynamic one, as the environment will have it.
static void exportread(Shell *sh, Arena scratch, Str name)
{
    Value *v = lookup(sh, name);
    if (v && (v->attrs & V_EXPORT) && dyncellular(v->dyn)) dynvalue(sh, &scratch, v);
}

// Is n a simple command, or a pipeline with one as a stage? bash makes
// the environment before it forks for one.
static b32 simplestage(Node *n)
{
    for (; n->kind==N_CONNECT && n->connector=='|'; n = n->b) {
        if (n->a->kind == N_SIMPLE) return 1;
        if (n->b->flags || n->b->redirs) break;
    }
    return n->kind == N_SIMPLE;
}

// A command's temporary bindings are gone: as bash's parent drops its
// temporary environment, the environment is made again, though not
// for a function's.
static void disposedtemps(Shell *sh)
{
    sh->exportgen++;
    refreshenv(sh);
}

static void collectexports(Shell *sh, Var *v, Arena *a, Slice<Str> *out)
{
    if (!v) return;
    // A local declared without a value hides nothing from programs: as
    // bash, the binding it shadows is the one they get
    Value *t = v->top;
    while (t && t->depth && !t->str.data && !t->hasnum && !t->dyn && !t->arr) t = t->below;
    b32 cell = t && dyncellular(t->dyn);
    if (cell && !sh->envsnap[t->dyn].data) t = 0;  // never read: none
    if (t && (t->attrs & V_EXPORT) && (t->str.data || t->hasnum || t->dyn) && !(t->attrs & (V_ARRAY|V_ASSOC))) {
        Str val = cell ? sh->envsnap[t->dyn] : t->dyn ? dynvalue(sh, a, t) : valstr(a, t);
        Buf b(a, v->name.len + val.len + 1);
        print(&b, v->name);
        putbyte(&b, '=');
        print(&b, val);
        *out = push(a, *out, finish(&b));
    }
    for (i32 i = 0; i < 4; i++) {
        collectexports(sh, v->child[i], a, out);
    }
}

// Exported functions, as bash passes them: BASH_FUNC_name%%=() {...}
static void exportfuncs(Func *f, Arena *a, Slice<Str> *out, Stackguard g)
{
    if (!f) return;
    if (f->body && (f->attrs & V_EXPORT)) {
        Str text = printfunction(a, {}, f->body, 0, g);
        // bash joins the first body line to the brace
        Str head = "() \n{ \n";
        if (startswith(text, head)) {
            text = cuthead(text, head.len);
            iz i = 0;
            while (i<text.len && text[i]==' ') i++;
            text = concat(a, "() {  ", cuthead(text, i));
        }
        Buf b(a, f->name.len + text.len + 13);
        print(&b, "BASH_FUNC_");
        print(&b, f->name);
        print(&b, "%%=");
        print(&b, text);
        *out = push(a, *out, finish(&b));
    }
    for (i32 i = 0; i < 4; i++) {
        exportfuncs(f->child[i], a, out, g);
    }
}

// The environment for a child process, sorted by name.
static Slice<Str> makeenv(Shell *sh, Arena *a)
{
    Slice<Str> env = {};
    refreshenv(sh);
    collectexports(sh, sh->vars, a, &env);
    for (iz i = 0; i < sh->nbadenv; i++) env = push(a, env, sh->badenv[i]);
    if (!sh->restricted) exportfuncs(sh->funcs, a, &env, shellguard(sh));  // as bash
    sort(env.data, env.len, exportless, *a);
    return env;
}
