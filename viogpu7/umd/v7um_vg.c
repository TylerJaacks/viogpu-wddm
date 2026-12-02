/*
 * viogpu7um: host rendering through virgl. Draws, clears and blits become
 * virgl commands in the WDDM command buffer (format in viogpu7_virgl.h);
 * the kernel driver gives every allocation they use a host texture backed
 * by the allocation's memory and runs the stream. See "Hardware rendering
 * through virgl" in viogpu7/README.md.
 *
 * Whatever this file does not handle returns S_FALSE, and the caller draws
 * on the CPU. v7_surf_ptr calls v7_vg_cpu_access before the CPU touches an
 * allocation: a surface the GPU drew is read back first, and one the CPU
 * touched is uploaded again before the GPU next uses it.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "v7um.h"
#include "../viogpu7_virgl.h"
#include "../viogpu7_gl.h"

/* virgl protocol (virglrenderer's virgl_protocol.h, MIT) */
#define CMD0(c, o, l) ((UINT)(c) | ((UINT)(o) << 8) | ((UINT)(l) << 16))
enum
{
    CC_NOP = 0, CC_CREATE = 1, CC_BIND = 2, CC_DESTROY = 3, CC_VIEWPORT = 4, CC_FRAMEBUFFER = 5,
    CC_VERTEX_BUFFERS = 6, CC_CLEAR = 7, CC_DRAW = 8, CC_INLINE_WRITE = 9, CC_SAMPLER_VIEWS = 10,
    CC_INDEX_BUFFER = 11, CC_CONSTANT_BUFFER = 12, CC_STENCIL_REF = 13, CC_BLEND_COLOR = 14, CC_SCISSOR = 15,
    CC_BLIT = 16, CC_BIND_SAMPLERS = 18, CC_BEGIN_QUERY = 19, CC_END_QUERY = 20, CC_GET_QUERY_RESULT = 21,
    CC_BIND_SHADER = 31,
};
enum
{
    OBJ_BLEND = 1, OBJ_RASTERIZER = 2, OBJ_DSA = 3, OBJ_SHADER = 4, OBJ_VERTEX_ELEMENTS = 5,
    OBJ_SAMPLER_VIEW = 6, OBJ_SAMPLER_STATE = 7, OBJ_SURFACE = 8, OBJ_QUERY = 9,
};
#define PIPE_SHADER_VERTEX   0
#define PIPE_SHADER_FRAGMENT 1
#define PIPE_CLEAR_DEPTH     (1u << 0)
#define PIPE_CLEAR_STENCIL   (1u << 1)
#define PIPE_CLEAR_COLOR0    (1u << 2)

#define VG_MAX_DWORDS  60000 /* below the 256 KB command buffer */
#define VG_MAX_RELOCS  2048
#define VG_MAX_ALLOCS  200
#define VG_CACHE       64

typedef struct VgState
{
    UINT Len;
    UINT D[12];
    UINT Handle;
} VgState;

typedef struct VgVe
{
    const V7Decl *Decl;
    const V7Shader *VS;
    UINT Handle;
    UINT Streams; /* streams the elements read; bit 15: a zero buffer for inputs the declaration lacks */
    UINT Div[16]; /* instance divisor per stream (0: per-vertex) */
} VgVe;

typedef struct V7Vg
{
    UINT Cmd[VG_MAX_DWORDS + 64]; /* the margin is never used: see D() */
    UINT NCmd;
    BOOL Overflow; /* a write past VG_MAX_DWORDS was dropped: the stream is not sent */
    UINT Reloc[VG_MAX_RELOCS];
    UINT NReloc;
    D3DKMT_HANDLE Alloc[VG_MAX_ALLOCS];
    BYTE AllocFlags[VG_MAX_ALLOCS];
    BOOL AllocWrite[VG_MAX_ALLOCS];
    UINT NAlloc;

    UINT NextHandle;
    UINT Ring;       /* next free byte in the upload buffer */

    VgState Blend[VG_CACHE], Dsa[VG_CACHE], Rast[VG_CACHE], Samp[VG_CACHE];
    UINT NBlend, NDsa, NRast, NSamp;
    VgVe Ve[VG_CACHE];
    UINT NVe;

    /* what is bound */
    UINT CurBlend, CurDsa, CurRast, CurVe, CurVS, CurPS;
    UINT CurFb[5];
    UINT CurViews[16], CurSamps[16];

    /* constants last sent: the host context keeps them between draws */
    float VsShadow[289][4], PsShadow[256][4];
    UINT VsShadowN, PsShadowN;

    UINT ClearVS, ClearFS, ClearVE; /* partial clears (clear_rects) */
    UINT WhyNotes;                     /* CPU-fallback notes logged */
    UINT VideoVS, VideoVE, VideoFS[3]; /* the video processor (v7_vg_video): YUY2, UYVY, NV12 */

    BYTE *Scratch; /* vertex data being converted */
    UINT ScratchSize;

    /* queries: a virgl query object per kernel query slot, made on first use */
    UINT QHandle[V7VG_QUERY_SLOTS];
    UINT NextQSlot;

    /* statistics (V7_STATS) */
    UINT GpuDraws, CpuDraws, Flushes, Readbacks;
    const char *LastWhy;
    char Tgsi[16384];
} V7Vg;

/* ------------------------------------------------------------------ */
/* Bring-up                                                            */
/* ------------------------------------------------------------------ */

void v7_vg_init(V7Device *dev)
{
    /* The kernel driver negotiated virgl when the host offers it. */
    static V7GL_INFO info;
    memset(&info, 0, sizeof(info));
    info.Hdr.Magic = V7GL_MAGIC;
    info.Hdr.Op = V7GL_OP_INFO;
    D3DDDICB_ESCAPE e;
    memset(&e, 0, sizeof(e));
    e.hDevice = dev->hRTDevice;
    e.pPrivateDriverData = &info;
    e.PrivateDriverDataSize = sizeof(info);
    if (!dev->cb.pfnEscapeCb || FAILED(dev->cb.pfnEscapeCb(dev->Adapter->hRTAdapter, &e)) || info.Hdr.Status ||
        !info.Virgl)
        return;
    if (dev->CmdBufSize < 128 * 1024)
        return; /* an old kernel driver */
    V7Vg *vg = (V7Vg *)v7_alloc(sizeof(V7Vg));
    if (!vg)
        return;
    vg->NextHandle = 1;
    dev->Vg = vg;
    V7LOG(dev, "host rendering on (virgl)");
}

void v7_vg_destroy(V7Device *dev)
{
    if (!dev->Vg)
        return;
    v7_vg_flush(dev);
    v7_free(dev->Vg->Scratch);
    v7_free(dev->Vg);
    dev->Vg = NULL;
}

/* ------------------------------------------------------------------ */
/* The command stream                                                  */
/* ------------------------------------------------------------------ */

static UINT vg_handle(V7Vg *vg)
{
    return vg->NextHandle++;
}

/* Room for n more dwords and r more relocations, flushing if needed. */
static BOOL vg_room(V7Device *dev, UINT n, UINT r)
{
    V7Vg *vg = dev->Vg;
    if (vg->NCmd + n > VG_MAX_DWORDS || vg->NReloc + r > VG_MAX_RELOCS || vg->NAlloc + r > VG_MAX_ALLOCS)
    {
        if (FAILED(v7_vg_flush(dev)))
            return FALSE;
    }
    return vg->NCmd + n <= VG_MAX_DWORDS;
}

/* Every write is checked: callers reserve room with vg_room first, and a
 * miscount must not run into the relocation table that follows. */
static void D(V7Vg *vg, UINT v)
{
    if (vg->NCmd >= VG_MAX_DWORDS)
    {
        vg->Overflow = TRUE;
        return;
    }
    vg->Cmd[vg->NCmd++] = v;
}

static void Df(V7Vg *vg, float f)
{
    union { float f; UINT u; } x;
    x.f = f;
    D(vg, x.u);
}

/* An allocation in this submission's list; returns its index. */
static UINT vg_alloc(V7Device *dev, V7Surf *s, BYTE flags)
{
    V7Vg *vg = dev->Vg;
    if (s->VgGuest)
    {
        flags |= V7VG_AF_UPLOAD;
        s->VgGuest = 0;
    }
    for (UINT i = 0; i < vg->NAlloc; i++)
    {
        if (vg->Alloc[i] == s->hAlloc)
        {
            vg->AllocFlags[i] |= flags;
            /* a read-back writes the guest copy: a CPU lock must wait for it */
            if (flags & (V7VG_AF_RENDER | V7VG_AF_READBACK))
                vg->AllocWrite[i] = TRUE;
            return i;
        }
    }
    UINT i = vg->NAlloc++;
    vg->Alloc[i] = s->hAlloc;
    vg->AllocFlags[i] = flags;
    vg->AllocWrite[i] = (flags & (V7VG_AF_RENDER | V7VG_AF_READBACK)) != 0;
    return i;
}

/* A dword naming the group texture of the allocation s belongs to. */
static void D_group(V7Device *dev, V7Surf *s)
{
    V7Vg *vg = dev->Vg;
    UINT idx = vg_alloc(dev, s, 0);
    vg->Reloc[vg->NReloc++] = vg->NCmd;
    D(vg, idx | V7VG_RELOC_GROUP);
}

/* A resource-handle dword: patched by the kernel driver. */
static void D_res(V7Device *dev, V7Surf *s, BYTE flags)
{
    V7Vg *vg = dev->Vg;
    UINT idx = s ? vg_alloc(dev, s, flags) : V7VG_RELOC_UPLOAD;
    vg->Reloc[vg->NReloc++] = vg->NCmd;
    D(vg, idx);
}

HRESULT v7_vg_flush(V7Device *dev)
{
    V7Vg *vg = dev->Vg;
    if (!vg || (!vg->NCmd && !vg->NAlloc))
        return S_OK;
    if (vg->Overflow)
    {
        V7LOG(dev, "virgl stream overflow: dropped %u dwords", vg->NCmd);
        vg->NCmd = vg->NReloc = vg->NAlloc = 0;
        vg->Overflow = FALSE;
        vg->CurBlend = vg->CurDsa = vg->CurRast = vg->CurVe = vg->CurVS = vg->CurPS = 0;
        memset(vg->CurFb, 0xFF, sizeof(vg->CurFb));
        memset(vg->CurViews, 0xFF, sizeof(vg->CurViews));
        memset(vg->CurSamps, 0xFF, sizeof(vg->CurSamps));
        vg->VsShadowN = vg->PsShadowN = 0;
        return E_FAIL;
    }
    if (!vg->NCmd)
        D(vg, CMD0(CC_NOP, 0, 0));
    UINT flagBytes = (vg->NAlloc + 3) & ~3u;
    UINT bytes = sizeof(V7VG_HDR) + vg->NReloc * 4 + flagBytes + vg->NCmd * 4;
    if (bytes > dev->CmdBufSize || vg->NAlloc > dev->AllocListSize)
    {
        V7LOG(dev, "virgl stream does not fit: %u bytes, %u allocations", bytes, vg->NAlloc);
        vg->NCmd = vg->NReloc = vg->NAlloc = 0;
        return E_FAIL;
    }
    BYTE *p = (BYTE *)dev->CmdBuf;
    V7VG_HDR *h = (V7VG_HDR *)p;
    h->Magic = V7VG_MAGIC;
    h->Dwords = vg->NCmd;
    h->NumRelocs = vg->NReloc;
    h->NumAllocs = vg->NAlloc;
    p += sizeof(*h);
    memcpy(p, vg->Reloc, vg->NReloc * 4);
    p += vg->NReloc * 4;
    memset(p, 0, flagBytes);
    memcpy(p, vg->AllocFlags, vg->NAlloc);
    p += flagBytes;
    memcpy(p, vg->Cmd, vg->NCmd * 4);
    for (UINT i = 0; i < vg->NAlloc; i++)
    {
        memset(&dev->AllocList[i], 0, sizeof(dev->AllocList[i]));
        dev->AllocList[i].hAllocation = vg->Alloc[i];
        dev->AllocList[i].WriteOperation = vg->AllocWrite[i] ? 1 : 0;
    }

    if (V7_TRACE && vg->Flushes < 3 && vg->NCmd < 1200)
    {
        /* trace builds: the first streams, for comparing against virgltest */
        for (UINT i = 0; i < vg->NReloc; i++)
            V7LOG(dev, "reloc %u at dword %u -> alloc %u", i, vg->Reloc[i], vg->Cmd[vg->Reloc[i]]);
        for (UINT i = 0; i < vg->NCmd; i += 8)
        {
            UINT *c = &vg->Cmd[i];
            V7LOG(dev, "%04u: %08x %08x %08x %08x %08x %08x %08x %08x", i, c[0], i + 1 < vg->NCmd ? c[1] : 0,
                  i + 2 < vg->NCmd ? c[2] : 0, i + 3 < vg->NCmd ? c[3] : 0, i + 4 < vg->NCmd ? c[4] : 0,
                  i + 5 < vg->NCmd ? c[5] : 0, i + 6 < vg->NCmd ? c[6] : 0, i + 7 < vg->NCmd ? c[7] : 0);
        }
    }
    D3DDDICB_RENDER r;
    memset(&r, 0, sizeof(r));
    r.CommandLength = bytes;
    r.NumAllocations = vg->NAlloc;
    r.hContext = dev->hContext;
    HRESULT hr = dev->cb.pfnRenderCb(dev->hRTDevice, &r);
    if (V7_TRACE && vg->Flushes < 4)
        V7LOG(dev, "RenderCb: %u dwords, %u relocs, %u allocations, %u bytes -> 0x%x", vg->NCmd, vg->NReloc, vg->NAlloc,
              bytes, hr);
    if (FAILED(hr))
        V7LOG(dev, "RenderCb (%u bytes, %u allocations) failed: 0x%x", bytes, vg->NAlloc, hr);
    if (r.pNewCommandBuffer)
    {
        dev->CmdBuf = r.pNewCommandBuffer;
        dev->CmdBufSize = r.NewCommandBufferSize;
    }
    if (r.pNewAllocationList)
    {
        dev->AllocList = r.pNewAllocationList;
        dev->AllocListSize = r.NewAllocationListSize;
    }
    if (r.pNewPatchLocationList)
    {
        dev->PatchList = r.pNewPatchLocationList;
        dev->PatchListSize = r.NewPatchLocationListSize;
    }
    vg->NCmd = vg->NReloc = vg->NAlloc = 0;
    vg->Flushes++;
    return hr;
}

/* ------------------------------------------------------------------ */
/* Coherency with the CPU                                              */
/* ------------------------------------------------------------------ */

static BOOL vg_capable(const V7Resource *res)
{
    return res && res->Allocated && res->ResType <= 2 && (V7VgFormat(res->Format) || V7VgIsVideo(res->Format));
}

/* Sampled through the kernel driver's group texture (all levels/faces)? */
static BOOL vg_grouped(const V7Resource *res)
{
    return res->ResType == 1 || res->ResType == 2 || res->MipLevels > 1;
}

/* Every member of a grouped texture goes in the submission, so the kernel
 * driver can copy the changed ones into the group texture. */
static void vg_alloc_texture(V7Device *dev, V7Resource *res)
{
    if (!vg_grouped(res))
    {
        vg_alloc(dev, &res->Surf[0], 0);
        return;
    }
    for (UINT i = 0; i < res->SurfCount; i++)
        vg_alloc(dev, &res->Surf[i], 0);
}

void v7_vg_cpu_access(V7Device *dev, V7Resource *res, UINT sub)
{
    if (!dev->Vg || !vg_capable(res) || sub >= res->SurfCount)
        return;
    V7Surf *s = &res->Surf[sub];
    if (s->VgHost)
    {
        /* read back, then lock again so the lock waits for it */
        vg_room(dev, 1, 1);
        vg_alloc(dev, s, V7VG_AF_READBACK);
        v7_vg_flush(dev);
        dev->Vg->Readbacks++;
        s->VgHost = 0;
        if (s->Mapped && !s->AppLocks)
        {
            D3DDDICB_UNLOCK u;
            u.NumAllocations = 1;
            u.phAllocations = &s->hAlloc;
            dev->cb.pfnUnlockCb(dev->hRTDevice, &u);
            s->Mapped = NULL;
        }
    }
    s->VgGuest = 1;
}

/* An allocation's virgl objects are about to go away with it. */
void v7_vg_forget_resource(V7Device *dev, V7Resource *res)
{
    V7Vg *vg = dev->Vg;
    if (!vg || !res->Allocated)
        return;
    for (UINT i = 0; i < res->SurfCount; i++)
    {
        V7Surf *s = &res->Surf[i];
        UINT objs[4] = {s->VgSurf, s->VgSurfSrgb, s->VgView, s->VgViewSrgb};
        BYTE types[4] = {OBJ_SURFACE, OBJ_SURFACE, OBJ_SAMPLER_VIEW, OBJ_SAMPLER_VIEW};
        for (int k = 0; k < 4; k++)
        {
            if (!objs[k] || !vg_room(dev, 2, 0))
                continue;
            D(vg, CMD0(CC_DESTROY, types[k], 1));
            D(vg, objs[k]);
            for (int f = 0; f < 5; f++)
                if (vg->CurFb[f] == objs[k])
                    vg->CurFb[0] = vg->CurFb[1] = vg->CurFb[2] = vg->CurFb[3] = vg->CurFb[4] = (UINT)-1;
            for (int v = 0; v < 16; v++)
                if (vg->CurViews[v] == objs[k])
                    vg->CurViews[v] = (UINT)-1;
        }
        s->VgSurf = s->VgSurfSrgb = s->VgView = s->VgViewSrgb = 0;
    }
    /* The stream may name the allocation: submit while it still exists. */
    for (UINT i = 0; i < vg->NAlloc; i++)
        for (UINT k = 0; k < res->SurfCount; k++)
            if (vg->Alloc[i] == res->Surf[k].hAlloc)
            {
                v7_vg_flush(dev);
                return;
            }
}

void v7_vg_forget_shader(V7Device *dev, V7Shader *sh)
{
    V7Vg *vg = dev->Vg;
    if (!vg || !sh->VgHandle)
        return;
    if (vg_room(dev, 2, 0))
    {
        D(vg, CMD0(CC_DESTROY, OBJ_SHADER, 1));
        D(vg, sh->VgHandle);
    }
    if (vg->CurVS == sh->VgHandle)
        vg->CurVS = 0;
    if (vg->CurPS == sh->VgHandle)
        vg->CurPS = 0;
    for (UINT i = 0; i < vg->NVe; i++)
        if (vg->Ve[i].VS == sh)
            vg->Ve[i].VS = NULL;
    sh->VgHandle = 0;
}

/* ------------------------------------------------------------------ */
/* State objects, cached by content                                    */
/* ------------------------------------------------------------------ */

static UINT vg_state(V7Device *dev, VgState *cache, UINT *n, UINT obj, const UINT *d, UINT len)
{
    V7Vg *vg = dev->Vg;
    for (UINT i = 0; i < *n; i++)
        if (cache[i].Len == len && !memcmp(cache[i].D, d, len * 4))
            return cache[i].Handle;
    VgState *e;
    if (*n < VG_CACHE)
        e = &cache[(*n)++];
    else
    {
        e = &cache[vg->NextHandle % VG_CACHE]; /* replace one */
        D(vg, CMD0(CC_DESTROY, obj, 1));
        D(vg, e->Handle);
        if (vg->CurBlend == e->Handle || vg->CurDsa == e->Handle || vg->CurRast == e->Handle)
            vg->CurBlend = vg->CurDsa = vg->CurRast = 0;
        for (int s = 0; s < 16; s++)
            if (vg->CurSamps[s] == e->Handle)
                vg->CurSamps[s] = (UINT)-1;
    }
    e->Len = len;
    memcpy(e->D, d, len * 4);
    e->Handle = vg_handle(vg);
    D(vg, CMD0(CC_CREATE, obj, len + 1));
    D(vg, e->Handle);
    for (UINT i = 0; i < len; i++)
        D(vg, d[i]);
    return e->Handle;
}

static UINT blendfactor(UINT b)
{
    switch (b)
    {
        case D3DBLEND_ZERO: return 0x11;
        case D3DBLEND_ONE: return 1;
        case D3DBLEND_SRCCOLOR: return 2;
        case D3DBLEND_INVSRCCOLOR: return 0x12;
        case D3DBLEND_SRCALPHA: return 3;
        case D3DBLEND_INVSRCALPHA: return 0x13;
        case D3DBLEND_DESTALPHA: return 4;
        case D3DBLEND_INVDESTALPHA: return 0x14;
        case D3DBLEND_DESTCOLOR: return 5;
        case D3DBLEND_INVDESTCOLOR: return 0x15;
        case D3DBLEND_SRCALPHASAT: return 6;
        case D3DBLEND_BLENDFACTOR: return 7;
        case D3DBLEND_INVBLENDFACTOR: return 0x17;
        default: return 1;
    }
}

static UINT blendfunc(UINT op)
{
    switch (op)
    {
        case D3DBLENDOP_SUBTRACT: return 1;
        case D3DBLENDOP_REVSUBTRACT: return 2;
        case D3DBLENDOP_MIN: return 3;
        case D3DBLENDOP_MAX: return 4;
        default: return 0;
    }
}

static UINT cmpfunc(UINT f)
{
    return (f >= 1 && f <= 8) ? f - 1 : 7;
}

static UINT stencilop(UINT op)
{
    static const UINT map[9] = {0, 0, 1, 2, 3, 4, 7, 5, 6};
    return op <= 8 ? map[op] : 0;
}

static void bind_states(V7Device *dev, UINT nrt)
{
    V7Vg *vg = dev->Vg;
    const UINT *rs = dev->RS;
    UINT d[12];

    /* blend */
    memset(d, 0, sizeof(d));
    UINT src = rs[D3DRS_SRCBLEND], dst = rs[D3DRS_DESTBLEND];
    if (src == D3DBLEND_BOTHSRCALPHA)
        src = D3DBLEND_SRCALPHA, dst = D3DBLEND_INVSRCALPHA;
    if (src == D3DBLEND_BOTHINVSRCALPHA)
        src = D3DBLEND_INVSRCALPHA, dst = D3DBLEND_SRCALPHA;
    UINT srcA = src, dstA = dst, opA = rs[D3DRS_BLENDOP];
    if (rs[D3DRS_SEPARATEALPHABLENDENABLE])
        srcA = rs[D3DRS_SRCBLENDALPHA], dstA = rs[D3DRS_DESTBLENDALPHA], opA = rs[D3DRS_BLENDOPALPHA];
    static const UINT wmask[4] = {D3DRS_COLORWRITEENABLE, D3DRS_COLORWRITEENABLE1, D3DRS_COLORWRITEENABLE2,
                                  D3DRS_COLORWRITEENABLE3};
    d[0] = nrt > 1 ? 1 : 0; /* independent blend: per-target write masks */
    for (UINT i = 0; i < 4; i++)
    {
        UINT m = rs[wmask[i]] & 0xF;
        UINT e = rs[D3DRS_ALPHABLENDENABLE] ? 1 : 0;
        d[2 + i] = e | (blendfunc(rs[D3DRS_BLENDOP]) << 1) | (blendfactor(src) << 4) | (blendfactor(dst) << 9) |
                   (blendfunc(opA) << 14) | (blendfactor(srcA) << 17) | (blendfactor(dstA) << 22) | (m << 27);
    }
    UINT h = vg_state(dev, vg->Blend, &vg->NBlend, OBJ_BLEND, d, 10);
    if (h != vg->CurBlend)
    {
        D(vg, CMD0(CC_BIND, OBJ_BLEND, 1));
        D(vg, h);
        vg->CurBlend = h;
    }
    UINT bf = rs[D3DRS_BLENDFACTOR];
    D(vg, CMD0(CC_BLEND_COLOR, 0, 4));
    Df(vg, ((bf >> 16) & 255) / 255.0f);
    Df(vg, ((bf >> 8) & 255) / 255.0f);
    Df(vg, (bf & 255) / 255.0f);
    Df(vg, (bf >> 24) / 255.0f);

    /* depth, stencil, alpha test */
    memset(d, 0, sizeof(d));
    BOOL z = rs[D3DRS_ZENABLE] != D3DZB_FALSE && dev->DS;
    if (z)
        d[0] = 1 | ((rs[D3DRS_ZWRITEENABLE] ? 1 : 0) << 1) | (cmpfunc(rs[D3DRS_ZFUNC]) << 2);
    if (rs[D3DRS_ALPHATESTENABLE])
        d[0] |= (1u << 8) | (cmpfunc(rs[D3DRS_ALPHAFUNC]) << 9);
    if (rs[D3DRS_STENCILENABLE] && dev->DS)
    {
        UINT vm = rs[D3DRS_STENCILMASK] & 0xFF, wm = rs[D3DRS_STENCILWRITEMASK] & 0xFF;
        d[1] = 1 | (cmpfunc(rs[D3DRS_STENCILFUNC]) << 1) | (stencilop(rs[D3DRS_STENCILFAIL]) << 4) |
               (stencilop(rs[D3DRS_STENCILPASS]) << 7) | (stencilop(rs[D3DRS_STENCILZFAIL]) << 10) | (vm << 13) |
               (wm << 21);
        if (rs[D3DRS_TWOSIDEDSTENCILMODE])
            d[2] = 1 | (cmpfunc(rs[D3DRS_CCW_STENCILFUNC]) << 1) | (stencilop(rs[D3DRS_CCW_STENCILFAIL]) << 4) |
                   (stencilop(rs[D3DRS_CCW_STENCILPASS]) << 7) | (stencilop(rs[D3DRS_CCW_STENCILZFAIL]) << 10) |
                   (vm << 13) | (wm << 21);
    }
    union { float f; UINT u; } aref;
    aref.f = (rs[D3DRS_ALPHAREF] & 0xFF) / 255.0f;
    d[3] = aref.u;
    h = vg_state(dev, vg->Dsa, &vg->NDsa, OBJ_DSA, d, 4);
    if (h != vg->CurDsa)
    {
        D(vg, CMD0(CC_BIND, OBJ_DSA, 1));
        D(vg, h);
        vg->CurDsa = h;
    }
    D(vg, CMD0(CC_STENCIL_REF, 0, 1));
    D(vg, (rs[D3DRS_STENCILREF] & 0xFF) | ((rs[D3DRS_STENCILREF] & 0xFF) << 8));

    /* rasterizer. D3D's front faces are clockwise in window space. */
    memset(d, 0, sizeof(d));
    UINT cull = rs[D3DRS_CULLMODE] == D3DCULL_CW ? 1 : rs[D3DRS_CULLMODE] == D3DCULL_CCW ? 2 : 0;
    UINT fill = rs[D3DRS_FILLMODE] == D3DFILL_WIREFRAME ? 1 : rs[D3DRS_FILLMODE] == D3DFILL_POINT ? 2 : 0;
    d[0] = (rs[D3DRS_SHADEMODE] == D3DSHADE_FLAT ? 1u : 0) | (1u << 1) /* depth clip */ | (1u << 4) /* flat first */ |
           (cull << 8) | (fill << 10) | (fill << 12) | ((rs[D3DRS_SCISSORTESTENABLE] ? 1u : 0) << 14) |
           (1u << 29) /* GL pixel centers: the VS moved the geometry by half a pixel */;
    union { float f; UINT u; } ps, lw, units, scale;
    ps.u = rs[D3DRS_POINTSIZE];
    lw.f = 1.0f;
    units.u = rs[D3DRS_DEPTHBIAS];
    scale.u = rs[D3DRS_SLOPESCALEDEPTHBIAS];
    if (units.f != 0.0f || scale.f != 0.0f)
        d[0] |= 1u << 20; /* offset triangles */
    d[1] = ps.u;
    d[2] = 0;
    d[3] = 0;
    d[4] = lw.u;
    units.f *= 16777215.0f; /* D3D's bias is in depth units; GL's in minimal steps */
    d[5] = units.u;
    d[6] = scale.u;
    d[7] = 0;
    h = vg_state(dev, vg->Rast, &vg->NRast, OBJ_RASTERIZER, d, 8);
    if (h != vg->CurRast)
    {
        D(vg, CMD0(CC_BIND, OBJ_RASTERIZER, 1));
        D(vg, h);
        vg->CurRast = h;
    }
}

/* ------------------------------------------------------------------ */
/* Surfaces, views, samplers                                           */
/* ------------------------------------------------------------------ */

static UINT srgb_format(UINT vf)
{
    return vf == 1 ? 100 /* B8G8R8A8_SRGB */ : vf;
}

static UINT surface_obj(V7Device *dev, V7Resource *res, UINT sub, BOOL srgb)
{
    V7Vg *vg = dev->Vg;
    V7Surf *s = &res->Surf[sub];
    UINT *h = srgb ? &s->VgSurfSrgb : &s->VgSurf;
    if (!*h)
    {
        *h = vg_handle(vg);
        UINT vf = V7VgFormat(res->Format);
        D(vg, CMD0(CC_CREATE, OBJ_SURFACE, 5));
        D(vg, *h);
        D_res(dev, s, 0);
        D(vg, srgb ? srgb_format(vf) : vf);
        D(vg, 0); /* level */
        D(vg, 0); /* layers */
    }
    return *h;
}

static UINT view_obj(V7Device *dev, V7Resource *res, BOOL srgb)
{
    V7Vg *vg = dev->Vg;
    V7Surf *s = &res->Surf[0];
    UINT *h = srgb ? &s->VgViewSrgb : &s->VgView;
    if (!*h)
    {
        *h = vg_handle(vg);
        UINT vf = V7VgFormat(res->Format);
        /* swizzle: X..W = 0..3, zero 4, one 5 */
        UINT sw = 0 | (1 << 3) | (2 << 6) | (3 << 9);
        switch (res->Format)
        {
            case D3DDDIFMT_X8R8G8B8:
            case D3DDDIFMT_X8B8G8R8:
            case D3DDDIFMT_X1R5G5B5:
            case D3DDDIFMT_R5G6B5:
            case D3DDDIFMT_G16R16:
            case D3DDDIFMT_R32F:
            case D3DDDIFMT_R16F:
            case D3DDDIFMT_DXT1:
                sw = (sw & ~(7u << 9)) | (5u << 9);
                break;
            default:
                break;
        }
        if (res->Format == D3DDDIFMT_G16R16 || res->Format == D3DDDIFMT_R32F || res->Format == D3DDDIFMT_R16F)
            sw = (sw & ~(7u << 6)) | (5u << 6); /* missing blue reads as 1 in D3D9 */
        if (res->Format == D3DDDIFMT_R32F || res->Format == D3DDDIFMT_R16F)
            sw = (sw & ~(7u << 3)) | (5u << 3);
        D(vg, CMD0(CC_CREATE, OBJ_SAMPLER_VIEW, 6));
        D(vg, *h);
        if (vg_grouped(res))
            D_group(dev, s);
        else
            D_res(dev, s, 0);
        D(vg, srgb ? srgb_format(vf) : vf);
        D(vg, 0);                                     /* layer */
        D(vg, ((res->MipLevels ? res->MipLevels : 1) - 1) << 8); /* levels 0..n-1 */
        D(vg, sw);
    }
    return *h;
}

static UINT wrap(UINT a)
{
    switch (a)
    {
        case D3DTADDRESS_MIRROR: return 4;
        case D3DTADDRESS_CLAMP: return 2;
        case D3DTADDRESS_BORDER: return 3;
        case D3DTADDRESS_MIRRORONCE: return 6;
        default: return 0; /* WRAP: repeat */
    }
}

static UINT sampler_obj(V7Device *dev, UINT stage, const V7Resource *tex)
{
    V7Vg *vg = dev->Vg;
    const UINT *ts = dev->TSS[stage];
    UINT d[8];
    BOOL mips = tex && tex->MipLevels > 1;
    UINT minf = ts[D3DDDITSS_MINFILTER] >= D3DTEXF_LINEAR ? 1 : 0;
    UINT magf = ts[D3DDDITSS_MAGFILTER] >= D3DTEXF_LINEAR ? 1 : 0;
    UINT aniso = (ts[D3DDDITSS_MINFILTER] == D3DTEXF_ANISOTROPIC) ? (ts[D3DDDITSS_MAXANISOTROPY] & 0x1F) : 0;
    d[0] = wrap(ts[D3DDDITSS_ADDRESSU]) | (wrap(ts[D3DDDITSS_ADDRESSV]) << 3) | (wrap(ts[D3DDDITSS_ADDRESSW]) << 6) |
           (minf << 9) | (magf << 13) | (aniso << 20) | (1u << 19) /* seamless cube */;
    /* mip filter: none 2, point 0, linear 1 (the group texture has the levels) */
    UINT mipf = ts[D3DDDITSS_MIPFILTER];
    d[0] |= (!mips || mipf == D3DTEXF_NONE ? 2u : mipf == D3DTEXF_POINT ? 0u : 1u) << 11;
    d[1] = ts[D3DDDITSS_MIPMAPLODBIAS];
    union { float f; UINT u; } lo, hi;
    lo.f = mips ? (float)ts[D3DDDITSS_MAXMIPLEVEL] : 0.0f; /* D3D's MAXMIPLEVEL is the largest level used */
    hi.f = mips ? 1000.0f : 0.0f;
    d[2] = lo.u;
    d[3] = hi.u;
    UINT bc = ts[D3DDDITSS_BORDERCOLOR];
    union { float f; UINT u; } c[4];
    c[0].f = ((bc >> 16) & 255) / 255.0f;
    c[1].f = ((bc >> 8) & 255) / 255.0f;
    c[2].f = (bc & 255) / 255.0f;
    c[3].f = (bc >> 24) / 255.0f;
    for (int i = 0; i < 4; i++)
        d[4 + i] = c[i].u;
    return vg_state(dev, vg->Samp, &vg->NSamp, OBJ_SAMPLER_STATE, d, 8);
}

/* ------------------------------------------------------------------ */
/* Shaders                                                             */
/* ------------------------------------------------------------------ */

static BOOL shader_obj(V7Device *dev, V7Shader *sh)
{
    V7Vg *vg = dev->Vg;
    if (!sh->VgTried)
    {
        sh->VgTried = 1;
        sh->VgOK = (BYTE)v7_shader_tgsi(sh, vg->Tgsi, sizeof(vg->Tgsi), &sh->VgLay);
        if (!sh->VgOK)
        {
            V7LOG(dev, "%s shader %u.%u stays on the CPU: %s", sh->Pixel ? "pixel" : "vertex", sh->Major, sh->Minor,
                  sh->VgLay.Why ? sh->VgLay.Why : "?");
            return FALSE;
        }
    }
    if (!sh->VgOK)
        return FALSE;
    if (!sh->VgHandle)
    {
        /* the text again, now that we create it */
        V7TgsiLayout lay;
        if (!v7_shader_tgsi(sh, vg->Tgsi, sizeof(vg->Tgsi), &lay))
            return FALSE;
        UINT len = (UINT)lay.Length + 1, dw = (len + 3) / 4;
        if (V7_TRACE)
        {
            /* trace builds: the text, a line at a time */
            const char *l = vg->Tgsi;
            V7LOG(dev, "TGSI for %s shader %u.%u:", sh->Pixel ? "pixel" : "vertex", sh->Major, sh->Minor);
            while (*l)
            {
                char line[160];
                int k = 0;
                while (*l && *l != '\n' && k < 159)
                    line[k++] = *l++;
                line[k] = 0;
                if (*l == '\n')
                    l++;
                V7LOG(dev, "  %s", line);
            }
        }
        if (!vg_room(dev, 6 + dw, 0))
            return FALSE;
        sh->VgHandle = vg_handle(vg);
        D(vg, CMD0(CC_CREATE, OBJ_SHADER, 5 + dw));
        D(vg, sh->VgHandle);
        D(vg, sh->Pixel ? PIPE_SHADER_FRAGMENT : PIPE_SHADER_VERTEX);
        D(vg, len);
        D(vg, 4096); /* tokens for the parsed shader */
        D(vg, 0);    /* no stream output */
        memset(&vg->Cmd[vg->NCmd], 0, dw * 4);
        memcpy(&vg->Cmd[vg->NCmd], vg->Tgsi, len);
        vg->NCmd += dw;
    }
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Vertex data                                                         */
/* ------------------------------------------------------------------ */

static UINT decl_format(BYTE type)
{
    switch (type)
    {
        case D3DDECLTYPE_FLOAT1: return 28;   /* R32_FLOAT */
        case D3DDECLTYPE_FLOAT2: return 29;
        case D3DDECLTYPE_FLOAT3: return 30;
        case D3DDECLTYPE_FLOAT4: return 31;
        case D3DDECLTYPE_D3DCOLOR: return 67; /* R8G8B8A8_UNORM; the copy swaps R and B (no BGRA vertices on GLES) */
        case D3DDECLTYPE_UBYTE4: return 72;   /* R8G8B8A8_USCALED */
        case D3DDECLTYPE_UBYTE4N: return 67;  /* R8G8B8A8_UNORM */
        case D3DDECLTYPE_SHORT2: return 61;   /* R16G16_SSCALED */
        case D3DDECLTYPE_SHORT4: return 63;
        case D3DDECLTYPE_SHORT2N: return 57;  /* R16G16_SNORM */
        case D3DDECLTYPE_SHORT4N: return 59;
        case D3DDECLTYPE_USHORT2N: return 49; /* R16G16_UNORM */
        case D3DDECLTYPE_USHORT4N: return 51;
        case D3DDECLTYPE_FLOAT16_2: return 92;
        case D3DDECLTYPE_FLOAT16_4: return 94;
        default: return 0;
    }
}

static UINT decl_size(BYTE type)
{
    static const BYTE sz[] = {4, 8, 12, 16, 4, 4, 4, 8, 4, 4, 8, 4, 8, 4, 4, 4, 8};
    return type < sizeof(sz) ? sz[type] : 0;
}

static BOOL same_div(const UINT *a, const UINT *b)
{
    for (int i = 0; i < 16; i++)
        if (a[i] != b[i])
            return FALSE;
    return TRUE;
}

/* Vertex elements for the VS's inputs, from the declaration; div[s] is
 * stream s's instance divisor (0: per-vertex data). */
static BOOL vertex_elements(V7Device *dev, V7Shader *vs, const UINT *div, UINT *streamsOut)
{
    V7Vg *vg = dev->Vg;
    const V7Decl *decl = dev->Decl;
    if (!decl)
        return FALSE;
    for (UINT i = 0; i < vg->NVe; i++)
    {
        if (vg->Ve[i].Decl == decl && vg->Ve[i].VS == vs && same_div(vg->Ve[i].Div, div))
        {
            *streamsOut = vg->Ve[i].Streams;
            if (vg->CurVe != vg->Ve[i].Handle)
            {
                D(vg, CMD0(CC_BIND, OBJ_VERTEX_ELEMENTS, 1));
                D(vg, vg->Ve[i].Handle);
                vg->CurVe = vg->Ve[i].Handle;
            }
            return TRUE;
        }
    }
    const V7TgsiLayout *lay = &vs->VgLay;
    UINT n = lay->NumIn ? lay->NumIn : 1;
    UINT d[64];
    UINT streams = 0;
    for (UINT k = 0; k < lay->NumIn; k++)
    {
        const D3DDDIVERTEXELEMENT *e = NULL;
        for (UINT j = 0; j < decl->Count; j++)
            if (decl->Elem[j].Usage == lay->InSem[k].Usage && decl->Elem[j].UsageIndex == lay->InSem[k].Index)
                e = &decl->Elem[j];
        UINT fmt = e ? decl_format((BYTE)e->Type) : 31;
        if (e && !fmt)
            return FALSE;
        d[k * 4 + 0] = e ? e->Offset : 0;
        d[k * 4 + 1] = e && e->Stream < 16 ? div[e->Stream] : 0; /* instance divisor */
        d[k * 4 + 2] = e ? e->Stream : 15; /* missing input: stream 15, a zero buffer */
        d[k * 4 + 3] = fmt;
        streams |= 1u << (e ? e->Stream : 15);
    }
    if (!lay->NumIn)
    {
        /* virgl wants a bound buffer behind every element */
        d[0] = 0, d[1] = 0, d[2] = 15, d[3] = 31;
        streams |= 1u << 15;
    }
    VgVe *v = vg->NVe < VG_CACHE ? &vg->Ve[vg->NVe++] : &vg->Ve[vg->NextHandle % VG_CACHE];
    v->Decl = decl;
    v->VS = vs;
    v->Streams = streams;
    for (int i = 0; i < 16; i++)
        v->Div[i] = div[i];
    v->Handle = vg_handle(vg);
    D(vg, CMD0(CC_CREATE, OBJ_VERTEX_ELEMENTS, n * 4 + 1));
    D(vg, v->Handle);
    for (UINT i = 0; i < n * 4; i++)
        D(vg, d[i]);
    D(vg, CMD0(CC_BIND, OBJ_VERTEX_ELEMENTS, 1));
    D(vg, v->Handle);
    vg->CurVe = v->Handle;
    *streamsOut = streams;
    return TRUE;
}

/* Copies bytes into the upload buffer; returns their offset there. */
static BOOL upload(V7Device *dev, const void *data, UINT size, UINT *offset)
{
    V7Vg *vg = dev->Vg;
    UINT aligned = (size + 15) & ~15u;
    if (aligned > V7VG_UPLOAD_SIZE / 2)
        return FALSE;
    if (vg->Ring + aligned > V7VG_UPLOAD_SIZE)
        vg->Ring = 0;
    *offset = vg->Ring;
    const BYTE *p = (const BYTE *)data;
    UINT done = 0;
    while (done < size)
    {
        UINT chunk = size - done;
        if (chunk > 32768)
            chunk = 32768;
        UINT dw = (chunk + 3) / 4;
        if (!vg_room(dev, 12 + dw, 1))
            return FALSE;
        D(vg, CMD0(CC_INLINE_WRITE, 0, 11 + dw));
        D_res(dev, NULL, 0);
        D(vg, 0);     /* level */
        D(vg, 0);     /* usage */
        D(vg, 0);     /* stride */
        D(vg, 0);     /* layer stride */
        D(vg, vg->Ring + done);
        D(vg, 0);
        D(vg, 0);
        D(vg, chunk); /* width in bytes */
        D(vg, 1);
        D(vg, 1);
        vg->Cmd[vg->NCmd + dw - 1] = 0;
        memcpy(&vg->Cmd[vg->NCmd], p + done, chunk);
        vg->NCmd += dw;
        done += chunk;
    }
    vg->Ring += aligned;
    return TRUE;
}

static const BYTE *stream_ptr(V7Device *dev, UINT s)
{
    V7Stream *st = &dev->Streams[s];
    if (st->UserMem)
        return st->UserMem;
    if (!st->Res)
        return NULL;
    const BYTE *p = v7_surf_ptr(dev, st->Res, 0);
    return p ? p + st->Offset : NULL;
}

/* ------------------------------------------------------------------ */
/* Draws                                                               */
/* ------------------------------------------------------------------ */

static HRESULT cpu(V7Device *dev, const char *why)
{
    dev->Vg->CpuDraws++;
    /* a note when the reason changes, a few per device (debug builds: all) */
    if (dev->Vg->LastWhy != why)
    {
        dev->Vg->LastWhy = why;
        if (V7_DEBUG || ++dev->Vg->WhyNotes <= 4)
            V7LOG(dev, "draw on the CPU: %s", why);
    }
    return S_FALSE;
}

/* Framebuffer, viewport and scissor for the current targets. */
static BOOL bind_framebuffer(V7Device *dev, UINT *nrtOut, BOOL wantDS)
{
    V7Vg *vg = dev->Vg;
    UINT fb[5] = {0, 0, 0, 0, 0}, nrt = 0;
    BOOL srgb = dev->RS[D3DRS_SRGBWRITEENABLE] != 0;
    for (UINT i = 0; i < 4; i++)
    {
        V7Resource *rt = dev->RT[i];
        if (!rt)
            continue;
        if (!vg_capable(rt) || dev->RTSub[i] >= rt->SurfCount)
            return FALSE;
        fb[1 + i] = surface_obj(dev, rt, dev->RTSub[i], srgb);
        nrt = i + 1;
    }
    if (dev->DS && wantDS)
    {
        if (!vg_capable(dev->DS))
            return FALSE;
        fb[0] = surface_obj(dev, dev->DS, 0, FALSE);
    }
    if (!nrt)
        return FALSE;
    if (memcmp(fb, vg->CurFb, sizeof(fb)))
    {
        D(vg, CMD0(CC_FRAMEBUFFER, 0, nrt + 2));
        D(vg, nrt);
        D(vg, fb[0]);
        for (UINT i = 0; i < nrt; i++)
            D(vg, fb[1 + i]);
        memcpy(vg->CurFb, fb, sizeof(fb));
    }
    /* the targets this submission writes */
    for (UINT i = 0; i < nrt; i++)
        if (dev->RT[i])
            vg_alloc(dev, &dev->RT[i]->Surf[dev->RTSub[i]], V7VG_AF_RENDER);
    if (fb[0])
        vg_alloc(dev, &dev->DS->Surf[0], V7VG_AF_RENDER);
    *nrtOut = nrt;
    return TRUE;
}

static void bind_viewport(V7Device *dev)
{
    V7Vg *vg = dev->Vg;
    const D3DDDIARG_VIEWPORTINFO *v = &dev->Viewport;
    float w = (float)v->Width, h = (float)v->Height;
    D(vg, CMD0(CC_VIEWPORT, 0, 7));
    D(vg, 0);
    Df(vg, w * 0.5f);
    Df(vg, -h * 0.5f); /* D3D's y points down */
    Df(vg, (dev->MaxZ - dev->MinZ) * 0.5f);
    Df(vg, (float)v->X + w * 0.5f);
    Df(vg, (float)v->Y + h * 0.5f);
    Df(vg, (dev->MaxZ + dev->MinZ) * 0.5f);
    if (dev->RS[D3DRS_SCISSORTESTENABLE])
    {
        const RECT *r = &dev->Scissor;
        D(vg, CMD0(CC_SCISSOR, 0, 3));
        D(vg, 0);
        D(vg, (UINT)(r->left & 0xFFFF) | ((UINT)(r->top & 0xFFFF) << 16));
        D(vg, (UINT)(r->right & 0xFFFF) | ((UINT)(r->bottom & 0xFFFF) << 16));
    }
}

static UINT prim_mode(D3DPRIMITIVETYPE t, UINT primCount, UINT *count)
{
    switch (t)
    {
        case D3DPT_POINTLIST: *count = primCount; return 0;
        case D3DPT_LINELIST: *count = primCount * 2; return 1;
        case D3DPT_LINESTRIP: *count = primCount + 1; return 3;
        case D3DPT_TRIANGLELIST: *count = primCount * 3; return 4;
        case D3DPT_TRIANGLESTRIP: *count = primCount + 2; return 5;
        case D3DPT_TRIANGLEFAN: *count = primCount + 2; return 6;
        default: *count = 0; return 4;
    }
}

HRESULT v7_vg_draw(V7Device *dev, D3DPRIMITIVETYPE type, UINT primCount, INT baseVertex, UINT firstVertex,
                   const void *indices, UINT indexStride, UINT startIndex, UINT minIndex, UINT numVertices)
{
    V7Vg *vg = dev->Vg;
    if (!vg)
        return S_FALSE;
    V7Shader *vs = v7_draw_vs(dev), *psh = dev->PS;
    /* the fixed-function stages become generated shaders (v7um_ffp.c),
     * with their own constants in place of the application's */
    float ffvc[40][4], ffpc[10][4];
    UINT ffvn = 0, ffpn = 0;
    BOOL ffvs = !vs, ffps = !psh;
    if (ffvs && !(vs = v7_ffp_vs(dev, ffps ? v7_ffp_stages(dev) : 8, ffvc, &ffvn)))
        return cpu(dev, "fixed-function vertex stage");
    if (ffps && !(psh = v7_ffp_ps(dev, ffvs, ffpc, &ffpn)))
        return cpu(dev, "fixed-function pixel stage");
    if (!vg_room(dev, 2048, 64))
        return E_FAIL;
    if (!shader_obj(dev, vs) || !shader_obj(dev, psh))
        return cpu(dev, "shader translation");
    /* instancing: per-instance streams step by their divisor */
    UINT ninst = v7_instances(dev, indices != NULL), sdiv[16];
    for (UINT i = 0; i < 16; i++)
    {
        UINT f = dev->Streams[i].Freq;
        if (f > 1 && !(f & (D3DSTREAMSOURCE_INDEXEDDATA | D3DSTREAMSOURCE_INSTANCEDATA)))
            return cpu(dev, "stream frequency divider");
        sdiv[i] = ninst > 1 ? v7_inst_div(dev, i) : 0;
    }

    /* textures the pixel shader samples */
    UINT nview = 0, views[16], samps[16];
    for (UINT i = 0; i < 16; i++)
    {
        views[i] = samps[i] = 0;
        if (!(psh->VgLay.SamplerMask & (1u << i)))
            continue;
        V7Resource *t = dev->Tex[i];
        if (!t)
        {
            nview = i + 1;
            continue;
        }
        if (!vg_capable(t))
            return cpu(dev, "texture not on the host");
        BOOL srgb = dev->TSS[i][D3DDDITSS_SRGBTEXTURE] != 0;
        views[i] = view_obj(dev, t, srgb);
        samps[i] = sampler_obj(dev, i, t);
        vg_alloc_texture(dev, t);
        nview = i + 1;
    }

    /* textures the vertex shader samples (D3D's vertex samplers 257..260) */
    UINT nvview = 0, vviews[4], vsamps[4];
    for (UINT i = 0; i < 4; i++)
    {
        vviews[i] = vsamps[i] = 0;
        if (!(vs->VgLay.VsSamplerMask & (1u << i)))
            continue;
        V7Resource *t = dev->Tex[16 + i];
        nvview = i + 1;
        if (!t)
            continue;
        if (!vg_capable(t))
            return cpu(dev, "vertex texture not on the host");
        vviews[i] = view_obj(dev, t, FALSE);
        vsamps[i] = sampler_obj(dev, 16 + i, t);
        vg_alloc_texture(dev, t);
    }

    UINT nrt;
    if (!vg_room(dev, 600, 48))
        return E_FAIL;
    if (!bind_framebuffer(dev, &nrt, dev->RS[D3DRS_ZENABLE] != D3DZB_FALSE || dev->RS[D3DRS_STENCILENABLE]))
        return cpu(dev, "render target not on the host");
    if (nvview)
    {
        D(vg, CMD0(CC_SAMPLER_VIEWS, 0, nvview + 2));
        D(vg, PIPE_SHADER_VERTEX);
        D(vg, 0);
        for (UINT i = 0; i < nvview; i++)
            D(vg, vviews[i]);
        D(vg, CMD0(CC_BIND_SAMPLERS, 0, nvview + 2));
        D(vg, PIPE_SHADER_VERTEX);
        D(vg, 0);
        for (UINT i = 0; i < nvview; i++)
            D(vg, vsamps[i]);
    }
    bind_viewport(dev);
    bind_states(dev, nrt);
    if (nview)
    {
        if (memcmp(views, vg->CurViews, nview * 4))
        {
            D(vg, CMD0(CC_SAMPLER_VIEWS, 0, nview + 2));
            D(vg, PIPE_SHADER_FRAGMENT);
            D(vg, 0);
            for (UINT i = 0; i < nview; i++)
                D(vg, views[i]);
            memcpy(vg->CurViews, views, nview * 4);
        }
        if (memcmp(samps, vg->CurSamps, nview * 4))
        {
            D(vg, CMD0(CC_BIND_SAMPLERS, 0, nview + 2));
            D(vg, PIPE_SHADER_FRAGMENT);
            D(vg, 0);
            for (UINT i = 0; i < nview; i++)
                D(vg, samps[i]);
            memcpy(vg->CurSamps, samps, nview * 4);
        }
    }
    if (vg->CurVS != vs->VgHandle)
    {
        D(vg, CMD0(CC_BIND_SHADER, 0, 2));
        D(vg, vs->VgHandle);
        D(vg, PIPE_SHADER_VERTEX);
        vg->CurVS = vs->VgHandle;
    }
    if (vg->CurPS != psh->VgHandle)
    {
        D(vg, CMD0(CC_BIND_SHADER, 0, 2));
        D(vg, psh->VgHandle);
        D(vg, PIPE_SHADER_FRAGMENT);
        vg->CurPS = psh->VgHandle;
    }

    /* constants: the VS's, then the half-pixel fixup (v7_shader_tgsi) */
    {
        /* sent only when they changed (layout: v7_shader_tgsi) */
        float vsc[289][4], psc[256][4];
        const V7TgsiLayout *vl = &vs->VgLay, *pl = &psh->VgLay;
        UINT nv4 = vl->FixupConst, vtot = vl->ConstTotal;
        if (ffvs && nv4 > ffvn)
            return cpu(dev, "fixed-function constants");
        memcpy(vsc, ffvs ? (const float(*)[4])ffvc : (const float(*)[4])dev->VSC, nv4 * 16);
        float w = (float)(dev->Viewport.Width ? dev->Viewport.Width : 1);
        float h = (float)(dev->Viewport.Height ? dev->Viewport.Height : 1);
        vsc[nv4][0] = 1.0f / w;
        vsc[nv4][1] = -1.0f / h;
        vsc[nv4][2] = vsc[nv4][3] = 0.0f;
        if (vl->UsesIntBool)
            for (UINT i = 0; i < 16; i++)
            {
                for (int c = 0; c < 4; c++)
                    vsc[vl->IntConst + i][c] = c < 3 ? (float)dev->VSI[i][c] : 0.0f;
                vsc[vl->BoolConst + i][0] = vsc[vl->BoolConst + i][1] = vsc[vl->BoolConst + i][2] =
                    vsc[vl->BoolConst + i][3] = dev->VSB[i] ? 1.0f : 0.0f;
            }
        if (!vg_room(dev, 8 + vtot * 4 + (pl->ConstTotal ? pl->ConstTotal : 1) * 4, 0))
            return E_FAIL;
        if (vg->VsShadowN != vtot || memcmp(vg->VsShadow, vsc, vtot * 16))
        {
            D(vg, CMD0(CC_CONSTANT_BUFFER, 0, 2 + vtot * 4));
            D(vg, PIPE_SHADER_VERTEX);
            D(vg, 0);
            memcpy(&vg->Cmd[vg->NCmd], vsc, vtot * 16);
            vg->NCmd += vtot * 4;
            memcpy(vg->VsShadow, vsc, vtot * 16);
            vg->VsShadowN = vtot;
        }
        UINT np = pl->NumConst, ptot = pl->ConstTotal ? pl->ConstTotal : 1;
        memset(psc, 0, ptot * 16);
        if (ffps && np > ffpn)
            return cpu(dev, "fixed-function constants");
        memcpy(psc, ffps ? (const float(*)[4])ffpc : (const float(*)[4])dev->PSC, np * 16);
        if (pl->UsesIntBool)
            for (UINT i = 0; i < 16; i++)
            {
                for (int c = 0; c < 4; c++)
                    psc[pl->IntConst + i][c] = c < 3 ? (float)dev->PSI[i][c] : 0.0f;
                psc[pl->BoolConst + i][0] = psc[pl->BoolConst + i][1] = psc[pl->BoolConst + i][2] =
                    psc[pl->BoolConst + i][3] = dev->PSB[i] ? 1.0f : 0.0f;
            }
        if (vg->PsShadowN != ptot || memcmp(vg->PsShadow, psc, ptot * 16))
        {
            D(vg, CMD0(CC_CONSTANT_BUFFER, 0, 2 + ptot * 4));
            D(vg, PIPE_SHADER_FRAGMENT);
            D(vg, 0);
            memcpy(&vg->Cmd[vg->NCmd], psc, ptot * 16);
            vg->NCmd += ptot * 4;
            memcpy(vg->PsShadow, psc, ptot * 16);
            vg->PsShadowN = ptot;
        }
    }

    /* vertices */
    UINT streams;
    if (!vertex_elements(dev, vs, sdiv, &streams))
        return cpu(dev, "vertex declaration");
    UINT count;
    UINT mode = prim_mode(type, primCount, &count);
    if (!count)
        return S_OK;
    UINT lo, nv, minI = 0, maxI = 0;
    if (indices)
    {
        /* The vertices the indices really use: the runtime's MinIndex and
         * NumVertices are only bounds, often the whole buffer. */
        const BYTE *ib = (const BYTE *)indices + (SIZE_T)startIndex * indexStride;
        minI = 0xFFFFFFFFu;
        for (UINT i = 0; i < count; i++)
        {
            UINT v = indexStride == 4 ? ((const UINT *)ib)[i] : ((const USHORT *)ib)[i];
            if (v < minI)
                minI = v;
            if (v > maxI)
                maxI = v;
        }
        lo = (UINT)((INT)minI + baseVertex);
        nv = maxI - minI + 1;
    }
    else
    {
        lo = firstVertex;
        nv = count;
    }
    (void)minIndex;
    (void)numVertices;
    UINT nvb = 0;
    UINT vb[16][2];
    for (UINT s = 0; s < 16; s++)
    {
        vb[s][0] = vb[s][1] = 0;
        if (!(streams & (1u << s)))
            continue;
        if (s == 15 && !(dev->Decl && dev->Streams[15].Stride))
        {
            /* inputs the declaration lacks read zeros */
            static const float zero[4] = {0, 0, 0, 0};
            UINT zoff;
            if (!upload(dev, zero, sizeof(zero), &zoff))
                return cpu(dev, "vertex data");
            vb[s][0] = 0;
            vb[s][1] = zoff;
            nvb = 16;
            continue;
        }
        const BYTE *p = stream_ptr(dev, s);
        UINT stride = dev->Streams[s].Stride;
        if (!p)
            return cpu(dev, "vertex stream");
        /* per-vertex streams: the vertices the draw uses; per-instance
         * streams: one element per divisor's worth of instances, from 0 */
        UINT slo = lo, snv = nv;
        if (sdiv[s])
            slo = 0, snv = (ninst + sdiv[s] - 1) / sdiv[s];
        /* never read past the vertex buffer */
        V7Resource *vbr = dev->Streams[s].Res;
        if (vbr && stride && !dev->Streams[s].UserMem)
        {
            SIZE_T size = vbr->Surf[0].Size, off = dev->Streams[s].Offset;
            UINT avail = off < size ? (UINT)((size - off) / stride) : 0;
            if (slo >= avail)
                return cpu(dev, "vertices outside the buffer");
            if (slo + snv > avail)
                snv = avail - slo;
        }
        UINT off;
        UINT bytes = stride ? snv * stride : 64;
        V7TRACE(dev, "  stream %u: %s %u..+%u stride %u = %u bytes (first %u base %d min %u num %u start %u)", s,
                sdiv[s] ? "instances" : "vertices", slo, snv, stride, bytes, firstVertex, baseVertex, minIndex,
                numVertices, startIndex);
        const BYTE *src = p + (SIZE_T)slo * stride;
        /* D3DCOLOR elements in this stream: B,G,R,A -> R,G,B,A */
        UINT colorOff[8], ncolor = 0;
        for (UINT j = 0; j < dev->Decl->Count && ncolor < 8; j++)
            if (dev->Decl->Elem[j].Stream == s && dev->Decl->Elem[j].Type == D3DDECLTYPE_D3DCOLOR)
                colorOff[ncolor++] = dev->Decl->Elem[j].Offset;
        if (ncolor && stride)
        {
            if (vg->ScratchSize < bytes)
            {
                v7_free(vg->Scratch);
                vg->ScratchSize = (bytes + 4095) & ~4095u;
                vg->Scratch = (BYTE *)v7_alloc(vg->ScratchSize);
                if (!vg->Scratch)
                {
                    vg->ScratchSize = 0;
                    return cpu(dev, "out of memory");
                }
            }
            memcpy(vg->Scratch, src, bytes);
            for (UINT v = 0; v < snv; v++)
                for (UINT c = 0; c < ncolor; c++)
                {
                    BYTE *q = vg->Scratch + (SIZE_T)v * stride + colorOff[c];
                    BYTE t = q[0];
                    q[0] = q[2];
                    q[2] = t;
                }
            src = vg->Scratch;
        }
        if (!upload(dev, src, bytes, &off))
            return cpu(dev, "vertex data too large");
        vb[s][0] = stride;
        vb[s][1] = off;
        nvb = s + 1;
    }
    if (!vg_room(dev, 3 * 16 + 1 + 16, 16))
        return E_FAIL;
    D(vg, CMD0(CC_VERTEX_BUFFERS, 0, nvb * 3));
    for (UINT s = 0; s < nvb; s++)
    {
        D(vg, vb[s][0]);
        D(vg, vb[s][1]);
        if (streams & (1u << s))
            D_res(dev, NULL, 0);
        else
            D(vg, 0);
    }
    UINT start = 0;
    if (indices)
    {
        /* The indices rebased to the copy, which starts at vertex lo: no
         * index bias (base vertex), which hosts may not support */
        UINT ioff, ibytes = count * indexStride;
        if (vg->ScratchSize < ibytes)
        {
            v7_free(vg->Scratch);
            vg->ScratchSize = (ibytes + 4095) & ~4095u;
            vg->Scratch = (BYTE *)v7_alloc(vg->ScratchSize);
            if (!vg->Scratch)
            {
                vg->ScratchSize = 0;
                return cpu(dev, "out of memory");
            }
        }
        const BYTE *ib = (const BYTE *)indices + (SIZE_T)startIndex * indexStride;
        if (indexStride == 4)
            for (UINT i = 0; i < count; i++)
                ((UINT *)vg->Scratch)[i] = ((const UINT *)ib)[i] - minI;
        else
            for (UINT i = 0; i < count; i++)
                ((USHORT *)vg->Scratch)[i] = (USHORT)(((const USHORT *)ib)[i] - minI);
        if (!upload(dev, vg->Scratch, ibytes, &ioff))
            return cpu(dev, "index data too large");
        if (!vg_room(dev, 24, 2))
            return E_FAIL;
        D(vg, CMD0(CC_INDEX_BUFFER, 0, 3));
        D_res(dev, NULL, 0);
        D(vg, indexStride);
        D(vg, ioff);
    }
    if (!vg_room(dev, 16, 0))
        return E_FAIL;
    /* An upload may have flushed: the submission with the draw must name
     * the targets and textures again (vg_alloc does nothing for those
     * already listed). */
    for (UINT i = 0; i < 4; i++)
        if (dev->RT[i])
            vg_alloc(dev, &dev->RT[i]->Surf[dev->RTSub[i]], V7VG_AF_RENDER);
    if (dev->DS && (dev->RS[D3DRS_ZENABLE] != D3DZB_FALSE || dev->RS[D3DRS_STENCILENABLE]))
        vg_alloc(dev, &dev->DS->Surf[0], V7VG_AF_RENDER);
    for (UINT i = 0; i < 16; i++)
        if ((psh->VgLay.SamplerMask & (1u << i)) && dev->Tex[i])
            vg_alloc_texture(dev, dev->Tex[i]);
    for (UINT i = 0; i < 4; i++)
        if ((vs->VgLay.VsSamplerMask & (1u << i)) && dev->Tex[16 + i])
            vg_alloc_texture(dev, dev->Tex[16 + i]);
    D(vg, CMD0(CC_DRAW, 0, 12));
    D(vg, start);
    D(vg, count);
    D(vg, mode);
    D(vg, indices ? 1 : 0);
    D(vg, ninst);     /* instances */
    D(vg, 0);         /* index bias: none, the indices are rebased */
    D(vg, 0);         /* start instance */
    D(vg, 0);         /* primitive restart */
    D(vg, 0);
    D(vg, 0);                                 /* min index (rebased) */
    D(vg, indices ? maxI - minI : count - 1); /* max index */
    D(vg, 0);

    for (UINT i = 0; i < 4; i++)
        if (dev->RT[i])
            dev->RT[i]->Surf[dev->RTSub[i]].VgHost = 1;
    if (dev->DS && dev->RS[D3DRS_ZENABLE] != D3DZB_FALSE)
        dev->DS->Surf[0].VgHost = 1;
    vg->GpuDraws++;
    return S_OK;
}

/* ------------------------------------------------------------------ */
/* Clears and blits                                                    */
/* ------------------------------------------------------------------ */

/* A clear limited to rectangles, the viewport or the scissor: virgl's
 * CLEAR ignores the scissor, so draw a quad over each rectangle instead. */
static const char g_clear_vs[] = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
static const char g_clear_fs[] =
    "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL OUT[0], COLOR\nDCL CONST[0]\nMOV OUT[0], CONST[0]\nEND\n";

static UINT internal_shader(V7Device *dev, UINT type, const char *text)
{
    V7Vg *vg = dev->Vg;
    UINT len = (UINT)lstrlenA(text) + 1, dw = (len + 3) / 4, h = vg_handle(vg);
    D(vg, CMD0(CC_CREATE, OBJ_SHADER, 5 + dw));
    D(vg, h);
    D(vg, type);
    D(vg, len);
    D(vg, 4096); /* tokens for the parsed shader (the video shader needs ~1500) */
    D(vg, 0);
    memset(&vg->Cmd[vg->NCmd], 0, dw * 4);
    memcpy(&vg->Cmd[vg->NCmd], text, len);
    vg->NCmd += dw;
    return h;
}

static HRESULT clear_rects(V7Device *dev, UINT flags, const float color[4], float z, UINT stencil, UINT nrects,
                           const RECT *rects, UINT nrt, UINT tw, UINT th)
{
    V7Vg *vg = dev->Vg;
    if (!vg_room(dev, 400 + nrects * 32, 4))
        return E_FAIL;
    if (!vg->ClearVS)
    {
        vg->ClearVS = internal_shader(dev, PIPE_SHADER_VERTEX, g_clear_vs);
        vg->ClearFS = internal_shader(dev, PIPE_SHADER_FRAGMENT, g_clear_fs);
        vg->ClearVE = vg_handle(vg);
        D(vg, CMD0(CC_CREATE, OBJ_VERTEX_ELEMENTS, 5));
        D(vg, vg->ClearVE);
        D(vg, 0);
        D(vg, 0);
        D(vg, 0);
        D(vg, 31); /* R32G32B32A32_FLOAT */
    }
    UINT d[12];
    /* blend: write colors only when clearing them */
    memset(d, 0, sizeof(d));
    for (UINT i = 0; i < 4; i++)
        d[2 + i] = (flags & D3DCLEAR_TARGET) ? (0x11u << 9) | (1u << 4) | (0xFu << 27) : 0;
    UINT h = vg_state(dev, vg->Blend, &vg->NBlend, OBJ_BLEND, d, 10);
    D(vg, CMD0(CC_BIND, OBJ_BLEND, 1));
    D(vg, h);
    /* depth and stencil: always pass, write the clear values */
    memset(d, 0, sizeof(d));
    if (flags & D3DCLEAR_ZBUFFER)
        d[0] = 1 | (1u << 1) | (7u << 2);
    if (flags & D3DCLEAR_STENCIL)
        d[1] = 1 | (7u << 1) | (2u << 4) | (2u << 7) | (2u << 10) | (0xFFu << 13) | (0xFFu << 21);
    h = vg_state(dev, vg->Dsa, &vg->NDsa, OBJ_DSA, d, 4);
    D(vg, CMD0(CC_BIND, OBJ_DSA, 1));
    D(vg, h);
    D(vg, CMD0(CC_STENCIL_REF, 0, 1));
    D(vg, (stencil & 0xFF) | ((stencil & 0xFF) << 8));
    /* rasterizer: no culling, scissored */
    memset(d, 0, sizeof(d));
    union { float f; UINT u; } one;
    one.f = 1.0f;
    d[0] = (1u << 1) | (1u << 14) | (1u << 29);
    d[1] = one.u;
    d[4] = one.u;
    h = vg_state(dev, vg->Rast, &vg->NRast, OBJ_RASTERIZER, d, 8);
    D(vg, CMD0(CC_BIND, OBJ_RASTERIZER, 1));
    D(vg, h);
    D(vg, CMD0(CC_BIND_SHADER, 0, 2));
    D(vg, vg->ClearVS);
    D(vg, PIPE_SHADER_VERTEX);
    D(vg, CMD0(CC_BIND_SHADER, 0, 2));
    D(vg, vg->ClearFS);
    D(vg, PIPE_SHADER_FRAGMENT);
    D(vg, CMD0(CC_BIND, OBJ_VERTEX_ELEMENTS, 1));
    D(vg, vg->ClearVE);
    D(vg, CMD0(CC_CONSTANT_BUFFER, 0, 6));
    D(vg, PIPE_SHADER_FRAGMENT);
    D(vg, 0);
    for (int i = 0; i < 4; i++)
        Df(vg, color[i]);
    vg->PsShadowN = 0;
    /* the whole target; positions are already in clip space */
    D(vg, CMD0(CC_VIEWPORT, 0, 7));
    D(vg, 0);
    Df(vg, tw * 0.5f);
    Df(vg, -(float)th * 0.5f);
    Df(vg, 0.5f);
    Df(vg, tw * 0.5f);
    Df(vg, th * 0.5f);
    Df(vg, 0.5f);
    float zc = z * 2.0f - 1.0f;
    float tri[3][4] = {{-1, -1, zc, 1}, {3, -1, zc, 1}, {-1, 3, zc, 1}};
    UINT off;
    if (!upload(dev, tri, sizeof(tri), &off))
        return E_FAIL;
    D(vg, CMD0(CC_VERTEX_BUFFERS, 0, 3));
    D(vg, 16);
    D(vg, off);
    D_res(dev, NULL, 0);

    /* each rectangle, within the viewport and the scissor */
    RECT vp = {(LONG)dev->Viewport.X, (LONG)dev->Viewport.Y, (LONG)(dev->Viewport.X + dev->Viewport.Width),
               (LONG)(dev->Viewport.Y + dev->Viewport.Height)};
    UINT n = nrects ? nrects : 1;
    for (UINT i = 0; i < n; i++)
    {
        RECT r = nrects ? rects[i] : vp;
        r.left = v7_imax(r.left, vp.left);
        r.top = v7_imax(r.top, vp.top);
        r.right = v7_imin(r.right, vp.right);
        r.bottom = v7_imin(r.bottom, vp.bottom);
        if (dev->RS[D3DRS_SCISSORTESTENABLE])
        {
            r.left = v7_imax(r.left, dev->Scissor.left);
            r.top = v7_imax(r.top, dev->Scissor.top);
            r.right = v7_imin(r.right, dev->Scissor.right);
            r.bottom = v7_imin(r.bottom, dev->Scissor.bottom);
        }
        r.left = v7_imax(r.left, 0);
        r.top = v7_imax(r.top, 0);
        r.right = v7_imin(r.right, (LONG)tw);
        r.bottom = v7_imin(r.bottom, (LONG)th);
        if (r.left >= r.right || r.top >= r.bottom)
            continue;
        if (!vg_room(dev, 20, 0))
            return E_FAIL;
        D(vg, CMD0(CC_SCISSOR, 0, 3));
        D(vg, 0);
        D(vg, (UINT)r.left | ((UINT)r.top << 16));
        D(vg, (UINT)r.right | ((UINT)r.bottom << 16));
        D(vg, CMD0(CC_DRAW, 0, 12));
        D(vg, 0);
        D(vg, 3);
        D(vg, 4);
        D(vg, 0);
        D(vg, 1);
        D(vg, 0);
        D(vg, 0);
        D(vg, 0);
        D(vg, 0);
        D(vg, 0);
        D(vg, 2);
        D(vg, 0);
    }
    /* the next draw binds its own state again */
    vg->CurBlend = vg->CurDsa = vg->CurRast = vg->CurVe = vg->CurVS = vg->CurPS = 0;
    (void)nrt;
    return S_OK;
}

HRESULT v7_vg_clear(V7Device *dev, UINT flags, const float color[4], float z, UINT stencil, UINT nrects,
                    const RECT *rects)
{
    V7Vg *vg = dev->Vg;
    if (!vg)
        return S_FALSE;
    /* A whole-target clear is virgl's CLEAR; anything smaller is drawn
     * (clear_rects). The runtime passes a whole-target clear as one
     * rectangle. */
    V7Resource *rt = dev->RT[0];
    V7Resource *ds = dev->DS;
    UINT tw = rt ? rt->Surf[dev->RTSub[0]].Width : (ds ? ds->Surf[0].Width : 0);
    UINT th = rt ? rt->Surf[dev->RTSub[0]].Height : (ds ? ds->Surf[0].Height : 0);
    BOOL whole = !dev->RS[D3DRS_SCISSORTESTENABLE] && !dev->Viewport.X && !dev->Viewport.Y &&
                 dev->Viewport.Width >= tw && dev->Viewport.Height >= th;
    for (UINT i = 0; i < nrects; i++)
        if (rects[i].left > 0 || rects[i].top > 0 || rects[i].right < (LONG)tw || rects[i].bottom < (LONG)th)
            whole = FALSE;
    if (!vg_room(dev, 64, 8))
        return E_FAIL;
    UINT nrt;
    if (!bind_framebuffer(dev, &nrt, (flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) != 0))
        return S_FALSE;
    if (!whole)
    {
        HRESULT hr = clear_rects(dev, flags, color, z, stencil, nrects, rects, nrt, tw, th);
        if (FAILED(hr))
            return hr;
        for (UINT i = 0; i < nrt; i++)
            if (dev->RT[i] && (flags & D3DCLEAR_TARGET))
                dev->RT[i]->Surf[dev->RTSub[i]].VgHost = 1;
        if (dev->DS && (flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)))
            dev->DS->Surf[0].VgHost = 1;
        return S_OK;
    }
    UINT buffers = 0;
    if (flags & D3DCLEAR_TARGET)
        for (UINT i = 0; i < nrt; i++)
            buffers |= PIPE_CLEAR_COLOR0 << i;
    if (dev->DS && (flags & D3DCLEAR_ZBUFFER))
        buffers |= PIPE_CLEAR_DEPTH;
    if (dev->DS && (flags & D3DCLEAR_STENCIL))
        buffers |= PIPE_CLEAR_STENCIL;
    if (!buffers)
        return S_OK;
    union { double d; UINT u[2]; } zz;
    zz.d = z;
    D(vg, CMD0(CC_CLEAR, 0, 8));
    D(vg, buffers);
    for (int i = 0; i < 4; i++)
        Df(vg, color[i]);
    D(vg, zz.u[0]);
    D(vg, zz.u[1]);
    D(vg, stencil);
    for (UINT i = 0; i < nrt; i++)
        if (dev->RT[i])
            dev->RT[i]->Surf[dev->RTSub[i]].VgHost = 1;
    if (buffers & (PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL))
        dev->DS->Surf[0].VgHost = 1;
    return S_OK;
}

HRESULT v7_vg_blt(V7Device *dev, V7Resource *src, UINT srcSub, const RECT *sr, V7Resource *dst, UINT dstSub,
                  const RECT *dr, BOOL linear)
{
    V7Vg *vg = dev->Vg;
    if (!vg || !vg_capable(src) || !vg_capable(dst) || srcSub || dstSub || V7VgIsVideo(src->Format) ||
        V7VgIsVideo(dst->Format))
        return S_FALSE;
    if (!vg_room(dev, 24, 2))
        return E_FAIL;
    V7Surf *ss = &src->Surf[0], *ds = &dst->Surf[0];
    D(vg, CMD0(CC_BLIT, 0, 21));
    D(vg, 0xF | ((linear ? 1u : 0) << 8)); /* RGBA, filter */
    D(vg, 0);
    D(vg, 0);
    D_res(dev, ds, V7VG_AF_RENDER);
    D(vg, 0);
    D(vg, V7VgFormat(dst->Format));
    D(vg, (UINT)dr->left);
    D(vg, (UINT)dr->top);
    D(vg, 0);
    D(vg, (UINT)(dr->right - dr->left));
    D(vg, (UINT)(dr->bottom - dr->top));
    D(vg, 1);
    D_res(dev, ss, 0);
    D(vg, 0);
    D(vg, V7VgFormat(src->Format));
    D(vg, (UINT)sr->left);
    D(vg, (UINT)sr->top);
    D(vg, 0);
    D(vg, (UINT)(sr->right - sr->left));
    D(vg, (UINT)(sr->bottom - sr->top));
    D(vg, 1);
    ds->VgHost = 1;
    return S_OK;
}

/* ------------------------------------------------------------------ */
/* Video processing: YUV -> RGB with scaling (v7um_video.c)            */
/* ------------------------------------------------------------------ */

/* The source is a YUV surface's host texture (V7VgHostShape), read with
 * a nearest sampler texel by texel: IN[0] is the source position in luma
 * pixels; luma and chroma are each filtered bilinearly in the shader, then
 * CONST[2..4] (rows of a 3x4 matrix) turn (Y, U, V, 1) into RGB.
 *   CONST[0] = (-, -, 1 / texture width, 1 / texture height)
 *   CONST[1] = (luma width - 1, luma height - 1, chroma width - 1, chroma height - 1)
 *   CONST[5] = (-, -, NV12: first chroma row, output alpha) */
#define VID_HEAD                                                                                                      \
    "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n"           \
    "DCL SAMP[0]\nDCL CONST[0..5]\nDCL TEMP[0..11]\nIMM FLT32 { 0.5, 1.0, 0.0, 2.0 }\n"
/* integer tap positions: TEMP[2] = (x0, y0, x1, y1), TEMP[3].xy = weights */
#define VID_TAPS(CLAMP)                                                                                               \
    "FLR TEMP[2].xy, TEMP[1].xyyy\nFRC TEMP[3].xy, TEMP[1].xyyy\nADD TEMP[2].zw, TEMP[2].xxxy, IMM[0].yyyy\n"         \
    "MAX TEMP[2], TEMP[2], IMM[0].zzzz\nMIN TEMP[2], TEMP[2], CONST[1]." CLAMP "\n"
#define VID_LUMA_SETUP "ADD TEMP[1].xy, IN[0].xyyy, -IMM[0].xxxx\n" VID_TAPS("xyxy")
#define VID_TEXEL(IX, IY)                                                                                             \
    "ADD TEMP[6].x, " IX ", IMM[0].xxxx\nMUL TEMP[6].x, TEMP[6].xxxx, CONST[0].zzzz\n"                                \
    "ADD TEMP[6].y, " IY ", IMM[0].xxxx\nMUL TEMP[6].y, TEMP[6].yyyy, CONST[0].wwww\nTEX TEMP[7], TEMP[6], SAMP[0], 2D\n"
/* packed 4:2:2: luma pixel x is in texel x/2, channel EVEN or ODD */
#define VID_LUMA_PACKED(IX, IY, DST, EVEN, ODD)                                                                       \
    "MUL TEMP[5].x, " IX ", IMM[0].xxxx\nFLR TEMP[5].y, TEMP[5].xxxx\nFRC TEMP[5].z, TEMP[5].xxxx\n"                  \
    "MUL TEMP[5].z, TEMP[5].zzzz, IMM[0].wwww\n" VID_TEXEL("TEMP[5].yyyy", IY)                                         \
    "LRP " DST ", TEMP[5].zzzz, TEMP[7]." ODD ", TEMP[7]." EVEN "\n"
#define VID_LUMA_PLANAR(IX, IY, DST) VID_TEXEL(IX, IY) "MOV " DST ", TEMP[7].xxxx\n"
#define VID_LUMA_ALL(TAP)                                                                                             \
    TAP("TEMP[2].xxxx", "TEMP[2].yyyy", "TEMP[4].x") TAP("TEMP[2].zzzz", "TEMP[2].yyyy", "TEMP[4].y")               \
    TAP("TEMP[2].xxxx", "TEMP[2].wwww", "TEMP[4].z") TAP("TEMP[2].zzzz", "TEMP[2].wwww", "TEMP[4].w")
#define VID_BILERP(SRC, DST)                                                                                          \
    "LRP TEMP[8].x, TEMP[3].xxxx, " SRC ".yyyy, " SRC ".xxxx\nLRP TEMP[8].y, TEMP[3].xxxx, " SRC ".wwww, " SRC        \
    ".zzzz\nLRP " DST ", TEMP[3].yyyy, TEMP[8].yyyy, TEMP[8].xxxx\n"
/* chroma: packed, one texel holds U and V */
#define VID_CHROMA_PACKED(JX, JY, K, CU, CV)                                                                          \
    VID_TEXEL(JX, JY) "MOV TEMP[10]." K ", TEMP[7]." CU "\nMOV TEMP[11]." K ", TEMP[7]." CV "\n"
/* NV12: U at x = 2j, V at 2j + 1, rows from CONST[5].z */
#define VID_CHROMA_NV12(JX, JY, K)                                                                                    \
    "MUL TEMP[6].x, " JX ", IMM[0].wwww\nADD TEMP[6].x, TEMP[6].xxxx, IMM[0].xxxx\n"                                  \
    "MUL TEMP[6].x, TEMP[6].xxxx, CONST[0].zzzz\nADD TEMP[6].y, " JY ", CONST[5].zzzz\n"                              \
    "ADD TEMP[6].y, TEMP[6].yyyy, IMM[0].xxxx\nMUL TEMP[6].y, TEMP[6].yyyy, CONST[0].wwww\n"                          \
    "TEX TEMP[7], TEMP[6], SAMP[0], 2D\nMOV TEMP[10]." K ", TEMP[7].xxxx\n"                                           \
    "ADD TEMP[6].x, TEMP[6].xxxx, CONST[0].zzzz\nTEX TEMP[7], TEMP[6], SAMP[0], 2D\nMOV TEMP[11]." K ", TEMP[7].xxxx\n"
#define VID_CHROMA_ALL(TAP)                                                                                           \
    TAP("TEMP[2].xxxx", "TEMP[2].yyyy", "x") TAP("TEMP[2].zzzz", "TEMP[2].yyyy", "y")                               \
    TAP("TEMP[2].xxxx", "TEMP[2].wwww", "z") TAP("TEMP[2].zzzz", "TEMP[2].wwww", "w")
#define VID_TAIL                                                                                                      \
    VID_BILERP("TEMP[10]", "TEMP[9].y") VID_BILERP("TEMP[11]", "TEMP[9].z")                                          \
    "MOV TEMP[9].w, IMM[0].yyyy\nDP4_SAT OUT[0].x, TEMP[9], CONST[2]\nDP4_SAT OUT[0].y, TEMP[9], CONST[3]\n"          \
    "DP4_SAT OUT[0].z, TEMP[9], CONST[4]\nMOV OUT[0].w, CONST[5].wwww\nEND\n"

#define YUY2_LUMA(IX, IY, DST) VID_LUMA_PACKED(IX, IY, DST, "xxxx", "zzzz")
#define UYVY_LUMA(IX, IY, DST) VID_LUMA_PACKED(IX, IY, DST, "yyyy", "wwww")
#define YUY2_CHROMA(JX, JY, K) VID_CHROMA_PACKED(JX, JY, K, "yyyy", "wwww")
#define UYVY_CHROMA(JX, JY, K) VID_CHROMA_PACKED(JX, JY, K, "xxxx", "zzzz")

static const char *const g_video_fs[3] = {
    /* YUY2: Y0 U Y1 V */
    VID_HEAD VID_LUMA_SETUP VID_LUMA_ALL(YUY2_LUMA) VID_BILERP("TEMP[4]", "TEMP[9].x")
    "MUL TEMP[1].x, IN[0].xxxx, IMM[0].xxxx\nMOV TEMP[1].y, IN[0].yyyy\nADD TEMP[1].xy, TEMP[1].xyyy, -IMM[0].xxxx\n"
    VID_TAPS("zwzw") VID_CHROMA_ALL(YUY2_CHROMA) VID_TAIL,
    /* UYVY: U Y0 V Y1 */
    VID_HEAD VID_LUMA_SETUP VID_LUMA_ALL(UYVY_LUMA) VID_BILERP("TEMP[4]", "TEMP[9].x")
    "MUL TEMP[1].x, IN[0].xxxx, IMM[0].xxxx\nMOV TEMP[1].y, IN[0].yyyy\nADD TEMP[1].xy, TEMP[1].xyyy, -IMM[0].xxxx\n"
    VID_TAPS("zwzw") VID_CHROMA_ALL(UYVY_CHROMA) VID_TAIL,
    /* NV12: Y plane, then interleaved U V at half resolution */
    VID_HEAD VID_LUMA_SETUP VID_LUMA_ALL(VID_LUMA_PLANAR) VID_BILERP("TEMP[4]", "TEMP[9].x")
    "MUL TEMP[1].xy, IN[0].xyyy, IMM[0].xxxx\nADD TEMP[1].xy, TEMP[1].xyyy, -IMM[0].xxxx\n"
    VID_TAPS("zwzw") VID_CHROMA_ALL(VID_CHROMA_NV12) VID_TAIL,
};

static const char g_video_vs[] = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
                                 "MOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";

/* A sampler view of one surface of a video resource (any subresource). */
static UINT video_view(V7Device *dev, V7Resource *res, UINT sub)
{
    V7Vg *vg = dev->Vg;
    V7Surf *s = &res->Surf[sub];
    if (!s->VgView)
    {
        UINT w = s->Width, h = s->Height;
        s->VgView = vg_handle(vg);
        D(vg, CMD0(CC_CREATE, OBJ_SAMPLER_VIEW, 6));
        D(vg, s->VgView);
        D_res(dev, s, 0);
        D(vg, V7VgHostShape(res->Format, &w, &h));
        D(vg, 0);
        D(vg, 0);
        D(vg, 0 | (1 << 3) | (2 << 6) | (3 << 9));
    }
    return s->VgView;
}

static void quad(float (*v)[8], const RECT *r, float tw, float th, const float *src)
{
    /* two triangles; position in clip space (y up), then the source position */
    float x0 = 2.0f * r->left / tw - 1.0f, x1 = 2.0f * r->right / tw - 1.0f;
    float y0 = 1.0f - 2.0f * r->top / th, y1 = 1.0f - 2.0f * r->bottom / th;
    static const BYTE corner[6] = {0, 1, 2, 2, 1, 3};
    for (int i = 0; i < 6; i++)
    {
        int c = corner[i];
        v[i][0] = (c & 1) ? x1 : x0;
        v[i][1] = (c & 2) ? y1 : y0;
        v[i][2] = 0.0f;
        v[i][3] = 1.0f;
        v[i][4] = src ? ((c & 1) ? src[2] : src[0]) : 0.0f;
        v[i][5] = src ? ((c & 2) ? src[3] : src[1]) : 0.0f;
        v[i][6] = 0.0f;
        v[i][7] = 1.0f;
    }
}

static void draw6(V7Vg *vg)
{
    D(vg, CMD0(CC_DRAW, 0, 12));
    D(vg, 0);
    D(vg, 6);
    D(vg, 4); /* triangles */
    D(vg, 0);
    D(vg, 1);
    D(vg, 0);
    D(vg, 0);
    D(vg, 0);
    D(vg, 0);
    D(vg, 0);
    D(vg, 5);
    D(vg, 0);
}

HRESULT v7_vg_video(V7Device *dev, V7Resource *src, UINT srcSub, const RECT *sr, V7Resource *dst, UINT dstSub,
                    const RECT *dr, const RECT *clip, const float m[3][4], float alpha, const float *background)
{
    V7Vg *vg = dev->Vg;
    int kind = !src ? -1 : src->Format == (D3DDDIFORMAT)V7_FOURCC_YUY2 ? 0 :
               src->Format == (D3DDDIFORMAT)V7_FOURCC_UYVY ? 1 : src->Format == (D3DDDIFORMAT)V7_FOURCC_NV12 ? 2 : -1;
    if (!vg || kind < 0 || !vg_capable(src) || !vg_capable(dst) || V7VgIsVideo(dst->Format) ||
        srcSub >= src->SurfCount || dstSub >= dst->SurfCount || dst->ResType != 0)
        return S_FALSE;
    V7Surf *ss = &src->Surf[srcSub], *ds = &dst->Surf[dstSub];
    RECT sc = *clip;
    sc.left = v7_imax(sc.left, 0);
    sc.top = v7_imax(sc.top, 0);
    sc.right = v7_imin(sc.right, (LONG)ds->Width);
    sc.bottom = v7_imin(sc.bottom, (LONG)ds->Height);
    if (sc.left >= sc.right || sc.top >= sc.bottom)
        return S_OK;
    UINT fsLen = (UINT)lstrlenA(g_video_fs[kind]);
    if (!vg_room(dev, 900 + fsLen / 4, 4))
        return E_FAIL;

    /* shaders and vertex layouts, once per device */
    if (!vg->ClearVS)
    {
        vg->ClearVS = internal_shader(dev, PIPE_SHADER_VERTEX, g_clear_vs);
        vg->ClearFS = internal_shader(dev, PIPE_SHADER_FRAGMENT, g_clear_fs);
        vg->ClearVE = vg_handle(vg);
        D(vg, CMD0(CC_CREATE, OBJ_VERTEX_ELEMENTS, 5));
        D(vg, vg->ClearVE);
        D(vg, 0);
        D(vg, 0);
        D(vg, 0);
        D(vg, 31);
    }
    if (!vg->VideoVS)
    {
        vg->VideoVS = internal_shader(dev, PIPE_SHADER_VERTEX, g_video_vs);
        vg->VideoVE = vg_handle(vg);
        D(vg, CMD0(CC_CREATE, OBJ_VERTEX_ELEMENTS, 9));
        D(vg, vg->VideoVE);
        D(vg, 0);
        D(vg, 0);
        D(vg, 0);
        D(vg, 31);
        D(vg, 16);
        D(vg, 0);
        D(vg, 0);
        D(vg, 31);
    }
    if (!vg->VideoFS[kind])
        vg->VideoFS[kind] = internal_shader(dev, PIPE_SHADER_FRAGMENT, g_video_fs[kind]);

    /* the target */
    UINT fb[5] = {0, surface_obj(dev, dst, dstSub, FALSE), 0, 0, 0};
    D(vg, CMD0(CC_FRAMEBUFFER, 0, 3));
    D(vg, 1);
    D(vg, 0);
    D(vg, fb[1]);
    memcpy(vg->CurFb, fb, sizeof(fb));
    vg_alloc(dev, ds, V7VG_AF_RENDER);

    /* states: plain writes, no depth, no culling, scissored */
    UINT d[12];
    memset(d, 0, sizeof(d));
    for (UINT i = 0; i < 4; i++)
        d[2 + i] = (0x11u << 9) | (1u << 4) | (0xFu << 27);
    UINT h = vg_state(dev, vg->Blend, &vg->NBlend, OBJ_BLEND, d, 10);
    D(vg, CMD0(CC_BIND, OBJ_BLEND, 1));
    D(vg, h);
    memset(d, 0, sizeof(d));
    h = vg_state(dev, vg->Dsa, &vg->NDsa, OBJ_DSA, d, 4);
    D(vg, CMD0(CC_BIND, OBJ_DSA, 1));
    D(vg, h);
    union { float f; UINT u; } one;
    one.f = 1.0f;
    d[0] = (1u << 1) | (1u << 14) | (1u << 29);
    d[1] = one.u;
    d[4] = one.u;
    h = vg_state(dev, vg->Rast, &vg->NRast, OBJ_RASTERIZER, d, 8);
    D(vg, CMD0(CC_BIND, OBJ_RASTERIZER, 1));
    D(vg, h);
    float tw = (float)ds->Width, th = (float)ds->Height;
    D(vg, CMD0(CC_VIEWPORT, 0, 7));
    D(vg, 0);
    Df(vg, tw * 0.5f);
    Df(vg, -th * 0.5f);
    Df(vg, 0.5f);
    Df(vg, tw * 0.5f);
    Df(vg, th * 0.5f);
    Df(vg, 0.5f);
    D(vg, CMD0(CC_SCISSOR, 0, 3));
    D(vg, 0);
    D(vg, (UINT)sc.left | ((UINT)sc.top << 16));
    D(vg, (UINT)sc.right | ((UINT)sc.bottom << 16));

    float v[6][8];
    UINT off;
    /* the background: the clip rectangle in a solid color */
    if (background)
    {
        D(vg, CMD0(CC_BIND_SHADER, 0, 2));
        D(vg, vg->ClearVS);
        D(vg, PIPE_SHADER_VERTEX);
        D(vg, CMD0(CC_BIND_SHADER, 0, 2));
        D(vg, vg->ClearFS);
        D(vg, PIPE_SHADER_FRAGMENT);
        D(vg, CMD0(CC_BIND, OBJ_VERTEX_ELEMENTS, 1));
        D(vg, vg->ClearVE);
        D(vg, CMD0(CC_CONSTANT_BUFFER, 0, 6));
        D(vg, PIPE_SHADER_FRAGMENT);
        D(vg, 0);
        for (int i = 0; i < 4; i++)
            Df(vg, background[i]);
        quad(v, &sc, tw, th, NULL);
        if (!upload(dev, v, sizeof(v), &off))
            return E_FAIL;
        D(vg, CMD0(CC_VERTEX_BUFFERS, 0, 3));
        D(vg, 32);
        D(vg, off);
        D_res(dev, NULL, 0);
        draw6(vg);
    }

    /* the video */
    UINT view = video_view(dev, src, srcSub);
    memset(d, 0, sizeof(d));
    d[0] = 2 | (2u << 3) | (2u << 6) | (2u << 11); /* clamp to edge, nearest, no mips */
    UINT samp = vg_state(dev, vg->Samp, &vg->NSamp, OBJ_SAMPLER_STATE, d, 8);
    D(vg, CMD0(CC_SAMPLER_VIEWS, 0, 3));
    D(vg, PIPE_SHADER_FRAGMENT);
    D(vg, 0);
    D(vg, view);
    D(vg, CMD0(CC_BIND_SAMPLERS, 0, 3));
    D(vg, PIPE_SHADER_FRAGMENT);
    D(vg, 0);
    D(vg, samp);
    vg->CurViews[0] = view;
    vg->CurSamps[0] = samp;
    vg_alloc(dev, ss, 0);
    D(vg, CMD0(CC_BIND_SHADER, 0, 2));
    D(vg, vg->VideoVS);
    D(vg, PIPE_SHADER_VERTEX);
    D(vg, CMD0(CC_BIND_SHADER, 0, 2));
    D(vg, vg->VideoFS[kind]);
    D(vg, PIPE_SHADER_FRAGMENT);
    D(vg, CMD0(CC_BIND, OBJ_VERTEX_ELEMENTS, 1));
    D(vg, vg->VideoVE);
    UINT lw = ss->Width, lh = ss->Height, hw = lw, hh = lh;
    V7VgHostShape(src->Format, &hw, &hh);
    UINT cw = (lw + 1) / 2, ch = kind == 2 ? (lh + 1) / 2 : lh;
    float c[6][4] = {
        {0.0f, 0.0f, 1.0f / (float)hw, 1.0f / (float)hh},
        {(float)lw - 1.0f, (float)lh - 1.0f, (float)cw - 1.0f, (float)ch - 1.0f},
        {m[0][0], m[0][1], m[0][2], m[0][3]},
        {m[1][0], m[1][1], m[1][2], m[1][3]},
        {m[2][0], m[2][1], m[2][2], m[2][3]},
        {0.0f, 0.0f, (float)lh, alpha},
    };
    D(vg, CMD0(CC_CONSTANT_BUFFER, 0, 2 + 24));
    D(vg, PIPE_SHADER_FRAGMENT);
    D(vg, 0);
    for (int i = 0; i < 6; i++)
        for (int k = 0; k < 4; k++)
            Df(vg, c[i][k]);
    vg->PsShadowN = 0;
    float srcRect[4] = {(float)sr->left, (float)sr->top, (float)sr->right, (float)sr->bottom};
    quad(v, dr, tw, th, srcRect);
    if (!upload(dev, v, sizeof(v), &off))
        return E_FAIL;
    /* an upload may have flushed: name both surfaces again */
    vg_alloc(dev, ds, V7VG_AF_RENDER);
    vg_alloc(dev, ss, 0);
    D(vg, CMD0(CC_VERTEX_BUFFERS, 0, 3));
    D(vg, 32);
    D(vg, off);
    D_res(dev, NULL, 0);
    draw6(vg);

    /* the next draw binds its own state again */
    vg->CurBlend = vg->CurDsa = vg->CurRast = vg->CurVe = vg->CurVS = vg->CurPS = 0;
    ds->VgHost = 1;
    vg->GpuDraws++;
    return S_OK;
}

/* ------------------------------------------------------------------ */
/* Queries                                                             */
/* ------------------------------------------------------------------ */

/* Resets or reads a query slot (the host writes its result there). */
static BOOL q_slot(V7Device *dev, UINT slot, BOOL reset, V7GL_QUERY *r)
{
    memset(r, 0, sizeof(*r));
    r->Hdr.Magic = V7GL_MAGIC;
    r->Hdr.Op = V7GL_OP_QUERY;
    r->Slot = slot;
    r->Reset = reset;
    D3DDDICB_ESCAPE e;
    memset(&e, 0, sizeof(e));
    e.hDevice = dev->hRTDevice;
    e.pPrivateDriverData = r;
    e.PrivateDriverDataSize = sizeof(*r);
    return dev->cb.pfnEscapeCb && SUCCEEDED(dev->cb.pfnEscapeCb(dev->Adapter->hRTAdapter, &e)) && !r->Hdr.Status;
}

/* An occlusion query on the host: a fresh slot each time, so a late result
 * of an earlier use cannot be taken for this one. FALSE: not on the host
 * (the CPU renderer's count is all there is). */
BOOL v7_vg_query_begin(V7Device *dev, V7Query *q)
{
    V7Vg *vg = dev->Vg;
    V7GL_QUERY r;
    q->Gpu = 0;
    if (!vg)
        return FALSE;
    UINT slot = vg->NextQSlot++ % V7VG_QUERY_SLOTS;
    if (!q_slot(dev, slot, TRUE, &r) || !vg_room(dev, 8, 1))
        return FALSE;
    if (!vg->QHandle[slot])
    {
        vg->QHandle[slot] = vg_handle(vg);
        D(vg, CMD0(CC_CREATE, OBJ_QUERY, 4));
        D(vg, vg->QHandle[slot]);
        D(vg, 0); /* PIPE_QUERY_OCCLUSION_COUNTER, index 0 */
        D(vg, 0); /* offset */
        vg->Reloc[vg->NReloc++] = vg->NCmd;
        D(vg, V7VG_RELOC_QUERY | slot);
    }
    D(vg, CMD0(CC_BEGIN_QUERY, 0, 1));
    D(vg, vg->QHandle[slot]);
    q->Slot = slot;
    q->Gpu = 1;
    return TRUE;
}

void v7_vg_query_end(V7Device *dev, V7Query *q)
{
    V7Vg *vg = dev->Vg;
    if (!vg || !q->Gpu || !vg_room(dev, 5, 0))
        return;
    D(vg, CMD0(CC_END_QUERY, 0, 1));
    D(vg, vg->QHandle[q->Slot]);
    /* no wait here: the host checks its queries as it goes; GetData asks
     * it to wait only when the application wants a result not yet in */
    D(vg, CMD0(CC_GET_QUERY_RESULT, 0, 2));
    D(vg, vg->QHandle[q->Slot]);
    D(vg, 0);
    q->Waited = 0;
}

/* S_OK with the host's count, or S_FALSE (sent what was pending; ask again). */
HRESULT v7_vg_query_get(V7Device *dev, V7Query *q, UINT64 *result)
{
    V7GL_QUERY r;
    *result = 0;
    if (!dev->Vg || !q->Gpu)
        return S_OK;
    if (!q_slot(dev, q->Slot, FALSE, &r))
        return S_OK; /* the kernel driver cannot tell: report no samples rather than hang the caller */
    if (r.State == V7VG_QUERY_DONE)
    {
        *result = r.Result;
        return S_OK;
    }
    if (!q->Waited && vg_room(dev, 3, 0))
    {
        D(dev->Vg, CMD0(CC_GET_QUERY_RESULT, 0, 2));
        D(dev->Vg, dev->Vg->QHandle[q->Slot]);
        D(dev->Vg, 1);
        q->Waited = 1;
    }
    v7_vg_flush(dev);
    return S_FALSE;
}

void v7_vg_stats(V7Device *dev, UINT *gpu, UINT *cpu, UINT *flushes, UINT *readbacks)
{
    V7Vg *vg = dev->Vg;
    *gpu = vg->GpuDraws;
    *cpu = vg->CpuDraws;
    *flushes = vg->Flushes;
    *readbacks = vg->Readbacks;
    vg->GpuDraws = vg->CpuDraws = vg->Flushes = vg->Readbacks = 0;
}
