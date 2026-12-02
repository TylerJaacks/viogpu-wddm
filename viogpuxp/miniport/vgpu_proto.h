/*
 * The 2D subset of the virtio-gpu protocol (virtio spec 1.2, section 5.7)
 * that the XPDM driver uses. The layouts match common\viogpu.h, which cannot
 * be included here because it pulls in the WDDM (dxgkrnl) headers.
 */

#pragma once

#define VIRTIO_GPU_CMD_GET_DISPLAY_INFO        0x0100
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_2D      0x0101
#define VIRTIO_GPU_CMD_RESOURCE_UNREF          0x0102
#define VIRTIO_GPU_CMD_SET_SCANOUT             0x0103
#define VIRTIO_GPU_CMD_RESOURCE_FLUSH          0x0104
#define VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D     0x0105
#define VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING 0x0106
#define VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING 0x0107

#define VIRTIO_GPU_RESP_OK_NODATA       0x1100
#define VIRTIO_GPU_RESP_OK_DISPLAY_INFO 0x1101

#define VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM 2

#define VIRTIO_GPU_MAX_SCANOUTS 16

#pragma pack(push, 1)

typedef struct _VGPU_RECT
{
    ULONG x;
    ULONG y;
    ULONG width;
    ULONG height;
} VGPU_RECT;

typedef struct _VGPU_CTRL_HDR
{
    ULONG type;
    ULONG flags;
    ULONGLONG fence_id;
    ULONG ctx_id;
    UCHAR ring_idx;
    UCHAR padding[3];
} VGPU_CTRL_HDR;

typedef struct _VGPU_DISPLAY_ONE
{
    VGPU_RECT r;
    ULONG enabled;
    ULONG flags;
} VGPU_DISPLAY_ONE;

typedef struct _VGPU_RESP_DISPLAY_INFO
{
    VGPU_CTRL_HDR hdr;
    VGPU_DISPLAY_ONE pmodes[VIRTIO_GPU_MAX_SCANOUTS];
} VGPU_RESP_DISPLAY_INFO;

typedef struct _VGPU_RESOURCE_CREATE_2D
{
    VGPU_CTRL_HDR hdr;
    ULONG resource_id;
    ULONG format;
    ULONG width;
    ULONG height;
} VGPU_RESOURCE_CREATE_2D;

typedef struct _VGPU_RESOURCE_UNREF
{
    VGPU_CTRL_HDR hdr;
    ULONG resource_id;
    ULONG padding;
} VGPU_RESOURCE_UNREF;

typedef struct _VGPU_SET_SCANOUT
{
    VGPU_CTRL_HDR hdr;
    VGPU_RECT r;
    ULONG scanout_id;
    ULONG resource_id;
} VGPU_SET_SCANOUT;

typedef struct _VGPU_RESOURCE_FLUSH
{
    VGPU_CTRL_HDR hdr;
    VGPU_RECT r;
    ULONG resource_id;
    ULONG padding;
} VGPU_RESOURCE_FLUSH;

typedef struct _VGPU_TRANSFER_TO_HOST_2D
{
    VGPU_CTRL_HDR hdr;
    VGPU_RECT r;
    ULONGLONG offset;
    ULONG resource_id;
    ULONG padding;
} VGPU_TRANSFER_TO_HOST_2D;

typedef struct _VGPU_MEM_ENTRY
{
    ULONGLONG addr;
    ULONG length;
    ULONG padding;
} VGPU_MEM_ENTRY;

typedef struct _VGPU_RESOURCE_ATTACH_BACKING
{
    VGPU_CTRL_HDR hdr;
    ULONG resource_id;
    ULONG nr_entries;
    /* followed by nr_entries VGPU_MEM_ENTRY, here in a separate descriptor */
} VGPU_RESOURCE_ATTACH_BACKING;

typedef struct _VGPU_RESOURCE_DETACH_BACKING
{
    VGPU_CTRL_HDR hdr;
    ULONG resource_id;
    ULONG padding;
} VGPU_RESOURCE_DETACH_BACKING;

/* Device configuration space */
typedef struct _VGPU_CONFIG
{
    ULONG events_read;
    ULONG events_clear;
    ULONG num_scanouts;
    ULONG num_capsets;
} VGPU_CONFIG;

#pragma pack(pop)

#define VIRTIO_GPU_EVENT_DISPLAY 1
