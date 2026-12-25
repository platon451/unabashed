// Platform API: implemented by each platform layer (main_*.cpp, vos.cpp)
// This is free and unencumbered software released into the public domain.

using Handle = uz;  // fd, HANDLE, or virtual object
enum : Handle { BADHANDLE = (Handle)-1 };

struct Fiber;

// A descriptor above 2 the shell inherited from its parent.
struct InheritFd {
    i32    fd;
    Handle h;      // the shell's own reference to it
    i32    flags;  // OF_READ, OF_WRITE (both where the platform cannot tell)
};

// A region holding a state image, which a self-spawned child shell
// continues from (`&`, see notes/m5b.md): it sits at the same address
// in parent and child, and the child's store goes on in it.
struct ImageRef {
    byte  *base;  // null: none
    iz     cap;   // reserved from base
    iz     len;   // filled from base
};

struct OsInfo {
    ImageRef image;  // from a self-spawning parent: start from it
    b32    windows;  // drive letters, ; in PATH, .exe suffixes
    Str   *args;
    iz     nargs;
    Str   *env;      // "NAME=value", UTF-8 (WTF-8 on Windows)
    iz     nenv;
    Str    cwd;      // absolute, native form; empty if it has no name
    i32    cwderr;   // POSIX: why cwd is empty, or why the name does not
                     // lead to it (E_NAMETOOLONG); either way the shell's
                     // directory is the process's own, Spawn.cwd empty
    Str    exe;      // absolute path of the shell's own image, native
                     // form ("C:/x/sh.exe"), empty if unknown
    Str    cmdline;  // Windows: the raw command line, UTF-8 (WTF-8)
    Str    windir;   // Windows: the Windows directory, native form
                     // ("C:/Windows"), for SYSTEMROOT and ComSpec
    i64    pid;
    i64    ppid;
    i64    pgid;     // its process group, 0 where there are none
    i64    uid;
    i64    euid;
    i64    gid;
    i64    egid;
    Str    host;
    Str    machtype; // POSIX: cpu-vendor-os, as bash's configure triple,
                     // for MACHTYPE, HOSTTYPE, OSTYPE; empty for the
                     // test oracle's x86_64-pc-linux-gnu
    Handle std[3];       // BADHANDLE for one the process lacks (closed)
    i32    stdflags[3];  // OF_READ, OF_WRITE as each is open; 0 if unknown:
                         // read for 0, write for 1 and 2
    InheritFd *inherit;  // descriptors above 2 from the parent: those open
    iz     ninherit;     // (POSIX), or the CRT's lpReserved2 blob (Windows)
    iz     reserve;  // address space for each large arena
    iz     stack;    // usable bytes of the calling thread's stack, 0 if unknown
    u64    chaos;    // test layers: seed for random yields, 0 for none
    u64    sigign;   // signals ignored on entry (bit n-1 for signal n)
    b32    ownstd;   // test layers: std are the shell's own references,
                     // closed (with every descriptor) as it returns
};

// Errors are Linux errno numbers on every platform.
enum : i32 {
    E_PERM = 1, E_NOENT = 2, E_SRCH = 3, E_INTR = 4, E_IO = 5,
    E_NXIO = 6, E_2BIG = 7, E_NOEXEC = 8, E_BADF = 9, E_CHILD = 10,
    E_AGAIN = 11, E_NOMEM = 12, E_ACCES = 13, E_FAULT = 14, E_BUSY = 16,
    E_EXIST = 17, E_XDEV = 18, E_NODEV = 19, E_NOTDIR = 20, E_ISDIR = 21,
    E_INVAL = 22, E_NFILE = 23, E_MFILE = 24, E_NOTTY = 25, E_TXTBSY = 26,
    E_FBIG = 27, E_NOSPC = 28, E_SPIPE = 29, E_ROFS = 30, E_MLINK = 31,
    E_PIPE = 32, E_DOM = 33, E_RANGE = 34, E_DEADLK = 35,
    E_NAMETOOLONG = 36, E_NOSYS = 38, E_NOTEMPTY = 39, E_LOOP = 40,
    E_DQUOT = 122,
};

enum : i32 {  // os_open flags
    OF_READ   = 1<<0,
    OF_WRITE  = 1<<1,
    OF_CREATE = 1<<2,
    OF_TRUNC  = 1<<3,
    OF_APPEND = 1<<4,
    OF_EXCL   = 1<<5,

    // With OF_CREATE: a file this call creates gets exactly mode, the
    // process's file mode mask aside (a level whose umask was set)
    OF_EXACT  = 1<<29,

    // The library's mark on an access the shell makes for itself, not one
    // the script names (a sniff, /dev/null, the password file): OR'd into
    // os_open's flags or os_stat's follow as it is called, never stored,
    // so that the library can leave it out of what a host is shown. The
    // platforms ignore the bit. In the executables it is zero.
    OF_OWN    = LIBMODE ? 1<<30 : 0,

    // What an access the script names is for, as the library's access hook
    // is told (ub_access.why, the same numbers): OR'd into os_open's flags
    // or os_stat's follow as OF_OWN is, and stored in *err before os_list,
    // never kept. Zero in the executables, which never see them.
    W_SHIFT    = 24,
    W_MASK     = LIBMODE ?  31<<W_SHIFT : 0,
    W_REDIRECT = LIBMODE ?   1<<W_SHIFT : 0,
    W_SOURCE   = LIBMODE ?   2<<W_SHIFT : 0,
    W_SCRIPT   = LIBMODE ?   3<<W_SHIFT : 0,
    W_COMMAND  = LIBMODE ?   4<<W_SHIFT : 0,
    W_CHDIR    = LIBMODE ?   5<<W_SHIFT : 0,
    W_CDPATH   = LIBMODE ?   6<<W_SHIFT : 0,
    W_TEST     = LIBMODE ?   7<<W_SHIFT : 0,
    W_GLOB     = LIBMODE ?   8<<W_SHIFT : 0,
    W_COMPLETE = LIBMODE ?   9<<W_SHIFT : 0,
    W_HISTORY  = LIBMODE ?  10<<W_SHIFT : 0,
    W_HEREDOC  = LIBMODE ?  11<<W_SHIFT : 0,
    W_BUILTIN  = LIBMODE ?  12<<W_SHIFT : 0,
    W_CONFIG   = LIBMODE ?  13<<W_SHIFT : 0,
};
enum : i32 {  // os_stat: bit 0 follows links
    ST_NOEXEC = 1<<1,  // attributes suffice: no execute bits, dev, ino or nlink
    ST_OWN = OF_OWN,
};

enum : i32 {  // file types
    FT_NONE, FT_FILE, FT_DIR, FT_LINK, FT_FIFO, FT_CHAR, FT_BLOCK,
    FT_SOCK, FT_PIPE,
};

struct Opened {
    Handle h;
    i32    err;
};

struct ClipText {
    Str text;
    i32 err;
};

struct UserName {
    Str name;
    i32 err;  // E_NOENT: no such account; E_NOSYS: no user database
};

struct OsPipe {
    Handle r;
    Handle w;
    i32    err;
};

enum : i32 {
    NP_OUT   = 1,  // the server writes, its client reads
    NP_NOBUF = 2,  // NP_OUT: a write completes only as the client reads it
};

struct NamedPipe {
    Handle h;     // the server's end
    Str    name;  // canonical native path, //./pipe/NAME
    i32    err;
};

struct NamedTemp {
    Handle h;
    Str    path;  // canonical native path
    i32    err;
};

struct Stat {
    i32 err;
    i32 type;    // FT_*
    i32 mode;    // permission bits, including setuid, setgid, sticky
    i32 nlink;
    i64 size;
    i64 mtime;   // ns since the epoch
    i64 atime;
    i64 ctime;   // status change
    i64 blocks;  // 512-byte units allocated
    i64 dev;
    i64 ino;
    i64 uid;
    i64 gid;
};

struct Dirent {
    Dirent *next;
    Str     name;
    i32     type;  // FT_*, or FT_NONE if unknown
};

// Resource limits, in bash's `ulimit -a` order (os_getrlimit)
enum : i32 {
    RL_RTTIME, RL_CORE, RL_DATA, RL_NICE, RL_FSIZE, RL_SIGPENDING,
    RL_MEMLOCK, RL_RSS, RL_NOFILE, RL_PIPE, RL_MSGQUEUE, RL_RTPRIO,
    RL_STACK, RL_CPU, RL_NPROC, RL_AS, RL_LOCKS, RL_COUNT
};
enum : i64 { RL_INFINITY = -1 };

// CPU time in ns, as getrusage's RUSAGE_SELF and RUSAGE_CHILDREN give
// it: the shell's own, and that of the children it has reaped (os_wait,
// os_waitproc), with their own reaped descendants' where the platform
// counts them. Zero where it is not known.
struct CpuTimes {
    i64 user;
    i64 sys;
    i64 cuser;  // children's
    i64 csys;
};

struct Rlimit {
    i64 soft;  // in the system's units, RL_INFINITY for none; compared
    i64 hard;  // unsigned, as rlim_t, so RL_INFINITY is the greatest
    i32 err;   // E_NOSYS: no such limit on this platform
    i32 pad = 0;  // named, so set: process images hold these (Shell.rl)
};

struct SpawnFd {
    i32    fd;     // descriptor number in the child
    Handle h;      // parent handle it refers to
};

struct Spawn {
    Str      path;   // absolute path of the program
    Str      named;  // POSIX: the path relative to cwd as found, if it
                     // was, for execve to pass a #! interpreter as $0
    Str     *argv;
    iz       argc;
    Str     *env;    // "NAME=value"
    iz       nenv;
    Str      cwd;    // empty: the process's own (OsInfo.cwderr)
    SpawnFd *fds;
    iz       nfds;
    u64      sigign; // signals the child starts out ignoring (bit n-1
                     // for signal n); others it starts at their default
    Str      cmdline; // Windows: the whole command line, UTF-8, built by
                      // the core (spawn.cpp) and passed verbatim with path
                      // as the image (ComSpec for a batch file); the vos
                      // also takes it empty, quoting argv itself
    i32      crtslot; // Windows: handle slot width (4 or 8) for passing
                      // descriptors 3 and up in the CRT's lpReserved2
                      // blob, or 0 to pass only 0-2
    b32      detach;  // Windows: it needs no console, nor does anything it
                      // may start: it gets none if the shell has none
    b32      cygwin;  // Windows: an MSYS2 or Cygwin program, which takes a
                      // handle that can only append for one to read
    Rlimit  *rlimits; // the child's limits, RL_COUNT of them, or null
                      // to inherit the shell's (POSIX and the vos only)
    i32     *umask;   // the child's file mode mask, or null to inherit
                      // the process's (POSIX and the vos only)
    ImageRef image;   // with a base: start this shell's own program
                      // (path and cmdline ignored) continuing from the
                      // image, every descriptor listed passed; once
                      // started the child owns it (the parent's copy may
                      // be gone), else the caller frees it
    i64      pgid;    // process group (POSIX and the vos): 0 the shell's,
                      // -1 a new one the child leads, else that group
    b32      fg;      // with pgid: the child's group takes terminal tty
    Handle   tty;     // (set in both parent and child, so no race)
    b32      gated;   // POSIX image: the child closes gatew and waits for
    Handle   gater;   // the end of gater before it runs, until the parent
    Handle   gatew;   // has started the whole group (bash's pgrp pipe)
};

struct LevelSig {
    i64 level;  // the virtual process's pid
    i32 sig;
};

struct Spawned {
    i32    err;
    Handle proc;
    i64    pid;      // for kill and $!
};

// Signal numbers are Linux's on every platform. A process killed by a
// signal has status 128+N with WSIGNALED set (os_waitproc, and sh_main
// when the shell itself dies by one); the core masks it off for $?.
// WMISSED (os_waitproc): a group signal (os_siggroup) came while the
// program ran that it could not receive (Windows: it was still
// starting), so the waiting level takes it as its own.
// WNOLIB (os_waitproc, Windows): the program could not start for a
// missing DLL; the status is 127 and the core reports it as Cygwin.
// WSTOP|N (IO_PROCSTOP): the program was stopped by signal N, and
// WCONT: continued; neither is its end, so it is waited for again.
enum : i32 {
    NSIGNAL = 65, WSIGNALED = 0x100, WMISSED = 0x200, WNOLIB = 0x400,
    WSTOP = 0x800, WCONT = 0x1000,
};

enum : i32 {  // os_sigmode
    SIGM_DEFAULT, SIGM_IGNORE, SIGM_CATCH,
    SIGM_CLAIM,  // caught even if ignored on entry (an interactive shell's
                 // SIGINT); programs still start with it ignored
};

// An operation submitted for asynchronous completion, so that a task
// can block on it while other tasks run (see notes/m3a.md). The core
// fills op, h, buf and len and keeps the record in place until it
// completes; the platform may use the rest.
enum : i32 {
    IO_READ = 1,  // at least one byte, or end of file (n = 0)
    IO_WRITE,     // at least one byte (n), perhaps fewer than len
    IO_PROC,      // a spawned program's exit: n is os_waitproc's status
    IO_CONNECT,   // a named pipe's client opened it (os_namedpipe): n = 0
    IO_PROCSTOP,  // as IO_PROC, but also completes when the program stops
                  // or continues (n WSTOP|sig, WCONT), the process
                  // released only at its exit (Windows: as IO_PROC)
};

struct Io {
    i32    op;       // IO_*
    Handle h;        // descriptor, or the process for IO_PROC
    u8    *buf;
    iz     len;
    iz     n;        // result
    i32    err;      // E_* on failure, such as E_PIPE
    b32    done;
    void  *ctx;      // the core's: the waiting task
    Io    *next;     // the platform's: pending list
    uz     plt[4];   // the platform's
};

enum : i64 { WAIT_FOREVER = -1, WAIT_POLL = 0 };

// A terminal, as the line editor sees it (os_tty). Input arrives as
// xterm key bytes; output is the core's VT subset (notes/m6.md).
enum : i32 {  // os_tty
    TTY_QUERY,    // only report
    TTY_RAW,      // bytes as typed, no echo, no line editing, no
                  // signals from keys; output interprets the VT subset,
                  // and \n may or may not return the carriage
    TTY_RESTORE,  // back to the mode it had before any change
    // For the read builtin: the terminal's own line editing and signals
    // from keys stay, CR still arrives as 

    TTY_NOECHO,   // lines, not echoed (read -s)
    TTY_CHARS,    // each byte as typed, echoed (read -n, -d)
    TTY_CHARSNOECHO,  // each byte as typed, not echoed (read -sn)
    // For shell code the editor runs (bind -x): readline's own mode, in
    // which bash runs it. As TTY_RAW, but keys still raise signals (a
    // typed interrupt echoes nothing) and output is as the terminal had
    // it; the read builtin's modes change nothing in it.
    TTY_RAWSIG,
};
// Should the process die of a signal's default action or run out of
// memory while the mode is changed, the platform restores it first, as
// readline's handlers do. TTY_PASTE, or'd with TTY_RAW or TTY_RAWSIG,
// says the caller turned on bracketed paste: it is turned off then too.
enum : i32 { TTY_PASTE = 1<<8 };

struct Tty {
    i32 err;    // E_NOTTY if in and out are not one terminal
    i32 mode;   // the mode os_tty set (TTY_*), 0 if none since TTY_RESTORE
    i32 rows;   // size, 0 if unknown
    i32 cols;
    b32 xenl;   // deferred wrap: a write to the last column leaves the
                // cursor there until the next character
    b32 legacy; // a Windows console without VT processing (vtcon.cpp)
    b32 noecho; // TTY_CHARS asked for an echo the terminal cannot give
                // (a Windows console): the caller echoes what it reads
    b32 noctl;  // a typed interrupt echoes nothing, no ^C (a Windows
                // console outside raw mode), set even with err
    u8  intr;   // the terminal's special characters, 0 if none
    u8  eof;
    u8  erase;
    u8  kill;
    u8  werase;
    u8  lnext;
    u8  susp;
};

// A Windows console without VT processing (Tty.legacy), as vtcon.cpp
// drives it (os_con). Cells count from the top left of the window. The
// title ops act on the process's console, whatever the handle.
enum : i32 {
    CON_INFO, CON_MOVE, CON_WRITE, CON_FILL, CON_ATTR, CON_TITLE,
    CON_GETTITLE,
};
enum : iz { CON_TITLEMAX = 1536 };  // CON_GETTITLE's buffer, in bytes

struct ConOp {
    i32 op;     // CON_*
    i32 x;      // CON_MOVE, CON_FILL: a cell; CON_INFO: the cursor's
    i32 y;
    iz  n;      // CON_FILL: cells, row after row
    Str text;   // CON_WRITE: UTF-8 at the cursor, CR LF BS BEL acted
                // on, wrapping and scrolling as the console does;
                // CON_TITLE: the window's title, UTF-8; CON_GETTITLE:
                // a buffer of CON_TITLEMAX bytes, cut to the title
    i32 attr;   // CON_ATTR: for writes; CON_FILL: for the cells;
                // CON_INFO: the current one
    i32 cols;   // CON_INFO: the window's size
    i32 rows;
};

// Reserve address space. Returns null on failure.
static byte   *os_reserve(Os *, iz);
// Commit part of a reservation. Returns false on failure.
static b32     os_commit(Os *, byte *, iz);
// Return committed pages to the system: the range is no longer usable
// until committed again.
static void    os_decommit(Os *, byte *, iz);
// Write all bytes, returning false on error.
static b32     os_write(Os *, Handle, u8 *, iz);
// Why the last os_write that returned false failed (E_*), or 0 where the
// platform cannot tell.
static i32     os_writeerr(Os *);
// Read up to len bytes. Returns 0 at end of file, -1 on error.
static iz      os_read(Os *, Handle, u8 *, iz);
// Open a file by absolute path. Mode applies when creating, less the
// process's file mode mask unless OF_EXACT.
static Opened  os_open(Os *, Arena scratch, Str path, i32 flags, i32 mode);
// A new empty file, open for reading and writing, with no name: it is
// deleted once its last handle closes (large here-documents).
static Opened  os_tempfile(Os *, Arena scratch);
// Windows: a new empty file under a fresh name in directory dir, open
// for reading and writing, which other programs may open while it is
// held; it is deleted once the handle closes (with os_dup's copies).
// E_NOSYS elsewhere.
static NamedTemp os_namedtemp(Os *, Arena *, Str dir);
// Close a handle. Output the platform gathered for it goes out first:
// the error (E_*) of such a write that failed as it went out, not yet
// returned by a later os_write to the handle, else 0.
static i32     os_close(Os *, Handle);
// Remove a file (not a directory) by absolute path: an error, or 0.
static i32     os_unlink(Os *, Arena scratch, Str path);
// Rename a file by absolute paths, replacing any file at to: an error,
// or 0.
static i32     os_rename(Os *, Arena scratch, Str from, Str to);
// Make a directory by absolute path, its mode less the umask where there
// are modes: an error (E_EXIST for anything there), or 0.
static i32     os_mkdir(Os *, Arena scratch, Str path, i32 mode);
// Set a file's access and modification times, in ns since the epoch,
// following links: an error, or 0.
static i32     os_utime(Os *, Arena scratch, Str path, i64 mtime);
// A second handle to the same open file.
static Handle  os_dup(Os *, Handle);
static OsPipe  os_pipe(Os *);
// Windows: an instance of a named pipe for one client, under a fresh
// name in the //./pipe/ namespace, or another instance of name (then
// returned as is). A client opening the name gets the oldest instance
// not yet taken. The server's end writes to its client (NP_OUT) or
// reads what it writes. IO_CONNECT on it completes once its client has
// opened it. E_NOSYS elsewhere.
static NamedPipe os_namedpipe(Os *, Arena *, Str name, i32 how);
// Bytes a fresh pipe accepts before a write blocks.
static iz      os_pipecap(Os *);
// Copy up to len bytes that a read would return now, without
// consuming them: the count, 0 when nothing is waiting (or at end of
// file), -1 where the platform cannot look ahead on this handle.
static iz      os_peek(Os *, Handle, u8 *, iz);
// Reposition; whence is 0 (set), 1 (current) or 2 (end). -1 on error.
static i64     os_seek(Os *, Handle, i64, i32 whence);
static Stat    os_stat(Os *, Arena scratch, Str path, i32 flags);
// A symbolic link's target, as written in the link: null data when path
// is no link, or where links cannot be read.
static Str     os_readlink(Os *, Arena *, Str path);
// Whether the shell may access path as mode asks (4 read, 2 write, 1
// execute or search, or'd), as faccessat(2) with AT_EACCESS answers:
// 1 or 0, or -1 where the platform leaves it to the mode bits of a stat.
static i32     os_access(Os *, Arena scratch, Str path, i32 mode);
static Stat    os_fstat(Os *, Handle);
// A terminal, as isatty(3): a console on Windows (not a mintty pipe)
static b32     os_isatty(Os *, Handle);
// The terminal that in (read) and out (written) are, and its mode
// changed as how (TTY_*) asks. A resize raises SIGWINCH (28) through
// os_sigpending.
static Tty     os_tty(Os *, Handle in, Handle out, i32 how);
// Operate on a legacy console (ConOp): false on error, or where out
// is no such console.
static b32     os_con(Os *, Handle out, ConOp *);
// Directory entries in the platform's order, or null with *err set.
static Dirent *os_list(Os *, Arena *, Str dir, i32 *err);
// The spelling a directory dir holds for name, matched ignoring case,
// without listing the directory. Null where the platform cannot say,
// and the caller lists instead.
static Str     os_casename(Os *, Arena *, Str dir, Str name);
// The shell has entered directory dir (native form, as Spawn.cwd will
// name it). A platform whose programs inherit a directory rather than
// a name (POSIX) may hold it open, so that a program later started in
// dir runs in this directory, as bash's would, even once it is renamed
// or removed. A no-op elsewhere.
static void    os_cwd(Os *, Arena scratch, Str dir);
// The name the directory the shell entered as dir (os_cwd) has now, as
// getcwd gives it, though dir may no longer lead there (moved, or a
// link in it changed): null, the reason in *err, when it has none
// (removed, or a parent cannot be read). A directory the platform does
// not hold is known by its name: what dir leads to, or simply dir
// (Windows, the vos).
static Str     os_getcwd(Os *, Arena *, Str dir, i32 *err);
// Start a program. The child's descriptors are exactly those listed. A
// working directory it cannot start in is an error (E_NOENT where it
// is gone, E_NAMETOOLONG where Windows cannot take it): it never runs
// elsewhere.
static Spawned os_spawn(Os *, Arena scratch, Spawn *);
// Reserve a region for a child's state image (Spawn.image), where a
// fresh process of this shell can reserve it again: base null where
// the platform cannot self-spawn so. The core commits and fills it.
static ImageRef os_imagenew(Os *, iz cap);
// Release a region os_imagenew made that no child took.
static void    os_imagefree(Os *, ImageRef);
// Replace the process with a program, as os_spawn would start it (its
// descriptors exactly those listed). Returns only on failure, with the
// process as it was: an E_* error, E_NOSYS where the platform cannot.
static i32     os_exec(Os *, Arena scratch, Spawn *);
// As os_exec while other tasks run: first fork a copy of the process
// that keeps them. Returns 0 in that copy once the program has replaced
// the original, else an error as os_exec's, with no copy left.
static i32     os_forkexec(Os *, Arena scratch, Spawn *);
// Wait for a spawned program: 0-255 on exit, 128+N|WSIGNALED on signal N.
static i32     os_waitproc(Os *, Handle proc);
// Begin an operation without blocking. It may complete at once (done
// set), else a later os_wait returns it. A pending IO_PROC releases
// the process when it completes, as os_waitproc does.
static void    os_submit(Os *, Io *);
// Block until a submitted operation completes and return it, or null
// at the deadline (WAIT_POLL to poll, or an os_now time). The virtual
// OS also returns null when nothing can ever complete (deadlock).
static Io     *os_wait(Os *, i64 deadline);
// Withdraw a pending operation. False if it cannot be withdrawn (it
// may still complete) or already completed.
static b32     os_cancel(Os *, Io *);
// Send signal sig to process pid, or with 0 check that it exists; a
// negative pid is the process group -pid (not on Windows). Returns 0 or
// an E_* error (E_SRCH, E_PERM, E_INVAL).
static i32     os_kill(Os *, i64 pid, i32 sig);
// Put process pid (0 for the shell itself) in process group pgid (0 for
// a group of its own): 0 or an E_* error, E_NOSYS on Windows.
static i32     os_setpgid(Os *, i64 pid, i64 pgid);
// The foreground process group of terminal tty, with pgid 0; else make
// pgid its foreground group (as tcsetpgrp, with SIGTTOU held off), and
// return it. A negated E_* error on failure: E_NOTTY, E_NOSYS on Windows.
static i64     os_tcpgrp(Os *, Handle tty, i64 pgid);
// The shell process's limit on a resource (RL_*): bytes, seconds or
// counts as the system keeps them; RL_PIPE is the pipe buffer's size,
// which cannot be set. err E_NOSYS where the platform has no such limit.
static Rlimit  os_getrlimit(Os *, i32 res);
// Set this process's limit: 0, or E_PERM (a hard limit raised past
// what it was) or E_INVAL (soft above hard; a limit that cannot be set).
static i32     os_setrlimit(Os *, i32 res, Rlimit);
// The process's file mode mask (Windows: 022, as nothing there has one).
static i32     os_umask(Os *);
// Send signal sig to virtual process level (a subshell's BASHPID, not
// a process of its own) of our own shell process pid, through the
// signal channel: its os_levelsig returns it. Returns 0 or an E_*
// error: E_SRCH if no such shell, E_NOSYS where there is no channel.
static i32     os_siglevel(Os *, i64 pid, i64 level, i32 sig);
// The next signal sent to one of this process's levels (os_siglevel),
// taken, or sig 0. os_wait returns null early when one arrives.
static LevelSig os_levelsig(Os *);
// Signals sent to this process since the last call, as a mask (bit n-1
// for signal n), and cleared. os_wait returns null early when one
// arrives. The core decides what each does (traps, default actions).
static u64     os_sigpending(Os *);
// Signals the terminal sent to the whole foreground process group
// (Ctrl-C at a console) since the last call, as a mask, and cleared.
// Every level of the shell gets them, as every process of bash's
// foreground job would. os_wait returns null early when one arrives.
static u64     os_siggroup(Os *);
// How the process itself handles a real signal (SIGM_*): the main
// shell's trap table. Signals ignored on entry stay ignored, unless
// claimed (SIGM_CLAIM: Win32 takes Ctrl-C again). Layers
// that deliver every signal through os_sigpending ignore it.
static void    os_sigmode(Os *, i32 sig, i32 mode);
// Realtime clock, in ns since the epoch.
static i64     os_now(Os *);
// Monotonic clock, in ns since an unspecified start (usually boot).
static i64     os_monotime(Os *);
// The CPU time the shell and its reaped children have used.
static CpuTimes os_cputime(Os *);
// 64 bits from the system's random source. Never fails: without one,
// a mix of the clock, the pid and a counter. The vos is deterministic.
static u64     os_entropy(Os *);
// Windows: the clipboard's text (CF_UNICODETEXT) as UTF-8 (WTF-8), up
// to its first NUL: empty, not an error, when it holds no text. Retries
// briefly while another program has it open, then E_ACCES. E_NOSYS
// elsewhere.
static ClipText os_clipget(Os *, Arena *);
// Windows: replace the clipboard's contents with text as CF_UNICODETEXT
// (readers see it up to a NUL). 0, E_ACCES when busy, or E_NOSYS.
static i32     os_clipset(Os *, Arena scratch, Str text);
// The system's time zone, for local time while TZ is not in the
// environment, in TZ's own syntax: a POSIX TZ string ("EST5EDT,M3.2.0,
// M11.1.0"), or ':' and the absolute path of a zoneinfo file.
static Str     os_localtz(Os *, Arena *);
// The name of the account the shell runs as (OsInfo.uid), as the
// system's user database gives it (getpwuid). Asked only when wanted,
// as it may take a while (macOS asks a daemon). err E_NOENT where the
// database lacks the account, E_NOSYS where the platform has none to
// ask (the core then reads /etc/passwd, else takes USER).
static UserName os_username(Os *, Arena *);
// How many bytes reads of the handle can take now without blocking:
// those waiting in a pipe, FIFO or socket, or a file's rest. 0 when
// none are, as at end of file; -1 where the platform cannot tell, and
// for a terminal, whose ^C may discard its queue. The count may be
// remembered, less what os_read takes, until something else could
// take the bytes; another process reading the same pipe still may.
static iz      os_ready(Os *, Handle);
// The currently running fiber, converting the thread on first use.
static Fiber  *os_self(Os *);
// Create a suspended fiber running fn(os, arg), which must never
// return. The record is allocated in the arena.
static Fiber  *os_fiber(Os *, Arena *, iz stack, void (*)(Os *, void *), void *);
// Switch from the current fiber to another.
static void    os_switch(Os *, Fiber *);
// Release a fiber other than the current one.
static void    os_fiberfree(Os *, Fiber *);
// Test layers, for the chaos fuzzer (no-ops elsewhere): the running
// task's identity, the same under every chaos seed, how many tasks the
// scheduler has, and its writer group (the tag of the nearest task not
// waited for in place, as a procsub, or 0: writes in different groups
// are not ordered with each other); called when any changes.
static void    os_tasktag(Os *, u64 tag, iz ntasks, u64 group);
// Test layers: what the shell just did may legitimately depend on the
// schedule (a write that found no reader), so runs under different
// chaos seeds need not agree.
static void    os_racy(Os *);

    // The library's own (libposix.cpp, libwin32.cpp), named only in
// "if constexpr (LIBMODE)" branches, so that no other layer need
// define them.
// lib_abort ends the run with -err, from any of its fibers; lib_step
// is called at each step of a long match, and ends a cancelled run.
// lib_root is the directory the host named as the install's shell
// directory (Windows), normalized, with its trailing slash, or empty;
// lib_sysroot whether / is then the system drive's root (UB_SYSROOT).
// lib_term says whether the run uses its host's terminal (UB_TERMINAL).
// lib_stopwait counts the foreground waits for a stop in progress (delta
// +1 as one begins, -1 as it ends), which poll for stops meanwhile.
// lib_ttybits takes the terminal's INTs and QUITs that came while the
// host's group held the terminal (a mask, in core numbering).
// lib_sniff is what the kernel would make of starting program path
// (absolute), following #! interpreters: E_NOEXEC for one the core would
// run as shell code, E_ACCES for one it cannot start; 0 to just try.
// lib_startup marks the time the startup or logout files run (on 1,
// then 0), for the access hook.
// lib_loud says whether a refusal the host gave a reason for (E_HOST)
// is reported where the shell would go on without the file (UB_LOUD).
// lib_globrefused takes the last such refusal of a glob's access
// (W_GLOB) since its last call, or 0; always 0 unless loud.
// lib_exitwanted says whether the host wants lib_exit's call, the run's
// state as it ends (status as sh_main returns it; pwd and cwd empty for
// none; env unknown when !envok). lib_exitbase records the exports the
// exit hook's delta is against, in a (unknown when !ok).
[[noreturn]] static void lib_abort(Os *, i32 err);
static void    lib_step();
static Str     lib_root(Os *);
static b32     lib_sysroot(Os *);
static b32     lib_term(Os *);
static void    lib_stopwait(Os *, i32 delta);
static u64     lib_ttybits(Os *);
static i32     lib_sniff(Os *, Arena scratch, Str path);
static void    lib_startup(Os *, b32 on);
static b32     lib_loud(Os *);
static i32     lib_globrefused(Os *);
static b32     lib_exitwanted(Os *);
static void    lib_exitbase(Os *, Arena *, Slice<Str> env, b32 ok);
static void    lib_exit(Os *, Arena, i32 status, Str pwd, Str cwd, Slice<Str> env, b32 envok);

// Errors a host's hook gave a reason for (libhooks.cpp): E_HOST+k, k below
// NHOSTERR, above any error a platform reports. lib_hosttext is its
// reason, lib_hosterrno the error it stands for (0: not a host's).
enum : i32 { E_HOST = 1<<16, NHOSTERR = 16 };
static Str     lib_hosttext(i32 err);
static i32     lib_hosterrno(i32 err);

#if !UB_LIBRARY
// The core calls these only under if constexpr (LIBMODE), which the
// program build discards. Clang still checks those calls and wants a
// definition for each static function, so the program build defines
// them as stand-ins that are never called.
static Str lib_hosttext(i32) { return {}; }
static Str lib_root(Os *) { return {}; }
static u64 lib_ttybits(Os *) { return 0; }
#endif

// The trace hook's (libhooks.cpp): lib_tracing says whether the host
// wants it. lib_tracestart is simple command key starting in frame (its
// argv expanded, in shell level, kind 1 builtin, 2 function, 3 program),
// held until it spawns if it may yet be retracted (a direct stage);
// lib_traceend is its end, or its retraction (run as shell code).
static b32     lib_tracing(Os *);
static void    lib_tracestart(Os *, Arena, void *key, void *frame, Slice<Str> argv,
                              i64 level, i32 kind, b32 held);
static void    lib_traceend(Os *, Arena, void *key, i32 status, b32 retracted);

// The platform as a table. The shell calls each entry above through its
// Os's table (dispatch.cpp), which the platform layer's osvtable names.
// src/posix.cpp and src/win32.cpp fill one with the real OS
// (pltvtable), vos.cpp with a virtual one (vosvtable). The library's
// modules (src/libposix.cpp, src/libwin32.cpp) copy pltvtable and
// replace entries (libvtable): refusals for what would change the host
// process, and records around what creates a resource (notes/library.md).
// An embedder may likewise fill its own, or copy one and replace
// entries to hook or filter them.
// The fibers, os_oom, sh_main, and fakes.cpp's own calls into the vos
// (os_rmdir and the rest) are not in it.
//
// - Every entry is required.
// - An implementation calls its own module directly (plt_*, vos_*), not
//   os_*, so that a wrapping table sees each call once, as the shell
//   made it. Memory is the exception: arenas call os_reserve, os_commit
//   and os_decommit through the table from anywhere, so a memory entry
//   must not allocate from its own Os's arenas.
// - A wrapper reaches its own state, and the table it wraps, through
//   its Os. A wrapper of entry X that calls os_X recurses into itself.
// - The shell keeps no table or entry pointer, and asks for the table
//   at every call: a state image (notes/m5b.md) holds no pointer out of
//   itself.
// - Nothing is frozen. A change that an implementation must act on, to
//   an entry or to what one passes or returns, bumps OSVTABLE_VERSION
//   with a line below, and sh_main refuses a table of any other
//   version. version and write keep their meaning and their place in
//   every version, so that a mismatch can always be reported.
// - Tables in this tree name OSVTABLE_VERSION; one written elsewhere
//   states the number it implements.
// - Once frozen: entries are only appended, a floor sets the oldest
//   version accepted, and an entry newer than a table's version counts
//   as absent, with a stated fallback.
//
// Versions:
// 1: the first
// 2: os_cwd, and os_spawn's working directory is never skipped
// 3: os_cputime
// 4: os_writeerr
// 5: os_close returns a gathered write's failure
// 6: os_getcwd
// 7: os_tty's TTY_RAWSIG and Tty.mode
// 8: os_username
// 9: os_ready
// 10: os_monotime
// 11: os_access
// 12: os_stat accepts ST_NOEXEC independently of the follow bit
// 13: Spawn.detach
// 14: os_mkdir, os_utime and Spawn.cygwin
// 15: os_casename
enum : i32 { OSVTABLE_VERSION = 15 };

struct OsVtable {
    i32 version;  // the OSVTABLE_VERSION it implements
    decltype(os_reserve)    *reserve;
    decltype(os_commit)     *commit;
    decltype(os_decommit)   *decommit;
    decltype(os_write)      *write;
    decltype(os_read)       *read;
    decltype(os_open)       *open;
    decltype(os_tempfile)   *tempfile;
    decltype(os_namedtemp)  *namedtemp;
    decltype(os_close)      *close;
    decltype(os_unlink)     *unlink;
    decltype(os_rename)     *rename;
    decltype(os_dup)        *dup;
    decltype(os_pipe)       *pipe;
    decltype(os_namedpipe)  *namedpipe;
    decltype(os_pipecap)    *pipecap;
    decltype(os_peek)       *peek;
    decltype(os_seek)       *seek;
    decltype(os_stat)       *stat;
    decltype(os_readlink)   *readlink;
    decltype(os_fstat)      *fstat;
    decltype(os_isatty)     *isatty;
    decltype(os_tty)        *tty;
    decltype(os_con)        *con;
    decltype(os_list)       *list;
    decltype(os_cwd)        *cwd;
    decltype(os_getcwd)     *getcwd;
    decltype(os_spawn)      *spawn;
    decltype(os_imagenew)   *imagenew;
    decltype(os_imagefree)  *imagefree;
    decltype(os_exec)       *exec;
    decltype(os_forkexec)   *forkexec;
    decltype(os_waitproc)   *waitproc;
    decltype(os_submit)     *submit;
    decltype(os_wait)       *wait;
    decltype(os_cancel)     *cancel;
    decltype(os_kill)       *kill;
    decltype(os_setpgid)    *setpgid;
    decltype(os_tcpgrp)     *tcpgrp;
    decltype(os_getrlimit)  *getrlimit;
    decltype(os_setrlimit)  *setrlimit;
    decltype(os_umask)      *umask;
    decltype(os_siglevel)   *siglevel;
    decltype(os_levelsig)   *levelsig;
    decltype(os_sigpending) *sigpending;
    decltype(os_siggroup)   *siggroup;
    decltype(os_sigmode)    *sigmode;
    decltype(os_now)        *now;
    decltype(os_cputime)    *cputime;
    decltype(os_entropy)    *entropy;
    decltype(os_clipget)    *clipget;
    decltype(os_clipset)    *clipset;
    decltype(os_localtz)    *localtz;
    decltype(os_tasktag)    *tasktag;
    decltype(os_racy)       *racy;
    decltype(os_writeerr)   *writeerr;
    decltype(os_username)   *username;
    decltype(os_ready)      *ready;
    decltype(os_monotime)   *monotime;
    decltype(os_access)     *access;
    decltype(os_mkdir)      *mkdir;
    decltype(os_utime)      *utime;
    decltype(os_casename)   *casename;
};
// Entry point, called by the platform after it fills in OsInfo. Given a
// table of another OSVTABLE_VERSION, it writes a message to std[2]
// through the table's write and returns 126.
static i32     sh_main(Os *, OsInfo *);
