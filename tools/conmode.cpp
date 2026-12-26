// conmode: show the console's output mode, after setting it, for tests
// $ cc -nostartfiles -o conmode.exe conmode.cpp
//
// usage: conmode [MODE | ctrl-c]
//
// Prints the output mode of its console's active screen buffer
// (CONOUT$) in hex, after setting it to MODE (hex) if given: 3 is
// processed output that wraps, 7 the same with escape sequences
// interpreted (ENABLE_VIRTUAL_TERMINAL_PROCESSING). With ctrl-c it first
// sends Ctrl-C to every process on the console but itself, and gives
// them a moment to act on it. The exit status is
// 0, or 125 with no console, a bad MODE or one the console refuses.
// Runs on Windows XP and later. Used by t/win32 to test the mode the
// shell leaves its console in.
//
// This is free and unencumbered software released into the public domain.

using u8   = unsigned char;
using b32  = decltype(0);
using i32  = decltype(0);
using u32  = decltype(0u);
using iz   = decltype((u8 *)0 - (u8 *)0);
using uz   = decltype(sizeof(0));
using c16  = decltype(u'0');

#define countof(a)  (iz)(sizeof(a) / sizeof(*(a)))

enum : i32 {
    FILE_SHARE_ALL = 7,
    GENERIC_READ   = (i32)0x80000000,
    GENERIC_WRITE  = 0x40000000,
    OPEN_EXISTING  = 3,
    STATUS_FAIL    = 125,
};

enum : uz { INVALID_HANDLE_VALUE = (uz)-1 };

#define W32(r, p) extern "C" __declspec(dllimport) r __stdcall p noexcept
W32(uz,   CreateFileW(c16 const *, i32, i32, void *, i32, i32, uz));
W32(void, ExitProcess[[noreturn]](u32));
W32(c16 *,GetCommandLineW());
W32(b32,  GenerateConsoleCtrlEvent(i32, i32));
W32(b32,  GetConsoleMode(uz, u32 *));
W32(uz,   GetStdHandle(i32));
W32(b32,  SetConsoleCtrlHandler(void *, b32));
W32(b32,  SetConsoleMode(uz, u32));
W32(void, Sleep(i32));
W32(b32,  WriteFile(uz, void const *, i32, i32 *, void *));

static_assert(sizeof(uz) == 8, "conmode requires Windows x64");

[[noreturn]] static void fail(char const *msg)
{
    char buf[256];
    i32  len = 0;
    for (char const *s = "conmode: "; *s; s++) buf[len++] = *s;
    for (; *msg && len<countof(buf)-1; msg++) buf[len++] = *msg;
    buf[len++] = '\n';
    WriteFile(GetStdHandle(-12), buf, len, &len, 0);
    ExitProcess(STATUS_FAIL);
}

extern "C" void mainCRTStartup()
{
    c16 *cmd = GetCommandLineW();
    iz   i   = 0;
    if (cmd[i] == '"') {  // the program's name
        for (i++; cmd[i] && cmd[i]!='"'; i++) {}
        i += !!cmd[i];
    } else {
        for (; cmd[i] && cmd[i]!=' ' && cmd[i]!='\t'; i++) {}
    }
    for (; cmd[i]==' ' || cmd[i]=='\t'; i++) {}

    uz con = CreateFileW(u"CONOUT$", GENERIC_READ|GENERIC_WRITE, FILE_SHARE_ALL,
                         0, OPEN_EXISTING, 0, 0);
    if (con == INVALID_HANDLE_VALUE) fail("no console");
    u32 mode = 0;
    c16 const *ctrlc = u"ctrl-c";
    iz n = 0;
    for (; ctrlc[n] && cmd[i+n]==ctrlc[n]; n++) {}
    if (!ctrlc[n]) {
        SetConsoleCtrlHandler(0, 1);
        if (!GenerateConsoleCtrlEvent(0, 0)) fail("cannot send Ctrl-C");
        Sleep(200);
    } else if (cmd[i]) {
        for (; cmd[i] && cmd[i]!=' ' && cmd[i]!='\t'; i++) {
            c16 d = cmd[i];
            i32 v = d>='0'&&d<='9' ? d-'0' : d>='a'&&d<='f' ? d-'a'+10 : -1;
            if (v<0 || mode>>24) fail("usage: conmode [MODE | ctrl-c]");
            mode = mode<<4 | (u32)v;
        }
        if (!SetConsoleMode(con, mode)) fail("the console refuses the mode");
    }
    if (!GetConsoleMode(con, &mode)) fail("cannot read the console's mode");

    char buf[16];
    i32  len    = 0;
    i32  digits = 1;
    for (u32 m = mode>>4; m; m >>= 4) digits++;
    for (i32 k = digits-1; k >= 0; k--) {
        buf[len++] = "0123456789abcdef"[mode>>(4*k) & 15];
    }
    buf[len++] = '\n';
    WriteFile(GetStdHandle(-11), buf, len, &len, 0);
    ExitProcess(0);
}
