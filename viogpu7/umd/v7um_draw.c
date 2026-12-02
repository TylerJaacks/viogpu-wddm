/*
 * viogpu7um: the software pipeline -- texture sampling, vertex fetch and
 * processing, clipping, rasterization in 2x2 quads, the fixed-function
 * fallbacks, depth/stencil, blending; also clears and blits.
 *
 * Rasterization follows Direct3D 9: pixel centres on integer coordinates,
 * the top-left fill rule, perspective-correct attribute interpolation.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "v7um.h"

#define NSLOT 16     /* varying slots a vertex carries */
#define CLIPMAX 24   /* vertices of a clipped polygon */

typedef struct Vert
{
    float Pos[4];  /* clip space */
    float Scr[4];  /* screen x, y, z, 1/w */
    float Var[NSLOT][4];
    UINT Out;      /* clip outcodes */
} Vert;

/* Per-draw state, kept per device so the big arrays are not on the stack. */
typedef struct Ctx
{
    V7Device *Dev;
    V7Exec Ex;       /* shader registers */
    float VSConst[256][4];
    float PSConst[224][4];
    int VSConstI[16][4], PSConstI[16][4];
    BOOL VSConstB[16], PSConstB[16];

    /* targets */
    int NRT;
    BYTE *RTPtr[4];
    UINT RTPitch[4];
    D3DDDIFORMAT RTFmt[4];
    UINT RTMask[4];
    BYTE *DSPtr;
    UINT DSPitch;
    D3DDDIFORMAT DSFmt;
    int X0, Y0, X1, Y1; /* clip rectangle, exclusive */
    float VpX, VpY, VpW, VpH, MinZ, MaxZ;

    /* vertex stage */
    BOOL FFVS, PreT, FFPS;
    int ElemReg[64];         /* decl element -> VS input register (or FF slot) */
    const BYTE *StreamBase[16];
    UINT StreamStride[16];
    UINT StreamCount[16];    /* vertices available, for bounds */
    UINT StreamDiv[16];      /* instance divisor; 0: per-vertex data */
    UINT Instance;           /* the instance being drawn */
    float WVP[4][4];

    /* varyings: slot semantics, and which slots a vertex keeps */
    V7Semantic SlotSem[NSLOT];
    int NUsed;
    int Used[NSLOT];         /* compact index -> slot */
    int PosOut;              /* vs3: output register with POSITION */
    struct
    {
        int Compact;   /* index in Vert.Var */
        int Kind;      /* 0: In[], 1: T[] */
        int Reg;
        BOOL Color;
    } PsIn[24];
    int NPsIn;
    BOOL Flat;

    /* raster state */
    BOOL ZEnable, ZWrite, StencilEnable, AlphaTest, Blend, SepAlpha, TwoSided;
    UINT ZFunc, AlphaFunc, AlphaRef;
    UINT SrcBlend, DstBlend, BlendOp, SrcBlendA, DstBlendA, BlendOpA;
    float BlendFactor[4];
    UINT Cull;
    float DepthBias, SlopeBias;
    BOOL EarlyZ;
    BOOL Wire;
    UINT ClipPlanes;        /* D3DRS_CLIPPLANEENABLE, 6 bits */
    float Plane[6][4];

    /* geometry */
    Vert *Verts;
    UINT NVerts;
    UINT VertBase; /* index of Verts[0] */
    Vert ClipA[CLIPMAX], ClipB[CLIPMAX];
    Vert Tmp[4];
} Ctx;

/* ------------------------------------------------------------------ */
/* Texture sampling                                                   */
/* ------------------------------------------------------------------ */

typedef struct Level
{
    BYTE *Ptr;
    UINT Pitch, Slice;
    int W, H, D;
    D3DDDIFORMAT Fmt;
    BOOL Block;
    const BYTE *CacheBlk;
    UINT Cache[16];
} Level;

UINT v7_tex_level_count(V7Resource *res)
{
    UINT n = res->MipLevels ? res->MipLevels : 1;
    if (n > res->SurfCount)
        n = res->SurfCount;
    return n;
}

static BOOL get_level(V7Device *dev, V7Resource *res, UINT face, UINT level, Level *L)
{
    UINT levels = v7_tex_level_count(res);
    if (level >= levels)
        level = levels - 1;
    UINT sub = face * levels + level;
    if (sub >= res->SurfCount)
        return FALSE;
    V7Surf *s = &res->Surf[sub];
    L->Ptr = v7_surf_ptr(dev, res, sub);
    if (!L->Ptr)
        return FALSE;
    L->Pitch = s->Pitch;
    L->Slice = s->SlicePitch;
    L->W = (int)s->Width;
    L->H = (int)s->Height;
    L->D = (int)(s->Depth ? s->Depth : 1);
    L->Fmt = res->Format;
    const V7FormatInfo *fi = v7_format(res->Format);
    L->Block = fi && fi->Block;
    L->CacheBlk = NULL;
    return TRUE;
}

static __forceinline int addr(int i, int n, UINT mode, BOOL *border)
{
    switch (mode)
    {
        case D3DTADDRESS_WRAP:
        default:
            i %= n;
            return i < 0 ? i + n : i;
        case D3DTADDRESS_MIRROR:
            {
                int p = i % (2 * n);
                if (p < 0)
                    p += 2 * n;
                return p < n ? p : 2 * n - 1 - p;
            }
        case D3DTADDRESS_CLAMP:
            return i < 0 ? 0 : (i >= n ? n - 1 : i);
        case D3DTADDRESS_BORDER:
            if (i < 0 || i >= n)
            {
                *border = TRUE;
                return 0;
            }
            return i;
        case D3DTADDRESS_MIRRORONCE:
            if (i < 0)
                i = -i - 1;
            return i >= n ? n - 1 : i;
    }
}

static __forceinline void texel(Level *L, int x, int y, int z, float o[4])
{
    const BYTE *base = L->Ptr + (SIZE_T)z * L->Slice;
    if (L->Block)
    {
        const BYTE *blk = base + (SIZE_T)(y >> 2) * L->Pitch + (SIZE_T)(x >> 2) * (L->Fmt == D3DDDIFMT_DXT1 ? 8 : 16);
        if (blk != L->CacheBlk)
        {
            v7_decode_block(L->Fmt, blk, L->Cache);
            L->CacheBlk = blk;
        }
        UINT p = L->Cache[(y & 3) * 4 + (x & 3)];
        o[0] = (float)((p >> 16) & 255) * (1.0f / 255.0f);
        o[1] = (float)((p >> 8) & 255) * (1.0f / 255.0f);
        o[2] = (float)(p & 255) * (1.0f / 255.0f);
        o[3] = (float)(p >> 24) * (1.0f / 255.0f);
        return;
    }
    const BYTE *row = base + (SIZE_T)y * L->Pitch;
    if (L->Fmt == D3DDDIFMT_A8R8G8B8 || L->Fmt == D3DDDIFMT_X8R8G8B8)
    {
        UINT p = ((const UINT *)row)[x];
        o[0] = (float)((p >> 16) & 255) * (1.0f / 255.0f);
        o[1] = (float)((p >> 8) & 255) * (1.0f / 255.0f);
        o[2] = (float)(p & 255) * (1.0f / 255.0f);
        o[3] = L->Fmt == D3DDDIFMT_A8R8G8B8 ? (float)(p >> 24) * (1.0f / 255.0f) : 1.0f;
        return;
    }
    v7_load_texel(L->Fmt, row, x, o);
}

typedef struct SState
{
    UINT AU, AV, AW;
    float Border[4];
} SState;

static void fetch_addr(Level *L, const SState *ss, int x, int y, int z, float o[4])
{
    BOOL b = FALSE;
    x = addr(x, L->W, ss->AU, &b);
    y = addr(y, L->H, ss->AV, &b);
    z = L->D > 1 ? addr(z, L->D, ss->AW, &b) : 0;
    if (b)
    {
        memcpy(o, ss->Border, 16);
        return;
    }
    texel(L, x, y, z, o);
}

static void sample_level(Level *L, const SState *ss, BOOL linear, float u, float v, float w, float o[4])
{
    if (!linear)
    {
        int x = (int)v7_floor(u * (float)L->W);
        int y = (int)v7_floor(v * (float)L->H);
        int z = (int)v7_floor(w * (float)L->D);
        fetch_addr(L, ss, x, y, z, o);
        return;
    }
    float fx = u * (float)L->W - 0.5f, fy = v * (float)L->H - 0.5f;
    float x0f = v7_floor(fx), y0f = v7_floor(fy);
    float ax = fx - x0f, ay = fy - y0f;
    int x0 = (int)x0f, y0 = (int)y0f;
    int zs = 1, z0 = 0;
    float az = 0.0f;
    if (L->D > 1)
    {
        float fz = w * (float)L->D - 0.5f;
        float z0f = v7_floor(fz);
        az = fz - z0f;
        z0 = (int)z0f;
        zs = 2;
    }
    float acc[4] = {0, 0, 0, 0};
    for (int k = 0; k < zs; k++)
    {
        float t00[4], t10[4], t01[4], t11[4];
        fetch_addr(L, ss, x0, y0, z0 + k, t00);
        fetch_addr(L, ss, x0 + 1, y0, z0 + k, t10);
        fetch_addr(L, ss, x0, y0 + 1, z0 + k, t01);
        fetch_addr(L, ss, x0 + 1, y0 + 1, z0 + k, t11);
        float wz = zs == 1 ? 1.0f : (k ? az : 1.0f - az);
        for (int c = 0; c < 4; c++)
        {
            float top = t00[c] + (t10[c] - t00[c]) * ax;
            float bot = t01[c] + (t11[c] - t01[c]) * ax;
            acc[c] += (top + (bot - top) * ay) * wz;
        }
    }
    memcpy(o, acc, 16);
}

static void cube_face(const float c[4], UINT *face, float *u, float *v)
{
    float x = c[0], y = c[1], z = c[2];
    float ax = v7_abs(x), ay = v7_abs(y), az = v7_abs(z);
    float sc, tc, ma;
    if (ax >= ay && ax >= az)
    {
        ma = ax;
        if (x >= 0) { *face = 0; sc = -z; tc = -y; }
        else { *face = 1; sc = z; tc = -y; }
    }
    else if (ay >= az)
    {
        ma = ay;
        if (y >= 0) { *face = 2; sc = x; tc = z; }
        else { *face = 3; sc = x; tc = -z; }
    }
    else
    {
        ma = az;
        if (z >= 0) { *face = 4; sc = x; tc = -y; }
        else { *face = 5; sc = -x; tc = -y; }
    }
    if (ma == 0.0f)
        ma = 1.0f;
    *u = (sc / ma + 1.0f) * 0.5f;
    *v = (tc / ma + 1.0f) * 0.5f;
}

static float srgb_to_linear(float c)
{
    return c <= 0.04045f ? c * (1.0f / 12.92f) : v7_pow((c + 0.055f) * (1.0f / 1.055f), 2.4f);
}

void v7_sample(V7Device *dev, UINT sampler, const float c[4][4], const float *grad, const float lod[4],
               UINT lanes, float out[4][4])
{
    V7Resource *res = sampler < V7_NUM_SAMPLERS ? dev->Tex[sampler] : NULL;
    if (!res || !res->SurfCount)
    {
        for (int l = 0; l < 4; l++)
        {
            out[l][0] = out[l][1] = out[l][2] = 0.0f;
            out[l][3] = 1.0f;
        }
        return;
    }
    const UINT *ts = dev->TSS[sampler];
    SState ss;
    ss.AU = ts[D3DDDITSS_ADDRESSU];
    ss.AV = ts[D3DDDITSS_ADDRESSV];
    ss.AW = ts[D3DDDITSS_ADDRESSW];
    UINT bc = ts[D3DDDITSS_BORDERCOLOR];
    ss.Border[0] = (float)((bc >> 16) & 255) / 255.0f;
    ss.Border[1] = (float)((bc >> 8) & 255) / 255.0f;
    ss.Border[2] = (float)(bc & 255) / 255.0f;
    ss.Border[3] = (float)(bc >> 24) / 255.0f;
    UINT magf = ts[D3DDDITSS_MAGFILTER], minf = ts[D3DDDITSS_MINFILTER], mipf = ts[D3DDDITSS_MIPFILTER];
    float lodBias = *(const float *)&ts[D3DDDITSS_MIPMAPLODBIAS];
    UINT baseLevel = ts[D3DDDITSS_MAXMIPLEVEL];
    BOOL cube = res->ResType == 1, vol = res->ResType == 2;
    UINT levels = v7_tex_level_count(res);
    if (baseLevel >= levels)
        baseLevel = levels - 1;

    Level L0;
    if (!get_level(dev, res, 0, baseLevel, &L0))
    {
        for (int l = 0; l < 4; l++)
        {
            out[l][0] = out[l][1] = out[l][2] = 0.0f;
            out[l][3] = 1.0f;
        }
        return;
    }

    /* LOD for the quad, from the gradients at the base level */
    float quadLod = 0.0f;
    if (grad)
    {
        float W = (float)L0.W, H = (float)L0.H, D = vol ? (float)L0.D : 0.0f;
        float dx = grad[0] * W * grad[0] * W + grad[1] * H * grad[1] * H + grad[2] * D * grad[2] * D;
        float dy = grad[3] * W * grad[3] * W + grad[4] * H * grad[4] * H + grad[5] * D * grad[5] * D;
        float rho2 = dx > dy ? dx : dy;
        quadLod = rho2 > 0.0f ? 0.5f * v7_log2(rho2) : -100.0f;
    }

    Level cur[2];
    int curLevel[2] = {-1, -1};
    UINT curFace[2] = {99, 99};

    for (int l = 0; l < 4; l++)
    {
        if (!(lanes & (1u << l)))
            continue;
        float lv = (grad ? quadLod + lod[l] : lod[l]) + lodBias;
        BOOL mag = lv <= 0.0f;
        BOOL lin = (mag ? magf : minf) >= D3DTEXF_LINEAR;
        float u = c[l][0], v = c[l][1], w = c[l][2];
        UINT face = 0;
        if (cube)
            cube_face(c[l], &face, &u, &v);
        if (!vol)
            w = 0.0f;

        int lvA = (int)baseLevel, lvB = -1;
        float fracB = 0.0f;
        if (!mag && mipf != D3DTEXF_NONE && levels > 1)
        {
            if (mipf == D3DTEXF_POINT)
                lvA = (int)baseLevel + (int)(lv + 0.5f);
            else
            {
                float fl = v7_floor(lv);
                lvA = (int)baseLevel + (int)fl;
                lvB = lvA + 1;
                fracB = lv - fl;
            }
            if (lvA >= (int)levels)
                lvA = levels - 1;
            if (lvB >= (int)levels)
                lvB = -1;
        }
        float o[4];
        for (int k = 0; k < 2; k++)
        {
            int want = k == 0 ? lvA : lvB;
            if (want < 0)
                break;
            if (curLevel[k] != want || curFace[k] != face)
            {
                if (!get_level(dev, res, face, (UINT)want, &cur[k]))
                    break;
                curLevel[k] = want;
                curFace[k] = face;
            }
            float t[4];
            sample_level(&cur[k], &ss, lin, u, v, w, t);
            if (k == 0)
                memcpy(o, t, 16);
            else
                for (int ch = 0; ch < 4; ch++)
                    o[ch] += (t[ch] - o[ch]) * fracB;
        }
        if (curLevel[0] < 0)
        {
            o[0] = o[1] = o[2] = 0.0f;
            o[3] = 1.0f;
        }
        if (ts[D3DDDITSS_SRGBTEXTURE])
            for (int ch = 0; ch < 3; ch++)
                o[ch] = srgb_to_linear(o[ch]);
        memcpy(out[l], o, 16);
    }
}

/* ------------------------------------------------------------------ */
/* Depth / stencil                                                    */
/* ------------------------------------------------------------------ */

static __forceinline float ds_read(Ctx *x, BYTE *p, UINT *stencil)
{
    switch (x->DSFmt)
    {
        case D3DDDIFMT_D16:
        case D3DDDIFMT_D16_LOCKABLE:
            *stencil = 0;
            return (float)*(USHORT *)p * (1.0f / 65535.0f);
        case D3DDDIFMT_D32:
            *stencil = 0;
            return (float)((double)*(UINT *)p * (1.0 / 4294967295.0));
        case D3DDDIFMT_D32F_LOCKABLE:
            *stencil = 0;
            return *(float *)p;
        default:
            {
                UINT v = *(UINT *)p;
                *stencil = v & 0xFF;
                return (float)(v >> 8) * (1.0f / 16777215.0f);
            }
    }
}

static __forceinline void ds_write(Ctx *x, BYTE *p, float z, UINT stencil, BOOL wz, BOOL ws)
{
    z = v7_sat(z);
    switch (x->DSFmt)
    {
        case D3DDDIFMT_D16:
        case D3DDDIFMT_D16_LOCKABLE:
            if (wz)
                *(USHORT *)p = (USHORT)(z * 65535.0f + 0.5f);
            return;
        case D3DDDIFMT_D32:
            if (wz)
                *(UINT *)p = (UINT)((double)z * 4294967295.0 + 0.5);
            return;
        case D3DDDIFMT_D32F_LOCKABLE:
            if (wz)
                *(float *)p = z;
            return;
        default:
            {
                UINT v = *(UINT *)p;
                if (wz)
                    v = (v & 0xFF) | ((UINT)(z * 16777215.0f + 0.5f) << 8);
                if (ws)
                    v = (v & ~0xFFu) | (stencil & 0xFF);
                *(UINT *)p = v;
                return;
            }
    }
}

static __forceinline BOOL cmp_func(UINT f, float a, float b)
{
    switch (f)
    {
        case D3DCMP_NEVER: return FALSE;
        case D3DCMP_LESS: return a < b;
        case D3DCMP_EQUAL: return a == b;
        case D3DCMP_LESSEQUAL: return a <= b;
        case D3DCMP_GREATER: return a > b;
        case D3DCMP_NOTEQUAL: return a != b;
        case D3DCMP_GREATEREQUAL: return a >= b;
        default: return TRUE;
    }
}

static __forceinline UINT stencil_op(UINT op, UINT s, UINT ref)
{
    switch (op)
    {
        case D3DSTENCILOP_ZERO: return 0;
        case D3DSTENCILOP_REPLACE: return ref;
        case D3DSTENCILOP_INCRSAT: return s < 255 ? s + 1 : 255;
        case D3DSTENCILOP_DECRSAT: return s > 0 ? s - 1 : 0;
        case D3DSTENCILOP_INVERT: return ~s & 0xFF;
        case D3DSTENCILOP_INCR: return (s + 1) & 0xFF;
        case D3DSTENCILOP_DECR: return (s - 1) & 0xFF;
        default: return s;
    }
}

/* Depth and stencil test for one pixel; updates the buffer. */
static BOOL ds_test(Ctx *x, int px, int py, float z, BOOL front)
{
    if (!x->DSPtr)
        return TRUE;
    V7Device *dev = x->Dev;
    UINT bpp = (x->DSFmt == D3DDDIFMT_D16 || x->DSFmt == D3DDDIFMT_D16_LOCKABLE) ? 2 : 4;
    BYTE *p = x->DSPtr + (SIZE_T)py * x->DSPitch + (SIZE_T)px * bpp;
    UINT s;
    float dz = ds_read(x, p, &s);
    BOOL zpass = !x->ZEnable || cmp_func(x->ZFunc, z, dz);
    if (!x->StencilEnable)
    {
        if (zpass && x->ZEnable && x->ZWrite)
            ds_write(x, p, z, 0, TRUE, FALSE);
        return zpass;
    }
    BOOL ccw = x->TwoSided && !front;
    UINT func = dev->RS[ccw ? D3DRS_CCW_STENCILFUNC : D3DRS_STENCILFUNC];
    UINT fail = dev->RS[ccw ? D3DRS_CCW_STENCILFAIL : D3DRS_STENCILFAIL];
    UINT zfail = dev->RS[ccw ? D3DRS_CCW_STENCILZFAIL : D3DRS_STENCILZFAIL];
    UINT pass = dev->RS[ccw ? D3DRS_CCW_STENCILPASS : D3DRS_STENCILPASS];
    UINT ref = dev->RS[D3DRS_STENCILREF] & 0xFF, msk = dev->RS[D3DRS_STENCILMASK] & 0xFF;
    UINT wmask = dev->RS[D3DRS_STENCILWRITEMASK] & 0xFF;
    BOOL spass = cmp_func(func, (float)(ref & msk), (float)(s & msk));
    UINT ns;
    if (!spass)
        ns = stencil_op(fail, s, ref);
    else if (!zpass)
        ns = stencil_op(zfail, s, ref);
    else
        ns = stencil_op(pass, s, ref);
    ns = (s & ~wmask) | (ns & wmask);
    BOOL pz = spass && zpass;
    ds_write(x, p, z, ns, pz && x->ZEnable && x->ZWrite, ns != s);
    return pz;
}

/* ------------------------------------------------------------------ */
/* Blending                                                           */
/* ------------------------------------------------------------------ */

static __forceinline void factor(UINT f, const float s[4], const float d[4], const float bf[4], float o[4], BOOL alpha)
{
    switch (f)
    {
        case D3DBLEND_ZERO: o[0] = o[1] = o[2] = o[3] = 0.0f; return;
        case D3DBLEND_ONE: o[0] = o[1] = o[2] = o[3] = 1.0f; return;
        case D3DBLEND_SRCCOLOR: memcpy(o, s, 16); return;
        case D3DBLEND_INVSRCCOLOR: for (int i = 0; i < 4; i++) o[i] = 1.0f - s[i]; return;
        case D3DBLEND_SRCALPHA: o[0] = o[1] = o[2] = o[3] = s[3]; return;
        case D3DBLEND_INVSRCALPHA: o[0] = o[1] = o[2] = o[3] = 1.0f - s[3]; return;
        case D3DBLEND_DESTALPHA: o[0] = o[1] = o[2] = o[3] = d[3]; return;
        case D3DBLEND_INVDESTALPHA: o[0] = o[1] = o[2] = o[3] = 1.0f - d[3]; return;
        case D3DBLEND_DESTCOLOR: memcpy(o, d, 16); return;
        case D3DBLEND_INVDESTCOLOR: for (int i = 0; i < 4; i++) o[i] = 1.0f - d[i]; return;
        case D3DBLEND_SRCALPHASAT:
            {
                float f2 = v7_min(s[3], 1.0f - d[3]);
                o[0] = o[1] = o[2] = f2;
                o[3] = 1.0f;
                return;
            }
        case D3DBLEND_BLENDFACTOR: memcpy(o, bf, 16); return;
        case D3DBLEND_INVBLENDFACTOR: for (int i = 0; i < 4; i++) o[i] = 1.0f - bf[i]; return;
        default: o[0] = o[1] = o[2] = o[3] = 1.0f; return;
    }
}

static __forceinline float blend_op(UINT op, float a, float b)
{
    switch (op)
    {
        case D3DBLENDOP_SUBTRACT: return a - b;
        case D3DBLENDOP_REVSUBTRACT: return b - a;
        case D3DBLENDOP_MIN: return a < b ? a : b;
        case D3DBLENDOP_MAX: return a > b ? a : b;
        default: return a + b;
    }
}

static void write_color(Ctx *x, int rt, int px, int py, const float src[4])
{
    BYTE *row = x->RTPtr[rt] + (SIZE_T)py * x->RTPitch[rt];
    UINT wm = x->RTMask[rt];
    D3DDDIFORMAT f = x->RTFmt[rt];
    float c[4];
    for (int i = 0; i < 4; i++)
        c[i] = v7_sat(src[i]);
    if (x->Blend || wm != 0xF)
    {
        float d[4];
        v7_load_texel(f, row, px, d);
        if (x->Blend)
        {
            UINT sb = x->SrcBlend, db = x->DstBlend;
            /* BOTHSRCALPHA / BOTHINVSRCALPHA set both factors */
            if (sb == D3DBLEND_BOTHSRCALPHA) { sb = D3DBLEND_SRCALPHA; db = D3DBLEND_INVSRCALPHA; }
            if (sb == D3DBLEND_BOTHINVSRCALPHA) { sb = D3DBLEND_INVSRCALPHA; db = D3DBLEND_SRCALPHA; }
            float fs[4], fd[4], fsa[4], fda[4];
            factor(sb, c, d, x->BlendFactor, fs, FALSE);
            factor(db, c, d, x->BlendFactor, fd, FALSE);
            float o[4];
            for (int i = 0; i < 3; i++)
                o[i] = blend_op(x->BlendOp, c[i] * fs[i], d[i] * fd[i]);
            if (x->SepAlpha)
            {
                factor(x->SrcBlendA, c, d, x->BlendFactor, fsa, TRUE);
                factor(x->DstBlendA, c, d, x->BlendFactor, fda, TRUE);
                o[3] = blend_op(x->BlendOpA, c[3] * fsa[3], d[3] * fda[3]);
            }
            else
                o[3] = blend_op(x->BlendOp, c[3] * fs[3], d[3] * fd[3]);
            memcpy(c, o, 16);
        }
        /* COLORWRITEENABLE bits: R=1 G=2 B=4 A=8 */
        for (int i = 0; i < 4; i++)
            if (!(wm & (1u << i)))
                c[i] = d[i];
    }
    if (f == D3DDDIFMT_A8R8G8B8 || f == D3DDDIFMT_X8R8G8B8)
    {
        UINT r = (UINT)(v7_sat(c[0]) * 255.0f + 0.5f), g = (UINT)(v7_sat(c[1]) * 255.0f + 0.5f);
        UINT b = (UINT)(v7_sat(c[2]) * 255.0f + 0.5f), a = (UINT)(v7_sat(c[3]) * 255.0f + 0.5f);
        ((UINT *)row)[px] = (a << 24) | (r << 16) | (g << 8) | b;
        return;
    }
    v7_store_pixel(f, row, px, c);
}

/* ------------------------------------------------------------------ */
/* Fixed-function pixel stage                                         */
/* ------------------------------------------------------------------ */

static void ff_arg(Ctx *x, UINT arg, const float diff[4], const float spec[4], const float cur[4], const float tex[4],
                   const float temp[4], UINT stage, float o[4])
{
    V7Device *dev = x->Dev;
    switch (arg & 0xF)
    {
        case D3DTA_DIFFUSE: memcpy(o, diff, 16); break;
        case D3DTA_CURRENT: memcpy(o, cur, 16); break;
        case D3DTA_TEXTURE: memcpy(o, tex, 16); break;
        case D3DTA_SPECULAR: memcpy(o, spec, 16); break;
        case D3DTA_TEMP: memcpy(o, temp, 16); break;
        case D3DTA_TFACTOR:
        case D3DTA_CONSTANT:
            {
                UINT c = (arg & 0xF) == D3DTA_TFACTOR ? dev->RS[D3DRS_TEXTUREFACTOR] : dev->TSS[stage][D3DDDITSS_CONSTANT];
                o[0] = (float)((c >> 16) & 255) / 255.0f;
                o[1] = (float)((c >> 8) & 255) / 255.0f;
                o[2] = (float)(c & 255) / 255.0f;
                o[3] = (float)(c >> 24) / 255.0f;
                break;
            }
        default: memcpy(o, cur, 16); break;
    }
    if (arg & D3DTA_COMPLEMENT)
        for (int i = 0; i < 4; i++)
            o[i] = 1.0f - o[i];
    if (arg & D3DTA_ALPHAREPLICATE)
        o[0] = o[1] = o[2] = o[3];
}

static float ff_op(UINT op, const float *a1, const float *a2, const float *a0, int i, const float diff[4],
                   const float tex[4], const float cur[4], float tf)
{
    switch (op)
    {
        case D3DTOP_SELECTARG1: return a1[i];
        case D3DTOP_SELECTARG2: return a2[i];
        case D3DTOP_MODULATE: return a1[i] * a2[i];
        case D3DTOP_MODULATE2X: return 2.0f * a1[i] * a2[i];
        case D3DTOP_MODULATE4X: return 4.0f * a1[i] * a2[i];
        case D3DTOP_ADD: return a1[i] + a2[i];
        case D3DTOP_ADDSIGNED: return a1[i] + a2[i] - 0.5f;
        case D3DTOP_ADDSIGNED2X: return 2.0f * (a1[i] + a2[i] - 0.5f);
        case D3DTOP_SUBTRACT: return a1[i] - a2[i];
        case D3DTOP_ADDSMOOTH: return a1[i] + a2[i] - a1[i] * a2[i];
        case D3DTOP_BLENDDIFFUSEALPHA: return a1[i] * diff[3] + a2[i] * (1.0f - diff[3]);
        case D3DTOP_BLENDTEXTUREALPHA: return a1[i] * tex[3] + a2[i] * (1.0f - tex[3]);
        case D3DTOP_BLENDFACTORALPHA: return a1[i] * tf + a2[i] * (1.0f - tf);
        case D3DTOP_BLENDTEXTUREALPHAPM: return a1[i] + a2[i] * (1.0f - tex[3]);
        case D3DTOP_BLENDCURRENTALPHA: return a1[i] * cur[3] + a2[i] * (1.0f - cur[3]);
        case D3DTOP_MODULATEALPHA_ADDCOLOR: return a1[i] + a1[3] * a2[i];
        case D3DTOP_MODULATECOLOR_ADDALPHA: return a1[i] * a2[i] + a1[3];
        case D3DTOP_MODULATEINVALPHA_ADDCOLOR: return (1.0f - a1[3]) * a2[i] + a1[i];
        case D3DTOP_MODULATEINVCOLOR_ADDALPHA: return (1.0f - a1[i]) * a2[i] + a1[3];
        case D3DTOP_DOTPRODUCT3:
            {
                float d = 4.0f * ((a1[0] - 0.5f) * (a2[0] - 0.5f) + (a1[1] - 0.5f) * (a2[1] - 0.5f) + (a1[2] - 0.5f) * (a2[2] - 0.5f));
                return d;
            }
        case D3DTOP_MULTIPLYADD: return a0[i] + a1[i] * a2[i];
        case D3DTOP_LERP: return a0[i] * a1[i] + (1.0f - a0[i]) * a2[i];
        default: return a1[i];
    }
}

/* Runs the texture stages for the four lanes of e (inputs In[0..1] colours,
 * T[] texcoords); result in Out[0]. */
static void ff_pixel(Ctx *x, V7Exec *e)
{
    V7Device *dev = x->Dev;
    float tex[8][4][4];
    float tfac = (float)(dev->RS[D3DRS_TEXTUREFACTOR] >> 24) / 255.0f;
    /* sample each enabled stage first so the quad's derivatives are available */
    int nstages = 0;
    for (int s = 0; s < 8; s++)
    {
        if (dev->TSS[s][D3DDDITSS_COLOROP] == D3DTOP_DISABLE)
            break;
        nstages++;
        if (!dev->Tex[s])
        {
            for (int l = 0; l < 4; l++)
            {
                tex[s][l][0] = tex[s][l][1] = tex[s][l][2] = tex[s][l][3] = 1.0f;
            }
            continue;
        }
        UINT tci = dev->TSS[s][D3DDDITSS_TEXCOORDINDEX] & 7;
        float c[4][4], grad[6], bias[4] = {0, 0, 0, 0};
        for (int l = 0; l < 4; l++)
            memcpy(c[l], e->T[tci][l], 16);
        if (dev->TSS[s][D3DDDITSS_TEXTURETRANSFORMFLAGS] & D3DTTFF_PROJECTED)
            for (int l = 0; l < 4; l++)
            {
                float w = c[l][3] != 0.0f ? 1.0f / c[l][3] : 1.0f;
                c[l][0] *= w;
                c[l][1] *= w;
                c[l][2] *= w;
            }
        grad[0] = c[1][0] - c[0][0];
        grad[1] = c[1][1] - c[0][1];
        grad[2] = c[1][2] - c[0][2];
        grad[3] = c[2][0] - c[0][0];
        grad[4] = c[2][1] - c[0][1];
        grad[5] = c[2][2] - c[0][2];
        v7_sample(dev, (UINT)s, (const float(*)[4])c, grad, bias, 0xF, tex[s]);
    }
    for (int l = 0; l < 4; l++)
    {
        float *diff = e->In[0][l], *spec = e->In[1][l];
        float cur[4], temp[4] = {0, 0, 0, 0};
        memcpy(cur, diff, 16);
        for (int s = 0; s < nstages; s++)
        {
            const UINT *ts = dev->TSS[s];
            float a0[4], a1[4], a2[4], b0[4], b1[4], b2[4], res[4];
            ff_arg(x, ts[D3DDDITSS_COLORARG1], diff, spec, cur, tex[s][l], temp, s, a1);
            ff_arg(x, ts[D3DDDITSS_COLORARG2], diff, spec, cur, tex[s][l], temp, s, a2);
            ff_arg(x, ts[D3DDDITSS_COLORARG0], diff, spec, cur, tex[s][l], temp, s, a0);
            for (int i = 0; i < 3; i++)
                res[i] = v7_sat(ff_op(ts[D3DDDITSS_COLOROP], a1, a2, a0, i, diff, tex[s][l], cur, tfac));
            if (ts[D3DDDITSS_COLOROP] == D3DTOP_DOTPRODUCT3)
                res[3] = res[0];
            else if (ts[D3DDDITSS_ALPHAOP] == D3DTOP_DISABLE)
                res[3] = cur[3];
            else
            {
                ff_arg(x, ts[D3DDDITSS_ALPHAARG1], diff, spec, cur, tex[s][l], temp, s, b1);
                ff_arg(x, ts[D3DDDITSS_ALPHAARG2], diff, spec, cur, tex[s][l], temp, s, b2);
                ff_arg(x, ts[D3DDDITSS_ALPHAARG0], diff, spec, cur, tex[s][l], temp, s, b0);
                res[3] = v7_sat(ff_op(ts[D3DDDITSS_ALPHAOP], b1, b2, b0, 3, diff, tex[s][l], cur, tfac));
            }
            if (ts[D3DDDITSS_RESULTARG] == D3DTA_TEMP)
                memcpy(temp, res, 16);
            else
                memcpy(cur, res, 16);
        }
        if (dev->RS[D3DRS_SPECULARENABLE])
            for (int i = 0; i < 3; i++)
                cur[i] = v7_sat(cur[i] + spec[i]);
        memcpy(e->Out[0][l], cur, 16);
    }
}

/* ------------------------------------------------------------------ */
/* Pixel processing for one quad                                       */
/* ------------------------------------------------------------------ */

/* w[l][3] barycentric weights (screen space), per lane */
static void shade_quad(Ctx *x, int qx, int qy, UINT cover, float bary[4][3], const Vert *v0, const Vert *v1,
                       const Vert *v2, BOOL front, float zslope)
{
    V7Device *dev = x->Dev;
    V7Exec *e = &x->Ex;
    float z[4];
    float pw[4][3];
    if (V7_STATS)
        dev->StatQuads++;

    for (int l = 0; l < 4; l++)
    {
        float b0 = bary[l][0], b1 = bary[l][1], b2 = bary[l][2];
        z[l] = b0 * v0->Scr[2] + b1 * v1->Scr[2] + b2 * v2->Scr[2] + x->DepthBias + x->SlopeBias * zslope;
        float iw = b0 * v0->Scr[3] + b1 * v1->Scr[3] + b2 * v2->Scr[3];
        float r = iw != 0.0f ? 1.0f / iw : 0.0f;
        pw[l][0] = b0 * v0->Scr[3] * r;
        pw[l][1] = b1 * v1->Scr[3] * r;
        pw[l][2] = b2 * v2->Scr[3] * r;
    }

    /* early depth/stencil when nothing in the pixel stage can drop a pixel */
    if (x->EarlyZ && x->DSPtr && (x->ZEnable || x->StencilEnable))
    {
        for (int l = 0; l < 4; l++)
            if ((cover & (1u << l)) && !ds_test(x, qx + (l & 1), qy + (l >> 1), z[l], front))
                cover &= ~(1u << l);
        if (!cover)
            return;
    }

    /* inputs */
    for (int k = 0; k < x->NPsIn; k++)
    {
        int ci = x->PsIn[k].Compact;
        float(*dst)[4] = x->PsIn[k].Kind ? e->T[x->PsIn[k].Reg] : e->In[x->PsIn[k].Reg];
        if (ci < 0)
        {
            for (int l = 0; l < 4; l++)
            {
                dst[l][0] = dst[l][1] = dst[l][2] = 0.0f;
                dst[l][3] = x->PsIn[k].Color ? 1.0f : 0.0f;
            }
            continue;
        }
        const float *a = v0->Var[ci], *b = v1->Var[ci], *c = v2->Var[ci];
        if (x->Flat && x->PsIn[k].Color)
        {
            for (int l = 0; l < 4; l++)
                memcpy(dst[l], a, 16);
            continue;
        }
        for (int l = 0; l < 4; l++)
        {
            float p0 = pw[l][0], p1 = pw[l][1], p2 = pw[l][2];
            dst[l][0] = p0 * a[0] + p1 * b[0] + p2 * c[0];
            dst[l][1] = p0 * a[1] + p1 * b[1] + p2 * c[1];
            dst[l][2] = p0 * a[2] + p1 * b[2] + p2 * c[2];
            dst[l][3] = p0 * a[3] + p1 * b[3] + p2 * c[3];
            if (x->PsIn[k].Color)
                for (int i = 0; i < 4; i++)
                    dst[l][i] = v7_sat(dst[l][i]);
        }
    }

    e->Killed = 0;
    e->WroteDepth = FALSE;
    for (int l = 0; l < 4; l++)
    {
        e->Out[0][l][0] = e->Out[0][l][1] = e->Out[0][l][2] = e->Out[0][l][3] = 0.0f;
        e->VPos[l][0] = (float)(qx + (l & 1));
        e->VPos[l][1] = (float)(qy + (l >> 1));
        e->VPos[l][2] = e->VPos[l][3] = 0.0f;
        e->VFace[l] = front ? 1.0f : -1.0f;
        e->Depth[l] = z[l];
    }

    if (x->FFPS)
        ff_pixel(x, e);
    else
    {
        e->Lanes = 0xF;
        v7_shader_run(e);
        if (dev->PS->Major < 2)
            for (int l = 0; l < 4; l++)
                memcpy(e->Out[0][l], e->R[0][l], 16);
    }
    cover &= ~e->Killed;
    if (!cover)
        return;

    float aref = (float)(x->AlphaRef & 0xFF) / 255.0f;
    for (int l = 0; l < 4; l++)
    {
        if (!(cover & (1u << l)))
            continue;
        int px = qx + (l & 1), py = qy + (l >> 1);
        if (x->AlphaTest && !cmp_func(x->AlphaFunc, v7_sat(e->Out[0][l][3]), aref))
            continue;
        if (!x->EarlyZ && x->DSPtr && (x->ZEnable || x->StencilEnable))
        {
            float zz = e->WroteDepth ? e->Depth[l] : z[l];
            if (!ds_test(x, px, py, zz, front))
                continue;
        }
        if (dev->ActiveOcclusion)
            dev->OcclusionPixels++;
        for (int rt = 0; rt < x->NRT; rt++)
            if (x->RTPtr[rt])
                write_color(x, rt, px, py, e->Out[rt][l]);
    }
}

/* ------------------------------------------------------------------ */
/* Triangle setup and traversal                                       */
/* ------------------------------------------------------------------ */

#define SUB 16 /* sub-pixel precision: 1/16 pixel */

static void raster_tri(Ctx *x, const Vert *a, const Vert *b, const Vert *c)
{
    LONGLONG ax = (LONGLONG)v7_iround(a->Scr[0] * SUB), ay = (LONGLONG)v7_iround(a->Scr[1] * SUB);
    LONGLONG bx = (LONGLONG)v7_iround(b->Scr[0] * SUB), by = (LONGLONG)v7_iround(b->Scr[1] * SUB);
    LONGLONG cx = (LONGLONG)v7_iround(c->Scr[0] * SUB), cy = (LONGLONG)v7_iround(c->Scr[1] * SUB);
    LONGLONG area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
    if (area == 0)
        return;
    BOOL front = area > 0; /* clockwise on screen */
    if (x->Cull == D3DCULL_CCW && area < 0)
        return;
    if (x->Cull == D3DCULL_CW && area > 0)
        return;
    const Vert *v0 = a, *v1 = b, *v2 = c;
    if (area < 0)
    {
        /* make it clockwise; keep v0 the provoking vertex */
        const Vert *t = v1;
        v1 = v2;
        v2 = t;
        LONGLONG tx = bx, ty = by;
        bx = cx;
        by = cy;
        cx = tx;
        cy = ty;
        area = -area;
    }

    /* bounding box in pixels, clipped */
    LONGLONG minx = ax < bx ? (ax < cx ? ax : cx) : (bx < cx ? bx : cx);
    LONGLONG maxx = ax > bx ? (ax > cx ? ax : cx) : (bx > cx ? bx : cx);
    LONGLONG miny = ay < by ? (ay < cy ? ay : cy) : (by < cy ? by : cy);
    LONGLONG maxy = ay > by ? (ay > cy ? ay : cy) : (by > cy ? by : cy);
    int x0 = (int)((minx + SUB - 1) / SUB) - (minx < 0 ? 1 : 0);
    int x1 = (int)(maxx / SUB) + 1;
    int y0 = (int)((miny + SUB - 1) / SUB) - (miny < 0 ? 1 : 0);
    int y1 = (int)(maxy / SUB) + 1;
    if (x0 < x->X0) x0 = x->X0;
    if (y0 < x->Y0) y0 = x->Y0;
    if (x1 > x->X1) x1 = x->X1;
    if (y1 > x->Y1) y1 = x->Y1;
    if (x0 >= x1 || y0 >= y1)
        return;
    x0 &= ~1;
    y0 &= ~1;

    /* edge functions, inside >= 0 (with the top-left bias) */
    LONGLONG e0dx = cx - bx, e0dy = cy - by; /* edge b->c: weight of a */
    LONGLONG e1dx = ax - cx, e1dy = ay - cy; /* edge c->a: weight of b */
    LONGLONG e2dx = bx - ax, e2dy = by - ay; /* edge a->b: weight of c */
#define TOPLEFT(dx, dy) (((dy) == 0 && (dx) > 0) || (dy) < 0)
    LONGLONG bias0 = TOPLEFT(e0dx, e0dy) ? 0 : -1;
    LONGLONG bias1 = TOPLEFT(e1dx, e1dy) ? 0 : -1;
    LONGLONG bias2 = TOPLEFT(e2dx, e2dy) ? 0 : -1;

    float inv = 1.0f / (float)area;
    /* z slope for the slope-scaled bias */
    float zslope = 0.0f;
    if (x->SlopeBias != 0.0f)
    {
        float fax = a->Scr[0], fay = a->Scr[1];
        float dzdx = ((b->Scr[2] - a->Scr[2]) * (c->Scr[1] - fay) - (c->Scr[2] - a->Scr[2]) * (b->Scr[1] - fay));
        float dzdy = ((c->Scr[2] - a->Scr[2]) * (b->Scr[0] - fax) - (b->Scr[2] - a->Scr[2]) * (c->Scr[0] - fax));
        float ar = (b->Scr[0] - fax) * (c->Scr[1] - fay) - (c->Scr[0] - fax) * (b->Scr[1] - fay);
        if (ar != 0.0f)
            zslope = v7_max(v7_abs(dzdx / ar), v7_abs(dzdy / ar));
    }

    for (int qy = y0; qy < y1; qy += 2)
    {
        for (int qx = x0; qx < x1; qx += 2)
        {
            UINT cover = 0;
            float bary[4][3];
            for (int l = 0; l < 4; l++)
            {
                LONGLONG px = (LONGLONG)(qx + (l & 1)) * SUB, py = (LONGLONG)(qy + (l >> 1)) * SUB;
                LONGLONG w0 = e0dx * (py - by) - e0dy * (px - bx);
                LONGLONG w1 = e1dx * (py - cy) - e1dy * (px - cx);
                LONGLONG w2 = e2dx * (py - ay) - e2dy * (px - ax);
                int pxi = qx + (l & 1), pyi = qy + (l >> 1);
                if (w0 + bias0 >= 0 && w1 + bias1 >= 0 && w2 + bias2 >= 0 && pxi < x1 && pyi < y1 && pxi >= x->X0 &&
                    pyi >= x->Y0)
                    cover |= 1u << l;
                /* weights relative to v0,v1,v2 */
                bary[l][0] = (float)w0 * inv;
                bary[l][1] = (float)w1 * inv;
                bary[l][2] = (float)w2 * inv;
            }
            if (cover)
                shade_quad(x, qx, qy, cover, bary, v0, v1, v2, front, zslope);
        }
    }
}

/* Lines and points: pixels shaded one at a time (lane 0 of a quad). */
static void raster_point_px(Ctx *x, int px, int py, const Vert *a, const Vert *b, float t)
{
    if (px < x->X0 || py < x->Y0 || px >= x->X1 || py >= x->Y1)
        return;
    float bary[4][3];
    for (int l = 0; l < 4; l++)
    {
        bary[l][0] = 1.0f - t;
        bary[l][1] = t;
        bary[l][2] = 0.0f;
    }
    /* quad anchored at the pixel; only lane 0 covered */
    shade_quad(x, px, py, 1, bary, a, b, b, TRUE, 0.0f);
}

static void raster_line(Ctx *x, const Vert *a, const Vert *b)
{
    float dx = b->Scr[0] - a->Scr[0], dy = b->Scr[1] - a->Scr[1];
    float len = v7_max(v7_abs(dx), v7_abs(dy));
    int n = (int)(len + 0.5f);
    if (n <= 0)
    {
        raster_point_px(x, v7_iround(a->Scr[0]), v7_iround(a->Scr[1]), a, b, 0.0f);
        return;
    }
    BOOL last = x->Dev->RS[D3DRS_LASTPIXEL] == FALSE;
    for (int i = 0; i < n + (last ? 1 : 0); i++)
    {
        float t = (float)i / (float)n;
        raster_point_px(x, v7_iround(a->Scr[0] + dx * t), v7_iround(a->Scr[1] + dy * t), a, b, t);
    }
}

static void raster_point(Ctx *x, const Vert *a)
{
    float size = *(const float *)&x->Dev->RS[D3DRS_POINTSIZE];
    if (size <= 1.0f)
    {
        raster_point_px(x, v7_iround(a->Scr[0]), v7_iround(a->Scr[1]), a, a, 0.0f);
        return;
    }
    int r = (int)(size * 0.5f);
    for (int yy = -r; yy < r; yy++)
        for (int xx = -r; xx < r; xx++)
            raster_point_px(x, v7_iround(a->Scr[0]) + xx, v7_iround(a->Scr[1]) + yy, a, a, 0.0f);
}

/* ------------------------------------------------------------------ */
/* Clipping                                                           */
/* ------------------------------------------------------------------ */

static UINT outcode(const Ctx *x, const float *p)
{
    UINT o = 0;
    for (int k = 0; k < 6; k++)
        if ((x->ClipPlanes & (1u << k)) &&
            x->Plane[k][0] * p[0] + x->Plane[k][1] * p[1] + x->Plane[k][2] * p[2] + x->Plane[k][3] * p[3] < 0.0f)
            o |= 128u << k;
    if (p[3] <= 1e-7f) o |= 64;
    if (p[0] < -p[3]) o |= 1;
    if (p[0] > p[3]) o |= 2;
    if (p[1] < -p[3]) o |= 4;
    if (p[1] > p[3]) o |= 8;
    if (p[2] < 0.0f) o |= 16;
    if (p[2] > p[3]) o |= 32;
    return o;
}

static float plane_dist(const Ctx *x, int k, const float *p)
{
    if (k >= 7)
    {
        const float *q = x->Plane[k - 7];
        return q[0] * p[0] + q[1] * p[1] + q[2] * p[2] + q[3] * p[3];
    }
    switch (k)
    {
        case 0: return p[0] + p[3];
        case 1: return p[3] - p[0];
        case 2: return p[1] + p[3];
        case 3: return p[3] - p[1];
        case 4: return p[2];
        case 5: return p[3] - p[2];
        default: return p[3] - 1e-7f;
    }
}

static void project(Ctx *x, Vert *v)
{
    if (x->PreT)
        return;
    float iw = 1.0f / v->Pos[3];
    v->Scr[0] = x->VpX + (v->Pos[0] * iw + 1.0f) * 0.5f * x->VpW;
    v->Scr[1] = x->VpY + (1.0f - v->Pos[1] * iw) * 0.5f * x->VpH;
    v->Scr[2] = x->MinZ + v->Pos[2] * iw * (x->MaxZ - x->MinZ);
    v->Scr[3] = iw;
}

static void lerp_vert(Ctx *x, const Vert *a, const Vert *b, float t, Vert *o)
{
    for (int i = 0; i < 4; i++)
        o->Pos[i] = a->Pos[i] + (b->Pos[i] - a->Pos[i]) * t;
    for (int k = 0; k < x->NUsed; k++)
        for (int i = 0; i < 4; i++)
            o->Var[k][i] = a->Var[k][i] + (b->Var[k][i] - a->Var[k][i]) * t;
    project(x, o);
}

static void draw_tri(Ctx *x, const Vert *a, const Vert *b, const Vert *c)
{
    if (x->Wire)
    {
        raster_line(x, a, b);
        raster_line(x, b, c);
        raster_line(x, c, a);
        return;
    }
    if (x->PreT || (a->Out | b->Out | c->Out) == 0)
    {
        raster_tri(x, a, b, c);
        return;
    }
    if (a->Out & b->Out & c->Out)
        return;

    /* Sutherland-Hodgman against the planes the triangle crosses */
    Vert *in = x->ClipA, *out = x->ClipB;
    int n = 3;
    in[0] = *a;
    in[1] = *b;
    in[2] = *c;
    UINT all = a->Out | b->Out | c->Out;
    static const int planes[13] = {6, 4, 5, 0, 1, 2, 3, 7, 8, 9, 10, 11, 12};
    static const UINT bits[13] = {64, 16, 32, 1, 2, 4, 8, 128, 256, 512, 1024, 2048, 4096};
    for (int pi = 0; pi < 13 && n >= 3; pi++)
    {
        if (!(all & bits[pi]) && !(pi == 0 && all))
            continue;
        int k = planes[pi];
        int m = 0;
        for (int i = 0; i < n && m < CLIPMAX - 1; i++)
        {
            const Vert *p = &in[i], *q = &in[(i + 1) % n];
            float dp = plane_dist(x, k, p->Pos), dq = plane_dist(x, k, q->Pos);
            if (dp >= 0.0f)
                out[m++] = *p;
            if ((dp >= 0.0f) != (dq >= 0.0f) && m < CLIPMAX)
            {
                float t = dp / (dp - dq);
                lerp_vert(x, p, q, t, &out[m++]);
            }
        }
        Vert *t = in;
        in = out;
        out = t;
        n = m;
    }
    for (int i = 1; i + 1 < n; i++)
        raster_tri(x, &in[0], &in[i], &in[i + 1]);
}

/* ------------------------------------------------------------------ */
/* Vertex fetch and processing                                        */
/* ------------------------------------------------------------------ */

static void fetch_elem(const D3DDDIVERTEXELEMENT *el, const BYTE *p, float o[4])
{
    o[0] = o[1] = o[2] = 0.0f;
    o[3] = 1.0f;
    switch (el->Type)
    {
        case D3DDECLTYPE_FLOAT4: o[3] = ((const float *)p)[3]; /* fallthrough */
        case D3DDECLTYPE_FLOAT3: o[2] = ((const float *)p)[2]; /* fallthrough */
        case D3DDECLTYPE_FLOAT2: o[1] = ((const float *)p)[1]; /* fallthrough */
        case D3DDECLTYPE_FLOAT1: o[0] = ((const float *)p)[0]; break;
        case D3DDECLTYPE_D3DCOLOR:
            {
                UINT c = *(const UINT *)p;
                o[0] = (float)((c >> 16) & 255) / 255.0f;
                o[1] = (float)((c >> 8) & 255) / 255.0f;
                o[2] = (float)(c & 255) / 255.0f;
                o[3] = (float)(c >> 24) / 255.0f;
                break;
            }
        case D3DDECLTYPE_UBYTE4:
            for (int i = 0; i < 4; i++) o[i] = (float)p[i];
            break;
        case D3DDECLTYPE_UBYTE4N:
            for (int i = 0; i < 4; i++) o[i] = (float)p[i] / 255.0f;
            break;
        case D3DDECLTYPE_SHORT2:
            o[0] = (float)((const short *)p)[0];
            o[1] = (float)((const short *)p)[1];
            break;
        case D3DDECLTYPE_SHORT4:
            for (int i = 0; i < 4; i++) o[i] = (float)((const short *)p)[i];
            break;
        case D3DDECLTYPE_SHORT2N:
            o[0] = v7_max((float)((const short *)p)[0] / 32767.0f, -1.0f);
            o[1] = v7_max((float)((const short *)p)[1] / 32767.0f, -1.0f);
            break;
        case D3DDECLTYPE_SHORT4N:
            for (int i = 0; i < 4; i++) o[i] = v7_max((float)((const short *)p)[i] / 32767.0f, -1.0f);
            break;
        case D3DDECLTYPE_USHORT2N:
            o[0] = (float)((const USHORT *)p)[0] / 65535.0f;
            o[1] = (float)((const USHORT *)p)[1] / 65535.0f;
            break;
        case D3DDECLTYPE_USHORT4N:
            for (int i = 0; i < 4; i++) o[i] = (float)((const USHORT *)p)[i] / 65535.0f;
            break;
        case D3DDECLTYPE_UDEC3:
            {
                UINT v = *(const UINT *)p;
                o[0] = (float)(v & 1023);
                o[1] = (float)((v >> 10) & 1023);
                o[2] = (float)((v >> 20) & 1023);
                break;
            }
        case D3DDECLTYPE_DEC3N:
            {
                UINT v = *(const UINT *)p;
                for (int i = 0; i < 3; i++)
                {
                    int s = (int)((v >> (10 * i)) & 1023);
                    if (s & 512)
                        s -= 1024;
                    o[i] = v7_max((float)s / 511.0f, -1.0f);
                }
                break;
            }
        case D3DDECLTYPE_FLOAT16_2:
            o[0] = v7_half_to_float(((const USHORT *)p)[0]);
            o[1] = v7_half_to_float(((const USHORT *)p)[1]);
            break;
        case D3DDECLTYPE_FLOAT16_4:
            for (int i = 0; i < 4; i++) o[i] = v7_half_to_float(((const USHORT *)p)[i]);
            break;
    }
}

/* FF register numbers for decl elements */
enum { FF_POS = 0, FF_COL0 = 1, FF_COL1 = 2, FF_TEX0 = 3 /* ..10 */, FF_NORMAL = 11, FF_PSIZE = 12, FF_NONE = -1 };

/* vs<3 / fixed-function slot layout */
enum { SL_COL0 = 0, SL_COL1 = 1, SL_TEX0 = 2, SL_FOG = 10, SL_PSIZE = 11 };

static void mat_mul(const D3DMATRIX *a, const D3DMATRIX *b, float o[4][4])
{
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
        {
            float s = 0.0f;
            for (int k = 0; k < 4; k++)
                s += a->m[i][k] * b->m[k][j];
            o[i][j] = s;
        }
}

static void run_vertices(Ctx *x, UINT first, UINT count)
{
    V7Device *dev = x->Dev;
    V7Exec *e = &x->Ex;
    const V7Decl *decl = dev->Decl;
    for (UINT base = 0; base < count; base += 4)
    {
        UINT n = count - base < 4 ? count - base : 4;
        /* inputs */
        memset(e->In, 0, sizeof(e->In));
        for (UINT l = 0; l < n; l++)
        {
            UINT vi = first + base + l;
            for (int r = 0; r < 16; r++)
                e->In[r][l][3] = 1.0f;
            if (!decl)
                continue;
            for (UINT k = 0; k < decl->Count; k++)
            {
                const D3DDDIVERTEXELEMENT *el = &decl->Elem[k];
                int reg = x->ElemReg[k];
                if (reg < 0 || el->Stream >= 16 || !x->StreamBase[el->Stream])
                    continue;
                UINT div = x->StreamDiv[el->Stream];
                UINT idx = div ? x->Instance / div : vi;
                const BYTE *p = x->StreamBase[el->Stream] + (SIZE_T)idx * x->StreamStride[el->Stream] + el->Offset;
                fetch_elem(el, p, e->In[reg][l]);
            }
        }

        if (!x->FFVS)
        {
            memset(e->T, 0, sizeof(e->T));
            memset(e->OD, 0, sizeof(e->OD));
            memset(e->Out, 0, sizeof(e->Out));
            memset(e->OPos, 0, sizeof(e->OPos));
            memset(e->OFog, 0, sizeof(e->OFog));
            memset(e->A, 0, sizeof(e->A));
            e->Lanes = (1u << n) - 1;
            v7_shader_run(e);
        }

        for (UINT l = 0; l < n; l++)
        {
            Vert *v = &x->Verts[base + l];
            float slots[NSLOT][4];
            if (x->FFVS)
            {
                const float *p = e->In[FF_POS][l];
                if (x->PreT)
                {
                    v->Scr[0] = p[0];
                    v->Scr[1] = p[1];
                    v->Scr[2] = p[2];
                    v->Scr[3] = p[3] != 0.0f ? p[3] : 1.0f;
                    float w = 1.0f / v->Scr[3];
                    v->Pos[0] = p[0] * w;
                    v->Pos[1] = p[1] * w;
                    v->Pos[2] = p[2] * w;
                    v->Pos[3] = w;
                }
                else
                {
                    for (int j = 0; j < 4; j++)
                        v->Pos[j] = p[0] * x->WVP[0][j] + p[1] * x->WVP[1][j] + p[2] * x->WVP[2][j] + x->WVP[3][j];
                }
                memcpy(slots[SL_COL0], e->In[FF_COL0][l], 16);
                memcpy(slots[SL_COL1], e->In[FF_COL1][l], 16);
                for (int t = 0; t < 8; t++)
                    memcpy(slots[SL_TEX0 + t], e->In[FF_TEX0 + t][l], 16);
                memset(slots[SL_FOG], 0, 32);
            }
            else if (dev->VS->Major >= 3)
            {
                for (int k = 0; k < 12; k++)
                    memcpy(slots[k], e->Out[k][l], 16);
                memcpy(v->Pos, x->PosOut >= 0 ? e->Out[x->PosOut][l] : e->Out[0][l], 16);
            }
            else
            {
                memcpy(v->Pos, e->OPos[l], 16);
                memcpy(slots[SL_COL0], e->OD[0][l], 16);
                memcpy(slots[SL_COL1], e->OD[1][l], 16);
                for (int t = 0; t < 8; t++)
                    memcpy(slots[SL_TEX0 + t], e->T[t][l], 16);
                memcpy(slots[SL_FOG], e->OFog[l], 16);
                memcpy(slots[SL_PSIZE], e->OPts[l], 16);
            }
            for (int k = 0; k < x->NUsed; k++)
                memcpy(v->Var[k], slots[x->Used[k]], 16);
            if (x->PreT)
                v->Out = 0;
            else
            {
                v->Out = outcode(x, v->Pos);
                if (!v->Out)
                    project(x, v);
                else if (!(v->Out & 64))
                    project(x, v);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Draw setup                                                         */
/* ------------------------------------------------------------------ */

static void merge_consts(V7Shader *sh, float (*dstF)[4], int (*dstI)[4], BOOL *dstB, UINT nF)
{
    if (!sh)
        return;
    for (UINT i = 0; i < sh->NumDef; i++)
    {
        UINT n = sh->Defs[i].Num;
        switch (sh->Defs[i].Type)
        {
            case V7R_CONST:
                if (n < nF)
                    memcpy(dstF[n], sh->Defs[i].F, 16);
                break;
            case V7R_CONSTINT:
                if (n < 16)
                    memcpy(dstI[n], sh->Defs[i].I, 16);
                break;
            case V7R_CONSTBOOL:
                if (n < 16)
                    dstB[n] = sh->Defs[i].I[0] != 0;
                break;
        }
    }
}

static int find_slot(Ctx *x, UINT usage, UINT index)
{
    for (int s = 0; s < NSLOT; s++)
        if (x->SlotSem[s].Valid && x->SlotSem[s].Usage == usage && x->SlotSem[s].Index == index)
            return s;
    return -1;
}

static BOOL setup(Ctx *x, D3DPRIMITIVETYPE type)
{
    V7Device *dev = x->Dev;
    memset(x->SlotSem, 0, sizeof(x->SlotSem));

    /* render targets */
    x->NRT = 0;
    int w = 0x7FFFFFFF, h = 0x7FFFFFFF;
    for (int i = 0; i < 4; i++)
    {
        x->RTPtr[i] = NULL;
        V7Resource *rt = dev->RT[i];
        if (!rt || dev->RTSub[i] >= rt->SurfCount)
            continue;
        V7Surf *s = &rt->Surf[dev->RTSub[i]];
        x->RTPtr[i] = v7_surf_ptr(dev, rt, dev->RTSub[i]);
        x->RTPitch[i] = s->Pitch;
        x->RTFmt[i] = rt->Format;
        static const UINT wmrs[4] = {D3DRS_COLORWRITEENABLE, D3DRS_COLORWRITEENABLE1, D3DRS_COLORWRITEENABLE2,
                                     D3DRS_COLORWRITEENABLE3};
        x->RTMask[i] = dev->RS[wmrs[i]] & 0xF;
        if (x->RTPtr[i])
        {
            x->NRT = i + 1;
            if ((int)s->Width < w) w = (int)s->Width;
            if ((int)s->Height < h) h = (int)s->Height;
        }
    }
    x->DSPtr = NULL;
    if (dev->DS && dev->DS->SurfCount)
    {
        x->DSPtr = v7_surf_ptr(dev, dev->DS, 0);
        x->DSPitch = dev->DS->Surf[0].Pitch;
        x->DSFmt = dev->DS->Format;
        if (!x->NRT)
        {
            w = (int)dev->DS->Surf[0].Width;
            h = (int)dev->DS->Surf[0].Height;
        }
    }
    if (!x->NRT && !x->DSPtr)
        return FALSE;

    x->VpX = (float)dev->Viewport.X;
    x->VpY = (float)dev->Viewport.Y;
    x->VpW = (float)dev->Viewport.Width;
    x->VpH = (float)dev->Viewport.Height;
    x->MinZ = dev->MinZ;
    x->MaxZ = dev->MaxZ;
    x->X0 = (int)dev->Viewport.X;
    x->Y0 = (int)dev->Viewport.Y;
    x->X1 = (int)(dev->Viewport.X + dev->Viewport.Width);
    x->Y1 = (int)(dev->Viewport.Y + dev->Viewport.Height);
    if (x->X1 > w) x->X1 = w;
    if (x->Y1 > h) x->Y1 = h;
    if (dev->RS[D3DRS_SCISSORTESTENABLE])
    {
        if (x->X0 < dev->Scissor.left) x->X0 = dev->Scissor.left;
        if (x->Y0 < dev->Scissor.top) x->Y0 = dev->Scissor.top;
        if (x->X1 > dev->Scissor.right) x->X1 = dev->Scissor.right;
        if (x->Y1 > dev->Scissor.bottom) x->Y1 = dev->Scissor.bottom;
    }
    if (x->X0 < 0) x->X0 = 0;
    if (x->Y0 < 0) x->Y0 = 0;
    if (x->X0 >= x->X1 || x->Y0 >= x->Y1)
        return FALSE;

    /* states */
    x->ZEnable = dev->RS[D3DRS_ZENABLE] != D3DZB_FALSE && x->DSPtr;
    x->ZWrite = dev->RS[D3DRS_ZWRITEENABLE];
    x->ZFunc = dev->RS[D3DRS_ZFUNC];
    x->StencilEnable = dev->RS[D3DRS_STENCILENABLE] && x->DSPtr;
    x->TwoSided = dev->RS[D3DRS_TWOSIDEDSTENCILMODE];
    x->AlphaTest = dev->RS[D3DRS_ALPHATESTENABLE];
    x->AlphaFunc = dev->RS[D3DRS_ALPHAFUNC];
    x->AlphaRef = dev->RS[D3DRS_ALPHAREF];
    x->Blend = dev->RS[D3DRS_ALPHABLENDENABLE];
    x->SrcBlend = dev->RS[D3DRS_SRCBLEND];
    x->DstBlend = dev->RS[D3DRS_DESTBLEND];
    x->BlendOp = dev->RS[D3DRS_BLENDOP];
    x->SepAlpha = dev->RS[D3DRS_SEPARATEALPHABLENDENABLE];
    x->SrcBlendA = dev->RS[D3DRS_SRCBLENDALPHA];
    x->DstBlendA = dev->RS[D3DRS_DESTBLENDALPHA];
    x->BlendOpA = dev->RS[D3DRS_BLENDOPALPHA];
    UINT bf = dev->RS[D3DRS_BLENDFACTOR];
    x->BlendFactor[0] = (float)((bf >> 16) & 255) / 255.0f;
    x->BlendFactor[1] = (float)((bf >> 8) & 255) / 255.0f;
    x->BlendFactor[2] = (float)(bf & 255) / 255.0f;
    x->BlendFactor[3] = (float)(bf >> 24) / 255.0f;
    x->Cull = dev->RS[D3DRS_CULLMODE];
    x->DepthBias = *(const float *)&dev->RS[D3DRS_DEPTHBIAS];
    x->SlopeBias = *(const float *)&dev->RS[D3DRS_SLOPESCALEDEPTHBIAS];
    x->Flat = dev->RS[D3DRS_SHADEMODE] == D3DSHADE_FLAT;
    x->ClipPlanes = dev->RS[D3DRS_CLIPPING] ? (dev->RS[D3DRS_CLIPPLANEENABLE] & 0x3F) : 0;
    memcpy(x->Plane, dev->ClipPlane, sizeof(x->Plane));
    x->Wire = dev->RS[D3DRS_FILLMODE] == D3DFILL_WIREFRAME &&
              (type == D3DPT_TRIANGLELIST || type == D3DPT_TRIANGLESTRIP || type == D3DPT_TRIANGLEFAN);

    /* vertex stage */
    const V7Decl *decl = dev->Decl;
    x->FFVS = dev->VS == NULL;
    x->PreT = x->FFVS && decl && decl->HasPositionT;
    x->FFPS = dev->PS == NULL;
    x->PosOut = -1;
    if (decl)
    {
        for (UINT k = 0; k < decl->Count; k++)
        {
            const D3DDDIVERTEXELEMENT *el = &decl->Elem[k];
            int reg = -1;
            if (x->FFVS)
            {
                switch (el->Usage)
                {
                    case D3DDECLUSAGE_POSITION:
                    case D3DDECLUSAGE_POSITIONT:
                        reg = el->UsageIndex == 0 ? FF_POS : -1;
                        break;
                    case D3DDECLUSAGE_COLOR:
                        reg = el->UsageIndex == 0 ? FF_COL0 : (el->UsageIndex == 1 ? FF_COL1 : -1);
                        break;
                    case D3DDECLUSAGE_TEXCOORD:
                        reg = el->UsageIndex < 8 ? FF_TEX0 + el->UsageIndex : -1;
                        break;
                    case D3DDECLUSAGE_NORMAL:
                        reg = FF_NORMAL;
                        break;
                }
            }
            else
            {
                for (int r = 0; r < 16; r++)
                    if (dev->VS->In[r].Valid && dev->VS->In[r].Usage == el->Usage && dev->VS->In[r].Index == el->UsageIndex)
                    {
                        reg = r;
                        break;
                    }
            }
            x->ElemReg[k] = reg;
        }
    }

    if (x->FFVS || dev->VS->Major < 3)
    {
        x->SlotSem[SL_COL0].Usage = D3DDECLUSAGE_COLOR;
        x->SlotSem[SL_COL1].Usage = D3DDECLUSAGE_COLOR;
        x->SlotSem[SL_COL1].Index = 1;
        for (int t = 0; t < 8; t++)
        {
            x->SlotSem[SL_TEX0 + t].Usage = D3DDECLUSAGE_TEXCOORD;
            x->SlotSem[SL_TEX0 + t].Index = (BYTE)t;
        }
        x->SlotSem[SL_FOG].Usage = D3DDECLUSAGE_FOG;
        x->SlotSem[SL_PSIZE].Usage = D3DDECLUSAGE_PSIZE;
        for (int s = 0; s <= SL_PSIZE; s++)
            x->SlotSem[s].Valid = 1;
    }
    else
    {
        for (int k = 0; k < 12; k++)
        {
            x->SlotSem[k] = dev->VS->Out[k];
            if (x->SlotSem[k].Valid && x->SlotSem[k].Usage == D3DDECLUSAGE_POSITION && x->SlotSem[k].Index == 0)
            {
                x->PosOut = k;
                x->SlotSem[k].Valid = 0;
            }
        }
    }
    if (x->FFVS && !x->PreT)
    {
        D3DMATRIX *W = &dev->Xform[D3DTS_WORLD], *V = &dev->Xform[D3DTS_VIEW], *P = &dev->Xform[D3DTS_PROJECTION];
        float wv[4][4];
        mat_mul(W, V, wv);
        mat_mul((const D3DMATRIX *)wv, P, x->WVP);
    }

    /* pixel stage inputs -> slots */
    x->NPsIn = 0;
    x->NUsed = 0;
    int compactOf[NSLOT];
    for (int s = 0; s < NSLOT; s++)
        compactOf[s] = -1;
#define ADDIN(kind, reg, usage, index, color)                                                                          \
    do                                                                                                                 \
    {                                                                                                                  \
        int sl = find_slot(x, usage, index);                                                                           \
        int ci = -1;                                                                                                   \
        if (sl >= 0)                                                                                                   \
        {                                                                                                              \
            if (compactOf[sl] < 0)                                                                                     \
            {                                                                                                          \
                compactOf[sl] = x->NUsed;                                                                              \
                x->Used[x->NUsed++] = sl;                                                                              \
            }                                                                                                          \
            ci = compactOf[sl];                                                                                        \
        }                                                                                                              \
        x->PsIn[x->NPsIn].Compact = ci;                                                                                \
        x->PsIn[x->NPsIn].Kind = kind;                                                                                 \
        x->PsIn[x->NPsIn].Reg = reg;                                                                                   \
        x->PsIn[x->NPsIn].Color = color;                                                                               \
        x->NPsIn++;                                                                                                    \
    } while (0)

    if (x->FFPS || dev->PS->Major < 3)
    {
        ADDIN(0, 0, D3DDECLUSAGE_COLOR, 0, TRUE);
        ADDIN(0, 1, D3DDECLUSAGE_COLOR, 1, TRUE);
        for (int t = 0; t < 8; t++)
        {
            /* fixed function: only stages in use */
            if (x->FFPS)
            {
                BOOL used = FALSE;
                for (int s = 0; s < 8 && dev->TSS[s][D3DDDITSS_COLOROP] != D3DTOP_DISABLE; s++)
                    if ((dev->TSS[s][D3DDDITSS_TEXCOORDINDEX] & 7) == (UINT)t && dev->Tex[s])
                        used = TRUE;
                if (!used)
                    continue;
            }
            ADDIN(1, t, D3DDECLUSAGE_TEXCOORD, t, FALSE);
        }
    }
    else
    {
        for (int r = 0; r < 12; r++)
            if (dev->PS->In[r].Valid)
                ADDIN(0, r, dev->PS->In[r].Usage, dev->PS->In[r].Index, dev->PS->In[r].Usage == D3DDECLUSAGE_COLOR);
    }

    /* constants with the shaders' own definitions applied */
    if (dev->VS)
    {
        memcpy(x->VSConst, dev->VSC, sizeof(x->VSConst));
        memcpy(x->VSConstI, dev->VSI, sizeof(x->VSConstI));
        memcpy(x->VSConstB, dev->VSB, sizeof(x->VSConstB));
        merge_consts(dev->VS, x->VSConst, x->VSConstI, x->VSConstB, 256);
    }
    if (dev->PS)
    {
        memcpy(x->PSConst, dev->PSC, sizeof(x->PSConst));
        memcpy(x->PSConstI, dev->PSI, sizeof(x->PSConstI));
        memcpy(x->PSConstB, dev->PSB, sizeof(x->PSConstB));
        merge_consts(dev->PS, x->PSConst, x->PSConstI, x->PSConstB, 224);
    }

    BOOL canKill = x->AlphaTest || (dev->PS && (dev->PS->UsesTexkill || dev->PS->WritesDepth));
    x->EarlyZ = !canKill;

    /* streams */
    for (int s = 0; s < 16; s++)
    {
        V7Stream *st = &dev->Streams[s];
        x->StreamBase[s] = NULL;
        x->StreamStride[s] = st->Stride;
        if (st->UserMem)
            x->StreamBase[s] = st->UserMem;
        else if (st->Res && st->Res->SurfCount)
        {
            BYTE *p = v7_surf_ptr(dev, st->Res, 0);
            if (p)
                x->StreamBase[s] = p + st->Offset;
        }
    }
    return TRUE;
}

static Ctx *get_ctx(V7Device *dev)
{
    if (!dev->DrawCtx)
    {
        dev->DrawCtx = v7_alloc(sizeof(Ctx));
        if (!dev->DrawCtx)
            return NULL;
    }
    Ctx *x = (Ctx *)dev->DrawCtx;
    x->Dev = dev;
    return x;
}

static UINT read_index(const BYTE *ib, UINT stride, UINT i)
{
    return stride == 4 ? ((const UINT *)ib)[i] : ((const USHORT *)ib)[i];
}

static HRESULT v7_draw_impl(V7Device *dev, D3DPRIMITIVETYPE type, UINT primCount, INT baseVertex, UINT firstVertex,
                            const void *indices, UINT indexStride, UINT startIndex, UINT minIndex, UINT numVertices);
static void draw_instance(Ctx *x, D3DPRIMITIVETYPE type, UINT primCount, INT baseVertex, UINT firstVertex,
                          const BYTE *ib, UINT indexStride, UINT vmin, UINT nv);

HRESULT v7_draw(V7Device *dev, D3DPRIMITIVETYPE type, UINT primCount, INT baseVertex, UINT firstVertex,
                const void *indices, UINT indexStride, UINT startIndex, UINT minIndex, UINT numVertices)
{
    if (dev->Vg)
    {
        HRESULT hr = v7_vg_draw(dev, type, primCount, baseVertex, firstVertex, indices, indexStride, startIndex,
                                minIndex, numVertices);
        V7TRACE(dev, "draw type %u prims %u indexed %d -> %s 0x%x", type, primCount, indices != NULL,
                hr == S_FALSE ? "CPU" : "GPU", hr);
        if (FAILED(hr))
            V7DBG(dev, "draw type %u prims %u indexed %d failed on the host path: 0x%x", type, primCount,
                  indices != NULL, hr);
        if (hr != S_FALSE)
            return hr;
    }
    /* the CPU renderer reads dev->VS: the shader this draw really runs */
    V7Shader *bound = dev->VS;
    dev->VS = v7_draw_vs(dev);
    LONGLONG t0 = V7_STATS ? v7_now() : 0;
    HRESULT hr = v7_draw_impl(dev, type, primCount, baseVertex, firstVertex, indices, indexStride, startIndex,
                              minIndex, numVertices);
    if (V7_STATS)
    {
        dev->StatDraw += v7_now() - t0;
        dev->StatDraws++;
    }
    dev->VS = bound;
    return hr;
}

static HRESULT v7_draw_impl(V7Device *dev, D3DPRIMITIVETYPE type, UINT primCount, INT baseVertex, UINT firstVertex,
                            const void *indices, UINT indexStride, UINT startIndex, UINT minIndex, UINT numVertices)
{
    Ctx *x = get_ctx(dev);
    if (!x || primCount == 0)
        return S_OK;
    dev->DrawCount++;
    if (!setup(x, type))
        return S_OK;

    UINT nidx;
    switch (type)
    {
        case D3DPT_POINTLIST: nidx = primCount; break;
        case D3DPT_LINELIST: nidx = primCount * 2; break;
        case D3DPT_LINESTRIP: nidx = primCount + 1; break;
        case D3DPT_TRIANGLELIST: nidx = primCount * 3; break;
        case D3DPT_TRIANGLESTRIP:
        case D3DPT_TRIANGLEFAN: nidx = primCount + 2; break;
        default: return S_OK;
    }

    /* the vertex range to process */
    const BYTE *ib = NULL;
    UINT vmin, vmax;
    if (indices)
    {
        ib = (const BYTE *)indices + (SIZE_T)startIndex * indexStride;
        vmin = 0xFFFFFFFF;
        vmax = 0;
        for (UINT i = 0; i < nidx; i++)
        {
            UINT v = read_index(ib, indexStride, i);
            if (v < vmin) vmin = v;
            if (v > vmax) vmax = v;
        }
        (void)minIndex;
        (void)numVertices;
    }
    else
    {
        vmin = firstVertex;
        vmax = firstVertex + nidx - 1;
    }
    UINT nv = vmax - vmin + 1;
    if (nv > 4 * 1024 * 1024)
        return S_OK;
    SIZE_T need = (SIZE_T)nv * sizeof(Vert);
    if (need > dev->VtxScratchSize)
    {
        v7_free(dev->VtxScratch);
        dev->VtxScratchSize = need + 64 * sizeof(Vert);
        dev->VtxScratch = (BYTE *)v7_alloc(dev->VtxScratchSize);
        if (!dev->VtxScratch)
        {
            dev->VtxScratchSize = 0;
            return E_OUTOFMEMORY;
        }
    }
    x->Verts = (Vert *)dev->VtxScratch;
    x->NVerts = nv;
    x->VertBase = vmin;

    /* every instance runs the vertex stage again with its own per-instance
     * data, then rasterizes */
    UINT ninst = v7_instances(dev, indices != NULL);
    for (UINT s = 0; s < 16; s++)
        x->StreamDiv[s] = ninst > 1 ? v7_inst_div(dev, s) : 0;
    for (x->Instance = 0; x->Instance < ninst; x->Instance++)
        draw_instance(x, type, primCount, baseVertex, firstVertex, ib, indexStride, vmin, nv);
    return S_OK;
}

static void draw_instance(Ctx *x, D3DPRIMITIVETYPE type, UINT primCount, INT baseVertex, UINT firstVertex,
                          const BYTE *ib, UINT indexStride, UINT vmin, UINT nv)
{
    V7Device *dev = x->Dev;
    /* shader execution context */
    V7Exec *e = &x->Ex;
    e->Dev = dev;
    if (dev->VS)
    {
        e->Sh = dev->VS;
        e->Const = x->VSConst;
        e->ConstI = x->VSConstI;
        e->ConstB = x->VSConstB;
    }
    run_vertices(x, (UINT)((INT)vmin + baseVertex), nv);

    /* switch the context to the pixel shader */
    if (dev->PS)
    {
        e->Sh = dev->PS;
        e->Const = x->PSConst;
        e->ConstI = x->PSConstI;
        e->ConstB = x->PSConstB;
    }

#define VTX(i) (&x->Verts[(ib ? read_index(ib, indexStride, (i)) : firstVertex + (i)) - vmin])
    switch (type)
    {
        case D3DPT_TRIANGLELIST:
            for (UINT p = 0; p < primCount; p++)
                draw_tri(x, VTX(3 * p), VTX(3 * p + 1), VTX(3 * p + 2));
            break;
        case D3DPT_TRIANGLESTRIP:
            for (UINT p = 0; p < primCount; p++)
            {
                if (p & 1)
                    draw_tri(x, VTX(p + 1), VTX(p), VTX(p + 2));
                else
                    draw_tri(x, VTX(p), VTX(p + 1), VTX(p + 2));
            }
            break;
        case D3DPT_TRIANGLEFAN:
            for (UINT p = 0; p < primCount; p++)
                draw_tri(x, VTX(p + 1), VTX(p + 2), VTX(0));
            break;
        case D3DPT_LINELIST:
            for (UINT p = 0; p < primCount; p++)
            {
                Vert *a = VTX(2 * p), *b = VTX(2 * p + 1);
                if (!(a->Out | b->Out) || x->PreT)
                    raster_line(x, a, b);
            }
            break;
        case D3DPT_LINESTRIP:
            for (UINT p = 0; p < primCount; p++)
            {
                Vert *a = VTX(p), *b = VTX(p + 1);
                if (!(a->Out | b->Out) || x->PreT)
                    raster_line(x, a, b);
            }
            break;
        case D3DPT_POINTLIST:
            for (UINT p = 0; p < primCount; p++)
            {
                Vert *a = VTX(p);
                if (!a->Out || x->PreT)
                    raster_point(x, a);
            }
            break;
        default:
            break;
    }
#undef VTX
}

/* ------------------------------------------------------------------ */
/* Clears, fills, blits                                               */
/* ------------------------------------------------------------------ */

static BOOL clip_to(RECT *r, int w, int h)
{
    if (r->left < 0) r->left = 0;
    if (r->top < 0) r->top = 0;
    if (r->right > w) r->right = w;
    if (r->bottom > h) r->bottom = h;
    return r->left < r->right && r->top < r->bottom;
}

void v7_fill_rect(V7Device *dev, V7Resource *res, UINT sub, const RECT *rc, const float color[4])
{
    if (!res || sub >= res->SurfCount)
        return;
    V7Surf *s = &res->Surf[sub];
    BYTE *p = v7_surf_ptr(dev, res, sub);
    if (!p)
        return;
    RECT r = *rc;
    if (!clip_to(&r, (int)s->Width, (int)s->Height))
        return;
    const V7FormatInfo *fi = v7_format(res->Format);
    if (!fi || fi->Block)
        return;
    BYTE px[16];
    v7_store_pixel(res->Format, px, 0, color);
    UINT bpp = fi->Bpp;
    for (LONG y = r.top; y < r.bottom; y++)
    {
        BYTE *row = p + (SIZE_T)y * s->Pitch;
        if (bpp == 4)
        {
            UINT v = *(UINT *)px;
            UINT *d = (UINT *)row + r.left;
            for (LONG xx = r.left; xx < r.right; xx++)
                *d++ = v;
        }
        else
            for (LONG xx = r.left; xx < r.right; xx++)
                memcpy(row + (SIZE_T)xx * bpp, px, bpp);
    }
}

void v7_fill_depth(V7Device *dev, V7Resource *res, UINT sub, const RECT *rc, float z, UINT stencil, UINT flags)
{
    if (!res || sub >= res->SurfCount)
        return;
    V7Surf *s = &res->Surf[sub];
    BYTE *p = v7_surf_ptr(dev, res, sub);
    if (!p)
        return;
    RECT r = *rc;
    if (!clip_to(&r, (int)s->Width, (int)s->Height))
        return;
    Ctx *x = get_ctx(dev);
    if (!x)
        return;
    x->DSFmt = res->Format;
    UINT bpp = (res->Format == D3DDDIFMT_D16 || res->Format == D3DDDIFMT_D16_LOCKABLE) ? 2 : 4;
    BOOL wz = (flags & D3DCLEAR_ZBUFFER) != 0, ws = (flags & D3DCLEAR_STENCIL) != 0;
    for (LONG y = r.top; y < r.bottom; y++)
        for (LONG xx = r.left; xx < r.right; xx++)
            ds_write(x, p + (SIZE_T)y * s->Pitch + (SIZE_T)xx * bpp, z, stencil, wz, ws);
}

void v7_blt(V7Device *dev, V7Resource *src, UINT srcSub, const RECT *sr, V7Resource *dst, UINT dstSub,
            const RECT *dr, BOOL linear, BOOL mirrorLR, BOOL mirrorUD, const UINT *srcColorKey)
{
    if (!src || !dst || srcSub >= src->SurfCount || dstSub >= dst->SurfCount)
        return;
    V7Surf *ss = &src->Surf[srcSub], *ds = &dst->Surf[dstSub];
    BYTE *sp = v7_surf_ptr(dev, src, srcSub);
    BYTE *dp = v7_surf_ptr(dev, dst, dstSub);
    if (!sp || !dp)
        return;
    RECT s = *sr, d = *dr;
    int sw = s.right - s.left, sh = s.bottom - s.top, dw = d.right - d.left, dh = d.bottom - d.top;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0)
        return;
    const V7FormatInfo *sf = v7_format(src->Format), *df = v7_format(dst->Format);
    if (!sf || !df)
        return;

    /* same format, same size: copy rows (also block formats) */
    if (src->Format == dst->Format && sw == dw && sh == dh && !mirrorLR && !mirrorUD && !srcColorKey)
    {
        RECT dc = d;
        if (!clip_to(&dc, (int)ds->Width, (int)ds->Height))
            return;
        int ox = dc.left - d.left, oy = dc.top - d.top;
        if (s.left + ox < 0 || s.top + oy < 0)
            return;
        if (sf->Block)
        {
            UINT bx = (UINT)(s.left + ox) / 4, by = (UINT)(s.top + oy) / 4;
            UINT dbx = (UINT)dc.left / 4, dby = (UINT)dc.top / 4;
            UINT nbx = ((UINT)(dc.right - dc.left) + 3) / 4, nby = ((UINT)(dc.bottom - dc.top) + 3) / 4;
            for (UINT y = 0; y < nby; y++)
                memmove(dp + (SIZE_T)(dby + y) * ds->Pitch + (SIZE_T)dbx * sf->Bpp,
                        sp + (SIZE_T)(by + y) * ss->Pitch + (SIZE_T)bx * sf->Bpp, (SIZE_T)nbx * sf->Bpp);
            return;
        }
        int rows = dc.bottom - dc.top;
        SIZE_T bytes = (SIZE_T)(dc.right - dc.left) * sf->Bpp;
        if (s.left + ox + (dc.right - dc.left) > (int)ss->Width || s.top + oy + rows > (int)ss->Height)
            return;
        BOOL up = (src == dst && srcSub == dstSub && dc.top > s.top + oy);
        for (int k = 0; k < rows; k++)
        {
            int y = up ? rows - 1 - k : k;
            memmove(dp + (SIZE_T)(dc.top + y) * ds->Pitch + (SIZE_T)dc.left * df->Bpp,
                    sp + (SIZE_T)(s.top + oy + y) * ss->Pitch + (SIZE_T)(s.left + ox) * sf->Bpp, bytes);
        }
        return;
    }
    if (sf->Block || df->Block)
        return;

    /* general: per-pixel conversion with optional stretch */
    Level L;
    L.Ptr = sp;
    L.Pitch = ss->Pitch;
    L.Slice = ss->SlicePitch;
    L.W = (int)ss->Width;
    L.H = (int)ss->Height;
    L.D = 1;
    L.Fmt = src->Format;
    L.Block = FALSE;
    L.CacheBlk = NULL;
    SState st;
    st.AU = st.AV = st.AW = D3DTADDRESS_CLAMP;
    memset(st.Border, 0, sizeof(st.Border));
    RECT dc = d;
    if (!clip_to(&dc, (int)ds->Width, (int)ds->Height))
        return;
    for (int y = dc.top; y < dc.bottom; y++)
    {
        BYTE *row = dp + (SIZE_T)y * ds->Pitch;
        float fy = ((float)(y - d.top) + 0.5f) / (float)dh;
        if (mirrorUD)
            fy = 1.0f - fy;
        float v = ((float)s.top + fy * (float)sh) / (float)L.H;
        for (int xx = dc.left; xx < dc.right; xx++)
        {
            float fx = ((float)(xx - d.left) + 0.5f) / (float)dw;
            if (mirrorLR)
                fx = 1.0f - fx;
            float u = ((float)s.left + fx * (float)sw) / (float)L.W;
            float c[4];
            if (srcColorKey)
            {
                int sx = (int)(u * L.W), sy = (int)(v * L.H);
                if (sx >= L.W) sx = L.W - 1;
                if (sy >= L.H) sy = L.H - 1;
                UINT raw = 0;
                memcpy(&raw, sp + (SIZE_T)sy * ss->Pitch + (SIZE_T)sx * sf->Bpp, sf->Bpp > 4 ? 4 : sf->Bpp);
                if (sf->Bpp < 4)
                    raw &= (1u << (8 * sf->Bpp)) - 1;
                if (raw == *srcColorKey)
                    continue;
            }
            sample_level(&L, &st, linear && (sw != dw || sh != dh), u, v, 0.0f, c);
            v7_store_pixel(dst->Format, row, xx, c);
        }
    }
}
