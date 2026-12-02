/*
 * viogpu7um: the fixed-function pipeline as shaders, for host rendering.
 *
 * Draws without a vertex or pixel shader (D3D7/8 applications, D3D9 ones
 * that use the texture stages, pre-transformed XYZRHW vertices) get a
 * vs_2_0 / ps_2_0 pair generated from the device state. The pair is plain
 * D3D9 bytecode, parsed and translated to TGSI like an application's
 * shaders, and cached by the state it was made from.
 *
 * What it does is what the CPU renderer (v7um_draw.c) does:
 *  - vertex stage: world*view*projection, or XYZRHW screen positions back
 *    to clip space; vertex colors (diffuse white, specular black when the
 *    declaration has none); per stage, the texture coordinates
 *    TEXCOORDINDEX selects, through the stage's texture matrix when
 *    TEXTURETRANSFORMFLAGS asks for it (not for XYZRHW vertices, as D3D);
 *  - pixel stage: the eight texture stages (all D3DTOPs but the bump-map
 *    and premodulate ones, D3DTA_* with complement and alpha replicate,
 *    the temp register, per-stage constants), projected texture
 *    coordinates and the specular add.
 * Lighting and fog are not done (nor on the CPU). The Windows 7 runtime
 * rarely needs either: for D3D9 and DirectDraw/D3D7 devices it emulates
 * the fixed-function stages with shaders of its own and sends those, so
 * this generator mostly serves pre-transformed (XYZRHW) draws, which it
 * leaves without a vertex shader.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "v7um.h"

/* -------------------------- bytecode -------------------------------- */

enum
{
    O_MOV = 1, O_ADD = 2, O_MAD = 4, O_MUL = 5, O_RCP = 6, O_DP3 = 8, O_DP4 = 9, O_LRP = 18, O_DCL = 31,
    O_TEXLD = 66, O_DEF = 81, O_END = 0xFFFF,
};
enum { R_TEMP = 0, R_INPUT = 1, R_CONST = 2, R_TEXCRD = 3, R_RASTOUT = 4, R_ATTROUT = 5, R_TEXOUT = 6,
       R_COLOROUT = 8, R_SAMPLER = 10 };

#define SW_XYZW 0xE4
#define SW_XXXX 0x00
#define SW_YYYY 0x55
#define SW_ZZZZ 0xAA
#define SW_WWWW 0xFF
#define SW_XXXY 0x40 /* x, x, x, y */
#define M_X 1
#define M_Y 2
#define M_Z 4
#define M_W 8
#define M_XYZ 7
#define M_ALL 15
#define SAT (1u << 20)
#define NEG (1u << 24)

typedef struct
{
    UINT T[640];
    UINT N;
} Tok;

static void put(Tok *k, UINT v)
{
    if (k->N < sizeof(k->T) / 4)
        k->T[k->N++] = v;
}

static UINT reg(UINT type, UINT num)
{
    return 0x80000000u | (num & 0x7FF) | ((type & 7) << 28) | ((type & 0x18) << 8);
}
static UINT dst(UINT type, UINT num, UINT mask) { return reg(type, num) | (mask << 16); }
static UINT src(UINT type, UINT num, UINT swz) { return reg(type, num) | (swz << 16); }

static void op1(Tok *k, UINT op, UINT d, UINT a)
{
    put(k, op | (2u << 24));
    put(k, d);
    put(k, a);
}
static void op2(Tok *k, UINT op, UINT d, UINT a, UINT b)
{
    put(k, op | (3u << 24));
    put(k, d);
    put(k, a);
    put(k, b);
}
static void op3(Tok *k, UINT op, UINT d, UINT a, UINT b, UINT c)
{
    put(k, op | (4u << 24));
    put(k, d);
    put(k, a);
    put(k, b);
    put(k, c);
}
static void dcl(Tok *k, UINT usageTok, UINT d)
{
    put(k, O_DCL | (2u << 24));
    put(k, 0x80000000u | usageTok);
    put(k, d);
}
static void def(Tok *k, UINT num, float x, float y, float z, float w)
{
    union { float f; UINT u; } v[4];
    v[0].f = x, v[1].f = y, v[2].f = z, v[3].f = w;
    put(k, O_DEF | (5u << 24));
    put(k, dst(R_CONST, num, M_ALL));
    for (int i = 0; i < 4; i++)
        put(k, v[i].u);
}

/* -------------------------- cache ----------------------------------- */

#define FF_CACHE 32
#define FF_KEY 112

typedef struct
{
    BYTE Key[FF_KEY];
    BOOL Pixel;
    UINT Use;
    V7Shader *Sh;
} FfEnt;

typedef struct V7Ffp
{
    FfEnt E[FF_CACHE];
    UINT N;
    UINT Clock;
} V7Ffp;

static V7Shader *lookup(V7Device *dev, BOOL pixel, const BYTE *key, FfEnt **slot)
{
    V7Ffp *f = (V7Ffp *)dev->Ffp;
    if (!f)
    {
        f = (V7Ffp *)v7_alloc(sizeof(V7Ffp));
        if (!f)
            return NULL;
        dev->Ffp = f;
    }
    f->Clock++;
    FfEnt *old = NULL;
    for (UINT i = 0; i < f->N; i++)
    {
        FfEnt *e = &f->E[i];
        if (e->Pixel == pixel && !memcmp(e->Key, key, FF_KEY))
        {
            e->Use = f->Clock;
            *slot = e;
            return e->Sh;
        }
        if (!old || e->Use < old->Use)
            old = e;
    }
    if (f->N < FF_CACHE)
        old = &f->E[f->N++];
    else if (old->Sh)
    {
        v7_vg_forget_shader(dev, old->Sh);
        v7_shader_free(old->Sh);
    }
    memset(old, 0, sizeof(*old));
    memcpy(old->Key, key, FF_KEY);
    old->Pixel = pixel;
    old->Use = f->Clock;
    *slot = old;
    return NULL;
}

void v7_ffp_destroy(V7Device *dev)
{
    V7Ffp *f = (V7Ffp *)dev->Ffp;
    if (!f)
        return;
    for (UINT i = 0; i < f->N; i++)
        if (f->E[i].Sh)
        {
            v7_vg_forget_shader(dev, f->E[i].Sh);
            v7_shader_free(f->E[i].Sh);
        }
    v7_free(f);
    dev->Ffp = NULL;
}

/* -------------------------- vertex stage ---------------------------- */

static const D3DDDIVERTEXELEMENT *find_elem(const V7Decl *d, UINT usage, UINT index)
{
    if (!d)
        return NULL;
    for (UINT i = 0; i < d->Count; i++)
        if (d->Elem[i].Usage == usage && d->Elem[i].UsageIndex == index)
            return &d->Elem[i];
    return NULL;
}

/* components an element supplies */
static UINT elem_dims(const D3DDDIVERTEXELEMENT *e)
{
    if (!e)
        return 0;
    switch (e->Type)
    {
        case D3DDECLTYPE_FLOAT1: return 1;
        case D3DDECLTYPE_FLOAT2: case D3DDECLTYPE_SHORT2: case D3DDECLTYPE_SHORT2N: case D3DDECLTYPE_USHORT2N:
        case D3DDECLTYPE_FLOAT16_2:
            return 2;
        case D3DDECLTYPE_FLOAT3: case D3DDECLTYPE_UDEC3: case D3DDECLTYPE_DEC3N: return 3;
        default: return 4;
    }
}

/* Columns of m (D3D's row vectors: out_j = dot(v, column j)). */
static void columns(const D3DMATRIX *m, float (*c)[4])
{
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++)
            c[j][i] = m->m[i][j];
}

static void mat_mul(const D3DMATRIX *a, const D3DMATRIX *b, D3DMATRIX *o)
{
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
        {
            float s = 0.0f;
            for (int k = 0; k < 4; k++)
                s += a->m[i][k] * b->m[k][j];
            o->m[i][j] = s;
        }
}

V7Shader *v7_ffp_vs(V7Device *dev, UINT nstages, float (*c)[4], UINT *nc)
{
    const V7Decl *decl = dev->Decl;
    BOOL preT = decl && decl->HasPositionT;
    BYTE key[FF_KEY];
    memset(key, 0, sizeof(key));
    key[0] = (BYTE)(preT + 1);
    key[1] = (BYTE)nstages;
    key[2] = find_elem(decl, D3DDECLUSAGE_COLOR, 0) != NULL;
    key[3] = find_elem(decl, D3DDECLUSAGE_COLOR, 1) != NULL;
    UINT dims[8], set[8], xf[8];
    for (UINT s = 0; s < nstages; s++)
    {
        set[s] = dev->TSS[s][D3DDDITSS_TEXCOORDINDEX] & 7;
        dims[s] = elem_dims(find_elem(decl, D3DDECLUSAGE_TEXCOORD, set[s]));
        xf[s] = dev->TSS[s][D3DDDITSS_TEXTURETRANSFORMFLAGS] & (0xFF | D3DTTFF_PROJECTED);
        if ((xf[s] & 0xFF) > 4 || preT)
            xf[s] &= ~0xFFu; /* XYZRHW: no texture matrix (projection still applies) */
        key[4 + s * 3] = (BYTE)set[s];
        key[5 + s * 3] = (BYTE)dims[s];
        key[6 + s * 3] = (BYTE)(xf[s] | (xf[s] >> 4)); /* count 0..4, projected 0x10 */
    }

    /* constants: c0..c3 the position transform, then a texture matrix
     * for each stage that transforms, then the immediates */
    UINT next = 4;
    UINT texC[8];
    if (preT)
    {
        /* screen (x, y, z, rhw) -> clip: ((x*a+b)*w, (y*c+d)*w, (z*e+f)*w, w), w = 1/rhw */
        const D3DDDIARG_VIEWPORTINFO *v = &dev->Viewport;
        float w = (float)(v->Width ? v->Width : 1), h = (float)(v->Height ? v->Height : 1);
        float dz = dev->MaxZ - dev->MinZ;
        memset(c, 0, 4 * 16);
        c[0][0] = 2.0f / w;
        c[0][1] = -2.0f / h;
        c[0][2] = -1.0f - 2.0f * (float)v->X / w;
        c[0][3] = 1.0f + 2.0f * (float)v->Y / h;
        c[1][0] = dz != 0.0f ? 1.0f / dz : 1.0f;
        c[1][1] = dz != 0.0f ? -dev->MinZ / dz : 0.0f;
    }
    else
    {
        D3DMATRIX wv, wvp;
        mat_mul(&dev->Xform[D3DTS_WORLD], &dev->Xform[D3DTS_VIEW], &wv);
        mat_mul(&wv, &dev->Xform[D3DTS_PROJECTION], &wvp);
        columns(&wvp, c);
    }
    for (UINT s = 0; s < nstages; s++)
    {
        texC[s] = 0;
        if (!(xf[s] & 0xFF) || !dims[s])
            continue;
        texC[s] = next;
        columns(&dev->Xform[D3DTS_TEXTURE0 + s], c + next);
        next += 4;
    }
    UINT K = next; /* (0, 1, 0, 0) */
    *nc = K + 1;

    FfEnt *slot;
    V7Shader *sh = lookup(dev, FALSE, key, &slot);
    if (sh || !slot)
        return sh;

    Tok k;
    k.N = 0;
    put(&k, 0xFFFE0200);
    def(&k, K, 0.0f, 1.0f, 0.0f, 0.0f);
    /* inputs: v0 position, v1/v2 colors, v3+n texture coordinate set n */
    dcl(&k, preT ? D3DDECLUSAGE_POSITIONT : D3DDECLUSAGE_POSITION, dst(R_INPUT, 0, M_ALL));
    if (key[2])
        dcl(&k, D3DDECLUSAGE_COLOR, dst(R_INPUT, 1, M_ALL));
    if (key[3])
        dcl(&k, D3DDECLUSAGE_COLOR | (1u << 16), dst(R_INPUT, 2, M_ALL));
    UINT declared = 0;
    for (UINT s = 0; s < nstages; s++)
        if (dims[s] && !(declared & (1u << set[s])))
        {
            declared |= 1u << set[s];
            dcl(&k, D3DDECLUSAGE_TEXCOORD | (set[s] << 16), dst(R_INPUT, 3 + set[s], M_ALL));
        }

    /* position */
    if (preT)
    {
        op1(&k, O_RCP, dst(R_TEMP, 0, M_W), src(R_INPUT, 0, SW_WWWW));
        op3(&k, O_MAD, dst(R_TEMP, 1, M_X | M_Y), src(R_INPUT, 0, SW_XYZW), src(R_CONST, 0, SW_XYZW),
            src(R_CONST, 0, 0xEE /* zwzw */));
        op3(&k, O_MAD, dst(R_TEMP, 1, M_Z), src(R_INPUT, 0, SW_ZZZZ), src(R_CONST, 1, SW_XXXX),
            src(R_CONST, 1, SW_YYYY));
        op2(&k, O_MUL, dst(R_TEMP, 1, M_XYZ), src(R_TEMP, 1, SW_XYZW), src(R_TEMP, 0, SW_WWWW));
        op1(&k, O_MOV, dst(R_TEMP, 1, M_W), src(R_TEMP, 0, SW_WWWW));
        op1(&k, O_MOV, dst(R_RASTOUT, 0, M_ALL), src(R_TEMP, 1, SW_XYZW));
    }
    else
        for (UINT j = 0; j < 4; j++)
            op2(&k, O_DP4, dst(R_RASTOUT, 0, 1u << j), src(R_INPUT, 0, SW_XYZW), src(R_CONST, j, SW_XYZW));

    /* colors (the translator defaults oD0 to white and oD1 to black) */
    if (key[2])
        op1(&k, O_MOV, dst(R_ATTROUT, 0, M_ALL), src(R_INPUT, 1, SW_XYZW));
    if (key[3])
        op1(&k, O_MOV, dst(R_ATTROUT, 1, M_ALL), src(R_INPUT, 2, SW_XYZW));

    /* texture coordinates, one output per stage */
    for (UINT s = 0; s < nstages; s++)
    {
        UINT in = src(R_INPUT, 3 + set[s], SW_XYZW), cnt = xf[s] & 0xFF;
        if (!dims[s])
        {
            op1(&k, O_MOV, dst(R_TEXOUT, s, M_ALL), src(R_CONST, K, SW_XXXY));
            continue;
        }
        if (!cnt)
        {
            op1(&k, O_MOV, dst(R_TEXOUT, s, M_ALL), in);
            continue;
        }
        /* the coordinates as the texture matrix sees them: the first
         * missing component 1, the rest 0 */
        UINT d = dims[s];
        op1(&k, O_MOV, dst(R_TEMP, 2, (1u << d) - 1), in);
        if (d < 4)
        {
            op1(&k, O_MOV, dst(R_TEMP, 2, 1u << d), src(R_CONST, K, SW_YYYY));
            if (d + 1 < 4)
                op1(&k, O_MOV, dst(R_TEMP, 2, M_ALL & ~((2u << d) - 1)), src(R_CONST, K, SW_XXXX));
        }
        for (UINT j = 0; j < 4; j++)
            op2(&k, O_DP4, dst(R_TEMP, 3, 1u << j), src(R_TEMP, 2, SW_XYZW), src(R_CONST, texC[s] + j, SW_XYZW));
        /* projected: texldp divides by w, so w is the last component counted */
        if ((xf[s] & D3DTTFF_PROJECTED) && cnt < 4 && cnt > 1)
            op1(&k, O_MOV, dst(R_TEMP, 3, M_W), src(R_TEMP, 3, cnt == 3 ? SW_ZZZZ : SW_YYYY));
        op1(&k, O_MOV, dst(R_TEXOUT, s, M_ALL), src(R_TEMP, 3, SW_XYZW));
    }
    put(&k, O_END);

    sh = v7_shader_parse(dev, k.T, k.N * 4, FALSE);
    slot->Sh = sh;
    return sh;
}

/* -------------------------- pixel stage ----------------------------- */

/* registers: r0 current, r1 temp, r2/r3/r4 arg1/arg2/arg0, r5 the stage's
 * texture, r6 the stage's result, r7/r8 scratch; c0 TFACTOR, c1+s the
 * stages' D3DTSS_CONSTANT, c9 (0.5, 1, 4, 0) */
#define PK 9

static void color_const(UINT c, float *o)
{
    o[0] = (float)((c >> 16) & 255) / 255.0f;
    o[1] = (float)((c >> 8) & 255) / 255.0f;
    o[2] = (float)(c & 255) / 255.0f;
    o[3] = (float)(c >> 24) / 255.0f;
}

static void arg(Tok *k, UINT r, UINT a, UINT stage)
{
    UINT type = R_TEMP, num = 0;
    switch (a & 0xF)
    {
        case D3DTA_DIFFUSE: type = R_INPUT, num = 0; break;
        case D3DTA_SPECULAR: type = R_INPUT, num = 1; break;
        case D3DTA_TEXTURE: num = 5; break;
        case D3DTA_TEMP: num = 1; break;
        case D3DTA_TFACTOR: type = R_CONST, num = 0; break;
        case D3DTA_CONSTANT: type = R_CONST, num = 1 + stage; break;
        default: num = 0; break; /* current */
    }
    UINT swz = (a & D3DTA_ALPHAREPLICATE) ? SW_WWWW : SW_XYZW;
    if (a & D3DTA_COMPLEMENT)
        op2(k, O_ADD, dst(R_TEMP, r, M_ALL), src(type, num, swz) | NEG, src(R_CONST, PK, SW_YYYY));
    else
        op1(k, O_MOV, dst(R_TEMP, r, M_ALL), src(type, num, swz));
}

static BOOL uses_arg0(UINT op)
{
    return op == D3DTOP_MULTIPLYADD || op == D3DTOP_LERP;
}

/* r6.mask = op(r2, r3, r4), saturated */
static void stage_op(Tok *k, UINT op, UINT m)
{
    UINT D = dst(R_TEMP, 6, m) | SAT, S7 = dst(R_TEMP, 7, M_ALL);
    UINT a1 = src(R_TEMP, 2, SW_XYZW), a2 = src(R_TEMP, 3, SW_XYZW), a0 = src(R_TEMP, 4, SW_XYZW);
    UINT a1w = src(R_TEMP, 2, SW_WWWW), t7 = src(R_TEMP, 7, SW_XYZW);
    UINT half = src(R_CONST, PK, SW_XXXX), one = src(R_CONST, PK, SW_YYYY), four = src(R_CONST, PK, SW_ZZZZ);
    switch (op)
    {
        case D3DTOP_SELECTARG2: op1(k, O_MOV, D, a2); break;
        case D3DTOP_MODULATE: op2(k, O_MUL, D, a1, a2); break;
        case D3DTOP_MODULATE2X:
            op2(k, O_MUL, S7, a1, a2);
            op2(k, O_ADD, D, t7, t7);
            break;
        case D3DTOP_MODULATE4X:
            op2(k, O_MUL, S7, a1, a2);
            op2(k, O_MUL, D, t7, four);
            break;
        case D3DTOP_ADD: op2(k, O_ADD, D, a1, a2); break;
        case D3DTOP_ADDSIGNED:
            op2(k, O_ADD, S7, a1, a2);
            op2(k, O_ADD, D, t7, half | NEG);
            break;
        case D3DTOP_ADDSIGNED2X:
            op2(k, O_ADD, S7, a1, a2);
            op2(k, O_ADD, S7, t7, half | NEG);
            op2(k, O_ADD, D, t7, t7);
            break;
        case D3DTOP_SUBTRACT: op2(k, O_ADD, D, a1, a2 | NEG); break;
        case D3DTOP_ADDSMOOTH: /* a1 + a2*(1-a1) */
            op2(k, O_ADD, S7, a1 | NEG, one);
            op3(k, O_MAD, D, a2, t7, a1);
            break;
        case D3DTOP_BLENDDIFFUSEALPHA: op3(k, O_LRP, D, src(R_INPUT, 0, SW_WWWW), a1, a2); break;
        case D3DTOP_BLENDTEXTUREALPHA: op3(k, O_LRP, D, src(R_TEMP, 5, SW_WWWW), a1, a2); break;
        case D3DTOP_BLENDFACTORALPHA: op3(k, O_LRP, D, src(R_CONST, 0, SW_WWWW), a1, a2); break;
        case D3DTOP_BLENDCURRENTALPHA: op3(k, O_LRP, D, src(R_TEMP, 0, SW_WWWW), a1, a2); break;
        case D3DTOP_BLENDTEXTUREALPHAPM: /* a1 + a2*(1-tex.a) */
            op2(k, O_ADD, S7, src(R_TEMP, 5, SW_WWWW) | NEG, one);
            op3(k, O_MAD, D, a2, t7, a1);
            break;
        case D3DTOP_MODULATEALPHA_ADDCOLOR: op3(k, O_MAD, D, a1w, a2, a1); break;
        case D3DTOP_MODULATECOLOR_ADDALPHA: op3(k, O_MAD, D, a1, a2, a1w); break;
        case D3DTOP_MODULATEINVALPHA_ADDCOLOR:
            op2(k, O_ADD, S7, a1w | NEG, one);
            op3(k, O_MAD, D, t7, a2, a1);
            break;
        case D3DTOP_MODULATEINVCOLOR_ADDALPHA:
            op2(k, O_ADD, S7, a1 | NEG, one);
            op3(k, O_MAD, D, t7, a2, a1w);
            break;
        case D3DTOP_DOTPRODUCT3: /* 4*dot(a1-0.5, a2-0.5) in every channel */
            op2(k, O_ADD, S7, a1, half | NEG);
            op2(k, O_ADD, dst(R_TEMP, 8, M_ALL), a2, half | NEG);
            op2(k, O_DP3, S7, t7, src(R_TEMP, 8, SW_XYZW));
            op2(k, O_MUL, D, t7, four);
            break;
        case D3DTOP_MULTIPLYADD: op3(k, O_MAD, D, a1, a2, a0); break;
        case D3DTOP_LERP: op3(k, O_LRP, D, a0, a1, a2); break;
        default: op1(k, O_MOV, D, a1); break; /* SELECTARG1, and what the CPU also treats so */
    }
}

static UINT tex_type(V7Resource *t)
{
    if (!t)
        return 0;
    return t->ResType == 1 ? 3 : t->ResType == 2 ? 4 : 2; /* D3DSTT_CUBE / VOLUME / 2D */
}

UINT v7_ffp_stages(V7Device *dev)
{
    UINT n = 0;
    while (n < 8 && dev->TSS[n][D3DDDITSS_COLOROP] != D3DTOP_DISABLE)
        n++;
    return n;
}

V7Shader *v7_ffp_ps(V7Device *dev, BOOL ffvs, float (*c)[4], UINT *nc)
{
    UINT ns = v7_ffp_stages(dev);
    BYTE key[FF_KEY];
    memset(key, 0, sizeof(key));
    key[0] = (BYTE)ns;
    key[1] = dev->RS[D3DRS_SPECULARENABLE] != 0;
    for (UINT s = 0; s < ns; s++)
    {
        const UINT *ts = dev->TSS[s];
        BYTE *p = key + 2 + s * 12;
        p[0] = (BYTE)ts[D3DDDITSS_COLOROP];
        p[1] = (BYTE)ts[D3DDDITSS_COLORARG0];
        p[2] = (BYTE)ts[D3DDDITSS_COLORARG1];
        p[3] = (BYTE)ts[D3DDDITSS_COLORARG2];
        p[4] = (BYTE)ts[D3DDDITSS_ALPHAOP];
        p[5] = (BYTE)ts[D3DDDITSS_ALPHAARG0];
        p[6] = (BYTE)ts[D3DDDITSS_ALPHAARG1];
        p[7] = (BYTE)ts[D3DDDITSS_ALPHAARG2];
        p[8] = ts[D3DDDITSS_RESULTARG] == D3DTA_TEMP;
        p[9] = (BYTE)tex_type(dev->Tex[s]);
        p[10] = (ts[D3DDDITSS_TEXTURETRANSFORMFLAGS] & D3DTTFF_PROJECTED) != 0;
        p[11] = (BYTE)(ffvs ? s : (ts[D3DDDITSS_TEXCOORDINDEX] & 7)); /* which t# */
    }

    memset(c, 0, PK * 16);
    color_const(dev->RS[D3DRS_TEXTUREFACTOR], c[0]);
    for (UINT s = 0; s < 8; s++)
        color_const(dev->TSS[s][D3DDDITSS_CONSTANT], c[1 + s]);
    *nc = PK + 1;

    FfEnt *slot;
    V7Shader *sh = lookup(dev, TRUE, key, &slot);
    if (sh || !slot)
        return sh;

    Tok k;
    k.N = 0;
    put(&k, 0xFFFF0200);
    def(&k, PK, 0.5f, 1.0f, 4.0f, 0.0f);
    for (UINT s = 0; s < ns; s++)
        if (key[2 + s * 12 + 9])
            dcl(&k, (UINT)key[2 + s * 12 + 9] << 27, dst(R_SAMPLER, s, M_ALL));
    op1(&k, O_MOV, dst(R_TEMP, 0, M_ALL), src(R_INPUT, 0, SW_XYZW));
    op1(&k, O_MOV, dst(R_TEMP, 1, M_ALL), src(R_CONST, PK, SW_WWWW));
    for (UINT s = 0; s < ns; s++)
    {
        const BYTE *p = key + 2 + s * 12;
        if (p[9])
        {
            put(&k, O_TEXLD | (p[10] ? 1u << 16 : 0) | (3u << 24));
            put(&k, dst(R_TEMP, 5, M_ALL));
            put(&k, src(R_TEXCRD, p[11], SW_XYZW));
            put(&k, src(R_SAMPLER, s, SW_XYZW));
        }
        else
            op1(&k, O_MOV, dst(R_TEMP, 5, M_ALL), src(R_CONST, PK, SW_YYYY)); /* no texture: white */
        /* color */
        BOOL dp3 = p[0] == D3DTOP_DOTPRODUCT3;
        arg(&k, 2, p[2], s);
        if (p[0] != D3DTOP_SELECTARG1)
            arg(&k, 3, p[3], s);
        if (uses_arg0(p[0]))
            arg(&k, 4, p[1], s);
        stage_op(&k, p[0], dp3 ? M_ALL : M_XYZ);
        /* alpha */
        if (!dp3)
        {
            if (p[4] == D3DTOP_DISABLE)
                op1(&k, O_MOV, dst(R_TEMP, 6, M_W), src(R_TEMP, 0, SW_WWWW));
            else
            {
                arg(&k, 2, p[6], s);
                if (p[4] != D3DTOP_SELECTARG1)
                    arg(&k, 3, p[7], s);
                if (uses_arg0(p[4]))
                    arg(&k, 4, p[5], s);
                stage_op(&k, p[4], M_W);
            }
        }
        op1(&k, O_MOV, dst(R_TEMP, p[8] ? 1 : 0, M_ALL), src(R_TEMP, 6, SW_XYZW));
    }
    if (key[1])
        op2(&k, O_ADD, dst(R_TEMP, 0, M_XYZ) | SAT, src(R_TEMP, 0, SW_XYZW), src(R_INPUT, 1, SW_XYZW));
    op1(&k, O_MOV, dst(R_COLOROUT, 0, M_ALL), src(R_TEMP, 0, SW_XYZW));
    put(&k, O_END);

    sh = v7_shader_parse(dev, k.T, k.N * 4, TRUE);
    slot->Sh = sh;
    return sh;
}
