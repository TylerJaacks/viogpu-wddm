/*
 * viogpu7um: the Direct3D 9 user-mode driver for viogpu7 (Windows 7, WDDM 1.1).
 *
 * The virtio GPU runs in 2D mode under viogpu7, so this driver renders in
 * software: vertex and pixel shaders (shader models 1-3, fixed function as a
 * fallback) are interpreted on the CPU, triangles are rasterized in 2x2 quads,
 * and every resource is ordinary memory. Resources the kernel must see --
 * render targets that get presented, the primary, anything shared between
 * processes such as DWM's redirection surfaces -- are WDDM allocations that
 * the driver locks for CPU access; the kernel driver copies presented frames
 * to the scanout surface.
 *
 * That is enough for the Desktop Window Manager: Windows 7's DWM draws through
 * Direct3D 10.1 on feature level 9, which runs on this D3D9 driver.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#define D3D_UMD_INTERFACE_VERSION D3D_UMD_INTERFACE_VERSION_WIN7
#define DXGKDDI_INTERFACE_VERSION 0x2005

#include <windows.h>
#include <d3d9types.h>
#include <d3d9caps.h>
#include <d3dumddi.h>
#include <d3dhal.h>

/* --------------------------------------------------------------------- */
/* KMD contract (viogpu7_wddm.h)                                          */
/* --------------------------------------------------------------------- */

#include "../viogpu7_virgl.h" /* V7_ALLOC_INFO and the submission format */

/* Resource-level private data, so another process can open a shared
 * resource with the same layout. */
typedef struct _V7_RES_INFO
{
    UINT32 Magic; /* 'R7GV' */
    D3DDDIFORMAT Format;
    UINT32 Flags; /* D3DDDI_RESOURCEFLAGS */
    UINT32 SurfCount;
    UINT32 MipLevels;
    UINT32 Width, Height, Depth;
} V7_RES_INFO;
#define V7_RES_MAGIC 'R7GV'

/* --------------------------------------------------------------------- */
/* No C runtime                                                           */
/* --------------------------------------------------------------------- */

void *v7_alloc(SIZE_T size); /* zeroed */
void v7_free(void *p);
void *__cdecl memset(void *d, int c, size_t n);
void *__cdecl memcpy(void *d, const void *s, size_t n);
void *__cdecl memmove(void *d, const void *s, size_t n);
int __cdecl memcmp(const void *a, const void *b, size_t n);

float v7_floor(float x);
float v7_sqrt(float x);
float v7_exp2(float x);
float v7_log2(float x);
float v7_pow(float x, float y);
float v7_sin(float x);
float v7_cos(float x);
float v7_frac(float x);
static __forceinline float v7_abs(float x) { return x < 0 ? -x : x; }
static __forceinline float v7_min(float a, float b) { return a < b ? a : b; }
static __forceinline float v7_max(float a, float b) { return a > b ? a : b; }
static __forceinline float v7_sat(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }
static __forceinline int v7_imin(int a, int b) { return a < b ? a : b; }
static __forceinline int v7_imax(int a, int b) { return a > b ? a : b; }
static __forceinline int v7_iround(float x) { return (int)(x >= 0 ? x + 0.5f : x - 0.5f); }
float v7_half_to_float(USHORT h);
USHORT v7_float_to_half(float f);

/* --------------------------------------------------------------------- */
/* Logging (through the KMD's debug port escape)                          */
/* --------------------------------------------------------------------- */

struct V7Device;
extern int g_v7LogLevel;
void v7_log(struct V7Device *dev, const char *fmt, ...);
/* V7LOG: failures, always on (rare). V7DBG: tracing, debug builds only. */
#ifndef V7_DEBUG
#define V7_DEBUG 0
#endif
#define V7LOG(dev, ...) do { if (g_v7LogLevel) v7_log(dev, __VA_ARGS__); } while (0)
#define V7DBG(dev, ...) do { if (V7_DEBUG) v7_log(dev, __VA_ARGS__); } while (0)
int v7_vsnprintf(char *buf, int size, const char *fmt, va_list ap);
int v7_vsnprintf_buf(char *buf, int size, const char *fmt, ...);

/* --------------------------------------------------------------------- */
/* Formats                                                                */
/* --------------------------------------------------------------------- */

typedef struct V7FormatInfo
{
    D3DDDIFORMAT Format;
    UINT Bpp;    /* bytes per pixel, or per 4x4 block when Block */
    BOOL Block;  /* DXTn */
    BOOL Depth;  /* depth/stencil */
    UINT Ops;    /* FORMATOP_* */
} V7FormatInfo;

const V7FormatInfo *v7_format(D3DDDIFORMAT f);
const V7FormatInfo *v7_format_table(UINT *count);
UINT v7_pitch(D3DDDIFORMAT f, UINT width);
UINT v7_rows(D3DDDIFORMAT f, UINT height); /* rows of pixels or blocks */
/* Texel load as RGBA floats (alpha 1 where the format has none). */
void v7_load_texel(D3DDDIFORMAT f, const BYTE *row, int x, float out[4]);
void v7_store_pixel(D3DDDIFORMAT f, BYTE *row, int x, const float in[4]);
void v7_decode_block(D3DDDIFORMAT f, const BYTE *blk, UINT out[16]); /* ARGB */

/* --------------------------------------------------------------------- */
/* Objects                                                                */
/* --------------------------------------------------------------------- */

typedef struct V7Adapter
{
    HANDLE hRTAdapter;
    D3DDDI_ADAPTERCALLBACKS cb;
    UINT RuntimeVersion;
} V7Adapter;

typedef struct V7Surf
{
    UINT Width, Height, Depth;
    UINT Pitch, SlicePitch;
    SIZE_T Offset; /* into V7Resource::Mem when heap-backed */
    SIZE_T Size;
    BYTE *UserMem; /* caller-provided system memory, if any */
    D3DKMT_HANDLE hAlloc; /* allocation-backed surfaces */
    BYTE *Mapped;         /* while locked */
    UINT AppLocks;        /* runtime Lock() count */

    /* Host rendering (v7um_vg.c) */
    UINT VgSurf, VgView, VgViewSrgb, VgSurfSrgb; /* virgl objects over it */
    BYTE VgHost;  /* the GPU drew it since the last read-back */
    BYTE VgGuest; /* the CPU touched it since the last upload */
} V7Surf;

typedef struct V7Resource
{
    struct V7Resource *NextMapped; /* device's list of locked allocations */
    BOOL OnMappedList;
    HANDLE hRTResource;
    D3DDDIFORMAT Format;
    D3DDDI_POOL Pool;
    D3DDDI_RESOURCEFLAGS Flags;
    UINT SurfCount;
    UINT MipLevels; /* per face */
    UINT Faces;
    BOOL Allocated; /* surfaces are WDDM allocations */
    BOOL Opened;    /* from OpenResource */
    BYTE *Mem;      /* heap storage */
    V7Surf *Surf;
    D3DKMT_HANDLE hKMResource;
    UINT ResType; /* 0 surface/tex, 1 cube, 2 volume, 3 buffer */
} V7Resource;

typedef struct V7Decl
{
    UINT Count;
    D3DDDIVERTEXELEMENT Elem[64];
    BOOL HasPositionT;
} V7Decl;

/* --------------------------- shaders -------------------------------- */

enum
{
    V7R_TEMP = 0, V7R_INPUT = 1, V7R_CONST = 2, V7R_ADDR = 3, /* also ps TEXTURE */
    V7R_RASTOUT = 4, V7R_ATTROUT = 5, V7R_OUTPUT = 6, /* TEXCRDOUT */
    V7R_CONSTINT = 7, V7R_COLOROUT = 8, V7R_DEPTHOUT = 9, V7R_SAMPLER = 10,
    V7R_CONST2 = 11, V7R_CONST3 = 12, V7R_CONST4 = 13, V7R_CONSTBOOL = 14,
    V7R_LOOP = 15, V7R_TEMPF16 = 16, V7R_MISC = 17, V7R_LABEL = 18, V7R_PRED = 19,
};

typedef struct V7Src
{
    BYTE Type;
    BYTE Mod;
    BYTE Swz[4];
    USHORT Num;
    BYTE Rel;       /* relative addressing */
    BYTE RelType;   /* V7R_ADDR or V7R_LOOP */
    BYTE RelComp;
} V7Src;

typedef struct V7Dst
{
    BYTE Type;
    BYTE Mask; /* bit per component */
    BYTE Sat;
    signed char Shift;
    USHORT Num;
    BYTE Rel;
    BYTE RelComp;
} V7Dst;

typedef struct V7Inst
{
    USHORT Op;
    BYTE Ctl;     /* comparison / texld control */
    BYTE NSrc;
    BYTE HasDst;
    BYTE Pred;    /* predicated */
    BYTE PredNot;
    BYTE PredSwz[4];
    V7Dst Dst;
    V7Src Src[4];
    int Jump;     /* matching instruction for control flow */
} V7Inst;

/* What a shader input or output register means. */
typedef struct V7Semantic
{
    BYTE Usage; /* D3DDECLUSAGE */
    BYTE Index;
    BYTE Valid;
} V7Semantic;

#define V7_MAX_VARY 12 /* varyings between the stages */

/* How v7_shader_tgsi laid out a shader's registers (v7um_shader.c). */
typedef struct V7TgsiLayout
{
    const char *Why; /* why the translation failed */
    int Length;
    UINT NumConst;    /* float constants read (c0..NumConst-1) */
    UINT FixupConst;  /* vs: CONST[] index of the half-pixel fixup */
    UINT SamplerMask; /* samplers used */
    UINT VsSamplerMask; /* vs: vertex texture samplers used (D3D's 257..260) */
    UINT ConstTotal;  /* CONST[] slots to upload, fixup and int/bool included */
    UINT IntConst, BoolConst; /* CONST[] index of i0 and b0, when used */
    BOOL UsesIntBool;
    UINT NumIn;       /* vs: inputs, in IN[] order */
    V7Semantic InSem[16];
    BYTE InMap[16];   /* vN -> IN index */
    BYTE TexIn[8];    /* ps 2: tN -> IN index */
    BYTE PosIn, FaceIn;
    BYTE OutMap[16];  /* vs 3: oN -> OUT index */
    BYTE ColorOut[2], TexOut[8], FogOut, PsizeOut, PosOut, DepthOut;
} V7TgsiLayout;

typedef struct V7Shader
{
    BOOL Pixel;
    UINT Major, Minor;
    V7Inst *Code;
    UINT NumInst;
    /* def/defi/defb */
    UINT NumDef;
    struct { USHORT Type; USHORT Num; float F[4]; int I[4]; } *Defs;
    V7Semantic In[16];  /* inputs: vN (vs: vertex element; ps3: varying) */
    V7Semantic Out[16]; /* vs3 outputs oN */
    BYTE SamplerType[20]; /* D3DSAMPLER_TEXTURE_TYPE >> 27 */
    UINT TempCount;
    BOOL WritesDepth;
    BOOL UsesTexkill;
    BOOL UsesDeriv;
    UINT Labels[16];

    /* Host rendering: the TGSI translation, made on first use */
    BYTE VgTried, VgOK;
    UINT VgHandle;
    V7TgsiLayout VgLay;
} V7Shader;

BOOL v7_shader_tgsi(const V7Shader *sh, char *out, int cap, V7TgsiLayout *lay);

/* -------------------------- device ----------------------------------- */

#define V7_NUM_SAMPLERS 20 /* 16 pixel, 4 vertex (257..260) */
#define V7_MAX_RS 256

typedef struct V7Stream
{
    V7Resource *Res;
    const BYTE *UserMem;
    UINT Offset;
    UINT Stride;
    UINT Freq;
} V7Stream;

typedef struct V7Query
{
    D3DDDIQUERYTYPE Type;
    UINT Pixels;      /* occlusion: samples the CPU renderer drew */
    UINT Slot;        /* occlusion on the host: the kernel query slot */
    BYTE Gpu;         /* ... issued there */
    BYTE Waited;      /* ... and a waiting GET_QUERY_RESULT sent */
    UINT64 Stamp;     /* timestamp: the performance counter at Issue */
} V7Query;

/* A D3D light (pfnCreateLight / pfnSetLight), by the runtime's index. */
#define V7_MAX_LIGHTS 32
typedef struct V7Light
{
    UINT Index;
    BYTE Used, Enabled;
    D3DDDI_LIGHT L;
} V7Light;

typedef struct V7Device
{
    V7Adapter *Adapter;
    HANDLE hRTDevice;
    D3DDDI_DEVICECALLBACKS cb;
    HANDLE hContext;
    D3DDDI_ALLOCATIONLIST *AllocList;
    UINT AllocListSize;
    D3DDDI_PATCHLOCATIONLIST *PatchList;
    UINT PatchListSize;
    void *CmdBuf;
    UINT CmdBufSize;

    V7Resource *MappedList;

    UINT RS[V7_MAX_RS];
    UINT TSS[V7_NUM_SAMPLERS][36];
    V7Resource *Tex[V7_NUM_SAMPLERS];

    V7Stream Streams[16];
    V7Resource *IndexRes;
    const BYTE *IndexUser;
    UINT IndexStride;

    V7Decl *Decl;
    V7Shader *VS;
    V7Shader *PS;
    float VSC[256][4];
    int VSI[16][4];
    BOOL VSB[16];
    float PSC[224][4];
    int PSI[16][4];
    BOOL PSB[16];

    V7Resource *RT[4];
    UINT RTSub[4];
    V7Resource *DS;

    D3DDDIARG_VIEWPORTINFO Viewport;
    float MinZ, MaxZ;
    RECT Scissor;

    D3DMATRIX Xform[512];
    float ClipPlane[6][4];
    V7Light Lights[V7_MAX_LIGHTS];
    D3DDDIARG_SETMATERIAL Material;

    V7Query *ActiveOcclusion;
    UINT OcclusionPixels;

    /* scratch for vertex processing */
    BYTE *VtxScratch;
    SIZE_T VtxScratchSize;
    void *DrawCtx; /* v7um_draw.c's per-device state */

    UINT FrameNo;
    UINT DrawCount;

    struct V7Vg *Vg; /* host rendering state (v7um_vg.c), NULL without virgl */
    void *Ffp;       /* fixed-function shaders made for it (v7um_ffp.c) */
    UINT TraceCount; /* V7_STATS: the first calls of each device are logged */

    /* V7_STATS: where a frame's time goes, logged every 64 presents */
    LONGLONG StatStart, StatDraw, StatOther, StatPresent;
    UINT StatFrames, StatDraws, StatQuads;
} V7Device;

#ifndef V7_STATS
#define V7_STATS 0
#endif
#ifndef V7_TRACE /* call traces, translated shaders, stream dumps */
#define V7_TRACE 0
#endif
static __inline LONGLONG v7_now(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
void v7_stats_present(V7Device *dev, LONGLONG presentTicks);
/* V7_TRACE: log one of the device's first 150 calls */
#define V7TRACE(dev, ...)                                                                                              \
    do                                                                                                                 \
    {                                                                                                                  \
        if (V7_TRACE && (dev)->TraceCount < 150)                                                                       \
        {                                                                                                              \
            (dev)->TraceCount++;                                                                                       \
            v7_log(dev, __VA_ARGS__);                                                                                  \
        }                                                                                                              \
    } while (0)

/* Host rendering through virgl (v7um_vg.c). The draw/clear/blt entry
 * points return S_FALSE when they cannot run on the host: the caller then
 * uses the CPU renderer, which reads the surfaces through v7_surf_ptr. */
void v7_vg_init(V7Device *dev);
void v7_vg_destroy(V7Device *dev);
HRESULT v7_vg_flush(V7Device *dev);
HRESULT v7_vg_draw(V7Device *dev, D3DPRIMITIVETYPE type, UINT primCount, INT baseVertex, UINT firstVertex,
                   const void *indices, UINT indexStride, UINT startIndex, UINT minIndex, UINT numVertices);
HRESULT v7_vg_clear(V7Device *dev, UINT flags, const float color[4], float z, UINT stencil, UINT nrects,
                    const RECT *rects);
HRESULT v7_vg_blt(V7Device *dev, V7Resource *src, UINT srcSub, const RECT *srcRect, V7Resource *dst, UINT dstSub,
                  const RECT *dstRect, BOOL linear);
HRESULT v7_vg_video(V7Device *dev, V7Resource *src, UINT srcSub, const RECT *srcRect, V7Resource *dst, UINT dstSub,
                    const RECT *dstRect, const RECT *clip, const float m[3][4], float alpha, const float *background);
void v7_vg_cpu_access(V7Device *dev, V7Resource *res, UINT sub);
BOOL v7_vg_query_begin(V7Device *dev, V7Query *q);
void v7_vg_query_end(V7Device *dev, V7Query *q);
HRESULT v7_vg_query_get(V7Device *dev, V7Query *q, UINT64 *result);

/* The vertex shader a draw runs: none for XYZRHW vertices unless the
 * shader itself reads POSITIONT (the runtime leaves its fixed-function
 * emulation shader bound when an application switches to them). */
/* Instancing (D3D9: indexed draws only). The stream flagged INDEXEDDATA|N
 * gives the instance count; a stream flagged INSTANCEDATA|d steps once
 * every d instances. A bare divider (the vs_3_0 frequency divider without
 * either flag) is not instancing. */
static __inline UINT v7_instances(const V7Device *dev, BOOL indexed)
{
    if (!indexed)
        return 1;
    for (int s = 0; s < 16; s++)
        if (dev->Streams[s].Freq & D3DSTREAMSOURCE_INDEXEDDATA)
        {
            UINT n = dev->Streams[s].Freq & 0x3FFFFFFFu;
            return n ? n : 1;
        }
    return 1;
}
static __inline UINT v7_inst_div(const V7Device *dev, UINT s)
{
    UINT f = dev->Streams[s].Freq;
    if (!(f & D3DSTREAMSOURCE_INSTANCEDATA))
        return 0;
    f &= 0x3FFFFFFFu;
    return f ? f : 1;
}

static __inline V7Shader *v7_draw_vs(V7Device *dev)
{
    V7Shader *vs = dev->VS;
    if (!vs || !dev->Decl || !dev->Decl->HasPositionT)
        return vs;
    for (int r = 0; r < 16; r++)
        if (vs->In[r].Valid && vs->In[r].Usage == D3DDECLUSAGE_POSITIONT)
            return vs;
    return NULL;
}

/* the fixed-function pipeline as shaders (v7um_ffp.c): the shader for the
 * current state, and the constants (c[], *nc of them) to upload with it */
UINT v7_ffp_stages(V7Device *dev);
V7Shader *v7_ffp_vs(V7Device *dev, UINT nstages, float (*c)[4], UINT *nc);
V7Shader *v7_ffp_ps(V7Device *dev, BOOL ffvs, float (*c)[4], UINT *nc);
void v7_ffp_destroy(V7Device *dev);

/* video (v7um_video.c) */
BOOL v7_video_caps(const D3DDDIARG_GETCAPS *p);
void v7_video_funcs(D3DDDI_DEVICEFUNCS *f);
BOOL v7_video_blt(V7Device *dev, V7Resource *src, UINT srcSub, const RECT *srcRect, V7Resource *dst, UINT dstSub,
                  const RECT *dstRect);
BOOL v7_video_fill(V7Device *dev, V7Resource *res, UINT sub, const RECT *rc, const float color[4]);
void v7_yuv_matrix(UINT matrix, BOOL fullIn, BOOL limitedOut, const DXVADDI_PROCAMPVALUES *pa, float m[3][4]);
void v7_vg_forget_resource(V7Device *dev, V7Resource *res);
void v7_vg_forget_shader(V7Device *dev, V7Shader *sh);
void v7_vg_stats(V7Device *dev, UINT *gpu, UINT *cpu, UINT *flushes, UINT *readbacks); /* and resets them */

/* ------------------------------------------------------------------ */

/* resources (v7um_res.c) */
BYTE *v7_surf_ptr(V7Device *dev, V7Resource *res, UINT sub);
void v7_unmap_all(V7Device *dev);
V7Resource *v7_res(HANDLE h);

/* shaders (v7um_shader.c) */
V7Shader *v7_shader_parse(V7Device *dev, const UINT *code, UINT size, BOOL pixel);
void v7_shader_free(V7Shader *s);

/* Register file for one 4-lane execution. */
typedef struct V7Exec
{
    V7Device *Dev;
    const V7Shader *Sh;
    float (*Const)[4];
    int (*ConstI)[4];
    BOOL *ConstB;
    UINT Lanes; /* active lane mask at entry */
    float R[32][4][4];  /* [reg][lane][comp] */
    float In[16][4][4];
    float T[8][4][4];   /* ps texcoord inputs t# (ps_2) / vs out oT# */
    float Out[16][4][4]; /* vs: oN, ps: oC */
    float OPos[4][4], OFog[4][4], OPts[4][4], OD[2][4][4];
    float Depth[4];
    float VPos[4][4];
    float VFace[4];
    int A[4][4];
    int AL[4];
    BYTE P[4][4];
    UINT Killed;
    BOOL WroteDepth;
} V7Exec;

void v7_shader_run(V7Exec *e);
/* grad (dudx,dvdx,dwdx,dudy,dvdy,dwdy in texture coordinates, quad-uniform):
 * the LOD comes from it and lod[] is a per-lane bias; NULL: lod[] is the
 * explicit level of detail. */
void v7_sample(V7Device *dev, UINT sampler, const float c[4][4], const float *grad, const float lod[4],
               UINT lanes, float out[4][4]);

/* rendering (v7um_draw.c) */
HRESULT v7_draw(V7Device *dev, D3DPRIMITIVETYPE type, UINT primCount,
                INT baseVertex, UINT firstVertex, const void *indices, UINT indexStride, UINT startIndex,
                UINT minIndex, UINT numVertices);
void v7_fill_rect(V7Device *dev, V7Resource *res, UINT sub, const RECT *r, const float color[4]);
void v7_fill_depth(V7Device *dev, V7Resource *res, UINT sub, const RECT *r, float z, UINT stencil, UINT flags);
void v7_blt(V7Device *dev, V7Resource *src, UINT srcSub, const RECT *sr, V7Resource *dst, UINT dstSub,
            const RECT *dr, BOOL linear, BOOL mirrorLR, BOOL mirrorUD, const UINT *srcColorKey);
UINT v7_tex_level_count(V7Resource *res);
