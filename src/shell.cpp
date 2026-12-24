// Shell state: options, the journaled store, open files, diagnostics
//
// Long-lived state (variables, functions, aliases, positional
// parameters, open files) lives in the store, an arena with size-class
// free lists. A synchronous subshell such as ( ) or $( ) shares the
// store: it records the arena's watermark, logs every write it makes to
// memory below that mark in a journal, and on exit replays the journal
// backwards and resets the arena to the mark. The parent's free lists
// are set aside meanwhile so the child never reuses memory the parent
// still references.
//
// Lookups return a variable's own string, not a copy, so a reader may
// hold a view of store memory while the code it runs reassigns or
// unsets the variable. Word expansion and arithmetic, the readers that
// run code, hold the store meanwhile (storehold): a block freed while
// any holder is on the stack stays intact on a deferred list, and the
// last holder to finish releases it. With no holder, frees take effect
// at once, so a loop at any depth stays flat. A subshell starts with no
// holder, and a site that carries on after an escape puts back the
// count its escape point recorded (Escape.hold, escresume).
//
// This is free and unencumbered software released into the public domain.


// Options

enum : i32 {  // set -o, in listing order
    O_ALLEXPORT, O_BRACEEXPAND, O_EMACS, O_ERREXIT, O_ERRTRACE,
    O_FUNCTRACE, O_HASHALL, O_HISTEXPAND, O_HISTORY, O_IGNCR, O_IGNOREEOF,
    O_INTERACTIVECOMMENTS, O_KEYWORD, O_MONITOR, O_NOCLOBBER, O_NOEXEC,
    O_NOGLOB, O_NOLOG, O_NOTIFY, O_NOUNSET, O_ONECMD, O_PHYSICAL,
    O_PIPEFAIL, O_POSIX, O_PRIVILEGED, O_VERBOSE, O_VI, O_XTRACE,
    O_COUNT
};

struct SetOption {
    Str name;
    u8  letter;  // 0 if none
};

static SetOption setoptions[O_COUNT] = {
    {"allexport", 'a'},  {"braceexpand", 'B'}, {"emacs", 0},
    {"errexit", 'e'},    {"errtrace", 'E'},    {"functrace", 'T'},
    {"hashall", 'h'},    {"histexpand", 'H'},  {"history", 0},
    {"igncr", 0},        {"ignoreeof", 0},     {"interactive-comments", 0},
    {"keyword", 'k'},    {"monitor", 'm'},     {"noclobber", 'C'},
    {"noexec", 'n'},     {"noglob", 'f'},      {"nolog", 0},
    {"notify", 'b'},     {"nounset", 'u'},     {"onecmd", 't'},
    {"physical", 'P'},   {"pipefail", 0},      {"posix", 0},
    {"privileged", 'p'}, {"verbose", 'v'},     {"vi", 0},
    {"xtrace", 'x'},
};

enum : i32 {  // shopt, in listing order
    S_ARRAY_EXPAND_ONCE, S_ASSOC_EXPAND_ONCE, S_AUTOCD,
    S_BASH_SOURCE_FULLPATH, S_CDABLE_VARS, S_CDSPELL, S_CHECKHASH,
    S_CHECKJOBS, S_CHECKWINSIZE, S_CMDHIST, S_COMPAT31, S_COMPAT32,
    S_COMPAT40, S_COMPAT41, S_COMPAT42, S_COMPAT43, S_COMPAT44,
    S_COMPLETION_STRIP_EXE, S_COMPLETE_FULLQUOTE, S_DIREXPAND, S_DIRSPELL, S_DOTGLOB, S_EXECFAIL,
    S_EXPAND_ALIASES, S_EXTDEBUG, S_EXTGLOB, S_EXTQUOTE, S_FAILGLOB,
    S_FORCE_FIGNORE, S_GLOBASCIIRANGES, S_GLOBSKIPDOTS, S_GLOBSTAR,
    S_GNU_ERRFMT, S_HISTAPPEND, S_HISTREEDIT, S_HISTVERIFY,
    S_HOSTCOMPLETE, S_HUPONEXIT, S_INHERIT_ERREXIT, S_INTERACTIVE_COMMENTS,
    S_LASTPIPE, S_LITHIST, S_LOCALVAR_INHERIT, S_LOCALVAR_UNSET,
    S_LOGIN_SHELL, S_MAILWARN, S_NO_EMPTY_CMD_COMPLETION, S_NOCASEGLOB,
    S_NOCASEMATCH, S_NOEXPAND_TRANSLATION, S_NULLGLOB,
    S_PATSUB_REPLACEMENT, S_PROGCOMP, S_PROGCOMP_ALIAS, S_PROMPTVARS,
    S_RESTRICTED_SHELL, S_SHIFT_VERBOSE, S_SOURCEPATH, S_VARREDIR_CLOSE,
    S_XPG_ECHO,
    S_COUNT
};

static Str shoptnames[S_COUNT] = {
    "array_expand_once", "assoc_expand_once", "autocd",
    "bash_source_fullpath", "cdable_vars", "cdspell", "checkhash",
    "checkjobs", "checkwinsize", "cmdhist", "compat31", "compat32",
    "compat40", "compat41", "compat42", "compat43", "compat44",
    "completion_strip_exe", "complete_fullquote", "direxpand", "dirspell", "dotglob", "execfail",
    "expand_aliases", "extdebug", "extglob", "extquote", "failglob",
    "force_fignore", "globasciiranges", "globskipdots", "globstar",
    "gnu_errfmt", "histappend", "histreedit", "histverify",
    "hostcomplete", "huponexit", "inherit_errexit", "interactive_comments",
    "lastpipe", "lithist", "localvar_inherit", "localvar_unset",
    "login_shell", "mailwarn", "no_empty_cmd_completion", "nocaseglob",
    "nocasematch", "noexpand_translation", "nullglob",
    "patsub_replacement", "progcomp", "progcomp_alias", "promptvars",
    "restricted_shell", "shift_verbose", "sourcepath", "varredir_close",
    "xpg_echo",
};


// Store: an arena with size-class free lists, journaled in subshells

enum { NFREE = 28 };

struct Free {
    Free *next;
};

struct alignas(16) Block {  // the store's allocation unit
    byte b[16];
};

struct Journal {
    Journal *next;
    uz      *slot;
    uz       old;
};

enum { NDEFER = 448 };

struct Defer {      // blocks freed while the store was held: 4 KiB
    Defer *next;
    iz     len;
    void  *p[NDEFER];
    u8     c[NDEFER];  // their size classes
};

struct Store {
    Str cursor;
    i64 charpos;
    iz bytepos;
    Arena    a;
    byte    *base;          // start of the store's memory
    byte    *mark;          // innermost subshell's watermark, or 0
    Journal *log;           // innermost first
    Free    *free[NFREE];   // by size class: 16 << i bytes
    u32      serial;        // innermost subshell, for deduplication
    byte    *floor;         // outermost subshell's watermark, or 0
    b32      vproc;         // a vproc's: may end before vprocs it starts
    b32      image;         // a background image's: no stale bytes in blocks
    i32      hold;          // holders of views at this level: frees wait
    Defer   *defer;         // what they wait to free, newest first
};

static i32 sizeclass(iz size)
{
    i32 c = 0;
    for (iz s = 16; s < size; s <<= 1) c++;
    return c;
}

// Allocate zeroed store memory, reusing freed blocks of the same class.
static byte *salloc(Store *st, iz size)
{
    i32 c = sizeclass(size);
    if (c < NFREE && st->free[c]) {
        Free *f = st->free[c];
        st->free[c] = f->next;
        __builtin_memset(f, 0, (uz)16<<c);
        return (byte *)f;
    }
    iz real = c<NFREE ? (iz)16<<c : size;
    return (byte *)alloc<Block>(&st->a, (real + 15)/16);
}

// Put a block on its free list, for the next salloc of its class. Test
// builds fill it first, so that a reader still holding a view of it
// sees garbage at once rather than whenever the block is reused.
static void sput(Store *st, void *p, i32 c)
{
    if (p==st->cursor.data) st->cursor = {};
    #ifdef STORE_POISON
    __builtin_memset(p, 0x55, (uz)16<<c);
    #endif
    Free *f = (Free *)p;
    f->next = st->free[c];
    st->free[c] = f;
}

static void sdefer(Store *, void *, i32);

// Free a block. Memory the parent of the current subshell still owns
// is left alone: rollback may need it. While the store is held, some
// reader up the stack may have a view of the block (a variable's value
// that the code it runs reassigns), so the block waits, intact and not
// reusable, until the last holder lets go. Otherwise it is free at
// once, and a loop of assignments reuses the same few blocks.
static void sfree(Store *st, void *p, iz size)
{
    i32 c = sizeclass(size);
    if (!p || c>=NFREE || (byte *)p<st->mark) {
        return;
    } else if (st->hold) {
        sdefer(st, p, c);
        return;
    }
    sput(st, p, c);
}

// Remember a block to free once the store is no longer held. The list
// lives apart from the blocks, which readers go on reading.
[[gnu::noinline]]
static void sdefer(Store *st, void *p, i32 c)
{
    Defer *d = st->defer;
    if (!d || d->len==NDEFER) {
        d = (Defer *)salloc(st, sizeof(Defer));
        d->next   = st->defer;
        st->defer = d;
    }
    d->p[d->len] = p;
    d->c[d->len] = (u8)c;
    d->len++;
}

// Free what waited, and the lists themselves, which no reader knows,
// but the newest, kept empty for the next hold: getting a fresh one
// clears 4 KiB, which a loop of arithmetic assignments would pay on
// every evaluation.
[[gnu::noinline]]
static void sflush(Store *st)
{
    i32    dc   = sizeclass(sizeof(Defer));
    Defer *keep = st->defer;
    for (Defer *d = st->defer, *next; d; d = next) {
        for (iz i = 0; i < d->len; i++) {
            sput(st, d->p[i], d->c[i]);
        }
        next = d->next;
        if (d != keep) sput(st, d, dc);
    }
    keep->next = 0;
    keep->len  = 0;
}

// Hold the store around a reader that keeps views of store memory while
// it runs code that may free them. Every storehold has its storeunhold,
// unless an escape unwinds past both: then escrestore sets the count
// back to what escenter recorded (Escape.hold), and the outermost catch
// sites, which never resume, set it back to their own (zero) before an
// EXIT trap runs. Until then the count is too high, which only defers
// frees; it is never too low.
static void storehold(Store *st)
{
    st->hold++;
}

static void storeunhold(Store *st)
{
    if (!--st->hold && st->defer && st->defer->len) sflush(st);
}

// Set the count back to what an escape point recorded: the holders
// between here and there are gone with their frames.
static void storerehold(Store *st, i32 hold)
{
    st->hold = hold;
    if (!hold && st->defer && st->defer->len) sflush(st);
}

// Like salloc then a copy, but writing each byte once. Only an image
// clears the rest of the block: the closure audit reads every word of
// it, and a reused block holds old bytes. Elsewhere nothing reads past
// the length, which test builds check by filling the rest instead.
static Str sclone(Store *st, Str s)
{
    Str r = {};
    if (s.data) {
        iz   size = s.len ? s.len : 1;
        i32  c    = sizeclass(size);
        iz   real = c<NFREE ? (iz)16<<c : (size + 15) & -16;
        byte *p;
        if (c < NFREE && st->free[c]) {
            Free *f = st->free[c];
            st->free[c] = f->next;
            p = (byte *)f;
        } else {
            p = (byte *)allocraw<Block>(&st->a, real/16);
        }
        r.data = (u8 *)p;
        r.len  = s.len;
        copybytes(r.data, s.data, s.len);
        if (st->image) {
            __builtin_memset(p+s.len, 0, (uz)(real-s.len));
        }
        #ifdef STORE_POISON
        else {
            __builtin_memset(p+s.len, 0x55, (uz)(real-s.len));
        }
        #endif
    }
    return r;
}

static void sfreestr(Store *st, Str s)
{
    if (s.data) sfree(st, s.data, s.len?s.len:1);
}

// Write a pointer-sized slot, logging the old value when the slot
// belongs to the parent of the current subshell.
static void jwrite(Store *st, void *slot, uz value)
{
    uz *p = (uz *)slot;
    if ((byte *)p<st->mark && (byte *)p>=st->base) {
        Journal *j = alloc<Journal>(&st->a);
        j->slot = p;
        j->old  = *p;
        j->next = st->log;
        st->log = j;
    }
    *p = value;
}

template<typename T>
static void jset(Store *st, T **slot, T *value)
{
    jwrite(st, slot, (uz)value);
}

struct Watermark {
    Arena    a;
    byte    *mark;
    Journal *log;
    Free    *free[NFREE];
    u32      serial;
    i32      hold;
    Defer   *defer;
};

// The child starts unheld, so that its loops free as they go, with a
// deferred list of its own. The parent's deferred blocks are below the
// mark, which the child never frees, and wait for the parent's holders;
// the child's are above it and go with the reset.
static Watermark storeenter(Store *st)
{
    Watermark w = {};
    w.a      = st->a;
    w.mark   = st->mark;
    w.log    = st->log;
    w.serial = st->serial;
    w.hold   = st->hold;
    w.defer  = st->defer;
    for (i32 i = 0; i < NFREE; i++) {
        w.free[i]   = st->free[i];
        st->free[i] = 0;
    }
    st->mark  = st->a.beg;
    st->floor = st->floor ? st->floor : st->mark;
    st->log   = 0;
    st->serial++;
    st->hold  = 0;
    st->defer = 0;
    return w;
}

static void storeleave(Store *st, Watermark *w)
{
    st->cursor = {};
    for (Journal *j = st->log; j; j = j->next) {
        *j->slot = j->old;
    }
    st->a.beg  = w->a.beg;
    st->mark   = w->mark;
    st->floor  = w->mark ? st->floor : 0;
    st->log    = w->log;
    st->serial = w->serial;
    for (i32 i = 0; i < NFREE; i++) {
        st->free[i] = w->free[i];
    }
    st->hold   = w->hold;
    st->defer  = w->defer;
}


// Open files and the descriptor table

enum : i32 { F_OS, F_CAPTURE, F_MEM, F_PIPE, F_CLIP };

// An open file description, shared by descriptors. Files belong to one
// vproc's store: another vproc gets its own File for the same object
// (see vproccopy), with a duplicated handle or another Pipe end.
struct File {
    i32    kind;
    i32    refs;
    i32    flags;    // OF_READ OF_WRITE OF_APPEND
    i32    tty;      // F_OS: isatty, cached by fileistty (0 unknown,
                     // 1 no, 2 yes, 3 a console without VT, Windows)
    i32    seek;     // F_OS: seekable, cached by fileseekable (0 unknown)
    i32    stage;    // a pipeline's read end: the level of the subshell that
                     // is the stage reading it, else 0
    Handle h;        // F_OS
    Buf   *cap;      // F_CAPTURE: command substitution output
    Str    mem;      // F_MEM: here-document or pipeline text
    Pipe  *pipe;     // F_PIPE: the read end with OF_READ, else the write end
    Clip  *clip;     // F_CLIP: /dev/clipboard opened for writing
    iz     pos;
    b32    ownmem;   // mem is store memory to free with the file
    b32    full;     // F_OS: /dev/full, whose writes fail with ENOSPC
    i32    writer;   // F_OS: the builtin that wrote to it last (bltid),
    i32    wline;    // its line, and Shell.cmdseq then, for a write error
    i64    wseq;     // the platform finds only as it closes (fileunref)
};

// A command substitution's output: what its File (F_CAPTURE) points at.
// Writers that outlive a synchronous call, such as a program started
// without waiting, get an OS pipe whose pump appends here; the capture
// ends once every pump has seen EOF from every writer (capturewriter).
struct Capture {
    Buf    b;        // first, so a File's Buf * is the Capture
    Task  *pumps;    // linked by Task.sib
    Wtrace wtrace;   // chaos: its last writer
};

enum { FDMAX = 1024, FDUSER = 10 };

enum { IMPORT_VERBOSE = 1, IMPORT_POSIX = 2, IMPORT_NONE = 4 };  // startimport

struct Fdtab {
    File *fd[FDMAX];
    i32   top;       // one past the highest open descriptor
};

struct Undo {        // a redirection to reverse
    Undo *next;
    i32   fd;
    File *old;       // the descriptor's previous file, or null
    b32   psub;      // a procsub's /dev/fd/N: in the store, freed on unwind
};

struct Fdsave {      // descriptors to restore when a subshell ends
    File **fd;
    i32    top;
};


// Shell

struct Var;
struct Func;
struct Value;
struct PcCur;       // pcomplete.cpp

// The simple command bash execs without forking first, as its -c,
// comsub, subshell and job paths do, and what its child knows of
// itself: an exec there lowers SHLVL, so that a shell it starts is at
// the level of the one it replaces.
struct Inplace {
    Node *node;
    i32   level;  // subshell level + 1 where node is that command
    b32   traps;  // only while no trap keeps the shell (tailexecs)
    b32   funcs;  // and if a function, its body's last (in a comsub)
    b32   pipe;   // a pipeline stage's child (SUBSHELL_PIPE): SHLVL stays
    b32   paren;  // a ( )'s child (SUBSHELL_PAREN): exec keeps SHLVL
};

struct Args {        // positional parameters
    Str *v;
    iz   n;
};

struct Frame {       // a function call
    Frame *up;
    Str    name;
    Node  *def;      // the function, for FUNCNAME and LINENO
    i32    line;     // where it was called
    Str    file;     // where the function was defined, for messages
    Str    src;      // the same for BASH_SOURCE (Code.src)
    Args   args;     // its arguments, for BASH_ARGV and BASH_ARGC
    b32    argpushed;  // there (extdebug was on at the call)
    b32    funsub;   // a ${ cmd; } body, absent from FUNCNAME and the rest
    Var  **locals;   // variables localized at this level
    iz     nlocals;
    iz     caplocals;
    b32   *opts;     // local -: set options to restore, in the store
    i32    optchar;  // local OPTIND: getopts position to restore
    b32    optsaved;
    Str    trapsaved[3];  // DEBUG, ERR and RETURN actions the call put
                          // aside (traphide), in the store
    Lexer *lexer;    // the parse it was called from
};

struct Srcframe {    // a file being sourced: a frame of FUNCNAME ("source"),
    Srcframe *up;    // BASH_SOURCE and BASH_LINENO, as bash
    Frame    *frame; // the function call it runs in, if any
    Str       file;
    i32       line;  // where it was sourced
    Args      args;  // in BASH_ARGV and BASH_ARGC when argpushed
    b32       argpushed;
    Str       debug;      // the DEBUG action it put aside (traphide)
};

enum : i32 {
    FLOW_NONE, FLOW_BREAK, FLOW_CONTINUE, FLOW_RETURN,
};

enum : i32 {  // the nearest catch of a fatal error (Shell.catchfatal)
    CATCH_NONE,
    CATCH_LEVEL,
    CATCH_BUILTIN,
};

enum : i32 {  // set -e is ending the level (Shell.errexited); its end
    ERREXIT_ALL = 1,  // undoes every redirection before the EXIT trap,
    ERREXIT_TO,       // those since errundo,
    ERREXIT_NONE,     // or none
};

enum : i32 {  // reasons to unwind to an escape point
    ESC_EXIT = 1,   // exit builtin, set -e, or a fatal error
    ESC_DISCARD,    // abandon the current command (expansion errors)
    ESC_FATAL,      // abandon the shell (unbound variable, ${x?})
    ESC_ABORT,      // abandon -c, eval and source text (integer assignment)
    ESC_INTR,       // interactive: Ctrl-C abandons the command line
};

struct BOut {         // output of the running builtin
    Buf b;        // never grows: it shares an arena with the builtin
    b32 failed;   // an early write failed
    b32 wrote;    // an early write was made
};

// An escape point, and the Shell's state when it was set up (escenter):
// the state that frames change and put back as they return. A site
// that catches an escape and carries on in the same shell puts all of
// it back (escresume), so nothing an abandoned frame changed outlives
// it. A field belongs here when every change to it is undone on a
// normal return; other cleanup (temporary bindings, reference counts,
// the positional parameters of source, BASH_COMMAND's node, files) is
// the job of the frame that made the change, which catches the escape,
// cleans up and passes it on.
struct Redirs {       // a builtin or function call whose command has
    i32       call;   // redirections, which set -e unwinds first, as
    Undo     *mark;   // bash: the call's funcdepth (-1-funcdepth for a
    Lexer    *lexer;  // builtin), the redirections before it, and the
    Srcframe *src;    // parse and sourced file it ran in
};

struct Escape {
    JmpBuf  jmp;
    i32     why;      // ESC_*
    Escape *up;
    Undo   *undo;     // redirections to keep
    Frame  *frame;    // not restored: calls pop their own frames
    i32     loopdepth;
    BOut   *bout;     // builtin output current when it was set up
    // The rest, saved by escenter and put back by escrestore
    Lexer    *lexer;
    Node     *current;
    Str       iname;
    Str       srcname;
    Str       bltname;
    Str      *bltargs;
    iz        nbltargs;
    Slice<u8> compargs;
    ArithEnv *arith;
    PcCur    *compcur;
    i32       noerrexit;
    b32       errexitoff;
    i32       evaldepth;
    i32       sourcedepth;
    i32       capdepth;
    i32       tracedepth;
    i32       promptkind;
    i32       intrap;
    i32       trapbusy;
    i32       trapstatus;
    i32       trapfuncs;
    i32       hold;     // the store's hold count (storerehold)
    i32       ctlline;
    i32       linesaves;
    i32       rawline;
    Redirs    redirs;
    b32       inchld;
    b32       nolocwarn;
    b32       attail;
    b32       inplacenow;
    b32       intrread;
    b32       ingetopts;
    b32       listing;
    b32       viacommand;
    b32       fatalnest;  // a site that carries on is ending nothing
    Undo     *fatalundo;
};

// The scratch arenas for nesting depths (scratchat): a table of the
// first NPOOL, and each deeper one hanging from the one above it.
enum { NPOOL = 64 };

struct Pooled {
    Arena   a;       // starts past this header, at its own base
    Pooled *deeper;  // the next depth's, past the table
};

// The table of remembered command paths, as hash shows it: bash's
// bucket count and string hash, so that listings come out in its order.
enum { NHASHCMD = 256 };

struct HashCmd {
    HashCmd *next;
    Str      name;
    Str      path;
    uz       hits;   // pointer-sized for jwrite
};

// Where runprogram leaves a program it started without waiting, for a
// pipeline stage spawned directly (runpipeline).
struct Spawnto {
    Handle proc;   // BADHANDLE if it did not start
    i64    pid;
    b32    retry;  // not a program after all: run the stage as a vproc
    b32    job;    // for a background job or coprocess, not a stage
};

enum : i32 {  // the trap table: EXIT, signals 1-64, then the others
    TRAP_EXIT   = 0,
    TRAP_DEBUG  = NSIGNAL,
    TRAP_ERR,
    TRAP_RETURN,
    NTRAP
};

// Background jobs and the coprocess (jobs.cpp)
struct Job {
    Job   *next;      // the next older job
    i64    owner;     // BASHPID of the level that started it
    i64    pid;       // its $!
    Task  *task;      // until joined: its vproc, or its program's waiter
    Str    text;      // the command, as jobs lists it
    Str    wd;        // where it started
    i32    id;        // its job number
    i32    status;    // once done: exit status, WSIGNALED for a signal
    b32    done;
    b32    notified;  // listed as done, or waited for
    b32    nohup;     // disown -h
    b32    jc;        // started under job control
    i64    pgid;      // its process group, or 0 if none of its own
    i32    stopsig;   // what stopped it, while stopped
    b32    stopped;
};

struct Bgstat {       // the status of a job no longer listed
    Bgstat *next;
    i64     pid;
    i32     status;
};

struct Coproc {       // bash 5.3 allows several
    Coproc *next;     // the next older
    Str  name;
    i64  owner;
    i64  pid;
    i32  rfd;         // the shell's ends, -1 once closed
    i32  wfd;
    b32  dead;
};

struct SniffCache;  // spawn.cpp
struct Editor;      // edit.cpp
struct CompTable;   // pcomplete.cpp

// The command history (history.cpp)
enum : i32 { HC_IGNSPACE = 1<<0, HC_IGNDUPS = 1<<1, HC_ERASEDUPS = 1<<2 };

struct EdUndo;      // edit.cpp

struct HistEnt {   // in the store, never changed once made
    Str     line;
    Str     stamp;   // the comment character and epoch seconds, or empty
    b32     edited;  // changed in the editor: * in listings
    Str     orig;    // with undo: the line before the editor changed it
    EdUndo *undo;    // the editor's undo list back to orig
};

struct Hist {      // in the Shell by value: a subshell's changes roll back
    HistEnt **ents;    // ents[0..len), the oldest first
    iz        len;
    iz        cap;
    i64       base;    // the number of ents[0]
    i64       max;     // HISTSIZE's limit, or -1 for none
    i64       session; // entries added and not yet written
    i64       infile;  // lines of HISTFILE read or written
    i64       readlines;   // lines the last read of a file went through
    i64       multiline;   // timestamped files read with HISTTIMEFORMAT
    i32       control; // HISTCONTROL: HC_*
    i32       cmdlines;    // lines of the command being read
    i32       commentline; // the last line read that held a comment, or -2
    b32       firstsaved;  // its first line was added
    b32       lastadded;   // the last line read was added as an entry
    b32       lastpushed;  // that entry came from history -s
    b32       lastheredoc; // a here-document starts on the last line
    b32       expinhibit;  // history expansion off with history
    b32       ready;       // set up: variables now steer it
    b32       writets;     // HISTTIMEFORMAT set: files get time stamps
    u8        expchar;     // histchars
    u8        subchar;
    u8        comchar;
    // History expansion's memory
    Str       search;      // the last !?string?
    Str       subold;      // and :s/old/new/
    Str       subnew;
    iz        matchat;     // where !?string? matched, for %
    Str       preload;     // the editor's next line (histverify, histreedit)
    b32       noexpand;    // reading -c's string: no expansion
};

// editline results, and what read -e asks of it (edit.cpp). ED_ABORT:
// an error abandoned the line, its message ending on a new line.
enum : i32 { ED_LINE, ED_EOF, ED_INTR, ED_NOTTY, ED_ABORT, ED_TIMEOUT };

struct EdRead {   // what read -e asks of the editor
    Str init;     // -i: the line to start with
    i32 fd;       // the input descriptor
    i32 delim;    // -d: accepts the line, or -1 for none (a newline)
    i64 nchars;   // -n: accept at this many characters, 0 for no limit
    b32 silent;   // -s: the line is not shown
    b32 shell;    // not read -e: the shell's own line, with init preloaded
    b32 ps1;      // and the first of a command
    i64 deadline; // -t: os_now time when reading gives up, or 0
};

// PCG64 (XSL RR 128/64): a 128-bit state and an odd increment that
// selects the stream, as 64-bit halves.
struct Pcg {
    u64 lo, hi;
    u64 inclo, inchi;
};

struct Shell {
    Os      *os;
    Sched   *sched;        // shared by every vproc of the process
    Store   *store;
    Fdtab   *fds;
    Lexer   *lexer;        // the innermost parser, for its options
    Lexer   *lexfloor;     // the parser around a command substitution
    BOut    *bout;
    Spawnto *spawnto;      // start the next program without waiting
    Pooled  *pool[NPOOL];  // scratch arenas for nested captures, by depth
    iz       reserve;      // address space for each pool arena
    i32      capdepth;     // nesting of captures and pipeline stages
    i32      tracedepth;   // nesting of command substitutions, for PS4
    u32      nsubst;       // command substitutions run, for $? after assignments

    // Store roots, copied by value into subshells
    Var     *vars;
    Var     *ifs;          // IFS's entry in vars once found (never removed)
    Func    *funcs;
    Alias   *aliases;
    uz       aliasseq;     // aliases defined so far
    Args     args;
    Args     argsown;      // the store vector set made, which args lies
                           // in (shift advances it), or none: freed
                           // when replaced
    Str      name;         // $0
    Str      shellname;    // argv[0]
    Str      cname;        // the $0 that -c named, if it did
    Str      iname;        // input name in syntax errors: -c or a file
    Str      srcname;      // BASH_SOURCE[0]: file of the running code
    Str      defsrc;       // a function's origin while importing one

    // Execution state
    Frame   *frame;
    Srcframe *srcframes;   // files being sourced, innermost first
    Args     argvbase;     // the bottom of BASH_ARGV, in the store
    b32      argvinit;     // argvbase is set
    b32      listing;      // listing every variable: BASH_ARGV stays as is
    u64      dynread;      // dynamic variables read so far, by DYN_ bit
    i32      lastrandom;   // RANDOM's last value, for listings
    i64      lastlineno;   // and LINENO's
    // As bash, which keeps the last value read of each dynamic variable
    // (its value cell), makes the environment again only once an
    // exported variable changes (exportgen past envgen), and then reuses
    // each variable's entry from the last time unless it was assigned
    // since (its exportstr): an exported dynamic variable reaches
    // programs as it was then, LINENO and the EPOCH ones computed anew
    Str      dyncell[32];  // by DYN_: the last value read while exported
    Str      envsnap[32];  // by DYN_: what programs get
    u32      envvalid;     // by DYN_ bit: envsnap is still the entry
    b32      dynexported;  // one of them was ever exported: they matter
    u64      envgen;       // exportgen when envsnap was taken
    i64      subshelladj;  // BASH_SUBSHELL as assigned, less the depth
    Str     *badenv;       // inherited entries that name no variable
    iz       nbadenv;
    Undo    *undo;
    Escape  *esc;
    Node    *current;      // simple command being run, for messages
    Node    *cmdnode;      // BASH_COMMAND, printed when read, or
    Str      cmdtext;      // its text once the node may be freed
    i32      line;         // LINENO
    i32      ctlline;      // bash's line as only some commands set it
                           // (top level, calls, for, case, select)
    i32      errline;      // bash's line_number_for_err_trap (forkerrline)
    i32      linesaves;    // bash's frames that put its line back should
                           // an expansion error abandon the command
    i32      staleredir;   // plus one: the next parse's Lexer.redirline
    i32      rawline;      // bash's own line_number while messages cite
                           // another (executeone), else 0
    i32      status;       // $?
    i32      npstat;       // PIPESTATUS: the last pipeline's statuses,
    u8       pstat[32];    // here, or past this many in a store buffer
    u8      *pstatbig;     // of npstat bytes (see pstatv)
    b32      pstatdirty;   // PIPESTATUS assigned or unset meanwhile
    i32      flow;
    i32      flowcount;
    i32      loopdepth;
    i32      noerrexit;    // inside a condition: set -e is off
    b32      errexitoff;   // and for the errors bash's report_error
                           // ends the shell for, too: inside eval,
                           // source or command run as a condition
    i32      subshell;     // subshell depth
    i32      procbase;     // subshell depth of this process's outermost
                           // level: a background job's, in its process
    i32      simplestages; // of which simple commands as pipeline stages,
                           // which BASH_SUBSHELL leaves out, as bash
    i32      evaldepth;
    ArithEnv *arith;       // arithmetic being evaluated, which one nested
                           // in it (a subscript) continues, as bash's one
                           // expression stack; an escape puts back the
                           // one around its escape point
    b32      lexeof;       // the last parse read its input's end (bash's
                           // shared current_token): see resumeaftereof
    i32      sourcedepth;
    i32      funcdepth;
    i32      levelfuncs;   // funcdepth where this (sub)shell began
    Lexer   *levellexer;   // and its parser then, outside its own parses
    i32      penest;       // its parses not a reader's (eval, source, -c,
    i32      peline;       // ...) running, and the line at the outermost's
                           // start, which bash's puts back as it exits
    b32      pezero;       // the next such parse returns 0 if it runs
                           // nothing (eval, source): $? stays until then
    i32      exitline;     // plus one: the line where bash's exit_shell
                           // ran the EXIT trap at once, unwinding nothing
    Redirs   redirs;       // the innermost such call
    i32      funcline;     // the running function's body starts here
    b32      nowriteerr;   // the builtin ignores a failed write (help)
    i32      bltlast;      // the innermost builtin run last (runbuiltin),
                           // a bltid: its write errors name it, not
                           // `command`
    i64      cmdseq;       // commands begun (runsimple, executeone)
    b32      viacommand;   // a builtin started by `command`, until it
                           // reads this (POSIX mode's fatal errors)
    b32      restricted;   // set -r, rbash: the restrictions apply now
    b32      rshell;       // started restricted (shopt restricted_shell)
    u32      importing;    // IMPORT_*: options for the environment's
                           // functions, while startup imports them
    i32      dstart[2];    // the parser's function lines (Lexer.dstart)
    i32      dumpstrings;  // 1: -D, --dump-strings; 2: in po form too
    b32      prettyprint;  // --pretty-print: print the script, not run it
    i32      redirfail;    // the status of the last failed redirection
    b32      nullchild;    // redirections as bash's child for a null command
    Str      intwho;       // the builtin running, as bash's
                           // this_command_name, which names its errors
                           // assigning to an integer variable
    i32      rawstatus;    // the running builtin's internal status, as
                           // bash's EX_BADASSIGN (260) or EX_UTILERROR
                           // (263): its forked child exits with it
    b32      argsset;      // set replaced $@ outside functions since the
                           // last function call or source began, which
                           // a sourced file with arguments then keeps
    b32      exiting;
    b32      interactive;
    b32      login;        // a login shell (logout, ~/.bash_logout)
    b32      loggedout;    // ~/.bash_logout has run
    i32      retprev;      // the status before the last return builtin
    b32      utf8;         // UTF-8 locale, else bytes
    u8       radix;        // LC_NUMERIC's decimal point, 0 for '.'
    b32      win32;        // on Windows: platform facts, not paths
    VtCon    vtcon;        // writes to a console without VT (fdwrite)
    PathMode pathmode;     // how paths read and print (paths.cpp)
    PathCtx *paths;        // the mount table and the rest, from startup
    Str      exe;          // the shell's own image, native (OsInfo.exe)
    SniffCache *sniffs;    // Windows: what files hold, shared by subshells
    Editor     *editor;    // the line editor, made on first use, a
                           // subshell's its own (edit.cpp, editor)
    CompTable  *comps;     // compspecs (pcomplete.cpp)
    PcCur      *compcur;   // the running completion, for compopt
    i32         comptype;  // COMP_TYPE and COMP_KEY of the last completion
    i32         compkey;
    Hist        hist;      // command history (history.cpp)
    i64         cmdnumber; // \# in prompts: commands the reader ran, plus one
    i32         promptkind;  // the prompt decoding: 1 PS1, 2 PS2, 3 PS0,
                             // 4 PS4, or 0 (${x@P} alone)

    // Options
    b32      opt[O_COUNT];
    b32      shopt[S_COUNT];
    b32      posixsaved;     // posixshopts below hold the settings
    b32      posixshopts[5]; // before a temporary POSIXLY_CORRECT
    b32      cflag;        // started with -c
    b32      sflag;

    // Process
    i64      pid;
    i64      bashpid;      // BASHPID: differs in subshells
    Str      argv0;        // store copy of $0 after BASH_ARGV0=
    HashCmd **cmdhash;     // NHASHCMD buckets in the store, or null
    b32      inhandler;    // running command_not_found_handle
    i64      ppid;
    i64      lastbg;       // $!
    i64      uid;
    i64      euid;
    i64      gid;
    i64      egid;
    i64      start;        // ns since the epoch
    // RANDOM and SRANDOM, each with the BASHPID that seeded it: a
    // subshell, vproc or child process reseeds on first use, as bash's
    // subshells do, so that none repeats its parent's sequence
    Pcg      random;
    i64      randompid;
    Pcg      srandom;
    i64      srandompid;
    Str      cwd;          // native working directory, for the platform
                           // (empty: a virtual msys directory, as /proc,
                           // or POSIX: the process's own, with no name
                           // to use, OsInfo.cwderr)
    Str      wd;           // logical working directory (bash's
                           // the_current_working_directory), as PWD shows
    i32      cwderr;       // why cwd has no name at all, for pwd
    b32      wdlost;       // getcwd failed for pwd: bash has no name for
                           // its directory until it finds one (realwd)
    b32      wddot;        // bash then names it "." once cd'd to (cdlost)
    i32      fdlost;       // a vproc's descriptors left closed, no handle
                           // to copy them to (low ulimit -n): it fails
    Str      host;         // the host's name, as the shell started
    Str      mach;         // MACHTYPE as the shell started
    Str      user;         // USER (Windows: USERNAME) as the shell started
    Str      ownname;      // \u's name (ownuser), once looked up
    b32      ownnamed;
    Str      hosts;        // completion's host names, one per line,
    b32      hostsread;    // kept from HOSTFILE once there are any
    Str     *dirs;         // the directory stack under the working
    iz       ndirs;        // directory, bottom first (vars.cpp)
    i32      umask;        // the file mode mask once read (umaskhave);
    b32      umaskhave;    // once set (umaskmod), files this level makes
    b32      umaskmod;     // and programs it starts get it, not the
                           // process's, as bash's forked subshell's
    u64      disabled[2];  // enable -n: builtins by registry index
    Rlimit   rl[RL_COUNT]; // ulimit's table, read once (rlhave); in a
    b32      rlhave;       // subshell it changes alone and programs get
    b32      rlmod;        // it (rlmod), as bash's forked subshell's
    u64      exportgen;
    byte    *stacktop;     // stack position at sh_main
    iz       stackmax;     // usable stack below it
    i32      optchar;      // getopts: next option letter in $OPTIND's word
    b32      ingetopts;    // its own OPTIND updates keep the position
    Slice<u8> compargs;    // which args are name[sub] references (runsimple1)
    Str     *keptnames;    // a forked builtin's temporary bindings, still
    iz       nkept;        // bound (keeptemps)
    u8       cmdname[32];  // bash's this_command_name: a function's name
    i32      tracefd;      // BASH_XTRACEFD, or 2 (or 0 when never set)
    Str      lastarg;      // $_, in a store buffer of lastargcap bytes,
    iz       lastargcap;   // read through the dynamic variable _ while
    b32      lastargdirty; // no one assigned, unset or declared _
    i32      cmdnamelen;   // from its call until a simple command ends
    u8       lastwho[64];  // the last command whose $_ was assigned, not
    i32      lastwholen;   // dynamic: an integer _'s error names it
    Str      bltname;      // the builtin running (or "((") for messages
    Str     *bltargs;      // and its arguments, which compargs describes
    iz       nbltargs;
    Task    *psubs;        // procsubs started at this subshell level, to join
    i64      psubpid;      // the last procsub joined, and its status,
    i32      psubstatus;   // for a repeated wait
    Job     *jobs;         // background jobs, newest first (jobs.cpp)
    i32      curjob;       // job numbers of %+ and %-, or 0
    i32      prevjob;
    Bgstat  *bgstats;      // statuses of jobs no longer listed, for wait
    Coproc  *coprocs;      // coprocesses, newest first
    b32      stdinredir;   // input is a pipe or redirected: & keeps it,
                           // rather than reading /dev/null
    b32      forkstdin;    // the next compound command is a forked one's
                           // (forkedstdin): its redirections leave that
    b32      jobctl;       // job control is active: set -m, but not in a
                           // subshell other than a command substitution
    b32      incomsub;     // in a command substitution: fg and bg find
                           // no job of their own
    i32      catchfatal;   // a fatal error ends it with 1, not 127:
                           // bash's child for a ( ), comsub or compound
                           // command catches it (CATCH_LEVEL), as does
                           // its forked child around a builtin, which
                           // also ends it with 1 on set -e (CATCH_BUILTIN)
    b32      subchild;     // in bash's child for a ( ), comsub, procsub or
                           // compound command, which is not interactive
    b32      asyncsub;     // in bash's child for a compound command run
                           // with &, which numbers lines as not (fnline)
    b32      forked;       // the next simple command is a stage or job
                           // bash forks first: %N is no command there
    b32      forkstage;    // a stage, whose builtin or function bash runs
                           // a subshell level down once its words expand
    b32      bgpipe;       // the next pipeline is a job's, whose stages bash
                           // forks from the shell: one level down, not two
    b32      asyncnull;    // and a job whose input becomes /dev/null once
                           // its words expand, as in bash's child
    b32      asyncpct;     // the next simple command is "%N &", so bg
    i64      shellpgid;    // the shell's process group under job control
                           // (once set -m turned it on), else 0: no groups
    i64      startpgid;    // the group it started in, or 0 if the
                           // platform has none (OsInfo.pgid)
    Handle   jctty;        // with shellpgid: the terminal it hands to
                           // foreground jobs, or BADHANDLE
    i64      spawngrp;     // Spawn.pgid for the job being started
    b32      spawnfg;      // and it takes the terminal (a pipeline's first)
    b32      pipetail;     // the program is a grouped pipeline's last:
                           // its stop is reported (Sched.stopproc)
    b32      gated;        // a grouped pipeline is starting: its shell
    OsPipe   gate;         // stages wait for gate.w to close (closegate)
    i64      exitwarned;   // bash's this (1) and last (2) builtins: jobs, exit or logout
    b32      bifatal;      // the builtin's error ends a POSIX shell, if
                           // the builtin is special (usage, identifier)
    b32      bijump;       // and ends it even in a condition, as bash's
                           // eval and source jump on a syntax error

    // Signals and traps (trap.cpp)
    Str     *traps;        // NTRAP actions in the store, or null
    Str     *shown;        // what trap lists in a subshell until it sets one
    Sigproc *sig;          // this level's pending signals
    u64      hardign;      // ignored on entry: cannot be trapped
    u64      entryign;     // ignored on entry, as programs start
    u64      asyncign;     // INT and QUIT in a background job: ignored
                           // unless trapped, as bash without job control
    b32      trapacts;     // some trap has had an action: BASH_COMMAND shows
    i32      intrap;       // running trap actions
    i32      trapbusy;     // DEBUG, ERR, RETURN actions running: not again
    b32      debugdone;    // the parent ran DEBUG for this stage's command
    b32      xtracedone;   // and its direct start, retried, traced its words
    i32      trapstatus;   // $? before the running trap, for its exit
    i32      trapfuncs;    // funcdepth where it runs, for its return
    i32      killsig;      // this level is dying by this signal
    i32      childsig;     // the last foreground child died by this signal
    i64      childpid;     // and had this pid
    i32      taillevel;    // subshell level + 1 where tailnode is the last
    Node    *tailnode;     // command, which bash would exec: its death by a
                           // signal is the subshell's (reported by its parent)
    Node    *solenode;     // and its sole command, at taillevel (solecommand)
    b32      attail;       // running tailnode as bash would exec it
    Inplace  inplace;      // the program bash would exec in its place
    b32      inplacenow;   // running it: a script without #! keeps the
                           // level's pid, and SHLVL is lowered
    i64      parentpid;    // BASHPID of the level that made this one
    i32      oneshot;      // the next runsource is the text of -c (1), a
                           // comsub (2) or a procsub (3), whose last
                           // command bash execs (its startup_state 2)
    Node    *keepredirs;   // a background job's command: its redirections
                           // are not undone, as in bash's forked child, so
                           // a descriptor they replace closes at once
    b32      noreport;     // in command and process substitutions: no reports
    b32      intrread;     // in the read builtin: trap actions run at once
    b32      nolocwarn;    // binding a program's temporary environment
    b32      lcall;        // LC_ALL assigned, not empty: categories quiet
    Str     *undonames;    // a program's temporary environment, undone
    iz       nundo;        // ... once it is spawned (runprogram)
    Str     *undoargv;     // ... for this argv only
    iz       nundone;      // ... and how many it undid, for the hooks a
                           // script run in-process runs again
    b32      intredit;     // in the editor's read: a signal ends it (-4)
    i32      chldtraps;    // CHLD trap actions owed, one per child reaped
    b32      inchld;       // running one of them
    b32      execed;       // replaced by exec: no EXIT trap
    b32      exitran;      // the EXIT action ran (or runs): not again,
                           // though it stays listed, as bash
    b32      exitcalled;   // the exit builtin: EXIT trap in the function
    b32      exitpops;     // and the parses it leaves undo theirs (exitunwind)
    b32      execing;      // exec's program may replace the process
    b32      exectty;      // exec's program gets TSTP TTIN TTOU as the
                           // shell had them on entry (default_tty_job_signals)
    i32      errexited;    // set -e is ending this level: ERREXIT_*
    Undo    *errundo;      // the redirections that stay for the EXIT trap
    b32      fatalnest;    // a fatal error (or exit) left eval, source, a trap
    Undo    *fatalundo;    // action or ${ cmd; } begun with these (fatalunwind)
    i32      writeerr;     // why the last fdwrite failed
};

// Cygwin's extra options, set -o igncr and shopt completion_strip_exe,
// exist only in msys mode, as in Git Bash. Elsewhere the lists, names
// and SHELLOPTS/BASHOPTS are bash 5.3's.
static b32 hasoption(Shell *sh, i32 k)
{
    return k!=O_IGNCR || sh->pathmode==PM_MSYS;
}

static b32 hasshopt(Shell *sh, i32 k)
{
    return k!=S_COMPLETION_STRIP_EXE || sh->pathmode==PM_MSYS;
}

// Native mode starts out as busybox ash behaves: LINES and COLUMNS are
// left to the user, and an empty command line completes nothing (a
// slow search of PATH on Windows).
static void nativeoptions(Shell *sh)
{
    if (sh->pathmode != PM_NATIVE) return;
    sh->shopt[S_CHECKWINSIZE] = 0;
    sh->shopt[S_NO_EMPTY_CMD_COMPLETION] = 1;
}

// The options a shell starts with, which a script without #! also
// starts from (as bash's reinitialized subshell); with fresh, those a
// shell keeps across that, as bash, survive: the editing mode, history,
// igncr, login_shell and completion_strip_exe.
static void defaultoptions(Shell *sh, b32 fresh)
{
    static i32 optkeep[] = {O_EMACS, O_HISTORY, O_IGNCR, O_NOLOG, O_VI};
    static i32 shoptkeep[] = {S_COMPLETION_STRIP_EXE, S_LOGIN_SHELL};
    static i32 shoptson[] = {
        S_CHECKWINSIZE, S_CMDHIST, S_COMPLETE_FULLQUOTE, S_EXTQUOTE,
        S_FORCE_FIGNORE, S_GLOBASCIIRANGES, S_GLOBSKIPDOTS, S_HOSTCOMPLETE,
        S_INTERACTIVE_COMMENTS, S_PATSUB_REPLACEMENT, S_PROGCOMP,
        S_PROMPTVARS, S_SOURCEPATH,
    };
    b32 opt[O_COUNT]   = {};
    b32 shopt[S_COUNT] = {};
    if (fresh) {
        for (iz i = 0; i < countof(optkeep); i++) {
            opt[optkeep[i]] = sh->opt[optkeep[i]];
        }
        for (iz i = 0; i < countof(shoptkeep); i++) {
            shopt[shoptkeep[i]] = sh->shopt[shoptkeep[i]];
        }
    }
    for (i32 i = 0; i < O_COUNT; i++) sh->opt[i] = opt[i];
    for (i32 i = 0; i < S_COUNT; i++) sh->shopt[i] = shopt[i];
    sh->opt[O_BRACEEXPAND] = 1;
    sh->opt[O_HASHALL]     = 1;
    sh->opt[O_INTERACTIVECOMMENTS] = 1;
    for (iz i = 0; i < countof(shoptson); i++) {
        sh->shopt[shoptson[i]] = 1;
    }
    nativeoptions(sh);
    sh->posixsaved = 0;
}

// set -o igncr in effect: CRs vanish from command substitution output
// and from what read splits, as in Cygwin's bash.
static b32 igncr(Shell *sh)
{
    return sh->opt[O_IGNCR] && sh->pathmode==PM_MSYS;
}

// What the parser drops from its input: every CR in msys mode, each CR
// of a CRLF pair in native mode, nothing in POSIX mode.
static i32 crmode(Shell *sh)
{
    switch (sh->pathmode) {
    case PM_MSYS:   return CR_ALL;
    case PM_NATIVE: return CR_CRLF;
    case PM_POSIX:  return CR_KEEP;
    }
    return CR_KEEP;
}


// Diagnostics

[[noreturn]] static void escape(Shell *, i32 why);
static void closegate(Shell *);
static void opengate(Shell *);

// Before the shell appends to a capture that programs also write
// through pumps, let the pumps append whatever has arrived, so that
// output keeps the order in which it was written.
static void capturedrain(Sched *s, Capture *c)
{
    for (;;) {
        while (s->npending) {
            Io *io = os_wait(s->os, WAIT_POLL);
            if (!io) break;
            s->npending--;
            wake(s, (Task *)io->ctx);
        }
        b32 ready = 0;
        for (Task *t = c->pumps; t; t = t->sib) {
            ready |= t->state == TS_READY;
        }
        if (!ready) return;
        yield(s);
    }
}

static b32  sigtaken(Shell *);
static void waitdone(Shell *, u64 died, b32 failed);
static void takeossigs(Shell *);
static void sigfatal(Shell *);
static i32  waitintr(Shell *);
static u64  sigbit(i32);
static void runsigs(Shell *, Arena);
static void runexittrap(Shell *, Arena);
[[noreturn]] static void sigdie(Shell *, i32, Arena);
static Arena *scratchat(Shell *, i32);
static Str    bltidname(i32);  // builtins.cpp

// A write to a pipe without readers: as a process killed by SIGPIPE,
// the vproc ends silently with status 141, after its EXIT trap, if
// any (as bash catches SIGPIPE to run it). With a trap the write fails
// (EPIPE) and the trap runs at the next safe point; ignored, it fails.
// But a signal already sent to this level that would end it wins: a
// stage takes Ctrl-C only at a safe point, and its reader may die of
// it first, where in bash the terminal signals every stage at once.
static void sigpipe(Shell *sh)
{
    takeossigs(sh);
    sigfatal(sh);
    Str *t = sh->traps;
    if (t && t[13].data) {
        if (t[13].len) sh->sig->pending |= (u64)1 << 12;
        return;
    }
    if (sh->hardign & ((u64)1 << 12)) return;
    sigdie(sh, 13, *scratchat(sh, sh->capdepth+1));
}

static b32 fileistty(Shell *, File *);

// Write to one of the shell's descriptors, through its current file. A
// pipe without readers is the writer's death (sigpipe), unless it writes
// as a program of its own (applets.cpp), which finds it in writeerr.
static b32 fdwrite(Shell *sh, i32 fd, Str s, b32 program = 0)
{
    sh->writeerr = E_BADF;
    if (fd<0 || fd>=FDMAX) return 0;
    File *f = sh->fds->fd[fd];
    if (!f || !(f->flags & OF_WRITE)) return 0;
    i32 err = 0;
    switch (f->kind) {
    case F_OS:
        if (!s.len) return 1;
        if (f->full) {
            err = E_NOSPC;
            break;
        }
        if (fileistty(sh, f) && f->tty==3) {
            // A Windows console without VT: escapes interpreted, as
            // busybox-w32 does for its own output
            vtconwrite(sh->os, f->h, &sh->vtcon, s);
            return 1;
        }
        err = taskwrite(sh->sched, f->h, s.data, s.len);
        break;
    case F_CAPTURE:
        if (((Capture *)f->cap)->pumps) {
            capturedrain(sh->sched, (Capture *)f->cap);
        }
        tracewrite(sh->sched, &((Capture *)f->cap)->wtrace);
        print(f->cap, s);
        return 1;
    case F_MEM:
        return 0;
    case F_PIPE:
        err = pipewrite(sh->sched, f->pipe, s.data, s.len);
        break;
    case F_CLIP:
        if (!s.len) return 1;
        clipsettle(sh->sched);
        err = clipappend(sh->sched, f->clip, s) ? clipsync(sh->sched, f->clip)
                                                : E_NOMEM;
        break;
    }
    if (err == E_PIPE) {
        if (!program) sigpipe(sh);
    } else if (err && sh->sched->cur->intr) {
        sigtaken(sh);  // a signal that kills this level does so now
    }
    sh->writeerr = err;
    return !err;
}

// Write out the running builtin's pending output before a diagnostic,
// keeping the order of bash's line-buffered stdout. On failure it stays
// buffered so that the builtin's final write reports the error.
static void flushbout(Shell *sh)
{
    if (sh->bout && sh->bout->b.len) {
        sh->bout->wrote = 1;
        if (fdwrite(sh, 1, finish(&sh->bout->b))) sh->bout->b.len = 0;
    }
}

// bash's shell_name, for \s in prompts and an interactive shell's
// diagnostics: argv[0], replaced by the $0 that -c names, and that by
// each assignment to BASH_ARGV0.
static Str shellnameof(Shell *sh)
{
    if (sh->argv0.data) return sh->argv0;
    return sh->cname.data ? sh->cname : sh->shellname;
}

// The name that starts a diagnostic: as bash, the file of the running
// code if sourced, else the script, else $0 (which BASH_ARGV0 sets).
static Str errname(Shell *sh)
{
    if (sh->interactive) return progbase(shellnameof(sh));  // as bash
    if (sh->srcname.len) return sh->srcname;
    b32 script = !sh->cflag && !sh->interactive;
    return script || !sh->argv0.data ? sh->name : sh->argv0;
}

// The message prefix: "NAME: line N: " for scripts and -c, as bash
// prints it, or just "NAME: " when interactive.
static void msgprefix(Shell *sh, Buf *b)
{
    print(b, errname(sh));
    print(b, ": ");
    if (!sh->interactive) {
        print(b, "line ");
        print(b, (i64)sh->line);
        print(b, ": ");
    }
}

// Report an error on the shell's standard error.
// A message (or another string argument) built with the caller's copy
// of scratch, as in f(sh, scratch, concat(&scratch, ...)), may sit where
// this copy starts (the order of evaluation is unspecified): allocate
// past it. It may also start below the copy, when concat extended a
// string that ended at the tip. The copy's end is stale if building the
// message committed more, so the message is placed by the reservation's
// limit.
static void skipmsg(Arena *scratch, Str msg)
{
    byte *end   = (byte *)(msg.data + msg.len);
    byte *limit = scratch->mem ? scratch->mem->limit : scratch->end;
    if (msg.len && end>scratch->beg && end<=limit) {
        scratch->beg = end;
    }
}

// Unlike a builtin's error, a shell error at a line below 1 (after a
// parse that ended at end of input) drops "line N: ", as bash.
static void shellerror(Shell *sh, Arena scratch, Str msg)
{
    flushbout(sh);
    skipmsg(&scratch, msg);
    Buf b(&scratch, msg.len+64);
    if (sh->line > 0) {
        msgprefix(sh, &b);
    } else {
        print(&b, errname(sh));
        print(&b, ": ");
    }
    print(&b, msg);
    putbyte(&b, '\n');
    fdwrite(sh, 2, finish(&b));
}

// After an error bash reports with report_error: under set -e it ends
// the shell then and there, in a condition too (but see errexitoff),
// with $? or else 1, its EXIT action running where exit's does.
static b32 reportexits(Shell *sh)
{
    return sh->opt[O_ERREXIT] && !sh->errexitoff;
}

static void reportexit(Shell *sh)
{
    if (reportexits(sh)) {
        sh->status     = sh->status ? sh->status : 1;
        sh->exiting    = 1;
        sh->exitcalled = 1;
        sh->exitline   = sh->line + 1;
        escape(sh, ESC_EXIT);
    }
}

// An assignment to a readonly variable, as bash's err_readonly.
static void readonlyerror(Shell *sh, Arena scratch, Str name)
{
    shellerror(sh, scratch, concat(&scratch, name, ": readonly variable"));
    reportexit(sh);
}

// Report "NAME: line N: CMD: MSG", as builtins do.
static void builtinerror(Shell *sh, Arena scratch, Str cmd, Str msg)
{
    flushbout(sh);
    skipmsg(&scratch, msg);
    skipmsg(&scratch, cmd);
    Buf b(&scratch, msg.len+cmd.len+64);
    msgprefix(sh, &b);
    if (cmd.len) {
        print(&b, cmd);
        print(&b, ": ");
    }
    print(&b, msg);
    putbyte(&b, '\n');
    fdwrite(sh, 2, finish(&b));
}

// A POSIX library run has no process groups (OsInfo.pgid is 0), so no
// job control: monitor stays off there, and turning it on fails. The
// Windows library keeps its console job control.
static b32 nojobctl(Shell *sh)
{
    return LIBMODE && !sh->win32 && !sh->startpgid;
}

static Str concat3(Arena *a, Str x, Str y, Str z)
{
    Buf b(a, x.len+y.len+z.len);
    print(&b, x);
    print(&b, y);
    print(&b, z);
    return finish(&b);
}

// A refusal the library's host gave a reason for, which UB_LOUD reports
// where the shell would go on as if the file weren't there.
// Library only: callers test it under if constexpr (LIBMODE).
static b32 loudrefusal(Shell *sh, i32 err)
{
    if constexpr (LIBMODE) {
        return err>=E_HOST && err<E_HOST+NHOSTERR && lib_loud(sh->os);
    } else {
        return 0;
    }
}

// A refusal the library's host gave a reason for that stands for
// E_NOENT, so the file counts as absent all the same. Callers write
// err==E_NOENT || (LIBMODE && hostnoent(err)), or test it under if
// constexpr (LIBMODE), forms the compiler drops from the executables
// before they could change a register (a plain helper call doesn't).
static b32 hostnoent(i32 err)
{
    if constexpr (LIBMODE) {
        return lib_hosterrno(err) == E_NOENT;
    } else {
        return 0;
    }
}

// glibc's strerror text for the errno values the platforms report.
static Str errtext(i32 err)
{
    if constexpr (LIBMODE) {
        if (err>=E_HOST && err<E_HOST+NHOSTERR) {
            Str r = lib_hosttext(err);  // a host refused, in its words
            return r.len ? r : errtext(lib_hosterrno(err));
        }
    }
    switch (err) {
    case E_PERM:   return "Operation not permitted";
    case E_NOENT:  return "No such file or directory";
    case E_SRCH:   return "No such process";
    case E_INTR:   return "Interrupted system call";
    case E_IO:     return "Input/output error";
    case E_NXIO:   return "No such device or address";
    case E_2BIG:   return "Argument list too long";
    case E_NOEXEC: return "Exec format error";
    case E_BADF:   return "Bad file descriptor";
    case E_CHILD:  return "No child processes";
    case E_AGAIN:  return "Resource temporarily unavailable";
    case E_NOMEM:  return "Cannot allocate memory";
    case E_ACCES:  return "Permission denied";
    case E_FAULT:  return "Bad address";
    case E_BUSY:   return "Device or resource busy";
    case E_EXIST:  return "File exists";
    case E_XDEV:   return "Invalid cross-device link";
    case E_NODEV:  return "No such device";
    case E_NOTDIR: return "Not a directory";
    case E_ISDIR:  return "Is a directory";
    case E_INVAL:  return "Invalid argument";
    case E_NFILE:  return "Too many open files in system";
    case E_MFILE:  return "Too many open files";
    case E_NOTTY:  return "Inappropriate ioctl for device";
    case E_TXTBSY: return "Text file busy";
    case E_FBIG:   return "File too large";
    case E_NOSPC:  return "No space left on device";
    case E_SPIPE:  return "Illegal seek";
    case E_ROFS:   return "Read-only file system";
    case E_MLINK:  return "Too many links";
    case E_PIPE:   return "Broken pipe";
    case E_DOM:    return "Numerical argument out of domain";
    case E_RANGE:  return "Numerical result out of range";
    case E_DEADLK: return "Resource deadlock avoided";
    case E_NAMETOOLONG: return "File name too long";
    case E_NOSYS:  return "Function not implemented";
    case E_NOTEMPTY: return "Directory not empty";
    case E_LOOP:   return "Too many levels of symbolic links";
    case E_DQUOT:  return "Disk quota exceeded";
    }
    return "Unknown error";
}

// A builtin's failed write to its output, as bash's sh_wrerror reports
// it: other reasons than these show as EBADF there.
static void writeerror(Shell *sh, Arena scratch, Str name, i32 e)
{
    b32 keep = e==E_PIPE || e==E_NOSPC || e==E_ACCES || e==E_NOMEM ||
               e==E_FBIG || e==E_DQUOT;
    Str msg  = concat(&scratch, "write error: ", errtext(keep ? e : E_BADF));
    builtinerror(sh, scratch, name, msg);
}


// Files

static File *newfile(Shell *sh, i32 kind, i32 flags)
{
    File *f = (File *)salloc(sh->store, sizeof(File));
    f->kind  = kind;
    f->flags = flags;
    f->refs  = 1;
    return f;
}

// Is the file a terminal? Asked once per File, since a handle never
// changes what it is (read asks on every call).
static b32 fileistty(Shell *sh, File *f)
{
    if (!f || f->kind!=F_OS) return 0;
    if (!f->tty) {
        f->tty = os_isatty(sh->os, f->h) ? 2 : 1;
        if (f->tty==2 && os_tty(sh->os, f->h, f->h, TTY_QUERY).legacy) {
            f->tty = 3;
        }
    }
    return f->tty >= 2;
}

// Can the file seek? Asked once per File, as fileistty.
static b32 fileseekable(Shell *sh, File *f)
{
    if (!f || f->kind!=F_OS) return 0;
    if (!f->seek) f->seek = os_seek(sh->os, f->h, 0, 1)>=0 ? 2 : 1;
    return f->seek == 2;
}

// A builtin's output the platform gathered may fail only as the file
// closes, so later than bash's builtin, which flushes its own: that
// builtin reports it, at its line, and if no command began since, so
// that bash's status would be its, the status is 1. The store's free
// end serves for the message, as for refwarning.
static void fileunref(Shell *sh, File *f)
{
    if (!f || --f->refs) return;
    if (f->kind == F_OS) {
        i32 err = os_close(sh->os, f->h);
        if (err && f->writer) {
            i32 line = sh->line;
            sh->line = f->wline;
            writeerror(sh, sh->store->a, bltidname(f->writer), err);
            sh->line = line;
            if (f->wseq == sh->cmdseq) sh->status = 1;
        }
    } else if (f->kind == F_PIPE) {
        pipeclose(sh->sched, f->pipe, !(f->flags & OF_READ));
    } else if (f->kind == F_CLIP) {
        clipunref(sh->sched, f->clip);
    }
    if (f->ownmem) {
        sfreestr(sh->store, f->mem);
    }
    sfree(sh->store, f, sizeof(File));
}

// Point descriptor fd at f, taking over the caller's reference. With
// keep set the change is permanent (exec), otherwise it is recorded in
// the undo list. A subshell restores its descriptors with restorefds.
static void fdset(Shell *sh, i32 fd, File *f, b32 keep, Arena *scratch)
{
    Fdtab *t = sh->fds;
    if (keep) {
        fileunref(sh, t->fd[fd]);
    } else {
        Undo *u = alloc<Undo>(scratch);
        u->fd   = fd;
        u->old  = t->fd[fd];
        u->psub = 0;
        u->next = sh->undo;
        sh->undo = u;
    }
    t->fd[fd] = f;
    if (f && fd>=t->top) {
        t->top = fd + 1;
    }
}

// Reverse redirections back to a saved point.
static void unwind(Shell *sh, Undo *to)
{
    Fdtab *t = sh->fds;
    while (sh->undo != to) {
        Undo *u = sh->undo;
        fileunref(sh, t->fd[u->fd]);
        t->fd[u->fd] = u->old;
        sh->undo = u->next;
        if (u->psub) sfree(sh->store, u, sizeof(Undo));
    }
    while (t->top && !t->fd[t->top-1]) {
        t->top--;
    }
}

// Open a procsub's descriptor until the command ends: its record is in
// the store, since expansions may run in short-lived arenas.
static void fdsetpsub(Shell *sh, i32 fd, File *f)
{
    Fdtab *t = sh->fds;
    Undo  *u = (Undo *)salloc(sh->store, sizeof(Undo));
    u->fd   = fd;
    u->old  = t->fd[fd];
    u->psub = 1;
    u->next = sh->undo;
    sh->undo = u;
    t->fd[fd] = f;
    if (fd >= t->top) t->top = fd + 1;
}

// Close the procsub descriptors opened since a saved point, keeping
// the other redirections (exec makes those permanent).
static void closepsubs(Shell *sh, Undo *to)
{
    Fdtab *t = sh->fds;
    for (Undo **p = &sh->undo; *p != to;) {
        Undo *u = *p;
        if (!u->psub) {
            p = &u->next;
            continue;
        }
        *p = u->next;
        fileunref(sh, t->fd[u->fd]);
        t->fd[u->fd] = u->old;
        sfree(sh->store, u, sizeof(Undo));
    }
    while (t->top && !t->fd[t->top-1]) {
        t->top--;
    }
}

// The descriptors of a subshell's parent, each with a reference of
// its own: exec's changes in the subshell last until it ends.
static Fdsave savefds(Shell *sh, Arena *a)
{
    Fdtab *t = sh->fds;
    Fdsave r = {};
    r.top = t->top;
    r.fd  = alloc<File *>(a, r.top);
    for (i32 fd = 0; fd < r.top; fd++) {
        r.fd[fd] = t->fd[fd];
        if (r.fd[fd]) r.fd[fd]->refs++;
    }
    return r;
}

// Put back the saved descriptors once the subshell's own redirections
// are undone, closing whatever exec left open there.
static void restorefds(Shell *sh, Fdsave s)
{
    Fdtab *t = sh->fds;
    for (i32 fd = 0; fd < t->top; fd++) {
        fileunref(sh, t->fd[fd]);
        t->fd[fd] = fd<s.top ? s.fd[fd] : 0;
    }
    for (i32 fd = t->top; fd < s.top; fd++) {
        t->fd[fd] = s.fd[fd];
    }
    t->top = s.top;
}

// Make the redirections recorded since a saved point permanent, as if
// made with keep set.
static void commitredirs(Shell *sh, Undo *to)
{
    while (sh->undo != to) {
        Undo *u = sh->undo;
        fileunref(sh, u->old);
        sh->undo = u->next;
    }
}

// Read up to len bytes from a file or descriptor. Returns 0 at end of
// file and -1 on error.
static iz fileread(Shell *sh, File *f, u8 *buf, iz len)
{
    if (!f || !(f->flags & OF_READ)) return -1;
    switch (f->kind) {
    case F_OS:
    case F_PIPE:
        for (;;) {
            iz n = f->kind==F_OS ? taskread(sh->sched, f->h, buf, len)
                                 : piperead(sh->sched, f->pipe, buf, len);
            // A signal may have failed the read: one that kills this
            // level does so, the read builtin runs trap actions at
            // once, as bash, and the read resumes. That code runs with
            // the read's deadline and interruptibility put aside
            if (n >= 0) return n;
            Armed a = taskdisarm(sh->sched);
            b32 intrread = sh->intrread;
            b32 intredit = sh->intredit;
            sh->intrread = sh->intredit = 0;
            b32 taken = sigtaken(sh);
            if (taken && intrread) runsigs(sh, {});
            sh->intrread = intrread;
            sh->intredit = intredit;
            b32 late = taskrearm(sh->sched, a);
            if (!taken) return n;
            if (late) {
                sh->sched->cur->timedout = 1;  // even with input waiting
                return -1;
            }
            if (intredit) return -4;  // the editor looks at its size
        }
    case F_MEM: {
        iz n = f->mem.len - f->pos;
        n = n<len ? n : len;
        copybytes(buf, f->mem.data+f->pos, n);
        f->pos += n;
        return n;
    }
    case F_CAPTURE:
        return -1;
    }
    return -1;
}

static iz fdread(Shell *sh, i32 fd, u8 *buf, iz len)
{
    return fd<0 || fd>=FDMAX ? -1 : fileread(sh, sh->fds->fd[fd], buf, len);
}

// Why a read of f failed, as errno would tell: not open for reading,
// a directory, or else other (E_IO, say).
static i32 readerror(Shell *sh, File *f, i32 other)
{
    if (!f || !(f->flags & OF_READ)) return E_BADF;
    if (f->kind==F_OS && os_fstat(sh->os, f->h).type==FT_DIR) return E_ISDIR;
    return other;
}

// Unwind to the innermost escape point.
[[noreturn]] static void escape(Shell *sh, i32 why)
{
    closegate(sh);  // a grouped pipeline's stages run on
    // A builtin's output buffer lives in its frame, which is now gone,
    // as do the evaluations it leaves: those around the escape point
    // go on, even where nothing else is put back
    sh->bout     = sh->esc->bout;
    sh->arith    = sh->esc->arith;
    sh->esc->why = why;
    jmpback(sh->esc->jmp);
}

// Set up an escape point, saving the state escrestore puts back. The
// caller then calls jmpset(e->jmp) in its own frame. A field added to
// Escape's saved state is saved here and restored in escrestore.
static void escenter(Shell *sh, Escape *e)
{
    e->why        = 0;
    e->up         = sh->esc;
    e->undo       = sh->undo;
    e->frame      = sh->frame;
    e->loopdepth  = sh->loopdepth;
    e->bout       = sh->bout;
    e->lexer      = sh->lexer;
    e->current    = sh->current;
    e->iname      = sh->iname;
    e->srcname    = sh->srcname;
    e->bltname    = sh->bltname;
    e->bltargs    = sh->bltargs;
    e->nbltargs   = sh->nbltargs;
    e->compargs   = sh->compargs;
    e->arith      = sh->arith;
    e->compcur    = sh->compcur;
    e->noerrexit  = sh->noerrexit;
    e->errexitoff = sh->errexitoff;
    e->evaldepth  = sh->evaldepth;
    e->sourcedepth = sh->sourcedepth;
    e->capdepth   = sh->capdepth;
    e->tracedepth = sh->tracedepth;
    e->promptkind = sh->promptkind;
    e->intrap     = sh->intrap;
    e->trapbusy   = sh->trapbusy;
    e->trapstatus = sh->trapstatus;
    e->trapfuncs  = sh->trapfuncs;
    e->hold       = sh->store->hold;
    e->ctlline    = sh->ctlline;
    e->linesaves  = sh->linesaves;
    e->rawline    = sh->rawline;
    e->redirs     = sh->redirs;
    e->inchld     = sh->inchld;
    e->nolocwarn  = sh->nolocwarn;
    e->attail     = sh->attail;
    e->inplacenow = sh->inplacenow;
    e->intrread   = sh->intrread;
    e->ingetopts  = sh->ingetopts;
    e->listing    = sh->listing;
    e->viacommand = sh->viacommand;
    e->fatalnest  = sh->fatalnest;
    e->fatalundo  = sh->fatalundo;
    sh->esc = e;
}

// Leave an escape point: on the normal path, or before passing the
// escape on.
static void escleave(Shell *sh, Escape *e)
{
    sh->esc = e->up;
}

// Put back the state saved at e, but neither the escape point nor the
// redirections: by itself, for a frame that passes the escape on.
static void escrestore(Shell *sh, Escape *e)
{
    sh->loopdepth  = e->loopdepth;
    sh->bout       = e->bout;
    sh->lexer      = e->lexer;
    sh->current    = e->current;
    sh->iname      = e->iname;
    sh->srcname    = e->srcname;
    sh->bltname    = e->bltname;
    sh->bltargs    = e->bltargs;
    sh->nbltargs   = e->nbltargs;
    sh->compargs   = e->compargs;
    sh->arith      = e->arith;
    sh->compcur    = e->compcur;
    sh->noerrexit  = e->noerrexit;
    sh->errexitoff = e->errexitoff;
    sh->evaldepth  = e->evaldepth;
    sh->sourcedepth = e->sourcedepth;
    sh->capdepth   = e->capdepth;
    sh->tracedepth = e->tracedepth;
    sh->promptkind = e->promptkind;
    sh->intrap     = e->intrap;
    sh->trapbusy   = e->trapbusy;
    sh->trapstatus = e->trapstatus;
    sh->trapfuncs  = e->trapfuncs;
    storerehold(sh->store, e->hold);  // the abandoned holders are gone
    sh->ctlline    = e->ctlline;
    sh->linesaves  = e->linesaves;
    sh->rawline    = e->rawline;
    sh->redirs     = e->redirs;
    sh->inchld     = e->inchld;
    sh->nolocwarn  = e->nolocwarn;
    sh->attail     = e->attail;
    sh->inplacenow = e->inplacenow;
    sh->intrread   = e->intrread;
    sh->ingetopts  = e->ingetopts;
    sh->listing    = e->listing;
    sh->viacommand = e->viacommand;
    sh->fatalnest  = e->fatalnest;
    sh->fatalundo  = e->fatalundo;
}

// After the jump back to e, at a site that carries on in this shell:
// leave the escape point, undo the redirections made since, and put
// back everything else the abandoned frames changed.
static void escresume(Shell *sh, Escape *e)
{
    escleave(sh, e);
    unwind(sh, e->undo);
    escrestore(sh, e);
}
