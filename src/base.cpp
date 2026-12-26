// Foundation: types, arenas, strings, buffers, maps, sorting
// This is free and unencumbered software released into the public domain.

#if defined(_WIN32) && !defined(__x86_64__) && !defined(_M_X64)
#error unabashed requires Windows x64
#endif
static_assert(sizeof(void *) == 8, "unabashed requires 64-bit pointers");

using u8   = unsigned char;
using b32  = decltype(0);
using i32  = decltype(0);
using u32  = decltype(0u);
using i64  = decltype(0ll);
using u64  = decltype(0ull);
using iz   = decltype((u8 *)0 - (u8 *)0);
using uz   = decltype(sizeof(0));
using byte = decltype('0');

// cl.exe itself, not clang-cl
#ifndef UB_MSVC
#  if defined(_MSC_VER) && !defined(__clang__)
#    define UB_MSVC 1
#  else
#    define UB_MSVC 0
#  endif
#endif
#if UB_MSVC
#include "msvc.cpp"
#endif

#if UB_MSVC
// Only a hint, and a dangerous one here: cl.exe 19.52 compiled the loop
// around an inlined assert to an endless one (dropsplitcr).
#  define assert(c)  ((void)0)
#else
#  define assert(c)  while (!(c)) __builtin_unreachable()
#endif
#define countof(a)  (iz)(sizeof(a) / sizeof(*(a)))

// Only the library's root defines UB_LIBRARY as 1. Code for the library
// alone sits in "if constexpr (LIBMODE)" branches. The root also
// provides the placement new, which must be global while the rest of
// the library sits in a namespace.
#ifndef UB_LIBRARY
#  define UB_LIBRARY 0
#endif
enum { LIBMODE = UB_LIBRARY };

#if !UB_LIBRARY
template<typename T>
void *operator new(uz, T *p) noexcept { return p; }
#endif

// The stack's depth here, given a local: its address, except under
// AddressSanitizer, which may move a local to a "fake stack" elsewhere
// (detect_stack_use_after_return), where the frame's address counts.
#if __SANITIZE_ADDRESS__
#  define UB_ASAN 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define UB_ASAN 1
#  endif
#endif
#if UB_ASAN
#  define STACKAT(local)  ((void)(local), (byte *)__builtin_frame_address(0))
#else
#  define STACKAT(local)  (&(local))
#endif

// Unoptimized frames (the -O0 debug build, with UBSan) are several times
// the size of optimized ones, so that the stack sizes and margins made
// for those scale up. A fiber's stack is only reserved until used.
#if __OPTIMIZE__
enum : iz { STACKSCALE = 1 };
#else
enum : iz { STACKSCALE = 8 };
#endif

// The stack a recursion over its input may use (a parse tree's walk, a
// regular expression's parse), for code that knows nothing of its
// caller's limits: past floor, overflow is called, which does not
// return. A null floor is no limit.
struct Stackguard {
    byte  *floor;
    void (*overflow)(void *ctx);
    void  *ctx;
};

static void guardstack(Stackguard *g)
{
    byte here = 0;
    if (STACKAT(here) < g->floor) g->overflow(g->ctx);
}

// Non-local exits: jmpset(b) returns 0, then 1 again when jmpback(b)
// unwinds to it. Callers keep to __builtin_setjmp's rules: jmpback only
// from a deeper frame, never from the function that called jmpset.
//
// GCC has __builtin_setjmp on every target, clang only on some, not
// including arm64, so for clang on macOS arm64 a minimal pair in
// assembly stands in. It saves just the AAPCS64 callee-saved registers,
// x19-x30, sp, and d8-d15, so x18, Apple's platform register, stays
// untouched. Plain arm64 Darwin code does not sign return addresses
// (that is arm64e), and BTI and guarded control stacks are Linux
// matters, which is why Linux arm64 keeps GCC's builtin. Unlike the
// builtin, this setjmp restores registers rather than reloading locals,
// so a non-volatile local changed after jmpset holds an indeterminate
// value after jmpback (C11 7.13.2.1p3): call sites must not depend on
// one.
#if __APPLE__ && __aarch64__ && __clang__
struct JmpBuf { void *r[21]; };
extern "C" [[gnu::returns_twice]] i32 jmpsetasm(JmpBuf *) asm("jmpsetasm");
extern "C" [[noreturn]] void jmpbackasm(JmpBuf *) asm("jmpbackasm");
asm (
    "        .text\n"
    "        .p2align 2\n"
    "jmpsetasm:\n"
    "        stp   x19, x20, [x0, #0]\n"
    "        stp   x21, x22, [x0, #16]\n"
    "        stp   x23, x24, [x0, #32]\n"
    "        stp   x25, x26, [x0, #48]\n"
    "        stp   x27, x28, [x0, #64]\n"
    "        stp   x29, x30, [x0, #80]\n"
    "        mov   x16, sp\n"
    "        str   x16, [x0, #96]\n"
    "        stp   d8,  d9,  [x0, #104]\n"
    "        stp   d10, d11, [x0, #120]\n"
    "        stp   d12, d13, [x0, #136]\n"
    "        stp   d14, d15, [x0, #152]\n"
    "        mov   w0, #0\n"
    "        ret\n"
    "jmpbackasm:\n"
    "        ldp   x19, x20, [x0, #0]\n"
    "        ldp   x21, x22, [x0, #16]\n"
    "        ldp   x23, x24, [x0, #32]\n"
    "        ldp   x25, x26, [x0, #48]\n"
    "        ldp   x27, x28, [x0, #64]\n"
    "        ldp   x29, x30, [x0, #80]\n"
    "        ldr   x16, [x0, #96]\n"
    "        mov   sp, x16\n"
    "        ldp   d8,  d9,  [x0, #104]\n"
    "        ldp   d10, d11, [x0, #120]\n"
    "        ldp   d12, d13, [x0, #136]\n"
    "        ldp   d14, d15, [x0, #152]\n"
    "        mov   w0, #1\n"
    "        ret\n"  // into jmpsetasm's caller, as its second return
);
#define jmpset(b)   jmpsetasm(&(b))
#define jmpback(b)  jmpbackasm(&(b))
#elif UB_MSVC
// Likewise for cl.exe, all registers that x64 Windows preserves
// (msvc_amd64.asm), by the CRT's name, which tells cl.exe that the call
// returns twice.
struct JmpBuf { void *r[32]; };
extern "C" i32 _setjmp(void *);
extern "C" [[noreturn]] void jmpbackasm(void *);
#define jmpset(b)   _setjmp((b).r)
#define jmpback(b)  jmpbackasm((b).r)
#elif __clang__ && _WIN32
// Likewise for clang on Windows x64, MinGW's and clang-cl: the frame
// address its __builtin_setjmp stores is not the biased rbp of a Win64
// frame, but __builtin_longjmp loads it into rbp (clang 22.1).
struct JmpBuf { void *r[32]; };
extern "C" [[gnu::returns_twice]] i32 jmpsetasm(JmpBuf *) asm("jmpsetasm");
extern "C" [[noreturn]] void jmpbackasm(JmpBuf *) asm("jmpbackasm");
asm (
    "        .att_syntax\n"  // clang-cl starts in Intel's
    "        .text\n"
    "        .p2align 4\n"
    "jmpsetasm:\n"
    "        mov   %rbx, 0(%rcx)\n"
    "        mov   %rbp, 8(%rcx)\n"
    "        mov   %rsi, 16(%rcx)\n"
    "        mov   %rdi, 24(%rcx)\n"
    "        mov   %r12, 32(%rcx)\n"
    "        mov   %r13, 40(%rcx)\n"
    "        mov   %r14, 48(%rcx)\n"
    "        mov   %r15, 56(%rcx)\n"
    "        lea   8(%rsp), %rax\n"
    "        mov   %rax, 64(%rcx)\n"
    "        mov   (%rsp), %rax\n"
    "        mov   %rax, 72(%rcx)\n"
    "        stmxcsr 80(%rcx)\n"
    "        fnstcw 84(%rcx)\n"
    "        movups %xmm6, 96(%rcx)\n"
    "        movups %xmm7, 112(%rcx)\n"
    "        movups %xmm8, 128(%rcx)\n"
    "        movups %xmm9, 144(%rcx)\n"
    "        movups %xmm10, 160(%rcx)\n"
    "        movups %xmm11, 176(%rcx)\n"
    "        movups %xmm12, 192(%rcx)\n"
    "        movups %xmm13, 208(%rcx)\n"
    "        movups %xmm14, 224(%rcx)\n"
    "        movups %xmm15, 240(%rcx)\n"
    "        xor   %eax, %eax\n"
    "        ret\n"
    "jmpbackasm:\n"
    "        mov   0(%rcx), %rbx\n"
    "        mov   8(%rcx), %rbp\n"
    "        mov   16(%rcx), %rsi\n"
    "        mov   24(%rcx), %rdi\n"
    "        mov   32(%rcx), %r12\n"
    "        mov   40(%rcx), %r13\n"
    "        mov   48(%rcx), %r14\n"
    "        mov   56(%rcx), %r15\n"
    "        ldmxcsr 80(%rcx)\n"
    "        fldcw 84(%rcx)\n"
    "        movups 96(%rcx), %xmm6\n"
    "        movups 112(%rcx), %xmm7\n"
    "        movups 128(%rcx), %xmm8\n"
    "        movups 144(%rcx), %xmm9\n"
    "        movups 160(%rcx), %xmm10\n"
    "        movups 176(%rcx), %xmm11\n"
    "        movups 192(%rcx), %xmm12\n"
    "        movups 208(%rcx), %xmm13\n"
    "        movups 224(%rcx), %xmm14\n"
    "        movups 240(%rcx), %xmm15\n"
    "        mov   72(%rcx), %rdx\n"
    "        mov   64(%rcx), %rsp\n"
    "        mov   $1, %eax\n"
    "        jmp   *%rdx\n"
);
#define jmpset(b)   jmpsetasm(&(b))
#define jmpback(b)  jmpbackasm(&(b))
#else
struct JmpBuf { void *r[5]; };
#define jmpset(b)   __builtin_setjmp((b).r)
#define jmpback(b)  __builtin_longjmp((b).r, 1)
#endif

struct Os;
struct Mem;

// An arena's end is the committed end of its Mem's reservation, which
// may be stale in by-value copies. Running out commits more, up to the
// reservation limit. Without a Mem, the arena is a fixed block.
struct Arena {
    byte *beg = {};
    byte *end = {};
    Mem  *mem = {};
};

struct Mem {
    Os   *os;
    byte *commit;  // committed end
    byte *limit;   // reservation end
    JmpBuf *overflow = {};  // optional bounded compilation, retry in scratch
};

// Provided by the platform layer: report out-of-memory and exit.
[[noreturn]] static void os_oom();
static b32 os_commit(Os *, byte *, iz);

// Make room for count objects of the given size after pad bytes.
static void arenagrow(Arena *a, iz size, iz pad, iz count)
{
    Mem  *m     = a->mem;
    byte *limit = m ? m->limit : a->end;
    if (count >= (limit - a->beg - pad)/size) {
        if (m && m->overflow) jmpback(*m->overflow);
        os_oom();
    }
    byte *need = a->beg + pad + count*size;
    if (need > m->commit) {
        iz chunk = (iz)1<<20;
        iz len   = (need - m->commit + chunk - 1) & -chunk;
        len = len<limit-m->commit ? len : limit-m->commit;
        if (!os_commit(m->os, m->commit, len)) {
            os_oom();
        }
        m->commit += len;
    }
    a->end = m->commit;
}

template<typename T>
static T *alloc(Arena *a, iz count = 1)
{
    iz size = sizeof(T);
    iz pad  = -(uz)a->beg & (alignof(T) - 1);
    if (count >= (a->end - a->beg - pad)/size) {
        arenagrow(a, size, pad, count);
    }
    T *r = (T *)(a->beg + pad);
    a->beg += pad + count*size;
    for (iz i = 0; i < count; i++) {
        new (r+i) T();
    }
    return r;
}

// Like alloc<T>, but a copy of *p rather than zeroed.
template<typename T>
static T *alloccopy(Arena *a, T *p)
{
    iz size = sizeof(T);
    iz pad  = -(uz)a->beg & (alignof(T) - 1);
    if (1 >= (a->end - a->beg - pad)/size) {
        arenagrow(a, size, pad, 1);
    }
    T *r = (T *)(a->beg + pad);
    a->beg += pad + size;
    return new (r) T(*p);
}

// Like alloc<T>, but default-initialized rather than zeroed: for a large
// T that its user fills in, on a hot path.
template<typename T>
static T *allocraw(Arena *a, iz count = 1)
{
    iz size = sizeof(T);
    iz pad  = -(uz)a->beg & (alignof(T) - 1);
    if (count >= (a->end - a->beg - pad)/size) {
        arenagrow(a, size, pad, count);
    }
    T *r = (T *)(a->beg + pad);
    a->beg += pad + count*size;
    for (iz i = 0; i < count; i++) new (r+i) T;
    return r;
}

// Like alloc<u8>, but does not zero the memory.
static u8 *allocbytes(Arena *a, iz count)
{
    if (count > a->end - a->beg) {
        arenagrow(a, 1, 0, count+1);
    }
    u8 *r = (u8 *)a->beg;
    a->beg += count;
    return r;
}

static void copybytes(void *dst, void *src, iz len)
{
    if (len) __builtin_memcpy(dst, src, (uz)len);
}


// Strings

struct Str {
    union {
        u8         *data = 0;
        char const *cdata;
    };
    iz len = 0;

    Str() = default;

    constexpr Str(u8 *data, iz len) : data{data}, len{len} {}

    template<iz N>
    constexpr Str(char const (&s)[N]) : cdata{s}, len{N-1} {}

    u8 &operator[](iz i)
    {
        assert(i >= 0 && i < len);
        return data[i];
    }

    bool operator==(Str s) const
    {
        if (len != s.len) {
            return 0;
        } else if (len > 16) {
            return !__builtin_memcmp(data, s.data, (uz)len);
        }
        for (iz i = 0; i < len; i++) {  // names: cheaper than a call
            if (data[i] != s.data[i]) return 0;
        }
        return 1;
    }

    bool operator!=(Str s) const
    {
        return !(*this == s);
    }
};

static Str span(u8 *beg, u8 *end)
{
    return {beg, end - beg};
}

static Str takehead(Str s, iz n)
{
    assert(n >= 0 && n <= s.len);
    s.len = n;
    return s;
}

static Str cuthead(Str s, iz n)
{
    assert(n >= 0 && n <= s.len);
    s.data += n;
    s.len  -= n;
    return s;
}

static Str taketail(Str s, iz n)
{
    return cuthead(s, s.len-n);
}

static Str cuttail(Str s, iz n)
{
    return takehead(s, s.len-n);
}

static b32 startswith(Str s, Str prefix)
{
    return s.len>=prefix.len && takehead(s, prefix.len)==prefix;
}

static b32 endswith(Str s, Str suffix)
{
    return s.len>=suffix.len && taketail(s, suffix.len)==suffix;
}

static i32 compare(Str a, Str b)  // like memcmp, byte-wise
{
    iz len = a.len<b.len ? a.len : b.len;
    iz i = 0;
    for (; len-i>=8; i+=8) {
        u64 x, y;
        __builtin_memcpy(&x, a.data+i, 8);
        __builtin_memcpy(&y, b.data+i, 8);
        if (x!=y) break;
    }
    for (; i < len; i++) {
        i32 d = a[i] - b[i];
        if (d) return d;
    }
    return a.len<b.len ? -1 : a.len>b.len;
}

struct Cut {
    Str head;
    Str tail;
    b32 ok;
};

static Cut cut(Str s, u8 c)
{
    Cut r = {};
    iz  i = 0;
    for (; i < s.len && s[i] != c; i++) {}
    r.ok   = i < s.len;
    r.head = takehead(s, i);
    r.tail = cuthead(s, i+r.ok);
    return r;
}

static iz find(Str s, Str needle)  // the first occurrence, -1 if none
{
    if (!needle.len) {
        return 0;
    }
    if (needle.len==1) {
        for (iz i = 0; i<s.len; i++) if (s[i]==needle[0]) return i;
        return -1;
    }
    for (iz i = 0; i <= s.len-needle.len; i++) {
        if (s[i]==needle[0] && takehead(cuthead(s, i), needle.len)==needle) {
            return i;
        }
    }
    return -1;
}

static iz rfind(Str s, Str needle)  // the last occurrence, -1 if none
{
    if (!needle.len) {
        return s.len;
    }
    if (needle.len==1) {
        for (iz i = s.len; i>0; i--) if (s[i-1]==needle[0]) return i-1;
        return -1;
    }
    for (iz i = s.len-needle.len; i >= 0; i--) {
        if (s[i]==needle[0] && takehead(cuthead(s, i), needle.len)==needle) {
            return i;
        }
    }
    return -1;
}

static b32 whitespace(u8 c)
{
    return c==' ' || c=='\t' || c=='\n' || c=='\r' || c=='\f' || c=='\v';
}

static b32 digit(u8 c)
{
    return c>='0' && c<='9';
}

static b32 letter(u8 c)
{
    return (c>='a' && c<='z') || (c>='A' && c<='Z');
}

static b32 alnum(u8 c)
{
    return letter(c) || digit(c);
}

static u8 lowercase(u8 c)
{
    return c>='A' && c<='Z' ? (u8)(c + 32) : c;
}

static u8 upcase(u8 c)
{
    return c>='a' && c<='z' ? (u8)(c - 32) : c;
}

static u8 byteat(Str s, iz i)  // zero past the end, like a terminator
{
    return i>=0 && i<s.len ? s[i] : 0;
}

static Str trimleft(Str s)
{
    for (; s.len && whitespace(*s.data); s.data++, s.len--) {}
    return s;
}

static Str trimright(Str s)
{
    for (; s.len && whitespace(s.data[s.len-1]); s.len--) {}
    return s;
}

static Str trim(Str s)
{
    return trimleft(trimright(s));
}

static Str clone(Arena *a, Str s)
{
    Str r = s;
    r.data = allocbytes(a, s.len);
    copybytes(r.data, s.data, s.len);
    return r;
}

// Concatenate, extending head in place when it sits at the arena's end.
static Str concat(Arena *a, Str head, Str tail)
{
    if (!head.data || (byte *)(head.data+head.len) != a->beg) {
        head = clone(a, head);
    }
    head.len += clone(a, tail).len;
    return head;
}

static u64 hash(Str s)
{
    u64 h = 0x100;
    for (iz i = 0; i < s.len; i++) {
        h ^= s[i];
        h *= 1111111111111111111u;
    }
    return h;
}

// Decode one UTF-8 code point at s[*i], advancing *i. Invalid bytes
// decode as themselves (Latin-1), one byte at a time.
static i32 utf8decode(Str s, iz *i)
{
    u8  c = s[(*i)++];
    i32 n = c>=0xf0 ? 3 : c>=0xe0 ? 2 : c>=0xc0 ? 1 : 0;
    if (!n || *i+n > s.len) {
        return c;
    }
    i32 r = c & (0x3f >> n);
    for (i32 k = 0; k < n; k++) {
        u8 b = s[*i+k];
        if ((b & 0xc0) != 0x80) {
            return c;
        }
        r = r<<6 | (b & 0x3f);
    }
    *i += n;
    return r;
}

// Encode a code point (at most 0x10ffff) as UTF-8, returning the length.
static iz utf8encode(u8 *s, i32 c)
{
    assert(c>=0 && c<=0x10ffff);
    if (c < 0x80) {
        s[0] = (u8)c;
        return 1;
    } else if (c < 0x800) {
        s[0] = (u8)(0xc0 | c>>6);
        s[1] = (u8)(0x80 | (c    & 63));
        return 2;
    } else if (c < 0x10000) {
        s[0] = (u8)(0xe0 | c>>12);
        s[1] = (u8)(0x80 | (c>>6 & 63));
        s[2] = (u8)(0x80 | (c    & 63));
        return 3;
    }
    s[0] = (u8)(0xf0 | c>>18);
    s[1] = (u8)(0x80 | (c>>12 & 63));
    s[2] = (u8)(0x80 | (c>>6  & 63));
    s[3] = (u8)(0x80 | (c     & 63));
    return 4;
}

// Code point ending just before s[i], or -1 at the start.
static i32 utf8prev(Str s, iz i, iz *start)
{
    if (i <= 0) {
        *start = 0;
        return -1;
    }
    iz j = i - 1;
    for (i32 k = 0; k < 3 && j > 0 && (s[j]&0xc0) == 0x80; k++, j--) {}
    iz end = j;
    i32 r = utf8decode(s, &end);
    if (end != i) {
        j = i - 1;
        r = s[j];
    }
    *start = j;
    return r;
}


// Dynamic arrays

template<typename T>
struct Slice {
    T *data = {};
    iz len  = {};
    iz cap  = {};

    T &operator[](iz i)
    {
        assert(i >= 0 && i < len);
        return data[i];
    }
};

template<typename T>
[[gnu::noinline]] static Slice<T> pushgrow(Arena *a, Slice<T> s)
{
    if (!s.data || (byte *)(s.data+s.cap) != a->beg) {
        T *data = allocraw<T>(a, s.cap);
        for (iz i = 0; i < s.len; i++) {
            data[i] = s.data[i];
        }
        s.data = data;
    }
    iz extend = s.cap ? s.cap : 8;
    alloc<T>(a, extend);
    s.cap += extend;
    return s;
}

// Inline but for growing: every argument of every command comes here.
template<typename T>
[[gnu::always_inline]] static inline Slice<T> push(Arena *a, Slice<T> s, T v)
{
    if (s.len == s.cap) s = pushgrow(a, s);
    s.data[s.len++] = v;
    return s;
}


// Hash trie keyed by strings. With a null arena, lookup only.

template<typename V>
struct Map {
    Map *child[4];
    Str  key;
    V    val;
};

template<typename V>
static V *upsert(Map<V> **m, Str key, Arena *a)
{
    for (u64 h = hash(key); *m; h <<= 2) {
        if ((*m)->key == key) {
            return &(*m)->val;
        }
        m = &(*m)->child[h>>62];
    }
    if (!a) {
        return 0;
    }
    *m = alloc<Map<V>>(a);
    (*m)->key = key;
    return &(*m)->val;
}


// Output buffers: appending grows in the arena, in place when possible.

struct Buf {
    u8    *data = {};
    iz     len  = {};
    iz     cap  = {};
    Arena *a    = {};

    Buf() = default;
    Buf(Arena *a, iz cap = 1<<12) : data{allocbytes(a, cap)}, cap{cap}, a{a} {}
};

static void reserve(Buf *b, iz need)
{
    if (b->cap - b->len >= need) {
        return;
    }
    Arena *a = b->a;
    iz extend = b->cap > need ? b->cap : need;
    if ((byte *)(b->data+b->cap) == a->beg) {
        allocbytes(a, extend);
    } else {
        u8 *data = allocbytes(a, b->cap+extend);
        copybytes(data, b->data, b->len);
        b->data = data;
    }
    b->cap += extend;
}

static void print(Buf *b, Str s)
{
    reserve(b, s.len);
    copybytes(b->data+b->len, s.data, s.len);
    b->len += s.len;
}

static void putbyte(Buf *b, u8 c)
{
    reserve(b, 1);
    b->data[b->len++] = c;
}

static void print(Buf *b, i64 v)
{
    u8  tmp[32];
    u8 *end = tmp + countof(tmp);
    u8 *beg = end;
    i64 t   = v<0 ? v : -v;
    do {
        *--beg = (u8)('0' - t%10);
    } while (t /= 10);
    if (v < 0) {
        *--beg = '-';
    }
    print(b, span(beg, end));
}

// Zero-padded decimal of at least width digits.
static void printpad(Buf *b, i64 v, i32 width)
{
    i64 limit = 1;
    for (i32 i = 1; i < width; i++) {
        limit *= 10;
        if (v < limit) putbyte(b, '0');
    }
    print(b, v);
}

static void printhex(Buf *b, u64 v, i32 digits)
{
    for (i32 i = digits-1; i >= 0; i--) {
        putbyte(b, "0123456789abcdef"[v>>(4*i) & 15]);
    }
}

// Escape & < > for HTML text content.
static void printhtml(Buf *b, Str s)
{
    iz last = 0;
    for (iz i = 0; i < s.len; i++) {
        Str rep = {};
        switch (s[i]) {
        case '&': rep = "&amp;"; break;
        case '<': rep = "&lt;";  break;
        case '>': rep = "&gt;";  break;
        default: continue;
        }
        print(b, span(s.data+last, s.data+i));
        print(b, rep);
        last = i + 1;
    }
    print(b, cuthead(s, last));
}

// Escape & < > " for double-quoted HTML attributes.
static void printattr(Buf *b, Str s)
{
    iz last = 0;
    for (iz i = 0; i < s.len; i++) {
        Str rep = {};
        switch (s[i]) {
        case '&': rep = "&amp;";  break;
        case '<': rep = "&lt;";   break;
        case '>': rep = "&gt;";   break;
        case '"': rep = "&quot;"; break;
        default: continue;
        }
        print(b, span(s.data+last, s.data+i));
        print(b, rep);
        last = i + 1;
    }
    print(b, cuthead(s, last));
}

static Str finish(Buf *b)
{
    return {b->data, b->len};
}


// Stable merge sort

template<typename T, typename Less>
static void sort(T *a, iz n, Less less, Arena scratch)
{
    if (n < 2) return;
    // Directory listings often arrive sorted or reversed. Only reverse
    // a strictly decreasing sequence, so ties retain their input order.
    b32 desc = less(a+1, a);
    iz end = 2;
    while (end<n && less(a+end, a+end-1)==desc) end++;
    if (end == n) {
        if (desc) {
            for (iz i = 0; i < n/2; i++) {
                T t = a[i];
                a[i] = a[n-1-i];
                a[n-1-i] = t;
            }
        }
        return;
    }
    // Insertion sort small runs, then alternate the merge destination.
    enum { RUN = 12 };
    for (iz lo = 0; lo < n; lo += RUN) {
        for (iz i = lo+1; i<n && i<lo+RUN; i++) {
            T v = a[i];
            iz j = i;
            while (j>lo && less(&v, a+j-1)) {
                a[j] = a[j-1];
                j--;
            }
            a[j] = v;
        }
    }
    if (n <= RUN) return;
    T *out = a;
    T *tmp = alloc<T>(&scratch, n);
    for (iz width = RUN; width < n; width *= 2) {
        for (iz lo = 0; lo < n; lo += 2*width) {
            iz mid = lo+width < n ? lo+width : n;
            iz hi  = lo+2*width < n ? lo+2*width : n;
            iz i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                tmp[k++] = less(a+j, a+i) ? a[j++] : a[i++];
            }
            while (i < mid) tmp[k++] = a[i++];
            while (j < hi)  tmp[k++] = a[j++];
        }
        T *t = a;
        a = tmp;
        tmp = t;
    }
    if (a != out) copybytes(out, a, n*(iz)sizeof(T));
}
