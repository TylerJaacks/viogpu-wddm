/*
 * viogpu7um: the D3D9 DDI -- adapter, caps, device, resources, state,
 * presentation.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "v7um.h"
#include "../viogpu7_virgl.h"

#define DEV(h) ((V7Device *)(h))
#define RES(h) ((V7Resource *)(h))

V7Resource *v7_res(HANDLE h)
{
    return RES(h);
}

static UINT f2u(float f)
{
    return *(UINT *)&f;
}

/* ------------------------------------------------------------------ */
/* Caps                                                               */
/* ------------------------------------------------------------------ */

static void fill_caps9(D3DCAPS9 *c)
{
    memset(c, 0, sizeof(*c));
    c->DeviceType = D3DDEVTYPE_HAL;
    /* 0x200 (DDCAPS2_NONLOCALVIDMEM): the Windows 7 D3D9 runtime registers
     * only a software device for an adapter whose Caps2 lacks it. */
    c->Caps2 = D3DCAPS2_CANAUTOGENMIPMAP | D3DCAPS2_DYNAMICTEXTURES | D3DCAPS2_FULLSCREENGAMMA | 0x200;
    c->Caps3 = D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD | D3DCAPS3_COPY_TO_VIDMEM | D3DCAPS3_COPY_TO_SYSTEMMEM;
    c->PresentationIntervals = D3DPRESENT_INTERVAL_IMMEDIATE | D3DPRESENT_INTERVAL_ONE;
    c->DevCaps = D3DDEVCAPS_CANBLTSYSTONONLOCAL | D3DDEVCAPS_CANRENDERAFTERFLIP | D3DDEVCAPS_DRAWPRIMITIVES2 |
                 D3DDEVCAPS_DRAWPRIMITIVES2EX | D3DDEVCAPS_DRAWPRIMTLVERTEX | D3DDEVCAPS_EXECUTESYSTEMMEMORY |
                 D3DDEVCAPS_EXECUTEVIDEOMEMORY | D3DDEVCAPS_HWRASTERIZATION | D3DDEVCAPS_HWTRANSFORMANDLIGHT |
                 D3DDEVCAPS_PUREDEVICE | D3DDEVCAPS_TEXTURENONLOCALVIDMEM | D3DDEVCAPS_TEXTUREVIDEOMEMORY |
                 D3DDEVCAPS_TEXTURESYSTEMMEMORY | D3DDEVCAPS_TLVERTEXSYSTEMMEMORY | D3DDEVCAPS_TLVERTEXVIDEOMEMORY |
                 D3DDEVCAPS_FLOATTLVERTEX;
    /* 0x2000: the D3D9 runtime requires it of any HAL with vs_2_0 or later. */
    c->PrimitiveMiscCaps = 0x2000 | D3DPMISCCAPS_MASKZ | D3DPMISCCAPS_CULLNONE | D3DPMISCCAPS_CULLCW | D3DPMISCCAPS_CULLCCW |
                           D3DPMISCCAPS_COLORWRITEENABLE | D3DPMISCCAPS_CLIPPLANESCALEDPOINTS | D3DPMISCCAPS_CLIPTLVERTS |
                           D3DPMISCCAPS_TSSARGTEMP | D3DPMISCCAPS_BLENDOP | D3DPMISCCAPS_INDEPENDENTWRITEMASKS |
                           D3DPMISCCAPS_PERSTAGECONSTANT | D3DPMISCCAPS_SEPARATEALPHABLEND |
                           D3DPMISCCAPS_MRTINDEPENDENTBITDEPTHS | D3DPMISCCAPS_MRTPOSTPIXELSHADERBLENDING |
                           D3DPMISCCAPS_FOGVERTEXCLAMPED;
    c->RasterCaps = D3DPRASTERCAPS_DITHER | D3DPRASTERCAPS_ZTEST | D3DPRASTERCAPS_FOGVERTEX | D3DPRASTERCAPS_MIPMAPLODBIAS |
                    D3DPRASTERCAPS_SCISSORTEST | D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS | D3DPRASTERCAPS_DEPTHBIAS |
                    D3DPRASTERCAPS_COLORPERSPECTIVE | D3DPRASTERCAPS_ANISOTROPY;
    c->ZCmpCaps = 0xFF;
    c->SrcBlendCaps = 0x3FFF;
    c->DestBlendCaps = 0x3FFF;
    c->AlphaCmpCaps = 0xFF;
    c->ShadeCaps = D3DPSHADECAPS_COLORGOURAUDRGB | D3DPSHADECAPS_SPECULARGOURAUDRGB | D3DPSHADECAPS_ALPHAGOURAUDBLEND |
                   D3DPSHADECAPS_FOGGOURAUD;
    c->TextureCaps = D3DPTEXTURECAPS_ALPHA | D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_MIPMAP |
                     D3DPTEXTURECAPS_CUBEMAP | D3DPTEXTURECAPS_MIPCUBEMAP | D3DPTEXTURECAPS_VOLUMEMAP |
                     D3DPTEXTURECAPS_MIPVOLUMEMAP | D3DPTEXTURECAPS_PROJECTED | D3DPTEXTURECAPS_TEXREPEATNOTSCALEDBYSIZE;
    UINT filt = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR | D3DPTFILTERCAPS_MINFANISOTROPIC |
                D3DPTFILTERCAPS_MIPFPOINT | D3DPTFILTERCAPS_MIPFLINEAR | D3DPTFILTERCAPS_MAGFPOINT |
                D3DPTFILTERCAPS_MAGFLINEAR;
    c->TextureFilterCaps = filt;
    c->CubeTextureFilterCaps = filt;
    c->VolumeTextureFilterCaps = filt;
    UINT addr = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR | D3DPTADDRESSCAPS_CLAMP | D3DPTADDRESSCAPS_BORDER |
                D3DPTADDRESSCAPS_INDEPENDENTUV | D3DPTADDRESSCAPS_MIRRORONCE;
    c->TextureAddressCaps = addr;
    c->VolumeTextureAddressCaps = addr;
    c->LineCaps = D3DLINECAPS_TEXTURE | D3DLINECAPS_ZTEST | D3DLINECAPS_BLEND | D3DLINECAPS_ALPHACMP;
    c->MaxTextureWidth = 4096;
    c->MaxTextureHeight = 4096;
    c->MaxVolumeExtent = 512;
    c->MaxTextureRepeat = 8192;
    c->MaxTextureAspectRatio = 4096;
    c->MaxAnisotropy = 16;
    c->MaxVertexW = 1e10f;
    c->GuardBandLeft = -32768.0f;
    c->GuardBandTop = -32768.0f;
    c->GuardBandRight = 32767.0f;
    c->GuardBandBottom = 32767.0f;
    c->StencilCaps = D3DSTENCILCAPS_KEEP | D3DSTENCILCAPS_ZERO | D3DSTENCILCAPS_REPLACE | D3DSTENCILCAPS_INCRSAT |
                     D3DSTENCILCAPS_DECRSAT | D3DSTENCILCAPS_INVERT | D3DSTENCILCAPS_INCR | D3DSTENCILCAPS_DECR |
                     D3DSTENCILCAPS_TWOSIDED;
    c->FVFCaps = 8 | D3DFVFCAPS_PSIZE;
    c->TextureOpCaps = D3DTEXOPCAPS_DISABLE | D3DTEXOPCAPS_SELECTARG1 | D3DTEXOPCAPS_SELECTARG2 |
                       D3DTEXOPCAPS_MODULATE | D3DTEXOPCAPS_MODULATE2X | D3DTEXOPCAPS_MODULATE4X | D3DTEXOPCAPS_ADD |
                       D3DTEXOPCAPS_ADDSIGNED | D3DTEXOPCAPS_ADDSIGNED2X | D3DTEXOPCAPS_SUBTRACT |
                       D3DTEXOPCAPS_ADDSMOOTH | D3DTEXOPCAPS_BLENDDIFFUSEALPHA | D3DTEXOPCAPS_BLENDTEXTUREALPHA |
                       D3DTEXOPCAPS_BLENDFACTORALPHA | D3DTEXOPCAPS_BLENDTEXTUREALPHAPM |
                       D3DTEXOPCAPS_BLENDCURRENTALPHA | D3DTEXOPCAPS_MODULATEALPHA_ADDCOLOR |
                       D3DTEXOPCAPS_MODULATECOLOR_ADDALPHA | D3DTEXOPCAPS_MODULATEINVALPHA_ADDCOLOR |
                       D3DTEXOPCAPS_MODULATEINVCOLOR_ADDALPHA | D3DTEXOPCAPS_DOTPRODUCT3 | D3DTEXOPCAPS_MULTIPLYADD |
                       D3DTEXOPCAPS_LERP;
    c->MaxTextureBlendStages = 8;
    c->MaxSimultaneousTextures = 8;
    c->VertexProcessingCaps = D3DVTXPCAPS_TEXGEN;
    c->MaxActiveLights = 8;
    c->MaxUserClipPlanes = 6; /* required with more than one render target */
    c->MaxVertexBlendMatrices = 0;
    c->MaxVertexBlendMatrixIndex = 0;
    c->MaxPointSize = 256.0f;
    c->MaxPrimitiveCount = 0xFFFFF;
    c->MaxVertexIndex = 0xFFFFFF;
    c->MaxStreams = 16;
    c->MaxStreamStride = 508;
    /* vs_3_0 + ps_2_x: what Direct3D 10 feature level 9_3 asks for, and the
     * level DWM tries first on a driver without a D3D10 UMD. */
    c->VertexShaderVersion = D3DVS_VERSION(3, 0);
    c->MaxVertexShaderConst = 256;
    c->PixelShaderVersion = D3DPS_VERSION(2, 0);
    c->PixelShader1xMaxValue = 8.0f;
    c->DevCaps2 = D3DDEVCAPS2_STREAMOFFSET | D3DDEVCAPS2_VERTEXELEMENTSCANSHARESTREAMOFFSET |
                  D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES;
    c->MasterAdapterOrdinal = 0;
    c->AdapterOrdinalInGroup = 0;
    c->NumberOfAdaptersInGroup = 1;
    c->DeclTypes = D3DDTCAPS_UBYTE4 | D3DDTCAPS_UBYTE4N | D3DDTCAPS_SHORT2N | D3DDTCAPS_SHORT4N |
                   D3DDTCAPS_USHORT2N | D3DDTCAPS_USHORT4N | D3DDTCAPS_UDEC3 | D3DDTCAPS_DEC3N |
                   D3DDTCAPS_FLOAT16_2 | D3DDTCAPS_FLOAT16_4;
    c->NumSimultaneousRTs = 4;
    c->StretchRectFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MINFLINEAR |
                               D3DPTFILTERCAPS_MAGFLINEAR;
    c->VS20Caps.Caps = D3DVS20CAPS_PREDICATION;
    c->VS20Caps.DynamicFlowControlDepth = 24;
    c->VS20Caps.NumTemps = 32;
    c->VS20Caps.StaticFlowControlDepth = 4;
    c->PS20Caps.Caps = D3DPS20CAPS_ARBITRARYSWIZZLE | D3DPS20CAPS_GRADIENTINSTRUCTIONS | D3DPS20CAPS_PREDICATION |
                       D3DPS20CAPS_NODEPENDENTREADLIMIT | D3DPS20CAPS_NOTEXINSTRUCTIONLIMIT;
    c->PS20Caps.DynamicFlowControlDepth = 24;
    c->PS20Caps.NumTemps = 32;
    c->PS20Caps.StaticFlowControlDepth = 4;
    c->PS20Caps.NumInstructionSlots = 512;
    c->VertexTextureFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MAGFPOINT;
    c->MaxVShaderInstructionsExecuted = 65535;
    c->MaxPShaderInstructionsExecuted = 65535;
    c->MaxVertexShader30InstructionSlots = 512;
}

static const D3DDDIQUERYTYPE g_queries[] = {D3DDDIQUERYTYPE_EVENT,          D3DDDIQUERYTYPE_OCCLUSION,
                                            D3DDDIQUERYTYPE_TIMESTAMP,      D3DDDIQUERYTYPE_TIMESTAMPDISJOINT,
                                            D3DDDIQUERYTYPE_TIMESTAMPFREQ,  D3DDDIQUERYTYPE_VCACHE};

static HRESULT APIENTRY GetCaps(HANDLE hAdapter, CONST D3DDDIARG_GETCAPS *p)
{
    (void)hAdapter;
    if (p->pData && p->DataSize)
        memset(p->pData, 0, p->DataSize);
    if (v7_video_caps(p))
        return S_OK;
    switch (p->Type)
    {
        case D3DDDICAPS_DDRAW:
            if (p->DataSize >= sizeof(DDRAW_CAPS))
            {
                DDRAW_CAPS *c = (DDRAW_CAPS *)p->pData;
                c->Caps = DDRAW_CAPS_COLORKEY | DDRAW_CAPS_BLTDEPTHFILL;
                c->Caps2 = DDRAW_CAPS2_DYNAMICTEXTURES | DDRAW_CAPS2_FLIPNOVSYNC | DDRAW_CAPS2_FLIPINTERVAL;
                c->CKeyCaps = DDRAW_CKEYCAPS_SRCBLT;
                c->FxCaps = DDRAW_FXCAPS_BLTMIRRORLEFTRIGHT | DDRAW_FXCAPS_BLTMIRRORUPDOWN;
            }
            break;
        case D3DDDICAPS_GETFORMATCOUNT:
            {
                UINT n;
                v7_format_table(&n);
                *(UINT *)p->pData = n;
                break;
            }
        case D3DDDICAPS_GETFORMATDATA:
            {
                UINT n;
                const V7FormatInfo *t = v7_format_table(&n);
                FORMATOP *ops = (FORMATOP *)p->pData;
                UINT max = p->DataSize / sizeof(FORMATOP);
                for (UINT i = 0; i < n && i < max; i++)
                {
                    ops[i].Format = t[i].Format;
                    ops[i].Operations = t[i].Ops;
                    ops[i].FlipMsTypes = 0;
                    ops[i].BltMsTypes = 0;
                    ops[i].PrivateFormatBitCount = 0;
                }
                break;
            }
        case D3DDDICAPS_GETMULTISAMPLEQUALITYLEVELS:
            if (p->pInfo && p->DataSize >= sizeof(DDIMULTISAMPLEQUALITYLEVELSDATA))
            {
                /* the request comes in pInfo; we have no multisampling */
                DDIMULTISAMPLEQUALITYLEVELSDATA *q = (DDIMULTISAMPLEQUALITYLEVELSDATA *)p->pData;
                *q = *(DDIMULTISAMPLEQUALITYLEVELSDATA *)p->pInfo;
                q->QualityLevels = 0;
            }
            break;
        case D3DDDICAPS_GETD3DQUERYCOUNT:
            *(UINT *)p->pData = sizeof(g_queries) / sizeof(g_queries[0]);
            break;
        case D3DDDICAPS_GETD3DQUERYDATA:
            memcpy(p->pData, g_queries, v7_imin((int)p->DataSize, (int)sizeof(g_queries)));
            break;
        case D3DDDICAPS_GETD3D3CAPS:
            if (p->DataSize >= sizeof(D3DHAL_GLOBALDRIVERDATA))
            {
                D3DHAL_GLOBALDRIVERDATA *g = (D3DHAL_GLOBALDRIVERDATA *)p->pData;
                g->dwSize = sizeof(*g);
                g->hwCaps.dwSize = sizeof(D3DDEVICEDESC_V1);
                g->hwCaps.dwFlags = D3DDD_COLORMODEL | D3DDD_DEVCAPS | D3DDD_DEVICERENDERBITDEPTH;
                g->hwCaps.dcmColorModel = D3DCOLOR_RGB;
                g->hwCaps.dwDevCaps = D3DDEVCAPS_CANRENDERAFTERFLIP | D3DDEVCAPS_DRAWPRIMTLVERTEX |
                                      D3DDEVCAPS_EXECUTESYSTEMMEMORY | D3DDEVCAPS_EXECUTEVIDEOMEMORY |
                                      D3DDEVCAPS_FLOATTLVERTEX | D3DDEVCAPS_HWRASTERIZATION |
                                      D3DDEVCAPS_TEXTURENONLOCALVIDMEM | D3DDEVCAPS_TEXTUREVIDEOMEMORY |
                                      D3DDEVCAPS_TLVERTEXSYSTEMMEMORY;
                g->hwCaps.dtcTransformCaps.dwSize = sizeof(D3DTRANSFORMCAPS);
                g->hwCaps.dtcTransformCaps.dwCaps = D3DTRANSFORMCAPS_CLIP;
                g->hwCaps.bClipping = TRUE;
                g->hwCaps.dlcLightingCaps.dwSize = sizeof(D3DLIGHTINGCAPS);
                g->hwCaps.dpcLineCaps.dwSize = sizeof(D3DPRIMCAPS);
                g->hwCaps.dpcTriCaps.dwSize = sizeof(D3DPRIMCAPS);
                g->hwCaps.dwDeviceRenderBitDepth = DDBD_16 | DDBD_24 | DDBD_32;
                g->hwCaps.dwDeviceZBufferBitDepth = DDBD_16 | DDBD_24 | DDBD_32;
            }
            break;
        case D3DDDICAPS_GETD3D7CAPS:
            if (p->DataSize >= sizeof(D3DHAL_D3DEXTENDEDCAPS))
            {
                D3DCAPS9 c9;
                fill_caps9(&c9);
                D3DHAL_D3DEXTENDEDCAPS *x = (D3DHAL_D3DEXTENDEDCAPS *)p->pData;
                x->dwSize = sizeof(*x);
                x->dwMinTextureWidth = 1;
                x->dwMaxTextureWidth = c9.MaxTextureWidth;
                x->dwMinTextureHeight = 1;
                x->dwMaxTextureHeight = c9.MaxTextureHeight;
                x->dwMaxTextureRepeat = c9.MaxTextureRepeat;
                x->dwMaxTextureAspectRatio = c9.MaxTextureAspectRatio;
                x->dwMaxAnisotropy = c9.MaxAnisotropy;
                x->dvGuardBandLeft = c9.GuardBandLeft;
                x->dvGuardBandTop = c9.GuardBandTop;
                x->dvGuardBandRight = c9.GuardBandRight;
                x->dvGuardBandBottom = c9.GuardBandBottom;
                x->dwStencilCaps = c9.StencilCaps;
                x->dwFVFCaps = c9.FVFCaps;
                x->dwTextureOpCaps = c9.TextureOpCaps;
                x->wMaxTextureBlendStages = (WORD)c9.MaxTextureBlendStages;
                x->wMaxSimultaneousTextures = (WORD)c9.MaxSimultaneousTextures;
                x->dwMaxActiveLights = c9.MaxActiveLights;
                x->dvMaxVertexW = c9.MaxVertexW;
            }
            break;
        case D3DDDICAPS_GETD3D8CAPS:
        case D3DDDICAPS_GETD3D9CAPS:
            {
                /* D3DCAPS8 is a prefix of D3DCAPS9 */
                D3DCAPS9 c9;
                fill_caps9(&c9);
                memcpy(p->pData, &c9, v7_imin((int)p->DataSize, (int)sizeof(c9)));
                break;
            }
        default:
            break;
    }
    return S_OK;
}

/* ------------------------------------------------------------------ */
/* Resources                                                          */
/* ------------------------------------------------------------------ */

static void map_list_add(V7Device *dev, V7Resource *res)
{
    if (res->OnMappedList)
        return;
    res->NextMapped = dev->MappedList;
    dev->MappedList = res;
    res->OnMappedList = TRUE;
}

BYTE *v7_surf_ptr(V7Device *dev, V7Resource *res, UINT sub)
{
    if (!res || sub >= res->SurfCount)
        return NULL;
    V7Surf *s = &res->Surf[sub];
    if (!res->Allocated)
        return s->UserMem ? s->UserMem : res->Mem + s->Offset;
    if (dev->Vg)
        v7_vg_cpu_access(dev, res, sub); /* the GPU's pixels first, and upload again later */
    if (s->Mapped)
        return s->Mapped;
    D3DDDICB_LOCK l;
    memset(&l, 0, sizeof(l));
    l.hAllocation = s->hAlloc;
    HRESULT hr = dev->cb.pfnLockCb(dev->hRTDevice, &l);
    if (FAILED(hr) || !l.pData)
    {
        V7LOG(dev, "LockCb(alloc %x) failed: 0x%x", s->hAlloc, hr);
        return NULL;
    }
    s->Mapped = (BYTE *)l.pData;
    map_list_add(dev, res);
    return s->Mapped;
}

static void unmap_res(V7Device *dev, V7Resource *res, BOOL force)
{
    BOOL still = FALSE;
    for (UINT i = 0; i < res->SurfCount; i++)
    {
        V7Surf *s = &res->Surf[i];
        if (!s->Mapped)
            continue;
        if (s->AppLocks && !force)
        {
            still = TRUE;
            continue;
        }
        D3DDDICB_UNLOCK u;
        u.NumAllocations = 1;
        u.phAllocations = &s->hAlloc;
        dev->cb.pfnUnlockCb(dev->hRTDevice, &u);
        s->Mapped = NULL;
    }
    (void)still;
}

void v7_unmap_all(V7Device *dev)
{
    V7Resource *keep = NULL;
    V7Resource *r = dev->MappedList;
    while (r)
    {
        V7Resource *next = r->NextMapped;
        unmap_res(dev, r, FALSE);
        BOOL any = FALSE;
        for (UINT i = 0; i < r->SurfCount; i++)
            if (r->Surf[i].Mapped)
                any = TRUE;
        if (any)
        {
            r->NextMapped = keep;
            keep = r;
        }
        else
        {
            r->OnMappedList = FALSE;
            r->NextMapped = NULL;
        }
        r = next;
    }
    dev->MappedList = keep;
}

static void map_list_remove(V7Device *dev, V7Resource *res)
{
    V7Resource **pp = &dev->MappedList;
    while (*pp)
    {
        if (*pp == res)
        {
            *pp = res->NextMapped;
            break;
        }
        pp = &(*pp)->NextMapped;
    }
    res->OnMappedList = FALSE;
}

static HRESULT APIENTRY CreateResource(HANDLE hDevice, D3DDDIARG_CREATERESOURCE *p)
{
    V7Device *dev = DEV(hDevice);
    if (!p->SurfCount || !p->pSurfList)
        return E_INVALIDARG;
    V7Resource *res = (V7Resource *)v7_alloc(sizeof(V7Resource));
    if (!res)
        return E_OUTOFMEMORY;
    res->hRTResource = p->hResource;
    res->Format = p->Format;
    res->Pool = p->Pool;
    res->Flags = p->Flags;
    res->SurfCount = p->SurfCount;
    res->Faces = p->Flags.CubeMap ? 6 : 1;
    res->MipLevels = p->SurfCount / res->Faces;
    if (!res->MipLevels)
        res->MipLevels = 1;
    res->ResType = p->Flags.CubeMap ? 1 : (p->Flags.Volume ? 2 : ((p->Flags.VertexBuffer || p->Flags.IndexBuffer) ? 3 : 0));
    res->Surf = (V7Surf *)v7_alloc(sizeof(V7Surf) * p->SurfCount);
    if (!res->Surf)
    {
        v7_free(res);
        return E_OUTOFMEMORY;
    }

    const V7FormatInfo *fi = v7_format(p->Format);
    SIZE_T total = 0;
    for (UINT i = 0; i < p->SurfCount; i++)
    {
        const D3DDDI_SURFACEINFO *si = &p->pSurfList[i];
        V7Surf *s = &res->Surf[i];
        s->Width = si->Width ? si->Width : 1;
        s->Height = si->Height ? si->Height : 1;
        s->Depth = si->Depth ? si->Depth : 1;
        s->Pitch = v7_pitch(p->Format, s->Width);
        s->SlicePitch = s->Pitch * v7_rows(p->Format, s->Height);
        if (si->pSysMem)
        {
            s->UserMem = (BYTE *)si->pSysMem;
            if (si->SysMemPitch)
                s->Pitch = si->SysMemPitch;
            s->SlicePitch = si->SysMemSlicePitch ? si->SysMemSlicePitch : s->Pitch * v7_rows(p->Format, s->Height);
        }
        s->Size = (SIZE_T)s->SlicePitch * s->Depth;
        s->Offset = total;
        if (!s->UserMem)
            total += (s->Size + 15) & ~(SIZE_T)15;
    }
    (void)fi;

    BOOL alloc = p->Flags.Primary || p->Flags.SharedResource || p->Flags.RenderTarget || p->Flags.Overlay ||
                 p->Flags.CaptureBuffer;
    /* Host rendering: textures live in allocations, which the kernel
     * driver backs with host textures. */
    if (dev->Vg && res->ResType <= 2 && p->Pool != D3DDDIPOOL_SYSTEMMEM &&
        (V7VgFormat(p->Format) || V7VgIsVideo(p->Format)) &&
        !p->pSurfList[0].pSysMem)
        alloc = TRUE;
    /* the group the kernel driver keeps for several levels or faces */
    UINT groupType = res->ResType == 1 ? V7_GROUP_CUBE : res->ResType == 2 ? V7_GROUP_VOLUME :
                     (res->ResType == 0 && res->MipLevels > 1) ? V7_GROUP_MIPS : V7_GROUP_NONE;
    if (alloc)
    {
        V7_ALLOC_INFO *info = (V7_ALLOC_INFO *)v7_alloc(sizeof(V7_ALLOC_INFO) * p->SurfCount);
        D3DDDI_ALLOCATIONINFO *ai = (D3DDDI_ALLOCATIONINFO *)v7_alloc(sizeof(D3DDDI_ALLOCATIONINFO) * p->SurfCount);
        V7_RES_INFO ri;
        if (!info || !ai)
        {
            v7_free(info);
            v7_free(ai);
            v7_free(res->Surf);
            v7_free(res);
            return E_OUTOFMEMORY;
        }
        memset(&ri, 0, sizeof(ri));
        ri.Magic = V7_RES_MAGIC;
        ri.Format = p->Format;
        ri.Flags = p->Flags.Value;
        ri.SurfCount = p->SurfCount;
        ri.MipLevels = res->MipLevels;
        ri.Width = res->Surf[0].Width;
        ri.Height = res->Surf[0].Height;
        ri.Depth = res->Surf[0].Depth;
        for (UINT i = 0; i < p->SurfCount; i++)
        {
            V7Surf *s = &res->Surf[i];
            info[i].Magic = V7_ALLOC_MAGIC;
            info[i].Type = p->Flags.Primary ? V7_ALLOC_PRIMARY : V7_ALLOC_GENERIC;
            info[i].Width = s->Width;
            info[i].Height = s->Height;
            info[i].Pitch = s->Pitch;
            info[i].BytesPerPixel = fi ? (fi->Block ? 4 : fi->Bpp) : 4;
            info[i].Format = p->Format;
            info[i].VidPnSourceId = p->VidPnSourceId;
            info[i].Depth = s->Depth;
            info[i].SlicePitch = s->SlicePitch;
            info[i].GroupType = groupType;
            info[i].GroupLevels = res->MipLevels;
            info[i].GroupIndex = i;
            info[i].GroupWidth = res->Surf[0].Width;
            info[i].GroupHeight = res->Surf[0].Height;
            info[i].GroupDepth = res->Surf[0].Depth;
            info[i].Size = ((UINT64)s->Size + 4095) & ~(UINT64)4095;
            ai[i].pSystemMem = s->UserMem;
            ai[i].pPrivateDriverData = &info[i];
            ai[i].PrivateDriverDataSize = sizeof(V7_ALLOC_INFO);
            ai[i].VidPnSourceId = p->VidPnSourceId;
            ai[i].Flags.Primary = p->Flags.Primary;
        }
        D3DDDICB_ALLOCATE a;
        memset(&a, 0, sizeof(a));
        a.pPrivateDriverData = &ri;
        a.PrivateDriverDataSize = sizeof(ri);
        a.hResource = p->hResource;
        a.NumAllocations = p->SurfCount;
        a.pAllocationInfo = ai;
        HRESULT hr = dev->cb.pfnAllocateCb(dev->hRTDevice, &a);
        if (FAILED(hr))
        {
            V7LOG(dev, "AllocateCb failed 0x%x (fmt %u %ux%u flags %x)", hr, p->Format, res->Surf[0].Width,
                  res->Surf[0].Height, p->Flags.Value);
            v7_free(info);
            v7_free(ai);
            v7_free(res->Surf);
            v7_free(res);
            return hr;
        }
        for (UINT i = 0; i < p->SurfCount; i++)
            res->Surf[i].hAlloc = ai[i].hAllocation;
        res->hKMResource = a.hKMResource;
        res->Allocated = TRUE;
        v7_free(info);
        v7_free(ai);
    }
    else if (total)
    {
        res->Mem = (BYTE *)v7_alloc(total);
        if (!res->Mem)
        {
            v7_free(res->Surf);
            v7_free(res);
            return E_OUTOFMEMORY;
        }
    }
    V7DBG(dev, "CreateResource %p fmt=%u pool=%u flags=%x %ux%ux%u surfs=%u alloc=%d", res, p->Format, p->Pool,
          p->Flags.Value, res->Surf[0].Width, res->Surf[0].Height, res->Surf[0].Depth, p->SurfCount, res->Allocated);
    p->hResource = res;
    return S_OK;
}

static void unbind(V7Device *dev, V7Resource *res)
{
    for (int i = 0; i < V7_NUM_SAMPLERS; i++)
        if (dev->Tex[i] == res)
            dev->Tex[i] = NULL;
    for (int i = 0; i < 4; i++)
        if (dev->RT[i] == res)
            dev->RT[i] = NULL;
    if (dev->DS == res)
        dev->DS = NULL;
    for (int i = 0; i < 16; i++)
        if (dev->Streams[i].Res == res)
            dev->Streams[i].Res = NULL;
    if (dev->IndexRes == res)
        dev->IndexRes = NULL;
}

static HRESULT APIENTRY DestroyResource(HANDLE hDevice, HANDLE hResource)
{
    V7Device *dev = DEV(hDevice);
    V7Resource *res = RES(hResource);
    if (!res)
        return S_OK;
    unbind(dev, res);
    v7_vg_forget_resource(dev, res);
    if (res->Allocated)
    {
        unmap_res(dev, res, TRUE);
        if (res->OnMappedList)
            map_list_remove(dev, res);
        if (!res->Opened)
        {
            D3DDDICB_DEALLOCATE d;
            memset(&d, 0, sizeof(d));
            d.hResource = res->hRTResource;
            d.NumAllocations = 0;
            d.HandleList = NULL;
            dev->cb.pfnDeallocateCb(dev->hRTDevice, &d);
        }
    }
    v7_free(res->Mem);
    v7_free(res->Surf);
    v7_free(res);
    return S_OK;
}

static HRESULT APIENTRY OpenResource(HANDLE hDevice, D3DDDIARG_OPENRESOURCE *p)
{
    V7Device *dev = DEV(hDevice);
    if (!p->NumAllocations)
        return E_INVALIDARG;
    V7Resource *res = (V7Resource *)v7_alloc(sizeof(V7Resource));
    if (!res)
        return E_OUTOFMEMORY;
    res->Surf = (V7Surf *)v7_alloc(sizeof(V7Surf) * p->NumAllocations);
    if (!res->Surf)
    {
        v7_free(res);
        return E_OUTOFMEMORY;
    }
    res->hRTResource = p->hResource;
    res->SurfCount = p->NumAllocations;
    res->MipLevels = p->NumAllocations;
    res->Faces = 1;
    res->Allocated = TRUE;
    res->Opened = TRUE;
    res->hKMResource = p->hKMResource;
    res->Pool = D3DDDIPOOL_VIDEOMEMORY;
    const V7_RES_INFO *ri = (const V7_RES_INFO *)p->pPrivateDriverData;
    if (ri && p->PrivateDriverDataSize >= sizeof(V7_RES_INFO) && ri->Magic == V7_RES_MAGIC)
    {
        res->Flags.Value = ri->Flags;
        res->Faces = res->Flags.CubeMap ? 6 : 1;
        res->MipLevels = ri->MipLevels ? ri->MipLevels : 1;
        res->ResType = res->Flags.CubeMap ? 1 : (res->Flags.Volume ? 2 : 0);
    }
    else
    {
        res->Flags.RenderTarget = 1;
        res->Flags.Texture = 1;
        res->MipLevels = 1;
    }
    for (UINT i = 0; i < p->NumAllocations; i++)
    {
        const D3DDDI_OPENALLOCATIONINFO *oa = &p->pOpenAllocationInfo[i];
        const V7_ALLOC_INFO *ai = (const V7_ALLOC_INFO *)oa->pPrivateDriverData;
        V7Surf *s = &res->Surf[i];
        s->hAlloc = oa->hAllocation;
        if (ai && oa->PrivateDriverDataSize >= sizeof(V7_ALLOC_INFO) && ai->Magic == V7_ALLOC_MAGIC)
        {
            s->Width = ai->Width;
            s->Height = ai->Height;
            s->Pitch = ai->Pitch;
            if (i == 0)
                res->Format = ai->Format;
        }
        else
        {
            s->Width = s->Height = 1;
            s->Pitch = 4;
            res->Format = D3DDDIFMT_A8R8G8B8;
        }
        s->Depth = 1;
        s->SlicePitch = s->Pitch * v7_rows(res->Format, s->Height);
        s->Size = s->SlicePitch;
    }
    V7DBG(dev, "OpenResource %p fmt=%u %ux%u allocs=%u flags=%x", res, res->Format, res->Surf[0].Width,
          res->Surf[0].Height, p->NumAllocations, res->Flags.Value);
    p->hResource = res;
    return S_OK;
}

static BYTE *lock_ptr(V7Device *dev, V7Resource *res, UINT sub, BOOL areaValid, const RECT *area, BOOL boxValid,
                      const D3DDDIBOX *box, BOOL rangeValid, const D3DDDIRANGE *range, UINT *pitch, UINT *slice)
{
    BYTE *p = v7_surf_ptr(dev, res, sub);
    if (!p)
        return NULL;
    V7Surf *s = &res->Surf[sub];
    const V7FormatInfo *fi = v7_format(res->Format);
    UINT bpp = fi ? fi->Bpp : 1;
    BOOL blk = fi && fi->Block;
    *pitch = s->Pitch;
    *slice = s->SlicePitch;
    if (rangeValid)
        return p + range->Offset;
    if (areaValid)
    {
        if (blk)
            return p + (SIZE_T)(area->top / 4) * s->Pitch + (SIZE_T)(area->left / 4) * bpp;
        return p + (SIZE_T)area->top * s->Pitch + (SIZE_T)area->left * bpp;
    }
    if (boxValid)
    {
        if (blk)
            return p + (SIZE_T)box->Front * s->SlicePitch + (SIZE_T)(box->Top / 4) * s->Pitch + (SIZE_T)(box->Left / 4) * bpp;
        return p + (SIZE_T)box->Front * s->SlicePitch + (SIZE_T)box->Top * s->Pitch + (SIZE_T)box->Left * bpp;
    }
    return p;
}

static HRESULT APIENTRY Lock(HANDLE hDevice, D3DDDIARG_LOCK *p)
{
    V7Device *dev = DEV(hDevice);
    V7Resource *res = RES(p->hResource);
    if (!res || p->SubResourceIndex >= res->SurfCount)
        return E_INVALIDARG;
    if (p->Flags.NotifyOnly)
        return S_OK;
    UINT pitch, slice;
    BYTE *ptr = lock_ptr(dev, res, p->SubResourceIndex, p->Flags.AreaValid, &p->Area, p->Flags.BoxValid, &p->Box,
                         p->Flags.RangeValid, &p->Range, &pitch, &slice);
    if (!ptr)
        return E_FAIL;
    res->Surf[p->SubResourceIndex].AppLocks++;
    p->pSurfData = ptr;
    p->Pitch = pitch;
    p->SlicePitch = slice;
    return S_OK;
}

static HRESULT APIENTRY Unlock(HANDLE hDevice, CONST D3DDDIARG_UNLOCK *p)
{
    (void)hDevice;
    V7Resource *res = RES(p->hResource);
    if (!res || p->SubResourceIndex >= res->SurfCount)
        return E_INVALIDARG;
    if (p->Flags.NotifyOnly)
        return S_OK;
    V7Surf *s = &res->Surf[p->SubResourceIndex];
    if (s->AppLocks)
        s->AppLocks--;
    return S_OK;
}

static HRESULT APIENTRY LockAsync(HANDLE hDevice, D3DDDIARG_LOCKASYNC *p)
{
    V7Device *dev = DEV(hDevice);
    V7Resource *res = RES(p->hResource);
    if (!res || p->SubResourceIndex >= res->SurfCount)
        return E_INVALIDARG;
    UINT pitch, slice;
    BYTE *ptr = lock_ptr(dev, res, p->SubResourceIndex, p->Flags.AreaValid, &p->Area, p->Flags.BoxValid, &p->Box,
                         p->Flags.RangeValid, &p->Range, &pitch, &slice);
    if (!ptr)
        return E_FAIL;
    res->Surf[p->SubResourceIndex].AppLocks++;
    p->pSurfData = ptr;
    p->Pitch = pitch;
    p->SlicePitch = slice;
    return S_OK;
}

static HRESULT APIENTRY UnlockAsync(HANDLE hDevice, CONST D3DDDIARG_UNLOCKASYNC *p)
{
    (void)hDevice;
    V7Resource *res = RES(p->hResource);
    if (res && p->SubResourceIndex < res->SurfCount && res->Surf[p->SubResourceIndex].AppLocks)
        res->Surf[p->SubResourceIndex].AppLocks--;
    return S_OK;
}

static HRESULT APIENTRY Rename(HANDLE hDevice, CONST D3DDDIARG_RENAME *p)
{
    (void)hDevice;
    (void)p;
    return S_OK;
}

/* ------------------------------------------------------------------ */
/* Presentation, blits, fills                                         */
/* ------------------------------------------------------------------ */

static HRESULT APIENTRY Present(HANDLE hDevice, CONST D3DDDIARG_PRESENT *p)
{
    V7Device *dev = DEV(hDevice);
    V7Resource *src = RES(p->hSrcResource), *dst = RES(p->hDstResource);
    v7_unmap_all(dev);
    v7_vg_flush(dev);
    D3DDDICB_PRESENT cp;
    memset(&cp, 0, sizeof(cp));
    if (src && p->SrcSubResourceIndex < src->SurfCount)
        cp.hSrcAllocation = src->Surf[p->SrcSubResourceIndex].hAlloc;
    if (dst && p->DstSubResourceIndex < dst->SurfCount)
        cp.hDstAllocation = dst->Surf[p->DstSubResourceIndex].hAlloc;
    cp.hContext = dev->hContext;
    LONGLONG t0 = V7_STATS ? v7_now() : 0;
    HRESULT hr = dev->cb.pfnPresentCb(dev->hRTDevice, &cp);
    V7TRACE(dev, "present src %x dst %x flags %x -> 0x%x", cp.hSrcAllocation, cp.hDstAllocation, p->Flags.Value, hr);
    if (V7_STATS)
        v7_stats_present(dev, v7_now() - t0);
    dev->FrameNo++;
    if ((V7_DEBUG && (dev->FrameNo <= 5 || (dev->FrameNo % 300) == 0)) || FAILED(hr))
        V7LOG(dev, "Present #%u src=%p(%x) dst=%p(%x) flags=%x -> 0x%x (draws %u)", dev->FrameNo, src, cp.hSrcAllocation,
              dst, cp.hDstAllocation, p->Flags.Value, hr, dev->DrawCount);
    return hr;
}

static HRESULT APIENTRY Flush(HANDLE hDevice)
{
    v7_unmap_all(DEV(hDevice));
    return v7_vg_flush(DEV(hDevice));
}

static HRESULT BltImpl(HANDLE hDevice, CONST D3DDDIARG_BLT *p)
{
    V7Device *dev = DEV(hDevice);
    V7Resource *src = RES(p->hSrcResource), *dst = RES(p->hDstResource);
    UINT key = p->ColorKey;
    if (v7_video_blt(dev, src, p->SrcSubResourceIndex, &p->SrcRect, dst, p->DstSubResourceIndex, &p->DstRect))
        return S_OK;
    if (dev->Vg && !p->Flags.SrcColorKey && !p->Flags.MirrorLeftRight && !p->Flags.MirrorUpDown &&
        v7_vg_blt(dev, src, p->SrcSubResourceIndex, &p->SrcRect, dst, p->DstSubResourceIndex, &p->DstRect,
                  p->Flags.Linear) == S_OK)
    {
        V7TRACE(dev, "blt %ux%u fmt %u -> %u: GPU", p->DstRect.right - p->DstRect.left, p->DstRect.bottom - p->DstRect.top,
                src ? src->Format : 0, dst ? dst->Format : 0);
        return S_OK;
    }
    V7TRACE(dev, "blt %ux%u fmt %u -> %u flags %x: CPU", p->DstRect.right - p->DstRect.left,
            p->DstRect.bottom - p->DstRect.top, src ? src->Format : 0, dst ? dst->Format : 0, p->Flags.Value);
    v7_blt(dev, src, p->SrcSubResourceIndex, &p->SrcRect, dst, p->DstSubResourceIndex, &p->DstRect, p->Flags.Linear,
           p->Flags.MirrorLeftRight, p->Flags.MirrorUpDown, p->Flags.SrcColorKey ? &key : NULL);
    if (p->Flags.BeginPresentToDwm || p->Flags.EndPresentToDwm || p->Flags.ContinuePresentToDwm)
        v7_unmap_all(dev);
    return S_OK;
}

static void d3dcolor(UINT c, float o[4])
{
    o[0] = (float)((c >> 16) & 255) / 255.0f;
    o[1] = (float)((c >> 8) & 255) / 255.0f;
    o[2] = (float)(c & 255) / 255.0f;
    o[3] = (float)(c >> 24) / 255.0f;
}

static HRESULT ColorFillImpl(HANDLE hDevice, CONST D3DDDIARG_COLORFILL *p)
{
    V7Device *dev = DEV(hDevice);
    float c[4];
    d3dcolor(p->Color, c);
    if (v7_video_fill(dev, RES(p->hResource), p->SubResourceIndex, &p->DstRect, c))
        return S_OK;
    v7_fill_rect(dev, RES(p->hResource), p->SubResourceIndex, &p->DstRect, c);
    return S_OK;
}

static HRESULT APIENTRY DepthFill(HANDLE hDevice, CONST D3DDDIARG_DEPTHFILL *p)
{
    V7Device *dev = DEV(hDevice);
    V7Resource *res = RES(p->hResource);
    if (!res || p->SubResourceIndex >= res->SurfCount)
        return S_OK;
    V7Surf *s = &res->Surf[p->SubResourceIndex];
    BYTE *ptr = v7_surf_ptr(dev, res, p->SubResourceIndex);
    if (!ptr)
        return S_OK;
    RECT r = p->DstRect;
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > (LONG)s->Width) r.right = s->Width;
    if (r.bottom > (LONG)s->Height) r.bottom = s->Height;
    const V7FormatInfo *fi = v7_format(res->Format);
    UINT bpp = fi ? fi->Bpp : 4;
    for (LONG y = r.top; y < r.bottom; y++)
        for (LONG x = r.left; x < r.right; x++)
        {
            BYTE *px = ptr + (SIZE_T)y * s->Pitch + (SIZE_T)x * bpp;
            if (bpp == 2)
                *(USHORT *)px = (USHORT)p->Depth;
            else
                *(UINT *)px = p->Depth;
        }
    return S_OK;
}

static HRESULT ClearImpl(HANDLE hDevice, CONST D3DDDIARG_CLEAR *p, UINT n, CONST RECT *rects)
{
    V7Device *dev = DEV(hDevice);
    RECT vp;
    vp.left = dev->Viewport.X;
    vp.top = dev->Viewport.Y;
    vp.right = dev->Viewport.X + dev->Viewport.Width;
    vp.bottom = dev->Viewport.Y + dev->Viewport.Height;
    UINT count = n ? n : 1;
    float c[4];
    d3dcolor(p->FillColor, c);
    if (dev->Vg && v7_vg_clear(dev, p->Flags, c, p->FillDepth, p->FillStencil, n, rects) == S_OK)
    {
        V7TRACE(dev, "clear flags %x rects %u -> GPU", p->Flags, n);
        return S_OK;
    }
    V7TRACE(dev, "clear flags %x rects %u -> CPU", p->Flags, n);
    for (UINT i = 0; i < count; i++)
    {
        RECT r = vp;
        if (n)
        {
            r.left = v7_imax(rects[i].left, vp.left);
            r.top = v7_imax(rects[i].top, vp.top);
            r.right = v7_imin(rects[i].right, vp.right);
            r.bottom = v7_imin(rects[i].bottom, vp.bottom);
            if (r.left >= r.right || r.top >= r.bottom)
                continue;
        }
        if (p->Flags & D3DCLEAR_TARGET)
            for (int t = 0; t < 4; t++)
                if (dev->RT[t])
                    v7_fill_rect(dev, dev->RT[t], dev->RTSub[t], &r, c);
        if ((p->Flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) && dev->DS)
            v7_fill_depth(dev, dev->DS, 0, &r, p->FillDepth, p->FillStencil, p->Flags);
    }
    return S_OK;
}


/* Clears, fills and blits, timed for V7_STATS */
#define V7_TIMED(call)                                                                                                  \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!V7_STATS)                                                                                                 \
            return call;                                                                                               \
        LONGLONG t0_ = v7_now();                                                                                       \
        HRESULT hr_ = call;                                                                                            \
        DEV(hDevice)->StatOther += v7_now() - t0_;                                                                     \
        return hr_;                                                                                                    \
    } while (0)
static HRESULT APIENTRY Blt(HANDLE hDevice, CONST D3DDDIARG_BLT *p) { V7_TIMED(BltImpl(hDevice, p)); }
static HRESULT APIENTRY ColorFill(HANDLE hDevice, CONST D3DDDIARG_COLORFILL *p) { V7_TIMED(ColorFillImpl(hDevice, p)); }
static HRESULT APIENTRY Clear(HANDLE hDevice, CONST D3DDDIARG_CLEAR *p, UINT n, CONST RECT *rects)
{
    V7_TIMED(ClearImpl(hDevice, p, n, rects));
}

static HRESULT APIENTRY TexBlt(HANDLE hDevice, CONST D3DDDIARG_TEXBLT *p)
{
    V7Device *dev = DEV(hDevice);
    V7Resource *src = RES(p->hSrcResource), *dst = RES(p->hDstResource);
    if (!src || !dst)
        return S_OK;
    UINT sl = v7_tex_level_count(src), dl = v7_tex_level_count(dst);
    UINT skip = sl > dl ? sl - dl : 0;
    UINT faces = dst->ResType == 1 ? 6 : 1;
    for (UINT f = 0; f < faces; f++)
    {
        if (dst->ResType == 1 && p->CubeMapFace != f && p->CubeMapFace < 6 && faces == 6 && p->CubeMapFace != 0xFFFFFFFF)
        {
            /* a specific face */
        }
        for (UINT l = 0; l < dl && l + skip < sl; l++)
        {
            UINT ssub = f * sl + l + skip, dsub = f * dl + l;
            RECT sr, dr;
            sr.left = p->SrcRect.left >> (l + skip);
            sr.top = p->SrcRect.top >> (l + skip);
            sr.right = v7_imax(sr.left + 1, p->SrcRect.right >> (l + skip));
            sr.bottom = v7_imax(sr.top + 1, p->SrcRect.bottom >> (l + skip));
            dr.left = p->DstPoint.x >> l;
            dr.top = p->DstPoint.y >> l;
            dr.right = dr.left + (sr.right - sr.left);
            dr.bottom = dr.top + (sr.bottom - sr.top);
            if (src->ResType == 2)
            {
                /* volume: whole slices */
                BYTE *sp = v7_surf_ptr(dev, src, ssub), *dp = v7_surf_ptr(dev, dst, dsub);
                if (sp && dp)
                    memcpy(dp, sp, (SIZE_T)v7_imin((int)src->Surf[ssub].Size, (int)dst->Surf[dsub].Size));
                continue;
            }
            v7_blt(dev, src, ssub, &sr, dst, dsub, &dr, FALSE, FALSE, FALSE, NULL);
        }
    }
    return S_OK;
}

static HRESULT APIENTRY VolBlt(HANDLE hDevice, CONST D3DDDIARG_VOLUMEBLT *p)
{
    V7Device *dev = DEV(hDevice);
    V7Resource *src = RES(p->hSrcResource), *dst = RES(p->hDstResource);
    if (!src || !dst)
        return S_OK;
    BYTE *sp = v7_surf_ptr(dev, src, 0), *dp = v7_surf_ptr(dev, dst, 0);
    if (!sp || !dp)
        return S_OK;
    V7Surf *ss = &src->Surf[0], *ds = &dst->Surf[0];
    const V7FormatInfo *fi = v7_format(src->Format);
    UINT bpp = fi ? fi->Bpp : 4;
    UINT w = p->SrcBox.Right - p->SrcBox.Left, h = p->SrcBox.Bottom - p->SrcBox.Top, d = p->SrcBox.Back - p->SrcBox.Front;
    for (UINT z = 0; z < d; z++)
        for (UINT y = 0; y < h; y++)
            memcpy(dp + (SIZE_T)(p->DstZ + z) * ds->SlicePitch + (SIZE_T)(p->DstY + y) * ds->Pitch + (SIZE_T)p->DstX * bpp,
                   sp + (SIZE_T)(p->SrcBox.Front + z) * ss->SlicePitch + (SIZE_T)(p->SrcBox.Top + y) * ss->Pitch +
                       (SIZE_T)p->SrcBox.Left * bpp,
                   (SIZE_T)w * bpp);
    return S_OK;
}

static HRESULT APIENTRY BufBlt(HANDLE hDevice, CONST D3DDDIARG_BUFFERBLT *p)
{
    V7Device *dev = DEV(hDevice);
    V7Resource *src = RES(p->hSrcResource), *dst = RES(p->hDstResource);
    if (!src || !dst)
        return S_OK;
    BYTE *sp = v7_surf_ptr(dev, src, 0), *dp = v7_surf_ptr(dev, dst, 0);
    if (sp && dp)
        memmove(dp + p->Offset, sp + p->SrcRange.Offset, p->SrcRange.Size);
    return S_OK;
}

static HRESULT APIENTRY GenerateMipSubLevels(HANDLE hDevice, CONST D3DDDIARG_GENERATEMIPSUBLEVELS *p)
{
    V7Device *dev = DEV(hDevice);
    V7Resource *res = RES(p->hResource);
    if (!res)
        return S_OK;
    UINT levels = v7_tex_level_count(res);
    UINT faces = res->ResType == 1 ? 6 : 1;
    for (UINT f = 0; f < faces; f++)
        for (UINT l = 1; l < levels; l++)
        {
            UINT s = f * levels + l - 1, d = f * levels + l;
            RECT sr = {0, 0, (LONG)res->Surf[s].Width, (LONG)res->Surf[s].Height};
            RECT dr = {0, 0, (LONG)res->Surf[d].Width, (LONG)res->Surf[d].Height};
            v7_blt(dev, res, s, &sr, res, d, &dr, TRUE, FALSE, FALSE, NULL);
        }
    return S_OK;
}

static HRESULT APIENTRY SetDisplayMode(HANDLE hDevice, CONST D3DDDIARG_SETDISPLAYMODE *p)
{
    V7Device *dev = DEV(hDevice);
    V7Resource *res = RES(p->hResource);
    if (!res || p->SubResourceIndex >= res->SurfCount)
        return E_INVALIDARG;
    D3DDDICB_SETDISPLAYMODE m;
    memset(&m, 0, sizeof(m));
    m.hPrimaryAllocation = res->Surf[p->SubResourceIndex].hAlloc;
    v7_unmap_all(dev);
    HRESULT hr = dev->cb.pfnSetDisplayModeCb(dev->hRTDevice, &m);
    V7DBG(dev, "SetDisplayMode res=%p alloc=%x %ux%u fmt=%u -> 0x%x", res, m.hPrimaryAllocation, res->Surf[0].Width,
          res->Surf[0].Height, res->Format, hr);
    return hr;
}

/* ------------------------------------------------------------------ */
/* State                                                              */
/* ------------------------------------------------------------------ */

static HRESULT APIENTRY SetRenderState(HANDLE hDevice, CONST D3DDDIARG_RENDERSTATE *p)
{
    if ((UINT)p->State < V7_MAX_RS)
        DEV(hDevice)->RS[p->State] = p->Value;
    return S_OK;
}

static int sampler_index(UINT stage)
{
    if (stage < 16)
        return (int)stage;
    if (stage >= D3DVERTEXTEXTURESAMPLER0 && stage <= D3DVERTEXTEXTURESAMPLER3)
        return 16 + (int)(stage - D3DVERTEXTEXTURESAMPLER0);
    return -1;
}

static HRESULT APIENTRY SetTextureStageState(HANDLE hDevice, CONST D3DDDIARG_TEXTURESTAGESTATE *p)
{
    int s = sampler_index(p->Stage);
    if (s >= 0 && (UINT)p->State < 36)
        DEV(hDevice)->TSS[s][p->State] = p->Value;
    return S_OK;
}

static HRESULT APIENTRY SetTexture(HANDLE hDevice, UINT stage, HANDLE hTexture)
{
    int s = sampler_index(stage);
    if (s >= 0)
        DEV(hDevice)->Tex[s] = RES(hTexture);
    return S_OK;
}

static HRESULT APIENTRY SetPixelShader(HANDLE hDevice, HANDLE h)
{
    DEV(hDevice)->PS = (V7Shader *)h;
    return S_OK;
}

static HRESULT APIENTRY SetPixelShaderConst(HANDLE hDevice, CONST D3DDDIARG_SETPIXELSHADERCONST *p, CONST FLOAT *d)
{
    V7Device *dev = DEV(hDevice);
    for (UINT i = 0; i < p->Count && p->Register + i < 224; i++)
        memcpy(dev->PSC[p->Register + i], d + 4 * i, 16);
    return S_OK;
}

static HRESULT APIENTRY SetPixelShaderConstI(HANDLE hDevice, CONST D3DDDIARG_SETPIXELSHADERCONSTI *p, CONST INT *d)
{
    V7Device *dev = DEV(hDevice);
    for (UINT i = 0; i < p->Count && p->Register + i < 16; i++)
        memcpy(dev->PSI[p->Register + i], d + 4 * i, 16);
    return S_OK;
}

static HRESULT APIENTRY SetPixelShaderConstB(HANDLE hDevice, CONST D3DDDIARG_SETPIXELSHADERCONSTB *p, CONST BOOL *d)
{
    V7Device *dev = DEV(hDevice);
    for (UINT i = 0; i < p->Count && p->Register + i < 16; i++)
        dev->PSB[p->Register + i] = d[i];
    return S_OK;
}

static HRESULT APIENTRY SetVertexShaderConst(HANDLE hDevice, CONST D3DDDIARG_SETVERTEXSHADERCONST *p, CONST VOID *d)
{
    V7Device *dev = DEV(hDevice);
    const float *f = (const float *)d;
    for (UINT i = 0; i < p->Count && p->Register + i < 256; i++)
        memcpy(dev->VSC[p->Register + i], f + 4 * i, 16);
    return S_OK;
}

static HRESULT APIENTRY SetVertexShaderConstI(HANDLE hDevice, CONST D3DDDIARG_SETVERTEXSHADERCONSTI *p, CONST INT *d)
{
    V7Device *dev = DEV(hDevice);
    for (UINT i = 0; i < p->Count && p->Register + i < 16; i++)
        memcpy(dev->VSI[p->Register + i], d + 4 * i, 16);
    return S_OK;
}

static HRESULT APIENTRY SetVertexShaderConstB(HANDLE hDevice, CONST D3DDDIARG_SETVERTEXSHADERCONSTB *p, CONST BOOL *d)
{
    V7Device *dev = DEV(hDevice);
    for (UINT i = 0; i < p->Count && p->Register + i < 16; i++)
        dev->VSB[p->Register + i] = d[i];
    return S_OK;
}

static HRESULT APIENTRY SetStreamSource(HANDLE hDevice, CONST D3DDDIARG_SETSTREAMSOURCE *p)
{
    V7Device *dev = DEV(hDevice);
    if (p->Stream >= 16)
        return E_INVALIDARG;
    V7Stream *s = &dev->Streams[p->Stream];
    s->Res = RES(p->hVertexBuffer);
    s->UserMem = NULL;
    s->Offset = p->Offset;
    s->Stride = p->Stride;
    return S_OK;
}

static HRESULT APIENTRY SetStreamSourceUm(HANDLE hDevice, CONST D3DDDIARG_SETSTREAMSOURCEUM *p, CONST VOID *data)
{
    V7Device *dev = DEV(hDevice);
    if (p->Stream >= 16)
        return E_INVALIDARG;
    V7Stream *s = &dev->Streams[p->Stream];
    s->Res = NULL;
    s->UserMem = (const BYTE *)data;
    s->Offset = 0;
    s->Stride = p->Stride;
    return S_OK;
}

static HRESULT APIENTRY SetStreamSourceFreq(HANDLE hDevice, CONST D3DDDIARG_SETSTREAMSOURCEFREQ *p)
{
    if (p->Stream < 16)
        DEV(hDevice)->Streams[p->Stream].Freq = p->Divider;
    return S_OK;
}

static HRESULT APIENTRY SetIndices(HANDLE hDevice, CONST D3DDDIARG_SETINDICES *p)
{
    V7Device *dev = DEV(hDevice);
    dev->IndexRes = RES(p->hIndexBuffer);
    dev->IndexUser = NULL;
    dev->IndexStride = p->Stride;
    return S_OK;
}

static HRESULT APIENTRY SetIndicesUm(HANDLE hDevice, UINT size, CONST VOID *data)
{
    V7Device *dev = DEV(hDevice);
    dev->IndexRes = NULL;
    dev->IndexUser = (const BYTE *)data;
    dev->IndexStride = size;
    return S_OK;
}

static HRESULT APIENTRY SetViewport(HANDLE hDevice, CONST D3DDDIARG_VIEWPORTINFO *p)
{
    DEV(hDevice)->Viewport = *p;
    return S_OK;
}

static HRESULT APIENTRY SetZRange(HANDLE hDevice, CONST D3DDDIARG_ZRANGE *p)
{
    DEV(hDevice)->MinZ = p->MinZ;
    DEV(hDevice)->MaxZ = p->MaxZ;
    return S_OK;
}

static HRESULT APIENTRY SetScissorRect(HANDLE hDevice, CONST RECT *r)
{
    DEV(hDevice)->Scissor = *r;
    return S_OK;
}

static HRESULT APIENTRY SetRenderTarget(HANDLE hDevice, CONST D3DDDIARG_SETRENDERTARGET *p)
{
    V7Device *dev = DEV(hDevice);
    if (p->RenderTargetIndex >= 4)
        return E_INVALIDARG;
    dev->RT[p->RenderTargetIndex] = RES(p->hRenderTarget);
    dev->RTSub[p->RenderTargetIndex] = p->SubResourceIndex;
    return S_OK;
}

static HRESULT APIENTRY SetDepthStencil(HANDLE hDevice, CONST D3DDDIARG_SETDEPTHSTENCIL *p)
{
    DEV(hDevice)->DS = RES(p->hZBuffer);
    return S_OK;
}

static HRESULT APIENTRY SetTransform(HANDLE hDevice, CONST D3DDDIARG_SETTRANSFORM *p)
{
    if ((UINT)p->TransformType < 512)
        DEV(hDevice)->Xform[p->TransformType] = p->Matrix;
    return S_OK;
}

/* Lights and the material: the runtime lights in the shaders it makes for
 * the fixed-function stages, so they are only kept. */
static V7Light *light_slot(V7Device *dev, UINT index, BOOL create)
{
    V7Light *free = NULL;
    for (UINT i = 0; i < V7_MAX_LIGHTS; i++)
    {
        V7Light *l = &dev->Lights[i];
        if (l->Used && l->Index == index)
            return l;
        if (!l->Used && !free)
            free = l;
    }
    if (!create || !free)
        return NULL;
    memset(free, 0, sizeof(*free));
    free->Used = 1;
    free->Index = index;
    free->L.Type = D3DLIGHT_DIRECTIONAL;
    free->L.Diffuse.r = free->L.Diffuse.g = free->L.Diffuse.b = 1.0f;
    free->L.Direction.z = 1.0f;
    return free;
}

static HRESULT APIENTRY CreateLight(HANDLE hDevice, CONST D3DDDIARG_CREATELIGHT *p)
{
    light_slot(DEV(hDevice), p->Index, TRUE);
    return S_OK;
}

static HRESULT APIENTRY DestroyLight(HANDLE hDevice, CONST D3DDDIARG_DESTROYLIGHT *p)
{
    V7Light *l = light_slot(DEV(hDevice), p->Index, FALSE);
    if (l)
        l->Used = 0;
    return S_OK;
}

static HRESULT APIENTRY SetLight(HANDLE hDevice, CONST D3DDDIARG_SETLIGHT *p, CONST D3DDDI_LIGHT *data)
{
    V7Light *l = light_slot(DEV(hDevice), p->Index, TRUE);
    if (!l)
        return S_OK;
    if (p->DataType == D3DDDI_SETLIGHT_ENABLE)
        l->Enabled = 1;
    else if (p->DataType == D3DDDI_SETLIGHT_DISABLE)
        l->Enabled = 0;
    else if (p->DataType == D3DDDI_SETLIGHT_DATA && data)
        l->L = *data;
    return S_OK;
}

static HRESULT APIENTRY SetMaterial(HANDLE hDevice, CONST D3DDDIARG_SETMATERIAL *p)
{
    DEV(hDevice)->Material = *p;
    return S_OK;
}

static HRESULT APIENTRY MultiplyTransform(HANDLE hDevice, CONST D3DDDIARG_MULTIPLYTRANSFORM *p)
{
    if ((UINT)p->TransformType >= 512)
        return S_OK;
    D3DMATRIX *m = &DEV(hDevice)->Xform[p->TransformType], r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
        {
            float s = 0;
            for (int k = 0; k < 4; k++)
                s += m->m[i][k] * p->Matrix.m[k][j];
            r.m[i][j] = s;
        }
    *m = r;
    return S_OK;
}

static HRESULT APIENTRY SetClipPlane(HANDLE hDevice, CONST D3DDDIARG_SETCLIPPLANE *p)
{
    if (p->Index < 6)
        memcpy(DEV(hDevice)->ClipPlane[p->Index], p->Plane, 16);
    return S_OK;
}

/* ------------------------------------------------------------------ */
/* Shaders and declarations                                           */
/* ------------------------------------------------------------------ */

static HRESULT APIENTRY CreateVertexShaderDecl(HANDLE hDevice, D3DDDIARG_CREATEVERTEXSHADERDECL *p,
                                               CONST D3DDDIVERTEXELEMENT *el)
{
    (void)hDevice;
    V7Decl *d = (V7Decl *)v7_alloc(sizeof(V7Decl));
    if (!d)
        return E_OUTOFMEMORY;
    UINT n = p->NumVertexElements;
    if (n > 64)
        n = 64;
    for (UINT i = 0; i < n; i++)
    {
        if (el[i].Stream == 0xFF)
            break;
        d->Elem[d->Count++] = el[i];
        if (el[i].Usage == D3DDECLUSAGE_POSITIONT)
            d->HasPositionT = TRUE;
    }
    p->ShaderHandle = d;
    return S_OK;
}

static HRESULT APIENTRY SetVertexShaderDecl(HANDLE hDevice, HANDLE h)
{
    DEV(hDevice)->Decl = (V7Decl *)h;
    return S_OK;
}

static HRESULT APIENTRY DeleteVertexShaderDecl(HANDLE hDevice, HANDLE h)
{
    if (DEV(hDevice)->Decl == (V7Decl *)h)
        DEV(hDevice)->Decl = NULL;
    v7_free(h);
    return S_OK;
}

static HRESULT APIENTRY CreateVertexShaderFunc(HANDLE hDevice, D3DDDIARG_CREATEVERTEXSHADERFUNC *p, CONST UINT *code)
{
    V7Shader *s = v7_shader_parse(DEV(hDevice), code, p->Size, FALSE);
    if (!s)
        return E_FAIL;
    p->ShaderHandle = s;
    return S_OK;
}

static HRESULT APIENTRY SetVertexShaderFunc(HANDLE hDevice, HANDLE h)
{
    DEV(hDevice)->VS = (V7Shader *)h;
    return S_OK;
}

static HRESULT APIENTRY DeleteVertexShaderFunc(HANDLE hDevice, HANDLE h)
{
    if (DEV(hDevice)->VS == (V7Shader *)h)
        DEV(hDevice)->VS = NULL;
    v7_vg_forget_shader(DEV(hDevice), (V7Shader *)h);
    v7_shader_free((V7Shader *)h);
    return S_OK;
}

static HRESULT APIENTRY CreatePixelShader(HANDLE hDevice, D3DDDIARG_CREATEPIXELSHADER *p, CONST UINT *code)
{
    V7Shader *s = v7_shader_parse(DEV(hDevice), code, p->CodeSize, TRUE);
    if (!s)
        return E_FAIL;
    p->ShaderHandle = s;
    return S_OK;
}

static HRESULT APIENTRY DeletePixelShader(HANDLE hDevice, HANDLE h)
{
    if (DEV(hDevice)->PS == (V7Shader *)h)
        DEV(hDevice)->PS = NULL;
    v7_vg_forget_shader(DEV(hDevice), (V7Shader *)h);
    v7_shader_free((V7Shader *)h);
    return S_OK;
}

/* ------------------------------------------------------------------ */
/* Drawing                                                            */
/* ------------------------------------------------------------------ */

static HRESULT APIENTRY DrawPrimitive(HANDLE hDevice, CONST D3DDDIARG_DRAWPRIMITIVE *p, CONST UINT *flags)
{
    (void)flags;
    return v7_draw(DEV(hDevice), p->PrimitiveType, p->PrimitiveCount, 0, p->VStart, NULL, 0, 0, 0, 0);
}

static HRESULT APIENTRY DrawPrimitive2(HANDLE hDevice, CONST D3DDDIARG_DRAWPRIMITIVE2 *p)
{
    V7Device *dev = DEV(hDevice);
    V7Stream saved = dev->Streams[0];
    if (dev->Streams[0].UserMem)
        dev->Streams[0].UserMem += p->FirstVertexOffset;
    else
        dev->Streams[0].Offset += p->FirstVertexOffset;
    HRESULT hr = v7_draw(dev, p->PrimitiveType, p->PrimitiveCount, 0, 0, NULL, 0, 0, 0, 0);
    dev->Streams[0] = saved;
    return hr;
}

static HRESULT APIENTRY DrawIndexedPrimitive(HANDLE hDevice, CONST D3DDDIARG_DRAWINDEXEDPRIMITIVE *p)
{
    V7Device *dev = DEV(hDevice);
    const BYTE *ib = dev->IndexUser;
    if (!ib && dev->IndexRes)
        ib = v7_surf_ptr(dev, dev->IndexRes, 0);
    if (!ib)
        return S_OK;
    UINT stride = dev->IndexStride == 4 ? 4 : 2;
    return v7_draw(dev, p->PrimitiveType, p->PrimitiveCount, p->BaseVertexIndex, 0, ib, stride, p->StartIndex,
                   p->MinIndex, p->NumVertices);
}

static HRESULT APIENTRY DrawIndexedPrimitive2(HANDLE hDevice, CONST D3DDDIARG_DRAWINDEXEDPRIMITIVE2 *p, UINT indexSize,
                                              CONST VOID *indices, CONST UINT *flags)
{
    (void)flags;
    V7Device *dev = DEV(hDevice);
    V7Stream saved = dev->Streams[0];
    if (dev->Streams[0].UserMem)
        dev->Streams[0].UserMem += p->BaseVertexOffset;
    else
        dev->Streams[0].Offset += p->BaseVertexOffset;
    UINT stride = indexSize == 4 ? 4 : 2;
    HRESULT hr = v7_draw(dev, p->PrimitiveType, p->PrimitiveCount, 0, 0, (const BYTE *)indices + p->StartIndexOffset,
                         stride, 0, p->MinIndex, p->NumVertices);
    dev->Streams[0] = saved;
    return hr;
}

/* ------------------------------------------------------------------ */
/* Queries                                                            */
/* ------------------------------------------------------------------ */

static HRESULT APIENTRY CreateQuery(HANDLE hDevice, D3DDDIARG_CREATEQUERY *p)
{
    (void)hDevice;
    V7Query *q = (V7Query *)v7_alloc(sizeof(V7Query));
    if (!q)
        return E_OUTOFMEMORY;
    q->Type = p->QueryType;
    p->hQuery = q;
    return S_OK;
}

static HRESULT APIENTRY DestroyQuery(HANDLE hDevice, CONST HANDLE h)
{
    V7Device *dev = DEV(hDevice);
    if (dev->ActiveOcclusion == (V7Query *)h)
        dev->ActiveOcclusion = NULL;
    v7_free(h);
    return S_OK;
}

static HRESULT APIENTRY IssueQuery(HANDLE hDevice, CONST D3DDDIARG_ISSUEQUERY *p)
{
    V7Device *dev = DEV(hDevice);
    V7Query *q = (V7Query *)p->hQuery;
    if (q->Type == D3DDDIQUERYTYPE_OCCLUSION)
    {
        /* Draws on the host are counted there, those on the CPU here; the
         * result is the sum. */
        if (p->Flags.Begin)
        {
            dev->ActiveOcclusion = q;
            dev->OcclusionPixels = 0;
            v7_vg_query_begin(dev, q);
        }
        if (p->Flags.End)
        {
            q->Pixels = dev->OcclusionPixels;
            if (dev->ActiveOcclusion == q)
                dev->ActiveOcclusion = NULL;
            v7_vg_query_end(dev, q);
        }
    }
    else if (q->Type == D3DDDIQUERYTYPE_TIMESTAMP && p->Flags.End)
    {
        /* No timer queries on GLES hosts: the CPU's time at the point the
         * application issued it. */
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        q->Stamp = (UINT64)t.QuadPart;
    }
    return S_OK;
}

static HRESULT APIENTRY GetQueryData(HANDLE hDevice, CONST D3DDDIARG_GETQUERYDATA *p)
{
    V7Device *dev = DEV(hDevice);
    V7Query *q = (V7Query *)p->hQuery;
    switch (q->Type)
    {
        case D3DDDIQUERYTYPE_EVENT:
            if (p->pData)
                *(BOOL *)p->pData = TRUE;
            break;
        case D3DDDIQUERYTYPE_OCCLUSION:
        {
            UINT64 host = 0;
            /* not there yet: S_FALSE (the runtime turns
             * D3DERR_WASSTILLDRAWING into E_FAIL) */
            if (v7_vg_query_get(dev, q, &host) == S_FALSE)
                return S_FALSE;
            if (p->pData)
                *(UINT *)p->pData = q->Pixels + (UINT)host;
            break;
        }
        case D3DDDIQUERYTYPE_TIMESTAMP:
            if (p->pData)
                *(UINT64 *)p->pData = q->Stamp;
            break;
        case D3DDDIQUERYTYPE_TIMESTAMPDISJOINT:
            if (p->pData)
                *(BOOL *)p->pData = FALSE;
            break;
        case D3DDDIQUERYTYPE_TIMESTAMPFREQ:
            if (p->pData)
            {
                LARGE_INTEGER f;
                QueryPerformanceFrequency(&f);
                *(UINT64 *)p->pData = (UINT64)f.QuadPart;
            }
            break;
        case D3DDDIQUERYTYPE_VCACHE:
            if (p->pData)
            {
                /* D3DDEVINFO_VCACHE: optimize for a 16-entry vertex cache */
                DWORD *v = (DWORD *)p->pData;
                v[0] = MAKEFOURCC('C', 'A', 'C', 'H');
                v[1] = 1;
                v[2] = 16;
                v[3] = 7;
            }
            break;
        default:
            break;
    }
    return S_OK;
}

/* ------------------------------------------------------------------ */
/* Stubs                                                              */
/* ------------------------------------------------------------------ */

/* DDIs are __stdcall: on x86 the callee pops the arguments, so a stub must
 * take as many as the runtime passes (most take two; the others are set by
 * name in CreateDevice). */
static HRESULT APIENTRY StubOk(HANDLE h, const void *p)
{
    (void)h;
    (void)p;
    return S_OK;
}

static HRESULT APIENTRY StubOk3(HANDLE h, UINT_PTR a, const void *p)
{
    (void)h;
    (void)a;
    (void)p;
    return S_OK;
}

static HRESULT APIENTRY StubOk4(HANDLE h, UINT_PTR a, const void *p, const void *q)
{
    (void)h;
    (void)a;
    (void)p;
    (void)q;
    return S_OK;
}

static HRESULT APIENTRY StubNotImpl(HANDLE h, void *p)
{
    (void)h;
    (void)p;
    return E_NOTIMPL;
}

static HRESULT APIENTRY ValidateDevice(HANDLE hDevice, D3DDDIARG_VALIDATETEXTURESTAGESTATE *p)
{
    (void)hDevice;
    p->NumPasses = 1;
    return S_OK;
}

static HRESULT APIENTRY GetInfo(HANDLE hDevice, UINT id, VOID *data, UINT size)
{
    (void)hDevice;
    (void)id;
    if (data && size)
        memset(data, 0, size);
    return S_OK;
}

static HRESULT APIENTRY GetPitch(HANDLE hDevice, D3DDDIARG_GETPITCH *p)
{
    (void)hDevice;
    V7Resource *res = RES(p->hResource);
    p->Pitch = (res && p->SubResourceIndex < res->SurfCount) ? res->Surf[p->SubResourceIndex].Pitch : 0;
    return S_OK;
}

/* ------------------------------------------------------------------ */
/* Device                                                             */
/* ------------------------------------------------------------------ */

static void init_state(V7Device *dev)
{
    UINT *rs = dev->RS;
    rs[D3DRS_ZENABLE] = D3DZB_TRUE;
    rs[D3DRS_FILLMODE] = D3DFILL_SOLID;
    rs[D3DRS_SHADEMODE] = D3DSHADE_GOURAUD;
    rs[D3DRS_ZWRITEENABLE] = TRUE;
    rs[D3DRS_LASTPIXEL] = TRUE;
    rs[D3DRS_SRCBLEND] = D3DBLEND_ONE;
    rs[D3DRS_DESTBLEND] = D3DBLEND_ZERO;
    rs[D3DRS_CULLMODE] = D3DCULL_CCW;
    rs[D3DRS_ZFUNC] = D3DCMP_LESSEQUAL;
    rs[D3DRS_ALPHAFUNC] = D3DCMP_ALWAYS;
    rs[D3DRS_STENCILFAIL] = rs[D3DRS_STENCILZFAIL] = rs[D3DRS_STENCILPASS] = D3DSTENCILOP_KEEP;
    rs[D3DRS_CCW_STENCILFAIL] = rs[D3DRS_CCW_STENCILZFAIL] = rs[D3DRS_CCW_STENCILPASS] = D3DSTENCILOP_KEEP;
    rs[D3DRS_STENCILFUNC] = rs[D3DRS_CCW_STENCILFUNC] = D3DCMP_ALWAYS;
    rs[D3DRS_STENCILMASK] = rs[D3DRS_STENCILWRITEMASK] = 0xFFFFFFFF;
    rs[D3DRS_TEXTUREFACTOR] = 0xFFFFFFFF;
    rs[D3DRS_CLIPPING] = TRUE;
    rs[D3DRS_LIGHTING] = TRUE;
    rs[D3DRS_COLORVERTEX] = TRUE;
    rs[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1;
    rs[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
    rs[D3DRS_LOCALVIEWER] = TRUE;
    rs[D3DRS_POINTSIZE] = f2u(1.0f);
    rs[D3DRS_POINTSIZE_MIN] = f2u(1.0f);
    rs[D3DRS_POINTSIZE_MAX] = f2u(64.0f);
    rs[D3DRS_COLORWRITEENABLE] = rs[D3DRS_COLORWRITEENABLE1] = rs[D3DRS_COLORWRITEENABLE2] = rs[D3DRS_COLORWRITEENABLE3] = 0xF;
    rs[D3DRS_BLENDOP] = rs[D3DRS_BLENDOPALPHA] = D3DBLENDOP_ADD;
    rs[D3DRS_SRCBLENDALPHA] = D3DBLEND_ONE;
    rs[D3DRS_DESTBLENDALPHA] = D3DBLEND_ZERO;
    rs[D3DRS_BLENDFACTOR] = 0xFFFFFFFF;
    rs[D3DRS_MULTISAMPLEMASK] = 0xFFFFFFFF;
    for (int s = 0; s < V7_NUM_SAMPLERS; s++)
    {
        UINT *t = dev->TSS[s];
        t[D3DDDITSS_COLOROP] = s == 0 ? D3DTOP_MODULATE : D3DTOP_DISABLE;
        t[D3DDDITSS_ALPHAOP] = s == 0 ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE;
        t[D3DDDITSS_COLORARG1] = D3DTA_TEXTURE;
        t[D3DDDITSS_COLORARG2] = D3DTA_CURRENT;
        t[D3DDDITSS_ALPHAARG1] = D3DTA_TEXTURE;
        t[D3DDDITSS_ALPHAARG2] = D3DTA_CURRENT;
        t[D3DDDITSS_COLORARG0] = t[D3DDDITSS_ALPHAARG0] = D3DTA_CURRENT;
        t[D3DDDITSS_RESULTARG] = D3DTA_CURRENT;
        t[D3DDDITSS_TEXCOORDINDEX] = (UINT)(s & 7);
        t[D3DDDITSS_ADDRESSU] = t[D3DDDITSS_ADDRESSV] = t[D3DDDITSS_ADDRESSW] = D3DTADDRESS_WRAP;
        t[D3DDDITSS_MAGFILTER] = t[D3DDDITSS_MINFILTER] = D3DTEXF_POINT;
        t[D3DDDITSS_MIPFILTER] = D3DTEXF_NONE;
        t[D3DDDITSS_MAXANISOTROPY] = 1;
    }
    for (int i = 0; i < 512; i++)
    {
        D3DMATRIX *m = &dev->Xform[i];
        memset(m, 0, sizeof(*m));
        m->_11 = m->_22 = m->_33 = m->_44 = 1.0f;
    }
    dev->MinZ = 0.0f;
    dev->MaxZ = 1.0f;
}

static HRESULT APIENTRY DestroyDevice(HANDLE hDevice)
{
    V7Device *dev = DEV(hDevice);
    V7DBG(dev, "DestroyDevice %p (frames %u draws %u)", dev, dev->FrameNo, dev->DrawCount);
    v7_ffp_destroy(dev);
    v7_vg_destroy(dev);
    v7_unmap_all(dev);
    if (dev->hContext)
    {
        D3DDDICB_DESTROYCONTEXT dc;
        dc.hContext = dev->hContext;
        dev->cb.pfnDestroyContextCb(dev->hRTDevice, &dc);
    }
    v7_free(dev->VtxScratch);
    v7_free(dev->DrawCtx);
    v7_free(dev);
    return S_OK;
}

#define STUB(f) ((void *)(f))

static HRESULT APIENTRY CreateDevice(HANDLE hAdapter, D3DDDIARG_CREATEDEVICE *p)
{
    V7Adapter *ad = (V7Adapter *)hAdapter;
    V7Device *dev = (V7Device *)v7_alloc(sizeof(V7Device));
    if (!dev)
        return E_OUTOFMEMORY;
    dev->Adapter = ad;
    dev->hRTDevice = p->hDevice;
    dev->cb = *p->pCallbacks;
    V7DBG(NULL, "CreateDevice enter interface=%u version=%x flags=%x", p->Interface, p->Version, p->Flags.Value);
    init_state(dev);

    D3DDDICB_CREATECONTEXT cc;
    memset(&cc, 0, sizeof(cc));
    HRESULT hr = dev->cb.pfnCreateContextCb(dev->hRTDevice, &cc);
    V7DBG(NULL, "CreateContextCb -> 0x%x ctx=%p cmdbuf=%u", hr, cc.hContext, cc.CommandBufferSize);
    if (FAILED(hr))
    {
        v7_free(dev);
        return hr;
    }
    dev->hContext = cc.hContext;
    dev->CmdBuf = cc.pCommandBuffer;
    dev->CmdBufSize = cc.CommandBufferSize;
    dev->AllocList = cc.pAllocationList;
    dev->AllocListSize = cc.AllocationListSize;
    dev->PatchList = cc.pPatchLocationList;
    dev->PatchListSize = cc.PatchLocationListSize;
    v7_vg_init(dev);

    D3DDDI_DEVICEFUNCS *f = p->pDeviceFuncs;
    void **all = (void **)f;
    for (UINT i = 0; i < sizeof(*f) / sizeof(void *); i++)
        all[i] = STUB(StubOk);
    /* the unimplemented DDIs with more than two arguments */
    f->pfnUpdatePalette = STUB(StubOk3);
    f->pfnSetLight = SetLight;
    f->pfnCreateLight = CreateLight;
    f->pfnDestroyLight = DestroyLight;
    f->pfnSetMaterial = SetMaterial;
    f->pfnDrawRectPatch = STUB(StubOk4);
    f->pfnDrawTriPatch = STUB(StubOk4);
    f->pfnGetInfo = STUB(StubOk4);

    f->pfnSetRenderState = SetRenderState;
    f->pfnValidateDevice = ValidateDevice;
    f->pfnSetTextureStageState = SetTextureStageState;
    f->pfnSetTexture = SetTexture;
    f->pfnSetPixelShader = SetPixelShader;
    f->pfnSetPixelShaderConst = SetPixelShaderConst;
    f->pfnSetStreamSourceUm = SetStreamSourceUm;
    f->pfnSetIndices = SetIndices;
    f->pfnSetIndicesUm = SetIndicesUm;
    f->pfnDrawPrimitive = DrawPrimitive;
    f->pfnDrawIndexedPrimitive = DrawIndexedPrimitive;
    f->pfnDrawPrimitive2 = DrawPrimitive2;
    f->pfnDrawIndexedPrimitive2 = DrawIndexedPrimitive2;
    f->pfnVolBlt = VolBlt;
    f->pfnBufBlt = BufBlt;
    f->pfnTexBlt = TexBlt;
    f->pfnClear = Clear;
    f->pfnSetVertexShaderConst = SetVertexShaderConst;
    f->pfnMultiplyTransform = MultiplyTransform;
    f->pfnSetTransform = SetTransform;
    f->pfnSetViewport = SetViewport;
    f->pfnSetZRange = SetZRange;
    f->pfnSetClipPlane = SetClipPlane;
    f->pfnGetInfo = GetInfo;
    f->pfnLock = Lock;
    f->pfnUnlock = Unlock;
    f->pfnCreateResource = CreateResource;
    f->pfnDestroyResource = DestroyResource;
    f->pfnSetDisplayMode = SetDisplayMode;
    f->pfnPresent = Present;
    f->pfnFlush = Flush;
    f->pfnCreateVertexShaderFunc = CreateVertexShaderFunc;
    f->pfnDeleteVertexShaderFunc = DeleteVertexShaderFunc;
    f->pfnSetVertexShaderFunc = SetVertexShaderFunc;
    f->pfnCreateVertexShaderDecl = CreateVertexShaderDecl;
    f->pfnDeleteVertexShaderDecl = DeleteVertexShaderDecl;
    f->pfnSetVertexShaderDecl = SetVertexShaderDecl;
    f->pfnSetVertexShaderConstI = SetVertexShaderConstI;
    f->pfnSetVertexShaderConstB = SetVertexShaderConstB;
    f->pfnSetScissorRect = SetScissorRect;
    f->pfnSetStreamSource = SetStreamSource;
    f->pfnSetStreamSourceFreq = SetStreamSourceFreq;
    f->pfnBlt = Blt;
    f->pfnColorFill = ColorFill;
    f->pfnDepthFill = DepthFill;
    f->pfnCreateQuery = CreateQuery;
    f->pfnDestroyQuery = DestroyQuery;
    f->pfnIssueQuery = IssueQuery;
    f->pfnGetQueryData = GetQueryData;
    f->pfnSetRenderTarget = SetRenderTarget;
    f->pfnSetDepthStencil = SetDepthStencil;
    f->pfnGenerateMipSubLevels = GenerateMipSubLevels;
    f->pfnSetPixelShaderConstI = SetPixelShaderConstI;
    f->pfnSetPixelShaderConstB = SetPixelShaderConstB;
    f->pfnCreatePixelShader = CreatePixelShader;
    f->pfnDeletePixelShader = DeletePixelShader;
    f->pfnDestroyDevice = DestroyDevice;
    f->pfnOpenResource = OpenResource;
    f->pfnLockAsync = LockAsync;
    f->pfnUnlockAsync = UnlockAsync;
    f->pfnRename = Rename;
    f->pfnGetPitch = GetPitch;

    /* the DXVA2 video processor (v7um_video.c); no decoding, overlays or
     * content protection */
    f->pfnCreateDecodeDevice = STUB(StubNotImpl);
    v7_video_funcs(f);
    f->pfnCreateExtensionDevice = STUB(StubNotImpl);
    f->pfnCreateOverlay = STUB(StubNotImpl);
    f->pfnGetCaptureAllocationHandle = STUB(StubNotImpl);
    f->pfnCaptureToSysMem = STUB(StubNotImpl);
    f->pfnCreateVideoProcessor = STUB(StubNotImpl);
    f->pfnCreateAuthenticatedChannel = STUB(StubNotImpl);
    f->pfnCreateCryptoSession = STUB(StubNotImpl);

    p->hDevice = dev;
    V7DBG(dev, "CreateDevice %p interface=%u version=%x flags=%x", dev, p->Interface, p->Version, p->Flags.Value);
    return S_OK;
}

/* ------------------------------------------------------------------ */
/* Adapter                                                            */
/* ------------------------------------------------------------------ */

static void mod_of(ULONG_PTR a, char *name, int size, ULONG_PTR *base)
{
    HMODULE mod = NULL;
    name[0] = 0;
    *base = 0;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &mod);
    if (!mod)
        return;
    char full[260];
    DWORD n = GetModuleFileNameA(mod, full, sizeof(full));
    DWORD st = n;
    while (st > 0 && full[st - 1] != '\\')
        st--;
    int k = 0;
    while (st < n && k < size - 1)
        name[k++] = full[st++];
    name[k] = 0;
    *base = (ULONG_PTR)mod;
}

static void journal_line(const char *t)
{
    char buf[100];
    int n = 0;
    while (t && *t)
    {
        n = 0;
        while (*t && n < 96)
            buf[n++] = *t++;
        buf[n] = 0;
        for (int i = 0; i < n; i++)
            if (buf[i] == '%' || buf[i] == '\n' || buf[i] == '\r')
                buf[i] = ' ';
        v7_log(NULL, " J: %s", buf);
    }
}

static LONG CALLBACK veh(EXCEPTION_POINTERS *ep)
{
    static volatile LONG count;
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    DWORD code = er->ExceptionCode;
    if (code == 0x406D1388 || code == DBG_PRINTEXCEPTION_C || code == 0x4001000A)
        return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedIncrement(&count) > 40)
        return EXCEPTION_CONTINUE_SEARCH;
    char name[64];
    ULONG_PTR base;
    ULONG_PTR a = (ULONG_PTR)er->ExceptionAddress;
    mod_of(a, name, sizeof(name), &base);
    v7_log(NULL, "EXCEPTION 0x%x at %s+0x%x", code, name, (UINT)(a - base));
    if (code == 0xE06D7363 && er->NumberParameters >= 4)
    {
        /* MSVC C++ throw: [1] object, [2] ThrowInfo (RVAs from [3]) */
        ULONG_PTR obj = er->ExceptionInformation[1], ti = er->ExceptionInformation[2], ib = er->ExceptionInformation[3];
        const char *tname = "?";
        if (ti && ib)
        {
            int cta = ((const int *)ti)[3];
            if (cta)
            {
                const int *arr = (const int *)(ib + (UINT)cta);
                if (arr[0] > 0)
                {
                    const int *ct = (const int *)(ib + (UINT)arr[1]);
                    tname = (const char *)(ib + (UINT)ct[1] + 16);
                }
            }
        }
        v7_log(NULL, "  C++ type %s hresult 0x%x", tname, obj ? ((const UINT *)obj)[2] : 0);
        static LONG journals;
        HMODULE l9 = GetModuleHandleA("d3d10level9.dll");
        if (l9 && InterlockedIncrement(&journals) <= 2)
        {
            typedef void(WINAPI * PFN_DUMP)(void(__cdecl *)(const char *));
            PFN_DUMP dump = (PFN_DUMP)GetProcAddress(l9, "D3D10Level9DumpJournal");
            if (dump)
                dump(journal_line);
        }
    }
    /* candidate return addresses: stack values inside a few modules' images */
    {
        static const char *mods[] = {"dwmcore.dll", "d3d9.dll", "dxgi.dll", "dwm.exe", "uxsms.dll", "d3d10_1core.dll", "d3d10level9.dll"};
        char line[460];
        int k = 0;
#ifdef _WIN64
        const ULONG_PTR *sp = (const ULONG_PTR *)ep->ContextRecord->Rsp;
        const ULONG_PTR *top = (const ULONG_PTR *)__readgsqword(0x08); /* TEB StackBase */
#else
        const ULONG_PTR *sp = (const ULONG_PTR *)ep->ContextRecord->Esp;
        const ULONG_PTR *top = (const ULONG_PTR *)__readfsdword(0x04); /* TEB StackBase */
#endif
        for (int i = 0; i < 1024 && k < 400 && sp + i < top; i++)
        {
            ULONG_PTR v = sp[i];
            if (v < 0x10000)
                continue;
            char mn[64];
            ULONG_PTR b;
            mod_of(v, mn, sizeof(mn), &b);
            if (!b)
                continue;
            for (int m = 0; m < 7; m++)
            {
                const char *x = mods[m], *y = mn;
                while (*x && (*x | 32) == (*y | 32))
                {
                    x++;
                    y++;
                }
                if (!*x && !*y)
                {
                    k += v7_vsnprintf_buf(line + k, (int)sizeof(line) - k, " %c:%x", '0' + m, (UINT)(v - b));
                    if (k > 90)
                    {
                        line[k] = 0;
                        v7_log(NULL, " stk%s", line);
                        k = 0;
                    }
                    break;
                }
            }
        }
        line[k] = 0;
        v7_log(NULL, " stk%s (0 dwmcore 1 d3d9 2 dxgi 3 dwm 4 uxsms 5 d3d10_1core 6 d3d10level9)", line);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static PVOID g_veh;
static volatile LONG g_adapters;

static HRESULT APIENTRY CloseAdapter(HANDLE hAdapter)
{
    v7_free(hAdapter);
    /* The runtime may unload the DLL after this: never leave the handler
     * pointing into an unmapped image. */
    if (InterlockedDecrement(&g_adapters) == 0)
    {
        PVOID h = InterlockedExchangePointer(&g_veh, NULL);
        if (h)
            RemoveVectoredExceptionHandler(h);
    }
    return S_OK;
}

__declspec(dllexport) HRESULT APIENTRY OpenAdapter(D3DDDIARG_OPENADAPTER *p)
{
    V7Adapter *ad = (V7Adapter *)v7_alloc(sizeof(V7Adapter));
    if (!ad)
        return E_OUTOFMEMORY;
    ad->hRTAdapter = p->hAdapter;
    ad->cb = *p->pAdapterCallbacks;
    ad->RuntimeVersion = p->Version;
    p->hAdapter = ad;
    p->pAdapterFuncs->pfnGetCaps = GetCaps;
    p->pAdapterFuncs->pfnCreateDevice = CreateDevice;
    p->pAdapterFuncs->pfnCloseAdapter = CloseAdapter;
    p->DriverVersion = D3D_UMD_INTERFACE_VERSION_WIN7;
    if (p->Interface < 9)
        p->DriverVersion = D3D_UMD_INTERFACE_VERSION_VISTA;
#if V7_DEBUG
    /* Debug builds: log exceptions in the client process (D3D runtime
     * failures surface as C++ throws). */
    if (InterlockedIncrement(&g_adapters) == 1 && !g_veh)
        g_veh = AddVectoredExceptionHandler(1, veh);
#else
    InterlockedIncrement(&g_adapters);
#endif
    {
        char exe[64];
        ULONG_PTR b;
        mod_of((ULONG_PTR)GetModuleHandleA(NULL), exe, sizeof(exe), &b);
        V7DBG(NULL, "OpenAdapter %s interface=%u version=%x", exe, p->Interface, p->Version);
    }
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    (void)h;
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(h);
    if (reason == DLL_PROCESS_DETACH && g_veh)
    {
        RemoveVectoredExceptionHandler(g_veh);
        g_veh = NULL;
    }
    return TRUE;
}

/* V7_STATS: one line per 64 presents. Times are milliseconds per frame. */
void v7_stats_present(V7Device *dev, LONGLONG presentTicks)
{
    LARGE_INTEGER f;
    LONGLONG now = v7_now();
    dev->StatPresent += presentTicks;
    if (!dev->StatStart)
    {
        dev->StatStart = now;
        dev->StatDraw = dev->StatOther = dev->StatPresent = 0;
        dev->StatFrames = dev->StatDraws = dev->StatQuads = 0;
        return;
    }
    if (++dev->StatFrames < 64)
        return;
    QueryPerformanceFrequency(&f);
    LONGLONG us = f.QuadPart / 1000000 ? f.QuadPart / 1000000 : 1;
    UINT n = dev->StatFrames;
    UINT wall = (UINT)((now - dev->StatStart) / us / n), draw = (UINT)(dev->StatDraw / us / n),
         other = (UINT)(dev->StatOther / us / n), pres = (UINT)(dev->StatPresent / us / n);
    v7_log(dev, "stats: %u frames, %u fps x10; per frame: wall %u us, draw %u us, clear/blt %u us, present %u us, "
                "%u draws, %u quads",
           n, wall ? 10000000 / wall : 0, wall, draw, other, pres,
           dev->StatDraws / n, dev->StatQuads / n);
    if (dev->Vg)
    {
        struct V7VgStats { UINT Gpu, Cpu, Flushes, Readbacks; } vs;
        v7_vg_stats(dev, &vs.Gpu, &vs.Cpu, &vs.Flushes, &vs.Readbacks);
        v7_log(dev, "host rendering: %u GPU draws, %u CPU draws, %u submissions, %u read-backs (%u frames)", vs.Gpu,
               vs.Cpu, vs.Flushes, vs.Readbacks, n);
    }
    dev->StatStart = now;
    dev->StatDraw = dev->StatOther = dev->StatPresent = 0;
    dev->StatFrames = dev->StatDraws = dev->StatQuads = 0;
}
