// Windows x64 executable, no CRT, no headers
// $ g++ -std=c++20 -O2 -s -nostartfiles -static-libgcc
//       -o unabashed.exe main_win32.cpp
// This is free and unencumbered software released into the public domain.
#include "src/unabashed.cpp"
#include "src/win32.cpp"

#if UB_MSVC
#include "src/msvccrt.cpp"
#else
// GCC emits calls to these even without a CRT. Defining them keeps
// msvcrt.dll out of the imports.
// Short lengths use overlapping head and tail stores; rep movsb and rep
// stosb pay a startup cost that dominates below a few dozen bytes. No
// loops here: GCC could turn them back into calls to these functions.
extern "C" void *memcpy(void *dst, void const *src, uz len)
{
    u8 *d = (u8 *)dst;
    u8 const *s = (u8 const *)src;
    if (len <= 32) {
        if (len >= 16) {
            u64 a[2], b[2];
            __builtin_memcpy(a, s, 16);
            __builtin_memcpy(b, s+len-16, 16);
            __builtin_memcpy(d, a, 16);
            __builtin_memcpy(d+len-16, b, 16);
        } else if (len >= 8) {
            u64 a, b;
            __builtin_memcpy(&a, s, 8);
            __builtin_memcpy(&b, s+len-8, 8);
            __builtin_memcpy(d, &a, 8);
            __builtin_memcpy(d+len-8, &b, 8);
        } else if (len >= 4) {
            u32 a, b;
            __builtin_memcpy(&a, s, 4);
            __builtin_memcpy(&b, s+len-4, 4);
            __builtin_memcpy(d, &a, 4);
            __builtin_memcpy(d+len-4, &b, 4);
        } else if (len) {
            u8 a = s[0], b = s[len>>1], c = s[len-1];
            d[0] = a;
            d[len>>1] = b;
            d[len-1] = c;
        }
        return dst;
    }
    __asm volatile ("rep movsb" : "+D"(d), "+S"(s), "+c"(len) : : "memory");
    return dst;
}

extern "C" void *memset(void *dst, i32 c, uz len)
{
    u8 *d = (u8 *)dst;
    if (len <= 32) {
        u64 v = 0x0101010101010101ull * (u8)c;
        if (len >= 16) {
            u64 a[2] = {v, v};
            __builtin_memcpy(d, a, 16);
            __builtin_memcpy(d+len-16, a, 16);
        } else if (len >= 8) {
            __builtin_memcpy(d, &v, 8);
            __builtin_memcpy(d+len-8, &v, 8);
        } else if (len >= 4) {
            __builtin_memcpy(d, &v, 4);
            __builtin_memcpy(d+len-4, &v, 4);
        } else if (len) {
            d[0] = d[len>>1] = d[len-1] = (u8)c;
        }
        return dst;
    }
#if __clang__
    // On AMD family 25 model 1, rep stosb costs clang-cl's build some
    // 10 us per pipeline (bench b8 +40%). GCC's gains nothing from this.
    if (len <= 4096) {
        u8 *tail   = d + len - 16;
        uz  blocks = (len - 1) >> 4;
        u64 fill   = 0x0101010101010101u * (u8)c;
        __asm volatile (
            "movq       %3, %%xmm0\n"
            "punpcklqdq %%xmm0, %%xmm0\n"
            "1: movups  %%xmm0, (%0)\n"
            "add        $16, %0\n"
            "dec        %1\n"
            "jnz        1b\n"
            "movups     %%xmm0, (%2)\n"
            : "+r"(d), "+r"(blocks)
            : "r"(tail), "r"(fill)
            : "xmm0", "memory", "cc"
        );
        return dst;
    }
#endif
    __asm volatile ("rep stosb" : "+D"(d), "+c"(len) : "a"(c) : "memory");
    return dst;
}

extern "C" void *memmove(void *dst, void const *src, uz len)
{
    u8 *d = (u8 *)dst;
    u8 *s = (u8 *)src;
    if (d <= s || d >= s+len) {
        return memcpy(dst, src, len);
    }
    for (uz i = len; i; i--) {
        d[i-1] = s[i-1];
    }
    return dst;
}

extern "C" void *memchr(void const *s, i32 c, uz len)
{
    u8 *p = (u8 *)s;
    for (uz i = 0; i < len; i++) {
        if (p[i] == (u8)c) {
            return p + i;
        }
    }
    return 0;
}

extern "C" i32 memcmp(void const *a, void const *b, uz len)
{
    u8 *x = (u8 *)a;
    u8 *y = (u8 *)b;
    uz  i = 0;
    for (; len-i >= 8; i += 8) {
        u64 p, q;
        __builtin_memcpy(&p, x+i, 8);
        __builtin_memcpy(&q, y+i, 8);
        if (p != q) {
            p = __builtin_bswap64(p);
            q = __builtin_bswap64(q);
            return p<q ? -1 : 1;
        }
    }
    for (; i < len; i++) {
        if (x[i] != y[i]) {
            return x[i] - y[i];
        }
    }
    return 0;
}

#endif

static Os *ctrlos;  // the one Os, for the console handler and os_oom

[[noreturn]] static void os_oom()
{
    if (ctrlos) flushw(ctrlos);
    if (ctrlos) ttyabandon(ctrlos);
    Str msg = "bash: out of memory\n";
    writeall(GetStdHandle(STD_ERROR_HANDLE), msg.data, msg.len);
    ExitProcess(2);
}

// Windows can throttle processes started from the background (EcoQoS),
// making long runs several times slower. Disable it for the shell. The
// setting is not inherited by children. Windows 8 or later.
static void unthrottle()
{
#ifndef NO_UNTHROTTLE  // for comparison: bench/throttle.py
    using SetProcessInformationFn = b32 (__stdcall *)(uz, i32, void *, i32);
    SetProcessInformationFn set = (SetProcessInformationFn)
        dynamic(u"kernel32.dll", "SetProcessInformation");
    // PROCESS_POWER_THROTTLING_STATE: version 1, disable execution speed
    // throttling (PROCESS_POWER_THROTTLING_EXECUTION_SPEED)
    if (set) {
        u32 state[3] = {1, 1, 0};
        set(GetCurrentProcess(), 4 /* ProcessPowerThrottling */,
            state, sizeof(state));
    }
#endif
}

static b32 __stdcall onctrl(u32 type)
{
    return ctrlevent(ctrlos, type);
}

static OsVtable const *osvtable(Os *)
{
    return &pltvtable;
}

// Was the process started with Ctrl-C ignored (inherited from
// SetConsoleCtrlHandler(0, 1) in its parent)? The flag is bit 0 of
// RTL_USER_PROCESS_PARAMETERS.ConsoleFlags, reached through the PEB.
static b32 ctrlcignored()
{
    byte *peb = 0;
#if UB_MSVC
    peb = (byte *)__readgsqword(0x60);
#else
    __asm volatile ("mov %%gs:0x60, %0" : "=r"(peb));
#endif
    byte *params = 0;
    __builtin_memcpy(&params, peb+0x20, sizeof(params));
    u32 flags = 0;
    __builtin_memcpy(&flags, params+0x18, 4);
    return flags & 1;
}

// Runs the shell on its own fiber (see SHELLSTACK). A shell killed by
// SIGINT exits as Ctrl-C ends a native program, which Cygwin's
// processes also take for death by SIGINT; by another signal, with
// SIGEXIT.
static void shellmain(Os *os, void *arg)
{
    i32 status = sh_main(os, (OsInfo *)arg);
    flushw(os);
    u32 code   = (u32)(status & 255);
    if (status == (WSIGNALED|(128+2))) {
        code = 0xc000013a;
    } else if (status & WSIGNALED) {
        code |= SIGEXIT;
    }
    ExitProcess(code);
}

extern "C" void mainCRTStartup()
{
    constinit static Os os = {};  // in .bss, no guard
    OsInfo info = {};
    info.reserve = (iz)1 << 34;

    dynamics(&os);
    unthrottle();
    os.perm     = newarena(&os, (iz)1<<24);
    os.wake     = CreateEventW(0, 0, 0, 0);
    os.donetail = &os.done;
    uz self = GetCurrentProcess();
    DuplicateHandle(self, GetCurrentThread(), self, &os.mainthread, 0, 0,
                    DUPLICATE_SAME_ACCESS);
    ctrlos = &os;
    SetConsoleCtrlHandler((void *)onctrl, 1);

    // Startup data lives in its own small arena.
    Arena a = newarena(&os, (iz)1<<26);

    info.cmdline = fromwidez(&a, GetCommandLineW());
    Slice<Str> args = splitcmdline(&a, clone(&a, info.cmdline));
    info.args  = args.data;
    info.nargs = args.len;
    Str flag = "--unabashed-image=";
    if (args.len==2 && startswith(args[1], flag)) {
        info.image = imagearg(cuthead(args[1], flag.len));
    }

    for (i32 cap = 260; cap <= 1<<15; cap *= 2) {
        c16 *buf = allocraw<c16>(&a, cap);
        i32  len = GetModuleFileNameW(0, buf, cap);
        if (len>0 && len<cap) {
            Str s = fromwide(&a, buf, len);
            if (startswith(s, "\\\\?\\")) s = cuthead(s, 4);
            for (iz i = 0; i < s.len; i++) {
                s[i] = s[i]=='\\' ? '/' : s[i];
            }
            info.exe = os.exe = s;
            break;
        } else if (!len) {
            break;
        }
    }

    // As Windows spells it: Path tells the core (importnative) that a
    // Windows parent started it, and the core spells it PATH
    Slice<Str> env = {};
    c16 *block = GetEnvironmentStringsW();
    for (c16 *p = block; p && *p;) {
        iz n = 0;
        for (; p[n]; n++) {}
        Str var = fromwide(&a, p, n);
        env = push(&a, env, var);
        p += n + 1;
    }
    FreeEnvironmentStringsW(block);
    info.env  = env.data;
    info.nenv = env.len;
    xpio(&os, env.data, env.len);

    i32  cap = GetCurrentDirectoryW(0, 0);
    c16 *cwd = allocraw<c16>(&a, cap+1);
    i32  len = cap>0 ? GetCurrentDirectoryW(cap, cwd) : 0;
    if (len>0 && len<cap) {
        Str s = fromwide(&a, cwd, len);
        if (startswith(s, "\\\\?\\UNC\\")) {
            s = cuthead(s, 6);
            s[0] = '\\';
        } else if (startswith(s, "\\\\?\\")) {
            s = cuthead(s, 4);
        }
        for (iz i = 0; i < s.len; i++) {
            s[i] = s[i]=='\\' ? '/' : s[i];
        }
        info.cwd = s;
    }

    info.windows = 1;
    info.pid  = GetCurrentProcessId();
    chanopen(&os, info.pid);
    hostinfo(&a, &info);

    // Inherited standard handles are often inheritable, and would leak
    // into every child even when redirected away. A value given twice
    // (stdout and stderr one pipe, as MSDN's sample passes them) is
    // duplicated for the second descriptor, which closes on its own.
    uz  given[3] = {};
    i32 gkind[3] = {};
    for (i32 i = 0; i < 3; i++) {
        uz h = GetStdHandle(-10 - i);
        h = h ? h : BADHANDLE;
        given[i] = h;
        i32 seen = -1;
        for (i32 j = 0; j < i; j++) if (h == given[j]) seen = j;
        i32 kind = 0;
        if (h!=BADHANDLE && seen>=0) {
            h    = plt_dup(&os, h);
            kind = gkind[seen];
        } else if (h != BADHANDLE) {
            SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
            kind = classify(&os, h);
            trackkind(&os, h, kind);
        }
        gkind[i]         = kind;
        info.std[i]      = h;
        info.stdflags[i] = h==BADHANDLE ? 0 : handleaccesskind(&os, h, kind);
    }
    // Not in a background image: its parent shell did it at its start
    if (!info.image.base) {
        uz outs[2] = {BADHANDLE, BADHANDLE};
        for (i32 i = 1; i < 3; i++) {
            outs[i-1] = gkind[i]==K_CONOUT ? info.std[i] : BADHANDLE;
        }
        convt(outs, 2);
    }
    // Descriptors above 2 from a CRT parent (busybox, ourselves) in the
    // lpReserved2 blob, at this image's width: real handles of a known
    // type only, made the shell's own (not inheritable, registered), a
    // handle that another descriptor also names duplicated
    StartupInfo si = {};
    si.cb = sizeof(si);
    GetStartupInfoW(&si);
    Str blob = {si.reserved2, (iz)((u32)si.show >> 16)};
    Slice<CrtFd>     crt = blob.data ? decodecrtfds(&a, blob, sizeof(void *)) : Slice<CrtFd>{};
    Slice<InheritFd> in  = {};
    for (i32 fd = 3; fd < crt.len; fd++) {
        uz  h    = (uz)crt[fd].handle;
        i32 type = (crt[fd].flags & CRTFD_OPEN) ? GetFileType(h) : 0;
        if (type!=FILE_TYPE_DISK && type!=FILE_TYPE_CHAR && type!=FILE_TYPE_PIPE) {
            continue;
        }
        b32 seen = h==given[0] || h==given[1] || h==given[2];
        for (iz i = 0; i < in.len; i++) seen |= h == in[i].h;
        i32 kind = -1;
        if (seen) {
            h = plt_dup(&os, h);
            if (h == BADHANDLE) continue;
        } else {
            SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
            kind = classify(&os, h);
            trackkind(&os, h, kind);
        }
        InheritFd e = {};
        e.fd    = fd;
        e.h     = h;
        e.flags = kind>=0 ? handleaccesskind(&os, h, kind) : handleaccess(&os, h);
        e.flags = e.flags ? e.flags : OF_READ|OF_WRITE;
        in = push(&a, in, e);
    }
    info.inherit  = in.data;
    info.ninherit = in.len;

    if (ctrlcignored()) info.sigign |= (u64)1 << (2-1);
    info.stack = SHELLSTACK;
    os_switch(&os, os_fiber(&os, &a, SHELLSTACK, shellmain, &info));
    __builtin_unreachable();  // shellmain exits the process
}
