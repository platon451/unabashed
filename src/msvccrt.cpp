// The memory functions for the cl.exe build of the executable, which
// links no CRT: main_win32.cpp's, without inline assembly. cl.exe expands
// memcpy in place only while it is an intrinsic, which it cannot be where
// it is defined, so that these copy by plain loads and stores (cl.exe has
// no type-based alias analysis, and x64 no alignment to keep).
// This is free and unencumbered software released into the public domain.
#pragma function(memcpy, memmove, memset, memcmp)

extern "C" i32 _fltused = 0;  // referenced by objects that use floating point

extern "C" void *memcpy(void *dst, void const *src, uz len)
{
    u8 *d = (u8 *)dst;
    u8 const *s = (u8 const *)src;
    if (len <= 32) {
        if (len >= 16) {
            u64 a = *(u64 *)s,          b = *(u64 *)(s+8);
            u64 y = *(u64 *)(s+len-16), z = *(u64 *)(s+len-8);
            *(u64 *)d          = a;
            *(u64 *)(d+8)      = b;
            *(u64 *)(d+len-16) = y;
            *(u64 *)(d+len-8)  = z;
        } else if (len >= 8) {
            u64 a = *(u64 *)s, b = *(u64 *)(s+len-8);
            *(u64 *)d         = a;
            *(u64 *)(d+len-8) = b;
        } else if (len >= 4) {
            u32 a = *(u32 *)s, b = *(u32 *)(s+len-4);
            *(u32 *)d         = a;
            *(u32 *)(d+len-4) = b;
        } else if (len) {
            u8 a = s[0], b = s[len>>1], c = s[len-1];
            d[0] = a;
            d[len>>1] = b;
            d[len-1] = c;
        }
        return dst;
    }
    __movsb(d, s, len);
    return dst;
}

extern "C" void *memset(void *dst, i32 c, uz len)
{
    u8 *d = (u8 *)dst;
    if (len <= 32) {
        u64 v = 0x0101010101010101ull * (u8)c;
        if (len >= 16) {
            *(u64 *)d          = v;
            *(u64 *)(d+8)      = v;
            *(u64 *)(d+len-16) = v;
            *(u64 *)(d+len-8)  = v;
        } else if (len >= 8) {
            *(u64 *)d         = v;
            *(u64 *)(d+len-8) = v;
        } else if (len >= 4) {
            *(u32 *)d         = (u32)v;
            *(u32 *)(d+len-4) = (u32)v;
        } else if (len) {
            d[0] = d[len>>1] = d[len-1] = (u8)c;
        }
        return dst;
    }
    __stosb(d, (u8)c, len);
    return dst;
}

// volatile: no loop here may become a call to the function it is in.
extern "C" void *memmove(void *dst, void const *src, uz len)
{
    u8 volatile *d = (u8 *)dst;
    u8 const    *s = (u8 const *)src;
    if ((uz)d-(uz)s >= len) {  // also where dst comes first
        return memcpy(dst, src, len);
    }
    uz i = len;
    for (; i >= 8; i -= 8) {
        *(u64 volatile *)(d+i-8) = *(u64 *)(s+i-8);
    }
    for (; i; i--) {
        d[i-1] = s[i-1];
    }
    return dst;
}

extern "C" i32 memcmp(void const *a, void const *b, uz len)
{
    u8 const *x = (u8 const *)a;
    u8 const *y = (u8 const *)b;
    uz i = 0;
    for (; len-i >= 8; i += 8) {
        u64 p = *(u64 *)(x+i);
        u64 q = *(u64 *)(y+i);
        if (p != q) {
            return _byteswap_uint64(p)<_byteswap_uint64(q) ? -1 : 1;
        }
    }
    for (; i < len; i++) {
        if (x[i] != y[i]) {
            return x[i] - y[i];
        }
    }
    return 0;
}
