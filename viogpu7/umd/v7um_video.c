/*
 * viogpu7um: video -- YUV surfaces and a DXVA2 video processor.
 *
 * The driver offers one DXVA2 video processor, the progressive device:
 * YUY2, UYVY and NV12 (or RGB) video in, X8R8G8B8 / A8R8G8B8 out, with
 * scaling, sub-rectangles, ProcAmp (brightness, contrast, hue, saturation)
 * and BT.601 / BT.709 color. With host rendering it is a shader on the
 * host GPU (v7_vg_video); otherwise the CPU does the same arithmetic.
 *
 * There is no DXVA decoding: a virtio GPU on a macOS host has no video
 * decoder to pass through (virgl's video support needs VA-API on a Linux
 * host), so players decode on the CPU and use this for color conversion
 * and scaling.
 *
 * The same conversion serves StretchRect from a YUV surface, and
 * ColorFill on one.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "v7um.h"

/* DXVADDI_VideoProcProgressiveDevice {5A54A0C9-C7EC-4BD9-8EDE-F3C75DC4393B} */
static const GUID g_progressive = {0x5a54a0c9, 0xc7ec, 0x4bd9, {0x8e, 0xde, 0xf3, 0xc7, 0x5d, 0xc4, 0x39, 0x3b}};

static const D3DDDIFORMAT g_vp_rt[] = {D3DDDIFMT_X8R8G8B8, D3DDDIFMT_A8R8G8B8};

static BOOL vp_input(D3DDDIFORMAT f)
{
    return V7VgIsVideo(f) || f == D3DDDIFMT_X8R8G8B8 || f == D3DDDIFMT_A8R8G8B8;
}

static float fx32(DXVADDI_FIXED32 v)
{
    return (float)v.Value + (float)v.Fraction * (1.0f / 65536.0f);
}

static DXVADDI_FIXED32 to_fx32(float f)
{
    DXVADDI_FIXED32 r;
    LONG v = (LONG)(f * 65536.0f + (f < 0 ? -0.5f : 0.5f));
    r.ll = v;
    return r;
}

/* ------------------------------------------------------------------ */
/* Color                                                               */
/* ------------------------------------------------------------------ */

/* The 3x4 matrix that turns (Y, U, V, 1), each 0..1 as stored, into RGB.
 * matrix: 1 BT.709, 2 BT.601, 3 SMPTE 240M; fullIn: the YUV uses 0..255;
 * limitedOut: the RGB uses 16..235. ProcAmp in DXVA units (NULL: none). */
void v7_yuv_matrix(UINT matrix, BOOL fullIn, BOOL limitedOut, const DXVADDI_PROCAMPVALUES *pa, float m[3][4])
{
    float kr = 0.299f, kb = 0.114f;
    if (matrix == 1)
    {
        kr = 0.2126f;
        kb = 0.0722f;
    }
    else if (matrix == 3)
    {
        kr = 0.212f;
        kb = 0.087f;
    }
    float kg = 1.0f - kr - kb;
    float rv = 2.0f * (1.0f - kr), bu = 2.0f * (1.0f - kb);
    float gu = -2.0f * kb * (1.0f - kb) / kg, gv = -2.0f * kr * (1.0f - kr) / kg;
    float ys = fullIn ? 1.0f : 255.0f / 219.0f, yo = fullIn ? 0.0f : 16.0f / 255.0f;
    float cs = fullIn ? 1.0f : 255.0f / 224.0f;
    float bright = 0.0f, contrast = 1.0f, hue = 0.0f, sat = 1.0f;
    if (pa)
    {
        bright = fx32(pa->Brightness) / 255.0f;
        contrast = fx32(pa->Contrast);
        hue = fx32(pa->Hue) * (3.14159265f / 180.0f);
        sat = fx32(pa->Saturation);
    }
    float ch = v7_cos(hue), sh = v7_sin(hue);
    /* Y' = a Y + a0; U' = uu U + uv V + u0; V' = vu U + vv V + v0 */
    float a = ys * contrast, a0 = -yo * ys * contrast + bright;
    float uu = sat * cs * ch, uv = sat * cs * sh, u0 = -0.5f * (uu + uv);
    float vu = -sat * cs * sh, vv = sat * cs * ch, v0 = -0.5f * (vu + vv);
    float r[3][4] = {
        {a, rv * vu, rv * vv, a0 + rv * v0},
        {a, gu * uu + gv * vu, gu * uv + gv * vv, a0 + gu * u0 + gv * v0},
        {a, bu * uu, bu * uv, a0 + bu * u0},
    };
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 4; k++)
        {
            float x = r[i][k];
            if (limitedOut)
                x = x * (219.0f / 255.0f) + (k == 3 ? 16.0f / 255.0f : 0.0f);
            m[i][k] = x;
        }
}

static void apply(const float m[3][4], float y, float u, float v, float o[3])
{
    for (int i = 0; i < 3; i++)
        o[i] = v7_sat(m[i][0] * y + m[i][1] * u + m[i][2] * v + m[i][3]);
}

/* RGB (0..1) to BT.601 limited-range Y, U, V bytes. */
static void rgb_to_yuv(const float c[4], BYTE *y, BYTE *u, BYTE *v)
{
    float r = v7_sat(c[0]), g = v7_sat(c[1]), b = v7_sat(c[2]);
    *y = (BYTE)(16.0f + 219.0f * (0.299f * r + 0.587f * g + 0.114f * b) + 0.5f);
    *u = (BYTE)(128.0f + 224.0f * (-0.168736f * r - 0.331264f * g + 0.5f * b) + 0.5f);
    *v = (BYTE)(128.0f + 224.0f * (0.5f * r - 0.418688f * g - 0.081312f * b) + 0.5f);
}

/* ------------------------------------------------------------------ */
/* CPU paths                                                           */
/* ------------------------------------------------------------------ */

typedef struct YuvSrc
{
    const BYTE *P;
    UINT Pitch, W, H;
    D3DDDIFORMAT F;
} YuvSrc;

static float luma(const YuvSrc *s, int x, int y)
{
    x = v7_imin(v7_imax(x, 0), (int)s->W - 1);
    y = v7_imin(v7_imax(y, 0), (int)s->H - 1);
    const BYTE *row = s->P + (SIZE_T)y * s->Pitch;
    switch ((UINT)s->F)
    {
        case V7_FOURCC_YUY2: return row[x * 2] * (1.0f / 255.0f);
        case V7_FOURCC_UYVY: return row[x * 2 + 1] * (1.0f / 255.0f);
        default: return row[x] * (1.0f / 255.0f);
    }
}

static void chroma(const YuvSrc *s, int x, int y, float *u, float *v)
{
    int cw = (int)(s->W + 1) / 2, chh = s->F == (D3DDDIFORMAT)V7_FOURCC_NV12 ? (int)(s->H + 1) / 2 : (int)s->H;
    x = v7_imin(v7_imax(x, 0), cw - 1);
    y = v7_imin(v7_imax(y, 0), chh - 1);
    const BYTE *p;
    switch ((UINT)s->F)
    {
        case V7_FOURCC_YUY2:
            p = s->P + (SIZE_T)y * s->Pitch + x * 4;
            *u = p[1] * (1.0f / 255.0f);
            *v = p[3] * (1.0f / 255.0f);
            break;
        case V7_FOURCC_UYVY:
            p = s->P + (SIZE_T)y * s->Pitch + x * 4;
            *u = p[0] * (1.0f / 255.0f);
            *v = p[2] * (1.0f / 255.0f);
            break;
        default: /* NV12 */
            p = s->P + (SIZE_T)(s->H + y) * s->Pitch + x * 2;
            *u = p[0] * (1.0f / 255.0f);
            *v = p[1] * (1.0f / 255.0f);
            break;
    }
}

/* Bilinear Y, U and V at a source position in luma pixels (centers at +0.5). */
static void sample_yuv(const YuvSrc *s, float sx, float sy, float *y, float *u, float *v)
{
    float px = sx - 0.5f, py = sy - 0.5f;
    float fx = px - v7_floor(px), fy = py - v7_floor(py);
    int x0 = (int)v7_floor(px), y0 = (int)v7_floor(py);
    float t = luma(s, x0, y0) + (luma(s, x0 + 1, y0) - luma(s, x0, y0)) * fx;
    float b = luma(s, x0, y0 + 1) + (luma(s, x0 + 1, y0 + 1) - luma(s, x0, y0 + 1)) * fx;
    *y = t + (b - t) * fy;
    float cx = sx * 0.5f - 0.5f, cy = s->F == (D3DDDIFORMAT)V7_FOURCC_NV12 ? sy * 0.5f - 0.5f : sy - 0.5f;
    fx = cx - v7_floor(cx);
    fy = cy - v7_floor(cy);
    x0 = (int)v7_floor(cx);
    y0 = (int)v7_floor(cy);
    float u00, v00, u10, v10, u01, v01, u11, v11;
    chroma(s, x0, y0, &u00, &v00);
    chroma(s, x0 + 1, y0, &u10, &v10);
    chroma(s, x0, y0 + 1, &u01, &v01);
    chroma(s, x0 + 1, y0 + 1, &u11, &v11);
    t = u00 + (u10 - u00) * fx;
    b = u01 + (u11 - u01) * fx;
    *u = t + (b - t) * fy;
    t = v00 + (v10 - v00) * fx;
    b = v01 + (v11 - v01) * fx;
    *v = t + (b - t) * fy;
}

static BOOL clip_rect(RECT *r, const RECT *c)
{
    r->left = v7_imax(r->left, c->left);
    r->top = v7_imax(r->top, c->top);
    r->right = v7_imin(r->right, c->right);
    r->bottom = v7_imin(r->bottom, c->bottom);
    return r->left < r->right && r->top < r->bottom;
}

static void cpu_video(V7Device *dev, V7Resource *src, UINT srcSub, const RECT *sr, V7Resource *dst, UINT dstSub,
                      const RECT *dr, const RECT *clip, const float m[3][4], float alpha, const float *background)
{
    if (dstSub >= dst->SurfCount || srcSub >= src->SurfCount)
        return;
    V7Surf *ds = &dst->Surf[dstSub], *ss = &src->Surf[srcSub];
    BYTE *dp = v7_surf_ptr(dev, dst, dstSub);
    const BYTE *sp = v7_surf_ptr(dev, src, srcSub);
    if (!dp || !sp)
        return;
    RECT bounds = {0, 0, (LONG)ds->Width, (LONG)ds->Height};
    RECT c = *clip;
    if (!clip_rect(&c, &bounds))
        return;
    if (background)
    {
        float bg[4] = {background[0], background[1], background[2], background[3]};
        v7_fill_rect(dev, dst, dstSub, &c, bg);
    }
    RECT d = *dr;
    if (!clip_rect(&d, &c))
        return;
    YuvSrc s = {sp, ss->Pitch, ss->Width, ss->Height, src->Format};
    float sw = (float)(sr->right - sr->left), sh = (float)(sr->bottom - sr->top);
    float dw = (float)(dr->right - dr->left), dh = (float)(dr->bottom - dr->top);
    if (dw <= 0 || dh <= 0)
        return;
    for (LONG y = d.top; y < d.bottom; y++)
    {
        BYTE *row = dp + (SIZE_T)y * ds->Pitch;
        float sy = (float)sr->top + ((float)(y - dr->top) + 0.5f) * sh / dh;
        for (LONG x = d.left; x < d.right; x++)
        {
            float sx = (float)sr->left + ((float)(x - dr->left) + 0.5f) * sw / dw;
            float Y, U, V, o[4];
            sample_yuv(&s, sx, sy, &Y, &U, &V);
            apply(m, Y, U, V, o);
            o[3] = alpha;
            v7_store_pixel(dst->Format, row, x, o);
        }
    }
}

static void video_or_cpu(V7Device *dev, V7Resource *src, UINT srcSub, const RECT *sr, V7Resource *dst, UINT dstSub,
                         const RECT *dr, const RECT *clip, const float m[3][4], float alpha, const float *background)
{
    if (dev->Vg && v7_vg_video(dev, src, srcSub, sr, dst, dstSub, dr, clip, m, alpha, background) == S_OK)
        return;
    cpu_video(dev, src, srcSub, sr, dst, dstSub, dr, clip, m, alpha, background);
}

/* StretchRect involving a YUV surface: YUV -> RGB is converted (BT.601,
 * studio range), YUV -> the same YUV format copied. TRUE if handled. */
BOOL v7_video_blt(V7Device *dev, V7Resource *src, UINT srcSub, const RECT *sr, V7Resource *dst, UINT dstSub,
                  const RECT *dr)
{
    if (!src || !dst || (!V7VgIsVideo(src->Format) && !V7VgIsVideo(dst->Format)))
        return FALSE;
    if (V7VgIsVideo(src->Format) && !V7VgIsVideo(dst->Format))
    {
        float m[3][4];
        v7_yuv_matrix(2, FALSE, FALSE, NULL, m);
        video_or_cpu(dev, src, srcSub, sr, dst, dstSub, dr, dr, m, 1.0f, NULL);
        return TRUE;
    }
    if (src->Format == dst->Format && srcSub < src->SurfCount && dstSub < dst->SurfCount &&
        sr->right - sr->left == dr->right - dr->left && sr->bottom - sr->top == dr->bottom - dr->top)
    {
        /* same format and size: rows of each plane (even positions) */
        V7Surf *ss = &src->Surf[srcSub], *ds = &dst->Surf[dstSub];
        const BYTE *sp = v7_surf_ptr(dev, src, srcSub);
        BYTE *dp = v7_surf_ptr(dev, dst, dstSub);
        if (!sp || !dp)
            return TRUE;
        RECT s = *sr, d = *dr;
        s.left &= ~1;
        d.left &= ~1;
        int w = v7_imin(s.right - s.left, d.right - d.left), h = s.bottom - s.top;
        w = v7_imin(w, v7_imin((int)ss->Width - s.left, (int)ds->Width - d.left));
        h = v7_imin(h, v7_imin((int)ss->Height - s.top, (int)ds->Height - d.top));
        if (w <= 0 || h <= 0 || s.top < 0 || d.top < 0)
            return TRUE;
        BOOL nv12 = src->Format == (D3DDDIFORMAT)V7_FOURCC_NV12;
        int bpp = nv12 ? 1 : 2;
        for (int y = 0; y < h; y++)
            memmove(dp + (SIZE_T)(d.top + y) * ds->Pitch + (SIZE_T)d.left * bpp,
                    sp + (SIZE_T)(s.top + y) * ss->Pitch + (SIZE_T)s.left * bpp, (SIZE_T)w * bpp);
        if (nv12)
            for (int y = 0; y < (h + 1) / 2; y++)
                memmove(dp + (SIZE_T)(ds->Height + d.top / 2 + y) * ds->Pitch + d.left,
                        sp + (SIZE_T)(ss->Height + s.top / 2 + y) * ss->Pitch + s.left, (SIZE_T)w);
        return TRUE;
    }
    V7LOG(dev, "video blt %x -> %x not supported", src->Format, dst->Format);
    return TRUE;
}

/* ColorFill of a YUV surface. TRUE if handled. */
BOOL v7_video_fill(V7Device *dev, V7Resource *res, UINT sub, const RECT *rc, const float color[4])
{
    if (!res || !V7VgIsVideo(res->Format))
        return FALSE;
    if (sub >= res->SurfCount)
        return TRUE;
    V7Surf *s = &res->Surf[sub];
    BYTE *p = v7_surf_ptr(dev, res, sub);
    if (!p)
        return TRUE;
    RECT r = *rc, b = {0, 0, (LONG)s->Width, (LONG)s->Height};
    if (!clip_rect(&r, &b))
        return TRUE;
    BYTE y, u, v;
    rgb_to_yuv(color, &y, &u, &v);
    r.left &= ~1;
    for (LONG yy = r.top; yy < r.bottom; yy++)
    {
        BYTE *row = p + (SIZE_T)yy * s->Pitch;
        switch ((UINT)res->Format)
        {
            case V7_FOURCC_YUY2:
                for (LONG x = r.left / 2; x < (r.right + 1) / 2; x++)
                {
                    row[x * 4 + 0] = y;
                    row[x * 4 + 1] = u;
                    row[x * 4 + 2] = y;
                    row[x * 4 + 3] = v;
                }
                break;
            case V7_FOURCC_UYVY:
                for (LONG x = r.left / 2; x < (r.right + 1) / 2; x++)
                {
                    row[x * 4 + 0] = u;
                    row[x * 4 + 1] = y;
                    row[x * 4 + 2] = v;
                    row[x * 4 + 3] = y;
                }
                break;
            default:
                memset(row + r.left, y, (SIZE_T)(r.right - r.left));
                if (!(yy & 1) || yy == r.top)
                {
                    BYTE *c = p + (SIZE_T)(s->Height + yy / 2) * s->Pitch;
                    for (LONG x = r.left / 2; x < (r.right + 1) / 2; x++)
                    {
                        c[x * 2] = u;
                        c[x * 2 + 1] = v;
                    }
                }
                break;
        }
    }
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Capabilities                                                        */
/* ------------------------------------------------------------------ */

/* The video GetCaps queries; FALSE for the others. */
BOOL v7_video_caps(const D3DDDIARG_GETCAPS *p)
{
    switch (p->Type)
    {
        case D3DDDICAPS_GETDECODEGUIDCOUNT:
        case D3DDDICAPS_GETDECODERTFORMATCOUNT:
        case D3DDDICAPS_GETDECODECOMPRESSEDBUFFERINFOCOUNT:
        case D3DDDICAPS_GETDECODECONFIGURATIONCOUNT:
        case D3DDDICAPS_GETVIDEOPROCESSORRTSUBSTREAMFORMATCOUNT:
        case D3DDDICAPS_GETEXTENSIONGUIDCOUNT:
            if (p->pData && p->DataSize >= sizeof(UINT))
                *(UINT *)p->pData = 0;
            return TRUE;
        case D3DDDICAPS_GETVIDEOPROCESSORDEVICEGUIDCOUNT:
        {
            const DXVADDI_VIDEODESC *d = (const DXVADDI_VIDEODESC *)p->pInfo;
            if (p->pData && p->DataSize >= sizeof(UINT))
                *(UINT *)p->pData = (!d || vp_input(d->Format)) ? 1 : 0;
            return TRUE;
        }
        case D3DDDICAPS_GETVIDEOPROCESSORDEVICEGUIDS:
            if (p->pData && p->DataSize >= sizeof(GUID))
                memcpy(p->pData, &g_progressive, sizeof(GUID));
            return TRUE;
        case D3DDDICAPS_GETVIDEOPROCESSORRTFORMATCOUNT:
            if (p->pData && p->DataSize >= sizeof(UINT))
                *(UINT *)p->pData = sizeof(g_vp_rt) / sizeof(g_vp_rt[0]);
            return TRUE;
        case D3DDDICAPS_GETVIDEOPROCESSORRTFORMATS:
            if (p->pData)
                memcpy(p->pData, g_vp_rt, v7_imin((int)p->DataSize, (int)sizeof(g_vp_rt)));
            return TRUE;
        case D3DDDICAPS_GETVIDEOPROCESSORCAPS:
            if (p->pData && p->DataSize >= sizeof(DXVADDI_VIDEOPROCESSORCAPS))
            {
                DXVADDI_VIDEOPROCESSORCAPS *c = (DXVADDI_VIDEOPROCESSORCAPS *)p->pData;
                memset(c, 0, sizeof(*c));
                c->InputPool = D3DDDIPOOL_VIDEOMEMORY;
                c->OutputFormat = D3DDDIFMT_X8R8G8B8;
                c->DeinterlaceTechnology = DXVADDI_DEINTERLACETECH_UNKNOWN;
                c->ProcAmpControlCaps = DXVADDI_PROCAMP_BRIGHTNESS | DXVADDI_PROCAMP_CONTRAST | DXVADDI_PROCAMP_HUE |
                                        DXVADDI_PROCAMP_SATURATION;
                c->VideoProcessorOperations = DXVADDI_VIDEOPROCESS_YUV2RGB | DXVADDI_VIDEOPROCESS_STRETCHX |
                                              DXVADDI_VIDEOPROCESS_STRETCHY | DXVADDI_VIDEOPROCESS_SUBRECTS |
                                              DXVADDI_VIDEOPROCESS_YUV2RGBEXTENDED;
            }
            return TRUE;
        case D3DDDICAPS_GETPROCAMPRANGE:
            if (p->pData && p->pInfo && p->DataSize >= sizeof(DXVADDI_VALUERANGE))
            {
                const DXVADDI_QUERYPROCAMPINPUT *q = (const DXVADDI_QUERYPROCAMPINPUT *)p->pInfo;
                DXVADDI_VALUERANGE *r = (DXVADDI_VALUERANGE *)p->pData;
                switch (q->ProcAmpCap)
                {
                    case DXVADDI_PROCAMP_BRIGHTNESS:
                        r->MinValue = to_fx32(-100.0f);
                        r->MaxValue = to_fx32(100.0f);
                        r->DefaultValue = to_fx32(0.0f);
                        r->StepSize = to_fx32(1.0f);
                        break;
                    case DXVADDI_PROCAMP_HUE:
                        r->MinValue = to_fx32(-180.0f);
                        r->MaxValue = to_fx32(180.0f);
                        r->DefaultValue = to_fx32(0.0f);
                        r->StepSize = to_fx32(1.0f);
                        break;
                    case DXVADDI_PROCAMP_CONTRAST:
                    case DXVADDI_PROCAMP_SATURATION:
                        r->MinValue = to_fx32(0.0f);
                        r->MaxValue = to_fx32(10.0f);
                        r->DefaultValue = to_fx32(1.0f);
                        r->StepSize = to_fx32(0.01f);
                        break;
                    default:
                        return TRUE;
                }
            }
            return TRUE;
        case D3DDDICAPS_GETDECODEGUIDS:
        case D3DDDICAPS_GETDECODERTFORMATS:
        case D3DDDICAPS_GETDECODECOMPRESSEDBUFFERINFO:
        case D3DDDICAPS_GETDECODECONFIGURATIONS:
        case D3DDDICAPS_GETVIDEOPROCESSORRTSUBSTREAMFORMATS:
        case D3DDDICAPS_FILTERPROPERTYRANGE:
        case D3DDDICAPS_GETEXTENSIONGUIDS:
        case D3DDDICAPS_GETEXTENSIONCAPS:
            return TRUE; /* nothing (GetCaps zeroed pData) */
        default:
            return FALSE;
    }
}

/* ------------------------------------------------------------------ */
/* The video processor device                                          */
/* ------------------------------------------------------------------ */

typedef struct V7VideoProc
{
    DXVADDI_VIDEODESC Desc;
    D3DDDIFORMAT RTFormat;
    HANDLE hRT;
    UINT RTSub;
} V7VideoProc;

static HRESULT APIENTRY CreateVideoProcessDevice(HANDLE hDevice, D3DDDIARG_CREATEVIDEOPROCESSDEVICE *p)
{
    V7Device *dev = (V7Device *)hDevice;
    if (!p->pVideoProcGuid || memcmp(p->pVideoProcGuid, &g_progressive, sizeof(GUID)) || !vp_input(p->VideoDesc.Format))
        return E_INVALIDARG;
    V7VideoProc *vp = (V7VideoProc *)v7_alloc(sizeof(V7VideoProc));
    if (!vp)
        return E_OUTOFMEMORY;
    vp->Desc = p->VideoDesc;
    vp->RTFormat = p->RenderTargetFormat;
    p->hVideoProcess = vp;
    V7DBG(dev, "video processor %p: %ux%u format %x -> %x", vp, p->VideoDesc.SampleWidth, p->VideoDesc.SampleHeight,
          p->VideoDesc.Format, p->RenderTargetFormat);
    return S_OK;
}

static HRESULT APIENTRY DestroyVideoProcessDevice(HANDLE hDevice, HANDLE hVideoProcessor)
{
    (void)hDevice;
    v7_free(hVideoProcessor);
    return S_OK;
}

static HRESULT APIENTRY VideoProcessBeginFrame(HANDLE hDevice, HANDLE hVideoProcess)
{
    (void)hDevice;
    (void)hVideoProcess;
    return S_OK;
}

static HRESULT APIENTRY VideoProcessEndFrame(HANDLE hDevice, D3DDDIARG_VIDEOPROCESSENDFRAME *p)
{
    (void)hDevice;
    if (p->pHandleComplete)
        *p->pHandleComplete = NULL;
    return S_OK;
}

static HRESULT APIENTRY SetVideoProcessRenderTarget(HANDLE hDevice, CONST D3DDDIARG_SETVIDEOPROCESSRENDERTARGET *p)
{
    (void)hDevice;
    V7VideoProc *vp = (V7VideoProc *)p->hVideoProcess;
    vp->hRT = p->hRenderTarget;
    vp->RTSub = p->SubResourceIndex;
    return S_OK;
}

static HRESULT APIENTRY VideoProcessBlt(HANDLE hDevice, CONST D3DDDIARG_VIDEOPROCESSBLT *p)
{
    V7Device *dev = (V7Device *)hDevice;
    V7VideoProc *vp = (V7VideoProc *)p->hVideoProcess;
    V7Resource *rt = (V7Resource *)vp->hRT;
    if (!rt || vp->RTSub >= rt->SurfCount)
        return E_INVALIDARG;

    /* the output's color space: 16-235 RGB only when asked for */
    BOOL limitedOut = p->DestFormat.NominalRange == 2 /* 16_235 */;
    /* the background, a studio-range BT.601/709 YCbCr color (16 bits a channel) */
    float bg[4], m[3][4];
    v7_yuv_matrix(p->DestFormat.VideoTransferMatrix == 1 ? 1 : 2, FALSE, limitedOut, NULL, m);
    {
        float o[3];
        apply(m, p->BackgroundColor.Y / 65535.0f, p->BackgroundColor.Cb / 65535.0f, p->BackgroundColor.Cr / 65535.0f,
              o);
        bg[0] = o[0];
        bg[1] = o[1];
        bg[2] = o[2];
        bg[3] = p->BackgroundColor.Alpha / 65535.0f;
    }
    float alpha = v7_sat(fx32(p->Alpha));
    if (!p->NumSrcSurfaces || !p->pSrcSurfaces)
    {
        float black[4] = {bg[0], bg[1], bg[2], bg[3]};
        v7_fill_rect(dev, rt, vp->RTSub, &p->TargetRect, black);
        return S_OK;
    }
    /* the video is the first sample (no reference frames, no substreams) */
    const DXVADDI_VIDEOSAMPLE *s = &p->pSrcSurfaces[0];
    V7Resource *src = (V7Resource *)s->SrcResource;
    if (!src || s->SrcSubResourceIndex >= src->SurfCount)
        return E_INVALIDARG;
    BOOL covers = s->DstRect.left <= p->TargetRect.left && s->DstRect.top <= p->TargetRect.top &&
                  s->DstRect.right >= p->TargetRect.right && s->DstRect.bottom >= p->TargetRect.bottom;
    if (!V7VgIsVideo(src->Format))
    {
        /* RGB video: a stretch */
        if (!covers)
            v7_fill_rect(dev, rt, vp->RTSub, &p->TargetRect, bg);
        RECT d = s->DstRect;
        if (clip_rect(&d, &p->TargetRect))
        {
            if (!dev->Vg || v7_vg_blt(dev, src, s->SrcSubResourceIndex, &s->SrcRect, rt, vp->RTSub, &s->DstRect, TRUE) != S_OK)
                v7_blt(dev, src, s->SrcSubResourceIndex, &s->SrcRect, rt, vp->RTSub, &s->DstRect, TRUE, FALSE, FALSE,
                       NULL);
        }
        return S_OK;
    }
    UINT matrix = s->SampleFormat.VideoTransferMatrix;
    if (matrix == 0 || matrix > 3)
        matrix = vp->Desc.SampleHeight >= 720 ? 1 : 2;
    BOOL fullIn = s->SampleFormat.NominalRange == 1 /* 0_255 */;
    v7_yuv_matrix(matrix, fullIn, limitedOut, &p->ProcAmpValues, m);
    video_or_cpu(dev, src, s->SrcSubResourceIndex, &s->SrcRect, rt, vp->RTSub, &s->DstRect, &p->TargetRect, m,
                 alpha, covers ? NULL : bg);
    return S_OK;
}

void v7_video_funcs(D3DDDI_DEVICEFUNCS *f)
{
    f->pfnCreateVideoProcessDevice = CreateVideoProcessDevice;
    f->pfnDestroyVideoProcessDevice = DestroyVideoProcessDevice;
    f->pfnVideoProcessBeginFrame = VideoProcessBeginFrame;
    f->pfnVideoProcessEndFrame = VideoProcessEndFrame;
    f->pfnSetVideoProcessRenderTarget = SetVideoProcessRenderTarget;
    f->pfnVideoProcessBlt = VideoProcessBlt;
}
