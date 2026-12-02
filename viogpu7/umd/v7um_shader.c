/*
 * viogpu7um: Direct3D 9 shader bytecode (vs/ps 1.x - 3.0) -- parsing into a
 * decoded instruction list, and an interpreter that runs four lanes at once
 * (four vertices, or one 2x2 pixel quad so derivatives are available).
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "v7um.h"

enum
{
    OP_NOP = 0, OP_MOV, OP_ADD, OP_SUB, OP_MAD, OP_MUL, OP_RCP, OP_RSQ, OP_DP3, OP_DP4, OP_MIN, OP_MAX,
    OP_SLT, OP_SGE, OP_EXP, OP_LOG, OP_LIT, OP_DST, OP_LRP, OP_FRC, OP_M4x4, OP_M4x3, OP_M3x4, OP_M3x3,
    OP_M3x2, OP_CALL, OP_CALLNZ, OP_LOOP, OP_RET, OP_ENDLOOP, OP_LABEL, OP_DCL, OP_POW, OP_CRS, OP_SGN,
    OP_ABS, OP_NRM, OP_SINCOS, OP_REP, OP_ENDREP, OP_IF, OP_IFC, OP_ELSE, OP_ENDIF, OP_BREAK, OP_BREAKC,
    OP_MOVA, OP_DEFB, OP_DEFI,
    OP_TEXCOORD = 64, OP_TEXKILL, OP_TEX, OP_TEXBEM, OP_TEXBEML, OP_TEXREG2AR, OP_TEXREG2GB, OP_TEXM3x2PAD,
    OP_TEXM3x2TEX, OP_TEXM3x3PAD, OP_TEXM3x3TEX, OP_RESERVED0, OP_TEXM3x3SPEC, OP_TEXM3x3VSPEC, OP_EXPP,
    OP_LOGP, OP_CND, OP_DEF, OP_TEXREG2RGB, OP_TEXDP3TEX, OP_TEXM3x2DEPTH, OP_TEXDP3, OP_TEXM3x3,
    OP_TEXDEPTH, OP_CMP, OP_BEM, OP_DP2ADD, OP_DSX, OP_DSY, OP_TEXLDD, OP_SETP, OP_TEXLDL, OP_BREAKP,
    OP_PHASE = 0xFFFD, OP_COMMENT = 0xFFFE, OP_END = 0xFFFF,
};

#define FLT_BIG 3.402823466e+38f

/* Parameter counts for shader model 1 (no length field). */
static int sm1_params(UINT op, BOOL pixel, UINT major, UINT minor)
{
    switch (op)
    {
        case OP_NOP: case OP_PHASE: case OP_RET: case OP_ENDLOOP: case OP_ENDREP: case OP_ELSE: case OP_ENDIF: case OP_BREAK:
            return 0;
        case OP_MOV: case OP_RCP: case OP_RSQ: case OP_EXP: case OP_LOG: case OP_LIT: case OP_FRC: case OP_EXPP:
        case OP_LOGP: case OP_MOVA: case OP_ABS: case OP_NRM: case OP_TEXBEM: case OP_TEXBEML: case OP_TEXREG2AR:
        case OP_TEXREG2GB: case OP_TEXM3x2PAD: case OP_TEXM3x2TEX: case OP_TEXM3x3PAD: case OP_TEXM3x3TEX:
        case OP_TEXM3x3VSPEC: case OP_TEXREG2RGB: case OP_TEXDP3TEX: case OP_TEXM3x2DEPTH: case OP_TEXDP3:
        case OP_TEXM3x3: case OP_DCL:
            return 2;
        case OP_TEXCOORD: case OP_TEX:
            return (pixel && major == 1 && minor == 4) ? 2 : 1;
        case OP_TEXKILL: case OP_TEXDEPTH:
            return 1;
        case OP_MAD: case OP_LRP: case OP_CND: case OP_CMP:
            return 4;
        case OP_DEF:
            return 5;
        default:
            return 3;
    }
}

static void parse_src(UINT tok, V7Src *s)
{
    s->Type = (BYTE)(((tok >> 28) & 7) | ((tok >> 8) & 0x18));
    s->Num = (USHORT)(tok & 0x7FF);
    s->Rel = (tok >> 13) & 1;
    UINT swz = (tok >> 16) & 0xFF;
    for (int i = 0; i < 4; i++)
        s->Swz[i] = (BYTE)((swz >> (2 * i)) & 3);
    s->Mod = (BYTE)((tok >> 24) & 0xF);
    s->RelType = V7R_ADDR;
    s->RelComp = 0;
}

static void parse_dst(UINT tok, V7Dst *d)
{
    d->Type = (BYTE)(((tok >> 28) & 7) | ((tok >> 8) & 0x18));
    d->Num = (USHORT)(tok & 0x7FF);
    d->Rel = (tok >> 13) & 1;
    d->Mask = (BYTE)((tok >> 16) & 0xF);
    d->Sat = (tok >> 20) & 1;
    UINT shift = (tok >> 24) & 0xF;
    d->Shift = (signed char)(shift & 8 ? (int)shift - 16 : (int)shift);
}

static BOOL has_dst(UINT op)
{
    switch (op)
    {
        case OP_NOP: case OP_CALL: case OP_CALLNZ: case OP_LOOP: case OP_RET: case OP_ENDLOOP: case OP_LABEL:
        case OP_REP: case OP_ENDREP: case OP_IF: case OP_IFC: case OP_ELSE: case OP_ENDIF: case OP_BREAK:
        case OP_BREAKC: case OP_BREAKP: case OP_PHASE:
            return FALSE;
        default:
            return TRUE;
    }
}

void v7_shader_free(V7Shader *s)
{
    if (!s)
        return;
    v7_free(s->Code);
    v7_free(s->Defs);
    v7_free(s);
}

V7Shader *v7_shader_parse(V7Device *dev, const UINT *code, UINT size, BOOL pixel)
{
    UINT ntok = size / 4;
    if (ntok < 2)
        return NULL;
    V7Shader *sh = (V7Shader *)v7_alloc(sizeof(V7Shader));
    if (!sh)
        return NULL;
    UINT ver = code[0];
    sh->Pixel = pixel;
    sh->Major = (ver >> 8) & 0xFF;
    sh->Minor = ver & 0xFF;
    sh->Code = (V7Inst *)v7_alloc(sizeof(V7Inst) * (ntok + 1));
    sh->Defs = v7_alloc(sizeof(*sh->Defs) * (ntok / 5 + 1));
    for (int i = 0; i < 16; i++)
        sh->Labels[i] = (UINT)-1;

    int stack[64];
    int sp = 0;
    UINT i = 1;
    while (i < ntok)
    {
        UINT tok = code[i];
        UINT op = tok & 0xFFFF;
        if (op == OP_COMMENT)
        {
            i += 1 + ((tok >> 16) & 0x7FFF);
            continue;
        }
        if (op == OP_END)
            break;
        UINT len = sh->Major >= 2 ? ((tok >> 24) & 0xF) : (UINT)sm1_params(op, pixel, sh->Major, sh->Minor);
        UINT p = i + 1, end = i + 1 + len;
        if (sh->Major < 2)
        {
            /* SM1 has no length; relative addressing has no extra token there. */
            end = p + len;
        }
        if (end > ntok)
            break;

        if (op == OP_DCL)
        {
            UINT u = code[p], dt = code[p + 1];
            V7Dst d;
            parse_dst(dt, &d);
            if (d.Type == V7R_SAMPLER && d.Num < 20)
                sh->SamplerType[d.Num] = (BYTE)((u >> 27) & 0xF);
            else if (d.Type == V7R_INPUT && d.Num < 16)
            {
                sh->In[d.Num].Usage = (BYTE)(u & 0x1F);
                sh->In[d.Num].Index = (BYTE)((u >> 16) & 0xF);
                sh->In[d.Num].Valid = 1;
            }
            else if (d.Type == V7R_OUTPUT && d.Num < 16 && !pixel && sh->Major >= 3)
            {
                sh->Out[d.Num].Usage = (BYTE)(u & 0x1F);
                sh->Out[d.Num].Index = (BYTE)((u >> 16) & 0xF);
                sh->Out[d.Num].Valid = 1;
            }
            i = end;
            continue;
        }
        if (op == OP_DEF || op == OP_DEFI || op == OP_DEFB)
        {
            V7Dst d;
            parse_dst(code[p], &d);
            UINT k = sh->NumDef++;
            sh->Defs[k].Type = d.Type;
            sh->Defs[k].Num = d.Num;
            for (int c = 0; c < 4 && p + 1 + c < end; c++)
            {
                UINT v = code[p + 1 + c];
                sh->Defs[k].F[c] = *(const float *)&v;
                sh->Defs[k].I[c] = (int)v;
            }
            i = end;
            continue;
        }
        if (op == OP_PHASE)
        {
            i = end;
            continue;
        }

        V7Inst *in = &sh->Code[sh->NumInst];
        memset(in, 0, sizeof(*in));
        in->Op = (USHORT)op;
        in->Ctl = (BYTE)((tok >> 16) & 0xFF);
        in->Jump = -1;
        if (has_dst(op) && p < end)
        {
            in->HasDst = 1;
            parse_dst(code[p++], &in->Dst);
            if (in->Dst.Rel && sh->Major >= 2 && p < end)
            {
                V7Src r;
                parse_src(code[p++], &r);
                in->Dst.RelComp = r.Swz[0];
            }
        }
        if ((tok >> 28) & 1)
        {
            /* predicate token follows the destination */
            V7Src ps;
            parse_src(code[p++], &ps);
            in->Pred = 1;
            in->PredNot = ps.Mod == 13;
            for (int c = 0; c < 4; c++)
                in->PredSwz[c] = ps.Swz[c];
        }
        while (p < end && in->NSrc < 4)
        {
            V7Src *s = &in->Src[in->NSrc++];
            parse_src(code[p++], s);
            if (s->Rel)
            {
                if (sh->Major >= 2 && p < end)
                {
                    V7Src r;
                    parse_src(code[p++], &r);
                    s->RelType = r.Type;
                    s->RelComp = r.Swz[0];
                }
                else
                {
                    s->RelType = V7R_ADDR;
                    s->RelComp = 0;
                }
            }
        }
        if (in->HasDst && in->Dst.Type == V7R_TEMP && in->Dst.Num + 1u > sh->TempCount)
            sh->TempCount = in->Dst.Num + 1;
        if (in->HasDst && in->Dst.Type == V7R_DEPTHOUT)
            sh->WritesDepth = TRUE;
        if (op == OP_TEXKILL)
            sh->UsesTexkill = TRUE;
        if (op == OP_LABEL && in->NSrc && in->Src[0].Num < 16)
            sh->Labels[in->Src[0].Num] = sh->NumInst;

        /* control flow matching */
        int idx = (int)sh->NumInst;
        switch (op)
        {
            case OP_IF:
            case OP_IFC:
            case OP_REP:
            case OP_LOOP:
                if (sp < 64)
                    stack[sp++] = idx;
                break;
            case OP_ELSE:
                if (sp > 0)
                {
                    sh->Code[stack[sp - 1]].Jump = idx;
                    stack[sp - 1] = idx;
                }
                break;
            case OP_ENDIF:
            case OP_ENDREP:
            case OP_ENDLOOP:
                if (sp > 0)
                {
                    int open = stack[--sp];
                    sh->Code[open].Jump = idx;
                    in->Jump = open;
                }
                break;
        }
        sh->NumInst++;
        i = end;
    }
    if (sh->TempCount < 12)
        sh->TempCount = 12;
    if (sh->TempCount > 32)
        sh->TempCount = 32;
    V7DBG(dev, "shader %s_%u_%u: %u instructions, %u defs", pixel ? "ps" : "vs", sh->Major, sh->Minor, sh->NumInst, sh->NumDef);
    return sh;
}

/* ------------------------------------------------------------------ */
/* Execution                                                          */
/* ------------------------------------------------------------------ */

typedef float Q[4][4]; /* [lane][component] */

static const float g_zero4[4] = {0, 0, 0, 0};

static __forceinline const float *reg_ptr(V7Exec *e, UINT type, int num, UINT lane, float *tmp)
{
    switch (type)
    {
        case V7R_TEMP:
            return (num >= 0 && num < 32) ? e->R[num][lane] : g_zero4;
        case V7R_INPUT:
            return (num >= 0 && num < 16) ? e->In[num][lane] : g_zero4;
        case V7R_CONST:
            return (num >= 0 && num < 256) ? e->Const[num] : g_zero4;
        case V7R_ADDR:
            if (e->Sh->Pixel)
                return (num >= 0 && num < 8) ? e->T[num][lane] : g_zero4;
            for (int c = 0; c < 4; c++)
                tmp[c] = (float)e->A[lane][c];
            return tmp;
        case V7R_CONSTINT:
            for (int c = 0; c < 4; c++)
                tmp[c] = (num >= 0 && num < 16) ? (float)e->ConstI[num][c] : 0.0f;
            return tmp;
        case V7R_CONSTBOOL:
            tmp[0] = tmp[1] = tmp[2] = tmp[3] = (num >= 0 && num < 16 && e->ConstB[num]) ? 1.0f : 0.0f;
            return tmp;
        case V7R_LOOP:
            tmp[0] = tmp[1] = tmp[2] = tmp[3] = (float)e->AL[lane];
            return tmp;
        case V7R_MISC:
            if (num == 0)
                return e->VPos[lane];
            tmp[0] = tmp[1] = tmp[2] = tmp[3] = e->VFace[lane];
            return tmp;
        case V7R_PRED:
            for (int c = 0; c < 4; c++)
                tmp[c] = e->P[lane][c] ? 1.0f : 0.0f;
            return tmp;
        case V7R_OUTPUT:
            if (!e->Sh->Pixel && e->Sh->Major < 3)
                return (num >= 0 && num < 8) ? e->T[num][lane] : g_zero4;
            return (num >= 0 && num < 16) ? e->Out[num][lane] : g_zero4;
        case V7R_COLOROUT:
            return (num >= 0 && num < 4) ? e->Out[num][lane] : g_zero4;
        default:
            return g_zero4;
    }
}

static void fetch(V7Exec *e, const V7Src *s, Q out)
{
    for (UINT l = 0; l < 4; l++)
    {
        float tmp[4];
        int num = s->Num;
        if (s->Rel)
        {
            if (s->RelType == V7R_LOOP)
                num += e->AL[l];
            else
                num += e->A[l][s->RelComp];
        }
        const float *r = reg_ptr(e, s->Type, num, l, tmp);
        float v[4];
        v[0] = r[s->Swz[0]];
        v[1] = r[s->Swz[1]];
        v[2] = r[s->Swz[2]];
        v[3] = r[s->Swz[3]];
        switch (s->Mod)
        {
            case 0:
                break;
            case 1: /* neg */
                for (int c = 0; c < 4; c++) v[c] = -v[c];
                break;
            case 2: /* bias */
                for (int c = 0; c < 4; c++) v[c] -= 0.5f;
                break;
            case 3: /* bias neg */
                for (int c = 0; c < 4; c++) v[c] = 0.5f - v[c];
                break;
            case 4: /* sign (bx2) */
                for (int c = 0; c < 4; c++) v[c] = 2.0f * (v[c] - 0.5f);
                break;
            case 5: /* sign neg */
                for (int c = 0; c < 4; c++) v[c] = -2.0f * (v[c] - 0.5f);
                break;
            case 6: /* complement */
                for (int c = 0; c < 4; c++) v[c] = 1.0f - v[c];
                break;
            case 7: /* x2 */
                for (int c = 0; c < 4; c++) v[c] *= 2.0f;
                break;
            case 8: /* x2 neg */
                for (int c = 0; c < 4; c++) v[c] *= -2.0f;
                break;
            case 9: /* dz */
                {
                    float z = v[2] != 0.0f ? 1.0f / v[2] : FLT_BIG;
                    v[0] *= z;
                    v[1] *= z;
                    break;
                }
            case 10: /* dw */
                {
                    float w = v[3] != 0.0f ? 1.0f / v[3] : FLT_BIG;
                    v[0] *= w;
                    v[1] *= w;
                    break;
                }
            case 11: /* abs */
                for (int c = 0; c < 4; c++) v[c] = v7_abs(v[c]);
                break;
            case 12: /* abs neg */
                for (int c = 0; c < 4; c++) v[c] = -v7_abs(v[c]);
                break;
            case 13: /* not (booleans) */
                for (int c = 0; c < 4; c++) v[c] = v[c] != 0.0f ? 0.0f : 1.0f;
                break;
        }
        out[l][0] = v[0];
        out[l][1] = v[1];
        out[l][2] = v[2];
        out[l][3] = v[3];
    }
}

static void store(V7Exec *e, const V7Inst *in, Q val, UINT lanes)
{
    const V7Dst *d = &in->Dst;
    float scale = 1.0f;
    if (d->Shift > 0)
        scale = (float)(1 << d->Shift);
    else if (d->Shift < 0)
        scale = 1.0f / (float)(1 << -d->Shift);
    for (UINT l = 0; l < 4; l++)
    {
        if (!(lanes & (1u << l)))
            continue;
        UINT mask = d->Mask;
        if (in->Pred)
        {
            for (int c = 0; c < 4; c++)
            {
                BYTE p = e->P[l][in->PredSwz[c]];
                if (in->PredNot)
                    p = !p;
                if (!p)
                    mask &= ~(1u << c);
            }
        }
        if (!mask)
            continue;
        int num = d->Num;
        if (d->Rel)
            num += e->Sh->Major >= 3 && d->RelComp < 4 ? e->AL[l] : e->A[l][0];
        float *dst = NULL;
        switch (d->Type)
        {
            case V7R_TEMP:
                if (num >= 0 && num < 32)
                    dst = e->R[num][l];
                break;
            case V7R_ADDR:
                if (e->Sh->Pixel)
                {
                    if (num >= 0 && num < 8)
                        dst = e->T[num][l];
                }
                else
                {
                    for (int c = 0; c < 4; c++)
                    {
                        if (!(mask & (1u << c)))
                            continue;
                        float v = val[l][c];
                        /* mova rounds to nearest; vs_1_1's mov a0 floors */
                        e->A[l][c] = in->Op == OP_MOVA ? v7_iround(v) : (int)v7_floor(v);
                    }
                    continue;
                }
                break;
            case V7R_RASTOUT:
                dst = num == 0 ? e->OPos[l] : (num == 1 ? e->OFog[l] : e->OPts[l]);
                break;
            case V7R_ATTROUT:
                if (num >= 0 && num < 2)
                    dst = e->OD[num][l];
                break;
            case V7R_OUTPUT:
                if (!e->Sh->Pixel && e->Sh->Major < 3)
                {
                    if (num >= 0 && num < 8)
                        dst = e->T[num][l];
                }
                else if (num >= 0 && num < 16)
                    dst = e->Out[num][l];
                break;
            case V7R_COLOROUT:
                if (num >= 0 && num < 4)
                    dst = e->Out[num][l];
                break;
            case V7R_DEPTHOUT:
                e->Depth[l] = d->Sat ? v7_sat(val[l][0]) : val[l][0];
                e->WroteDepth = TRUE;
                continue;
            case V7R_PRED:
                for (int c = 0; c < 4; c++)
                    if (mask & (1u << c))
                        e->P[l][c] = val[l][c] != 0.0f;
                continue;
            default:
                break;
        }
        if (!dst)
            continue;
        for (int c = 0; c < 4; c++)
        {
            if (!(mask & (1u << c)))
                continue;
            float v = val[l][c] * scale;
            if (d->Sat)
                v = v7_sat(v);
            dst[c] = v;
        }
    }
}

static BOOL compare(UINT ctl, float a, float b)
{
    switch (ctl)
    {
        case 1: return a > b;
        case 2: return a == b;
        case 3: return a >= b;
        case 4: return a < b;
        case 5: return a != b;
        case 6: return a <= b;
        default: return FALSE;
    }
}

static __forceinline float rcp(float x) { return x == 0.0f ? FLT_BIG : 1.0f / x; }
static __forceinline float rsq(float x)
{
    x = v7_abs(x);
    return x == 0.0f ? FLT_BIG : 1.0f / v7_sqrt(x);
}
static __forceinline float log2s(float x)
{
    x = v7_abs(x);
    return x == 0.0f ? -FLT_BIG : v7_log2(x);
}

/* texld and friends */
static void do_tex(V7Exec *e, const V7Inst *in, UINT lanes, Q coord, UINT sampler, int mode, Q ddx, Q ddy)
{
    Q res;
    float lod[4] = {0, 0, 0, 0};
    float grad[6];
    const float *g = NULL;
    /* mode: 0 implicit, 1 project, 2 bias, 3 explicit lod, 4 explicit gradients */
    if (mode == 1)
    {
        for (int l = 0; l < 4; l++)
        {
            float w = rcp(coord[l][3]);
            coord[l][0] *= w;
            coord[l][1] *= w;
            coord[l][2] *= w;
        }
    }
    if (mode == 3)
    {
        for (int l = 0; l < 4; l++)
            lod[l] = coord[l][3];
    }
    else if (mode == 4)
    {
        grad[0] = ddx[0][0];
        grad[1] = ddx[0][1];
        grad[2] = ddx[0][2];
        grad[3] = ddy[0][0];
        grad[4] = ddy[0][1];
        grad[5] = ddy[0][2];
        g = grad;
    }
    else if (e->Sh->Pixel)
    {
        /* quad layout: 0 (x,y)  1 (x+1,y)  2 (x,y+1)  3 (x+1,y+1) */
        grad[0] = coord[1][0] - coord[0][0];
        grad[1] = coord[1][1] - coord[0][1];
        grad[2] = coord[1][2] - coord[0][2];
        grad[3] = coord[2][0] - coord[0][0];
        grad[4] = coord[2][1] - coord[0][1];
        grad[5] = coord[2][2] - coord[0][2];
        g = grad;
        if (mode == 2)
            for (int l = 0; l < 4; l++)
                lod[l] = coord[l][3];
    }
    /* vertex shader samplers are the device's 16..19 (D3DVERTEXTEXTURESAMPLER0..) */
    v7_sample(e->Dev, e->Sh->Pixel ? sampler : 16 + (sampler & 3), (const float(*)[4])coord, g, lod, lanes ? 0xF : 0, res);
    store(e, in, res, lanes);
}

void v7_shader_run(V7Exec *e)
{
    const V7Shader *sh = e->Sh;
    UINT mask = e->Lanes;
    struct Frame
    {
        int Kind; /* 0 if, 1 loop/rep, 2 call */
        UINT Saved;
        UINT Cond;
        int Pc;
        int Count;
        int Step;
        UINT Brk;
        int SavedAL[4];
    } stk[40];
    int sp = 0;
    Q s0, s1, s2, s3, r;

    for (int pc = 0; pc < (int)sh->NumInst; pc++)
    {
        const V7Inst *in = &sh->Code[pc];
        UINT op = in->Op;

        /* lanes broken out of the innermost loop stay off until it ends */
        UINT brk = 0;
        for (int k = sp - 1; k >= 0; k--)
            if (stk[k].Kind == 1)
            {
                brk = stk[k].Brk;
                break;
            }

        switch (op)
        {
            case OP_IF:
            case OP_IFC:
                {
                    UINT cond = 0;
                    if (op == OP_IFC)
                    {
                        fetch(e, &in->Src[0], s0);
                        fetch(e, &in->Src[1], s1);
                        for (int l = 0; l < 4; l++)
                            if (compare(in->Ctl, s0[l][0], s1[l][0]))
                                cond |= 1u << l;
                    }
                    else
                    {
                        fetch(e, &in->Src[0], s0);
                        for (int l = 0; l < 4; l++)
                            if (s0[l][0] != 0.0f)
                                cond |= 1u << l;
                    }
                    if (sp < 40)
                    {
                        stk[sp].Kind = 0;
                        stk[sp].Saved = mask;
                        stk[sp].Cond = cond;
                        sp++;
                    }
                    mask &= cond;
                    continue;
                }
            case OP_ELSE:
                if (sp > 0)
                    mask = stk[sp - 1].Saved & ~stk[sp - 1].Cond & ~brk;
                continue;
            case OP_ENDIF:
                if (sp > 0)
                {
                    sp--;
                    mask = stk[sp].Saved & ~brk;
                }
                continue;
            case OP_REP:
            case OP_LOOP:
                {
                    UINT n = in->Src[op == OP_LOOP ? 1 : 0].Num & 15;
                    int count = e->ConstI[n][0];
                    if (count <= 0 || mask == 0)
                    {
                        if (in->Jump >= 0)
                            pc = in->Jump;
                        continue;
                    }
                    if (count > 255)
                        count = 255;
                    if (sp < 40)
                    {
                        stk[sp].Kind = 1;
                        stk[sp].Saved = mask;
                        stk[sp].Pc = pc;
                        stk[sp].Count = count;
                        stk[sp].Brk = 0;
                        stk[sp].Step = e->ConstI[n][2];
                        for (int l = 0; l < 4; l++)
                        {
                            stk[sp].SavedAL[l] = e->AL[l];
                            if (op == OP_LOOP)
                                e->AL[l] = e->ConstI[n][1];
                        }
                        sp++;
                    }
                    continue;
                }
            case OP_ENDREP:
            case OP_ENDLOOP:
                if (sp > 0)
                {
                    struct Frame *f = &stk[sp - 1];
                    if (op == OP_ENDLOOP)
                        for (int l = 0; l < 4; l++)
                            e->AL[l] += f->Step;
                    f->Count--;
                    mask &= ~f->Brk;
                    if (f->Count > 0 && mask)
                    {
                        pc = f->Pc;
                        continue;
                    }
                    mask = f->Saved;
                    if (op == OP_ENDLOOP)
                        for (int l = 0; l < 4; l++)
                            e->AL[l] = f->SavedAL[l];
                    sp--;
                }
                continue;
            case OP_BREAK:
            case OP_BREAKC:
            case OP_BREAKP:
                {
                    UINT cond = mask;
                    if (op == OP_BREAKC)
                    {
                        fetch(e, &in->Src[0], s0);
                        fetch(e, &in->Src[1], s1);
                        cond = 0;
                        for (int l = 0; l < 4; l++)
                            if (compare(in->Ctl, s0[l][0], s1[l][0]))
                                cond |= 1u << l;
                        cond &= mask;
                    }
                    else if (op == OP_BREAKP)
                    {
                        fetch(e, &in->Src[0], s0);
                        cond = 0;
                        for (int l = 0; l < 4; l++)
                            if (s0[l][0] != 0.0f)
                                cond |= 1u << l;
                        cond &= mask;
                    }
                    for (int k = sp - 1; k >= 0; k--)
                        if (stk[k].Kind == 1)
                        {
                            stk[k].Brk |= cond;
                            break;
                        }
                    mask &= ~cond;
                    continue;
                }
            case OP_CALL:
            case OP_CALLNZ:
                {
                    UINT label = in->Src[0].Num & 15;
                    UINT cond = mask;
                    if (op == OP_CALLNZ)
                    {
                        fetch(e, &in->Src[1], s1);
                        cond = 0;
                        for (int l = 0; l < 4; l++)
                            if (s1[l][0] != 0.0f)
                                cond |= 1u << l;
                        cond &= mask;
                    }
                    if (!cond || sh->Labels[label] == (UINT)-1 || sp >= 40)
                        continue;
                    stk[sp].Kind = 2;
                    stk[sp].Saved = mask;
                    stk[sp].Pc = pc;
                    sp++;
                    mask = cond;
                    pc = (int)sh->Labels[label]; /* the LABEL itself; continues after it */
                    continue;
                }
            case OP_RET:
                {
                    int k = sp - 1;
                    while (k >= 0 && stk[k].Kind != 2)
                        k--;
                    if (k < 0)
                        return; /* end of main */
                    mask = stk[k].Saved;
                    pc = stk[k].Pc;
                    sp = k;
                    continue;
                }
            case OP_LABEL:
                {
                    /* reached by falling through: main has ended */
                    int k = sp - 1;
                    while (k >= 0 && stk[k].Kind != 2)
                        k--;
                    if (k < 0)
                        return;
                    continue;
                }
            default:
                break;
        }

        if (!mask)
            continue;

        switch (op)
        {
            case OP_NOP:
                break;
            case OP_MOV:
            case OP_MOVA:
            case OP_ABS:
                fetch(e, &in->Src[0], s0);
                if (op == OP_ABS)
                    for (int l = 0; l < 4; l++)
                        for (int c = 0; c < 4; c++)
                            s0[l][c] = v7_abs(s0[l][c]);
                store(e, in, s0, mask);
                break;
            case OP_ADD:
            case OP_SUB:
            case OP_MUL:
            case OP_MIN:
            case OP_MAX:
            case OP_SLT:
            case OP_SGE:
                fetch(e, &in->Src[0], s0);
                fetch(e, &in->Src[1], s1);
                for (int l = 0; l < 4; l++)
                    for (int c = 0; c < 4; c++)
                    {
                        float a = s0[l][c], b = s1[l][c];
                        switch (op)
                        {
                            case OP_ADD: r[l][c] = a + b; break;
                            case OP_SUB: r[l][c] = a - b; break;
                            case OP_MUL: r[l][c] = a * b; break;
                            case OP_MIN: r[l][c] = a < b ? a : b; break;
                            case OP_MAX: r[l][c] = a > b ? a : b; break;
                            case OP_SLT: r[l][c] = a < b ? 1.0f : 0.0f; break;
                            default: r[l][c] = a >= b ? 1.0f : 0.0f; break;
                        }
                    }
                store(e, in, r, mask);
                break;
            case OP_MAD:
                fetch(e, &in->Src[0], s0);
                fetch(e, &in->Src[1], s1);
                fetch(e, &in->Src[2], s2);
                for (int l = 0; l < 4; l++)
                    for (int c = 0; c < 4; c++)
                        r[l][c] = s0[l][c] * s1[l][c] + s2[l][c];
                store(e, in, r, mask);
                break;
            case OP_LRP:
                fetch(e, &in->Src[0], s0);
                fetch(e, &in->Src[1], s1);
                fetch(e, &in->Src[2], s2);
                for (int l = 0; l < 4; l++)
                    for (int c = 0; c < 4; c++)
                        r[l][c] = s0[l][c] * (s1[l][c] - s2[l][c]) + s2[l][c];
                store(e, in, r, mask);
                break;
            case OP_CMP:
            case OP_CND:
                fetch(e, &in->Src[0], s0);
                fetch(e, &in->Src[1], s1);
                fetch(e, &in->Src[2], s2);
                for (int l = 0; l < 4; l++)
                    for (int c = 0; c < 4; c++)
                    {
                        BOOL t = op == OP_CMP ? s0[l][c] >= 0.0f : s0[l][c] > 0.5f;
                        r[l][c] = t ? s1[l][c] : s2[l][c];
                    }
                store(e, in, r, mask);
                break;
            case OP_RCP:
            case OP_RSQ:
            case OP_EXP:
            case OP_LOG:
            case OP_EXPP:
            case OP_LOGP:
                fetch(e, &in->Src[0], s0);
                for (int l = 0; l < 4; l++)
                {
                    float x = s0[l][3];
                    if (op == OP_EXPP && sh->Major < 2)
                    {
                        float fl = v7_floor(x);
                        r[l][0] = v7_exp2(fl);
                        r[l][1] = x - fl;
                        r[l][2] = v7_exp2(x);
                        r[l][3] = 1.0f;
                        continue;
                    }
                    if (op == OP_LOGP && sh->Major < 2)
                    {
                        float ax = v7_abs(x);
                        if (ax == 0.0f)
                        {
                            r[l][0] = r[l][1] = r[l][2] = -FLT_BIG;
                        }
                        else
                        {
                            float lg = v7_log2(ax);
                            float ex = v7_floor(lg);
                            r[l][0] = ex;
                            r[l][1] = ax / v7_exp2(ex);
                            r[l][2] = lg;
                        }
                        r[l][3] = 1.0f;
                        continue;
                    }
                    float v;
                    switch (op)
                    {
                        case OP_RCP: v = rcp(x); break;
                        case OP_RSQ: v = rsq(x); break;
                        case OP_EXP: case OP_EXPP: v = v7_exp2(x); break;
                        default: v = log2s(x); break;
                    }
                    r[l][0] = r[l][1] = r[l][2] = r[l][3] = v;
                }
                store(e, in, r, mask);
                break;
            case OP_POW:
                fetch(e, &in->Src[0], s0);
                fetch(e, &in->Src[1], s1);
                for (int l = 0; l < 4; l++)
                {
                    float v = v7_pow(v7_abs(s0[l][3]), s1[l][3]);
                    r[l][0] = r[l][1] = r[l][2] = r[l][3] = v;
                }
                store(e, in, r, mask);
                break;
            case OP_FRC:
                fetch(e, &in->Src[0], s0);
                for (int l = 0; l < 4; l++)
                    for (int c = 0; c < 4; c++)
                        r[l][c] = v7_frac(s0[l][c]);
                store(e, in, r, mask);
                break;
            case OP_DP3:
            case OP_DP4:
                fetch(e, &in->Src[0], s0);
                fetch(e, &in->Src[1], s1);
                for (int l = 0; l < 4; l++)
                {
                    float v = s0[l][0] * s1[l][0] + s0[l][1] * s1[l][1] + s0[l][2] * s1[l][2];
                    if (op == OP_DP4)
                        v += s0[l][3] * s1[l][3];
                    r[l][0] = r[l][1] = r[l][2] = r[l][3] = v;
                }
                store(e, in, r, mask);
                break;
            case OP_DP2ADD:
                fetch(e, &in->Src[0], s0);
                fetch(e, &in->Src[1], s1);
                fetch(e, &in->Src[2], s2);
                for (int l = 0; l < 4; l++)
                {
                    float v = s0[l][0] * s1[l][0] + s0[l][1] * s1[l][1] + s2[l][0];
                    r[l][0] = r[l][1] = r[l][2] = r[l][3] = v;
                }
                store(e, in, r, mask);
                break;
            case OP_M4x4:
            case OP_M4x3:
            case OP_M3x4:
            case OP_M3x3:
            case OP_M3x2:
                {
                    int cols = (op == OP_M4x4 || op == OP_M4x3) ? 4 : 3;
                    int rows = op == OP_M4x4 || op == OP_M3x4 ? 4 : (op == OP_M3x2 ? 2 : 3);
                    fetch(e, &in->Src[0], s0);
                    for (int l = 0; l < 4; l++)
                        r[l][3] = r[l][2] = r[l][1] = r[l][0] = 0.0f;
                    for (int k = 0; k < rows; k++)
                    {
                        V7Src m = in->Src[1];
                        m.Num = (USHORT)(m.Num + k);
                        fetch(e, &m, s1);
                        for (int l = 0; l < 4; l++)
                        {
                            float v = 0.0f;
                            for (int c = 0; c < cols; c++)
                                v += s0[l][c] * s1[l][c];
                            r[l][k] = v;
                        }
                    }
                    store(e, in, r, mask);
                    break;
                }
            case OP_LIT:
                fetch(e, &in->Src[0], s0);
                for (int l = 0; l < 4; l++)
                {
                    float x = s0[l][0], y = s0[l][1], w = s0[l][3];
                    if (w < -127.9961f)
                        w = -127.9961f;
                    if (w > 127.9961f)
                        w = 127.9961f;
                    r[l][0] = 1.0f;
                    r[l][1] = x > 0.0f ? x : 0.0f;
                    r[l][2] = (x > 0.0f && y > 0.0f) ? v7_pow(y, w) : 0.0f;
                    r[l][3] = 1.0f;
                }
                store(e, in, r, mask);
                break;
            case OP_DST:
                fetch(e, &in->Src[0], s0);
                fetch(e, &in->Src[1], s1);
                for (int l = 0; l < 4; l++)
                {
                    r[l][0] = 1.0f;
                    r[l][1] = s0[l][1] * s1[l][1];
                    r[l][2] = s0[l][2];
                    r[l][3] = s1[l][3];
                }
                store(e, in, r, mask);
                break;
            case OP_CRS:
                fetch(e, &in->Src[0], s0);
                fetch(e, &in->Src[1], s1);
                for (int l = 0; l < 4; l++)
                {
                    r[l][0] = s0[l][1] * s1[l][2] - s0[l][2] * s1[l][1];
                    r[l][1] = s0[l][2] * s1[l][0] - s0[l][0] * s1[l][2];
                    r[l][2] = s0[l][0] * s1[l][1] - s0[l][1] * s1[l][0];
                    r[l][3] = 0.0f;
                }
                store(e, in, r, mask);
                break;
            case OP_SGN:
                fetch(e, &in->Src[0], s0);
                for (int l = 0; l < 4; l++)
                    for (int c = 0; c < 4; c++)
                        r[l][c] = s0[l][c] > 0.0f ? 1.0f : (s0[l][c] < 0.0f ? -1.0f : 0.0f);
                store(e, in, r, mask);
                break;
            case OP_NRM:
                fetch(e, &in->Src[0], s0);
                for (int l = 0; l < 4; l++)
                {
                    float d = s0[l][0] * s0[l][0] + s0[l][1] * s0[l][1] + s0[l][2] * s0[l][2];
                    float k = rsq(d);
                    for (int c = 0; c < 4; c++)
                        r[l][c] = s0[l][c] * k;
                }
                store(e, in, r, mask);
                break;
            case OP_SINCOS:
                fetch(e, &in->Src[0], s0);
                for (int l = 0; l < 4; l++)
                {
                    float x = sh->Major >= 3 ? s0[l][0] : s0[l][3];
                    r[l][0] = v7_cos(x);
                    r[l][1] = v7_sin(x);
                    r[l][2] = r[l][3] = 0.0f;
                }
                store(e, in, r, mask);
                break;
            case OP_SETP:
                fetch(e, &in->Src[0], s0);
                fetch(e, &in->Src[1], s1);
                for (int l = 0; l < 4; l++)
                    for (int c = 0; c < 4; c++)
                        r[l][c] = compare(in->Ctl, s0[l][c], s1[l][c]) ? 1.0f : 0.0f;
                store(e, in, r, mask);
                break;
            case OP_DSX:
            case OP_DSY:
                fetch(e, &in->Src[0], s0);
                for (int c = 0; c < 4; c++)
                {
                    float d0, d1;
                    if (op == OP_DSX)
                    {
                        d0 = s0[1][c] - s0[0][c];
                        d1 = s0[3][c] - s0[2][c];
                        r[0][c] = r[1][c] = d0;
                        r[2][c] = r[3][c] = d1;
                    }
                    else
                    {
                        d0 = s0[2][c] - s0[0][c];
                        d1 = s0[3][c] - s0[1][c];
                        r[0][c] = r[2][c] = d0;
                        r[1][c] = r[3][c] = d1;
                    }
                }
                store(e, in, r, mask);
                break;
            case OP_TEXKILL:
                {
                    V7Src s;
                    memset(&s, 0, sizeof(s));
                    s.Type = in->Dst.Type;
                    s.Num = in->Dst.Num;
                    s.Swz[0] = 0;
                    s.Swz[1] = 1;
                    s.Swz[2] = 2;
                    s.Swz[3] = 3;
                    fetch(e, &s, s0);
                    UINT cm = in->Dst.Mask ? in->Dst.Mask : 7;
                    if (sh->Major < 2)
                        cm = 7;
                    for (int l = 0; l < 4; l++)
                        for (int c = 0; c < 4; c++)
                            if ((cm & (1u << c)) && s0[l][c] < 0.0f && (mask & (1u << l)))
                                e->Killed |= 1u << l;
                    break;
                }
            case OP_TEX:
                if (sh->Pixel && sh->Major < 2)
                {
                    /* ps_1_x: tex tN samples stage N at texcoord N; ps_1_4: texld rN, tM */
                    UINT stage = in->Dst.Num;
                    if (sh->Minor == 4 && in->NSrc)
                    {
                        fetch(e, &in->Src[0], s0);
                    }
                    else
                    {
                        for (int l = 0; l < 4; l++)
                            memcpy(s0[l], e->T[stage & 7][l], 16);
                    }
                    do_tex(e, in, mask, s0, stage, 0, NULL, NULL);
                }
                else
                {
                    fetch(e, &in->Src[0], s0);
                    UINT smp = in->Src[1].Num;
                    int mode = in->Ctl == 1 ? 1 : (in->Ctl == 2 ? 2 : 0);
                    do_tex(e, in, mask, s0, smp, mode, NULL, NULL);
                }
                break;
            case OP_TEXLDL:
                fetch(e, &in->Src[0], s0);
                do_tex(e, in, mask, s0, in->Src[1].Num, 3, NULL, NULL);
                break;
            case OP_TEXLDD:
                fetch(e, &in->Src[0], s0);
                fetch(e, &in->Src[2], s2);
                fetch(e, &in->Src[3], s3);
                do_tex(e, in, mask, s0, in->Src[1].Num, 4, s2, s3);
                break;
            case OP_TEXCOORD:
                if (sh->Minor == 4 && in->NSrc)
                {
                    fetch(e, &in->Src[0], s0);
                    store(e, in, s0, mask);
                }
                else
                {
                    UINT n = in->Dst.Num & 7;
                    for (int l = 0; l < 4; l++)
                        for (int c = 0; c < 4; c++)
                            r[l][c] = c == 3 ? 1.0f : v7_sat(e->T[n][l][c]);
                    store(e, in, r, mask);
                }
                break;
            default:
                /* ps_1_x texture-addressing ops and the like: unsupported */
                break;
        }
    }
}


/* ===================================================================== */
/* Translation to TGSI text for host rendering (virgl).                  */
/*                                                                        */
/* Covers vs_1_1-vs_3_0 and ps_1_1-ps_3_0 as the CPU interpreter above    */
/* does, including ps_1_x modifiers, loops on integer constants,          */
/* predication and vertex textures. Anything else fails, and the draw     */
/* stays on the CPU.                                                      */
/*                                                                        */
/* Temporaries: TEMP[0..T-1] are D3D's r#; above them, at T + the X_*    */
/* offsets below, the translator's own.                                   */
/* ===================================================================== */

enum
{
    X_SCRATCH = 0,  /* 4: NRM, CRS, CND, DP2ADD, comparisons */
    X_MOD = 4,      /* 3: ps_1_x source modifiers */
    X_POS = 7,      /* vs: oPos, fixed up at the end */
    X_TEX = 8,      /* 6: ps_1_1-1.3 texture registers t# */
    X_PRED = 14,    /* p0 */
    X_RES = 15,     /* a result to shift, or to write under a predicate */
    X_LOOP = 16,    /* 4: loop counters (x count, z aL, w step) by depth */
    X_COUNT = 20,
};

typedef struct Tg
{
    char *b;
    int n, cap;
    BOOL fail;
    const char *why;
    const V7Shader *sh;
    V7TgsiLayout *lay;
    int defImm[256];   /* c# -> IMM index, or -1 */
    int defIImm[16];   /* i# */
    int defBImm[16];   /* b# */
    UINT T;            /* first translator temporary */
    int oneImm;        /* IMM { 2, 0.5, 0, 1 } */
    int scaleImm;      /* IMM { 2, 4, 8, 0.5 } */
    int scale2Imm;     /* IMM { 0.25, 0.125, -1, 0 } */
    UINT loopDepth;
    BYTE loopKind[4];  /* 1 rep, 2 loop */
    BOOL ps1;          /* ps_1_1 - ps_1_3 */
    BOOL ps14;         /* ps_1_4 */
    UINT modUsed;      /* X_MOD temporaries taken by the current instruction */
} Tg;

static void tg_put(Tg *t, const char *s)
{
    while (*s)
    {
        if (t->n + 1 >= t->cap)
        {
            t->fail = TRUE;
            t->why = "output full";
            return;
        }
        t->b[t->n++] = *s++;
    }
    t->b[t->n] = 0;
}

static void tg_fmt(Tg *t, const char *fmt, ...)
{
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    v7_vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    tg_put(t, tmp);
}

/* A float as d.dddddddde[-]n: 9 significant digits round-trip a float. */
static void tg_float(Tg *t, float f)
{
    double x = f;
    if (x != x)
    {
        tg_put(t, "0.0");
        return;
    }
    const char *sign = "";
    if (x < 0)
    {
        sign = "-";
        x = -x;
    }
    if (x == 0)
    {
        tg_fmt(t, "%s0.0", sign);
        return;
    }
    if (x > 3.4e38)
        x = 3.4e38;
    int e = 0;
    while (x >= 10.0)
    {
        x /= 10.0;
        e++;
    }
    while (x < 1.0)
    {
        x *= 10.0;
        e--;
    }
    unsigned long long m = (unsigned long long)(x * 100000000.0 + 0.5);
    if (m >= 1000000000ull)
    {
        m /= 10;
        e++;
    }
    tg_fmt(t, "%s%u.%08ue%d", sign, (UINT)(m / 100000000ull), (UINT)(m % 100000000ull), e);
}

static void tg_fail(Tg *t, const char *why)
{
    if (!t->fail)
    {
        t->fail = TRUE;
        t->why = why;
    }
}

static const char g_comp[4] = {'x', 'y', 'z', 'w'};

static UINT X(const Tg *t, UINT which)
{
    return t->T + which;
}

/* A register reference without modifiers or swizzle: "TEMP[3]". */
static void tg_reg(Tg *t, BYTE type, UINT num, BYTE rel, BYTE relType, BYTE relComp)
{
    const V7Shader *sh = t->sh;
    const V7TgsiLayout *lay = t->lay;
    switch (type)
    {
        case V7R_TEMP:
            tg_fmt(t, "TEMP[%u]", num);
            return;
        case V7R_CONST:
            if (rel)
            {
                if (relType == V7R_LOOP)
                    tg_fmt(t, "CONST[ADDR[1].x+%u]", num);
                else
                    tg_fmt(t, "CONST[ADDR[0].%c+%u]", g_comp[relComp & 3], num);
                return;
            }
            if (num < 256 && t->defImm[num] >= 0)
            {
                tg_fmt(t, "IMM[%d]", t->defImm[num]);
                return;
            }
            tg_fmt(t, "CONST[%u]", num);
            return;
        case V7R_CONSTINT:
            if (num < 16 && t->defIImm[num] >= 0)
                tg_fmt(t, "IMM[%d]", t->defIImm[num]);
            else
                tg_fmt(t, "CONST[%u]", lay->IntConst + (num & 15));
            return;
        case V7R_CONSTBOOL:
            if (num < 16 && t->defBImm[num] >= 0)
                tg_fmt(t, "IMM[%d]", t->defBImm[num]);
            else
                tg_fmt(t, "CONST[%u]", lay->BoolConst + (num & 15));
            return;
        case V7R_INPUT:
            if (num >= 16)
                break;
            tg_fmt(t, "IN[%u]", lay->InMap[num]);
            return;
        case V7R_ADDR: /* vs: a0; ps: t# */
            if (sh->Pixel)
            {
                if (t->ps1)
                    tg_fmt(t, "TEMP[%u]", X(t, X_TEX) + (num % 6));
                else
                    tg_fmt(t, "IN[%u]", lay->TexIn[num & 7]);
                return;
            }
            tg_put(t, "ADDR[0]");
            return;
        case V7R_LOOP:
            if (!t->loopDepth)
                break;
            tg_fmt(t, "TEMP[%u]", X(t, X_LOOP) + t->loopDepth - 1);
            return;
        case V7R_PRED:
            tg_fmt(t, "TEMP[%u]", X(t, X_PRED));
            return;
        case V7R_RASTOUT:
            if (num == 0)
            {
                tg_fmt(t, "TEMP[%u]", X(t, X_POS));
                return;
            }
            tg_fmt(t, "OUT[%u]", num == 1 ? lay->FogOut : lay->PsizeOut);
            return;
        case V7R_ATTROUT:
            tg_fmt(t, "OUT[%u]", lay->ColorOut[num & 1]);
            return;
        case V7R_OUTPUT: /* vs: oT# (sm1/2) / o# (sm3) */
            if (sh->Major >= 3)
            {
                if (num < 16 && sh->Out[num].Usage == D3DDECLUSAGE_POSITION && sh->Out[num].Index == 0)
                {
                    tg_fmt(t, "TEMP[%u]", X(t, X_POS));
                    return;
                }
                tg_fmt(t, "OUT[%u]", lay->OutMap[num & 15]);
                return;
            }
            tg_fmt(t, "OUT[%u]", lay->TexOut[num & 7]);
            return;
        case V7R_COLOROUT:
            tg_fmt(t, "OUT[%u]", num & 3);
            return;
        case V7R_DEPTHOUT:
            tg_fmt(t, "OUT[%u]", lay->DepthOut);
            return;
        case V7R_MISC:
            if (num == 0)
            {
                tg_fmt(t, "IN[%u]", lay->PosIn);
                return;
            }
            if (num == 1)
            {
                tg_fmt(t, "IN[%u]", lay->FaceIn);
                return;
            }
            break;
    }
    tg_fail(t, "unsupported register");
}

/* A source as written, with neg/abs only (the ps_1_x modifiers are
 * expanded beforehand, see tg_prep). */
static void tg_src(Tg *t, const V7Src *s, BOOL forceAbs, BOOL negate)
{
    BOOL neg = negate, abs = forceAbs;
    switch (s->Mod)
    {
        case 0: break;
        case 1: neg = !neg; break;
        case 11: abs = TRUE; break;
        case 12: abs = TRUE; neg = !neg; break;
        case 13: neg = !neg; break; /* "not" on a boolean: used as a predicate, see callers */
        default: tg_fail(t, "source modifier"); return;
    }
    if (s->Rel && s->Type != V7R_CONST)
        tg_fail(t, "relative addressing");
    if (neg)
        tg_put(t, "-");
    if (abs)
        tg_put(t, "|");
    tg_reg(t, s->Type, s->Num, s->Rel, s->RelType, s->RelComp);
    tg_fmt(t, ".%c%c%c%c", g_comp[s->Swz[0]], g_comp[s->Swz[1]], g_comp[s->Swz[2]], g_comp[s->Swz[3]]);
    if (abs)
        tg_put(t, "|");
}

/* The same source with each component replaced by component c. */
static void tg_src1(Tg *t, const V7Src *s, int c, BOOL abs)
{
    V7Src r = *s;
    BYTE k = s->Swz[c];
    r.Swz[0] = r.Swz[1] = r.Swz[2] = r.Swz[3] = k;
    tg_src(t, &r, abs, FALSE);
}

/* ps_1_x source modifiers (bias, bx2, complement, x2, dz, dw): computed
 * into a temporary, and the source rewritten to read it. */
static void tg_prep(Tg *t, V7Src *s)
{
    if (s->Mod < 2 || s->Mod > 10)
        return;
    if (t->modUsed >= 3)
    {
        tg_fail(t, "too many modified sources");
        return;
    }
    UINT tmp = X(t, X_MOD) + t->modUsed++;
    V7Src plain = *s;
    plain.Mod = 0;
    int o = t->oneImm;
    switch (s->Mod)
    {
        case 2: /* bias: x - 0.5 */
        case 3:
            tg_fmt(t, "ADD TEMP[%u], ", tmp);
            tg_src(t, &plain, FALSE, FALSE);
            tg_fmt(t, ", -IMM[%d].yyyy\n", o);
            break;
        case 4: /* bx2: 2x - 1 */
        case 5:
            tg_fmt(t, "MAD TEMP[%u], ", tmp);
            tg_src(t, &plain, FALSE, FALSE);
            tg_fmt(t, ", IMM[%d].xxxx, -IMM[%d].wwww\n", o, o);
            break;
        case 6: /* complement: 1 - x */
            tg_fmt(t, "ADD TEMP[%u], IMM[%d].wwww, ", tmp, o);
            tg_src(t, &plain, FALSE, TRUE);
            tg_put(t, "\n");
            break;
        case 7: /* x2 */
        case 8:
            tg_fmt(t, "ADD TEMP[%u], ", tmp);
            tg_src(t, &plain, FALSE, FALSE);
            tg_put(t, ", ");
            tg_src(t, &plain, FALSE, FALSE);
            tg_put(t, "\n");
            break;
        case 9:  /* dz: divide by z */
        case 10: /* dw: divide by w */
            {
                int c = s->Mod == 9 ? 2 : 3;
                tg_fmt(t, "RCP TEMP[%u].w, ", tmp);
                tg_src1(t, &plain, c, FALSE);
                tg_fmt(t, "\nMUL TEMP[%u].xyz, ", tmp);
                tg_src(t, &plain, FALSE, FALSE);
                tg_fmt(t, ", TEMP[%u].wwww\n", tmp);
                break;
            }
    }
    BOOL neg = s->Mod == 3 || s->Mod == 5 || s->Mod == 8;
    memset(s, 0, sizeof(*s));
    s->Type = V7R_TEMP;
    s->Num = (USHORT)tmp;
    s->Mod = neg ? 1 : 0;
    s->Swz[0] = 0, s->Swz[1] = 1, s->Swz[2] = 2, s->Swz[3] = 3;
}

static void tg_dst(Tg *t, const V7Dst *d, BYTE mask)
{
    if (d->Rel)
        tg_fail(t, "relative destination");
    tg_reg(t, d->Type, d->Num, 0, 0, 0);
    if (mask != 0xF)
    {
        tg_put(t, ".");
        for (int c = 0; c < 4; c++)
            if (mask & (1 << c))
                tg_fmt(t, "%c", g_comp[c]);
    }
}

static void tg_op(Tg *t, const char *op, const V7Inst *in)
{
    tg_put(t, op);
    if (in->HasDst && in->Dst.Sat)
        tg_put(t, "_SAT");
    tg_put(t, " ");
}

/* "OP dst, src0, src1..." with the instruction's own operands */
static void tg_simple(Tg *t, const char *op, const V7Inst *in, int nsrc)
{
    tg_op(t, op, in);
    tg_dst(t, &in->Dst, in->Dst.Mask);
    for (int i = 0; i < nsrc; i++)
    {
        tg_put(t, ", ");
        tg_src(t, &in->Src[i], FALSE, FALSE);
    }
    tg_put(t, "\n");
}

static const char *tg_target(BYTE samplerType)
{
    switch (samplerType)
    {
        case 3: return "CUBE";
        case 4: return "3D";
        default: return "2D";
    }
}

static const char *g_cmp[7] = {0, "SGT", "SEQ", "SGE", "SLT", "SNE", "SLE"};

/* The sampler a texture instruction uses, recorded for the draw. */
static UINT tg_sampler(Tg *t, UINT smp)
{
    if (t->sh->Pixel)
    {
        if (smp < 16)
            t->lay->SamplerMask |= 1u << smp;
    }
    else if (smp < 4)
        t->lay->VsSamplerMask |= 1u << smp;
    return smp;
}

/* Emits one instruction with its own destination (shifts and predicates
 * are handled by the caller, tg_inst). */
static void tg_body(Tg *t, const V7Inst *in)
{
    const V7Shader *sh = t->sh;
    UINT S = X(t, X_SCRATCH);
    switch (in->Op)
    {
        case OP_NOP:
            return;
        case OP_MOV:
            if (!sh->Pixel && in->Dst.Type == V7R_ADDR)
            {
                tg_put(t, sh->Major >= 2 ? "ARR ADDR[0], " : "ARL ADDR[0], ");
                tg_src(t, &in->Src[0], FALSE, FALSE);
                tg_put(t, "\n");
                return;
            }
            tg_simple(t, "MOV", in, 1);
            return;
        case OP_MOVA:
            tg_put(t, "ARR ADDR[0], ");
            tg_src(t, &in->Src[0], FALSE, FALSE);
            tg_put(t, "\n");
            return;
        case OP_ADD: tg_simple(t, "ADD", in, 2); return;
        case OP_SUB:
            tg_op(t, "ADD", in);
            tg_dst(t, &in->Dst, in->Dst.Mask);
            tg_put(t, ", ");
            tg_src(t, &in->Src[0], FALSE, FALSE);
            tg_put(t, ", ");
            tg_src(t, &in->Src[1], FALSE, TRUE);
            tg_put(t, "\n");
            return;
        case OP_MAD: tg_simple(t, "MAD", in, 3); return;
        case OP_MUL: tg_simple(t, "MUL", in, 2); return;
        case OP_DP3: tg_simple(t, "DP3", in, 2); return;
        case OP_DP4: tg_simple(t, "DP4", in, 2); return;
        case OP_MIN: tg_simple(t, "MIN", in, 2); return;
        case OP_MAX: tg_simple(t, "MAX", in, 2); return;
        case OP_SLT: tg_simple(t, "SLT", in, 2); return;
        case OP_SGE: tg_simple(t, "SGE", in, 2); return;
        case OP_LRP: tg_simple(t, "LRP", in, 3); return;
        case OP_FRC: tg_simple(t, "FRC", in, 1); return;
        case OP_LIT: tg_simple(t, "LIT", in, 1); return;
        case OP_DST: tg_simple(t, "DST", in, 2); return;
        case OP_DSX: tg_simple(t, "DDX", in, 1); return;
        case OP_DSY: tg_simple(t, "DDY", in, 1); return;
        case OP_SGN: tg_simple(t, "SSG", in, 1); return;
        case OP_RCP:
        case OP_RSQ:
        case OP_EXP:
        case OP_EXPP:
        case OP_LOG:
        case OP_LOGP:
            {
                const char *op = in->Op == OP_RCP ? "RCP" : in->Op == OP_RSQ ? "RSQ" :
                                 (in->Op == OP_EXP || in->Op == OP_EXPP) ? "EX2" : "LG2";
                BOOL abs = in->Op == OP_RSQ || in->Op == OP_LOG || in->Op == OP_LOGP;
                tg_op(t, op, in);
                tg_dst(t, &in->Dst, in->Dst.Mask);
                tg_put(t, ", ");
                tg_src1(t, &in->Src[0], 3, abs); /* the replicated component */
                tg_put(t, "\n");
                return;
            }
        case OP_POW:
            tg_op(t, "POW", in);
            tg_dst(t, &in->Dst, in->Dst.Mask);
            tg_put(t, ", ");
            tg_src1(t, &in->Src[0], 3, TRUE);
            tg_put(t, ", ");
            tg_src1(t, &in->Src[1], 3, FALSE);
            tg_put(t, "\n");
            return;
        case OP_ABS:
            tg_op(t, "MOV", in);
            tg_dst(t, &in->Dst, in->Dst.Mask);
            tg_put(t, ", ");
            tg_src(t, &in->Src[0], TRUE, FALSE);
            tg_put(t, "\n");
            return;
        case OP_NRM:
            tg_fmt(t, "DP3 TEMP[%u].x, ", S);
            tg_src(t, &in->Src[0], FALSE, FALSE);
            tg_put(t, ", ");
            tg_src(t, &in->Src[0], FALSE, FALSE);
            tg_fmt(t, "\nRSQ TEMP[%u].x, TEMP[%u].xxxx\n", S, S);
            tg_op(t, "MUL", in);
            tg_dst(t, &in->Dst, in->Dst.Mask);
            tg_put(t, ", ");
            tg_src(t, &in->Src[0], FALSE, FALSE);
            tg_fmt(t, ", TEMP[%u].xxxx\n", S);
            return;
        case OP_CRS:
            /* a x b = a.yzx * b.zxy - a.zxy * b.yzx */
            {
                V7Src a = in->Src[0], b = in->Src[1], a1 = a, b1 = b, a2 = a, b2 = b;
                static const BYTE yzx[4] = {1, 2, 0, 3}, zxy[4] = {2, 0, 1, 3};
                for (int c = 0; c < 4; c++)
                {
                    a1.Swz[c] = a.Swz[yzx[c]];
                    b1.Swz[c] = b.Swz[zxy[c]];
                    a2.Swz[c] = a.Swz[zxy[c]];
                    b2.Swz[c] = b.Swz[yzx[c]];
                }
                tg_fmt(t, "MUL TEMP[%u], ", S);
                tg_src(t, &a2, FALSE, FALSE);
                tg_put(t, ", ");
                tg_src(t, &b2, FALSE, FALSE);
                tg_put(t, "\n");
                tg_op(t, "MAD", in);
                tg_dst(t, &in->Dst, (BYTE)(in->Dst.Mask & 7));
                tg_put(t, ", ");
                tg_src(t, &a1, FALSE, FALSE);
                tg_put(t, ", ");
                tg_src(t, &b1, FALSE, FALSE);
                tg_fmt(t, ", -TEMP[%u]\n", S);
                return;
            }
        case OP_SINCOS:
            if (in->Dst.Mask & 1)
            {
                tg_op(t, "COS", in);
                tg_dst(t, &in->Dst, 1);
                tg_put(t, ", ");
                tg_src1(t, &in->Src[0], sh->Major >= 3 ? 0 : 3, FALSE);
                tg_put(t, "\n");
            }
            if (in->Dst.Mask & 2)
            {
                tg_op(t, "SIN", in);
                tg_dst(t, &in->Dst, 2);
                tg_put(t, ", ");
                tg_src1(t, &in->Src[0], sh->Major >= 3 ? 0 : 3, FALSE);
                tg_put(t, "\n");
            }
            return;
        case OP_M4x4:
        case OP_M4x3:
        case OP_M3x4:
        case OP_M3x3:
        case OP_M3x2:
            {
                int rows = (in->Op == OP_M4x4 || in->Op == OP_M3x4) ? 4 : (in->Op == OP_M3x2 ? 2 : 3);
                const char *dp = (in->Op == OP_M4x4 || in->Op == OP_M4x3) ? "DP4" : "DP3";
                for (int r = 0; r < rows; r++)
                {
                    if (!(in->Dst.Mask & (1 << r)))
                        continue;
                    V7Src m = in->Src[1];
                    m.Num = (USHORT)(m.Num + r);
                    tg_op(t, dp, in);
                    tg_dst(t, &in->Dst, (BYTE)(1 << r));
                    tg_put(t, ", ");
                    tg_src(t, &in->Src[0], FALSE, FALSE);
                    tg_put(t, ", ");
                    tg_src(t, &m, FALSE, FALSE);
                    tg_put(t, "\n");
                }
                return;
            }
        case OP_CMP: /* d = s0 >= 0 ? s1 : s2;  TGSI CMP: s0 < 0 ? s1 : s2 */
            tg_op(t, "CMP", in);
            tg_dst(t, &in->Dst, in->Dst.Mask);
            tg_put(t, ", ");
            tg_src(t, &in->Src[0], FALSE, FALSE);
            tg_put(t, ", ");
            tg_src(t, &in->Src[2], FALSE, FALSE);
            tg_put(t, ", ");
            tg_src(t, &in->Src[1], FALSE, FALSE);
            tg_put(t, "\n");
            return;
        case OP_CND: /* d = s0 > 0.5 ? s1 : s2 */
            tg_fmt(t, "ADD TEMP[%u], IMM[%d].yyyy, ", S, t->oneImm);
            tg_src(t, &in->Src[0], FALSE, TRUE);
            tg_put(t, "\n");
            tg_op(t, "CMP", in);
            tg_dst(t, &in->Dst, in->Dst.Mask);
            tg_fmt(t, ", TEMP[%u], ", S);
            tg_src(t, &in->Src[1], FALSE, FALSE);
            tg_put(t, ", ");
            tg_src(t, &in->Src[2], FALSE, FALSE);
            tg_put(t, "\n");
            return;
        case OP_DP2ADD:
            tg_fmt(t, "DP2 TEMP[%u].x, ", S);
            tg_src(t, &in->Src[0], FALSE, FALSE);
            tg_put(t, ", ");
            tg_src(t, &in->Src[1], FALSE, FALSE);
            tg_put(t, "\n");
            tg_op(t, "ADD", in);
            tg_dst(t, &in->Dst, in->Dst.Mask);
            tg_fmt(t, ", TEMP[%u].xxxx, ", S);
            tg_src1(t, &in->Src[2], 0, FALSE);
            tg_put(t, "\n");
            return;
        case OP_SETP:
            if (in->Ctl < 1 || in->Ctl > 6)
            {
                tg_fail(t, "setp comparison");
                return;
            }
            tg_fmt(t, "%s TEMP[%u]", g_cmp[in->Ctl], X(t, X_PRED));
            if (in->Dst.Mask != 0xF)
            {
                tg_put(t, ".");
                for (int c = 0; c < 4; c++)
                    if (in->Dst.Mask & (1 << c))
                        tg_fmt(t, "%c", g_comp[c]);
            }
            tg_put(t, ", ");
            tg_src(t, &in->Src[0], FALSE, FALSE);
            tg_put(t, ", ");
            tg_src(t, &in->Src[1], FALSE, FALSE);
            tg_put(t, "\n");
            return;
        case OP_TEXKILL:
            {
                /* the operand is in the destination field: kill if any of xyz < 0 */
                V7Src s;
                memset(&s, 0, sizeof(s));
                s.Type = in->Dst.Type;
                s.Num = in->Dst.Num;
                s.Swz[0] = 0, s.Swz[1] = 1, s.Swz[2] = 2, s.Swz[3] = 2;
                if (t->ps1 && s.Type == V7R_ADDR)
                {
                    /* ps_1_1-1.3: the texture coordinate itself */
                    tg_fmt(t, "KILL_IF IN[%u].xyzz\n", t->lay->TexIn[s.Num & 7]);
                    return;
                }
                tg_put(t, "KILL_IF ");
                tg_src(t, &s, FALSE, FALSE);
                tg_put(t, "\n");
                return;
            }
        case OP_TEXCOORD:
            if (t->ps14)
            {
                /* texcrd rN, tM (dz/dw already applied by tg_prep) */
                tg_op(t, "MOV", in);
                tg_dst(t, &in->Dst, in->Dst.Mask);
                tg_put(t, ", ");
                tg_src(t, &in->Src[0], FALSE, FALSE);
                tg_put(t, "\n");
            }
            else
            {
                UINT n = in->Dst.Num % 6;
                tg_fmt(t, "MOV_SAT TEMP[%u], IN[%u]\nMOV TEMP[%u].w, IMM[%d].wwww\n", X(t, X_TEX) + n,
                       t->lay->TexIn[n], X(t, X_TEX) + n, t->oneImm);
            }
            return;
        case OP_TEX:
        case OP_TEXLDL:
        case OP_TEXLDD:
            {
                if (sh->Pixel && sh->Major < 2)
                {
                    /* ps_1_1-1.3: tex tN samples stage N at texcoord N into tN;
                     * ps_1_4: texld rN, src samples stage N */
                    UINT stage = tg_sampler(t, in->Dst.Num);
                    if (t->ps14)
                    {
                        tg_op(t, "TEX", in);
                        tg_dst(t, &in->Dst, in->Dst.Mask);
                        tg_put(t, ", ");
                        tg_src(t, &in->Src[0], FALSE, FALSE);
                    }
                    else
                    {
                        UINT n = in->Dst.Num % 6;
                        tg_fmt(t, "TEX TEMP[%u], IN[%u]", X(t, X_TEX) + n, t->lay->TexIn[n]);
                    }
                    tg_fmt(t, ", SAMP[%u], 2D\n", stage);
                    return;
                }
                if (!sh->Pixel && in->Op != OP_TEXLDL)
                {
                    tg_fail(t, "vertex texture op");
                    return;
                }
                UINT smp = tg_sampler(t, in->Src[1].Num);
                const char *op = in->Op == OP_TEXLDL ? "TXL" : in->Op == OP_TEXLDD ? "TXD" :
                                 (in->Ctl & 1) ? "TXP" : (in->Ctl & 2) ? "TXB" : "TEX";
                tg_op(t, op, in);
                tg_dst(t, &in->Dst, in->Dst.Mask);
                tg_put(t, ", ");
                tg_src(t, &in->Src[0], FALSE, FALSE);
                if (in->Op == OP_TEXLDD)
                {
                    tg_put(t, ", ");
                    tg_src(t, &in->Src[2], FALSE, FALSE);
                    tg_put(t, ", ");
                    tg_src(t, &in->Src[3], FALSE, FALSE);
                }
                tg_fmt(t, ", SAMP[%u], %s\n", smp, tg_target(sh->SamplerType[smp & 15]));
                return;
            }
        case OP_TEXREG2AR:
        case OP_TEXREG2GB:
        case OP_TEXREG2RGB:
            {
                /* sample stage N at coordinates taken from another t register */
                UINT n = in->Dst.Num % 6, src = in->Src[0].Num % 6;
                const char *sw = in->Op == OP_TEXREG2AR ? "wxxx" : in->Op == OP_TEXREG2GB ? "yzzz" : "xyzz";
                tg_sampler(t, in->Dst.Num);
                tg_fmt(t, "TEX TEMP[%u], TEMP[%u].%s, SAMP[%u], 2D\n", X(t, X_TEX) + n, X(t, X_TEX) + src, sw,
                       in->Dst.Num);
                return;
            }
        case OP_TEXM3x2PAD:
        case OP_TEXM3x3PAD:
            {
                /* the row: dot(texcoord N, t source) into tN.x */
                UINT n = in->Dst.Num % 6;
                tg_fmt(t, "DP3 TEMP[%u].x, IN[%u], ", X(t, X_TEX) + n, t->lay->TexIn[n]);
                tg_src(t, &in->Src[0], FALSE, FALSE);
                tg_put(t, "\n");
                return;
            }
        case OP_TEXM3x2TEX:
        case OP_TEXM3x3TEX:
        case OP_TEXDP3TEX:
        case OP_TEXDP3:
            {
                UINT n = in->Dst.Num % 6, T = X(t, X_TEX);
                UINT rows = in->Op == OP_TEXM3x2TEX ? 2 : in->Op == OP_TEXM3x3TEX ? 3 : 1;
                tg_fmt(t, "DP3 TEMP[%u].x, IN[%u], ", S, t->lay->TexIn[n]);
                tg_src(t, &in->Src[0], FALSE, FALSE);
                tg_put(t, "\n");
                if (rows >= 2)
                    tg_fmt(t, "MOV TEMP[%u].y, TEMP[%u].xxxx\nMOV TEMP[%u].x, TEMP[%u].xxxx\n", S, S, S,
                           T + (n - 1 + 6) % 6);
                if (rows == 3)
                    tg_fmt(t, "MOV TEMP[%u].z, TEMP[%u].yyyy\nMOV TEMP[%u].y, TEMP[%u].xxxx\nMOV TEMP[%u].x, TEMP[%u].xxxx\n",
                           S, S, S, T + (n - 1 + 6) % 6, S, T + (n - 2 + 6) % 6);
                if (in->Op == OP_TEXDP3)
                {
                    tg_fmt(t, "MOV TEMP[%u], TEMP[%u].xxxx\n", T + n, S);
                    return;
                }
                tg_sampler(t, in->Dst.Num);
                tg_fmt(t, "TEX TEMP[%u], TEMP[%u], SAMP[%u], %s\n", T + n, S, in->Dst.Num,
                       rows == 3 ? "CUBE" : "2D");
                return;
            }
        case OP_IFC:
            if (in->Ctl < 1 || in->Ctl > 6)
            {
                tg_fail(t, "if comparison");
                return;
            }
            tg_fmt(t, "%s TEMP[%u].x, ", g_cmp[in->Ctl], S);
            tg_src1(t, &in->Src[0], 0, FALSE);
            tg_put(t, ", ");
            tg_src1(t, &in->Src[1], 0, FALSE);
            tg_fmt(t, "\nIF TEMP[%u].xxxx\n", S);
            return;
        case OP_IF:
            /* if b#, or if p0.c */
            if (in->Src[0].Type == V7R_PRED && in->Src[0].Mod == 13)
            {
                tg_fmt(t, "SEQ TEMP[%u].x, ", S);
                tg_src1(t, &in->Src[0], 0, FALSE);
                tg_fmt(t, ", IMM[%d].zzzz\nIF TEMP[%u].xxxx\n", t->oneImm, S);
                return;
            }
            tg_put(t, "IF ");
            tg_src1(t, &in->Src[0], 0, FALSE);
            tg_put(t, "\n");
            return;
        case OP_ELSE:
            tg_put(t, "ELSE\n");
            return;
        case OP_ENDIF:
            tg_put(t, "ENDIF\n");
            return;
        case OP_REP:
        case OP_LOOP:
            {
                if (t->loopDepth >= 4)
                {
                    tg_fail(t, "loops nested too deep");
                    return;
                }
                const V7Src *ic = &in->Src[in->Op == OP_LOOP ? 1 : 0];
                UINT L = X(t, X_LOOP) + t->loopDepth;
                /* x = iterations left, z = aL, w = step (from i#.x/.y/.z) */
                tg_fmt(t, "MOV TEMP[%u], ", L);
                tg_reg(t, ic->Type, ic->Num, 0, 0, 0);
                tg_put(t, ".xxyz\n");
                t->loopKind[t->loopDepth++] = in->Op == OP_LOOP ? 2 : 1;
                tg_fmt(t, "BGNLOOP\nSLE TEMP[%u].x, TEMP[%u].xxxx, IMM[%d].zzzz\nIF TEMP[%u].xxxx\nBRK\nENDIF\n", S, L,
                       t->oneImm, S);
                if (in->Op == OP_LOOP)
                    tg_fmt(t, "ARL ADDR[1].x, TEMP[%u].zzzz\n", L);
                return;
            }
        case OP_ENDREP:
        case OP_ENDLOOP:
            {
                if (!t->loopDepth)
                {
                    tg_fail(t, "loop end without a loop");
                    return;
                }
                UINT L = X(t, X_LOOP) + t->loopDepth - 1;
                tg_fmt(t, "ADD TEMP[%u].x, TEMP[%u].xxxx, -IMM[%d].wwww\n", L, L, t->oneImm);
                if (t->loopKind[t->loopDepth - 1] == 2)
                    tg_fmt(t, "ADD TEMP[%u].z, TEMP[%u].zzzz, TEMP[%u].wwww\n", L, L, L);
                tg_put(t, "ENDLOOP\n");
                t->loopDepth--;
                if (t->loopDepth && t->loopKind[t->loopDepth - 1] == 2)
                    tg_fmt(t, "ARL ADDR[1].x, TEMP[%u].zzzz\n", X(t, X_LOOP) + t->loopDepth - 1);
                return;
            }
        case OP_BREAK:
            tg_put(t, "BRK\n");
            return;
        case OP_BREAKC:
            if (in->Ctl < 1 || in->Ctl > 6)
            {
                tg_fail(t, "break comparison");
                return;
            }
            tg_fmt(t, "%s TEMP[%u].x, ", g_cmp[in->Ctl], S);
            tg_src1(t, &in->Src[0], 0, FALSE);
            tg_put(t, ", ");
            tg_src1(t, &in->Src[1], 0, FALSE);
            tg_fmt(t, "\nIF TEMP[%u].xxxx\nBRK\nENDIF\n", S);
            return;
        case OP_BREAKP:
            if (in->Src[0].Mod == 13)
            {
                tg_fmt(t, "SEQ TEMP[%u].x, ", S);
                tg_src1(t, &in->Src[0], 0, FALSE);
                tg_fmt(t, ", IMM[%d].zzzz\nIF TEMP[%u].xxxx\nBRK\nENDIF\n", t->oneImm, S);
                return;
            }
            tg_put(t, "IF ");
            tg_src1(t, &in->Src[0], 0, FALSE);
            tg_put(t, "\nBRK\nENDIF\n");
            return;
        default:
            tg_fail(t, "unsupported instruction");
            return;
    }
}

/* One instruction: ps_1_x source modifiers first, then the operation, its
 * result shift (ps_1_x) and its predicate. */
static void tg_inst(Tg *t, const V7Inst *in0)
{
    V7Inst in = *in0;
    t->modUsed = 0;
    for (UINT i = 0; i < in.NSrc; i++)
        tg_prep(t, &in.Src[i]);
    BOOL shift = in.HasDst && in.Dst.Shift;
    BOOL pred = in.Pred && in.HasDst;
    if (in.Pred && !in.HasDst)
    {
        tg_fail(t, "predicated flow control");
        return;
    }
    if (!shift && !pred)
    {
        tg_body(t, &in);
        return;
    }
    /* Compute into X_RES, then shift and/or write under the predicate. */
    V7Dst real = in.Dst;
    if (pred && real.Type != V7R_TEMP && !(t->ps1 && real.Type == V7R_ADDR))
    {
        tg_fail(t, "predicated write to an output");
        return;
    }
    in.Dst.Type = V7R_TEMP;
    in.Dst.Num = (USHORT)X(t, X_RES);
    in.Dst.Shift = 0;
    BOOL sat = in.Dst.Sat;
    in.Dst.Sat = 0;
    tg_body(t, &in);
    UINT R = X(t, X_RES);
    if (shift)
    {
        /* x2 x4 x8 come from scaleImm.xyz, /2 from .w, /4 /8 from scale2Imm.xy */
        int sh = real.Shift;
        const char *k = sh == 1 ? "x" : sh == 2 ? "y" : sh == 3 ? "z" : sh == -1 ? "w" : sh == -2 ? "x" : "y";
        int imm = (sh > 0 || sh == -1) ? t->scaleImm : t->scale2Imm;
        tg_fmt(t, "MUL TEMP[%u], TEMP[%u], IMM[%d].%s%s%s%s\n", R, R, imm, k, k, k, k);
    }
    if (pred)
    {
        /* real = p ? R : real;  CMP picks the second operand when the first < 0 */
        V7Src p;
        memset(&p, 0, sizeof(p));
        p.Type = V7R_PRED;
        for (int c = 0; c < 4; c++)
            p.Swz[c] = in.PredSwz[c];
        tg_put(t, sat ? "CMP_SAT " : "CMP ");
        tg_dst(t, &real, real.Mask);
        tg_put(t, ", ");
        tg_src(t, &p, FALSE, TRUE);
        if (in.PredNot)
        {
            tg_put(t, ", ");
            tg_reg(t, real.Type, real.Num, 0, 0, 0);
            tg_fmt(t, ", TEMP[%u]\n", R);
        }
        else
        {
            tg_fmt(t, ", TEMP[%u], ", R);
            tg_reg(t, real.Type, real.Num, 0, 0, 0);
            tg_put(t, "\n");
        }
        return;
    }
    tg_put(t, sat ? "MOV_SAT " : "MOV ");
    tg_dst(t, &real, real.Mask);
    tg_fmt(t, ", TEMP[%u]\n", R);
}

/*
 * Writes the shader as TGSI text into out[cap]. Returns FALSE (with a
 * reason in lay->Why) for anything the host path does not handle; the
 * caller then draws on the CPU.
 *
 * Vertex shaders also get: oPos moved by half a pixel and depth remapped
 * from D3D's [0, w] to GL's [-w, w], using CONST[FixupConst].xy = (1/width,
 * -1/height) of the viewport.
 *
 * Constant layout: c# at CONST[#]; then (vertex shaders) the fixup; then,
 * when the shader uses them, i0..i15 at IntConst (count, start, step as
 * floats) and b0..b15 at BoolConst (x = 0 or 1).
 */
BOOL v7_shader_tgsi(const V7Shader *sh, char *out, int cap, V7TgsiLayout *lay)
{
    Tg t;
    memset(&t, 0, sizeof(t));
    memset(lay, 0, sizeof(*lay));
    t.b = out;
    t.cap = cap;
    t.sh = sh;
    t.lay = lay;
    for (int i = 0; i < 256; i++)
        t.defImm[i] = -1;
    for (int i = 0; i < 16; i++)
        t.defIImm[i] = t.defBImm[i] = -1;
    t.ps1 = sh->Pixel && sh->Major == 1 && sh->Minor < 4;
    t.ps14 = sh->Pixel && sh->Major == 1 && sh->Minor == 4;
    t.T = sh->TempCount;

    tg_put(&t, sh->Pixel ? "FRAG\n" : "VERT\n");
    if (sh->Pixel)
        tg_put(&t, "PROPERTY FS_COLOR0_WRITES_ALL_CBUFS 0\n");

    /* Inputs */
    UINT nin = 0;
    if (!sh->Pixel)
    {
        for (UINT r = 0; r < 16; r++)
        {
            if (!sh->In[r].Valid)
                continue;
            lay->InMap[r] = (BYTE)nin;
            lay->InSem[nin] = sh->In[r];
            tg_fmt(&t, "DCL IN[%u]\n", nin);
            nin++;
        }
        lay->NumIn = nin;
    }
    else if (sh->Major >= 3)
    {
        for (UINT r = 0; r < 16; r++)
        {
            if (!sh->In[r].Valid)
                continue;
            lay->InMap[r] = (BYTE)nin;
            BYTE u = sh->In[r].Usage, ix = sh->In[r].Index;
            if (u == D3DDECLUSAGE_COLOR)
                tg_fmt(&t, "DCL IN[%u], COLOR[%u], PERSPECTIVE\n", nin, ix);
            else if (u == D3DDECLUSAGE_TEXCOORD)
                tg_fmt(&t, "DCL IN[%u], GENERIC[%u], PERSPECTIVE\n", nin, ix);
            else
                tg_fmt(&t, "DCL IN[%u], GENERIC[%u], PERSPECTIVE\n", nin, 10 + u * 2 + (ix & 1));
            nin++;
        }
        lay->PosIn = (BYTE)nin;
        tg_fmt(&t, "DCL IN[%u], POSITION, LINEAR\n", nin++);
        lay->FaceIn = (BYTE)nin;
        tg_fmt(&t, "DCL IN[%u], FACE, CONSTANT\n", nin++);
    }
    else
    {
        /* ps_1/ps_2: v0/v1 colors, t0..t7 texture coordinates */
        for (UINT r = 0; r < 2; r++)
        {
            lay->InMap[r] = (BYTE)nin;
            tg_fmt(&t, "DCL IN[%u], COLOR[%u], PERSPECTIVE\n", nin++, r);
        }
        for (UINT r = 0; r < 8; r++)
        {
            lay->TexIn[r] = (BYTE)nin;
            tg_fmt(&t, "DCL IN[%u], GENERIC[%u], PERSPECTIVE\n", nin++, r);
        }
    }

    /* Outputs */
    UINT nout = 0;
    if (sh->Pixel)
    {
        /* only the colors written: ANGLE's Metal backend fails on unwritten
         * fragment outputs. OUT[r] stays COLOR[r] (tg_reg). ps_1_x writes r0. */
        UINT written = 1;
        for (UINT i = 0; i < sh->NumInst; i++)
            if (sh->Code[i].HasDst && sh->Code[i].Dst.Type == V7R_COLOROUT)
                written |= 1u << (sh->Code[i].Dst.Num & 3);
        UINT top = written & 8 ? 4 : written & 4 ? 3 : written & 2 ? 2 : 1;
        for (UINT r = 0; r < top; r++)
            tg_fmt(&t, "DCL OUT[%u], COLOR[%u]\n", nout++, r);
        lay->DepthOut = (BYTE)nout;
        if (sh->WritesDepth)
            tg_fmt(&t, "DCL OUT[%u], POSITION\n", nout++);
    }
    else
    {
        lay->PosOut = (BYTE)nout;
        tg_fmt(&t, "DCL OUT[%u], POSITION\n", nout++);
        if (sh->Major >= 3)
        {
            for (UINT r = 0; r < 16; r++)
            {
                if (!sh->Out[r].Valid)
                    continue;
                BYTE u = sh->Out[r].Usage, ix = sh->Out[r].Index;
                if (u == D3DDECLUSAGE_POSITION && ix == 0)
                    continue;
                lay->OutMap[r] = (BYTE)nout;
                if (u == D3DDECLUSAGE_COLOR)
                    tg_fmt(&t, "DCL OUT[%u], COLOR[%u]\n", nout++, ix);
                else if (u == D3DDECLUSAGE_TEXCOORD)
                    tg_fmt(&t, "DCL OUT[%u], GENERIC[%u]\n", nout++, ix);
                else if (u == D3DDECLUSAGE_PSIZE)
                    tg_fmt(&t, "DCL OUT[%u], PSIZE\n", nout++);
                else if (u == D3DDECLUSAGE_FOG)
                    tg_fmt(&t, "DCL OUT[%u], GENERIC[9]\n", nout++);
                else
                    tg_fmt(&t, "DCL OUT[%u], GENERIC[%u]\n", nout++, 10 + u * 2 + (ix & 1));
            }
        }
        else
        {
            for (UINT r = 0; r < 2; r++)
            {
                lay->ColorOut[r] = (BYTE)nout;
                tg_fmt(&t, "DCL OUT[%u], COLOR[%u]\n", nout++, r);
            }
            for (UINT r = 0; r < 8; r++)
            {
                lay->TexOut[r] = (BYTE)nout;
                tg_fmt(&t, "DCL OUT[%u], GENERIC[%u]\n", nout++, r);
            }
            /* fog and point size only when written: GLES has no fog varying */
            BOOL fog = FALSE, psize = FALSE;
            for (UINT i = 0; i < sh->NumInst; i++)
                if (sh->Code[i].HasDst && sh->Code[i].Dst.Type == V7R_RASTOUT)
                {
                    if (sh->Code[i].Dst.Num == 1)
                        fog = TRUE;
                    if (sh->Code[i].Dst.Num == 2)
                        psize = TRUE;
                }
            if (fog)
            {
                lay->FogOut = (BYTE)nout;
                tg_fmt(&t, "DCL OUT[%u], GENERIC[9]\n", nout++);
            }
            if (psize)
            {
                lay->PsizeOut = (BYTE)nout;
                tg_fmt(&t, "DCL OUT[%u], PSIZE\n", nout++);
            }
        }
    }

    /* Samplers: declared ones, or for ps_1_x the stages its texture ops use */
    UINT smpMask = 0;
    for (UINT s = 0; s < 16; s++)
        if (sh->SamplerType[s])
            smpMask |= 1u << s;
    if (sh->Pixel && sh->Major < 2)
        for (UINT i = 0; i < sh->NumInst; i++)
        {
            USHORT op = sh->Code[i].Op;
            if (op == OP_TEX || op == OP_TEXREG2AR || op == OP_TEXREG2GB || op == OP_TEXREG2RGB ||
                op == OP_TEXM3x2TEX || op == OP_TEXM3x3TEX || op == OP_TEXDP3TEX)
                smpMask |= 1u << (sh->Code[i].Dst.Num & 15);
        }
    for (UINT s = 0; s < 16; s++)
        if (smpMask & (1u << s))
            tg_fmt(&t, "DCL SAMP[%u]\n", s);

    /* Constants: only those the shader reads (all of them with relative
     * addressing); a vertex shader's half-pixel fixup follows them, then
     * integer and boolean constants if used. */
    {
        UINT maxc = 0;
        BOOL rel = FALSE, ints = FALSE;
        for (UINT i = 0; i < sh->NumInst; i++)
            for (UINT k = 0; k < sh->Code[i].NSrc; k++)
            {
                const V7Src *s = &sh->Code[i].Src[k];
                if (s->Type == V7R_CONSTINT || s->Type == V7R_CONSTBOOL)
                    ints = TRUE;
                if (s->Type != V7R_CONST)
                    continue;
                if (s->Rel)
                    rel = TRUE;
                UINT top = s->Num + 1;
                if (sh->Code[i].Op >= OP_M4x4 && sh->Code[i].Op <= OP_M3x2 && k == 1)
                    top += 3;
                if (top > maxc)
                    maxc = top;
            }
        UINT limit = sh->Pixel ? 224 : 256;
        if (rel || maxc > limit)
            maxc = limit;
        lay->NumConst = maxc;
        lay->FixupConst = maxc;
        UINT next = sh->Pixel ? maxc : maxc + 1;
        if (ints)
        {
            lay->IntConst = next;
            lay->BoolConst = next + 16;
            lay->UsesIntBool = TRUE;
            next += 32;
        }
        lay->ConstTotal = next;
        tg_fmt(&t, "DCL CONST[0..%u]\n", next ? next - 1 : 0);
    }
    tg_fmt(&t, "DCL TEMP[0..%u]\n", t.T + X_COUNT - 1);
    if (!sh->Pixel)
        tg_put(&t, "DCL ADDR[0..1]\n");
    int nimm = 0;
    for (UINT i = 0; i < sh->NumDef; i++)
    {
        USHORT ty = sh->Defs[i].Type, num = sh->Defs[i].Num;
        float f[4];
        if (ty == V7R_CONST)
            memcpy(f, sh->Defs[i].F, sizeof(f));
        else if (ty == V7R_CONSTINT)
            for (int c = 0; c < 4; c++)
                f[c] = (float)sh->Defs[i].I[c];
        else if (ty == V7R_CONSTBOOL)
            f[0] = f[1] = f[2] = f[3] = sh->Defs[i].I[0] ? 1.0f : 0.0f;
        else
            continue;
        tg_put(&t, "IMM FLT32 { ");
        for (int c = 0; c < 4; c++)
        {
            tg_float(&t, f[c]);
            tg_put(&t, c < 3 ? ", " : " }\n");
        }
        if (ty == V7R_CONST && num < 256)
            t.defImm[num] = nimm;
        if (ty == V7R_CONSTINT && num < 16)
            t.defIImm[num] = nimm;
        if (ty == V7R_CONSTBOOL && num < 16)
            t.defBImm[num] = nimm;
        nimm++;
    }
    t.oneImm = nimm++;
    tg_put(&t, "IMM FLT32 { 2.0, 0.5, 0.0, 1.0 }\n");
    t.scaleImm = nimm++;
    tg_put(&t, "IMM FLT32 { 2.0, 4.0, 8.0, 0.5 }\n");
    t.scale2Imm = nimm++;
    tg_put(&t, "IMM FLT32 { 0.25, 0.125, -1.0, 0.0 }\n");

    /* Defaults the D3D9 hardware gives */
    if (!sh->Pixel)
    {
        tg_fmt(&t, "MOV TEMP[%u], IMM[%d].zzzw\n", X(&t, X_POS), t.oneImm);
        if (sh->Major < 3)
        {
            tg_fmt(&t, "MOV OUT[%u], IMM[%d].wwww\n", lay->ColorOut[0], t.oneImm);
            tg_fmt(&t, "MOV OUT[%u], IMM[%d].zzzz\n", lay->ColorOut[1], t.oneImm);
        }
    }
    if (t.ps1)
        for (UINT n = 0; n < 6; n++) /* t# start out as the texture coordinates */
            tg_fmt(&t, "MOV TEMP[%u], IN[%u]\n", X(&t, X_TEX) + n, lay->TexIn[n]);
    tg_fmt(&t, "MOV TEMP[%u], IMM[%d].zzzz\n", X(&t, X_PRED), t.oneImm);

    for (UINT i = 0; i < sh->NumInst && !t.fail; i++)
    {
        const V7Inst *in = &sh->Code[i];
        if (in->Op == OP_CALL || in->Op == OP_CALLNZ || in->Op == OP_LABEL || in->Op == OP_RET)
        {
            tg_fail(&t, "subroutines");
            break;
        }
        tg_inst(&t, in);
    }

    if (sh->Pixel && sh->Major < 2)
        tg_put(&t, "MOV OUT[0], TEMP[0]\n"); /* ps_1_x: the result is r0 */
    if (!sh->Pixel)
    {
        /* half-pixel offset and the depth range (see above) */
        UINT P = X(&t, X_POS);
        tg_fmt(&t, "MAD OUT[%u].xy, CONST[%u].xyyy, TEMP[%u].wwww, TEMP[%u].xyyy\n", lay->PosOut, lay->FixupConst, P,
               P);
        tg_fmt(&t, "MAD OUT[%u].z, TEMP[%u].zzzz, IMM[%d].xxxx, -TEMP[%u].wwww\n", lay->PosOut, P, t.oneImm, P);
        tg_fmt(&t, "MOV OUT[%u].w, TEMP[%u].wwww\n", lay->PosOut, P);
    }
    tg_put(&t, "END\n");
    if (t.fail)
    {
        lay->Why = t.why;
        return FALSE;
    }
    lay->Length = t.n;
    return TRUE;
}
