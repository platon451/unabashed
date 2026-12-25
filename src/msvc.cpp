// What cl.exe lacks of the GCC dialect the core is written in: builtins,
// atomics, attributes and inline assembly. Included by base.cpp after its
// types, and only for cl.exe (UB_MSVC); clang-cl speaks GCC's dialect.
// The assembly half is msvc_amd64.asm.
// This is free and unencumbered software released into the public domain.

// [[gnu::noinline]] becomes [[msvc::noinline]]. cl.exe ignores the
// attributes it does not know, and inlining would grow the recursive
// frames that these keep small.
#define gnu            msvc
#define always_inline  forceinline

// cl.exe does not say whether it optimizes: an /Od build must define
// UB_UNOPTIMIZED, for STACKSCALE.
#if !UB_UNOPTIMIZED && !defined(__OPTIMIZE__)
#  define __OPTIMIZE__ 1
#endif

extern "C" {
void *memcpy(void *, void const *, uz);
void *memmove(void *, void const *, uz);
void *memset(void *, i32, uz);
i32   memcmp(void const *, void const *, uz);

// As intrin.h declares them, so that a host may include it as well
long          _InterlockedExchange(long volatile *, long);
long          _InterlockedCompareExchange(long volatile *, long, long);
long          _InterlockedExchangeAdd(long volatile *, long);
long          _InterlockedOr(long volatile *, long);
long          _InterlockedAnd(long volatile *, long);
__int64       _InterlockedExchange64(__int64 volatile *, __int64);
__int64       _InterlockedCompareExchange64(__int64 volatile *, __int64, __int64);
__int64       _InterlockedExchangeAdd64(__int64 volatile *, __int64);
__int64       _InterlockedOr64(__int64 volatile *, __int64);
__int64       _InterlockedAnd64(__int64 volatile *, __int64);
unsigned char _BitScanForward64(unsigned long *, unsigned __int64);
unsigned char _BitScanReverse64(unsigned long *, unsigned __int64);
unsigned __int64 _byteswap_uint64(unsigned __int64);
unsigned __int64 __readgsqword(unsigned long);
void          __movsb(unsigned char *, unsigned char const *, size_t);
void          __stosb(unsigned char *, unsigned char, size_t);
void         *_AddressOfReturnAddress();
void          _ReadWriteBarrier();
__declspec(noreturn) void __fastfail(unsigned int);
}
#pragma intrinsic(_InterlockedExchange, _InterlockedCompareExchange)
#pragma intrinsic(_InterlockedExchangeAdd, _InterlockedOr, _InterlockedAnd)
#pragma intrinsic(_InterlockedExchange64, _InterlockedCompareExchange64)
#pragma intrinsic(_InterlockedExchangeAdd64, _InterlockedOr64, _InterlockedAnd64)
#pragma intrinsic(_BitScanForward64, _BitScanReverse64, _byteswap_uint64)
#pragma intrinsic(__readgsqword, __movsb, __stosb)
#pragma intrinsic(_AddressOfReturnAddress, _ReadWriteBarrier, __fastfail)

#define __builtin_memcpy         memcpy
#define __builtin_memmove        memmove
#define __builtin_memset         memset
#define __builtin_memcmp         memcmp
#define __builtin_bswap64        _byteswap_uint64
#define __builtin_unreachable()  __assume(0)
#define __builtin_trap()         __fastfail(7)  // FAST_FAIL_FATAL_APP_EXIT
#define __builtin_offsetof(t, m) ((uz)&reinterpret_cast<char const volatile &>(((t *)0)->m))
// Not the frame's own address, but a fixed place in it
#define __builtin_frame_address(n)  _AddressOfReturnAddress()

// As the builtins, undefined for zero.
static __forceinline i32 __builtin_ctzll(u64 v)
{
    unsigned long i;
    _BitScanForward64(&i, v);
    return (i32)i;
}

static __forceinline i32 __builtin_clzll(u64 v)
{
    unsigned long i;
    _BitScanReverse64(&i, v);
    return 63 - (i32)i;
}

static __forceinline i32 __builtin_clz(u32 v)
{
    return __builtin_clzll(v) - 32;
}

// Signed 64-bit only, all that is used (fakes.cpp). True on overflow,
// with the wrapped result stored.
static inline bool __builtin_add_overflow(i64 a, i64 b, i64 *r)
{
    i64 s = (i64)((u64)a + (u64)b);
    *r = s;
    return ((a ^ s) & (b ^ s)) < 0;
}

static inline bool __builtin_mul_overflow(i64 a, i64 b, i64 *r)
{
    i64 const min = (i64)((u64)1<<63);
    i64 p = (i64)((u64)a * (u64)b);
    *r = p;
    if (!a || !b) return 0;
    if ((a==-1 && b==min) || (b==-1 && a==min)) return 1;
    return p/b != a;
}

// Atomics on 4 and 8 byte objects. The interlocked operations are full
// barriers whatever order is asked for. Aligned loads and stores are
// atomic on x64 and ordered by the processor, so that loads, and stores
// short of SEQ_CST, need hold back only the compiler.
#define __ATOMIC_RELAXED  0
#define __ATOMIC_ACQUIRE  2
#define __ATOMIC_RELEASE  3
#define __ATOMIC_SEQ_CST  5

template<typename T>
static __forceinline T __atomic_load_n(T const *p, i32)
{
    static_assert(sizeof(T)==4 || sizeof(T)==8);
    T v = *(T const volatile *)p;
    _ReadWriteBarrier();
    return v;
}

template<typename T, typename V>
static __forceinline T __atomic_exchange_n(T *p, V v, i32)
{
    static_assert(sizeof(T)==4 || sizeof(T)==8);
    if constexpr (sizeof(T) == 4) {
        return (T)_InterlockedExchange((long volatile *)p, (long)(T)v);
    } else {
        return (T)_InterlockedExchange64((__int64 volatile *)p, (__int64)(T)v);
    }
}

template<typename T, typename V>
static __forceinline void __atomic_store_n(T *p, V v, i32 order)
{
    static_assert(sizeof(T)==4 || sizeof(T)==8);
    if (order == __ATOMIC_SEQ_CST) {
        __atomic_exchange_n(p, v, order);
    } else {
        _ReadWriteBarrier();
        *(T volatile *)p = (T)v;
    }
}

template<typename T, typename V>
static __forceinline bool __atomic_compare_exchange_n(T *p, T *want, V v, bool, i32, i32)
{
    static_assert(sizeof(T)==4 || sizeof(T)==8);
    T had;
    if constexpr (sizeof(T) == 4) {
        had = (T)_InterlockedCompareExchange((long volatile *)p, (long)(T)v, (long)*want);
    } else {
        had = (T)_InterlockedCompareExchange64((__int64 volatile *)p, (__int64)(T)v,
                                               (__int64)*want);
    }
    if (had == *want) return 1;
    *want = had;
    return 0;
}

template<typename T, typename V>
static __forceinline T __atomic_fetch_add(T *p, V v, i32)
{
    static_assert(sizeof(T)==4 || sizeof(T)==8);
    if constexpr (sizeof(T) == 4) {
        return (T)_InterlockedExchangeAdd((long volatile *)p, (long)(T)v);
    } else {
        return (T)_InterlockedExchangeAdd64((__int64 volatile *)p, (__int64)(T)v);
    }
}

template<typename T, typename V>
static __forceinline T __atomic_add_fetch(T *p, V v, i32 order)
{
    return (T)(__atomic_fetch_add(p, v, order) + (T)v);
}

template<typename T, typename V>
static __forceinline T __atomic_fetch_or(T *p, V v, i32)
{
    static_assert(sizeof(T)==4 || sizeof(T)==8);
    if constexpr (sizeof(T) == 4) {
        return (T)_InterlockedOr((long volatile *)p, (long)(T)v);
    } else {
        return (T)_InterlockedOr64((__int64 volatile *)p, (__int64)(T)v);
    }
}

template<typename T, typename V>
static __forceinline T __atomic_and_fetch(T *p, V v, i32)
{
    static_assert(sizeof(T)==4 || sizeof(T)==8);
    if constexpr (sizeof(T) == 4) {
        return (T)(_InterlockedAnd((long volatile *)p, (long)(T)v) & (long)(T)v);
    } else {
        return (T)(_InterlockedAnd64((__int64 volatile *)p, (__int64)(T)v) & (__int64)(T)v);
    }
}
