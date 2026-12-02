/*
 * viogpu7: the command buffer format between the Direct3D 9 UMD and the
 * kernel driver for host (virgl) rendering. See "Hardware rendering through
 * virgl" in viogpu7/README.md. Shared by kernel and user mode; plain C.
 *
 * A render submission's command buffer is:
 *
 *   V7VG_HDR
 *   UINT32 Relocs[NumRelocs]     dword offsets into Stream[] of resource
 *                                handles. The dword there holds an
 *                                allocation-list index, or V7VG_RELOC_UPLOAD
 *                                for the context's upload buffer; the kernel
 *                                driver replaces it with the host resource ID.
 *   UINT8  AllocFlags[NumAllocs] per allocation-list entry, V7VG_AF_*,
 *                                padded to a multiple of 4 bytes
 *   UINT32 Stream[Dwords]        virgl commands (virglrenderer's
 *                                virgl_protocol.h)
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once

/* ------------------------------------------------------------------ */
/* Allocation private driver data (both drivers, both bitnesses).      */
/* ------------------------------------------------------------------ */

#define V7_ALLOC_MAGIC 'A7GV'

/* What an allocation is; carried in its private driver data. */
enum V7_ALLOC_TYPE
{
    V7_ALLOC_PRIMARY = 1, /* D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE */
    V7_ALLOC_SHADOW,      /* D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE */
    V7_ALLOC_STAGING,     /* D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE */
    V7_ALLOC_GDI,         /* D3DKMDT_STANDARDALLOCATION_GDISURFACE */
    V7_ALLOC_GENERIC,     /* from the user-mode driver */
};

/* A texture's levels and faces are one allocation each; for host
 * rendering the kernel driver also keeps one host texture for all of them
 * (the group). GroupType: */
#define V7_GROUP_NONE   0 /* a single surface */
#define V7_GROUP_MIPS   1 /* 2D with mip levels */
#define V7_GROUP_CUBE   2 /* 6 faces x levels, face-major */
#define V7_GROUP_VOLUME 3 /* 3D levels */

#pragma pack(push, 8)
typedef struct _V7_ALLOC_INFO
{
    UINT32 Magic; /* V7_ALLOC_MAGIC */
    UINT32 Type;  /* V7_ALLOC_TYPE */
    UINT32 Width;
    UINT32 Height;
    UINT32 Pitch;
    UINT32 BytesPerPixel;
    UINT32 Format; /* D3DDDIFORMAT */
    UINT32 VidPnSourceId;
    UINT32 Depth;       /* volume slices, else 1 */
    UINT32 SlicePitch;  /* bytes per slice */
    UINT32 GroupType;   /* V7_GROUP_* */
    UINT32 GroupLevels; /* mip levels in the group */
    UINT32 GroupIndex;  /* this allocation's place: face * GroupLevels + level */
    UINT32 GroupWidth, GroupHeight, GroupDepth; /* level 0 */
    UINT32 Reserved;
    UINT64 Size;
} V7_ALLOC_INFO;
#pragma pack(pop)

/* ------------------------------------------------------------------ */
/* Render submissions                                                  */
/* ------------------------------------------------------------------ */

#define V7VG_MAGIC 0x47563756u /* 'V7VG' */

typedef struct _V7VG_HDR
{
    UINT32 Magic;
    UINT32 Dwords;
    UINT32 NumRelocs;
    UINT32 NumAllocs;
} V7VG_HDR;

#define V7VG_RELOC_UPLOAD 0xFFFFu
#define V7VG_RELOC_GROUP  0x4000u /* | allocation index: that allocation's group texture */
#define V7VG_RELOC_QUERY  0x8000u /* | slot: the device's query buffer for that slot */

/* Query slots: each device has V7VG_QUERY_SLOTS small host buffers
 * (VIRGL_BIND_CUSTOM) backed by one page of kernel memory, which the host
 * writes a query's state and result into (struct virgl_host_query_state:
 * UINT32 state, UINT32 result size, UINT64 result). V7GL_OP_QUERY resets
 * and reads them. */
#define V7VG_QUERY_SLOTS     64
#define V7VG_QUERY_SLOT_SIZE 64
#define V7VG_QUERY_DONE      1 /* VIRGL_QUERY_STATE_DONE */

/* Per-allocation flags */
#define V7VG_AF_UPLOAD   0x01 /* the guest copy is newer: upload before the stream */
#define V7VG_AF_RENDER   0x02 /* the stream writes it: the host copy is newer after */
#define V7VG_AF_READBACK 0x04 /* copy host -> guest after the stream (before a CPU lock) */

/* The per-context upload buffer that RESOURCE_INLINE_WRITE fills with
 * vertex, index and constant data. */
#define V7VG_UPLOAD_SIZE (4u * 1024 * 1024)

/* virgl formats (virgl_hw.h) for the Direct3D formats the driver renders
 * with on the host. 0: not supported on the host path. */
static __inline UINT32 V7VgFormat(UINT32 d3dFormat)
{
    switch (d3dFormat)
    {
        case 21: return 1;    /* D3DFMT_A8R8G8B8 -> B8G8R8A8_UNORM */
        /* X formats use their alpha twins: GLES hosts (ANGLE) cannot render
         * to BGRX. Samplers read X formats' alpha as 1 (view swizzle). */
        case 22: return 1;    /* D3DFMT_X8R8G8B8 -> B8G8R8A8_UNORM */
        case 32: return 67;   /* D3DFMT_A8B8G8R8 -> R8G8B8A8_UNORM */
        case 33: return 67;   /* D3DFMT_X8B8G8R8 -> R8G8B8A8_UNORM */
        case 23: return 7;    /* D3DFMT_R5G6B5   -> B5G6R5_UNORM */
        case 25: return 5;    /* D3DFMT_A1R5G5B5 -> B5G5R5A1_UNORM */
        case 24: return 5;    /* D3DFMT_X1R5G5B5 -> B5G5R5A1_UNORM */
        case 26: return 6;    /* D3DFMT_A4R4G4B4 -> B4G4R4A4_UNORM */
        case 28: return 10;   /* D3DFMT_A8       -> A8_UNORM */
        case 50: return 9;    /* D3DFMT_L8       -> L8_UNORM */
        case 51: return 12;   /* D3DFMT_A8L8     -> L8A8_UNORM */
        case 35: return 131;  /* D3DFMT_A2R10G10B10 -> B10G10R10A2_UNORM */
        case 34: return 49;   /* D3DFMT_G16R16   -> R16G16_UNORM */
        case 36: return 51;   /* D3DFMT_A16B16G16R16 -> R16G16B16A16_UNORM */
        case 113: return 94;  /* D3DFMT_A16B16G16R16F -> R16G16B16A16_FLOAT */
        case 116: return 31;  /* D3DFMT_A32B32G32R32F -> R32G32B32A32_FLOAT */
        case 114: return 28;  /* D3DFMT_R32F */
        case 111: return 91;  /* D3DFMT_R16F */
        case 0x31545844: return 106; /* DXT1 -> DXT1_RGBA */
        case 0x33545844: return 107; /* DXT3 */
        case 0x35545844: return 108; /* DXT5 */
        case 0x32545844: return 107; /* DXT2 (premultiplied DXT3) */
        case 0x34545844: return 108; /* DXT4 (premultiplied DXT5) */
        case 75: return 20;   /* D3DFMT_D24S8    -> S8_UINT_Z24_UNORM */
        case 77: return 22;   /* D3DFMT_D24X8    -> X8Z24_UNORM */
        case 80: return 16;   /* D3DFMT_D16      -> Z16_UNORM */
        default: return 0;
    }
}

/* Video (YUV) surfaces live on the host as plain textures that the video
 * processor's shader reads texel by texel:
 *   YUY2, UYVY  one RGBA8 texel per two pixels (Y0 U Y1 V / U Y0 V Y1)
 *   NV12        R8, the Y plane with the interleaved UV plane below it
 * The guest layout (pitch, planes) is the same either way. */
#define V7_FOURCC_YUY2 0x32595559u
#define V7_FOURCC_UYVY 0x59565955u
#define V7_FOURCC_NV12 0x3231564Eu

static __inline int V7VgIsVideo(UINT32 d3dFormat)
{
    return d3dFormat == V7_FOURCC_YUY2 || d3dFormat == V7_FOURCC_UYVY || d3dFormat == V7_FOURCC_NV12;
}

/* The host texture for a surface: its virgl format (0: none) and size. */
static __inline UINT32 V7VgHostShape(UINT32 d3dFormat, UINT32 *width, UINT32 *height)
{
    switch (d3dFormat)
    {
        case V7_FOURCC_YUY2:
        case V7_FOURCC_UYVY:
            *width = (*width + 1) / 2;
            return 67; /* R8G8B8A8_UNORM */
        case V7_FOURCC_NV12:
            *height = *height + (*height + 1) / 2;
            return 64; /* R8_UNORM */
        default:
            return V7VgFormat(d3dFormat);
    }
}

static __inline int V7VgIsDepth(UINT32 d3dFormat)
{
    return d3dFormat == 75 || d3dFormat == 77 || d3dFormat == 80;
}
