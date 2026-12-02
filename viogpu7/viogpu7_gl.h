/*
 * viogpu7 GL escapes: direct access to the host's virgl renderer through
 * D3DKMTEscape, for bring-up of hardware rendering (see viogpu7/README.md).
 * Shared by the kernel driver and user-mode code; plain C.
 *
 * Every request starts with V7GL_HDR. The kernel driver handles it
 * synchronously: when the escape returns, the host has finished the work.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once

#define V7GL_MAGIC 0x4C473756u /* 'V7GL' */

enum V7GL_OP
{
    V7GL_OP_INFO = 1,       /* features and capsets */
    V7GL_OP_CTX_CREATE,     /* a virgl context */
    V7GL_OP_CTX_DESTROY,
    V7GL_OP_RES_CREATE,     /* a 3D resource with guest backing, attached to a context */
    V7GL_OP_RES_DESTROY,
    V7GL_OP_SUBMIT,         /* a virgl command stream, waited for */
    V7GL_OP_TRANSFER,       /* guest backing <-> host resource, waited for */
    V7GL_OP_SCANOUT,        /* show a resource on scanout 0 */
    V7GL_OP_QUERY,          /* reset or read one of the calling device's query slots */
};

typedef struct _V7GL_HDR
{
    ULONG Magic;
    ULONG Op;
    LONG Status;     /* out: NTSTATUS */
    ULONG Reserved;
} V7GL_HDR;

#define V7GL_MAX_CAPSETS   8
#define V7GL_MAX_CAPS_SIZE 4096

typedef struct _V7GL_INFO
{
    V7GL_HDR Hdr;
    ULONGLONG HostFeatures;  /* out */
    ULONGLONG GuestFeatures; /* out */
    ULONG Virgl;             /* out: VIRTIO_GPU_F_VIRGL negotiated */
    ULONG NumCapsets;        /* out */
    struct
    {
        ULONG Id, MaxVersion, MaxSize;
    } Capsets[V7GL_MAX_CAPSETS]; /* out */
    ULONG CapsId;            /* in: capset to return (0: none) */
    ULONG CapsVersion;       /* in */
    ULONG CapsSize;          /* out */
    UCHAR Caps[V7GL_MAX_CAPS_SIZE]; /* out */
} V7GL_INFO;

typedef struct _V7GL_CTX
{
    V7GL_HDR Hdr;
    ULONG CtxId; /* out (CREATE), in (DESTROY) */
    ULONG CapsetId; /* in (CREATE): context_init, 0 for the default */
} V7GL_CTX;

typedef struct _V7GL_RES
{
    V7GL_HDR Hdr;
    ULONG CtxId;      /* in */
    ULONG ResId;      /* out (CREATE), in (DESTROY) */
    ULONG Target, Format, Bind, Width, Height, Depth, ArraySize, LastLevel, NrSamples, Flags; /* in */
    ULONG BackingSize; /* in: bytes of guest memory behind it */
} V7GL_RES;

typedef struct _V7GL_SUBMIT
{
    V7GL_HDR Hdr;
    ULONG CtxId;
    ULONG Dwords;
    ULONG Cmd[1]; /* Dwords of virgl commands */
} V7GL_SUBMIT;

typedef struct _V7GL_TRANSFER
{
    V7GL_HDR Hdr;
    ULONG CtxId, ResId;
    ULONG ToHost;     /* 1: Data -> backing -> host; 0: host -> backing -> Data */
    ULONG X, Y, Z, W, H, D;
    ULONG Level, Stride, LayerStride;
    ULONG Offset;     /* in the backing */
    ULONG DataSize;
    UCHAR Data[1];
} V7GL_TRANSFER;

typedef struct _V7GL_QUERY
{
    V7GL_HDR Hdr;
    ULONG Slot;           /* in: below V7VG_QUERY_SLOTS */
    ULONG Reset;          /* in: 1 clears the slot first (before its BEGIN_QUERY) */
    ULONG State;          /* out: V7VG_QUERY_DONE once the host wrote the result */
    ULONG ResultSize;     /* out */
    ULONGLONG Result;     /* out */
} V7GL_QUERY;

typedef struct _V7GL_SCANOUT
{
    V7GL_HDR Hdr;
    ULONG ResId, Width, Height;
} V7GL_SCANOUT;
