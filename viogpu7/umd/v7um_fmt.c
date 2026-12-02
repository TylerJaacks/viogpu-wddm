/*
 * viogpu7um: surface formats -- what the driver reports, how big a texel
 * is, and conversion between memory and float RGBA.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "v7um.h"

#define TEX (FORMATOP_TEXTURE | FORMATOP_CUBETEXTURE | FORMATOP_VOLUMETEXTURE | FORMATOP_OFFSCREENPLAIN)
#define MIPGEN FORMATOP_AUTOGENMIPMAP
#define RT (FORMATOP_OFFSCREEN_RENDERTARGET | FORMATOP_SAME_FORMAT_RENDERTARGET)
#define ZS (FORMATOP_ZSTENCIL | FORMATOP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH)
#define ARGB FORMATOP_MEMBEROFGROUP_ARGB
#define VTX FORMATOP_VERTEXTEXTURE

static const V7FormatInfo g_formats[] = {
    {D3DDDIFMT_X8R8G8B8, 4, FALSE, FALSE,
     TEX | RT | MIPGEN | ARGB | FORMATOP_DISPLAYMODE | FORMATOP_3DACCELERATION | FORMATOP_CONVERT_TO_ARGB |
         FORMATOP_SRGBREAD | FORMATOP_SRGBWRITE | VTX},
    {D3DDDIFMT_A8R8G8B8, 4, FALSE, FALSE,
     TEX | RT | MIPGEN | ARGB | FORMATOP_SAME_FORMAT_UP_TO_ALPHA_RENDERTARGET | FORMATOP_CONVERT_TO_ARGB |
         FORMATOP_SRGBREAD | FORMATOP_SRGBWRITE | VTX},
    {D3DDDIFMT_A8B8G8R8, 4, FALSE, FALSE, TEX | RT | MIPGEN | VTX | FORMATOP_SRGBREAD | FORMATOP_SRGBWRITE},
    {D3DDDIFMT_X8B8G8R8, 4, FALSE, FALSE, TEX | RT | MIPGEN | VTX},
    {D3DDDIFMT_R5G6B5, 2, FALSE, FALSE, TEX | RT | MIPGEN | ARGB | FORMATOP_CONVERT_TO_ARGB},
    {D3DDDIFMT_X1R5G5B5, 2, FALSE, FALSE, TEX | RT | MIPGEN | ARGB | FORMATOP_CONVERT_TO_ARGB},
    {D3DDDIFMT_A1R5G5B5, 2, FALSE, FALSE, TEX | RT | MIPGEN | ARGB | FORMATOP_CONVERT_TO_ARGB},
    /* Not in the ARGB group: the D3D9 runtime allows MEMBEROFGROUP_ARGB only on
     * display-capable formats and drops the whole HAL if any other has it. */
    {D3DDDIFMT_A4R4G4B4, 2, FALSE, FALSE, TEX | RT | MIPGEN | FORMATOP_CONVERT_TO_ARGB},
    {D3DDDIFMT_X4R4G4B4, 2, FALSE, FALSE, TEX | RT | MIPGEN},
    {D3DDDIFMT_A2R10G10B10, 4, FALSE, FALSE, TEX | RT | MIPGEN | ARGB | FORMATOP_CONVERT_TO_ARGB},
    {D3DDDIFMT_A2B10G10R10, 4, FALSE, FALSE, TEX | RT | MIPGEN},
    {D3DDDIFMT_G16R16, 4, FALSE, FALSE, TEX | RT | MIPGEN},
    {D3DDDIFMT_A16B16G16R16, 8, FALSE, FALSE, TEX | RT | MIPGEN},
    {D3DDDIFMT_A8, 1, FALSE, FALSE, TEX | RT | MIPGEN},
    {D3DDDIFMT_L8, 1, FALSE, FALSE, TEX | RT | MIPGEN},
    {D3DDDIFMT_A8L8, 2, FALSE, FALSE, TEX | MIPGEN},
    {D3DDDIFMT_A4L4, 1, FALSE, FALSE, TEX},
    {D3DDDIFMT_L16, 2, FALSE, FALSE, TEX | MIPGEN},
    {D3DDDIFMT_V8U8, 2, FALSE, FALSE, TEX | FORMATOP_BUMPMAP},
    {D3DDDIFMT_Q8W8V8U8, 4, FALSE, FALSE, TEX | FORMATOP_BUMPMAP},
    {D3DDDIFMT_V16U16, 4, FALSE, FALSE, TEX | FORMATOP_BUMPMAP},
    {D3DDDIFMT_X8L8V8U8, 4, FALSE, FALSE, TEX | FORMATOP_BUMPMAP},
    {D3DDDIFMT_R16F, 2, FALSE, FALSE, TEX | RT | VTX},
    {D3DDDIFMT_G16R16F, 4, FALSE, FALSE, TEX | RT | VTX},
    {D3DDDIFMT_A16B16G16R16F, 8, FALSE, FALSE, TEX | RT | VTX},
    {D3DDDIFMT_R32F, 4, FALSE, FALSE, TEX | RT | VTX},
    {D3DDDIFMT_G32R32F, 8, FALSE, FALSE, TEX | RT | VTX},
    {D3DDDIFMT_A32B32G32R32F, 16, FALSE, FALSE, TEX | RT | VTX},
    {D3DDDIFMT_DXT1, 8, TRUE, FALSE, TEX | FORMATOP_SRGBREAD},
    {D3DDDIFMT_DXT2, 16, TRUE, FALSE, TEX | FORMATOP_SRGBREAD},
    {D3DDDIFMT_DXT3, 16, TRUE, FALSE, TEX | FORMATOP_SRGBREAD},
    {D3DDDIFMT_DXT4, 16, TRUE, FALSE, TEX | FORMATOP_SRGBREAD},
    {D3DDDIFMT_DXT5, 16, TRUE, FALSE, TEX | FORMATOP_SRGBREAD},
    {D3DDDIFMT_D16, 2, FALSE, TRUE, ZS},
    {D3DDDIFMT_D16_LOCKABLE, 2, FALSE, TRUE, ZS},
    {D3DDDIFMT_D24S8, 4, FALSE, TRUE, ZS},
    {D3DDDIFMT_D24X8, 4, FALSE, TRUE, ZS},
    {D3DDDIFMT_D24X4S4, 4, FALSE, TRUE, ZS},
    {D3DDDIFMT_D32, 4, FALSE, TRUE, ZS},
    {D3DDDIFMT_D32F_LOCKABLE, 4, FALSE, TRUE, ZS},
    {D3DDDIFMT_D24FS8, 4, FALSE, TRUE, ZS},
    /* video: offscreen plain surfaces that StretchRect and the video
     * processor convert to RGB (v7um_video.c) */
    {(D3DDDIFORMAT)V7_FOURCC_YUY2, 2, FALSE, FALSE, FORMATOP_OFFSCREENPLAIN | FORMATOP_CONVERT_TO_ARGB},
    {(D3DDDIFORMAT)V7_FOURCC_UYVY, 2, FALSE, FALSE, FORMATOP_OFFSCREENPLAIN | FORMATOP_CONVERT_TO_ARGB},
    {(D3DDDIFORMAT)V7_FOURCC_NV12, 1, FALSE, FALSE, FORMATOP_OFFSCREENPLAIN | FORMATOP_CONVERT_TO_ARGB},
    {D3DDDIFMT_S8_LOCKABLE, 1, FALSE, TRUE, 0},
    {D3DDDIFMT_INDEX16, 2, FALSE, FALSE, 0},
    {D3DDDIFMT_INDEX32, 4, FALSE, FALSE, 0},
    {D3DDDIFMT_VERTEXDATA, 1, FALSE, FALSE, 0},
    {D3DDDIFMT_P8, 1, FALSE, FALSE, 0},
};

/* Formats GetCaps reports (the last few are not texture formats). */
#define V7_REPORTED (sizeof(g_formats) / sizeof(g_formats[0]) - 5)

const V7FormatInfo *v7_format_table(UINT *count)
{
    *count = (UINT)V7_REPORTED;
    return g_formats;
}

const V7FormatInfo *v7_format(D3DDDIFORMAT f)
{
    for (UINT i = 0; i < sizeof(g_formats) / sizeof(g_formats[0]); i++)
        if (g_formats[i].Format == f)
            return &g_formats[i];
    return NULL;
}

UINT v7_pitch(D3DDDIFORMAT f, UINT width)
{
    const V7FormatInfo *fi = v7_format(f);
    if (!fi)
        return width * 4;
    if (fi->Block)
        return ((width + 3) / 4) * fi->Bpp;
    if (f == (D3DDDIFORMAT)V7_FOURCC_YUY2 || f == (D3DDDIFORMAT)V7_FOURCC_UYVY)
        return ((width + 1) / 2) * 4;
    if (f == (D3DDDIFORMAT)V7_FOURCC_NV12)
        return (width + 1) & ~1u;
    return width * fi->Bpp;
}

UINT v7_rows(D3DDDIFORMAT f, UINT height)
{
    const V7FormatInfo *fi = v7_format(f);
    if (fi && fi->Block)
        return (height + 3) / 4;
    if (f == (D3DDDIFORMAT)V7_FOURCC_NV12)
        return height + (height + 1) / 2; /* the UV plane below the Y plane */
    return height;
}

/* ------------------------------------------------------------------ */

static __forceinline float u8(UINT v) { return (float)(v & 0xFF) * (1.0f / 255.0f); }
static __forceinline float s8(UINT v) { int x = (signed char)(v & 0xFF); return x == -128 ? -1.0f : (float)x * (1.0f / 127.0f); }
static __forceinline float s16(UINT v) { int x = (short)(v & 0xFFFF); return x == -32768 ? -1.0f : (float)x * (1.0f / 32767.0f); }
static __forceinline UINT to8(float v) { return (UINT)(v7_sat(v) * 255.0f + 0.5f); }
static __forceinline UINT ton(float v, UINT max) { return (UINT)(v7_sat(v) * (float)max + 0.5f); }

static void rgb565(UINT p, float o[4])
{
    o[0] = (float)((p >> 11) & 31) * (1.0f / 31.0f);
    o[1] = (float)((p >> 5) & 63) * (1.0f / 63.0f);
    o[2] = (float)(p & 31) * (1.0f / 31.0f);
    o[3] = 1.0f;
}

void v7_load_texel(D3DDDIFORMAT f, const BYTE *row, int x, float o[4])
{
    switch (f)
    {
        case D3DDDIFMT_A8R8G8B8:
        case D3DDDIFMT_X8R8G8B8:
            {
                UINT p = ((const UINT *)row)[x];
                o[0] = u8(p >> 16);
                o[1] = u8(p >> 8);
                o[2] = u8(p);
                o[3] = f == D3DDDIFMT_A8R8G8B8 ? u8(p >> 24) : 1.0f;
                return;
            }
        case D3DDDIFMT_A8B8G8R8:
        case D3DDDIFMT_X8B8G8R8:
            {
                UINT p = ((const UINT *)row)[x];
                o[0] = u8(p);
                o[1] = u8(p >> 8);
                o[2] = u8(p >> 16);
                o[3] = f == D3DDDIFMT_A8B8G8R8 ? u8(p >> 24) : 1.0f;
                return;
            }
        case D3DDDIFMT_R5G6B5:
            rgb565(((const USHORT *)row)[x], o);
            return;
        case D3DDDIFMT_X1R5G5B5:
        case D3DDDIFMT_A1R5G5B5:
            {
                UINT p = ((const USHORT *)row)[x];
                o[0] = (float)((p >> 10) & 31) * (1.0f / 31.0f);
                o[1] = (float)((p >> 5) & 31) * (1.0f / 31.0f);
                o[2] = (float)(p & 31) * (1.0f / 31.0f);
                o[3] = f == D3DDDIFMT_A1R5G5B5 ? (float)(p >> 15) : 1.0f;
                return;
            }
        case D3DDDIFMT_A4R4G4B4:
        case D3DDDIFMT_X4R4G4B4:
            {
                UINT p = ((const USHORT *)row)[x];
                o[0] = (float)((p >> 8) & 15) * (1.0f / 15.0f);
                o[1] = (float)((p >> 4) & 15) * (1.0f / 15.0f);
                o[2] = (float)(p & 15) * (1.0f / 15.0f);
                o[3] = f == D3DDDIFMT_A4R4G4B4 ? (float)((p >> 12) & 15) * (1.0f / 15.0f) : 1.0f;
                return;
            }
        case D3DDDIFMT_A2R10G10B10:
        case D3DDDIFMT_A2B10G10R10:
            {
                UINT p = ((const UINT *)row)[x];
                float a = (float)((p >> 20) & 1023) * (1.0f / 1023.0f);
                float b = (float)((p >> 10) & 1023) * (1.0f / 1023.0f);
                float c = (float)(p & 1023) * (1.0f / 1023.0f);
                if (f == D3DDDIFMT_A2R10G10B10)
                {
                    o[0] = a;
                    o[1] = b;
                    o[2] = c;
                }
                else
                {
                    o[0] = c;
                    o[1] = b;
                    o[2] = a;
                }
                o[3] = (float)(p >> 30) * (1.0f / 3.0f);
                return;
            }
        case D3DDDIFMT_G16R16:
            {
                UINT p = ((const UINT *)row)[x];
                o[0] = (float)(p & 0xFFFF) * (1.0f / 65535.0f);
                o[1] = (float)(p >> 16) * (1.0f / 65535.0f);
                o[2] = 1.0f;
                o[3] = 1.0f;
                return;
            }
        case D3DDDIFMT_A16B16G16R16:
            {
                const USHORT *p = (const USHORT *)row + 4 * x;
                for (int i = 0; i < 4; i++)
                    o[i] = (float)p[i] * (1.0f / 65535.0f);
                return;
            }
        case D3DDDIFMT_A8:
            o[0] = o[1] = o[2] = 0.0f;
            o[3] = u8(row[x]);
            return;
        case D3DDDIFMT_L8:
            o[0] = o[1] = o[2] = u8(row[x]);
            o[3] = 1.0f;
            return;
        case D3DDDIFMT_A8L8:
            {
                UINT p = ((const USHORT *)row)[x];
                o[0] = o[1] = o[2] = u8(p);
                o[3] = u8(p >> 8);
                return;
            }
        case D3DDDIFMT_A4L4:
            o[0] = o[1] = o[2] = (float)(row[x] & 15) * (1.0f / 15.0f);
            o[3] = (float)(row[x] >> 4) * (1.0f / 15.0f);
            return;
        case D3DDDIFMT_L16:
            o[0] = o[1] = o[2] = (float)((const USHORT *)row)[x] * (1.0f / 65535.0f);
            o[3] = 1.0f;
            return;
        case D3DDDIFMT_V8U8:
            {
                UINT p = ((const USHORT *)row)[x];
                o[0] = s8(p);
                o[1] = s8(p >> 8);
                o[2] = 1.0f;
                o[3] = 1.0f;
                return;
            }
        case D3DDDIFMT_Q8W8V8U8:
            {
                UINT p = ((const UINT *)row)[x];
                o[0] = s8(p);
                o[1] = s8(p >> 8);
                o[2] = s8(p >> 16);
                o[3] = s8(p >> 24);
                return;
            }
        case D3DDDIFMT_X8L8V8U8:
            {
                UINT p = ((const UINT *)row)[x];
                o[0] = s8(p);
                o[1] = s8(p >> 8);
                o[2] = u8(p >> 16);
                o[3] = 1.0f;
                return;
            }
        case D3DDDIFMT_V16U16:
            {
                UINT p = ((const UINT *)row)[x];
                o[0] = s16(p);
                o[1] = s16(p >> 16);
                o[2] = 1.0f;
                o[3] = 1.0f;
                return;
            }
        case D3DDDIFMT_R16F:
            o[0] = v7_half_to_float(((const USHORT *)row)[x]);
            o[1] = o[2] = o[3] = 1.0f;
            return;
        case D3DDDIFMT_G16R16F:
            {
                const USHORT *p = (const USHORT *)row + 2 * x;
                o[0] = v7_half_to_float(p[0]);
                o[1] = v7_half_to_float(p[1]);
                o[2] = o[3] = 1.0f;
                return;
            }
        case D3DDDIFMT_A16B16G16R16F:
            {
                const USHORT *p = (const USHORT *)row + 4 * x;
                for (int i = 0; i < 4; i++)
                    o[i] = v7_half_to_float(p[i]);
                return;
            }
        case D3DDDIFMT_R32F:
            o[0] = ((const float *)row)[x];
            o[1] = o[2] = o[3] = 1.0f;
            return;
        case D3DDDIFMT_G32R32F:
            o[0] = ((const float *)row)[2 * x];
            o[1] = ((const float *)row)[2 * x + 1];
            o[2] = o[3] = 1.0f;
            return;
        case D3DDDIFMT_A32B32G32R32F:
            memcpy(o, (const float *)row + 4 * x, 16);
            return;
        case D3DDDIFMT_D16:
        case D3DDDIFMT_D16_LOCKABLE:
            o[0] = o[1] = o[2] = (float)((const USHORT *)row)[x] * (1.0f / 65535.0f);
            o[3] = 1.0f;
            return;
        case D3DDDIFMT_D24S8:
        case D3DDDIFMT_D24X8:
        case D3DDDIFMT_D24X4S4:
            o[0] = o[1] = o[2] = (float)(((const UINT *)row)[x] >> 8) * (1.0f / 16777215.0f);
            o[3] = 1.0f;
            return;
        case D3DDDIFMT_D32F_LOCKABLE:
            o[0] = o[1] = o[2] = ((const float *)row)[x];
            o[3] = 1.0f;
            return;
        default:
            o[0] = o[1] = o[2] = 0.0f;
            o[3] = 1.0f;
            return;
    }
}

void v7_store_pixel(D3DDDIFORMAT f, BYTE *row, int x, const float c[4])
{
    switch (f)
    {
        case D3DDDIFMT_A8R8G8B8:
        case D3DDDIFMT_X8R8G8B8:
            ((UINT *)row)[x] = (to8(c[3]) << 24) | (to8(c[0]) << 16) | (to8(c[1]) << 8) | to8(c[2]);
            return;
        case D3DDDIFMT_A8B8G8R8:
        case D3DDDIFMT_X8B8G8R8:
            ((UINT *)row)[x] = (to8(c[3]) << 24) | (to8(c[2]) << 16) | (to8(c[1]) << 8) | to8(c[0]);
            return;
        case D3DDDIFMT_R5G6B5:
            ((USHORT *)row)[x] = (USHORT)((ton(c[0], 31) << 11) | (ton(c[1], 63) << 5) | ton(c[2], 31));
            return;
        case D3DDDIFMT_X1R5G5B5:
        case D3DDDIFMT_A1R5G5B5:
            ((USHORT *)row)[x] = (USHORT)((ton(c[3], 1) << 15) | (ton(c[0], 31) << 10) | (ton(c[1], 31) << 5) | ton(c[2], 31));
            return;
        case D3DDDIFMT_A4R4G4B4:
        case D3DDDIFMT_X4R4G4B4:
            ((USHORT *)row)[x] = (USHORT)((ton(c[3], 15) << 12) | (ton(c[0], 15) << 8) | (ton(c[1], 15) << 4) | ton(c[2], 15));
            return;
        case D3DDDIFMT_A2R10G10B10:
            ((UINT *)row)[x] = (ton(c[3], 3) << 30) | (ton(c[0], 1023) << 20) | (ton(c[1], 1023) << 10) | ton(c[2], 1023);
            return;
        case D3DDDIFMT_A2B10G10R10:
            ((UINT *)row)[x] = (ton(c[3], 3) << 30) | (ton(c[2], 1023) << 20) | (ton(c[1], 1023) << 10) | ton(c[0], 1023);
            return;
        case D3DDDIFMT_G16R16:
            ((UINT *)row)[x] = (ton(c[1], 65535) << 16) | ton(c[0], 65535);
            return;
        case D3DDDIFMT_A16B16G16R16:
            {
                USHORT *p = (USHORT *)row + 4 * x;
                for (int i = 0; i < 4; i++)
                    p[i] = (USHORT)ton(c[i], 65535);
                return;
            }
        case D3DDDIFMT_A8:
            row[x] = (BYTE)to8(c[3]);
            return;
        case D3DDDIFMT_L8:
            row[x] = (BYTE)to8(c[0]);
            return;
        case D3DDDIFMT_A8L8:
            ((USHORT *)row)[x] = (USHORT)((to8(c[3]) << 8) | to8(c[0]));
            return;
        case D3DDDIFMT_L16:
            ((USHORT *)row)[x] = (USHORT)ton(c[0], 65535);
            return;
        case D3DDDIFMT_R16F:
            ((USHORT *)row)[x] = v7_float_to_half(c[0]);
            return;
        case D3DDDIFMT_G16R16F:
            ((USHORT *)row)[2 * x] = v7_float_to_half(c[0]);
            ((USHORT *)row)[2 * x + 1] = v7_float_to_half(c[1]);
            return;
        case D3DDDIFMT_A16B16G16R16F:
            for (int i = 0; i < 4; i++)
                ((USHORT *)row)[4 * x + i] = v7_float_to_half(c[i]);
            return;
        case D3DDDIFMT_R32F:
            ((float *)row)[x] = c[0];
            return;
        case D3DDDIFMT_G32R32F:
            ((float *)row)[2 * x] = c[0];
            ((float *)row)[2 * x + 1] = c[1];
            return;
        case D3DDDIFMT_A32B32G32R32F:
            memcpy((float *)row + 4 * x, c, 16);
            return;
        default:
            return;
    }
}

/* ------------------------------------------------------------------ */
/* DXTn                                                               */
/* ------------------------------------------------------------------ */

static UINT c565(UINT c)
{
    UINT r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    r = (r << 3) | (r >> 2);
    g = (g << 2) | (g >> 4);
    b = (b << 3) | (b >> 2);
    return (r << 16) | (g << 8) | b;
}

static UINT mix(UINT a, UINT b, UINT wa, UINT wb, UINT div)
{
    UINT r = (((a >> 16) & 255) * wa + ((b >> 16) & 255) * wb) / div;
    UINT g = (((a >> 8) & 255) * wa + ((b >> 8) & 255) * wb) / div;
    UINT bl = ((a & 255) * wa + (b & 255) * wb) / div;
    return (r << 16) | (g << 8) | bl;
}

static void color_block(const BYTE *b, UINT out[16], BOOL dxt1)
{
    UINT c0 = b[0] | (b[1] << 8), c1 = b[2] | (b[3] << 8);
    UINT pal[4];
    pal[0] = c565(c0) | 0xFF000000;
    pal[1] = c565(c1) | 0xFF000000;
    if (c0 > c1 || !dxt1)
    {
        pal[2] = mix(pal[0], pal[1], 2, 1, 3) | 0xFF000000;
        pal[3] = mix(pal[0], pal[1], 1, 2, 3) | 0xFF000000;
    }
    else
    {
        pal[2] = mix(pal[0], pal[1], 1, 1, 2) | 0xFF000000;
        pal[3] = 0; /* transparent black */
    }
    UINT bits = b[4] | (b[5] << 8) | (b[6] << 16) | ((UINT)b[7] << 24);
    for (int i = 0; i < 16; i++)
        out[i] = pal[(bits >> (2 * i)) & 3];
}

void v7_decode_block(D3DDDIFORMAT f, const BYTE *blk, UINT out[16])
{
    if (f == D3DDDIFMT_DXT1)
    {
        color_block(blk, out, TRUE);
        return;
    }
    color_block(blk + 8, out, FALSE);
    if (f == D3DDDIFMT_DXT2 || f == D3DDDIFMT_DXT3)
    {
        for (int i = 0; i < 16; i++)
        {
            UINT a = (blk[i / 2] >> ((i & 1) * 4)) & 15;
            out[i] = (out[i] & 0xFFFFFF) | ((a * 17) << 24);
        }
        return;
    }
    /* DXT4/5: interpolated alpha */
    UINT a0 = blk[0], a1 = blk[1];
    UINT ap[8];
    ap[0] = a0;
    ap[1] = a1;
    if (a0 > a1)
    {
        for (int i = 1; i < 7; i++)
            ap[i + 1] = ((7 - i) * a0 + i * a1) / 7;
    }
    else
    {
        for (int i = 1; i < 5; i++)
            ap[i + 1] = ((5 - i) * a0 + i * a1) / 5;
        ap[6] = 0;
        ap[7] = 255;
    }
    ULONGLONG bits = 0;
    for (int i = 0; i < 6; i++)
        bits |= (ULONGLONG)blk[2 + i] << (8 * i);
    for (int i = 0; i < 16; i++)
        out[i] = (out[i] & 0xFFFFFF) | (ap[(bits >> (3 * i)) & 7] << 24);
}
