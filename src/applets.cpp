// Small programs in-process: cat, head, wc, basename, dirname, rm, mkdir
// and touch, which scripts start by the hundred and Windows takes 10 to
// 25 ms to start, for microseconds of work.
//
// Not builtins: `type`, `hash`, PATH and functions see the programs. A
// command that has come as far as starting one (runprogram) is done here
// instead when it is known to come out the same: the program is one of
// two known kinds (Sniff, imagetarget), an MSYS2 coreutils program or
// w64devkit's busybox, and its arguments are in the plain forms below,
// where the two agree byte for byte (tools/applets). Whatever could make
// a difference or an error is left to the program: this must decide so
// before it has read its input or written anything. UNABASHED_APPLETS=0
// in a command's environment starts every program; =trace reports on
// standard error what was done with each command that names an applet.
// This is free and unencumbered software released into the public domain.

enum : i32 {
    AP_NONE,
    AP_BASENAME,
    AP_CAT,
    AP_DIRNAME,
    AP_HEAD,
    AP_MKDIR,
    AP_RM,
    AP_TOUCH,
    AP_WC,
};

enum : iz {
    APPLETBUF   = (iz)1<<16,
    APPLETPIPE  = 1<<12,  // head's reads: what it reads past its lines is lost
    APPLETFILES = 16,     // held open at once
    APPLETPATH  = 240,    // longer paths are the programs' affair
};

struct Applet {
    i32        kind;
    b32        cygwin;    // the MSYS2 program, else busybox
    b32        bytes;     // -c, for head and wc
    b32        force;     // rm -f
    b32        parents;   // mkdir -p
    i64        count;     // head's lines or bytes
    Str        name;
    Slice<Str> args;      // operands
    i32        nopen;
    Handle     open[APPLETFILES];
};

static i32 memfiletype(Shell *, File *);  // exec.cpp
static b32 fgjobctl(Shell *);

static i32 appletkind(Str name)
{
    static Str const names[] = {
        "", "basename", "cat", "dirname", "head", "mkdir", "rm", "touch", "wc",
    };
    if (name.len>4 && equalfold(taketail(name, 4), ".exe")) name = cuttail(name, 4);
    for (i32 i = 1; i < countof(names); i++) {
        if (equalfold(name, names[i])) return i;
    }
    return AP_NONE;
}

// The options and operands, in the forms done here only.
static b32 appletparse(Applet *p, Slice<Str> argv)
{
    iz i = 1;
    p->count = 10;
    for (; i<argv.len && argv[i].len>1 && argv[i][0]=='-' && (i==1 || p->kind==AP_RM);) {
        Str o = cuthead(argv[i++], 1);
        switch (p->kind) {
        case AP_HEAD: {
            if (o[0]=='n' || o[0]=='c') {
                p->bytes = o[0] == 'c';
                o = cuthead(o, 1);
                if (!o.len && i==argv.len) return 0;
                o = o.len ? o : argv[i++];
            }
            if (!o.len || o.len>15 || (o.len>1 && o[0]=='0')) return 0;
            p->count = 0;
            for (iz k = 0; k < o.len; k++) {
                if (o[k]<'0' || o[k]>'9') return 0;
                p->count = p->count*10 + o[k] - '0';
            }
        } break;
        case AP_MKDIR:
            if (o != "p") return 0;
            p->parents = 1;
            break;
        case AP_RM:
            // -r only helps where there are directories: not here
            for (iz k = 0; k < o.len; k++) {
                if (o[k]!='f' && o[k]!='r' && o[k]!='R') return 0;
                p->force |= o[k] == 'f';
            }
            break;
        case AP_WC:
            if (o!="l" && o!="c") return 0;
            p->bytes = o == "c";
            break;
        default:
            return 0;
        }
    }
    if (i==1 && p->kind==AP_WC) return 0;  // three counts: the columns differ
    p->args = {argv.data+i, argv.len-i, argv.len-i};
    iz n = p->args.len;
    for (iz k = 0; k < n; k++) {
        if (!p->args[k].len || p->args[k][0]=='-') return 0;
    }
    switch (p->kind) {
    case AP_BASENAME: return n==1 || n==2;
    case AP_CAT:      return n <= APPLETFILES;
    case AP_DIRNAME:  return n == 1;
    case AP_HEAD:     return n <= 1;
    case AP_MKDIR:    return p->parents ? n>0 : n==1;
    case AP_RM:       return p->force || n==1;
    case AP_TOUCH:    return n > 0;
    case AP_WC:       return n <= 1;
    }
    return 0;
}

// Is a name printed as it is by any program in any locale, and not taken
// for a pattern by a program that expands its own arguments?
static b32 appletplain(Str s)
{
    for (iz i = 0; i < s.len; i++) {
        u8 c = s[i];
        if (c<0x20 || c>0x7e || c=='\\' || c=='*' || c=='?' || c=='[') return 0;
    }
    return 1;
}

// The file an operand names, or null where the program may find another
// one: names that Win32 or Cygwin rewrite, patterns, virtual files, and
// a rooted path, unless both have the same root (the MSYS2 program its
// own installation, busybox the current drive).
static Str appletpath(Shell *sh, Arena *a, Applet *p, Str arg, Str root)
{
    iz beg = hasdrive(arg) ? 2 : 0;
    if (beg && (arg.len<4 || !pathsep(arg[2]))) return {};
    if (!beg && pathsep(arg[0])) {
        b32 drive = arg.len>3 && arg[2]=='/' && lowercase(arg[1])>='a' && lowercase(arg[1])<='z';
        if (!p->cygwin || (!drive && !root.len)) return {};
        if (arg[1]=='/' || arg[1]=='\\') return {};
    }
    iz part = beg;
    for (iz i = beg; i <= arg.len; i++) {
        u8 c = i<arg.len ? arg[i] : '/';
        if (c<0x20 || c==0x7f) return {};
        switch (c) {
        case '\\':
            if (p->cygwin) return {};
            break;
        case '"': case '*': case ':': case '<': case '>':
        case '?': case '[': case '|':
            return {};
        }
        if (!pathsep(c)) continue;
        Str  s    = {arg.data+part, i-part};
        b32  dots = s=="." || s=="..";
        if (s.len && !dots && (s[s.len-1]=='.' || s[s.len-1]==' ')) return {};
        part = i + 1;
    }
    if (pathsep(arg[arg.len-1])) return {};
    for (iz i = 0; i < arg.len;) {
        iz at = i;
        if (utf8decode(arg, &i)>=0x80 && i==at+1) return {};  // invalid
    }
    PathRes r = resolve(sh, a, arg);
    if (!r.ok || r.kind!=PK_FILE || r.sub.len || r.literal || !hasdrive(r.native)) return {};
    return r.native.len<APPLETPATH ? r.native : Str{};
}

// Would Cygwin take a missing file for another one: with .exe, which it
// leaves out, or a shortcut that stands for a link?
static b32 appletalias(Shell *sh, Arena a, Applet *p, Str path)
{
    if (!p->cygwin) return 0;
    Str ext[] = {".exe", ".lnk"};
    for (i32 i = 0; i < countof(ext); i++) {
        Stat st = os_stat(sh->os, a, concat(&a, path, ext[i]), ST_NOEXEC);
        if (st.err != E_NOENT) return 1;
    }
    return 0;
}

// Open a plain file to read, with its status: not a directory or device,
// nor what Cygwin stores for a symbolic link. Closed by appletclose.
static b32 appletopen(Shell *sh, Arena a, Applet *p, Str path, Stat *st)
{
    Opened o = os_open(sh->os, a, path, OF_READ, 0);
    if (o.err) return 0;
    p->open[p->nopen++] = o.h;
    *st = os_fstat(sh->os, o.h);
    if (st->err || st->type!=FT_FILE) return 0;
    if (p->cygwin && st->size>=10) {
        u8 magic[10];
        if (os_read(sh->os, o.h, magic, countof(magic))!=countof(magic) ||
                os_seek(sh->os, o.h, 0, 0) || Str{magic, countof(magic)}=="!<symlink>") {
            return 0;
        }
    }
    return 1;
}

static void appletclose(Shell *sh, Applet *p)
{
    while (p->nopen) os_close(sh->os, p->open[--p->nopen]);
}

static i32 appletfail(Shell *sh, Arena a, Applet *p, Str what, i32 err)
{
    Buf b(&a, 128);
    print(&b, p->name);
    print(&b, what);
    print(&b, errtext(err));
    print(&b, "\n");
    fdwrite(sh, 2, finish(&b), 1);
    return 1;
}

// Write to standard output: 0, or the status the program ends with then,
// death by SIGPIPE for a pipe no one reads.
static i32 appletwrite(Shell *sh, Arena a, Applet *p, Str s)
{
    if (fdwrite(sh, 1, s, 1)) return 0;
    i32 err = sh->writeerr;
    if (err == E_PIPE) {
        sh->childsig = 13;
        return 128 + 13;
    }
    return appletfail(sh, a, p, ": write error: ", err);
}

// Read from the open file h, or from standard input if it is BADHANDLE.
// A safe point first: a signal that ends the shell is not kept waiting.
static iz appletread(Shell *sh, Handle h, u8 *buf, iz len)
{
    takeossigs(sh);
    sigfatal(sh);
    return h==BADHANDLE ? fdread(sh, 0, buf, len) : os_read(sh->os, h, buf, len);
}

// What standard input is to a program (see materialize): its type, or
// FT_NONE for one to leave to the program.
static i32 appletinput(Shell *sh)
{
    File *f = sh->fds->fd[0];
    if (!f || !(f->flags & OF_READ)) return FT_NONE;
    if (f->kind == F_MEM)  return memfiletype(sh, f);
    if (f->kind == F_PIPE) return FT_PIPE;
    if (f->kind!=F_OS || fileistty(sh, f)) return FT_NONE;
    i32 type = os_fstat(sh->os, f->h).type;
    return type==FT_FILE || type==FT_PIPE ? type : FT_NONE;
}

static i32 appletcat(Shell *sh, Arena a, Applet *p)
{
    u8 *buf = allocbytes(&a, APPLETBUF);
    for (i32 i = 0; i < (p->nopen ? p->nopen : 1); i++) {
        for (;;) {
            iz n = appletread(sh, p->nopen ? p->open[i] : BADHANDLE, buf, APPLETBUF);
            if (n < 0) return appletfail(sh, a, p, ": read error: ", E_IO);
            if (!n) break;
            if (i32 st = appletwrite(sh, a, p, {buf, n})) return st;
        }
    }
    return 0;
}

static i32 applethead(Shell *sh, Arena a, Applet *p, i32 input)
{
    Handle h    = p->nopen ? p->open[0] : BADHANDLE;
    iz     cap  = h==BADHANDLE && input!=FT_FILE ? (iz)APPLETPIPE : (iz)APPLETBUF;
    u8    *buf  = allocbytes(&a, cap);
    i64    left = p->count;
    while (left > 0) {
        iz want = p->bytes && left<cap ? (iz)left : cap;
        iz n    = appletread(sh, h, buf, want);
        if (n < 0) return appletfail(sh, a, p, ": read error: ", E_IO);
        if (!n) break;
        iz take = n;
        if (p->bytes) {
            left -= n;
        } else {
            for (take = 0; take<n && left; take++) left -= buf[take] == '\n';
        }
        if (h==BADHANDLE && take<n && input==FT_FILE) {
            // The next program goes on after the last line
            File *f = sh->fds->fd[0];
            if (f->kind == F_MEM) {
                f->pos -= n - take;
            } else {
                os_seek(sh->os, f->h, take-n, 1);
            }
        }
        if (i32 st = appletwrite(sh, a, p, {buf, take})) return st;
    }
    File *f = sh->fds->fd[0];
    if (h==BADHANDLE && p->count && f->kind==F_MEM && input==FT_PIPE) {
        f->pos = f->mem.len;  // gone with the program's buffer
    }
    return 0;
}

// Newlines in s, sixteen bytes at a time (eight without vector types).
static iz countlines(Str s)
{
#if UB_MSVC
    iz  n    = 0;
    iz  i    = 0;
    u64 ones = 0x0101010101010101;
    for (; s.len-i >= 8; i += 8) {
        u64 v;
        __builtin_memcpy(&v, s.data+i, sizeof(v));
        v ^= ones * '\n';                                   // matches are zero
        v  = ~(((v & ones*0x7f) + ones*0x7f) | v) & ones*0x80;  // only they get 0x80
        n += (iz)((v>>7)*ones >> 56);
    }
#else
    typedef u8 Vec __attribute__((vector_size(16)));
    iz n = 0;
    iz i = 0;
    while (s.len-i >= (iz)sizeof(Vec)) {
        Vec sums = {};  // each byte's count, at most 255
        for (i32 k = 0; k<255 && s.len-i>=(iz)sizeof(Vec); k++) {
            Vec v;
            __builtin_memcpy(&v, s.data+i, sizeof(v));
            sums -= (Vec)(v == '\n');  // a match is all ones, -1
            i += (iz)sizeof(v);
        }
        for (i32 k = 0; k < (i32)sizeof(Vec); k++) n += sums[k];
    }
#endif
    for (; i < s.len; i++) n += s[i] == '\n';
    return n;
}

static i32 appletwc(Shell *sh, Arena a, Applet *p, i64 size)
{
    i64 total = size;
    if (size < 0) {
        Handle h   = p->nopen ? p->open[0] : BADHANDLE;
        u8    *buf = allocbytes(&a, APPLETBUF);
        for (total = 0;;) {
            iz n = appletread(sh, h, buf, APPLETBUF);
            if (n < 0) return appletfail(sh, a, p, ": read error: ", E_IO);
            if (!n) break;
            total += p->bytes ? n : countlines({buf, n});
        }
    }
    Buf b(&a, 64);
    print(&b, fmti64(&a, total));
    if (p->args.len) {
        putbyte(&b, ' ');
        print(&b, p->args[0]);
    }
    putbyte(&b, '\n');
    return appletwrite(sh, a, p, finish(&b));
}

static i32 appletname(Shell *sh, Arena a, Applet *p)
{
    Str s = p->args[0];
    for (; s.len>1 && s[s.len-1]=='/'; s.len--) {}
    iz base = s.len;
    for (; base>0 && s[base-1]!='/'; base--) {}
    if (p->kind == AP_BASENAME) {
        s = cuthead(s, base);
        if (p->args.len > 1) {
            Str x = p->args[1];
            if (x.len<s.len && taketail(s, x.len)==x) s = cuttail(s, x.len);
        }
    } else {
        s.len = base;
        for (; s.len>1 && s[s.len-1]=='/'; s.len--) {}
        s = s.len ? s : Str(".");
    }
    return appletwrite(sh, a, p, concat(&a, s, "\n"));
}

static b32 appletmkdir(Shell *sh, Arena a, Str path)
{
    i32 err = os_mkdir(sh->os, a, path, 0777);
    if (!err) return 1;
    if (err == E_EXIST) {
        return os_stat(sh->os, a, path, 1|ST_NOEXEC).type == FT_DIR;
    }
    Str up = takehead(path, path.len-lastpart(path).len);
    for (; up.len && up[up.len-1]=='/'; up.len--) {}
    if (err!=E_NOENT || up.len<4 || !appletmkdir(sh, a, up)) return 0;
    return !os_mkdir(sh->os, a, path, 0777);
}

// The programs that change files, all or nothing: their status, or -1
// to start the program after all, which finds what was done so far as if
// it had done it itself (-p, -f and touch take that for granted).
static i32 appletfiles(Shell *sh, Arena a, Applet *p, Str *paths)
{
    iz n = p->args.len;
    if (p->kind == AP_RM) {
        for (iz i = 0; i < n; i++) {
            Stat st = os_stat(sh->os, a, paths[i], ST_NOEXEC);
            if (st.err==E_NOENT && p->force && !appletalias(sh, a, p, paths[i])) {
                paths[i] = {};
            } else if (st.err || st.type!=FT_FILE || !(st.mode & 0200)) {
                return -1;
            }
        }
    }
    for (iz i = 0; i < n; i++) {
        switch (p->kind) {
        case AP_RM:
            if (paths[i].data && os_unlink(sh->os, a, paths[i])) return -1;
            break;
        case AP_MKDIR: {
            i32 err = 0;
            if (p->parents) {
                err = !appletmkdir(sh, a, paths[i]);
            } else {
                err = os_mkdir(sh->os, a, paths[i], 0777);
            }
            if (err) return -1;
        } break;
        case AP_TOUCH: {
            Stat st = os_stat(sh->os, a, paths[i], 1|ST_NOEXEC);
            if (st.err == E_NOENT) {
                if (appletalias(sh, a, p, paths[i])) return -1;
                Opened o = os_open(sh->os, a, paths[i], OF_WRITE|OF_CREATE, 0666);
                if (o.err) return -1;
                os_close(sh->os, o.h);
            } else if (st.err || (st.type!=FT_FILE && st.type!=FT_DIR) ||
                       os_utime(sh->os, a, paths[i], os_now(sh->os))) {
                return -1;
            }
        } break;
        }
    }
    return 0;
}

// The checks before anything is done, then the applet: -1 to start the
// program instead.
static i32 appletrun(Shell *sh, Arena a, Applet *p, Str root)
{
    i32 input  = FT_NONE;
    i64 size   = -1;
    b32 writes = p->kind==AP_RM || p->kind==AP_MKDIR || p->kind==AP_TOUCH;
    if (!writes) {
        File *f = sh->fds->fd[1];
        if (!f || !(f->flags & OF_WRITE) || f->full || f->kind==F_MEM ||
                f->kind==F_CLIP || fileistty(sh, f)) {
            return -1;
        }
    }
    if (p->kind==AP_BASENAME || p->kind==AP_DIRNAME) {
        for (iz i = 0; i < p->args.len; i++) {
            if (!appletplain(p->args[i])) return -1;
        }
        Str  s = p->args[0];
        iz   k = s.len;
        for (; k>0 && s[k-1]=='/'; k--) {}
        if (!k || startswith(s, "//")) return -1;
        for (; k>0 && s[k-1]!='/'; k--) {}
        // The two differ where a root is named or left, a drive's too
        iz root = hasdrive(s) ? 3 : 1;
        if (p->kind==AP_DIRNAME && k && k<=root) return -1;
        if (root==3 && k<3) return -1;
        return appletname(sh, a, p);
    }

    Str *paths = alloc<Str>(&a, p->args.len+1);
    for (iz i = 0; i < p->args.len; i++) {
        paths[i] = appletpath(sh, &a, p, p->args[i], root);
        if (!paths[i].data) return -1;
    }
    if (writes) return appletfiles(sh, a, p, paths);

    if (!p->args.len) {
        input = appletinput(sh);
        if (input == FT_NONE) return -1;
        File *f = sh->fds->fd[0];
        if (p->kind == AP_HEAD) {
            // Of a longer pipe some would be left, how much differs, and
            // from one still written how much depends on who is faster:
            // only as the last to read it, a pipeline stage's program
            if (f->kind==F_MEM && input==FT_PIPE && f->mem.len-f->pos>1024) return -1;
            if (f->kind!=F_MEM && input==FT_PIPE &&
                    !(sh->attail && f->stage==sh->subshell && f->stage)) {
                return -1;
            }
            if (p->bytes && input==FT_FILE && !p->cygwin) return -1;
        }
        if (p->kind==AP_WC && p->bytes && input==FT_FILE) {
            // Taken from its status, the file not read, or its end only
            i64 pos = f->kind==F_MEM ? f->pos : os_seek(sh->os, f->h, 0, 1);
            size = f->kind==F_MEM ? f->mem.len : os_fstat(sh->os, f->h).size;
            if (pos || (size && !(size & 4095))) return -1;
        }
    } else if (p->kind==AP_WC && !appletplain(p->args[0])) {
        return -1;
    }

    Stat out = {};
    if (p->kind == AP_CAT) {
        File *f = sh->fds->fd[1];
        if (f->kind == F_OS) out = os_fstat(sh->os, f->h);
        if (out.type != FT_FILE) out = {};
        File *in = sh->fds->fd[0];
        if (out.ino && input==FT_FILE && in->kind==F_OS) {
            Stat st = os_fstat(sh->os, in->h);
            if (st.ino==out.ino && st.dev==out.dev) return -1;
        }
    }
    Escape e;
    escenter(sh, &e);
    if (jmpset(e.jmp)) {
        escleave(sh, &e);
        appletclose(sh, p);
        escape(sh, e.why);
    }
    i32 status = 0;
    for (iz i = 0; i<p->args.len && status>=0; i++) {
        Stat st = {};
        if (!appletopen(sh, a, p, paths[i], &st) ||
                (out.ino && st.ino==out.ino && st.dev==out.dev)) {
            status = -1;  // cat: its own output
        } else if (p->kind==AP_WC && p->bytes) {
            size = st.size;
        }
    }
    if (status >= 0) {
        switch (p->kind) {
        case AP_CAT:  status = appletcat(sh, a, p); break;
        case AP_HEAD: status = applethead(sh, a, p, input); break;
        case AP_WC:   status = appletwc(sh, a, p, size); break;
        }
    }
    escleave(sh, &e);
    appletclose(sh, p);
    return status;
}

// Do what the program tg would, given its environment: its status, or -1
// if it is to be started. A pipeline stage that was to start it directly
// is asked to run as shell code instead (Spawnto.retry), with status 0.
static i32 runapplet(Shell *sh, Arena a, Target *tg, Slice<Str> env)
{
    Str mode = envlookup(env, "UNABASHED_APPLETS", 0);
    if (mode == "0") return -1;
    Applet p = {};
    p.kind   = tg->applet;
    p.cygwin = tg->cygwin;
    p.name   = lastpart(tg->path);
    p.name   = hasext(p.name, ".exe") ? cuttail(p.name, 4) : p.name;
    // Not where the program's process matters: a job's ($!, kill), under
    // job control, or for Ctrl-C to end it and not the shell
    Spawnto *direct = sh->spawnto;
    b32 job  = direct ? direct->job : sh->attail && sh->procbase;
    b32 trap = sh->traps && sh->traps[2].len;
    b32 ok   = !job && !trap && !sh->spawngrp && !fgjobctl(sh) &&
               appletparse(&p, tg->args);
    if (ok && direct) {
        direct->retry = 1;
        return 0;
    }
    i32 status = -1;
    if (ok) {
        // An MSYS2 program has its own root, perhaps the shell's too
        Str root = {};
        if (p.cygwin) {
            PathCtx c = pathctx(sh, &a, {});
            root = rootnative(&c);
            root = equalfold(root, installroot(tg->path)) ? root : Str{};
        }
        sh->childsig = 0;
        status = appletrun(sh, a, &p, root);
    }
    if (mode == "trace") {
        Buf b(&a, 64);
        print(&b, "unabashed: ");
        print(&b, p.name);
        print(&b, status<0 ? Str(": started\n") : Str(": in-process\n"));
        fdwrite(sh, 2, finish(&b), 1);
    }
    return status;
}
