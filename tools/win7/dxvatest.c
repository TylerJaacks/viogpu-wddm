/*
 * dxvatest.exe -- checks YUV surfaces and the DXVA2 video processor on the
 * guest's adapter: the video processor GUIDs DXVA2 reports for YUY2 and
 * NV12, then for each format a 64x64 surface with a known pattern
 * (left half one color, right half another) is converted and scaled to a
 * 128x128 X8R8G8B8 render target, once by IDirectXVideoProcessor::
 * VideoProcessBlt and once by StretchRect, and pixels are checked.
 * Logs to logs\dxvatest.log next to the executable. No C runtime.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#define INITGUID
#include <windows.h>
#include <d3d9.h>
#include <dxva2api.h>

int _fltused = 0;
#pragma function(memset, memcpy)
void *__cdecl memset(void *d, int c, size_t n) { __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory"); return d; }
void *__cdecl memcpy(void *d, const void *s, size_t n) { __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory"); return d; }

static HANDLE g_log;
static int g_wrong;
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

/* Within a few steps per channel: conversion rounding and filtering. */
static void check(const char *what, DWORD got, DWORD expect)
{
    int bad = 0;
    for (int s = 0; s < 24; s += 8)
    {
        int a = (got >> s) & 255, b = (expect >> s) & 255;
        if (a - b > 6 || b - a > 6)
            bad = 1;
    }
    g_wrong += bad;
    L("%s: %08x expect ~%08x -> %s", what, got & 0xFFFFFF, expect & 0xFFFFFF, bad ? "WRONG" : "ok");
}

/* Studio-range BT.601: red (81, 90, 240), blue (41, 240, 110) */
#define RED_Y 81
#define RED_U 90
#define RED_V 240
#define BLUE_Y 41
#define BLUE_U 240
#define BLUE_V 110

static void fill_yuv(IDirect3DSurface9 *s, D3DFORMAT f, int w, int h)
{
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DSurface9_LockRect(s, &lr, NULL, 0)))
    {
        L("LockRect failed");
        return;
    }
    BYTE *p = (BYTE *)lr.pBits;
    for (int y = 0; y < h; y++)
    {
        BYTE *row = p + y * lr.Pitch;
        for (int x = 0; x < w; x += 2)
        {
            int red = x < w / 2;
            BYTE Y = red ? RED_Y : BLUE_Y, U = red ? RED_U : BLUE_U, V = red ? RED_V : BLUE_V;
            if (f == (D3DFORMAT)MAKEFOURCC('Y', 'U', 'Y', '2'))
            {
                row[x * 2] = Y; row[x * 2 + 1] = U; row[x * 2 + 2] = Y; row[x * 2 + 3] = V;
            }
            else if (f == (D3DFORMAT)MAKEFOURCC('U', 'Y', 'V', 'Y'))
            {
                row[x * 2] = U; row[x * 2 + 1] = Y; row[x * 2 + 2] = V; row[x * 2 + 3] = Y;
            }
            else /* NV12 */
            {
                row[x] = Y; row[x + 1] = Y;
                if (!(y & 1))
                {
                    BYTE *c = p + (h + y / 2) * lr.Pitch;
                    c[x] = U; c[x + 1] = V;
                }
            }
        }
    }
    IDirect3DSurface9_UnlockRect(s);
}

static void read_back(IDirect3DDevice9 *dev, IDirect3DSurface9 *rt, const char *what)
{
    IDirect3DSurface9 *sys = NULL;
    HRESULT hr = IDirect3DDevice9_CreateOffscreenPlainSurface(dev, 128, 128, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL);
    if (SUCCEEDED(hr))
        hr = IDirect3DDevice9_GetRenderTargetData(dev, rt, sys);
    if (FAILED(hr))
    {
        L("%s: readback 0x%08x", what, hr);
        g_wrong++;
        if (sys) IDirect3DSurface9_Release(sys);
        return;
    }
    D3DLOCKED_RECT lr;
    IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY);
    const BYTE *p = (const BYTE *)lr.pBits;
    char name[128];
    /* BT.601 studio range to full-range RGB: red ~ (255, 0, 0)... */
    wsprintfA(name, "%s left (20,64)", what);
    check(name, ((const DWORD *)(p + 64 * lr.Pitch))[20], 0xFE0000);
    wsprintfA(name, "%s right (108,64)", what);
    check(name, ((const DWORD *)(p + 64 * lr.Pitch))[108], 0x0000FE);
    IDirect3DSurface9_UnlockRect(sys);
    IDirect3DSurface9_Release(sys);
}

static void test_format(IDirect3DDevice9 *dev, IDirectXVideoProcessorService *svc, D3DFORMAT f, const char *name)
{
    L("--- %s", name);
    DXVA2_VideoDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.SampleWidth = 64;
    desc.SampleHeight = 64;
    desc.SampleFormat.SampleFormat = DXVA2_SampleProgressiveFrame;
    desc.SampleFormat.VideoTransferMatrix = DXVA2_VideoTransferMatrix_BT601;
    desc.SampleFormat.NominalRange = DXVA2_NominalRange_16_235;
    desc.Format = f;
    desc.InputSampleFreq.Numerator = desc.OutputFrameFreq.Numerator = 30;
    desc.InputSampleFreq.Denominator = desc.OutputFrameFreq.Denominator = 1;

    UINT n = 0;
    GUID *guids = NULL;
    HRESULT hr = svc ? IDirectXVideoProcessorService_GetVideoProcessorDeviceGuids(svc, &desc, &n, &guids) : E_FAIL;
    L("GetVideoProcessorDeviceGuids 0x%08x count %u", hr, n);
    BOOL hw = FALSE;
    for (UINT i = 0; i < n; i++)
    {
        L("  {%08x-%04x-%04x-...}%s", guids[i].Data1, guids[i].Data2, guids[i].Data3,
          IsEqualGUID(&guids[i], &DXVA2_VideoProcProgressiveDevice) ? " progressive (driver)" :
          IsEqualGUID(&guids[i], &DXVA2_VideoProcSoftwareDevice) ? " software (dxva2.dll)" : "");
        if (IsEqualGUID(&guids[i], &DXVA2_VideoProcProgressiveDevice))
            hw = TRUE;
    }
    if (guids)
        CoTaskMemFree(guids);

    IDirect3DSurface9 *rt = NULL;
    hr = IDirect3DDevice9_CreateRenderTarget(dev, 128, 128, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, NULL);
    if (FAILED(hr))
    {
        L("CreateRenderTarget 0x%08x", hr);
        g_wrong++;
        return;
    }

    if (svc && hw)
    {
        DXVA2_VideoProcessorCaps caps;
        hr = IDirectXVideoProcessorService_GetVideoProcessorCaps(svc, &DXVA2_VideoProcProgressiveDevice, &desc,
                                                                  D3DFMT_X8R8G8B8, &caps);
        L("GetVideoProcessorCaps 0x%08x pool %u ops %x procamp %x", hr, caps.InputPool, caps.VideoProcessorOperations,
          caps.ProcAmpControlCaps);
        IDirect3DSurface9 *vs = NULL;
        hr = IDirectXVideoProcessorService_CreateSurface(svc, 64, 64, 0, f, D3DPOOL_DEFAULT, 0,
                                                         DXVA2_VideoProcessorRenderTarget, &vs, NULL);
        L("CreateSurface(%s) 0x%08x", name, hr);
        IDirectXVideoProcessor *vp = NULL;
        hr = IDirectXVideoProcessorService_CreateVideoProcessor(svc, &DXVA2_VideoProcProgressiveDevice, &desc,
                                                                D3DFMT_X8R8G8B8, 0, &vp);
        L("CreateVideoProcessor 0x%08x", hr);
        if (vs && vp)
        {
            fill_yuv(vs, f, 64, 64);
            DXVA2_VideoProcessBltParams bp;
            memset(&bp, 0, sizeof(bp));
            bp.TargetFrame = 0;
            SetRect(&bp.TargetRect, 0, 0, 128, 128);
            bp.BackgroundColor.Y = 0x1000;
            bp.BackgroundColor.Cb = 0x8000;
            bp.BackgroundColor.Cr = 0x8000;
            bp.BackgroundColor.Alpha = 0xFFFF;
            bp.DestFormat.SampleFormat = DXVA2_SampleProgressiveFrame;
            bp.DestFormat.NominalRange = DXVA2_NominalRange_0_255;
            bp.ProcAmpValues.Contrast.Value = 1;
            bp.ProcAmpValues.Saturation.Value = 1;
            bp.Alpha.Value = 1;
            DXVA2_VideoSample s;
            memset(&s, 0, sizeof(s));
            s.End = 333333;
            s.SampleFormat = desc.SampleFormat;
            s.SrcSurface = vs;
            SetRect(&s.SrcRect, 0, 0, 64, 64);
            SetRect(&s.DstRect, 0, 0, 128, 128);
            s.PlanarAlpha.Value = 1;
            hr = IDirectXVideoProcessor_VideoProcessBlt(vp, rt, &bp, &s, 1, NULL);
            L("VideoProcessBlt 0x%08x", hr);
            char what[64];
            wsprintfA(what, "VideoProcessBlt %s", name);
            read_back(dev, rt, what);
        }
        else
            g_wrong++;
        if (vp) IDirectXVideoProcessor_Release(vp);
        if (vs) IDirect3DSurface9_Release(vs);
    }
    else
    {
        L("the driver's video processor is missing");
        g_wrong++;
    }

    /* StretchRect from a YUV offscreen plain surface */
    IDirect3DSurface9 *ps = NULL;
    hr = IDirect3DDevice9_CreateOffscreenPlainSurface(dev, 64, 64, f, D3DPOOL_DEFAULT, &ps, NULL);
    L("CreateOffscreenPlainSurface(%s) 0x%08x", name, hr);
    if (ps)
    {
        fill_yuv(ps, f, 64, 64);
        IDirect3DDevice9_ColorFill(dev, rt, NULL, 0xFF00FF00);
        hr = IDirect3DDevice9_StretchRect(dev, ps, NULL, rt, NULL, D3DTEXF_LINEAR);
        L("StretchRect 0x%08x", hr);
        char what[64];
        wsprintfA(what, "StretchRect %s", name);
        read_back(dev, rt, what);
        IDirect3DSurface9_Release(ps);
    }
    IDirect3DSurface9_Release(rt);
}

void __cdecl entry(void)
{
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    while (n && path[n - 1] != '\\') n--;
    lstrcpyA(path + n, "logs\\dxvatest.log");
    g_log = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    CoInitializeEx(NULL, COINIT_MULTITHREADED);

    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "dxvatest";
    RegisterClassA(&wc);
    HWND hwnd = CreateWindowA("dxvatest", "dxvatest", WS_OVERLAPPEDWINDOW, 0, 0, 160, 160, NULL, NULL, wc.hInstance, NULL);

    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    D3DPRESENT_PARAMETERS pp;
    memset(&pp, 0, sizeof(pp));
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = 128;
    pp.BackBufferHeight = 128;
    pp.hDeviceWindow = hwnd;
    pp.Flags = D3DPRESENTFLAG_VIDEO;
    IDirect3DDevice9 *dev = NULL;
    HRESULT hr = d3d ? IDirect3D9_CreateDevice(d3d, 0, D3DDEVTYPE_HAL, hwnd,
                                               D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED |
                                                   D3DCREATE_FPU_PRESERVE, &pp, &dev) : E_FAIL;
    L("CreateDevice 0x%08x", hr);
    if (dev)
    {
        static const struct { D3DFORMAT f; const char *n; } fmts[] = {
            {(D3DFORMAT)MAKEFOURCC('Y', 'U', 'Y', '2'), "YUY2"},
            {(D3DFORMAT)MAKEFOURCC('U', 'Y', 'V', 'Y'), "UYVY"},
            {(D3DFORMAT)MAKEFOURCC('N', 'V', '1', '2'), "NV12"},
        };
        for (int i = 0; i < 3; i++)
        {
            hr = IDirect3D9_CheckDeviceFormatConversion(d3d, 0, D3DDEVTYPE_HAL, fmts[i].f, D3DFMT_X8R8G8B8);
            L("CheckDeviceFormatConversion(%s -> X8R8G8B8) 0x%08x", fmts[i].n, hr);
        }
        IDirectXVideoProcessorService *svc = NULL;
        hr = DXVA2CreateVideoService(dev, &IID_IDirectXVideoProcessorService, (void **)&svc);
        L("DXVA2CreateVideoService 0x%08x", hr);
        for (int i = 0; i < 3; i++)
            test_format(dev, svc, fmts[i].f, fmts[i].n);
        if (svc) IDirectXVideoProcessorService_Release(svc);
        IDirect3DDevice9_Release(dev);
    }
    if (d3d) IDirect3D9_Release(d3d);
    L("done: %d wrong", g_wrong);
    ExitProcess(0);
}
