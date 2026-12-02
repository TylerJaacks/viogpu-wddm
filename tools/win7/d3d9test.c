/*
 * d3d9test.exe -- probes the Direct3D 9 runtime on the guest's adapter and
 * logs every HRESULT: identifier, caps, device type/format checks, device
 * creation with several parameter sets, then a draw + readback.
 * Writes logs\d3d9test.log next to the executable. Part of the Windows 7
 * test kit in tools/win7; no C runtime (kernel32/user32/gdi32/d3d9).
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>

int _fltused = 0;
#pragma function(memset, memcpy)
void *__cdecl memset(void *d, int c, size_t n) { __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory"); return d; }
void *__cdecl memcpy(void *d, const void *s, size_t n) { __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory"); return d; }

static HANDLE g_log;
static void L(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = wvsprintfA(buf, fmt, ap);
    va_end(ap);
    buf[n++] = '\r';
    buf[n++] = '\n';
    DWORD w;
    WriteFile(g_log, buf, n, &w, NULL);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }

/* vs_2_0: mov oPos, v0; mov oD0, v1 */
static const DWORD g_vs[] = {0xfffe0200, 0x0200001f, 0x80000000, 0x900f0000, 0x0200001f, 0x8000000a, 0x900f0001,
                             0x02000001, 0xc00f0000, 0x90e40000, 0x02000001, 0xd00f0000, 0x90e40001, 0x0000ffff};
/* ps_2_0: dcl v0; mov oC0, v0 */
static const DWORD g_ps[] = {0xffff0200, 0x0200001f, 0x80000000, 0x900f0000, 0x02000001, 0x800f0800, 0x90e40000, 0x0000ffff};

/* Shader model 1: vs_1_1 passes position and color; ps_1_1 adds c0 to it */
static const DWORD g_vs11[] = {0xFFFE0101, 0x0000001F, 0x80000000, 0x900F0000, 0x0000001F, 0x8000000A, 0x900F0001,
                               0x00000001, 0xC00F0000, 0x90E40000, 0x00000001, 0xD00F0000, 0x90E40001, 0x0000FFFF};
static const DWORD g_ps11[] = {0xFFFF0101, 0x00000002, 0x800F0000, 0x90E40000, 0xA0E40000, 0x0000FFFF};
/* A loop: vs_2_0 adds c1 (0.25) to r0 three times (rep i0, i0 = 3), and outputs it as the color */
static const DWORD g_vsrep[] = {
    0xFFFE0200, 0x0200001F, 0x80000000, 0x900F0000,                    /* dcl_position v0 */
    0x05000030, 0xF00F0000, 3, 0, 0, 0,                                /* defi i0, 3, 0, 0, 0 */
    0x05000051, 0xA00F0000, 0, 0, 0, 0x3F800000,                       /* def c0, 0, 0, 0, 1 */
    0x05000051, 0xA00F0001, 0x3E800000, 0x3E800000, 0x3E800000, 0,     /* def c1, .25, .25, .25, 0 */
    0x02000001, 0x800F0000, 0xA0E40000,                                /* mov r0, c0 */
    0x01000026, 0xF0E40000,                                            /* rep i0 */
    0x03000002, 0x800F0000, 0x80E40000, 0xA0E40001,                    /* add r0, r0, c1 */
    0x00000027,                                                        /* endrep */
    0x02000001, 0xC00F0000, 0x90E40000,                                /* mov oPos, v0 */
    0x02000001, 0xD00F0000, 0x80E40000,                                /* mov oD0, r0 */
    0x0000FFFF};

/* Draws a full-screen triangle with the given shaders and reads pixel (16,16). */
static void shader_case(IDirect3DDevice9 *dev, const char *tag, const char *name, const DWORD *vsc, const DWORD *psc,
                        const float *c0, DWORD expect)
{
    IDirect3DVertexShader9 *vs = NULL;
    IDirect3DPixelShader9 *ps = NULL;
    IDirect3DVertexDeclaration9 *decl = NULL;
    D3DVERTEXELEMENT9 el[] = {{0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0},
                              {0, 16, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
                              D3DDECL_END()};
    struct { float x, y, z, w; DWORD c; } v[3] = {{-1, -1, 0.5f, 1, 0xFFFF0000}, {-1, 3, 0.5f, 1, 0xFFFF0000}, {3, -1, 0.5f, 1, 0xFFFF0000}};
    HRESULT h1 = IDirect3DDevice9_CreateVertexShader(dev, vsc, &vs);
    HRESULT h2 = IDirect3DDevice9_CreatePixelShader(dev, psc, &ps);
    IDirect3DDevice9_CreateVertexDeclaration(dev, el, &decl);
    IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
    IDirect3DDevice9_BeginScene(dev);
    IDirect3DDevice9_SetVertexShader(dev, vs);
    IDirect3DDevice9_SetPixelShader(dev, ps);
    IDirect3DDevice9_SetVertexDeclaration(dev, decl);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SCISSORTESTENABLE, FALSE);
    if (c0)
        IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, c0, 1);
    HRESULT h3 = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, 1, v, sizeof(v[0]));
    IDirect3DDevice9_EndScene(dev);
    DWORD px = 0xDEADBEEF;
    IDirect3DSurface9 *rt = NULL, *sys = NULL;
    IDirect3DDevice9_GetRenderTarget(dev, 0, &rt);
    if (rt)
    {
        D3DSURFACE_DESC d;
        IDirect3DSurface9_GetDesc(rt, &d);
        IDirect3DDevice9_CreateOffscreenPlainSurface(dev, d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, NULL);
        if (sys && SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(dev, rt, sys)))
        {
            D3DLOCKED_RECT lr;
            if (SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY)))
            {
                px = ((const DWORD *)((const BYTE *)lr.pBits + 16 * lr.Pitch))[16];
                IDirect3DSurface9_UnlockRect(sys);
            }
        }
        if (sys) IDirect3DSurface9_Release(sys);
        IDirect3DSurface9_Release(rt);
    }
    /* X8R8G8B8 targets: compare the colour only */
    L("%s %s: vs 0x%08x ps 0x%08x draw 0x%08x pixel(16,16)=%08x expect %08x -> %s", tag, name, h1, h2, h3, px, expect,
      ((px ^ expect) & 0x00FFFFFF) ? "WRONG" : "ok");
    if (vs) IDirect3DVertexShader9_Release(vs);
    if (ps) IDirect3DPixelShader9_Release(ps);
    if (decl) IDirect3DVertexDeclaration9_Release(decl);
}

/* Textured: vs_2_0 passes position and texcoord 0; ps_2_0 samples s0 (2D or cube) */
static const DWORD g_vstex[] = {0xFFFE0200, 0x0200001F, 0x80000000, 0x900F0000, 0x0200001F, 0x80000005, 0x900F0001,
                                0x02000001, 0xC00F0000, 0x90E40000, 0x02000001, 0xE00F0000, 0x90E40001, 0x0000FFFF};
static const DWORD g_ps2d[] = {0xFFFF0200, 0x0200001F, 0x80000000, 0xB00F0000, 0x0200001F, 0x90000000, 0xA00F0800,
                               0x03000042, 0x800F0000, 0xB0E40000, 0xA0E40800, 0x02000001, 0x800F0800, 0x80E40000,
                               0x0000FFFF};
static const DWORD g_pscube[] = {0xFFFF0200, 0x0200001F, 0x80000000, 0xB00F0000, 0x0200001F, 0x98000000, 0xA00F0800,
                                 0x03000042, 0x800F0000, 0xB0E40000, 0xA0E40800, 0x02000001, 0x800F0800, 0x80E40000,
                                 0x0000FFFF};

static void fill_rect(IDirect3DSurface9 *s, DWORD c)
{
    D3DSURFACE_DESC d;
    D3DLOCKED_RECT lr;
    IDirect3DSurface9_GetDesc(s, &d);
    if (FAILED(IDirect3DSurface9_LockRect(s, &lr, NULL, 0)))
        return;
    for (UINT y = 0; y < d.Height; y++)
        for (UINT x = 0; x < d.Width; x++)
            ((DWORD *)((BYTE *)lr.pBits + y * lr.Pitch))[x] = c;
    IDirect3DSurface9_UnlockRect(s);
}

/* Draws a full-screen triangle sampling texture tex at texcoord (u,v,w); reads pixel (16,16). */
static void texture_case(IDirect3DDevice9 *dev, const char *tag, const char *name, IDirect3DBaseTexture9 *tex,
                         const DWORD *psc, float u, float v, float w, DWORD expect)
{
    IDirect3DVertexShader9 *vs = NULL;
    IDirect3DPixelShader9 *ps = NULL;
    IDirect3DVertexDeclaration9 *decl = NULL;
    D3DVERTEXELEMENT9 el[] = {{0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0},
                              {0, 16, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 0},
                              D3DDECL_END()};
    struct { float x, y, z, w, u, v, s, q; } tri[3] = {{-1, -1, 0.5f, 1, u, v, w, 1}, {-1, 3, 0.5f, 1, u, v, w, 1},
                                                       {3, -1, 0.5f, 1, u, v, w, 1}};
    IDirect3DDevice9_CreateVertexShader(dev, g_vstex, &vs);
    HRESULT hp = IDirect3DDevice9_CreatePixelShader(dev, psc, &ps);
    IDirect3DDevice9_CreateVertexDeclaration(dev, el, &decl);
    IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
    IDirect3DDevice9_BeginScene(dev);
    IDirect3DDevice9_SetVertexShader(dev, vs);
    IDirect3DDevice9_SetPixelShader(dev, ps);
    IDirect3DDevice9_SetVertexDeclaration(dev, decl);
    IDirect3DDevice9_SetTexture(dev, 0, tex);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MIPFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MAXMIPLEVEL, 1);
    HRESULT hd = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, 1, tri, sizeof(tri[0]));
    IDirect3DDevice9_EndScene(dev);
    IDirect3DDevice9_SetTexture(dev, 0, NULL);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MAXMIPLEVEL, 0);
    DWORD px = 0xDEADBEEF;
    IDirect3DSurface9 *rt = NULL, *sys = NULL;
    IDirect3DDevice9_GetRenderTarget(dev, 0, &rt);
    if (rt)
    {
        D3DSURFACE_DESC d;
        IDirect3DSurface9_GetDesc(rt, &d);
        IDirect3DDevice9_CreateOffscreenPlainSurface(dev, d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, NULL);
        if (sys && SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(dev, rt, sys)))
        {
            D3DLOCKED_RECT lr;
            if (SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY)))
            {
                px = ((const DWORD *)((const BYTE *)lr.pBits + 16 * lr.Pitch))[16];
                IDirect3DSurface9_UnlockRect(sys);
            }
        }
        if (sys) IDirect3DSurface9_Release(sys);
        IDirect3DSurface9_Release(rt);
    }
    L("%s %s: ps 0x%08x draw 0x%08x pixel(16,16)=%08x expect %08x -> %s", tag, name, hp, hd, px, expect,
      ((px ^ expect) & 0x00FFFFFF) ? "WRONG" : "ok");
    if (vs) IDirect3DVertexShader9_Release(vs);
    if (ps) IDirect3DPixelShader9_Release(ps);
    if (decl) IDirect3DVertexDeclaration9_Release(decl);
}

static void texture_tests(IDirect3DDevice9 *dev, const char *tag)
{
    /* Direct3D 9Ex has no managed pool: lockable (dynamic) default-pool textures there */
    BOOL ex = tag[4] == 'e';
    D3DPOOL pool = ex ? D3DPOOL_DEFAULT : D3DPOOL_MANAGED;
    DWORD usage = ex ? D3DUSAGE_DYNAMIC : 0;
    IDirect3DTexture9 *t = NULL;
    HRESULT hr = IDirect3DDevice9_CreateTexture(dev, 4, 4, 2, usage, D3DFMT_A8R8G8B8, pool, &t, NULL);
    if (SUCCEEDED(hr))
    {
        IDirect3DSurface9 *l0 = NULL, *l1 = NULL;
        IDirect3DTexture9_GetSurfaceLevel(t, 0, &l0);
        IDirect3DTexture9_GetSurfaceLevel(t, 1, &l1);
        fill_rect(l0, 0xFFFF0000);
        fill_rect(l1, 0xFF00FF00);
        if (l0) IDirect3DSurface9_Release(l0);
        if (l1) IDirect3DSurface9_Release(l1);
        texture_case(dev, tag, "mipmap (MAXMIPLEVEL 1)", (IDirect3DBaseTexture9 *)t, g_ps2d, 0.5f, 0.5f, 0, 0xFF00FF00);
        IDirect3DTexture9_Release(t);
    }
    else
        L("%s CreateTexture(2 levels) 0x%08x", tag, hr);
    IDirect3DCubeTexture9 *c = NULL;
    hr = IDirect3DDevice9_CreateCubeTexture(dev, 4, 1, usage, D3DFMT_A8R8G8B8, pool, &c, NULL);
    if (SUCCEEDED(hr))
    {
        static const DWORD faces[6] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFF00, 0xFF00FFFF, 0xFFFF00FF};
        for (int f = 0; f < 6; f++)
        {
            IDirect3DSurface9 *s = NULL;
            IDirect3DCubeTexture9_GetCubeMapSurface(c, (D3DCUBEMAP_FACES)f, 0, &s);
            if (s)
            {
                fill_rect(s, faces[f]);
                IDirect3DSurface9_Release(s);
            }
        }
        texture_case(dev, tag, "cube +Y", (IDirect3DBaseTexture9 *)c, g_pscube, 0, 1, 0, 0xFF0000FF);
        texture_case(dev, tag, "cube -Z", (IDirect3DBaseTexture9 *)c, g_pscube, 0, 0, -1, 0xFFFF00FF);
        IDirect3DCubeTexture9_Release(c);
    }
    else
        L("%s CreateCubeTexture 0x%08x", tag, hr);
}

/* ---- fixed function: no shaders, the texture stages and transforms ---- */

static DWORD read_px(IDirect3DDevice9 *dev, int x, int y)
{
    DWORD px = 0xDEADBEEF;
    IDirect3DSurface9 *rt = NULL, *sys = NULL;
    IDirect3DDevice9_GetRenderTarget(dev, 0, &rt);
    if (!rt)
        return px;
    D3DSURFACE_DESC d;
    IDirect3DSurface9_GetDesc(rt, &d);
    IDirect3DDevice9_CreateOffscreenPlainSurface(dev, d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, NULL);
    if (sys && SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(dev, rt, sys)))
    {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY)))
        {
            px = ((const DWORD *)((const BYTE *)lr.pBits + y * lr.Pitch))[x];
            IDirect3DSurface9_UnlockRect(sys);
        }
    }
    if (sys) IDirect3DSurface9_Release(sys);
    IDirect3DSurface9_Release(rt);
    return px;
}

/* within 3 per channel (color only) */
static BOOL near_px(DWORD a, DWORD b)
{
    for (int s = 0; s < 24; s += 8)
    {
        int d = (int)((a >> s) & 255) - (int)((b >> s) & 255);
        if (d > 3 || d < -3)
            return FALSE;
    }
    return TRUE;
}

static void ff_check(IDirect3DDevice9 *dev, const char *tag, const char *name, HRESULT hd, int x0, int y0, DWORD e0,
                     int x1, int y1, DWORD e1)
{
    DWORD p0 = read_px(dev, x0, y0), p1 = read_px(dev, x1, y1);
    L("%s ff %s: draw 0x%08x pixel(%d,%d)=%08x expect %08x, pixel(%d,%d)=%08x expect %08x -> %s", tag, name, hd, x0, y0,
      p0, e0, x1, y1, p1, e1, near_px(p0, e0) && near_px(p1, e1) ? "ok" : "WRONG");
}

static void ff_reset(IDirect3DDevice9 *dev)
{
    for (DWORD s = 0; s < 4; s++)
    {
        IDirect3DDevice9_SetTexture(dev, s, NULL);
        IDirect3DDevice9_SetTextureStageState(dev, s, D3DTSS_COLOROP, s ? D3DTOP_DISABLE : D3DTOP_MODULATE);
        IDirect3DDevice9_SetTextureStageState(dev, s, D3DTSS_ALPHAOP, s ? D3DTOP_DISABLE : D3DTOP_SELECTARG1);
        IDirect3DDevice9_SetTextureStageState(dev, s, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        IDirect3DDevice9_SetTextureStageState(dev, s, D3DTSS_COLORARG2, D3DTA_CURRENT);
        IDirect3DDevice9_SetTextureStageState(dev, s, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        IDirect3DDevice9_SetTextureStageState(dev, s, D3DTSS_ALPHAARG2, D3DTA_CURRENT);
        IDirect3DDevice9_SetTextureStageState(dev, s, D3DTSS_RESULTARG, D3DTA_CURRENT);
        IDirect3DDevice9_SetTextureStageState(dev, s, D3DTSS_TEXCOORDINDEX, s);
        IDirect3DDevice9_SetTextureStageState(dev, s, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
        IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    }
    D3DMATRIX id = {{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}}};
    IDirect3DDevice9_SetTransform(dev, D3DTS_WORLD, &id);
    IDirect3DDevice9_SetTransform(dev, D3DTS_VIEW, &id);
    IDirect3DDevice9_SetTransform(dev, D3DTS_PROJECTION, &id);
    IDirect3DDevice9_SetTransform(dev, D3DTS_TEXTURE0, &id);
    IDirect3DDevice9_SetVertexShader(dev, NULL);
    IDirect3DDevice9_SetPixelShader(dev, NULL);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SCISSORTESTENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SPECULARENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_TEXTUREFACTOR, 0xFFFFFFFF);
}

/* a solid-color texture, w x 1, texel i = c[i] */
static IDirect3DTexture9 *ff_texture(IDirect3DDevice9 *dev, const char *tag, UINT w, const DWORD *c)
{
    BOOL ex = tag[4] == 'e';
    IDirect3DTexture9 *t = NULL;
    if (FAILED(IDirect3DDevice9_CreateTexture(dev, w, 1, 1, ex ? D3DUSAGE_DYNAMIC : 0, D3DFMT_A8R8G8B8,
                                              ex ? D3DPOOL_DEFAULT : D3DPOOL_MANAGED, &t, NULL)))
        return NULL;
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(IDirect3DTexture9_LockRect(t, 0, &lr, NULL, 0)))
    {
        for (UINT i = 0; i < w; i++)
            ((DWORD *)lr.pBits)[i] = c[i];
        IDirect3DTexture9_UnlockRect(t, 0);
    }
    return t;
}

static void ff_tests(IDirect3DDevice9 *dev, const char *tag)
{
    HRESULT hd;
    ff_reset(dev);

    /* XYZRHW + diffuse: x 0..32 exactly (pixel 31 in, 32 out) */
    {
        struct { float x, y, z, rhw; DWORD c; } q[4] = {{0, 0, 0.5f, 1, 0xFF00FF00}, {32, 0, 0.5f, 1, 0xFF00FF00},
                                                        {0, 64, 0.5f, 1, 0xFF00FF00}, {32, 64, 0.5f, 1, 0xFF00FF00}};
        IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF0000FF, 1.0f, 0);
        IDirect3DDevice9_BeginScene(dev);
        IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        hd = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(q[0]));
        IDirect3DDevice9_EndScene(dev);
        ff_check(dev, tag, "xyzrhw edge", hd, 31, 16, 0xFF00FF00, 32, 16, 0xFF0000FF);
    }

    /* XYZ through the world matrix: x' = 0.5x - 0.5 puts the quad on the left half */
    {
        struct { float x, y, z; DWORD c; } q[4] = {{-1, -1, 0.5f, 0xFFFF0000}, {1, -1, 0.5f, 0xFFFF0000},
                                                   {-1, 1, 0.5f, 0xFFFF0000}, {1, 1, 0.5f, 0xFFFF0000}};
        D3DMATRIX w = {{{0.5f, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -0.5f, 0, 0, 1}}};
        IDirect3DDevice9_SetTransform(dev, D3DTS_WORLD, &w);
        IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF0000FF, 1.0f, 0);
        IDirect3DDevice9_BeginScene(dev);
        IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZ | D3DFVF_DIFFUSE);
        hd = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(q[0]));
        IDirect3DDevice9_EndScene(dev);
        ff_check(dev, tag, "world transform", hd, 16, 16, 0xFFFF0000, 48, 16, 0xFF0000FF);
        ff_reset(dev);
    }

    struct V { float x, y, z, rhw; DWORD c; float u, v, s; };
    DWORD fvf = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE3(0);
#define FFQUAD(col, U, V_, S)                                                                                          \
    struct V q[4] = {{0, 0, 0.5f, 1, col, U, V_, S}, {64, 0, 0.5f, 1, col, U, V_, S}, {0, 64, 0.5f, 1, col, U, V_, S},  \
                     {64, 64, 0.5f, 1, col, U, V_, S}}

    /* three stages: tex*diffuse, - TFACTOR, 2x diffuse */
    {
        static const DWORD grey = 0xFF808080;
        IDirect3DTexture9 *t = ff_texture(dev, tag, 1, &grey);
        FFQUAD(0xFFFF40FF, 0.5f, 0.5f, 0);
        IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)t);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        IDirect3DDevice9_SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_SUBTRACT);
        IDirect3DDevice9_SetTextureStageState(dev, 1, D3DTSS_COLORARG1, D3DTA_CURRENT);
        IDirect3DDevice9_SetTextureStageState(dev, 1, D3DTSS_COLORARG2, D3DTA_TFACTOR);
        IDirect3DDevice9_SetTextureStageState(dev, 2, D3DTSS_COLOROP, D3DTOP_MODULATE2X);
        IDirect3DDevice9_SetTextureStageState(dev, 2, D3DTSS_COLORARG1, D3DTA_CURRENT);
        IDirect3DDevice9_SetTextureStageState(dev, 2, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_TEXTUREFACTOR, 0xFF200000);
        IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF0000FF, 1.0f, 0);
        IDirect3DDevice9_BeginScene(dev);
        IDirect3DDevice9_SetFVF(dev, fvf);
        hd = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(q[0]));
        IDirect3DDevice9_EndScene(dev);
        ff_check(dev, tag, "3 stages", hd, 16, 16, 0xFFC010FF, 48, 48, 0xFFC010FF);
        ff_reset(dev);
        if (t) IDirect3DTexture9_Release(t);
    }

    /* temp register and complement: stage 0 -> temp = ~TFACTOR, stage 1 = temp * diffuse */
    {
        FFQUAD(0xFF808080, 0, 0, 0);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_TEXTUREFACTOR, 0xFF00FF00);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_TFACTOR | D3DTA_COMPLEMENT);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_RESULTARG, D3DTA_TEMP);
        IDirect3DDevice9_SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_MODULATE);
        IDirect3DDevice9_SetTextureStageState(dev, 1, D3DTSS_COLORARG1, D3DTA_TEMP);
        IDirect3DDevice9_SetTextureStageState(dev, 1, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF0000FF, 1.0f, 0);
        IDirect3DDevice9_BeginScene(dev);
        IDirect3DDevice9_SetFVF(dev, fvf);
        hd = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(q[0]));
        IDirect3DDevice9_EndScene(dev);
        ff_check(dev, tag, "temp + complement", hd, 16, 16, 0xFF800080, 48, 48, 0xFF800080);
        ff_reset(dev);
    }

    /* texture matrix (2-D coordinates: the translation is in _31/_32) and projection */
    {
        static const DWORD rg[2] = {0xFFFF0000, 0xFF00FF00};
        IDirect3DTexture9 *t = ff_texture(dev, tag, 2, rg);
        IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)t);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        {
            struct { float x, y, z, rhw; DWORD c; float u, v; } q[4] = {
                {0, 0, 0.5f, 1, 0xFFFFFFFF, 0.25f, 0.5f}, {64, 0, 0.5f, 1, 0xFFFFFFFF, 0.25f, 0.5f},
                {0, 64, 0.5f, 1, 0xFFFFFFFF, 0.25f, 0.5f}, {64, 64, 0.5f, 1, 0xFFFFFFFF, 0.25f, 0.5f}};
            D3DMATRIX m = {{{1, 0, 0, 0, 0, 1, 0, 0, 0.5f, 0, 1, 0, 0, 0, 0, 1}}};
            IDirect3DDevice9_SetTransform(dev, D3DTS_TEXTURE0, &m);
            IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT2);
            IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF0000FF, 1.0f, 0);
            IDirect3DDevice9_BeginScene(dev);
            IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE2(0));
            hd = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(q[0]));
            IDirect3DDevice9_EndScene(dev);
            ff_check(dev, tag, "texture matrix, XYZRHW (not applied)", hd, 16, 16, 0xFFFF0000, 48, 48, 0xFFFF0000);
            /* ... and with XYZ vertices it applies */
            struct { float x, y, z; DWORD c; float u, v; } p[4] = {
                {-1, -1, 0.5f, 0xFFFFFFFF, 0.25f, 0.5f}, {1, -1, 0.5f, 0xFFFFFFFF, 0.25f, 0.5f},
                {-1, 1, 0.5f, 0xFFFFFFFF, 0.25f, 0.5f}, {1, 1, 0.5f, 0xFFFFFFFF, 0.25f, 0.5f}};
            IDirect3DDevice9_SetRenderState(dev, D3DRS_LIGHTING, FALSE);
            IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF0000FF, 1.0f, 0);
            IDirect3DDevice9_BeginScene(dev);
            IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1 | D3DFVF_TEXCOORDSIZE2(0));
            hd = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, p, sizeof(p[0]));
            IDirect3DDevice9_EndScene(dev);
            ff_check(dev, tag, "texture matrix, XYZ", hd, 16, 16, 0xFF00FF00, 48, 48, 0xFF00FF00);
        }
        {
            /* (1.5, 0.5, 2) projected by z: u = 0.75 */
            D3DMATRIX id = {{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}}};
            FFQUAD(0xFFFFFFFF, 1.5f, 0.5f, 2.0f);
            IDirect3DDevice9_SetTransform(dev, D3DTS_TEXTURE0, &id);
            IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_COUNT3 | D3DTTFF_PROJECTED);
            IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF0000FF, 1.0f, 0);
            IDirect3DDevice9_BeginScene(dev);
            IDirect3DDevice9_SetFVF(dev, fvf);
            hd = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(q[0]));
            IDirect3DDevice9_EndScene(dev);
            ff_check(dev, tag, "projected", hd, 16, 16, 0xFF00FF00, 48, 48, 0xFF00FF00);
        }
        ff_reset(dev);
        if (t) IDirect3DTexture9_Release(t);
    }
#undef FFQUAD

    /* lighting: a quad facing the viewer (normal -z), no vertex colors */
    {
        struct { float x, y, z, nx, ny, nz; } q[4] = {{-1, -1, 0.5f, 0, 0, -1}, {1, -1, 0.5f, 0, 0, -1},
                                                      {-1, 1, 0.5f, 0, 0, -1}, {1, 1, 0.5f, 0, 0, -1}};
        D3DMATERIAL9 m = {{1, 0, 0, 1}, {0, 0, 1, 1}, {0, 0, 0, 0}, {0, 0, 0, 0}, 0};
        D3DLIGHT9 l = {0};
        l.Type = D3DLIGHT_DIRECTIONAL;
        l.Diffuse.r = l.Diffuse.g = l.Diffuse.b = l.Diffuse.a = 1;
        l.Direction.z = 1; /* into the screen: full on the quad */
        IDirect3DDevice9_SetMaterial(dev, &m);
        IDirect3DDevice9_SetLight(dev, 0, &l);
        IDirect3DDevice9_LightEnable(dev, 0, TRUE);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_LIGHTING, TRUE);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_AMBIENT, 0xFF404040);
        IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
        IDirect3DDevice9_BeginScene(dev);
        IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZ | D3DFVF_NORMAL);
        hd = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(q[0]));
        IDirect3DDevice9_EndScene(dev);
        ff_check(dev, tag, "light directional+ambient", hd, 16, 16, 0xFFFF0040, 48, 48, 0xFFFF0040);

        /* a green point light in front, a red one whose range ends short of the quad */
        D3DMATERIAL9 w = {{1, 1, 1, 1}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}, 0};
        IDirect3DDevice9_SetMaterial(dev, &w);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_AMBIENT, 0);
        IDirect3DDevice9_LightEnable(dev, 0, FALSE);
        D3DLIGHT9 p = {0};
        p.Type = D3DLIGHT_POINT;
        p.Diffuse.g = p.Diffuse.a = 1;
        p.Position.z = -100;
        p.Range = 1000;
        p.Attenuation0 = 1;
        IDirect3DDevice9_SetLight(dev, 1, &p);
        IDirect3DDevice9_LightEnable(dev, 1, TRUE);
        p.Diffuse.g = 0;
        p.Diffuse.r = 1;
        p.Range = 50;
        IDirect3DDevice9_SetLight(dev, 2, &p);
        IDirect3DDevice9_LightEnable(dev, 2, TRUE);
        IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
        IDirect3DDevice9_BeginScene(dev);
        hd = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(q[0]));
        IDirect3DDevice9_EndScene(dev);
        ff_check(dev, tag, "light point+range", hd, 16, 16, 0xFF00FF00, 48, 48, 0xFF00FF00);
        IDirect3DDevice9_LightEnable(dev, 1, FALSE);
        IDirect3DDevice9_LightEnable(dev, 2, FALSE);
        ff_reset(dev);
    }
}

/* Instancing: one quad (the top-left quadrant) drawn as several instances;
 * stream 1 holds each instance's offset (TEXCOORD0) and color. vs_2_0
 * (one v# read per instruction): mov r0, v1; add oPos, v0, r0; mov oD0, v2. */
static const DWORD g_vsinst[] = {0xFFFE0200, 0x0200001F, 0x80000000, 0x900F0000, 0x0200001F, 0x80000005, 0x900F0001,
                                 0x0200001F, 0x8000000A, 0x900F0002, 0x02000001, 0x800F0000, 0x90E40001,
                                 0x03000002, 0xC00F0000, 0x90E40000, 0x80E40000, 0x02000001, 0xD00F0000, 0x90E40002,
                                 0x0000FFFF};

static void inst_case(IDirect3DDevice9 *dev, const char *tag, const char *name, UINT ninst, UINT div,
                      const DWORD expect[4])
{
    static const float quad[4][4] = {{-1, 0, 0.5f, 1}, {0, 0, 0.5f, 1}, {-1, 1, 0.5f, 1}, {0, 1, 0.5f, 1}};
    static const WORD idx[6] = {0, 1, 2, 2, 1, 3};
    struct { float x, y, z, w; DWORD c; } inst[4] = {{0, 0, 0, 0, 0xFFFF0000}, {1, 0, 0, 0, 0xFF00FF00},
                                                      {0, -1, 0, 0, 0xFF0000FF}, {1, -1, 0, 0, 0xFFFFFFFF}};
    if (div == 2)   /* two elements, each covering two instances */
        inst[1].x = 0, inst[1].y = -1, inst[1].c = 0xFF00FF00;
    D3DVERTEXELEMENT9 el[] = {{0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0},
                              {1, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 0},
                              {1, 16, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
                              D3DDECL_END()};
    IDirect3DVertexShader9 *vs = NULL;
    IDirect3DPixelShader9 *ps = NULL;
    IDirect3DVertexDeclaration9 *decl = NULL;
    IDirect3DVertexBuffer9 *vb0 = NULL, *vb1 = NULL;
    IDirect3DIndexBuffer9 *ib = NULL;
    void *m;
    HRESULT hd = E_FAIL, hf = E_FAIL;
    HRESULT c[6];
    c[0] = IDirect3DDevice9_CreateVertexShader(dev, g_vsinst, &vs);
    c[1] = IDirect3DDevice9_CreatePixelShader(dev, g_ps, &ps);
    c[2] = IDirect3DDevice9_CreateVertexDeclaration(dev, el, &decl);
    c[3] = IDirect3DDevice9_CreateVertexBuffer(dev, sizeof(quad), D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &vb0, NULL);
    c[4] = IDirect3DDevice9_CreateVertexBuffer(dev, sizeof(inst), D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &vb1, NULL);
    c[5] = IDirect3DDevice9_CreateIndexBuffer(dev, sizeof(idx), D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib, NULL);
    L("%s instancing %s: creates vs 0x%08x ps 0x%08x decl 0x%08x vb0 0x%08x vb1 0x%08x ib 0x%08x", tag, name, c[0], c[1],
      c[2], c[3], c[4], c[5]);
    if (vs && ps && decl && vb0 && vb1 && ib)
    {
        if (SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb0, 0, 0, &m, 0))) { memcpy(m, quad, sizeof(quad)); IDirect3DVertexBuffer9_Unlock(vb0); }
        if (SUCCEEDED(IDirect3DVertexBuffer9_Lock(vb1, 0, 0, &m, 0))) { memcpy(m, inst, sizeof(inst)); IDirect3DVertexBuffer9_Unlock(vb1); }
        if (SUCCEEDED(IDirect3DIndexBuffer9_Lock(ib, 0, 0, &m, 0))) { memcpy(m, idx, sizeof(idx)); IDirect3DIndexBuffer9_Unlock(ib); }
        IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
        IDirect3DDevice9_BeginScene(dev);
        IDirect3DDevice9_SetVertexShader(dev, vs);
        IDirect3DDevice9_SetPixelShader(dev, ps);
        IDirect3DDevice9_SetVertexDeclaration(dev, decl);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
        IDirect3DDevice9_SetStreamSource(dev, 0, vb0, 0, sizeof(quad[0]));
        IDirect3DDevice9_SetStreamSource(dev, 1, vb1, 0, sizeof(inst[0]));
        IDirect3DDevice9_SetIndices(dev, ib);
        /* stream 1 first: the runtime does more when stream 0 changes */
        HRESULT h1 = IDirect3DDevice9_SetStreamSourceFreq(dev, 1, D3DSTREAMSOURCE_INSTANCEDATA | div);
        hf = IDirect3DDevice9_SetStreamSourceFreq(dev, 0, D3DSTREAMSOURCE_INDEXEDDATA | ninst);
        UINT g0 = 0, g1 = 0;
        IDirect3DDevice9_GetStreamSourceFreq(dev, 0, &g0);
        IDirect3DDevice9_GetStreamSourceFreq(dev, 1, &g1);
        L("%s instancing %s: SetStreamSourceFreq stream 1 0x%08x, stream 0 0x%08x; now 0x%x 0x%x", tag, name, h1, hf,
          g0, g1);
        hd = IDirect3DDevice9_DrawIndexedPrimitive(dev, D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
        IDirect3DDevice9_EndScene(dev);
        IDirect3DDevice9_SetStreamSourceFreq(dev, 0, 1);
        IDirect3DDevice9_SetStreamSourceFreq(dev, 1, 1);
        IDirect3DDevice9_SetStreamSource(dev, 0, NULL, 0, 0);
        IDirect3DDevice9_SetStreamSource(dev, 1, NULL, 0, 0);
        IDirect3DDevice9_SetIndices(dev, NULL);
    }
    DWORD p[4] = {read_px(dev, 16, 16), read_px(dev, 48, 16), read_px(dev, 16, 48), read_px(dev, 48, 48)};
    BOOL ok = SUCCEEDED(hd);
    for (int i = 0; i < 4; i++)
        ok = ok && near_px(p[i], expect[i]);
    L("%s instancing %s: freq 0x%08x draw 0x%08x quadrants %08x %08x %08x %08x expect %08x %08x %08x %08x -> %s", tag,
      name, hf, hd, p[0], p[1], p[2], p[3], expect[0], expect[1], expect[2], expect[3], ok ? "ok" : "WRONG");
    if (ib) IDirect3DIndexBuffer9_Release(ib);
    if (vb1) IDirect3DVertexBuffer9_Release(vb1);
    if (vb0) IDirect3DVertexBuffer9_Release(vb0);
    if (decl) IDirect3DVertexDeclaration9_Release(decl);
    if (ps) IDirect3DPixelShader9_Release(ps);
    if (vs) IDirect3DVertexShader9_Release(vs);
    IDirect3DDevice9_SetVertexShader(dev, NULL);
    IDirect3DDevice9_SetPixelShader(dev, NULL);
}

static void inst_tests(IDirect3DDevice9 *dev, const char *tag)
{
    static const DWORD four[4] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF};
    static const DWORD div2[4] = {0xFFFF0000, 0xFF000000, 0xFF00FF00, 0xFF000000};
    inst_case(dev, tag, "4 instances", 4, 1, four);
    inst_case(dev, tag, "divisor 2", 4, 2, div2);
}

/* Waits up to 2 s for a query's data (GetData with FLUSH). */
static HRESULT query_wait(IDirect3DQuery9 *q, void *data, DWORD size, int *polls)
{
    HRESULT hr = E_FAIL;
    for (*polls = 1; *polls <= 200; (*polls)++)
    {
        hr = IDirect3DQuery9_GetData(q, data, size, D3DGETDATA_FLUSH);
        if (hr != S_FALSE)
            break;
        Sleep(10);
    }
    return hr;
}

/* One occlusion query around a full-screen triangle at z 0.5, after a
 * depth clear to clearZ: visible (> 0 samples) with 1.0, hidden (0) with 0. */
static void occlusion_case(IDirect3DDevice9 *dev, const char *tag, const char *name, float clearZ, BOOL visible)
{
    IDirect3DQuery9 *q = NULL;
    HRESULT hc = IDirect3DDevice9_CreateQuery(dev, D3DQUERYTYPE_OCCLUSION, &q);
    IDirect3DVertexShader9 *vs = NULL;
    IDirect3DPixelShader9 *ps = NULL;
    IDirect3DVertexDeclaration9 *decl = NULL;
    D3DVERTEXELEMENT9 el[] = {{0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0},
                              {0, 16, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
                              D3DDECL_END()};
    struct { float x, y, z, w; DWORD c; } v[3] = {{-1, -1, 0.5f, 1, 0xFF00FF00}, {-1, 3, 0.5f, 1, 0xFF00FF00}, {3, -1, 0.5f, 1, 0xFF00FF00}};
    DWORD samples = 0xFFFFFFFF;
    HRESULT hd = E_FAIL;
    int polls = 0;
    IDirect3DDevice9_CreateVertexShader(dev, g_vs, &vs);
    IDirect3DDevice9_CreatePixelShader(dev, g_ps, &ps);
    IDirect3DDevice9_CreateVertexDeclaration(dev, el, &decl);
    if (q)
    {
        IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000, clearZ, 0);
        IDirect3DDevice9_BeginScene(dev);
        IDirect3DDevice9_SetVertexShader(dev, vs);
        IDirect3DDevice9_SetPixelShader(dev, ps);
        IDirect3DDevice9_SetVertexDeclaration(dev, decl);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, D3DZB_TRUE);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
        IDirect3DQuery9_Issue(q, D3DISSUE_BEGIN);
        IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, 1, v, sizeof(v[0]));
        IDirect3DQuery9_Issue(q, D3DISSUE_END);
        IDirect3DDevice9_EndScene(dev);
        hd = query_wait(q, &samples, sizeof(samples), &polls);
    }
    BOOL ok = hd == S_OK && (visible ? samples > 0 && samples != 0xFFFFFFFF : samples == 0);
    L("%s query occlusion %s: create 0x%08x getdata 0x%08x after %d polls, samples %u (expect %s) -> %s", tag, name,
      hc, hd, polls, samples, visible ? "> 0" : "0", ok ? "ok" : "WRONG");
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, D3DZB_FALSE);
    if (q) IDirect3DQuery9_Release(q);
    if (decl) IDirect3DVertexDeclaration9_Release(decl);
    if (ps) IDirect3DPixelShader9_Release(ps);
    if (vs) IDirect3DVertexShader9_Release(vs);
}

static void query_tests(IDirect3DDevice9 *dev, const char *tag)
{
    occlusion_case(dev, tag, "visible", 1.0f, TRUE);
    occlusion_case(dev, tag, "hidden", 0.0f, FALSE);

    /* timestamps: two, 20 ms apart, and the counter's frequency */
    IDirect3DQuery9 *t1 = NULL, *t2 = NULL, *fq = NULL, *dj = NULL;
    UINT64 a = 0, b = 0, f = 0;
    BOOL disjoint = TRUE;
    int polls;
    HRESULT hc = IDirect3DDevice9_CreateQuery(dev, D3DQUERYTYPE_TIMESTAMP, &t1);
    IDirect3DDevice9_CreateQuery(dev, D3DQUERYTYPE_TIMESTAMP, &t2);
    IDirect3DDevice9_CreateQuery(dev, D3DQUERYTYPE_TIMESTAMPFREQ, &fq);
    IDirect3DDevice9_CreateQuery(dev, D3DQUERYTYPE_TIMESTAMPDISJOINT, &dj);
    if (t1 && t2 && fq && dj)
    {
        IDirect3DQuery9_Issue(dj, D3DISSUE_BEGIN);
        IDirect3DQuery9_Issue(t1, D3DISSUE_END);
        /* the runtime batches Issue: send t1 before sleeping, as a GPU
         * would see the two back to back otherwise */
        query_wait(t1, &a, sizeof(a), &polls);
        Sleep(20);
        IDirect3DQuery9_Issue(t2, D3DISSUE_END);
        IDirect3DQuery9_Issue(fq, D3DISSUE_END);
        IDirect3DQuery9_Issue(dj, D3DISSUE_END);
        query_wait(t1, &a, sizeof(a), &polls);
        query_wait(t2, &b, sizeof(b), &polls);
        query_wait(fq, &f, sizeof(f), &polls);
        query_wait(dj, &disjoint, sizeof(disjoint), &polls);
    }
    double ms = f ? (double)(b - a) * 1000.0 / (double)f : 0;
    L("%s query timestamp: create 0x%08x freq %u, t2 - t1 = %d ms (expect about 20), disjoint %d -> %s", tag, hc,
      (UINT)f, (int)ms, disjoint, f && ms >= 15 && ms < 1000 && !disjoint ? "ok" : "WRONG");
    if (t1) IDirect3DQuery9_Release(t1);
    if (t2) IDirect3DQuery9_Release(t2);
    if (fq) IDirect3DQuery9_Release(fq);
    if (dj) IDirect3DQuery9_Release(dj);
}

static void draw_test(IDirect3DDevice9 *dev, const char *tag)
{
    HRESULT hr;
    IDirect3DVertexShader9 *vs = NULL;
    IDirect3DPixelShader9 *ps = NULL;
    IDirect3DVertexDeclaration9 *decl = NULL;
    D3DVERTEXELEMENT9 el[] = {{0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0},
                              {0, 16, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0},
                              D3DDECL_END()};
    struct { float x, y, z, w; DWORD c; } v[3] = {{-1, -1, 0.5f, 1, 0xFFFF0000}, {-1, 3, 0.5f, 1, 0xFFFF0000}, {3, -1, 0.5f, 1, 0xFFFF0000}};
    hr = IDirect3DDevice9_CreateVertexShader(dev, g_vs, &vs); L("%s CreateVertexShader 0x%08x", tag, hr);
    hr = IDirect3DDevice9_CreatePixelShader(dev, g_ps, &ps); L("%s CreatePixelShader 0x%08x", tag, hr);
    hr = IDirect3DDevice9_CreateVertexDeclaration(dev, el, &decl); L("%s CreateVertexDeclaration 0x%08x", tag, hr);
    hr = IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF0000FF, 1.0f, 0); L("%s Clear 0x%08x", tag, hr);
    hr = IDirect3DDevice9_BeginScene(dev); L("%s BeginScene 0x%08x", tag, hr);
    IDirect3DDevice9_SetVertexShader(dev, vs);
    IDirect3DDevice9_SetPixelShader(dev, ps);
    IDirect3DDevice9_SetVertexDeclaration(dev, decl);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
    /* left half: red triangle covering x<0 only via scissor */
    RECT sc = {0, 0, 32, 64};
    IDirect3DDevice9_SetScissorRect(dev, &sc);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SCISSORTESTENABLE, TRUE);
    hr = IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, 1, v, sizeof(v[0])); L("%s DrawPrimitiveUP 0x%08x", tag, hr);
    hr = IDirect3DDevice9_EndScene(dev); L("%s EndScene 0x%08x", tag, hr);

    IDirect3DSurface9 *rt = NULL, *sys = NULL;
    hr = IDirect3DDevice9_GetRenderTarget(dev, 0, &rt); L("%s GetRenderTarget 0x%08x", tag, hr);
    if (rt)
    {
        D3DSURFACE_DESC d;
        IDirect3DSurface9_GetDesc(rt, &d);
        hr = IDirect3DDevice9_CreateOffscreenPlainSurface(dev, d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, NULL);
        L("%s CreateOffscreenPlainSurface %ux%u fmt %u 0x%08x", tag, d.Width, d.Height, d.Format, hr);
        if (sys)
        {
            hr = IDirect3DDevice9_GetRenderTargetData(dev, rt, sys); L("%s GetRenderTargetData 0x%08x", tag, hr);
            D3DLOCKED_RECT lr;
            hr = IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY); L("%s LockRect 0x%08x", tag, hr);
            if (SUCCEEDED(hr))
            {
                const DWORD *p = (const DWORD *)lr.pBits;
                L("%s pixel(0,0)=%08x pixel(16,16)=%08x pixel(48,16)=%08x (expect ffff0000 ffff0000 ff0000ff)", tag, p[0],
                  ((const DWORD *)((const BYTE *)p + 16 * lr.Pitch))[16], ((const DWORD *)((const BYTE *)p + 16 * lr.Pitch))[48]);
                IDirect3DSurface9_UnlockRect(sys);
            }
            IDirect3DSurface9_Release(sys);
        }
        IDirect3DSurface9_Release(rt);
    }
    static const float green[4] = {0, 1, 0, 0};
    shader_case(dev, tag, "sm1 vs_1_1/ps_1_1 add", g_vs11, g_ps11, green, 0xFFFFFF00);
    shader_case(dev, tag, "vs_2_0 rep loop", g_vsrep, g_ps, NULL, 0xFFBFBFBF);
    texture_tests(dev, tag);
    ff_tests(dev, tag);
    inst_tests(dev, tag);
    hr = IDirect3DDevice9_Present(dev, NULL, NULL, NULL, NULL); L("%s Present 0x%08x", tag, hr);
    if (vs) IDirect3DVertexShader9_Release(vs);
    if (ps) IDirect3DPixelShader9_Release(ps);
    if (decl) IDirect3DVertexDeclaration9_Release(decl);
}

void __cdecl entry(void)
{
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    while (n && path[n - 1] != '\\') n--;
    #ifdef D3D9TEST32
    lstrcpyA(path + n, "logs\\d3d9test32.log");
#else
    lstrcpyA(path + n, "logs\\d3d9test.log");
#endif
    g_log = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);

    WNDCLASSA wc = {0};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "d3d9test";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA("d3d9test", "d3d9test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 80, 100, NULL, NULL, wc.hInstance, NULL);
    L("window %p", hwnd);

    {
        /* What the D3D9 runtime's GetDisplayModeList sees from the kernel. */
        typedef struct { HDC hDc; UINT hAdapter; LUID AdapterLuid; UINT VidPnSourceId; } OPENHDC;
        typedef struct { UINT Width, Height, Format, IntegerRefreshRate; UINT RefreshNum, RefreshDen; UINT Scan, Rot, Fixed, Flags; } MODE;
        typedef struct { UINT hAdapter; UINT VidPnSourceId; MODE *pModeList; UINT ModeCount; } GETMODES;
        typedef LONG(APIENTRY * PFN_OPEN)(OPENHDC *);
        typedef LONG(APIENTRY * PFN_MODES)(GETMODES *);
        HMODULE g = LoadLibraryA("gdi32.dll");
        PFN_OPEN op = (PFN_OPEN)GetProcAddress(g, "D3DKMTOpenAdapterFromHdc");
        PFN_MODES gm = (PFN_MODES)GetProcAddress(g, "D3DKMTGetDisplayModeList");
        OPENHDC o = {0};
        o.hDc = GetDC(NULL);
        LONG st = op ? op(&o) : -1;
        L("D3DKMTOpenAdapterFromHdc 0x%08x adapter %x source %u", st, o.hAdapter, o.VidPnSourceId);
        GETMODES q = {0};
        q.hAdapter = o.hAdapter;
        q.VidPnSourceId = o.VidPnSourceId;
        st = gm ? gm(&q) : -1;
        L("D3DKMTGetDisplayModeList(count) 0x%08x count %u (sizeof MODE %u)", st, q.ModeCount, (UINT)sizeof(MODE));
        static MODE modes[256];
        if (q.ModeCount && q.ModeCount < 256)
        {
            q.pModeList = modes;
            st = gm(&q);
            L("D3DKMTGetDisplayModeList 0x%08x count %u", st, q.ModeCount);
            for (UINT i = 0; i < q.ModeCount && i < 40; i++)
                L("  mode %ux%u fmt %u refresh %u (%u/%u) scan %u rot %u flags %x", modes[i].Width, modes[i].Height, modes[i].Format,
                  modes[i].IntegerRefreshRate, modes[i].RefreshNum, modes[i].RefreshDen, modes[i].Scan, modes[i].Rot, modes[i].Flags);
        }
    }
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    L("Direct3DCreate9 %p", d3d);
    if (!d3d) { ExitProcess(1); }
    L("adapters %u", IDirect3D9_GetAdapterCount(d3d));
    D3DADAPTER_IDENTIFIER9 id;
    HRESULT hr = IDirect3D9_GetAdapterIdentifier(d3d, 0, 0, &id);
    L("identifier 0x%08x driver=%s desc=%s ver=%u.%u.%u.%u vendor=%x device=%x whql=%u", hr, id.Driver, id.Description,
      HIWORD(id.DriverVersion.HighPart), LOWORD(id.DriverVersion.HighPart), HIWORD(id.DriverVersion.LowPart),
      LOWORD(id.DriverVersion.LowPart), id.VendorId, id.DeviceId, id.WHQLLevel);
    D3DCAPS9 caps;
    hr = IDirect3D9_GetDeviceCaps(d3d, 0, D3DDEVTYPE_HAL, &caps);
    L("GetDeviceCaps(HAL) 0x%08x vs=%x ps=%x devcaps=%x", hr, caps.VertexShaderVersion, caps.PixelShaderVersion, caps.DevCaps);
    D3DDISPLAYMODE dm;
    hr = IDirect3D9_GetAdapterDisplayMode(d3d, 0, &dm);
    L("display mode 0x%08x %ux%u fmt %u", hr, dm.Width, dm.Height, dm.Format);
    L("modes X8R8G8B8: %u", IDirect3D9_GetAdapterModeCount(d3d, 0, D3DFMT_X8R8G8B8));
    static const D3DFORMAT bb[] = {D3DFMT_X8R8G8B8, D3DFMT_A8R8G8B8, D3DFMT_UNKNOWN};
    for (int i = 0; i < 3; i++)
    {
        L("CheckDeviceType(HAL, %u, bb %u, windowed) 0x%08x", dm.Format, bb[i],
          IDirect3D9_CheckDeviceType(d3d, 0, D3DDEVTYPE_HAL, dm.Format, bb[i], TRUE));
        L("CheckDeviceType(HAL, X8R8G8B8, bb %u, fullscreen) 0x%08x", bb[i],
          IDirect3D9_CheckDeviceType(d3d, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, bb[i], FALSE));
    }
    L("CheckDeviceFormat(D24S8 depth) 0x%08x", IDirect3D9_CheckDeviceFormat(d3d, 0, D3DDEVTYPE_HAL, dm.Format, D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_SURFACE, D3DFMT_D24S8));
    L("CheckDeviceFormat(A8R8G8B8 RT tex) 0x%08x", IDirect3D9_CheckDeviceFormat(d3d, 0, D3DDEVTYPE_HAL, dm.Format, D3DUSAGE_RENDERTARGET, D3DRTYPE_TEXTURE, D3DFMT_A8R8G8B8));
    L("CheckDeviceFormat(DXT1 tex) 0x%08x", IDirect3D9_CheckDeviceFormat(d3d, 0, D3DDEVTYPE_HAL, dm.Format, 0, D3DRTYPE_TEXTURE, D3DFMT_DXT1));

    static const DWORD behav[] = {D3DCREATE_HARDWARE_VERTEXPROCESSING, D3DCREATE_SOFTWARE_VERTEXPROCESSING,
                                  D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_PUREDEVICE};
    for (int i = 0; i < 3; i++)
    {
        D3DPRESENT_PARAMETERS pp = {0};
        pp.Windowed = TRUE;
        pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
        pp.BackBufferFormat = D3DFMT_UNKNOWN;
        pp.BackBufferWidth = 64;
        pp.BackBufferHeight = 64;
        pp.hDeviceWindow = hwnd;
        pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
        if (i == 2)
        {
            pp.EnableAutoDepthStencil = TRUE;
            pp.AutoDepthStencilFormat = D3DFMT_D24S8;
        }
        IDirect3DDevice9 *dev = NULL;
        hr = IDirect3D9_CreateDevice(d3d, 0, D3DDEVTYPE_HAL, hwnd, behav[i], &pp, &dev);
        L("CreateDevice(behavior %x, depth %u) 0x%08x", behav[i], pp.EnableAutoDepthStencil, hr);
        if (dev)
        {
            if (i == 0)
                draw_test(dev, "dev9");
            if (i == 2)
                query_tests(dev, "dev9z");
            IDirect3DDevice9_Release(dev);
        }
    }
    IDirect3D9_Release(d3d);

    /* Direct3D 9Ex, as DWM-era components use */
    typedef HRESULT(WINAPI * PFN_CREATE9EX)(UINT, IDirect3D9Ex **);
    PFN_CREATE9EX c9ex = (PFN_CREATE9EX)GetProcAddress(GetModuleHandleA("d3d9.dll"), "Direct3DCreate9Ex");
    IDirect3D9Ex *d3dex = NULL;
    hr = c9ex ? c9ex(D3D_SDK_VERSION, &d3dex) : E_NOTIMPL;
    L("Direct3DCreate9Ex 0x%08x", hr);
    if (d3dex)
    {
        D3DPRESENT_PARAMETERS pp = {0};
        pp.Windowed = TRUE;
        pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
        pp.BackBufferWidth = 64;
        pp.BackBufferHeight = 64;
        pp.hDeviceWindow = hwnd;
        IDirect3DDevice9Ex *dev = NULL;
        hr = IDirect3D9Ex_CreateDeviceEx(d3dex, 0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, NULL, &dev);
        L("CreateDeviceEx 0x%08x", hr);
        if (dev)
        {
            draw_test((IDirect3DDevice9 *)dev, "dev9ex");
            IDirect3DDevice9Ex_Release(dev);
        }
        IDirect3D9Ex_Release(d3dex);
    }
    L("done");
    CloseHandle(g_log);
    ExitProcess(0);
}
