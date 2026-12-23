// Vprocs and pipelines
//
// A fiber vproc runs shell code concurrently with its parent: every
// shell stage of a pipeline but the last. It owns a deep copy of the
// parent's state, made by vproccopy: the Shell, a store of its own
// holding the variables, arrays, function table, aliases, remembered
// commands and positional parameters, the call frames, the command it
// runs, and its open files. No store memory is shared between live
// vprocs. Function bodies (Code) are shared by reference count.
//
// A pipeline creates every stage first: in-memory Pipes connect shell
// stages, OS pipes connect stages next to a likely external command.
// Stages but the last start as fiber vprocs; the last runs on the
// current stack, in a synchronous subshell unless lastpipe applies.
// The pipeline then joins every stage. See notes/m3a.md.
//
// This is free and unencumbered software released into the public domain.

// Memory for a fiber vproc, pooled in the Sched and reused.
struct Vproc {
    Vproc *next;          // free list
    Arena  perm;          // the Shell, its frames and node: reset per use
    byte  *permbase;
    Store  store;         // the vproc's store
    byte  *storebase;
    Pooled *pool[NPOOL];  // scratch arenas by depth, kept across uses
    Shell *sh;
    Node  *node;          // what it runs, or else
    Str    src;           // source text to parse and run (procsubs)
    Sigproc sig;          // its pending signals, from creation to exit
};

static void copytraps(Shell *c, Shell *sh);
static Job *copyjobs(Store *, Job *);  // jobs.cpp
static void closecoproc(Shell *);
static void orphanjobs(Shell *);
static void detachcaptures(Shell *, Shell *);  // jobs.cpp
static Node *bgnode(Shell *, Arena *, Node *, Stackguard *, b32 keepjobs = 0);  // jobs.cpp
static Task *spawnwaiter(Sched *, Handle, b32);  // jobs.cpp
static Job  *newjob(Shell *, Arena, Node *, Task *, i64 pid, b32 coproc);
static i32   fgstop(Shell *, Arena, Job *);      // jobs.cpp
static void    edrelease(Shell *, Editor *up);     // edit.cpp
static Editor *edimage(Editor *, Arena *);         // edit.cpp
static void reportpipeline(Shell *, Arena, Node **stages, i32 n, i32 *statuses,
                           i64 *pids, Node *job);

static Vproc *newvproc(Sched *s)
{
    Vproc *m = s->freevprocs;
    if (m) {
        s->freevprocs = m->next;
    } else {
        Arena a = newarena(s->os, s->reserve);
        m = alloc<Vproc>(&a);
        m->perm      = a;
        m->permbase  = a.beg;
        m->store.a   = newarena(s->os, s->reserve);
        m->storebase = m->store.a.beg;
    }
    m->next     = 0;
    m->perm.beg = m->permbase;
    Arena sa = m->store.a;
    sa.beg   = m->storebase;
    m->store = {};
    m->store.a     = sa;
    m->store.base  = sa.beg;
    m->store.vproc = 1;
    return m;
}


// The copier

static Value *copyvalues(Store *st, Value *v)
{
    Value  *head = 0;
    Value **tail = &head;
    for (; v; v = v->below) {
        Value *c = (Value *)salloc(st, sizeof(Value));
        *c = *v;
        c->below = 0;
        c->str   = sclone(st, v->str);
        c->arr   = v->arr ? acopy(st, v->arr, 0) : 0;
        *tail = c;
        tail  = &c->below;
    }
    return head;
}

static Var *copyvars(Store *st, Var *v)
{
    if (!v) return 0;
    Var *c = (Var *)salloc(st, sizeof(Var));
    c->name = sclone(st, v->name);
    c->top  = copyvalues(st, v->top);
    for (i32 i = 0; i < 4; i++) {
        c->child[i] = copyvars(st, v->child[i]);
    }
    return c;
}

// Function bodies are shared: each copy holds a reference.
// Does a body outlive every vproc? The top store does (the shell joins
// all vprocs before it exits), except above a subshell's watermark,
// which rollback frees; a vproc's store may end before a background
// job it started.
static b32 lastingcode(Code *c)
{
    Store *st = c->store;
    return !st->vproc && (!st->floor || (byte *)c<st->floor);
}

// Copy a body into store st, in a block of the same size.
static Code *copycode(Store *st, Code *c, Stackguard *g)
{
    Arena block = {};
    block.beg = (byte *)salloc(st, c->size);
    block.end = block.beg + c->size;
    Code *r = alloc<Code>(&block);
    r->store = st;
    r->size  = c->size;
    r->body  = copynode(&block, c->body, g);
    r->file  = clone(&block, c->file);
    r->src   = clone(&block, c->src);
    r->line  = c->line;
    return r;
}

// With all, every body is copied (an image shares nothing).
static Func *copyfuncs(Store *st, Func *f, b32 all, Stackguard *g)
{
    if (!f) return 0;
    Func *c = (Func *)salloc(st, sizeof(Func));
    c->name  = sclone(st, f->name);
    c->body  = f->body;
    c->code  = f->code;
    c->attrs = f->attrs;
    if (c->code && (all || !lastingcode(c->code))) {
        c->code = copycode(st, c->code, g);
        c->body = c->body ? c->code->body : 0;
    } else if (c->code) {
        c->code->refs++;
    }
    for (i32 i = 0; i < 4; i++) {
        c->child[i] = copyfuncs(st, f->child[i], all, g);
    }
    return c;
}

// Drop the references a vproc holds on other vprocs' function bodies.
static void releasefuncs(Shell *sh, Func *f)
{
    if (!f) return;
    Code *c = f->code;
    if (c && c->store!=sh->store && !--c->refs && c->dead) {
        freecode(sh, c);
    }
    for (i32 i = 0; i < 4; i++) {
        releasefuncs(sh, f->child[i]);
    }
}

static CompTable *compscopy(Store *, CompTable *);  // pcomplete.cpp
static PcCur *pccurcopy(Store *, PcCur *);          // pcomplete.cpp

// The copy remembers which aliases the parse running at the copy was
// expanding: as in bash's child, they stay unexpanded.
static Alias *copyaliases(Store *st, Alias *a, Lexer *L)
{
    if (!a) return 0;
    Alias *c = (Alias *)salloc(st, sizeof(Alias));
    c->name  = sclone(st, a->name);
    c->value = sclone(st, a->value);
    c->seq   = a->seq;
    c->inherited = aliasbusy(L, a);
    for (i32 i = 0; i < 4; i++) {
        c->child[i] = copyaliases(st, a->child[i], L);
    }
    return c;
}

static HashCmd **copyhash(Store *st, HashCmd **h)
{
    if (!h) return 0;
    HashCmd **r = (HashCmd **)salloc(st, NHASHCMD*(iz)sizeof(HashCmd *));
    for (i32 b = 0; b < NHASHCMD; b++) {
        HashCmd **tail = r + b;
        for (HashCmd *e = h[b]; e; e = e->next) {
            HashCmd *c = (HashCmd *)salloc(st, sizeof(HashCmd));
            c->name = sclone(st, e->name);
            c->path = sclone(st, e->path);
            c->hits = e->hits;
            *tail = c;
            tail  = &c->next;
        }
    }
    return r;
}

static Args copyargs(Arena *a, Args args)
{
    Args r = {alloc<Str>(a, args.n ? args.n : 1), args.n};
    for (iz i = 0; i < args.n; i++) r.v[i] = clone(a, args.v[i]);
    return r;
}

// Copy the call frames, pointing their locals at the copied variables.
static Frame *copyframes(Shell *c, Arena *a, Frame *f, b32 image)
{
    Store  *st   = c->store;
    Frame  *head = 0;
    Frame **tail = &head;
    for (; f; f = f->up) {
        Frame *r = alloc<Frame>(a);
        *r = *f;
        r->up   = 0;
        r->name = clone(a, f->name);
        r->file = clone(a, f->file);
        r->src  = clone(a, f->src);
        r->args = copyargs(a, f->args);
        if (f->caplocals) {
            r->locals = (Var **)salloc(st, f->caplocals*(iz)sizeof(Var *));
            for (iz i = 0; i < f->nlocals; i++) {
                r->locals[i] = findvar(c, f->locals[i]->name);
            }
        }
        if (f->opts) {
            r->opts = (b32 *)salloc(st, O_COUNT*(iz)sizeof(b32));
            for (i32 i = 0; i < O_COUNT; i++) r->opts[i] = f->opts[i];
        }
        // Only the call itself puts its saved trap actions back
        for (i32 k = 0; k < 3; k++) r->trapsaved[k] = {};
        r->def   = image ? 0 : f->def;
        r->lexer = 0;  // the parent's: outside the copy's own parses
        *tail = r;
        tail  = &r->up;
    }
    return head;
}

// Copy the sourced files' frames, pointing them at the copied calls.
static Srcframe *copysrcframes(Arena *a, Srcframe *s, Frame *from, Frame *to)
{
    Srcframe  *head = 0;
    Srcframe **tail = &head;
    for (; s; s = s->up) {
        Srcframe *r = alloc<Srcframe>(a);
        *r = *s;
        r->up   = 0;
        r->file = clone(a, s->file);
        r->args = copyargs(a, s->args);
        Frame *f = from, *g = to;
        for (; f && f!=s->frame; f = f->up, g = g->up) {}
        r->frame = f ? g : 0;
        r->debug = {};  // as for a call
        *tail = r;
        tail  = &r->up;
    }
    return head;
}

static PathCtx *copypaths(Arena *a, PathCtx *p)
{
    if (!p) return 0;
    PathCtx *r = alloc<PathCtx>(a);
    *r = *p;
    r->mounts = {};
    for (iz i = 0; i < p->mounts.len; i++) {
        Mount m = p->mounts[i];
        m.posix  = clone(a, m.posix);
        m.native = clone(a, m.native);
        r->mounts = push(a, r->mounts, m);
    }
    r->cygdrive = clone(a, p->cygdrive);
    r->cwd      = clone(a, p->cwd);
    if (p->drivecwd) {
        r->drivecwd = alloc<Str>(a, 26);
        for (i32 i = 0; i < 26; i++) r->drivecwd[i] = clone(a, p->drivecwd[i]);
    }
    r->temp     = clone(a, p->temp);
    r->windir   = clone(a, p->windir);
    return r;
}

// A File of vproc c for the same object as f: a duplicate handle, the
// same capture buffer or clipboard file, a copy of the text, or another
// end of the pipe. Null, the descriptor closed in c, where no handle is
// left to duplicate to (a low ulimit -n).
static File *copyfile(Shell *c, File *f)
{
    Handle h = BADHANDLE;
    if (f->kind == F_OS) {
        h = os_dup(c->os, f->h);
        if (h == BADHANDLE) return 0;
    }
    File *r = newfile(c, f->kind, f->flags);
    r->stage = f->stage;
    switch (f->kind) {
    case F_OS:
        r->h    = h;
        r->full = f->full;
        break;
    case F_CAPTURE:
        r->cap = f->cap;
        break;
    case F_MEM:
        r->mem    = sclone(c->store, f->mem);
        r->ownmem = 1;
        r->pos    = f->pos;
        break;
    case F_PIPE:
        r->pipe = f->pipe;
        if (f->flags & OF_READ) {
            f->pipe->readers++;
        } else {
            f->pipe->writers++;
        }
        break;
    case F_CLIP:
        r->clip = f->clip;
        r->clip->refs++;
        break;
    }
    return r;
}

// The descriptors for vproc c, but those in skip (bits 0 and 1, about
// to be replaced); each that cannot be copied counts in c->fdlost.
static Fdtab *copyfdtab(Shell *c, Arena *a, Fdtab *t, u32 skip)
{
    Fdtab *r = alloc<Fdtab>(a);
    File  *from[64];
    File  *to[64];
    i32    n = 0;
    for (i32 fd = 0; fd < t->top; fd++) {
        File *f = t->fd[fd];
        if (!f || (fd<2 && skip>>fd&1)) continue;
        // Descriptors sharing a File share its copy too
        File *same = 0;
        for (i32 i = 0; i < n; i++) {
            if (from[i] == f) same = to[i];
        }
        if (same) {
            same->refs++;
            r->fd[fd] = same;
            continue;
        }
        r->fd[fd] = copyfile(c, f);
        c->fdlost += !r->fd[fd];
        if (r->fd[fd] && n<countof(from)) {
            from[n] = f;
            to[n++] = r->fd[fd];
        }
    }
    r->top = t->top;
    return r;
}

// The history list, entries and all.
static Hist copyhist(Store *st, Hist h)
{
    Hist r = h;
    r.cap  = h.len ? h.len : 1;
    r.ents = (HistEnt **)salloc(st, r.cap*(iz)sizeof(HistEnt *));
    for (iz i = 0; i < h.len; i++) {
        HistEnt *e = (HistEnt *)salloc(st, sizeof(HistEnt));
        e->line   = sclone(st, h.ents[i]->line);
        e->stamp  = sclone(st, h.ents[i]->stamp);
        e->edited = h.ents[i]->edited;
        r.ents[i] = e;
    }
    r.search = sclone(st, h.search);
    r.subold = sclone(st, h.subold);
    r.subnew  = sclone(st, h.subnew);
    r.preload = sclone(st, h.preload);
    return r;
}

// Deep-copy a shell's state as a subshell of it, into store st and
// arena a. A vproc's copy shares what lasts as long as the process
// (function bodies, the mount table, string constants); an image's,
// for another process, shares nothing: no pointer in it leads outside
// st and a, which may then be one arena (notes/m5b.md). Its fdtab is
// empty, its descriptors given to the process, and it has no Sched,
// Os or Sigproc until the process adopts it.
static Shell *shellcopy(Shell *sh, Arena *a, Store *st, b32 image, u32 skip = 0)
{
    Shell *c  = alloc<Shell>(a);
    *c = *sh;
    c->fdlost  = 0;
    c->store   = st;
    c->reserve = sh->sched->reserve;
    for (i32 i = 0; i < NPOOL; i++) c->pool[i] = 0;

    c->vars    = copyvars(st, sh->vars);
    c->ifs     = 0;
    Stackguard g = shellguard(sh);
    c->funcs   = copyfuncs(st, sh->funcs, image, &g);
    c->aliases = copyaliases(st, sh->aliases, sh->lexer);
    c->comps   = compscopy(st, sh->comps);
    c->compcur = pccurcopy(st, sh->compcur);
    c->cmdhash = copyhash(st, sh->cmdhash);
    c->args.v  = (Str *)salloc(st, (sh->args.n ? sh->args.n : 1)*(iz)sizeof(Str));
    for (iz i = 0; i < sh->args.n; i++) {
        c->args.v[i] = sclone(st, sh->args.v[i]);
    }
    c->argsown    = c->args;
    c->name       = sclone(st, sh->name);
    c->iname      = sclone(st, sh->iname);
    c->srcname    = sclone(st, sh->srcname);
    c->argv0      = sclone(st, sh->argv0);
    for (i32 i = 0; i < countof(sh->dyncell); i++) {
        c->dyncell[i] = sclone(st, sh->dyncell[i]);
        c->envsnap[i] = sclone(st, sh->envsnap[i]);
    }
    c->cwd        = sclone(st, sh->cwd);
    c->wd         = sclone(st, sh->wd);
    c->dirs       = (Str *)salloc(st, (sh->ndirs ? sh->ndirs : 1)*(iz)sizeof(Str));
    for (iz i = 0; i < sh->ndirs; i++) c->dirs[i] = sclone(st, sh->dirs[i]);
    c->lastargcap = sh->lastarg.len>32 ? sh->lastarg.len : 32;
    c->lastarg    = {(u8 *)salloc(st, c->lastargcap), sh->lastarg.len};
    copybytes(c->lastarg.data, sh->lastarg.data, sh->lastarg.len);
    if (sh->pstatbig) {
        c->pstatbig = (u8 *)salloc(st, sh->npstat);
        copybytes(c->pstatbig, sh->pstatbig, sh->npstat);
    }
    c->host       = sclone(st, sh->host);
    c->mach       = sclone(st, sh->mach);
    c->user       = sclone(st, sh->user);
    c->ownname    = sclone(st, sh->ownname);
    c->hosts      = sclone(st, sh->hosts);
    c->badenv     = (Str *)salloc(st, (sh->nbadenv ? sh->nbadenv : 1)*(iz)sizeof(Str));
    for (iz i = 0; i < sh->nbadenv; i++) c->badenv[i] = sclone(st, sh->badenv[i]);
    c->bltname    = {};  // the running builtin's, in the parent's memory
    c->bltargs    = 0;
    c->nbltargs   = 0;
    // The printer's temporaries go where a allocates next, which in an
    // image is the store's own arena, where the store's copy of the text
    // goes too, zeroed before it is filled: so the text is printed once
    // for its length and again past the copy to fill it, and none of the
    // temporaries is left in the region (their pointers into sh's memory
    // would break the image's closure)
    Arena tmp   = *a;
    iz    len   = cmdtext(sh, &tmp).len;
    byte *dirty = tmp.beg;
    c->cmdtext  = {(u8 *)salloc(st, len?len:1), len};
    tmp = *a;
    copybytes(c->cmdtext.data, cmdtext(sh, &tmp).data, len);
    dirty = dirty>tmp.beg ? dirty : tmp.beg;
    if (dirty > a->beg) __builtin_memset(a->beg, 0, (uz)(dirty - a->beg));
    c->cmdnode    = 0;
    c->frame      = copyframes(c, a, sh->frame, image);
    c->srcframes  = copysrcframes(a, sh->srcframes, sh->frame, c->frame);
    c->argvbase   = copyargs(a, sh->argvbase);
    c->shellname  = sclone(st, sh->shellname);
    c->cname      = sclone(st, sh->cname);
    c->hist       = copyhist(st, sh->hist);
    c->exe        = sclone(st, sh->exe);
    if (image) {
        c->os       = 0;
        c->sched    = 0;
        c->paths    = copypaths(a, sh->paths);
        c->sniffs   = 0;
        c->editor   = edimage(sh->editor, a);  // its bindings, settings
        c->fds      = alloc<Fdtab>(a);
        c->coprocs  = 0;
        c->spawnto  = 0;
        c->stacktop = 0;
        c->tailnode = 0;
    } else {
        c->fds      = copyfdtab(c, a, sh->fds, skip);
    }

    c->undo     = 0;
    c->esc      = 0;
    c->arith    = 0;
    c->bout     = 0;
    c->lexer    = 0;
    c->lexfloor = 0;
    c->current  = 0;
    c->compargs = {};
    c->nkept    = 0;  // the names are in the parent's store
    c->capdepth = 0;
    c->psubs    = 0;
    c->flow     = FLOW_NONE;
    c->exiting  = 0;
    c->subshell++;
    c->parentpid = sh->bashpid;
    c->bashpid  = newvpid(sh);
    c->killsig  = 0;
    c->childsig = 0;
    c->errexited = 0;
    c->exitran   = 0;
    c->levelfuncs = c->funcdepth;
    c->levellexer = 0;
    c->penest     = 0;
    c->redirs     = {};
    c->errundo    = 0;
    c->intrap   = 0;
    c->trapbusy = 0;
    c->intrread = 0;
    c->intredit = 0;
    c->nolocwarn = 0;
    c->nundo     = 0;
    c->nundone   = 0;
    c->undonames = 0;
    c->undoargv  = 0;
    c->chldtraps = 0;
    c->inchld   = 0;
    c->jobs     = copyjobs(st, sh->jobs);  // to list, not to wait for
    c->jobctl   = 0;
    c->spawngrp = 0;
    c->spawnfg  = 0;
    c->pipetail = 0;
    c->gated    = 0;
    c->exitwarned = 0;
    c->bgstats  = 0;
    closecoproc(c);
    copytraps(c, sh);
    c->sig      = 0;
    c->keepredirs = 0;
    return c;
}

// Deep-copy a shell's state into vproc memory m, as a subshell of it,
// but descriptors in skip (copyfdtab).
static Shell *vproccopy(Shell *sh, Vproc *m, u32 skip)
{
    Shell *c = shellcopy(sh, &m->perm, &m->store, 0, skip);
    for (i32 i = 0; i < NPOOL; i++) c->pool[i] = m->pool[i];
    sigenter(c, &m->sig, c->bashpid, 0);
    return c;
}

// A state image (notes/m5b.md): a self-spawned child shell's state,
// one region holding the store it goes on with, headed by this.
struct ImageHead {
    u64    magic;
    u64    build;   // this build's layout of the copied types
    Shell *sh;      // a background subshell, as spawnbg makes one
    Node  *node;    // what it runs
};

struct Image {
    ImageRef   ref;
    ImageHead *head;
};

enum : u64 { IMAGEMAGIC = 0x6567616d69736e75 };  // "unsimage"

// Images pass only between processes of one build: the same binary.
// The library passes none, and leaves the stamp out, so that its
// builds reproduce (the executables' follow SOURCE_DATE_EPOCH).
static u64 imagebuild_(void)
{
    u64 h = 0x100;
    char const *stamp = UB_LIBRARY ? "" : __DATE__ " " __TIME__;
    for (iz i = 0; stamp[i]; i++) h = (h ^ (u8)stamp[i]) * 1111111111111111111u;
    u64 sizes[] = {sizeof(Shell), sizeof(Node), sizeof(Value), sizeof(Store),
                   sizeof(Frame), sizeof(Func), sizeof(PathCtx)};
    for (iz i = 0; i < countof(sizes); i++) h = (h ^ sizes[i]) * 1111111111111111111u;
    return h;
}

// Copy sh as a background subshell running n into region im, which a
// child process takes over: its store, with the Mem behind it, the
// copied Shell and node, all at the start of the region.
static Image imagebuild(Shell *sh, Node *n, ImageRef im, b32 keepjobs = 0)
{
    Mem   tmp = {sh->os, im.base, im.base + im.cap};
    Arena r   = {im.base, im.base, &tmp};
    Image img = {};
    img.head  = alloc<ImageHead>(&r);
    Mem *mem  = alloc<Mem>(&r);
    Store *st = alloc<Store>(&r);
    *mem      = tmp;
    r.mem     = mem;
    st->a     = r;
    st->base  = im.base;
    st->image = 1;

    Shell *c = shellcopy(sh, &st->a, st, 1);
    if (n->kind != N_SIMPLE) c->catchfatal = CATCH_LEVEL;
    c->subchild   |= n->kind != N_SIMPLE;
    img.head->magic = IMAGEMAGIC;
    img.head->build = imagebuild_();
    img.head->sh    = c;
    Stackguard g    = shellguard(sh);
    img.head->node  = bgnode(c, &st->a, n, &g, keepjobs);
    img.ref     = im;
    img.ref.len = st->a.beg - im.base;
    mem->os     = 0;  // the child's
    return img;
}

// Fiber vproc entry: run the node, then release everything.
static void vprocmain(Task *t)
{
    Vproc *m  = (Vproc *)t->arg;
    Shell *sh = m->sh;
    Escape top;
    escenter(sh, &top);  // the outermost: the copy has no escape point
    byte stackmark = 0;
    sh->stacktop = STACKAT(stackmark);
    iz room = t->stack - ((iz)1<<16)*STACKSCALE;  // the parent's limit, if smaller
    sh->stackmax = sh->stackmax<room ? sh->stackmax : room;
    m->sig.task = t;
    if (jmpset(top.jmp)) {
        // escaped, from holders now gone: frees take effect again
        storerehold(sh->store, top.hold);
        cfatalstatus(sh, &top);
    } else if (m->sig.pending && (checksigs(sh, *scratchat(sh, 0)), sh->exiting)) {
        // killed before it ran
    } else if (sh->fdlost) {
        sh->status = 1;  // without its descriptors (vprocwith)
    } else if (m->node) {
        execute(sh, m->node, *scratchat(sh, 0));
    } else {
        // A procsub: as a command substitution, parsed only now
        sh->tracedepth++;
        sh->opt[O_VERBOSE] = 0;
        sh->oneshot = 3;
        runsource(sh, m->src, "process substitution", *scratchat(sh, 0), 0, sh->line);
    }
    if (!sh->execed && !sh->killsig) {
        // Its own EXIT trap, set in the vproc
        sh->esc = &top;
        if (top.why == ESC_FATAL) fatalunwind(sh, 0);
        errexitundo(sh, 0);
        if (!jmpset(top.jmp)) {
            runexittrap(sh, *scratchat(sh, 0));
        }
    }
    exitflush(sh);
    // its last program's death, if that is still its status
    b32 tail = sh->childsig && sh->taillevel==sh->subshell+1 &&
               (sh->status & 255)==128+sh->childsig;
    t->status = (sh->status & 255) | (sh->killsig || tail ? WSIGNALED : 0);
    sigleave(sh, &m->sig);

    unwind(sh, 0);
    orphanjobs(sh);
    closeall(sh);
    joinpsubs(sh);
    releasefuncs(sh, sh->funcs);
    edrelease(sh, 0);
    for (i32 i = 0; i < NPOOL; i++) m->pool[i] = sh->pool[i];
    Sched *s = sh->sched;
    m->next = s->freevprocs;
    s->freevprocs = m;
}

// Start node running concurrently in a subshell of sh, a fiber vproc,
// with its standard input and output replaced when in or out is given
// (the caller keeps its references to them). The caller must join the
// returned task, whose status is the subshell's. Where a descriptor
// cannot be copied (no handle left, a low ulimit -n) the subshell fails
// at once, reported here, as a forked child unable to set up its
// redirections, its own standard error perhaps the one lost.
static Vproc *vprocwith(Shell *sh, File *in, File *out, Arena scratch)
{
    Vproc *m = newvproc(sh->sched);
    Shell *c = vproccopy(sh, m, (in ? 1u : 0u) | (out ? 2u : 0u));
    Fdtab *t = c->fds;
    if (in) {
        t->fd[0] = copyfile(c, in);
        c->fdlost += !t->fd[0];
    }
    if (out) {
        t->fd[1] = copyfile(c, out);
        c->fdlost += !t->fd[1];
    }
    for (i32 fd = 0; fd < 2; fd++) {
        if (t->fd[fd] && fd>=t->top) t->top = fd + 1;
    }
    if (c->fdlost) {
        // bash's words where it cannot save a descriptor (sys_error)
        Buf b(&scratch, 64);
        print(&b, sh->name);
        print(&b, ": redirection error: cannot duplicate fd: ");
        print(&b, errtext(E_MFILE));
        putbyte(&b, '\n');
        flushbout(sh);
        fdwrite(sh, 2, finish(&b));
    }
    m->sh   = c;
    m->node = 0;
    m->src  = {};
    return m;
}

// Set standard input up for & in a forked command (a pipeline stage, a
// job) as bash's child finds it: a ( list ) decides by its own
// redirections and an input pipe, any other keeps the shell's unless
// piped into, and a compound command's redirections, applied before it
// runs, leave that (forkstdin). Returns the value to restore once the
// child has started.
static b32 forkedstdin(Shell *sh, Node *n, b32 piped)
{
    b32 old = sh->stdinredir;
    sh->stdinredir = n->kind==N_SUBSHELL ? piped || stdinredirects(n->redirs) : old || piped;
    sh->forkstdin  = n->redirs && n->kind!=N_SIMPLE && n->kind!=N_CONNECT;
    return old;
}

// What bash's child for a pipeline stage knows (Inplace), as level:
// run is the stage as it runs, a ( )'s list in a group
static Inplace stageinplace(Node *stage, Node *run, i32 level)
{
    if (stage->kind == N_SUBSHELL) return subinplace(stage, run->a, level);
    Inplace p = {};
    p.node  = stage->kind==N_SIMPLE ? run : 0;
    p.level = level;
    p.pipe  = 1;
    return p;
}

static Task *spawnvproc(Shell *sh, Node *node, File *in, File *out, b32 newloops,
                        i32 uncounted, Arena scratch)
{
    Vproc *m = vprocwith(sh, in, out, scratch);
    Shell *c = m->sh;
    if (newloops) c->loopdepth = 0;
    if (node->kind != N_SIMPLE) {
        c->jobs = 0;  // as bash's subshell for a compound stage
        c->curjob = c->prevjob = 0;
        c->catchfatal = CATCH_LEVEL;
        c->subchild   = 1;
    }
    c->simplestages += uncounted;
    Stackguard g = shellguard(sh);
    m->node = copynode(&m->perm, node, &g);
    // A simple command, or the last of a ( list ), is what bash would
    // exec in the forked stage: not a { list }'s
    c->tailnode  = node->kind==N_SIMPLE ? m->node : 0;
    c->solenode  = 0;
    if (m->node && m->node->kind==N_SUBSHELL) {
        // ( list ) runs in the vproc's own subshell, not a nested one,
        // at its ) line (see execsubshell)
        m->node->kind = N_GROUP;
        c->tailnode = tailcommand(m->node->a);
        c->solenode = solecommand(m->node->a);
        c->ctlline  = node->endline;
    }
    c->taillevel = c->subshell + 1;
    c->inplace   = stageinplace(node, m->node, c->subshell+1);
    // As bash's forked child, it leaves the command's redirections in
    // place (an EXIT action it sets writes there)
    c->keepredirs = m->node;
    return taskspawn(sh->sched, vprocmain, m, BIGSTACK);
}


// Process substitution
//
// <(list) and >(list) run list in a fiber vproc whose standard output
// (or input) is one end of a pipe. The other end opens in the shell at
// a free descriptor from 63 down, as bash, and the word becomes
// /dev/fd/N: the shell's redirections and builtins (openfile) and the
// platform's programs (vos, POSIX) open that name as a duplicate. The
// descriptor closes when the command ends (an Undo record), but the
// vproc runs on, unwaited as in bash, on its creator's list (psubs):
// finished ones are reaped when the next starts; wait joins one; the
// end of the creating subshell, vproc or shell joins the rest.

// Does a procsub body start with a likely external command? Then its
// pipe is an OS pipe, which the program writes directly. A wrong guess
// costs only speed.
static b32 likelyexternaltext(Shell *sh, Str body)
{
    iz i = 0;
    for (; i<body.len && (body[i]==' ' || body[i]=='\t'); i++) {}
    iz beg = i;
    for (; i<body.len && body[i]!=' ' && body[i]!='\t' && body[i]!='\n'; i++) {
        u8 c = body[i];
        if (!alnum(c) && c!='_' && c!='-' && c!='.' && c!='/' && c!='+') return 0;
    }
    Str name = span(body.data+beg, body.data+i);
    for (iz k = 0; k < countof(reserved); k++) {
        if (reserved[k].word == name) return 0;
    }
    return name.len && !findbuiltin(sh, name) && !findfunc(sh, name);
}

// Join finished procsubs.
static void reappsubs(Shell *sh)
{
    for (Task **p = &sh->psubs; *p;) {
        Task *t = *p;
        if (t->state == TS_DONE) {
            *p = t->sib;
            sh->psubpid    = t->pid;
            sh->psubstatus = taskjoin(sh->sched, t) & 255;
            chldreaped(sh, 1);
        } else {
            p = &t->sib;
        }
    }
}

// Join every procsub started at this level, once its descriptors are
// closed.
static void joinpsubs(Shell *sh)
{
    while (sh->psubs) {
        Task *t = sh->psubs;
        sh->psubs = t->sib;
        taskjoin(sh->sched, t);
        chldreaped(sh, 1);
    }
}

// wait for a procsub by its pid. Sets *found if pid was one. A signal
// with a trap interrupts the wait: then 128 plus its number.
static i32 waitpsub(Shell *sh, i64 pid, b32 *found)
{
    *found = 1;
    for (Task **p = &sh->psubs; *p; p = &(*p)->sib) {
        Task *t = *p;
        if (t->pid == pid) {
            i32 st;
            if (!taskjoinintr(sh->sched, t, &st)) {
                return waitintr(sh);
            }
            *p = t->sib;
            sh->psubpid    = pid;
            sh->psubstatus = st & 255;
            chldreaped(sh, 1);
            return sh->psubstatus;
        }
    }
    if (pid && pid==sh->psubpid) return sh->psubstatus;
    *found = 0;
    return 127;
}

// Close every descriptor, as a process does when it exits.
static void closeall(Shell *sh)
{
    Fdtab *fds = sh->fds;
    for (i32 fd = 0; fd < fds->top; fd++) {
        fileunref(sh, fds->fd[fd]);
        fds->fd[fd] = 0;
    }
    fds->top = 0;
}

// As a (sub)shell ends, close the files a builtin wrote to, so that
// output the platform gathered for them goes out while a failure can
// still be reported and change the status (fileunref), as bash's
// builtin reports its own as it flushes.
static void exitflush(Shell *sh)
{
    Fdtab *fds = sh->fds;
    for (i32 fd = 0; fd < fds->top; fd++) {
        File *f = fds->fd[fd];
        if (f && f->kind==F_OS && f->writer) {
            fileunref(sh, f);
            fds->fd[fd] = 0;
        }
    }
}

static Str procsubst(Shell *sh, Arena *a, Str body, b32 output)
{
    if (sh->psubs) {
        // Earlier ones may finish now, as forked children would have
        yield(sh->sched);
        reappsubs(sh);
    }
    Fdtab *t  = sh->fds;
    i32    fd = 63;
    Rlimit nofile = nofilelimit(sh);
    if (!nofile.err && (u64)nofile.soft<=63) {
        // Where 63 is beyond the limit bash's end stays where pipe made
        // it: the lowest free descriptor, a write end the next
        for (fd = 0; fd<FDMAX && t->fd[fd]; fd++) {}
        for (fd += output; fd<FDMAX && t->fd[fd]; fd++) {}
    } else {
        for (; fd>3 && t->fd[fd]; fd--) {}
        if (t->fd[fd]) {
            for (fd = 64; fd<FDMAX && t->fd[fd]; fd++) {}
        }
    }
    File *mine   = 0;
    File *theirs = 0;
    if (fd < FDMAX && likelyexternaltext(sh, body)) {
        OsPipe p = os_pipe(sh->os);
        if (!p.err) {
            mine   = newfile(sh, F_OS, output ? OF_WRITE : OF_READ);
            mine->h   = output ? p.w : p.r;
            theirs = newfile(sh, F_OS, output ? OF_READ : OF_WRITE);
            theirs->h = output ? p.r : p.w;
        }
    } else if (fd < FDMAX) {
        Pipe *p = newpipe(sh->sched);
        mine   = newfile(sh, F_PIPE, output ? OF_WRITE : OF_READ);
        mine->pipe   = p;
        theirs = newfile(sh, F_PIPE, output ? OF_READ : OF_WRITE);
        theirs->pipe = p;
    }
    if (!mine) {
        shellerror(sh, *a, "cannot make pipe for process substitution");
        return {};
    }

    Vproc *m = vprocwith(sh, output ? theirs : 0, output ? 0 : theirs, *a);
    fileunref(sh, theirs);
    detachcaptures(sh, m->sh);  // it outlives a ${ ...; } capture
    m->src = clone(&m->perm, body);
    m->sh->noreport = 1;  // nothing it runs is reported, as in bash
    m->sh->subchild = 1;
    m->sh->stdinredir |= output;  // its input is the pipe
    m->sh->exitran  = sh->exitran;  // in an EXIT action, none of its own
    Task *task = taskspawn(sh->sched, vprocmain, m, BIGSTACK);
    task->pid   = m->sh->bashpid;
    task->group = task->tag;  // tracing: not waited for in place
    task->sib   = sh->psubs;
    sh->psubs   = task;
    sh->lastbg = task->pid;  // $!, as bash

    fdsetpsub(sh, fd, mine);
    return concat(a, "/dev/fd/", fmti64(a, fd));
}


// Pipelines

// Is a pipeline stage probably an external program? Then the pipes
// next to it are OS pipes. A wrong guess costs only speed: a shell
// stage can use an OS pipe, and an external given an in-memory pipe
// gets an OS pipe and a pump (runprogram).
static b32 likelyexternal(Shell *sh, Node *n)
{
    if (n->kind != N_SIMPLE) return 0;
    Word *w = n->words;
    while (w && isassignword(w)) w = w->next;
    if (!w || (w->flags & (W_HASDOLLAR|W_QUOTED|W_ASSIGNMENT))) return 0;
    Str name = w->text;
    if (!name.len) return 0;
    for (iz i = 0; i < name.len; i++) {
        u8 c = name[i];
        if (!alnum(c) && c!='_' && c!='-' && c!='.' && c!='/' && c!='+') return 0;
    }
    return !findbuiltin(sh, name) && !findfunc(sh, name);
}

// Might expanding this word text run shell code? Comsubs, procsubs,
// funsubs and prompt strings (a comsub in the value). A false positive
// costs only speed. A subscript evaluated from a variable's value can
// still run a comsub unseen (i='a[$(cmd)]'; ${a[i]}).
static b32 runscode(Str t)
{
    if (find(t, "$(")>=0 || find(t, "`")>=0 || find(t, "<(")>=0 ||
        find(t, ">(")>=0 || find(t, "@P")>=0) {
        return 1;
    }
    for (iz i = 0; i+2 < t.len; i++) {
        if (t[i]=='$' && t[i+1]=='{' && funsubchar(t[i+2])) return 1;
    }
    return 0;
}

// Might expanding this word text run code hidden in a value? Arithmetic
// (expansions, subscripts, substring offsets and lengths) evaluates
// variables' values as expressions, whose subscripts may hold comsubs
// (i='a[$(cmd)]'; ${a[i]}), as may the target of an indirection or of
// a nameref. A false positive costs only speed.
static b32 hiddencode(Shell *sh, Str t)
{
    for (iz i = 0; i+1 < t.len; i++) {
        if (t[i] == '\\') {
            i++;
            continue;
        }
        if (t[i] != '$') continue;
        b32 braced = t[i+1] == '{';
        iz  b      = i + 1 + braced;
        if (t[i+1]=='(' || t[i+1]=='[') return 1;  // $(( and $[
        if (braced && b<t.len && (t[b]=='!' || t[b]=='#')) {
            if (t[b] == '!') return 1;
            b++;
        }
        iz e = b;
        while (e<t.len && identchar(t[e])) e++;
        if (e > b) {
            Value *v = rawlookup(sh, span(t.data+b, t.data+e));
            if (v && (v->attrs & V_NAMEREF)) return 1;
        }
        if (!braced) continue;
        if (e<t.len && t[e]=='[') {
            for (e++; e<t.len && t[e]!=']'; e++) {
                if (!digit(t[e]) && t[e]!='@' && t[e]!='*') return 1;
            }
            e++;
        }
        if (e+1<t.len && t[e]==':' && t[e+1]!='-' && t[e+1]!='=' &&
                t[e+1]!='?' && t[e+1]!='+') {
            return 1;
        }
    }
    return 0;
}

// May a stage start directly, with no vproc? A likely external with
// no redirections, whose words run no shell code when expanded (seen
// or hidden in a value), and no descriptor that would need a pump. The
// words expand before the stages to the right start, so code that
// waits on them would hang (runpipeline drops the pipe ends of those on
// the left).
// So would command_not_found_handle writing more than a pipe holds,
// should the program not be found after all (PATH=/x prog, or one the
// words assign), so a defined handler rules this out.
// libdirectstage's mode: the first stage (its input is inherited); sniff
// the program even without redirections; the last stage (no test of the
// inherited descriptors, as it runs in the level, which may pump); no
// hash hit counted.
enum : i32 { DS_FIRST = 1, DS_SNIFF = 2, DS_LAST = 4, DS_QUIET = 8 };
static b32 libdirectstage(Shell *, Arena, Node *, i32 mode);

static b32 directstage(Shell *sh, Arena scratch, Node *n, b32 first)
{
    if constexpr (LIBMODE) {
        if (!sh->win32) return libdirectstage(sh, scratch, n, first ? DS_FIRST : 0);
    }
    if (!likelyexternal(sh, n) || n->redirs) return 0;
    if (findfunc(sh, "command_not_found_handle")) return 0;
    for (Word *w = n->words; w; w = w->next) {
        if (runscode(w->text) || hiddencode(sh, w->text)) return 0;
    }
    Fdtab *t = sh->fds;
    for (i32 fd = first ? 0 : 2; fd < t->top; fd++) {
        File *f = t->fd[fd];
        if (fd!=1 && f && f->kind!=F_OS && f->kind!=F_CAPTURE) return 0;
    }
    Word *w = n->words;
    while (isassignword(w)) w = w->next;
    return haspath(sh, w->text) || commandpath(sh, &scratch, w->text, 0).data;
}

// May a redirection go with a direct start (libdirectstage)? To a
// file, a descriptor's dup, move or close, or a here-document or
// here-string (materialized, with no pump), with no {var} and no word
// that runs code when expanded. Nor one naming BASHPID (it would be the
// expanding subshell's) or PATH (see libdirectstage).
static b32 plainredir(Shell *sh, Redir *r)
{
    if (r->srcvar) return 0;
    switch (r->op) {
    case R_OUTPUT: case R_INPUT: case R_APPEND: case R_INOUT:
    case R_CLOBBER: case R_ERRANDOUT: case R_APPENDERRANDOUT:
    case R_HERESTRING:
        if (!r->word) return 0;
        break;
    case R_DUPOUTWORD:  // >&file
        if (!r->word || (r->word->flags & (W_HASDOLLAR|W_QUOTED))) return 0;
        break;
    case R_HEREDOC: case R_HEREDOCSTRIP:
        if (runscode(r->body) || hiddencode(sh, r->body)) return 0;
        if (find(r->body, "BASHPID")>=0 || find(r->body, "PATH")>=0) return 0;
        break;
    case R_DUPIN: case R_DUPOUT: case R_CLOSE: case R_MOVEIN: case R_MOVEOUT:
        break;
    default:
        return 0;
    }
    if (Word *w = r->op==R_HEREDOC || r->op==R_HEREDOCSTRIP ? 0 : r->word) {
        Str t = w->text;
        if (runscode(t) || hiddencode(sh, t)) return 0;
        if (find(t, "BASHPID")>=0 || find(t, "PATH")>=0) return 0;
    }
    return 1;
}

// Might this word bind or name PATH, so that a command search could
// fail where directstage's found it? An assignment to PATH or through a
// nameref (leading, or anywhere under set -k), or an expansion naming
// PATH.
static b32 bindspath(Shell *sh, Word *w, b32 leading)
{
    Str t = w->text;
    if ((leading || sh->opt[O_KEYWORD]) && isassignword(w)) {
        iz  e    = 0;
        for (; e<t.len && identchar(t[e]); e++) {}
        Str name = {t.data, e};
        if (name == "PATH") return 1;
        Value *v = rawlookup(sh, name);
        if (v && (v->attrs & V_NAMEREF)) return 1;
    }
    return find(t, "$")>=0 && find(t, "PATH")>=0;
}

// directstage in a POSIX library run, where a background job, a coproc
// and a pipeline stage may also have plain redirections (plainredir),
// so that $! is its program's. A defined command_not_found_handle rules
// out only a name without a slash whose search a word may change (see
// bindspath); runexternal makes any other miss a retry, so the handler
// runs as shell code, never inside the start. A file the kernel would
// refuse (no #!) is shell code from the start, so that its redirections
// apply once.
static b32 libdirectstage(Shell *sh, Arena scratch, Node *n, i32 mode)
{
    if (!likelyexternal(sh, n)) return 0;
    for (Redir *r = n->redirs; r; r = r->next) {
        if (!plainredir(sh, r)) return 0;
    }
    Word *name    = n->words;
    b32   binds   = 0;
    b32   leading = 1;
    for (Word *w = n->words; w; w = w->next) {
        if (runscode(w->text) || hiddencode(sh, w->text)) return 0;
        leading &= isassignword(w);
        binds   |= bindspath(sh, w, leading);
    }
    while (isassignword(name)) name = name->next;
    b32 slash = haspath(sh, name->text);
    if (!slash && binds && findfunc(sh, "command_not_found_handle")) return 0;
    Fdtab *t = sh->fds;
    for (i32 fd = mode&DS_FIRST ? 0 : 2; !(mode&DS_LAST) && fd<t->top; fd++) {
        File *f = t->fd[fd];
        if (fd!=1 && f && f->kind!=F_OS && f->kind!=F_CAPTURE) return 0;
    }
    Str path = name->text;
    if (!slash && mode&DS_QUIET) {
        HashCmd *h = hashfind(sh, path);
        path = h ? h->path : pathlookup(sh, &scratch, path);
    } else if (!slash) {
        path = commandpath(sh, &scratch, path, 0);
    }
    if (!path.data) return 0;
    if constexpr (LIBMODE) {
        if ((n->redirs || mode&DS_SNIFF) &&
                lib_sniff(sh->os, scratch, absolute(sh, &scratch, path))) {
            return 0;
        }
    }
    return 1;
}

// Start an external stage: its words expand in a synchronous subshell
// with the stage's descriptors, then the program starts and the
// subshell is rolled back. Returns its process, or BADHANDLE with
// *status set if it did not start, or with *retry set if it turned out
// to be shell code after all. A background command (stage false) is
// not a pipeline stage that BASH_SUBSHELL leaves out.
static Handle spawndirect(Shell *sh, Node *stage, File *in, File *out,
                          Arena scratch, i32 *status, b32 *retry, b32 isstage = 1)
{
    Undo *mark = sh->undo;
    if (in) {
        in->refs++;
        fdset(sh, 0, in, 0, &scratch);
    }
    if (out) {
        out->refs++;
        fdset(sh, 1, out, 0, &scratch);
    }
    Spawnto sp = {BADHANDLE, 0, 0, !isstage};
    SubJob  j  = {};
    j.kind = SUB_NODE;
    j.node = stage;
    i32   depth = ++sh->capdepth;
    Arena child = *scratchat(sh, depth);
    sh->spawnto = &sp;
    sh->simplestages += isstage;
    Inplace inplace = sh->inplace;
    sh->inplace = {};  // a job's or a stage's child
    sh->inplace.node  = stage;
    sh->inplace.level = sh->subshell + 2;
    sh->inplace.pipe  = isstage;
    *status = subshell(sh, &j, child, 0);
    sh->simplestages -= isstage;
    sh->inplace = inplace;
    sh->spawnto  = 0;
    sh->capdepth = depth - 1;
    unwind(sh, mark);
    *retry = sp.retry;
    sh->childpid = sp.pid;  // for a report
    return sp.proc;
}

// What runpipeline has started and the pipe ends it still holds (null
// once dropped), while shell code it runs before the joins (DEBUG) may
// escape.
struct Stages {
    i32     n;
    File  **in;
    File  **out;
    Task  **tasks;
    Handle *procs;   // BADHANDLE if none
    b32     grouped;
};

// Shell code run between starting a pipeline's stages and joining them
// escaped (exit, a fatal error). As bash's forked stages, the started
// ones run on: the parent's pipe ends close, and a program's waiter
// becomes an orphan. A fiber vproc may write into the captures of the
// command being abandoned, so it is joined here, as under lastpipe.
static void dropstages(Shell *sh, Stages *p)
{
    Sched *s = sh->sched;
    if constexpr (LIBMODE) {
        // the job may hold the terminal: the host takes it back
        if (p->grouped && sh->jctty!=BADHANDLE) {
            os_tcpgrp(sh->os, sh->jctty, sh->shellpgid);
        }
    }
    for (i32 k = 0; k < p->n; k++) {
        fileunref(sh, p->in[k]);
        fileunref(sh, p->out[k]);
        p->in[k] = p->out[k] = 0;
    }
    i32 joined = 0;
    for (i32 k = 0; k < p->n; k++) {
        if (p->tasks[k]) {
            taskjoin(s, p->tasks[k]);
            joined++;
        } else if (p->procs[k] != BADHANDLE) {
            Task *t = spawnwaiter(s, p->procs[k], p->grouped);
            t->sib     = s->orphans;
            s->orphans = t;
        }
        p->tasks[k] = 0;
        p->procs[k] = BADHANDLE;
    }
    chldreaped(sh, joined);
}

// rundebugtrap with stages started: an escape from the action drops
// them (dropstages) on its way.
[[gnu::noinline]]
static b32 stagesdebugtrap(Shell *sh, Arena scratch, Stages *p)
{
    Escape e;
    escenter(sh, &e);
    if (jmpset(e.jmp)) {
        escleave(sh, &e);
        dropstages(sh, p);
        escape(sh, e.why);
    }
    b32 skip = rundebugtrap(sh, scratch);
    escleave(sh, &e);
    return skip;
}

// DEBUG for a simple command stage, as bash runs it: here in the parent
// just before the stage starts, with the parent's descriptors, so that
// the stage does not run it again (debugdone). Returns whether extdebug
// skips the stage, which then does not start. If the action returns
// from a function (sh->flow), no further stage starts either. With
// started, the pipeline's stages so far, should the action escape. With
// ran, a job's stage whose DEBUG its parent ran: only BASH_COMMAND.
static b32 stagedebug(Shell *sh, Node *stage, i32 before, Arena scratch,
                      Stages *started = 0, b32 ran = 0)
{
    if (sh->flow) return 1;
    // As bash, which prints a simple command for BASH_COMMAND before it
    // forks for it, the last such stage started stays BASH_COMMAND here
    if (stage->kind==N_SIMPLE && !sh->intrap) sh->cmdnode = stage;
    if (ran || stage->kind!=N_SIMPLE || !sh->traps || !sh->traps[TRAP_DEBUG].len) {
        return 0;
    }
    sh->status  = before;
    sh->line    = fnline(sh, stage->line);  // as runsimple1
    sh->current = stage;
    b32 skip = started ? stagesdebugtrap(sh, scratch, started)
                       : rundebugtrap(sh, scratch);
    if (!sh->flow) sh->status = before;
    return skip;
}

// Run a pipeline's last stage in this shell (lastpipe). An escape from
// it stops here, its reason returned (else 0), so that the caller joins
// the other stages before passing it on.
[[gnu::noinline]]
static i32 laststage(Shell *sh, Node *stage, Arena scratch)
{
    Escape e;
    escenter(sh, &e);
    if (jmpset(e.jmp)) {
        escleave(sh, &e);
        return e.why;
    }
    execute(sh, stage, scratch);
    escleave(sh, &e);
    return 0;
}

// A grouped pipeline's last program stopped: the pipeline becomes a
// stopped job, the last program's waiter its own. The other stages run
// on as orphans (a program stopped too continues with the job). As
// bash, which waits for the first process to stop or end, $? is 128
// plus its stop signal, or its exit status, and PIPESTATUS a lone 0.
static void pipestopped(Shell *sh, Arena scratch, Node *n, Task **tasks,
                        Handle *procs, i32 last, i64 grp)
{
    Sched *s = sh->sched;
    i32    first = 0;
    if (last>0 && procs[0]!=BADHANDLE) {
        i32 st = taskwaitstop(s, procs[0]);
        if (st>=0 && (st & WSTOP)) {
            first = st & 255;
        } else {
            first = st<0 || (st & WSIGNALED) ? 0 : st & 255;
            procs[0] = BADHANDLE;  // done with
            tasks[0] = 0;
        }
    }
    for (i32 k = 0; k < last; k++) {
        Task *t = tasks[k];
        if (procs[k] != BADHANDLE) {
            t = spawnwaiter(s, procs[k], 1);
        } else if (t) {
            s->nbg++;  // as a job's vproc, joined as an orphan
        }
        if (t) {
            t->sib     = s->orphans;
            s->orphans = t;
        }
    }
    Handle proc = s->stopproc;
    s->stopproc = BADHANDLE;
    Job *j = newjob(sh, scratch, n, spawnwaiter(s, proc, 1), s->stoppid, 0);
    j->pgid    = grp ? grp : s->stoppid;
    j->stopped = 1;
    j->stopsig = s->stopsig;
    waitdone(sh, 0, 0);
    fgstop(sh, scratch, j);
    i32 zero = 0;
    sh->status = 128 + first;
    setpstat(sh, &zero, 1);
}

// In a library run (b1, where shell code can't stop), a pipeline under
// job control is grouped only if every stage starts directly: decided
// up front, the programs sniffed, so that no stage falls back to shell
// code in the host's group while the job holds the terminal.
static b32 pipegroupable(Shell *sh, Arena scratch, Node **stages, i32 n)
{
    for (i32 k = 0; k < n; k++) {
        i32 mode = DS_SNIFF | DS_QUIET | (k ? 0 : DS_FIRST) | (k<n-1 ? 0 : DS_LAST);
        if (!libdirectstage(sh, scratch, stages[k], mode)) return 0;
    }
    return 1;
}

// A grouped pipeline's stage fell back to shell code after all (a race,
// a DEBUG trap that changed PATH, the handler), which can't join the
// job's group in a library run: the terminal goes back to the host's
// group at once, even if no group was made yet (the stage itself may
// have taken it), and the stages still to start start ungrouped.
static void pipedemote(Shell *sh)
{
    if (sh->jctty != BADHANDLE) os_tcpgrp(sh->os, sh->jctty, sh->shellpgid);
    sh->spawngrp = 0;
    sh->spawnfg  = 0;
    sh->pipetail = 0;
    closegate(sh);
}

// A DEBUG trap's program, run between a grouped pipeline's stages, took
// the terminal and gave it to the host: back to the job's group.
static void stagetty(Shell *sh, b32 still, i64 grp, Node *stage)
{
    if (!still || !grp || sh->jctty==BADHANDLE || stage->kind!=N_SIMPLE) return;
    if (!sh->traps || !sh->traps[TRAP_DEBUG].len) return;
    os_tcpgrp(sh->os, sh->jctty, grp);
}

static void runpipeline(Shell *sh, Node *n, Arena scratch)
{
    b32 armed = errarmed(sh);
    if (simplestage(n)) refreshenv(sh);  // as bash, before it forks one
    // Flatten the right-nested chain, left to right, the per-stage
    // tables in scratch (calls below take scratch by value, after them)
    i32 nstages = 1;
    for (Node *c = n; c->kind==N_CONNECT && c->connector=='|' &&
                      (c==n || (!c->flags && !c->redirs)); c = c->b) {
        nstages++;
    }
    Node  **stages   = alloc<Node *>(&scratch, nstages);
    File  **in       = alloc<File *>(&scratch, nstages);  // after the first
    File  **out      = alloc<File *>(&scratch, nstages);  // before the last
    b32    *ext      = alloc<b32>(&scratch, nstages);
    Task  **tasks    = alloc<Task *>(&scratch, nstages);
    Handle *procs    = alloc<Handle>(&scratch, nstages);
    i32    *statuses = alloc<i32>(&scratch, nstages);
    i64    *pids     = alloc<i64>(&scratch, nstages);
    b32    *ran      = alloc<b32>(&scratch, nstages);
    Node   *cur      = n;
    for (i32 k = 0; k+1 < nstages; k++, cur = cur->b) {
        stages[k] = cur->a;
    }
    stages[nstages-1] = cur;
    forkerrline(sh, n);

    Sched *s      = sh->sched;
    i32    before = sh->status;  // what $? is in every stage
    // A job's stages, which bash forks from the shell, count at the
    // job's own subshell level, not a level below it
    b32    bg     = sh->bgpipe;
    sh->bgpipe    = 0;
    for (i32 k = 0; k < nstages; k++) {
        ext[k]   = likelyexternal(sh, stages[k]);
        procs[k] = BADHANDLE;
    }
    // Under job control every stage is a process of the job's group (as
    // bash forks shell code too), joined by OS pipes
    b32 grouped = fgjobctl(sh);
    if constexpr (LIBMODE) {
        if (grouped) grouped = pipegroupable(sh, scratch, stages, nstages);
    }
    b32  still = grouped;  // library: not yet demoted (pipedemote)
    b32 *ingrp = LIBMODE ? alloc<b32>(&scratch, nstages) : 0;
    if (grouped && nstages>1) opengate(sh);
    for (i32 k = 0; k+1 < nstages; k++) {
        if (ext[k] || ext[k+1] || grouped) {
            OsPipe p = os_pipe(sh->os);
            if (p.err) {
                Str msg = concat(&scratch, "pipe error: ", errtext(p.err));
                shellerror(sh, scratch, msg);
                for (i32 j = 0; j < k; j++) {
                    fileunref(sh, in[j+1]);
                    fileunref(sh, out[j]);
                }
                closegate(sh);
                i32 one = 1;  // PIPESTATUS too, as bash
                sh->status = 1;
                setpstat(sh, &one, 1);
                return;
            }
            in[k+1] = newfile(sh, F_OS, OF_READ);
            in[k+1]->stage = sh->subshell + 1;
            in[k+1]->h = p.r;
            out[k] = newfile(sh, F_OS, OF_WRITE);
            out[k]->h = p.w;
        } else {
            Pipe *p = newpipe(s);
            in[k+1] = newfile(sh, F_PIPE, OF_READ);
            in[k+1]->stage = sh->subshell + 1;
            in[k+1]->pipe = p;
            out[k] = newfile(sh, F_PIPE, OF_WRITE);
            out[k]->pipe = p;
        }
    }

    // Every stage but the last: externals started directly, the rest
    // on fiber vprocs, each getting going at once, as forked children.
    // Under job control the stages share a process group, led by the
    // first, which holds the terminal, shell code in processes of their
    // own (spawnstage)
    i64    grp     = 0;
    Stages started = {nstages, in, out, tasks, procs, grouped};
    for (i32 k = 0; k+1 < nstages; k++) {
        if (!sh->flow) sh->status = before;
        statuses[k] = 0;
        b32 skip  = stagedebug(sh, stages[k], before, scratch, &started, bg);
        if constexpr (LIBMODE) stagetty(sh, still, grp, stages[k]);
        b32 retry = !skip;
        ran[k] = !skip;
        sh->debugdone = stages[k]->kind == N_SIMPLE;
        sh->forked    = stages[k]->kind == N_SIMPLE;
        sh->forkstage = sh->forked && !bg;
        b32 redir = forkedstdin(sh, stages[k], k>0);
        if (!skip && ext[k] && directstage(sh, scratch, stages[k], !k)) {
            u64 group = setgroup(s, nexttag(s));  // tracing: as a stage task
            b32 g = LIBMODE ? still : grouped;
            sh->spawngrp = g ? (grp ? grp : -1) : 0;
            sh->spawnfg  = g && !grp;
            procs[k] = spawndirect(sh, stages[k], in[k], out[k], scratch,
                                   statuses+k, &retry);
            sh->spawngrp = 0;
            sh->spawnfg  = 0;
            setgroup(s, group);
            pids[k]  = sh->childpid;
            if (g && !grp && procs[k]!=BADHANDLE) grp = pids[k];
            if constexpr (LIBMODE) ingrp[k] = g && procs[k]!=BADHANDLE;
            sh->status = before;
            sh->debugdone = stages[k]->kind == N_SIMPLE;  // for a retry
            sh->xtracedone = retry;  // as bash, which forks once
            sh->forked    = stages[k]->kind == N_SIMPLE;
            sh->forkstage = sh->forked && !bg;
        }
        if constexpr (LIBMODE) {
            if (retry && still) {
                pipedemote(sh);
                still = 0;
            }
        }
        if (retry && (LIBMODE ? still : grouped)) {
            i64    pid  = 0;
            i32    uncounted = bg || stages[k]->kind==N_SIMPLE;  // as spawnvproc's
            sh->simplestages += uncounted;
            Handle proc = spawnstage(sh, stages[k], in[k], out[k], grp, &pid, scratch);
            sh->simplestages -= uncounted;
            if (proc != BADHANDLE) {
                procs[k] = proc;
                pids[k]  = pid;
                if (!grp) grp = pid;
                retry = 0;
            }
        }
        if (retry) {
            b32 newloops = stages[k]->kind != N_SIMPLE;  // as bash: break | x is silent
            tasks[k] = spawnvproc(sh, stages[k], in[k], out[k], newloops,
                                  bg || stages[k]->kind==N_SIMPLE, scratch);
            tasks[k]->group = tasks[k]->tag;  // tracing: runs alongside the last stage
            pids[k]  = ((Vproc *)tasks[k]->arg)->sh->bashpid;
            sh->debugdone  = 0;
            sh->xtracedone = 0;
            sh->forked    = 0;
            sh->forkstage = 0;
            yield(s);
        }
        sh->debugdone  = 0;
        sh->xtracedone = 0;
        sh->forked     = 0;
        sh->forkstage  = 0;
        sh->stdinredir = redir;
        sh->forkstdin  = 0;
        // Drop the parent's ends at once: a later direct stage whose
        // words read its input expands here (a comsub runscode missed),
        // and would wait forever on a writer held here
        fileunref(sh, in[k]);
        fileunref(sh, out[k]);
        in[k] = out[k] = 0;
    }

    // The last stage here, reading the previous stage's output
    i32   last  = nstages - 1;
    Node *stage = stages[last];
    b32   inhere = sh->shopt[S_LASTPIPE] && !sh->jobctl && !bg;
    b32   skip   = (!inhere || sh->flow) &&
                   stagedebug(sh, stage, before, scratch, &started, bg);
    if constexpr (LIBMODE) stagetty(sh, still, grp, stage);
    i32   flowed = sh->flow ? sh->status : -1;  // the action's return
    ran[last] = !skip;
    Undo *mark  = sh->undo;
    // as bash, lastpipe runs it here with no input pipe to keep
    b32   redir = inhere ? sh->stdinredir : forkedstdin(sh, stage, 1);
    sh->status = before;
    fdset(sh, 0, in[last], 0, &scratch);
    i32   depth = ++sh->capdepth;
    Arena child = *scratchat(sh, depth);
    i32   status;
    b32   escaped = 0;
    i32   why     = 0;
    sh->sig->fgchild = -grp;  // its job's group, till every stage ends
    if (skip) {
        status = 0;
        sh->childsig = 0;
        sh->childpid = 0;
    } else if (inhere) {
        // In this shell: stages still running must be joined even if
        // it exits
        why     = laststage(sh, stage, child);
        escaped = why != 0;
        status  = sh->status;
    } else {
        SubJob j = {};
        j.kind = SUB_NODE;
        j.node = stage;
        j.newloops = stage->kind != N_SIMPLE;
        j.nojobs   = stage->kind != N_SIMPLE;
        Node group;
        i32  ctlline = sh->ctlline;
        if (stage->kind == N_SUBSHELL) {
            group = *stage;
            group.kind = N_GROUP;
            j.node = &group;
            sh->ctlline = stage->endline;  // the child's (see execsubshell)
        }
        i32 uncounted = bg || stage->kind==N_SIMPLE;
        sh->simplestages += uncounted;
        // A program as the last stage is reported with the pipeline
        sh->tailnode  = stage->kind==N_SIMPLE ? stage
                      : stage->kind==N_SUBSHELL ? tailcommand(stage->a) : 0;
        sh->solenode  = stage->kind==N_SUBSHELL ? solecommand(stage->a) : 0;
        sh->taillevel = sh->subshell + 2;
        sh->childsig  = 0;
        takeossigs(sh);  // those from before are this level's own
        Inplace inplace = sh->inplace;
        sh->inplace = stageinplace(stage, j.node, sh->subshell+2);
        sh->sig->fgwait = 1;
        sh->debugdone = stage->kind == N_SIMPLE;
        sh->forked    = stage->kind == N_SIMPLE;
        sh->forkstage = sh->forked && !bg;
        b32 g = LIBMODE ? still : grouped;
        if (g && ext[last] && stage->kind==N_SIMPLE) {
            // a program joins the group, and its stop stops the job
            sh->spawngrp = grp ? grp : -1;
            sh->spawnfg  = !grp;
            sh->pipetail = 1;
        }
        Handle lproc = BADHANDLE;
        i64    lpid  = 0;
        if (g && !(ext[last] && stage->kind==N_SIMPLE)) {
            lproc = spawnstage(sh, stage, 0, 0, grp, &lpid, scratch);
        }
        if (!(g && ext[last] && stage->kind==N_SIMPLE)) {
            closegate(sh);  // else once runprogram started it
        }
        if (lproc != BADHANDLE) {
            // Shell code as the last stage: its stop stops the job
            i32 st = taskwaitstop(s, lproc);
            if (st>=0 && (st & WSTOP)) {
                s->stopproc = lproc;
                s->stoppid  = lpid;
                s->stopsig  = st & 255;
                status = 128 + (st & 255);
            } else {
                st = st<0 ? 127 : st & ~(WMISSED|WNOLIB);
                if (st & WSIGNALED) sh->childsig = (st & 255) - 128;
                status = st & 255;
            }
            sh->childpid = lpid;
        } else {
            Node *keep = sh->keepredirs;
            sh->keepredirs = j.node;  // as a job's (see spawnvproc)
            status = subshell(sh, &j, child, 0);
            sh->keepredirs = keep;
        }
        sh->ctlline   = ctlline;
        sh->spawngrp  = 0;
        sh->spawnfg   = 0;
        sh->pipetail  = 0;
        sh->debugdone = 0;
        sh->forked    = 0;
        sh->forkstage = 0;
        sh->tailnode  = 0;
        sh->solenode  = 0;
        sh->taillevel = 0;
        sh->simplestages -= uncounted;
        sh->inplace = inplace;
    }
    closegate(sh);  // also when the last stage was skipped
    sh->capdepth = depth - 1;
    sh->stdinredir = redir;
    sh->forkstdin  = 0;
    unwind(sh, mark);
    i32 lastsig = escaped ? 0 : sh->childsig;
    pids[last]  = sh->childpid;
    sh->childsig = 0;
    if (grouped && sh->jctty!=BADHANDLE) {
        // Even when only the last stage is a program, leading a group of
        // its own that took the terminal
        os_tcpgrp(sh->os, sh->jctty, sh->shellpgid);
    }
    if (s->stopproc != BADHANDLE) {
        sh->sig->fgchild = 0;
        pipestopped(sh, scratch, n, tasks, procs, last, grp);
        if (escaped) escape(sh, why);
        return;
    }

    i32 failed = status;
    statuses[last] = status | (lastsig ? WSIGNALED : 0);
    sh->sig->fgwait = 1;
    u64 died   = lastsig ? sigbit(lastsig) : 0;
    b32 intr   = lastsig == 2;
    b32 extbad = ext[last] && stage->kind==N_SIMPLE && status;  // a program failed
    for (i32 k = last-1; k >= 0; k--) {
        i32 st = statuses[k];
        if (tasks[k]) {
            st = taskjoin(s, tasks[k]);
        } else if (procs[k] != BADHANDLE) {
            if (LIBMODE ? !ingrp[k] : !grouped) hangupstage(sh, procs[k], pids[k]);
            st = taskwaitproc(s, procs[k]);
            if (st & WMISSED) died = ~(u64)0;  // see runprogram
            st &= ~(WMISSED|WNOLIB);
            extbad |= st != 0;
        }
        statuses[k] = st;
        i32 sig = (st & 255) - 128;
        if ((st & WSIGNALED) && sig>0 && sig<NSIGNAL) died |= sigbit(sig);
        intr |= (st & WSIGNALED) && sig==2;
        if (!failed) failed = st & 255;
    }
    // Under job control the terminal's INT reached only the job's group:
    // as bash, the shell acts on it if any stage died of it, unless a
    // last program that led the group did so already (runprogram)
    // (The library's never acted on it there: a last program is a stage.)
    b32 fgtail = !LIBMODE && ext[last] && stage->kind==N_SIMPLE && !grp;
    if (grouped && intr && !(fgtail && lastsig==2)) intrjob(sh);
    if constexpr (LIBMODE) {
        if (!grouped && fgjobctl(sh)) {
            // As subshell() under job control: bash's pipeline would be
            // a job of its own, which alone the terminal's signals reach,
            // so the shell acts only on a stage's INT death
            takeossigs(sh);
            u64 got = sh->sig->waitsig;
            sh->sig->waitsig = 0;
            if (intr && (got & sigbit(2))) intrjob(sh);
            died &= sigbit(2);
        }
    }
    sh->sig->fgchild = 0;
    waitdone(sh, died, extbad);
    i32 forked = 0;
    for (i32 k = 0; k < nstages; k++) forked += ran[k] && (k<last || !inhere);
    chldreaped(sh, forked);
    reapended(sh);  // as bash after forking the stages
    for (i32 k = 0; k < last; k++) {
        if (procs[k] != BADHANDLE) {
            checkwinsize(sh);
            break;
        }
    }
    if (lastsig) reportpipeline(sh, scratch, stages, nstages, statuses, pids, n);
    // As bash, stages extdebug skipped are left out of PIPESTATUS, and
    // $? is the last started one's
    i32 nran = 0;
    for (i32 k = 0; k < nstages; k++) {
        if (ran[k]) statuses[nran++] = statuses[k] & 255;
    }
    if (!ran[last]) status = nran ? statuses[nran-1] : 0;
    if (flowed >= 0) status = flowed;
    if (!nran || flowed>=0) {
        statuses[0] = status;  // just the one, as bash
        nran = 1;
    }
    sh->status = status;
    setpstat(sh, statuses, nran);
    if (escaped) {
        escape(sh, why);
    }
    // With pipefail, the rightmost nonzero status
    if (sh->opt[O_PIPEFAIL] && !status) {
        sh->status = failed;
    }
    // As a background job, the pipeline is bash's parent starting each
    // stage, which never looks at their status: no ERR, no set -e. Else
    // bash waits for a ( list ) as the last stage as for one alone, and
    // gets the pipeline's status: ERR runs for it first, then again.
    if (n != sh->keepredirs) {
        if (stage->kind==N_SUBSHELL && !inhere && ran[last]) checkerrexit(sh, armed);
        checkerrexit(sh, armed);
    }
    checksigs(sh, scratch);
}
