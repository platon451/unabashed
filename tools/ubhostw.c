// ubhost on Windows: a test host for libunabashed, with no C runtime
//
// As a drop-in, "ubhost [bash args]" behaves as unabashed.exe does: the
// run takes its command line, environment, directory, standard handles,
// CRT descriptors and pid; console events reach it as the console
// group's signals; it exits as the shell did. Programs share the
// host's console (UB_SHARECONSOLE), and the install is the host's own
// directory, the host itself its shell (root and self).
//
// "ubhost --check [--quick]" checks the host contract instead
// (ubcheckw.c), "ubhost --check [--quick] --confined" checks it in a
// child under a write-restricted token (see confined), "ubhost
// --confine ARGS" runs "ubhost ARGS" under that token, and "ubhost
// --fds" exits with 100 plus the number of
// inheritable handles it has, or 0 for none (the check's probe).
// "ubhost --wrap PATH LINE" is a spawn hook's wrapper (see wrap).
//
// $ cc -O2 -nostartfiles -nostdlib -o ubhost.exe tools/ubhost.c
//       libunabashed.obj -lkernel32 -ladvapi32 -lgcc
// Included by ubhost.c.
// This is free and unencumbered software released into the public domain.
#include <stddef.h>
#include <stdint.h>

#define W32(r, p) __declspec(dllimport) r __stdcall p
typedef struct {
    int       cb;
    void     *reserved, *desktop, *title;
    int       x, y, xsize, ysize, xchars, ychars, fill, flags;
    short     show, cbreserved2;
    uint8_t  *reserved2;
    uintptr_t input, output, error;
} StartupInfo;  // STARTUPINFOW
typedef struct { void *a, *b, *c, *d, *e, *f; } CriticalSection;

W32(void,      ExitProcess(unsigned)) __attribute((noreturn));
W32(uintptr_t, CreateThread(void *, size_t, unsigned (__stdcall *)(void *), void *, int, int *));
W32(int,       WaitForSingleObject(uintptr_t, int));
W32(int,       GetExitCodeThread(uintptr_t, unsigned *));
W32(uint16_t *, GetCommandLineW(void));
W32(int,       GetModuleFileNameW(uintptr_t, uint16_t *, int));
W32(uintptr_t, GetStdHandle(int));
W32(int,       SetHandleInformation(uintptr_t, int, int));
W32(int,       GetFileType(uintptr_t));
W32(void,      GetStartupInfoW(StartupInfo *));
W32(int,       GetCurrentProcessId(void));
W32(uintptr_t, GetCurrentProcess(void));
W32(int,       SetConsoleCtrlHandler(int (__stdcall *)(unsigned), int));
W32(void,      InitializeCriticalSection(CriticalSection *));
W32(void,      EnterCriticalSection(CriticalSection *));
W32(void,      LeaveCriticalSection(CriticalSection *));
W32(void,      Sleep(int));
W32(int,       WriteFile(uintptr_t, void const *, int, int *, void *));
W32(uintptr_t, GetModuleHandleW(uint16_t const *));
W32(void *,    GetProcAddress(uintptr_t, char const *));

// GCC calls these, and so does the library: no CRT here to give them.
// Their loops must not become calls to themselves.
#pragma GCC optimize("no-tree-loop-distribute-patterns")

void *memcpy(void *restrict d, void const *restrict s, size_t n)
{
    void *r = d;
    __asm volatile ("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
    return r;
}

void *memmove(void *d, void const *s, size_t n)
{
    unsigned char *dd = d;
    unsigned char const *ss = s;
    if (dd < ss) {
        for (size_t i = 0; i < n; i++) dd[i] = ss[i];
    } else {
        for (size_t i = n; i; i--) dd[i-1] = ss[i-1];
    }
    return d;
}

void *memset(void *d, int c, size_t n)
{
    void *r = d;
    __asm volatile ("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
    return r;
}

int memcmp(void const *a, void const *b, size_t n)
{
    unsigned char const *x = a, *y = b;
    for (size_t i = 0; i < n; i++) {
        if (x[i] != y[i]) return x[i] - y[i];
    }
    return 0;
}

void *memchr(void const *s, int c, size_t n)
{
    unsigned char const *p = s;
    for (size_t i = 0; i < n; i++) {
        if (p[i] == (unsigned char)c) return (void *)(p + i);
    }
    return 0;
}

size_t strlen(char const *s)
{
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

// A drop-in for unabashed.exe: shells take it for their own (wide.cpp),
// passing it CRT descriptors and quoting its command line their way
__attribute((used, section(".unabash")))
static char const unabashedmark[] = "unabashed";

static ub_os *runos;
static CriticalSection spawncs;

static void spawnlock(void *user, int lock)
{
    (void)user;
    if (lock) {
        EnterCriticalSection(&spawncs);
    } else {
        LeaveCriticalSection(&spawncs);
    }
}

// Console events as the console group's signals; closing the console
// waits here for the run to end the process (as the executable does).
static int __stdcall onctrl(unsigned type)
{
    switch (type) {
    case 0: ub_signal(runos, 2 | UB_GROUP); return 1;  // CTRL_C
    case 1: ub_signal(runos, 3 | UB_GROUP); return 1;  // CTRL_BREAK
    case 2:                                            // CTRL_CLOSE
        ub_signal(runos, 1 | UB_GROUP);
        for (;;) Sleep(1000);
    }
    return 0;
}

// UTF-16 to WTF-8 (lone surrogates kept), null-terminated, from buf.
static char *wtf8(char *buf, uint16_t const *s, ptrdiff_t len)
{
    char *p = buf;
    for (ptrdiff_t i = 0; i < len; i++) {
        uint32_t c = s[i];
        if (c>=0xd800 && c<0xdc00 && i+1<len && s[i+1]>=0xdc00 && s[i+1]<0xe000) {
            c = 0x10000 + ((c - 0xd800)<<10) + (s[++i] - 0xdc00);
        }
        if (c < 0x80) {
            *p++ = (char)c;
        } else if (c < 0x800) {
            *p++ = (char)(0xc0 | c>>6);
            *p++ = (char)(0x80 | (c & 63));
        } else if (c < 0x10000) {
            *p++ = (char)(0xe0 | c>>12);
            *p++ = (char)(0x80 | (c>>6 & 63));
            *p++ = (char)(0x80 | (c & 63));
        } else {
            *p++ = (char)(0xf0 | c>>18);
            *p++ = (char)(0x80 | (c>>12 & 63));
            *p++ = (char)(0x80 | (c>>6 & 63));
            *p++ = (char)(0x80 | (c & 63));
        }
    }
    *p = 0;
    return buf;
}

// Started with Ctrl-C ignored (bit 0 of the process parameters'
// ConsoleFlags, through the PEB)
static int ctrlcignored(void)
{
    unsigned char *peb = 0, *params = 0;
    unsigned flags = 0;
    __asm volatile ("mov %%gs:0x60, %0" : "=r"(peb));
    memcpy(&params, peb+0x20, sizeof(params));
    memcpy(&flags, params+0x18, 4);
    return flags & 1;
}

static int64_t parentpid(void)
{
    typedef int (__stdcall *Query)(uintptr_t, int, void *, int, int *);
    Query q = (Query)GetProcAddress(GetModuleHandleW(u"ntdll.dll"),
                                    "NtQueryInformationProcess");
    uintptr_t bi[6] = {0};  // PROCESS_BASIC_INFORMATION
    if (q && !q(GetCurrentProcess(), 0, bi, sizeof(bi), 0)) return (int64_t)bi[5];
    return 0;
}

static ub_cmd    cmd;
static ub_config cfg;

static unsigned __stdcall runner(void *arg)
{
    (void)arg;
    return (unsigned)ub_run(runos, &cmd);
}

static void say(char const *s)
{
    int n = 0;
    WriteFile(GetStdHandle(-12), s, (int)strlen(s), &n, 0);
}

#include "ubcheckw.c"

// The command line's arguments after the program name, as written.
static uint16_t *arguments(uint16_t *s)
{
    if (*s == '"') {
        for (s++; *s && *s!='"'; s++) {}
        s += *s=='"';
    } else {
        for (; *s && *s!=' ' && *s!='\t'; s++) {}
    }
    for (; *s==' ' || *s=='\t'; s++) {}
    return s;
}

static int argsare(uint16_t const *a, char const *s)
{
    for (; *s && *a==(uint16_t)*s; a++, s++) {}
    for (; *a==' ' || *a=='\t'; a++) {}
    return !*s && !*a;
}

// "ubhost --wrap PATH LINE": a spawn hook's wrapper, as the contract has
// it (notes/library.md). It says "wrapped PATH" on stderr, then starts
// PATH with the command line LINE and all it was given (the standard
// handles, the CRT's descriptors, the environment and directory), in a
// kill-on-close job of its own, since a kill reaches only the wrapper,
// and exits as the program did.
typedef struct {
    int64_t   peruser, perjob;
    unsigned  flags;
    size_t    minws, maxws;
    unsigned  active;
    uintptr_t affinity;
    unsigned  prio, sched;
    uint64_t  io[6];
    size_t    procmem, jobmem, peakproc, peakjob;
} JobLimits;  // JOBOBJECT_EXTENDED_LIMIT_INFORMATION
W32(uintptr_t, CreateJobObjectW(void *, uint16_t const *));
W32(int,       SetInformationJobObject(uintptr_t, int, void *, int));
W32(int,       AssignProcessToJobObject(uintptr_t, uintptr_t));
W32(int,       ResumeThread(uintptr_t));
W32(int,       GetLastError(void));

// The next argument of a command line, split as CommandLineToArgvW does
static uint16_t *nextarg(uint16_t **ps, uint16_t *out)
{
    uint16_t *s = *ps, *o = out;
    for (; *s==' ' || *s=='\t'; s++) {}
    int quoted = 0;
    while (*s && (quoted || (*s!=' ' && *s!='\t'))) {
        if (*s == '\\') {
            int n = 0;
            for (; *s == '\\'; s++) n++;
            int quote = *s == '"';
            for (int i = 0; i < (quote ? n/2 : n); i++) *o++ = '\\';
            if (quote && n%2) *o++ = *s++;  // an escaped quote
        } else if (*s == '"') {
            if (quoted && s[1]=='"') {
                *o++ = *s;
                s += 2;
            } else {
                quoted = !quoted;
                s++;
            }
        } else {
            *o++ = *s++;
        }
    }
    *o = 0;
    *ps = s;
    return out;
}

static unsigned wrap(uint16_t *args)
{
    static uint16_t path[32768], line[32768];
    static char     shown[3*32768];
    nextarg(&args, path);  // --wrap
    nextarg(&args, path);
    nextarg(&args, line);
    ptrdiff_t n = 0;
    for (; path[n]; n++) {}
    say("wrapped ");
    say(wtf8(shown, path, n));
    say("\n");

    StartupInfo own = {0};
    own.cb = sizeof(own);
    GetStartupInfoW(&own);
    StartupInfoW si = {0};
    si.cb          = sizeof(si);
    si.flags       = 0x100;  // STARTF_USESTDHANDLES
    si.input       = GetStdHandle(-10);
    si.output      = GetStdHandle(-11);
    si.error       = GetStdHandle(-12);
    si.cbreserved2 = own.cbreserved2;
    si.reserved2   = own.reserved2;
    uintptr_t job = CreateJobObjectW(0, 0);
    JobLimits lim = {0};
    lim.flags = 0x2000;  // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    if (job) SetInformationJobObject(job, 9, &lim, sizeof(lim));
    ProcessInfo pi = {0};
    if (!CreateProcessW(path, line, 0, 0, 1, 4, 0, 0, &si, &pi)) {  // CREATE_SUSPENDED
        int err = GetLastError();
        say("ubhost: cannot start the program\n");
        return err==2 || err==3 ? 127 : 126;  // not found, either way
    }
    if (job) AssignProcessToJobObject(job, pi.process);
    ResumeThread(pi.thread);
    WaitForSingleObject(pi.process, -1);
    unsigned code = 0;
    GetExitCodeProcess(pi.process, &code);
    return code;
}

// "ubhost --check [--quick] --confined": the check in a child confined
// as a host may confine itself, with a write-restricted token (writes
// only where the logon session, Everyone or RESTRICTED may write; reads
// as before) at the caller's integrity, its privileges and
// Administrators dropped as sandbox.cpp drops them, in a kill-on-close
// job. Its TMP and TEMP are a directory of its own that the logon
// session may modify, where its $T is made.
typedef struct { void *sid; unsigned attrs; } SidAttr;  // SID_AND_ATTRIBUTES
typedef struct { uint8_t v[6]; } SidAuth;
typedef struct {
    unsigned  perms;
    int       mode;
    unsigned  inherit;
    void     *multiple;
    int       multop, form, type;
    void     *name;
} ExplicitAccess;  // EXPLICIT_ACCESS_W, a TRUSTEE_W by SID
W32(int,       OpenProcessToken(uintptr_t, unsigned, uintptr_t *));
W32(int,       GetTokenInformation(uintptr_t, int, void *, int, int *));
W32(int,       CreateRestrictedToken(uintptr_t, unsigned, unsigned, SidAttr *, unsigned,
                                     void *, unsigned, SidAttr *, uintptr_t *));
W32(int,       AllocateAndInitializeSid(SidAuth *, uint8_t, unsigned, unsigned, unsigned,
                                        unsigned, unsigned, unsigned, unsigned, unsigned,
                                        void **));
W32(unsigned,  GetNamedSecurityInfoW(uint16_t const *, int, unsigned, void **, void **,
                                     void **, void **, void **));
W32(unsigned,  SetEntriesInAclW(unsigned, ExplicitAccess *, void *, void **));
W32(unsigned,  SetNamedSecurityInfoW(uint16_t *, int, unsigned, void *, void *, void *,
                                     void *));
W32(int,       SetTokenInformation(uintptr_t, int, void *, int));
W32(int,       CreateProcessAsUserW(uintptr_t, uint16_t const *, uint16_t *, void *, void *,
                                    int, int, void *, void *, StartupInfoW *, ProcessInfo *));

// Grant sid modify on dir, inherited by what is made in it
static int grantdir(uint16_t *dir, void *sid)
{
    void *dacl = 0, *sd = 0, *nacl = 0;
    if (GetNamedSecurityInfoW(dir, 1, 4, 0, 0, &dacl, 0, &sd)) return 0;  // SE_FILE_OBJECT, DACL
    ExplicitAccess ea = {0};
    ea.perms   = 0x1301bf;  // FILE_GENERIC_READ|WRITE|EXECUTE, DELETE
    ea.mode    = 1;         // GRANT_ACCESS
    ea.inherit = 3;         // SUB_CONTAINERS_AND_OBJECTS_INHERIT
    ea.form    = 0;         // TRUSTEE_IS_SID
    ea.name    = sid;
    return !SetEntriesInAclW(1, &ea, dacl, &nacl) && !SetNamedSecurityInfoW(dir, 1, 4, 0, 0, nacl, 0);
}

// tail: the arguments to start ubhost with, under the token
static unsigned confined(uint16_t const *t)
{
    // The child's TMP and TEMP: %TMP%\ubcheck.c
    static uint16_t dir[300];
    int n = GetTempPathW(260, dir);
    static uint16_t const name[] = u"ubcheck.c";
    for (int i = 0; i < (int)(sizeof(name)/2); i++) dir[n+i] = name[i];
    CreateDirectoryW(dir, 0);

    uintptr_t self = 0;
    static uint8_t groups[1<<14];
    int len = 0;
    if (!OpenProcessToken(GetCurrentProcess(), 0x8b, &self) ||  // ASSIGN_PRIMARY|DUPLICATE|QUERY|ADJUST_DEFAULT
            !GetTokenInformation(self, 2, groups, sizeof(groups), &len)) {  // TokenGroups
        say("ubhost: cannot read the token\n");
        return 125;
    }
    unsigned ngroups = 0;
    memcpy(&ngroups, groups, 4);
    SidAttr *g = (SidAttr *)(groups + sizeof(void *));
    void *logon = 0;
    for (unsigned i = 0; i < ngroups; i++) {
        if ((g[i].attrs & 0xc0000000u) == 0xc0000000u) logon = g[i].sid;  // SE_GROUP_LOGON_ID
    }
    SidAuth world = {{0, 0, 0, 0, 0, 1}}, nt = {{0, 0, 0, 0, 0, 5}};
    SidAttr admins = {0}, limit[3] = {{0}};
    limit[0].sid = logon;
    if (!logon || !grantdir(dir, logon) ||
            !AllocateAndInitializeSid(&world, 1, 0, 0, 0, 0, 0, 0, 0, 0, &limit[1].sid) ||
            !AllocateAndInitializeSid(&nt, 1, 12, 0, 0, 0, 0, 0, 0, 0, &limit[2].sid) ||
            !AllocateAndInitializeSid(&nt, 2, 32, 544, 0, 0, 0, 0, 0, 0, &admins.sid)) {
        say("ubhost: cannot grant the directory\n");
        return 125;
    }
    uintptr_t token = 0;
    if (!CreateRestrictedToken(self, 1|8, 1, &admins, 0, 0, 3, limit, &token)) {
        say("ubhost: cannot restrict the token\n");  // DISABLE_MAX_PRIVILEGE|WRITE_RESTRICTED
        return 125;
    }
    // What it makes (pipes, events, its own processes) it may write: the
    // default DACL grants the logon session all, not only read
    static uint8_t ddacl[1<<12];
    void *nacl = 0;
    ExplicitAccess ea = {0};
    ea.perms = 0x10000000;  // GENERIC_ALL
    ea.mode  = 1;           // GRANT_ACCESS
    ea.name  = logon;
    if (!GetTokenInformation(token, 6, ddacl, sizeof(ddacl), &len) ||  // TokenDefaultDacl
            SetEntriesInAclW(1, &ea, *(void **)ddacl, &nacl) ||
            !SetTokenInformation(token, 6, &nacl, sizeof(nacl))) {
        say("ubhost: cannot set the token's default DACL\n");
        return 125;
    }

    // The check's spare drive letter, which the token can't map: on
    // its $T, %TMP%\ubcheck.t (ubcheckw.c)
    uint16_t letter[3] = {0};
    if (t[0]=='-' && t[2]=='c') {
        static uint16_t tdir[320];
        static uint16_t const tname[] = u"\\ubcheck.t";
        int m = 0;
        for (; dir[m]; m++) tdir[m] = dir[m];
        for (int i = 0; i < (int)(sizeof(tname)/2); i++) tdir[m+i] = tname[i];
        CreateDirectoryW(tdir, 0);
        unsigned used = GetLogicalDrives();
        for (int i = 25; i>=3 && !letter[0]; i--) {
            uint16_t try[3] = {(uint16_t)('A'+i), ':', 0};
            if (!(used>>i & 1) && DefineDosDeviceW(0, try, tdir)) {
                memcpy(letter, try, sizeof(try));
            }
        }
        if (letter[0]) SetEnvironmentVariableW(u"UBCHECK_DRIVE", letter);
    }
    SetEnvironmentVariableW(u"TMP", dir);
    SetEnvironmentVariableW(u"TEMP", dir);
    static uint16_t line[32768+64];
    int k = 0;
    line[k++] = '"';
    for (int i = 0; selfpath[i]; i++) line[k++] = selfpath[i];
    line[k++] = '"';
    line[k++] = ' ';
    for (int i = 0; t[i] && k<32768+60; i++) line[k++] = t[i];
    line[k] = 0;
    StartupInfoW si = {0};
    si.cb     = sizeof(si);
    si.flags  = 0x100;  // STARTF_USESTDHANDLES
    si.input  = GetStdHandle(-10);
    si.output = GetStdHandle(-11);
    si.error  = GetStdHandle(-12);
    for (int i = 0; i < 3; i++) {
        uintptr_t h = GetStdHandle(-10 - i);
        if (h && h!=(uintptr_t)-1) SetHandleInformation(h, 1, 1);
    }
    uintptr_t job = CreateJobObjectW(0, 0);
    JobLimits lim = {0};
    lim.flags = 0x2000;  // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    if (job) SetInformationJobObject(job, 9, &lim, sizeof(lim));
    ProcessInfo pi = {0};
    if (!CreateProcessAsUserW(token, selfpath, line, 0, 0, 1, 4, 0, 0, &si, &pi)) {
        say("ubhost: cannot start the confined check\n");
        return 125;
    }
    if (job) AssignProcessToJobObject(job, pi.process);
    ResumeThread(pi.thread);
    WaitForSingleObject(pi.process, -1);
    unsigned code = 1;
    GetExitCodeProcess(pi.process, &code);
    if (letter[0]) DefineDosDeviceW(2, letter, 0);  // DDD_REMOVE_DEFINITION
    RemoveDirectoryW(dir);  // emptied by the check
    return code;
}

static int startswith(uint16_t const *a, char const *s)
{
    for (; *s && *a==(uint16_t)*s; a++, s++) {}
    return !*s;
}

void mainCRTStartup(void)
{
    static char line[3*32768];
    uint16_t *wl = GetCommandLineW();
    uint16_t *args = arguments(wl);
    if (argsare(args, "--check")) ExitProcess((unsigned)check(0, 0));
    if (argsare(args, "--check --quick")) ExitProcess((unsigned)check(1, 0));
    if (argsare(args, "--check --confined")) {
        GetModuleFileNameW(0, selfpath, 32768);
        ExitProcess(confined(u"--check --confined-in"));
    }
    if (argsare(args, "--check --quick --confined")) {
        GetModuleFileNameW(0, selfpath, 32768);
        ExitProcess(confined(u"--check --quick --confined-in"));
    }
    if (startswith(args, "--confine ")) {
        // ubhost ARGS under the same token, TMP and TEMP
        GetModuleFileNameW(0, selfpath, 32768);
        uint16_t *rest = args + 10;
        for (; *rest==' '; rest++) {}
        ExitProcess(confined(rest));
    }
    if (argsare(args, "--check --confined-in")) ExitProcess((unsigned)check(0, 1));
    if (argsare(args, "--check --quick --confined-in")) ExitProcess((unsigned)check(1, 1));
    if (argsare(args, "--fds")) ExitProcess((unsigned)inheritedfds());
    if (startswith(args, "--wrap ")) ExitProcess(wrap(args));
    ptrdiff_t n = 0;
    for (; wl[n]; n++) {}
    cmd.cmdline = wtf8(line, wl, n);

    // root, its own directory, and self, itself
    static uint16_t path[32768];
    static char self[3*32768], root[3*32768];
    int len = GetModuleFileNameW(0, path, 32768);
    if (len>0 && len<32768) {
        cfg.self = wtf8(self, path, len);
        int dir = len;
        for (; dir && path[dir-1]!='\\' && path[dir-1]!='/'; dir--) {}
        cfg.root = wtf8(root, path, dir);
    }

    // Standard handles and CRT descriptors, kept from programs
    for (int i = 0; i < 3; i++) {
        uintptr_t h = GetStdHandle(-10 - i);
        if (h && h!=(uintptr_t)-1) SetHandleInformation(h, 1, 0);
        cmd.std[i] = h ? (intptr_t)h : -1;
    }
    static ub_fd fds[256];
    StartupInfo si = {0};
    si.cb = sizeof(si);
    GetStartupInfoW(&si);
    if (si.reserved2 && si.cbreserved2 >= 4) {
        uint32_t count = 0;
        memcpy(&count, si.reserved2, 4);
        int width = sizeof(void *);
        uint32_t room = ((uint32_t)(uint16_t)si.cbreserved2 - 4) / (1 + width);
        count = count<room ? count : room;
        for (uint32_t fd = 3; fd<count && cmd.nfds<256; fd++) {
            uint8_t   flags = si.reserved2[4+fd];
            uintptr_t h = 0;
            memcpy(&h, si.reserved2 + 4 + count + fd*width, width);
            if (!(flags & 1) || !h || h==(uintptr_t)-1) continue;
            int type = GetFileType(h);
            if (type<1 || type>3) continue;
            SetHandleInformation(h, 1, 0);
            fds[cmd.nfds].fd  = (int)fd;
            fds[cmd.nfds++].h = (intptr_t)h;
        }
    }
    cmd.fds    = fds;
    cmd.pid    = GetCurrentProcessId();
    cmd.ppid   = parentpid();
    cmd.sigign = ctrlcignored() ? (uint64_t)1<<(2-1) : 0;

    InitializeCriticalSection(&spawncs);
    cfg.spawnlock = spawnlock;
    cfg.flags     = UB_SHARECONSOLE;
    runos = ub_new(&cfg);
    if (!runos) {
        say("ubhost: ub_new failed\n");
        ExitProcess(126);
    }
    SetConsoleCtrlHandler(onctrl, 1);

    uintptr_t t = CreateThread(0, 1<<16, runner, 0, 0, 0);
    unsigned  r = 0;
    if (!t || WaitForSingleObject(t, -1) || !GetExitCodeThread(t, &r)) {
        say("ubhost: no run thread\n");
        ExitProcess(126);
    }
    int status = (int)r;
    if (status < 0) {
        if (status != -UB_ENOMEM) say("ubhost: run failed\n");
        ExitProcess(status==-UB_ENOMEM ? 2 : 126);
    }
    unsigned code = (unsigned)(status & 255);
    if (status == (UB_SIGNALED|(128+2))) {
        code = 0xc000013a;  // as Ctrl-C ends a native program
    } else if (status & UB_SIGNALED) {
        code |= 0xe0550000u;  // SIGEXIT, as unabashed.exe
    }
    ExitProcess(code);
}
