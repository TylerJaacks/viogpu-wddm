/*
 * viogpu7um: the little of a C runtime the driver needs (it links only
 * kernel32), plus logging.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "v7um.h"
#include <intrin.h>

int _fltused = 0;

#pragma function(memset, memcpy, memmove, memcmp)

/*
 * The compiler emits calls to these for struct copies and zeroing. clang
 * turns the __stosb/__movsb intrinsics back into memset/memcpy calls, which
 * here would recurse, so it gets inline asm; MSVC has no x64 inline asm and
 * keeps the intrinsics as rep stosb/movsb.
 */
#if defined(__clang__)
#define V7_STOSB(d, c, n) __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory")
#define V7_MOVSB(d, s, n) __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory")
#else
#define V7_STOSB(d, c, n) __stosb((unsigned char *)(d), (unsigned char)(c), (n))
#define V7_MOVSB(d, s, n) __movsb((unsigned char *)(d), (const unsigned char *)(s), (n))
#endif

void *__cdecl memset(void *d, int c, size_t n)
{
    void *r = d;
    V7_STOSB(d, c, n);
    return r;
}

void *__cdecl memcpy(void *d, const void *s, size_t n)
{
    void *r = d;
    V7_MOVSB(d, s, n);
    return r;
}

void *__cdecl memmove(void *d, const void *s, size_t n)
{
    unsigned char *dp = (unsigned char *)d;
    const unsigned char *sp = (const unsigned char *)s;
    if (dp == sp || n == 0)
        return d;
    if (dp < sp || dp >= sp + n)
    {
        V7_MOVSB(dp, sp, n);
    }
    else
    {
        /* Overlapping with the destination above: copy backwards, through
         * a volatile pointer so the loop is not turned into a memmove call. */
        volatile unsigned char *vd = dp;
        while (n--)
            vd[n] = sp[n];
    }
    return d;
}

int __cdecl memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    for (volatile size_t i = 0; i < n; i++)
        if (x[i] != y[i])
            return x[i] < y[i] ? -1 : 1;
    return 0;
}

/* 16-byte aligned, as the Direct3D runtime's SSE code expects of the
 * memory it locks (its software vertex pipeline uses aligned loads). The
 * process heap aligns to 16 on x64 but only to 8 on x86. */
void *v7_alloc(SIZE_T size)
{
#ifdef _WIN64
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1);
#else
    BYTE *raw = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size + 16);
    if (!raw)
        return NULL;
    BYTE *p = (BYTE *)(((ULONG_PTR)raw + 16) & ~(ULONG_PTR)15); /* 8..16 bytes in */
    ((void **)p)[-1] = raw;
    return p;
#endif
}

void v7_free(void *p)
{
    if (!p)
        return;
#ifdef _WIN64
    HeapFree(GetProcessHeap(), 0, p);
#else
    HeapFree(GetProcessHeap(), 0, ((void **)p)[-1]);
#endif
}

/* ------------------------------------------------------------------ */
/* Math. Shader precision in D3D9 is loose (about 22 bits for the       */
/* transcendental ops), which these meet.                               */
/* ------------------------------------------------------------------ */

float v7_floor(float x)
{
    if (!(x > -8388608.0f && x < 8388608.0f))
        return x; /* already integral, or NaN */
    int i = (int)x;
    float f = (float)i;
    return f > x ? f - 1.0f : f;
}

float v7_frac(float x)
{
    return x - v7_floor(x);
}

float v7_sqrt(float x)
{
    return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x)));
}

float v7_exp2(float x)
{
    if (x > 127.0f)
        return 3.4e38f * 10.0f; /* inf */
    if (x < -126.0f)
        return 0.0f;
    float fi = v7_floor(x);
    float f = x - fi; /* [0,1) */
    /* 2^f on [0,1): minimax polynomial, rel. error ~2e-7 */
    float p = 1.0f + f * (0.69314718f + f * (0.24022652f + f * (0.05550411f + f * (0.00961813f + f * (0.00133336f + f * 0.00015404f)))));
    union { float f; int i; } u;
    u.i = ((int)fi + 127) << 23;
    return p * u.f;
}

float v7_log2(float x)
{
    if (x <= 0.0f)
        return x == 0.0f ? -3.4e38f * 10.0f : 0.0f / 0.0f;
    union { float f; int i; } u;
    u.f = x;
    int e = ((u.i >> 23) & 0xFF) - 127;
    u.i = (u.i & 0x007FFFFF) | 0x3F800000; /* m in [1,2) */
    float m = u.f;
    if (m > 1.41421356f)
    {
        m *= 0.5f;
        e++;
    }
    /* log2(m) for m in [0.707,1.414) via atanh series: s=(m-1)/(m+1) */
    float s = (m - 1.0f) / (m + 1.0f);
    float s2 = s * s;
    float l = s * (2.0f + s2 * (0.6666666667f + s2 * (0.4f + s2 * (0.2857142857f + s2 * (0.2222222222f + s2 * 0.1818181818f)))));
    return (float)e + l * 1.44269504f;
}

float v7_pow(float x, float y)
{
    if (y == 0.0f)
        return 1.0f;
    if (x == 0.0f)
        return 0.0f;
    return v7_exp2(y * v7_log2(v7_abs(x)));
}

static float sin_poly(float x) /* x in [-pi, pi] */
{
    /* reduce to [-pi/2, pi/2] */
    const float PI = 3.14159265f;
    if (x > PI * 0.5f)
        x = PI - x;
    else if (x < -PI * 0.5f)
        x = -PI - x;
    float x2 = x * x;
    return x * (1.0f + x2 * (-0.16666667f + x2 * (0.0083333310f + x2 * (-0.00019840874f + x2 * 2.7525562e-6f))));
}

float v7_sin(float x)
{
    const float TWO_PI = 6.28318531f, INV = 0.159154943f;
    x = x - TWO_PI * v7_floor(x * INV + 0.5f); /* [-pi, pi) */
    return sin_poly(x);
}

float v7_cos(float x)
{
    return v7_sin(x + 1.57079633f);
}

float v7_half_to_float(USHORT h)
{
    union { float f; UINT u; } r;
    UINT s = (h >> 15) & 1, e = (h >> 10) & 0x1F, m = h & 0x3FF;
    if (e == 0)
    {
        if (m == 0)
        {
            r.u = s << 31;
            return r.f;
        }
        /* subnormal */
        float v = (float)m * (1.0f / 16777216.0f);
        return s ? -v : v;
    }
    if (e == 31)
    {
        r.u = (s << 31) | 0x7F800000 | (m << 13);
        return r.f;
    }
    r.u = (s << 31) | ((e - 15 + 127) << 23) | (m << 13);
    return r.f;
}

USHORT v7_float_to_half(float f)
{
    union { float f; UINT u; } v;
    v.f = f;
    UINT s = (v.u >> 16) & 0x8000;
    int e = (int)((v.u >> 23) & 0xFF) - 127 + 15;
    UINT m = v.u & 0x7FFFFF;
    if (((v.u >> 23) & 0xFF) == 0xFF)
        return (USHORT)(s | 0x7C00 | (m ? 0x200 : 0));
    if (e >= 31)
        return (USHORT)(s | 0x7C00);
    if (e <= 0)
    {
        if (e < -10)
            return (USHORT)s;
        m |= 0x800000;
        return (USHORT)(s | (m >> (14 - e)));
    }
    return (USHORT)(s | (e << 10) | (m >> 13));
}

/* ------------------------------------------------------------------ */
/* printf subset: %d %i %u %x %X %p %s %c %f %%, with l/ll/I64/z sizes */
/* ------------------------------------------------------------------ */

static void put(char *buf, int size, int *pos, char c)
{
    if (*pos < size - 1)
        buf[*pos] = c;
    (*pos)++;
}

static void put_num(char *buf, int size, int *pos, unsigned long long v, int base, int upper, int neg, int width, char pad)
{
    char tmp[32];
    int n = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    do
    {
        tmp[n++] = digits[v % base];
        v /= base;
    } while (v && n < 30);
    if (neg)
        tmp[n++] = '-';
    while (n < width)
        tmp[n++] = pad;
    while (n)
        put(buf, size, pos, tmp[--n]);
}

int v7_vsnprintf(char *buf, int size, const char *fmt, va_list ap)
{
    int pos = 0;
    for (; *fmt; fmt++)
    {
        if (*fmt != '%')
        {
            put(buf, size, &pos, *fmt);
            continue;
        }
        fmt++;
        char pad = ' ';
        int width = 0, prec = -1;
        if (*fmt == '0')
        {
            pad = '0';
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9')
            width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.')
        {
            fmt++;
            prec = 0;
            while (*fmt >= '0' && *fmt <= '9')
                prec = prec * 10 + (*fmt++ - '0');
        }
        int lng = 0;
        while (*fmt == 'l' || *fmt == 'z' || *fmt == 'I' || *fmt == '6' || *fmt == '4')
        {
            if (*fmt == 'l' || *fmt == 'z')
                lng++;
            if (*fmt == '6')
                lng = 2;
            fmt++;
        }
        switch (*fmt)
        {
            case 'd':
            case 'i':
                {
                    long long v = lng >= 2 ? va_arg(ap, long long) : (lng == 1 ? (long long)va_arg(ap, long) : va_arg(ap, int));
                    put_num(buf, size, &pos, v < 0 ? (unsigned long long)-v : (unsigned long long)v, 10, 0, v < 0, width, pad);
                    break;
                }
            case 'u':
            case 'x':
            case 'X':
                {
                    unsigned long long v = lng >= 2 ? va_arg(ap, unsigned long long)
                                                    : (lng == 1 ? (unsigned long long)va_arg(ap, unsigned long) : va_arg(ap, unsigned int));
                    put_num(buf, size, &pos, v, *fmt == 'u' ? 10 : 16, *fmt == 'X', 0, width, pad);
                    break;
                }
            case 'p':
                put_num(buf, size, &pos, (unsigned long long)va_arg(ap, void *), 16, 0, 0, 16, '0');
                break;
            case 'c':
                put(buf, size, &pos, (char)va_arg(ap, int));
                break;
            case 's':
                {
                    const char *s = va_arg(ap, const char *);
                    if (!s)
                        s = "(null)";
                    while (*s)
                        put(buf, size, &pos, *s++);
                    break;
                }
            case 'f':
                {
                    double d = va_arg(ap, double);
                    if (prec < 0)
                        prec = 3;
                    if (d != d)
                    {
                        put(buf, size, &pos, 'n');
                        put(buf, size, &pos, 'a');
                        put(buf, size, &pos, 'n');
                        break;
                    }
                    int neg = d < 0;
                    if (neg)
                        d = -d;
                    if (d > 1e18)
                    {
                        if (neg)
                            put(buf, size, &pos, '-');
                        put(buf, size, &pos, 'i');
                        put(buf, size, &pos, 'n');
                        put(buf, size, &pos, 'f');
                        break;
                    }
                    double scale = 1;
                    for (int i = 0; i < prec; i++)
                        scale *= 10;
                    unsigned long long whole = (unsigned long long)(d * scale + 0.5);
                    unsigned long long ip = whole / (unsigned long long)scale;
                    unsigned long long fp = whole % (unsigned long long)scale;
                    put_num(buf, size, &pos, ip, 10, 0, neg, 0, ' ');
                    if (prec)
                    {
                        put(buf, size, &pos, '.');
                        put_num(buf, size, &pos, fp, 10, 0, 0, prec, '0');
                    }
                    break;
                }
            case '%':
                put(buf, size, &pos, '%');
                break;
            default:
                put(buf, size, &pos, '?');
                break;
        }
    }
    if (size > 0)
        buf[pos < size ? pos : size - 1] = 0;
    return pos;
}

/* ------------------------------------------------------------------ */
/* Logging: through the KMD's escape when a device exists (the line    */
/* lands on the debug port with the kernel's own messages), and to the  */
/* debugger always.                                                      */
/* ------------------------------------------------------------------ */

int g_v7LogLevel = 1;

int v7_vsnprintf_buf(char *buf, int size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = v7_vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n < size ? n : size - 1;
}

/* D3DKMT structures (d3dkmthk.h), declared here to keep to the SDK headers. */
typedef struct
{
    WCHAR DeviceName[32];
    UINT hAdapter;
    LUID AdapterLuid;
    UINT VidPnSourceId;
} V7KMT_OPENADAPTERFROMGDIDISPLAYNAME;

typedef struct
{
    UINT hAdapter;
    UINT hDevice;
    UINT Type; /* D3DKMT_ESCAPE_DRIVERPRIVATE = 0 */
    UINT Flags;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
    UINT hContext;
} V7KMT_ESCAPE;

typedef LONG(APIENTRY *PFN_OPENADAPTER)(V7KMT_OPENADAPTERFROMGDIDISPLAYNAME *);
typedef LONG(APIENTRY *PFN_ESCAPE)(const V7KMT_ESCAPE *);

static PFN_ESCAPE g_kmtEscape;
static UINT g_kmtAdapter;
static volatile LONG g_kmtState; /* 0 untried, 1 ready, 2 unavailable */

static BOOL kmt_ready(void)
{
    if (g_kmtState == 1)
        return TRUE;
    if (g_kmtState == 2)
        return FALSE;
    HMODULE gdi = LoadLibraryA("gdi32.dll");
    PFN_OPENADAPTER open = gdi ? (PFN_OPENADAPTER)GetProcAddress(gdi, "D3DKMTOpenAdapterFromGdiDisplayName") : NULL;
    g_kmtEscape = gdi ? (PFN_ESCAPE)GetProcAddress(gdi, "D3DKMTEscape") : NULL;
    if (open && g_kmtEscape)
    {
        V7KMT_OPENADAPTERFROMGDIDISPLAYNAME o;
        static const WCHAR name[] = L"\\\\.\\DISPLAY1";
        memset(&o, 0, sizeof(o));
        memcpy(o.DeviceName, name, sizeof(name));
        if (open(&o) >= 0)
        {
            g_kmtAdapter = o.hAdapter;
            g_kmtState = 1;
            return TRUE;
        }
    }
    g_kmtState = 2;
    return FALSE;
}

void v7_log(V7Device *dev, const char *fmt, ...)
{
    struct
    {
        USHORT Type;
        USHORT Len;
        char Text[500];
    } msg;
    (void)dev;
    va_list ap;
    va_start(ap, fmt);
    int n = v7_vsnprintf(msg.Text, sizeof(msg.Text), fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(msg.Text) - 1)
        n = sizeof(msg.Text) - 1;
    while (n > 0 && (msg.Text[n - 1] == '\n' || msg.Text[n - 1] == '\r'))
        msg.Text[--n] = 0;

    /* Through the KMD to the debug port, with the process id. */
    if (kmt_ready())
    {
        char line[500];
        int k = 0;
        {
            DWORD id = GetCurrentProcessId();
            char tmp[12];
            int t = 0;
            do
            {
                tmp[t++] = (char)('0' + id % 10);
                id /= 10;
            } while (id && t < 11);
            line[k++] = '[';
            while (t)
                line[k++] = tmp[--t];
            line[k++] = ']';
            line[k++] = ' ';
        }
        for (int i = 0; i < n && k < (int)sizeof(line) - 1; i++)
            line[k++] = msg.Text[i];
        msg.Type = 0x700;
        msg.Len = (USHORT)k;
        memcpy(msg.Text, line, k);
        msg.Text[k] = 0;
        V7KMT_ESCAPE e;
        memset(&e, 0, sizeof(e));
        e.hAdapter = g_kmtAdapter;
        e.pPrivateDriverData = &msg;
        e.PrivateDriverDataSize = 4 + k + 1;
        g_kmtEscape(&e);
        return;
    }
    char line[520];
    int k = 0;
    const char *p = "viogpu7um: ";
    while (*p)
        line[k++] = *p++;
    for (int i = 0; i < n && k < 516; i++)
        line[k++] = msg.Text[i];
    line[k++] = '\n';
    line[k] = 0;
    OutputDebugStringA(line);
}

#if defined(_M_IX86)
/* ------------------------------------------------------------------ */
/* 32-bit x86: the compiler's 64-bit division helpers, which the C      */
/* runtime would supply. MSVC's convention: both operands on the stack, */
/* the callee pops them (16 bytes), the result in EDX:EAX.               */
/* ------------------------------------------------------------------ */

unsigned long long __cdecl v7_udiv64(unsigned long long n, unsigned long long d)
{
    unsigned long long q = 0, r = 0;
    if (!d)
        return 0;
    for (int i = 63; i >= 0; i--)
    {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d)
        {
            r -= d;
            q |= 1ull << i;
        }
    }
    return q;
}

long long __cdecl v7_sdiv64(long long n, long long d)
{
    int neg = (n < 0) != (d < 0);
    unsigned long long q = v7_udiv64(n < 0 ? 0 - (unsigned long long)n : (unsigned long long)n,
                                     d < 0 ? 0 - (unsigned long long)d : (unsigned long long)d);
    return neg ? -(long long)q : (long long)q;
}

#if defined(__clang__)
/* Push the four argument dwords again (n lo/hi, d lo/hi) for the cdecl helper. */
__asm__(".text\n"
        ".att_syntax prefix\n"
        ".globl __aulldiv\n"
        "__aulldiv:\n"
        "    pushl 16(%esp)\n"
        "    pushl 16(%esp)\n"
        "    pushl 16(%esp)\n"
        "    pushl 16(%esp)\n"
        "    call _v7_udiv64\n"
        "    addl $16, %esp\n"
        "    ret $16\n"
        ".globl __alldiv\n"
        "__alldiv:\n"
        "    pushl 16(%esp)\n"
        "    pushl 16(%esp)\n"
        "    pushl 16(%esp)\n"
        "    pushl 16(%esp)\n"
        "    call _v7_sdiv64\n"
        "    addl $16, %esp\n"
        "    ret $16\n"
        ".intel_syntax noprefix\n");
#else /* MSVC */
__declspec(naked) void __cdecl _aulldiv(void)
{
    __asm {
        push dword ptr [esp + 16]
        push dword ptr [esp + 16]
        push dword ptr [esp + 16]
        push dword ptr [esp + 16]
        call v7_udiv64
        add esp, 16
        ret 16
    }
}

__declspec(naked) void __cdecl _alldiv(void)
{
    __asm {
        push dword ptr [esp + 16]
        push dword ptr [esp + 16]
        push dword ptr [esp + 16]
        push dword ptr [esp + 16]
        call v7_sdiv64
        add esp, 16
        ret 16
    }
}
#endif
#endif
