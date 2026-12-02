/*
 * ddtest.exe -- checks the older DirectX APIs on the guest's adapter, which
 * Windows 7 runs on the same Direct3D 9 user-mode driver: DirectDraw 7
 * (surfaces, color-fill and copy blits, locks), Direct3D 7 (a HAL device:
 * clear and a draw) and Direct3D 8 (a HAL device: clear, draw, readback).
 * Every result is logged to logs\ddtest.log next to the executable, with
 * pixel checks marked ok or WRONG. No C runtime.
 *
 * The SDK has no d3d8.h any more; the few Direct3D 8 methods used are
 * called through their vtable slots (Microsoft's d3d8.h order).
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#define WIN32_LEAN_AND_MEAN
#define INITGUID
#include <windows.h>
#include <ddraw.h>
#include <d3d.h>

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

static void check(const char *what, DWORD got, DWORD expect)
{
    BOOL ok = TRUE; /* within 2 per color channel */
    for (int s = 0; s < 24; s += 8)
    {
        int d = (int)((got >> s) & 255) - (int)((expect >> s) & 255);
        if (d > 2 || d < -2)
            ok = FALSE;
    }
    L("%s: %08x expect %08x -> %s", what, got, expect, ok ? "ok" : "WRONG");
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }

/* The pixel at (x, y) of a DirectDraw surface (32 bpp). */
static DWORD dd_pixel(IDirectDrawSurface7 *s, int x, int y, HRESULT *hr)
{
    DDSURFACEDESC2 sd;
    memset(&sd, 0, sizeof(sd));
    sd.dwSize = sizeof(sd);
    *hr = IDirectDrawSurface7_Lock(s, NULL, &sd, DDLOCK_WAIT | DDLOCK_READONLY, NULL);
    if (FAILED(*hr))
        return 0xDEADBEEF;
    DWORD v = ((const DWORD *)((const BYTE *)sd.lpSurface + y * sd.lPitch))[x];
    IDirectDrawSurface7_Unlock(s, NULL);
    return v;
}

static IDirectDrawSurface7 *dd_offscreen(IDirectDraw7 *dd, DWORD caps, HRESULT *hr)
{
    DDSURFACEDESC2 sd;
    memset(&sd, 0, sizeof(sd));
    sd.dwSize = sizeof(sd);
    sd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    sd.dwWidth = 64;
    sd.dwHeight = 64;
    sd.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_VIDEOMEMORY | caps;
    sd.ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
    sd.ddpfPixelFormat.dwFlags = DDPF_RGB;
    sd.ddpfPixelFormat.dwRGBBitCount = 32;
    sd.ddpfPixelFormat.dwRBitMask = 0x00FF0000;
    sd.ddpfPixelFormat.dwGBitMask = 0x0000FF00;
    sd.ddpfPixelFormat.dwBBitMask = 0x000000FF;
    IDirectDrawSurface7 *s = NULL;
    *hr = IDirectDraw7_CreateSurface(dd, &sd, &s, NULL);
    return s;
}

static void ddraw_tests(HWND hwnd)
{
    IDirectDraw7 *dd = NULL;
    HRESULT hr = DirectDrawCreateEx(NULL, (void **)&dd, &IID_IDirectDraw7, NULL);
    L("DirectDrawCreateEx 0x%08x", hr);
    if (FAILED(hr))
        return;
    DDCAPS hal, hel;
    memset(&hal, 0, sizeof(hal));
    memset(&hel, 0, sizeof(hel));
    hal.dwSize = hel.dwSize = sizeof(DDCAPS);
    hr = IDirectDraw7_GetCaps(dd, &hal, &hel);
    L("GetCaps 0x%08x HAL caps %08x caps2 %08x vidmem %u", hr, hal.dwCaps, hal.dwCaps2, hal.dwVidMemTotal);
    hr = IDirectDraw7_SetCooperativeLevel(dd, hwnd, DDSCL_NORMAL);
    L("SetCooperativeLevel(NORMAL) 0x%08x", hr);

    DDSURFACEDESC2 pd;
    memset(&pd, 0, sizeof(pd));
    pd.dwSize = sizeof(pd);
    pd.dwFlags = DDSD_CAPS;
    pd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
    IDirectDrawSurface7 *primary = NULL;
    hr = IDirectDraw7_CreateSurface(dd, &pd, &primary, NULL);
    L("CreateSurface(primary) 0x%08x", hr);

    IDirectDrawSurface7 *a = dd_offscreen(dd, 0, &hr);
    L("CreateSurface(offscreen A) 0x%08x", hr);
    IDirectDrawSurface7 *b = dd_offscreen(dd, 0, &hr);
    L("CreateSurface(offscreen B) 0x%08x", hr);
    if (a && b)
    {
        DDBLTFX fx;
        memset(&fx, 0, sizeof(fx));
        fx.dwSize = sizeof(fx);
        fx.dwFillColor = 0x00FF8000;
        hr = IDirectDrawSurface7_Blt(a, NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
        L("Blt(colorfill A) 0x%08x", hr);
        check("ddraw colorfill A(5,5)", dd_pixel(a, 5, 5, &hr), 0x00FF8000);
        RECT src = {0, 0, 32, 32}, dst = {32, 32, 64, 64};
        fx.dwFillColor = 0x000000FF;
        IDirectDrawSurface7_Blt(b, NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
        hr = IDirectDrawSurface7_Blt(b, &dst, a, &src, DDBLT_WAIT, NULL);
        L("Blt(A -> B) 0x%08x", hr);
        check("ddraw copy B(40,40)", dd_pixel(b, 40, 40, &hr), 0x00FF8000);
        check("ddraw copy B(5,5)", dd_pixel(b, 5, 5, &hr), 0x000000FF);
        if (primary)
        {
            /* a windowed program blits to its client area through a clipper */
            IDirectDrawClipper *clip = NULL;
            hr = IDirectDraw7_CreateClipper(dd, 0, &clip, NULL);
            if (clip)
            {
                IDirectDrawClipper_SetHWnd(clip, 0, hwnd);
                IDirectDrawSurface7_SetClipper(primary, clip);
            }
            POINT o = {0, 0};
            ClientToScreen(hwnd, &o);
            RECT pr = {o.x, o.y, o.x + 64, o.y + 64};
            hr = IDirectDrawSurface7_Blt(primary, &pr, a, NULL, DDBLT_WAIT, NULL);
            L("Blt(A -> primary, clipped to the window) 0x%08x", hr);
            if (clip)
                IDirectDrawClipper_Release(clip);
        }
    }
    if (b) IDirectDrawSurface7_Release(b);

    /* Direct3D 7: a HAL device on a 3D-capable offscreen surface */
    IDirect3D7 *d3d = NULL;
    hr = IDirectDraw7_QueryInterface(dd, &IID_IDirect3D7, (void **)&d3d);
    L("QueryInterface(IDirect3D7) 0x%08x", hr);
    IDirectDrawSurface7 *rt = dd_offscreen(dd, DDSCAPS_3DDEVICE, &hr);
    L("CreateSurface(3D render target) 0x%08x", hr);
    if (d3d && rt)
    {
        IDirect3DDevice7 *dev = NULL;
        hr = IDirect3D7_CreateDevice(d3d, &IID_IDirect3DHALDevice, rt, &dev);
        L("IDirect3D7::CreateDevice(HAL) 0x%08x", hr);
        if (dev)
        {
            hr = IDirect3DDevice7_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF0000FF, 1.0f, 0);
            L("D3D7 Clear 0x%08x", hr);
            hr = IDirect3DDevice7_BeginScene(dev);
            struct { float x, y, z, rhw; DWORD c; } v[3] = {{0, 0, 0.5f, 1, 0xFFFF0000}, {64, 0, 0.5f, 1, 0xFFFF0000},
                                                            {0, 64, 0.5f, 1, 0xFFFF0000}};
            IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
            IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_LIGHTING, FALSE);
            hr = IDirect3DDevice7_DrawPrimitive(dev, D3DPT_TRIANGLELIST, D3DFVF_XYZRHW | D3DFVF_DIFFUSE, v, 3, 0);
            L("D3D7 DrawPrimitive 0x%08x", hr);
            IDirect3DDevice7_EndScene(dev);
            check("d3d7 draw (5,5)", dd_pixel(rt, 5, 5, &hr), 0xFFFF0000);
            check("d3d7 clear (60,60)", dd_pixel(rt, 60, 60, &hr), 0xFF0000FF);

            /* lit: a quad facing the viewer, a white directional light into
             * the screen, a red material with blue ambient (the T&L stage
             * through pfnSetLight / pfnSetMaterial) */
            {
                struct { float x, y, z, nx, ny, nz; } q[4] = {{-1, -1, 0.5f, 0, 0, -1}, {-1, 1, 0.5f, 0, 0, -1},
                                                              {1, -1, 0.5f, 0, 0, -1}, {1, 1, 0.5f, 0, 0, -1}};
                D3DMATERIAL7 m;
                memset(&m, 0, sizeof(m));
                m.diffuse.r = m.diffuse.a = 1;
                m.ambient.b = m.ambient.a = 1;
                D3DLIGHT7 l;
                memset(&l, 0, sizeof(l));
                l.dltType = D3DLIGHT_DIRECTIONAL;
                l.dcvDiffuse.r = l.dcvDiffuse.g = l.dcvDiffuse.b = l.dcvDiffuse.a = 1;
                l.dvDirection.z = 1;
                IDirect3DDevice7_SetMaterial(dev, &m);
                IDirect3DDevice7_SetLight(dev, 0, &l);
                IDirect3DDevice7_LightEnable(dev, 0, TRUE);
                IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_LIGHTING, TRUE);
                IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_AMBIENT, 0xFF404040);
                IDirect3DDevice7_Clear(dev, 0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
                IDirect3DDevice7_BeginScene(dev);
                hr = IDirect3DDevice7_DrawPrimitive(dev, D3DPT_TRIANGLESTRIP, D3DFVF_XYZ | D3DFVF_NORMAL, q, 4, 0);
                L("D3D7 DrawPrimitive(lit) 0x%08x", hr);
                IDirect3DDevice7_EndScene(dev);
                check("d3d7 lit (16,16)", dd_pixel(rt, 16, 16, &hr), 0xFFFF0040);
                IDirect3DDevice7_SetRenderState(dev, D3DRENDERSTATE_LIGHTING, FALSE);
            }
            IDirect3DDevice7_Release(dev);
        }
    }
    if (rt) IDirectDrawSurface7_Release(rt);
    if (d3d) IDirect3D7_Release(d3d);
    if (a) IDirectDrawSurface7_Release(a);
    if (primary) IDirectDrawSurface7_Release(primary);
    IDirectDraw7_Release(dd);
}

/* ---- Direct3D 8 through vtable slots ---- */
typedef struct
{
    UINT BackBufferWidth, BackBufferHeight, BackBufferFormat, BackBufferCount, MultiSampleType, SwapEffect;
    HWND hDeviceWindow;
    BOOL Windowed, EnableAutoDepthStencil;
    UINT AutoDepthStencilFormat;
    DWORD Flags;
    UINT FullScreen_RefreshRateInHz, FullScreen_PresentationInterval;
} PP8;
typedef struct { INT Pitch; void *pBits; } LOCKED_RECT8;
#define VT(obj, slot) ((*(void ***)(obj))[slot])
typedef ULONG(STDMETHODCALLTYPE *PFN_REL)(void *);
typedef HRESULT(STDMETHODCALLTYPE *PFN_CREATEDEV8)(void *, UINT, UINT, HWND, DWORD, PP8 *, void **);
typedef HRESULT(STDMETHODCALLTYPE *PFN_CLEAR8)(void *, DWORD, const void *, DWORD, DWORD, float, DWORD);
typedef HRESULT(STDMETHODCALLTYPE *PFN_VOID8)(void *);
typedef HRESULT(STDMETHODCALLTYPE *PFN_SETRS8)(void *, UINT, DWORD);
typedef HRESULT(STDMETHODCALLTYPE *PFN_SETVS8)(void *, DWORD);
typedef HRESULT(STDMETHODCALLTYPE *PFN_DRAWUP8)(void *, UINT, UINT, const void *, UINT);
typedef HRESULT(STDMETHODCALLTYPE *PFN_GETBB8)(void *, UINT, UINT, void **);
typedef HRESULT(STDMETHODCALLTYPE *PFN_IMG8)(void *, UINT, UINT, UINT, void **);
typedef HRESULT(STDMETHODCALLTYPE *PFN_COPY8)(void *, void *, const RECT *, UINT, void *, const POINT *);
typedef HRESULT(STDMETHODCALLTYPE *PFN_LOCK8)(void *, LOCKED_RECT8 *, const RECT *, DWORD);
typedef HRESULT(STDMETHODCALLTYPE *PFN_UNLOCK8)(void *);

static void d3d8_tests(HWND hwnd)
{
    HMODULE m = LoadLibraryA("d3d8.dll");
    void *(WINAPI *create)(UINT) = m ? (void *(WINAPI *)(UINT))GetProcAddress(m, "Direct3DCreate8") : NULL;
    void *d3d = create ? create(220 /* D3D_SDK_VERSION, DirectX 8.1 */) : NULL;
    L("Direct3DCreate8 %p", d3d);
    if (!d3d)
        return;
    PP8 pp;
    memset(&pp, 0, sizeof(pp));
    pp.BackBufferWidth = 64;
    pp.BackBufferHeight = 64;
    pp.BackBufferFormat = 22; /* X8R8G8B8 */
    pp.BackBufferCount = 1;
    pp.SwapEffect = 3; /* D3DSWAPEFFECT_COPY (Direct3D 8 numbering) */
    pp.hDeviceWindow = hwnd;
    pp.Windowed = TRUE;
    void *dev = NULL;
    HRESULT hr = ((PFN_CREATEDEV8)VT(d3d, 15))(d3d, 0, 1 /* HAL */, hwnd, 0x20 /* software VP */, &pp, &dev);
    L("IDirect3D8::CreateDevice(HAL) 0x%08x", hr);
    if (dev)
    {
        hr = ((PFN_CLEAR8)VT(dev, 36))(dev, 0, NULL, 1 /* TARGET */, 0xFF0000FF, 1.0f, 0);
        L("D3D8 Clear 0x%08x", hr);
        ((PFN_VOID8)VT(dev, 34))(dev);                       /* BeginScene */
        ((PFN_SETRS8)VT(dev, 50))(dev, 22 /* CULLMODE */, 1);
        ((PFN_SETRS8)VT(dev, 50))(dev, 137 /* LIGHTING */, 0);
        ((PFN_SETVS8)VT(dev, 76))(dev, 0x44 /* XYZRHW | DIFFUSE */);
        struct { float x, y, z, rhw; DWORD c; } v[3] = {{0, 0, 0.5f, 1, 0xFFFF0000}, {64, 0, 0.5f, 1, 0xFFFF0000},
                                                        {0, 64, 0.5f, 1, 0xFFFF0000}};
        hr = ((PFN_DRAWUP8)VT(dev, 72))(dev, 4 /* TRIANGLELIST */, 1, v, sizeof(v[0]));
        L("D3D8 DrawPrimitiveUP 0x%08x", hr);
        ((PFN_VOID8)VT(dev, 35))(dev); /* EndScene */
        void *bb = NULL, *img = NULL;
        hr = ((PFN_GETBB8)VT(dev, 16))(dev, 0, 0, &bb);
        L("D3D8 GetBackBuffer 0x%08x", hr);
        hr = ((PFN_IMG8)VT(dev, 27))(dev, 64, 64, 22, &img);
        L("D3D8 CreateImageSurface 0x%08x", hr);
        if (bb && img)
        {
            hr = ((PFN_COPY8)VT(dev, 28))(dev, bb, NULL, 0, img, NULL);
            L("D3D8 CopyRects 0x%08x", hr);
            LOCKED_RECT8 lr;
            hr = ((PFN_LOCK8)VT(img, 9))(img, &lr, NULL, 0x10 /* READONLY */);
            if (SUCCEEDED(hr))
            {
                check("d3d8 draw (5,5)", ((const DWORD *)((const BYTE *)lr.pBits + 5 * lr.Pitch))[5], 0xFFFF0000);
                check("d3d8 clear (60,60)", ((const DWORD *)((const BYTE *)lr.pBits + 60 * lr.Pitch))[60], 0xFF0000FF);
                ((PFN_UNLOCK8)VT(img, 10))(img);
            }
            else
                L("D3D8 LockRect 0x%08x", hr);
        }
        if (img) ((PFN_REL)VT(img, 2))(img);
        if (bb) ((PFN_REL)VT(bb, 2))(bb);
        ((PFN_REL)VT(dev, 2))(dev);
    }
    ((PFN_REL)VT(d3d, 2))(d3d);
}

void __cdecl entry(void)
{
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    while (n && path[n - 1] != '\\') n--;
    lstrcpyA(path + n, "logs\\ddtest.log");
    g_log = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);

    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "ddtest";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA("ddtest", "ddtest", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 120, 120, NULL, NULL,
                              wc.hInstance, NULL);
    L("--- DirectDraw 7 and Direct3D 7");
    ddraw_tests(hwnd);
    L("--- Direct3D 8");
    d3d8_tests(hwnd);
    L("done");
    ExitProcess(0);
}
