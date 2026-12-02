/*
 * viogpuxp: virtio-gpu device handling for the Windows 7 XPDM miniport.
 *
 * This file is built against ntddk.h and VirtioLib. It drives the device in
 * 2D mode only: one scanout resource, backed by a framebuffer in guest RAM,
 * which the GDI display driver draws into directly. A periodic DPC pushes
 * the region the display driver marked dirty to the host.
 *
 * The device is used without interrupts. Completions are reaped by polling
 * the used ring: synchronous commands (mode sets) spin for their reply, and
 * the flush DPC posts its transfer + flush pair without waiting and reaps it
 * on a later tick. A single spin lock serialises all queue access.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "osdep.h"
#include "virtio_pci.h"
#include "virtio.h"
#include "kdebugprint.h"

#include <stdarg.h>

#include "vgpu_hw.h"
#include "vgpu_proto.h"
#include "viogpuxp_shared.h"

#define VGPU_TAG 'pxGV'

static void VgpuLog(const char *format, ...)
{
    va_list args;
    DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_ERROR_LEVEL, "viogpuxp: ");
    va_start(args, format);
    vDbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_ERROR_LEVEL, format, args);
    va_end(args);
    DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_ERROR_LEVEL, "\n");
}

#define VGPU_LOG(...) VgpuLog(__VA_ARGS__)

/* Command slots in the shared command page. Each slot holds a command at
 * offset 0 and its reply at VGPU_SLOT_RESP_OFFSET. */
#define VGPU_SLOT_SIZE        1024
#define VGPU_SLOT_RESP_OFFSET 512
enum
{
    VGPU_SLOT_TRANSFER = 0,
    VGPU_SLOT_FLUSH,
    VGPU_SLOT_SYNC,
    VGPU_SLOT_COUNT
};
C_ASSERT(VGPU_SLOT_COUNT * VGPU_SLOT_SIZE <= PAGE_SIZE);
C_ASSERT(sizeof(VGPU_RESP_DISPLAY_INFO) <= VGPU_SLOT_SIZE - VGPU_SLOT_RESP_OFFSET);

#define VGPU_FLUSH_PERIOD_MS 16
#define VGPU_CMD_TIMEOUT_US  (2 * 1000 * 1000)
#define VGPU_POLL_STEP_US    5

/* Framebuffer sizing: enough for 2560x1600 or the host's preferred size,
 * whichever is larger, capped at 64 MiB. */
#define VGPU_FB_DEFAULT_PIXELS (2560UL * 1600UL)
#define VGPU_FB_MAX_BYTES      (64UL * 1024UL * 1024UL)

#define VGPU_SCANOUT 0

typedef struct _VGPU_BAR
{
    PHYSICAL_ADDRESS Pa;
    ULONG Length;
    BOOLEAN InIoSpace;
    PVOID Va;
} VGPU_BAR;

struct _VGPU_HW
{
    UCHAR PciConfig[256];
    VGPU_BAR Bars[PCI_TYPE0_ADDRESSES];

    VirtIODevice VioDev;
    BOOLEAN VioInit;
    struct virtqueue *CtrlVq;
    u64 HostFeatures;

    KSPIN_LOCK Lock;
    KTIMER Timer;
    KDPC Dpc;
    BOOLEAN TimerStarted;

    /* Command page: VGPU_SLOT_COUNT slots, physically contiguous. */
    PUCHAR SlotVa;
    PHYSICAL_ADDRESS SlotPa;
    BOOLEAN SlotBusy[VGPU_SLOT_COUNT];
    ULONG InFlight;
    BOOLEAN Broken; /* a synchronous command timed out; the queue is unusable */

    /* Framebuffer and the backing list that describes it to the host. */
    PMDL FbMdl;
    PVOID FbVa;
    ULONG FbSize;
    VGPU_MEM_ENTRY *Entries;
    PHYSICAL_ADDRESS EntriesPa;
    ULONG NumEntries;

    PVIOGPUXP_DIRTY Dirty;

    ULONG PrefWidth;
    ULONG PrefHeight;

    ULONG ResourceId; /* 0 when no scanout resource exists */
    ULONG NextResourceId;
    ULONG Width;
    ULONG Height;
    ULONG Stride;
    BOOLEAN ScanoutActive;
    BOOLEAN Started;
    BOOLEAN PoweredDown;
};

/* ------------------------------------------------------------------------ */
/* VirtioLib glue                                                            */
/* ------------------------------------------------------------------------ */

int virtioDebugLevel = 0;
int bDebugPrint = 0;

static void VgpuVirtioPrint(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vDbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_ERROR_LEVEL, format, args);
    va_end(args);
}

tDebugPrintFunc VirtioDebugPrintProc = VgpuVirtioPrint;

#define VGPU_PORT_MASK 0xFFFF

static u32 VgpuReadDword(ULONG_PTR reg)
{
    return (reg & ~VGPU_PORT_MASK) ? READ_REGISTER_ULONG((PULONG)reg) : READ_PORT_ULONG((PULONG)reg);
}

static void VgpuWriteDword(ULONG_PTR reg, u32 val)
{
    if (reg & ~VGPU_PORT_MASK)
        WRITE_REGISTER_ULONG((PULONG)reg, val);
    else
        WRITE_PORT_ULONG((PULONG)reg, val);
}

static u16 VgpuReadWord(ULONG_PTR reg)
{
    return (reg & ~VGPU_PORT_MASK) ? READ_REGISTER_USHORT((PUSHORT)reg) : READ_PORT_USHORT((PUSHORT)reg);
}

static void VgpuWriteWord(ULONG_PTR reg, u16 val)
{
    if (reg & ~VGPU_PORT_MASK)
        WRITE_REGISTER_USHORT((PUSHORT)reg, val);
    else
        WRITE_PORT_USHORT((PUSHORT)reg, val);
}

static u8 VgpuReadByte(ULONG_PTR reg)
{
    return (reg & ~VGPU_PORT_MASK) ? READ_REGISTER_UCHAR((PUCHAR)reg) : READ_PORT_UCHAR((PUCHAR)reg);
}

static void VgpuWriteByte(ULONG_PTR reg, u8 val)
{
    if (reg & ~VGPU_PORT_MASK)
        WRITE_REGISTER_UCHAR((PUCHAR)reg, val);
    else
        WRITE_PORT_UCHAR((PUCHAR)reg, val);
}

static PVOID VgpuAllocContiguous(SIZE_T size)
{
    PHYSICAL_ADDRESS highest;
    PVOID p;

    highest.QuadPart = 0xFFFFFFFFFFLL;
    p = MmAllocateContiguousMemory(size, highest);
    if (p)
    {
        RtlZeroMemory(p, size);
    }
    return p;
}

static void *VgpuMemAllocContiguous(void *context, size_t size)
{
    UNREFERENCED_PARAMETER(context);
    return VgpuAllocContiguous(size);
}

static void VgpuMemFreeContiguous(void *context, void *virt)
{
    UNREFERENCED_PARAMETER(context);
    if (virt)
    {
        MmFreeContiguousMemory(virt);
    }
}

static ULONGLONG VgpuMemGetPa(void *context, void *virt)
{
    UNREFERENCED_PARAMETER(context);
    return MmGetPhysicalAddress(virt).QuadPart;
}

/* Windows 7 has no NonPagedPoolNx; plain NonPagedPool is the only choice. */
static void *VgpuMemAllocNonpaged(void *context, size_t size)
{
    PVOID p;

    UNREFERENCED_PARAMETER(context);
    p = ExAllocatePoolWithTag(NonPagedPool, size, VGPU_TAG);
    if (p)
    {
        RtlZeroMemory(p, size);
    }
    return p;
}

static void VgpuMemFreeNonpaged(void *context, void *addr)
{
    UNREFERENCED_PARAMETER(context);
    if (addr)
    {
        ExFreePoolWithTag(addr, VGPU_TAG);
    }
}

/* Config space is read once in HwFindAdapter and served from that copy:
 * VirtioLib only reads the (read-only) capability list through these. */
static int VgpuReadConfig(void *context, int where, void *buf, size_t len)
{
    VGPU_HW *Hw = (VGPU_HW *)context;

    if (where < 0 || (size_t)where + len > sizeof(Hw->PciConfig))
    {
        return -1;
    }
    RtlCopyMemory(buf, &Hw->PciConfig[where], len);
    return 0;
}

static int VgpuReadConfigByte(void *context, int where, u8 *val)
{
    return VgpuReadConfig(context, where, val, sizeof(*val));
}

static int VgpuReadConfigWord(void *context, int where, u16 *val)
{
    return VgpuReadConfig(context, where, val, sizeof(*val));
}

static int VgpuReadConfigDword(void *context, int where, u32 *val)
{
    return VgpuReadConfig(context, where, val, sizeof(*val));
}

static size_t VgpuGetResourceLen(void *context, int bar)
{
    VGPU_HW *Hw = (VGPU_HW *)context;

    if (bar < 0 || bar >= PCI_TYPE0_ADDRESSES)
    {
        return 0;
    }
    return Hw->Bars[bar].Length;
}

static void *VgpuMapAddressRange(void *context, int bar, size_t offset, size_t maxlen)
{
    VGPU_HW *Hw = (VGPU_HW *)context;
    VGPU_BAR *b;

    UNREFERENCED_PARAMETER(maxlen);

    if (bar < 0 || bar >= PCI_TYPE0_ADDRESSES)
    {
        return NULL;
    }
    b = &Hw->Bars[bar];
    if (b->Length == 0 || offset >= b->Length)
    {
        return NULL;
    }
    if (b->InIoSpace)
    {
        return (PUCHAR)(ULONG_PTR)b->Pa.QuadPart + offset;
    }
    if (b->Va == NULL)
    {
        b->Va = MmMapIoSpace(b->Pa, b->Length, MmNonCached);
        if (b->Va == NULL)
        {
            VGPU_LOG("failed to map BAR %d at %I64x", bar, b->Pa.QuadPart);
            return NULL;
        }
    }
    return (PUCHAR)b->Va + offset;
}

static u16 VgpuGetMsixVector(void *context, int queue)
{
    UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(queue);
    /* VideoPort on Windows 7 connects line-based interrupts only. */
    return VIRTIO_MSI_NO_VECTOR;
}

static void VgpuSleep(void *context, unsigned int msecs)
{
    UNREFERENCED_PARAMETER(context);

    if (KeGetCurrentIrql() <= APC_LEVEL)
    {
        LARGE_INTEGER delay;
        delay.QuadPart = Int32x32To64(msecs, -10000);
        if (NT_SUCCESS(KeDelayExecutionThread(KernelMode, FALSE, &delay)))
        {
            return;
        }
    }
    KeStallExecutionProcessor(1000 * msecs);
}

static const VirtIOSystemOps VgpuSystemOps = {
    VgpuReadByte,
    VgpuReadWord,
    VgpuReadDword,
    VgpuWriteByte,
    VgpuWriteWord,
    VgpuWriteDword,
    VgpuMemAllocContiguous,
    VgpuMemFreeContiguous,
    VgpuMemGetPa,
    VgpuMemAllocNonpaged,
    VgpuMemFreeNonpaged,
    VgpuReadConfigByte,
    VgpuReadConfigWord,
    VgpuReadConfigDword,
    VgpuGetResourceLen,
    VgpuMapAddressRange,
    VgpuGetMsixVector,
    VgpuSleep,
};

/* ------------------------------------------------------------------------ */
/* Control queue. All functions here require Hw->Lock to be held.            */
/* ------------------------------------------------------------------------ */

static PVOID VgpuSlotCmd(VGPU_HW *Hw, ULONG Slot)
{
    return Hw->SlotVa + Slot * VGPU_SLOT_SIZE;
}

static PVOID VgpuSlotResp(VGPU_HW *Hw, ULONG Slot)
{
    return Hw->SlotVa + Slot * VGPU_SLOT_SIZE + VGPU_SLOT_RESP_OFFSET;
}

/* Reaps completed buffers from the used ring. */
static void VgpuReclaim(VGPU_HW *Hw)
{
    unsigned int len;
    void *opaque;

    if (Hw->CtrlVq == NULL)
    {
        return;
    }
    while ((opaque = virtqueue_get_buf(Hw->CtrlVq, &len)) != NULL)
    {
        ULONG slot = (ULONG)(ULONG_PTR)opaque - 1;
        if (slot < VGPU_SLOT_COUNT && Hw->SlotBusy[slot])
        {
            Hw->SlotBusy[slot] = FALSE;
            Hw->InFlight--;
        }
    }
}

/* Places the command already written to the slot on the queue. Extra, if
 * ExtraLen is nonzero, is a second driver-to-device buffer that follows the
 * command (the backing entries of ATTACH_BACKING). Does not kick. */
static BOOLEAN VgpuPost(VGPU_HW *Hw, ULONG Slot, ULONG CmdLen, PHYSICAL_ADDRESS ExtraPa, ULONG ExtraLen, ULONG RespLen)
{
    struct VirtIOBufferDescriptor sg[3];
    unsigned int out = 0;

    sg[out].physAddr.QuadPart = Hw->SlotPa.QuadPart + Slot * VGPU_SLOT_SIZE;
    sg[out].length = CmdLen;
    out++;
    if (ExtraLen)
    {
        sg[out].physAddr = ExtraPa;
        sg[out].length = ExtraLen;
        out++;
    }
    sg[out].physAddr.QuadPart = Hw->SlotPa.QuadPart + Slot * VGPU_SLOT_SIZE + VGPU_SLOT_RESP_OFFSET;
    sg[out].length = RespLen;

    RtlZeroMemory(VgpuSlotResp(Hw, Slot), RespLen);

    if (virtqueue_add_buf(Hw->CtrlVq, sg, out, 1, (void *)(ULONG_PTR)(Slot + 1), NULL, 0) < 0)
    {
        return FALSE;
    }
    Hw->SlotBusy[Slot] = TRUE;
    Hw->InFlight++;
    return TRUE;
}

/* Spins until nothing is in flight. Called at DISPATCH_LEVEL. */
static BOOLEAN VgpuWaitIdle(VGPU_HW *Hw)
{
    ULONG waited = 0;

    if (Hw->CtrlVq == NULL)
    {
        /* The device did not come back from a power transition. */
        return FALSE;
    }
    for (;;)
    {
        VgpuReclaim(Hw);
        if (Hw->InFlight == 0)
        {
            return TRUE;
        }
        if (waited >= VGPU_CMD_TIMEOUT_US)
        {
            VGPU_LOG("device stopped answering (%u commands in flight)", Hw->InFlight);
            Hw->Broken = TRUE;
            return FALSE;
        }
        KeStallExecutionProcessor(VGPU_POLL_STEP_US);
        waited += VGPU_POLL_STEP_US;
    }
}

/* Sends one command and waits for its reply. Resp, if given, receives
 * RespLen bytes of the reply. */
static BOOLEAN VgpuSyncCmd(VGPU_HW *Hw,
                           const void *Cmd,
                           ULONG CmdLen,
                           PHYSICAL_ADDRESS ExtraPa,
                           ULONG ExtraLen,
                           void *Resp,
                           ULONG RespLen,
                           ULONG ExpectedType)
{
    const VGPU_CTRL_HDR *hdr;

    if (Hw->Broken || Hw->CtrlVq == NULL)
    {
        return FALSE;
    }
    if (!VgpuWaitIdle(Hw))
    {
        return FALSE;
    }

    RtlCopyMemory(VgpuSlotCmd(Hw, VGPU_SLOT_SYNC), Cmd, CmdLen);
    if (!VgpuPost(Hw, VGPU_SLOT_SYNC, CmdLen, ExtraPa, ExtraLen, RespLen))
    {
        VGPU_LOG("control queue full");
        return FALSE;
    }
    virtqueue_kick(Hw->CtrlVq);

    if (!VgpuWaitIdle(Hw))
    {
        return FALSE;
    }

    hdr = (const VGPU_CTRL_HDR *)VgpuSlotResp(Hw, VGPU_SLOT_SYNC);
    if (Resp)
    {
        RtlCopyMemory(Resp, hdr, RespLen);
    }
    if (hdr->type != ExpectedType)
    {
        VGPU_LOG("command %x failed: reply %x", ((const VGPU_CTRL_HDR *)Cmd)->type, hdr->type);
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN VgpuSimpleCmd(VGPU_HW *Hw, const void *Cmd, ULONG CmdLen)
{
    PHYSICAL_ADDRESS none;
    none.QuadPart = 0;
    return VgpuSyncCmd(Hw, Cmd, CmdLen, none, 0, NULL, sizeof(VGPU_CTRL_HDR), VIRTIO_GPU_RESP_OK_NODATA);
}

static BOOLEAN VgpuCmdGetDisplayInfo(VGPU_HW *Hw, VGPU_RESP_DISPLAY_INFO *Info)
{
    VGPU_CTRL_HDR cmd;
    PHYSICAL_ADDRESS none;

    RtlZeroMemory(&cmd, sizeof(cmd));
    cmd.type = VIRTIO_GPU_CMD_GET_DISPLAY_INFO;
    none.QuadPart = 0;
    return VgpuSyncCmd(Hw, &cmd, sizeof(cmd), none, 0, Info, sizeof(*Info), VIRTIO_GPU_RESP_OK_DISPLAY_INFO);
}

static BOOLEAN VgpuCmdCreate2D(VGPU_HW *Hw, ULONG Id, ULONG Width, ULONG Height)
{
    VGPU_RESOURCE_CREATE_2D cmd;

    RtlZeroMemory(&cmd, sizeof(cmd));
    cmd.hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
    cmd.resource_id = Id;
    cmd.format = VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
    cmd.width = Width;
    cmd.height = Height;
    return VgpuSimpleCmd(Hw, &cmd, sizeof(cmd));
}

static BOOLEAN VgpuCmdAttachBacking(VGPU_HW *Hw, ULONG Id)
{
    VGPU_RESOURCE_ATTACH_BACKING cmd;

    RtlZeroMemory(&cmd, sizeof(cmd));
    cmd.hdr.type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
    cmd.resource_id = Id;
    cmd.nr_entries = Hw->NumEntries;
    return VgpuSyncCmd(Hw,
                       &cmd,
                       sizeof(cmd),
                       Hw->EntriesPa,
                       Hw->NumEntries * sizeof(VGPU_MEM_ENTRY),
                       NULL,
                       sizeof(VGPU_CTRL_HDR),
                       VIRTIO_GPU_RESP_OK_NODATA);
}

static BOOLEAN VgpuCmdDetachBacking(VGPU_HW *Hw, ULONG Id)
{
    VGPU_RESOURCE_DETACH_BACKING cmd;

    RtlZeroMemory(&cmd, sizeof(cmd));
    cmd.hdr.type = VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING;
    cmd.resource_id = Id;
    return VgpuSimpleCmd(Hw, &cmd, sizeof(cmd));
}

static BOOLEAN VgpuCmdUnref(VGPU_HW *Hw, ULONG Id)
{
    VGPU_RESOURCE_UNREF cmd;

    RtlZeroMemory(&cmd, sizeof(cmd));
    cmd.hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
    cmd.resource_id = Id;
    return VgpuSimpleCmd(Hw, &cmd, sizeof(cmd));
}

/* ResourceId 0 disables the scanout. */
static BOOLEAN VgpuCmdSetScanout(VGPU_HW *Hw, ULONG ResourceId, ULONG Width, ULONG Height)
{
    VGPU_SET_SCANOUT cmd;

    RtlZeroMemory(&cmd, sizeof(cmd));
    cmd.hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
    cmd.scanout_id = VGPU_SCANOUT;
    cmd.resource_id = ResourceId;
    cmd.r.width = Width;
    cmd.r.height = Height;
    return VgpuSimpleCmd(Hw, &cmd, sizeof(cmd));
}

/* Tears down the current scanout resource, if any. */
static void VgpuDestroyResource(VGPU_HW *Hw)
{
    if (Hw->ResourceId == 0)
    {
        return;
    }
    VgpuCmdSetScanout(Hw, 0, 0, 0);
    VgpuCmdDetachBacking(Hw, Hw->ResourceId);
    VgpuCmdUnref(Hw, Hw->ResourceId);
    Hw->ResourceId = 0;
}

/* ------------------------------------------------------------------------ */
/* Dirty-region flushing                                                     */
/* ------------------------------------------------------------------------ */

static void VgpuResetDirty(PVIOGPUXP_DIRTY Dirty, LONG Left, LONG Top, LONG Right, LONG Bottom)
{
    InterlockedExchange((volatile LONG *)&Dirty->Left, Left);
    InterlockedExchange((volatile LONG *)&Dirty->Top, Top);
    InterlockedExchange((volatile LONG *)&Dirty->Right, Right);
    InterlockedExchange((volatile LONG *)&Dirty->Bottom, Bottom);
}

/* Takes the dirty box and clips it to the mode. See viogpuxp_shared.h for
 * why a field left at its sentinel is widened to the screen edge. */
static BOOLEAN VgpuTakeDirty(VGPU_HW *Hw, VGPU_RECT *Rect)
{
    PVIOGPUXP_DIRTY d = Hw->Dirty;
    LONG l = InterlockedExchange((volatile LONG *)&d->Left, VIOGPUXP_DIRTY_EMPTY_MIN);
    LONG t = InterlockedExchange((volatile LONG *)&d->Top, VIOGPUXP_DIRTY_EMPTY_MIN);
    LONG r = InterlockedExchange((volatile LONG *)&d->Right, VIOGPUXP_DIRTY_EMPTY_MAX);
    LONG b = InterlockedExchange((volatile LONG *)&d->Bottom, VIOGPUXP_DIRTY_EMPTY_MAX);

    if (l == VIOGPUXP_DIRTY_EMPTY_MIN && t == VIOGPUXP_DIRTY_EMPTY_MIN && r == VIOGPUXP_DIRTY_EMPTY_MAX &&
        b == VIOGPUXP_DIRTY_EMPTY_MAX)
    {
        return FALSE;
    }

    if (l == VIOGPUXP_DIRTY_EMPTY_MIN || l < 0)
        l = 0;
    if (t == VIOGPUXP_DIRTY_EMPTY_MIN || t < 0)
        t = 0;
    if (r == VIOGPUXP_DIRTY_EMPTY_MAX || r > (LONG)Hw->Width)
        r = (LONG)Hw->Width;
    if (b == VIOGPUXP_DIRTY_EMPTY_MAX || b > (LONG)Hw->Height)
        b = (LONG)Hw->Height;

    if (l >= r || t >= b)
    {
        return FALSE;
    }
    Rect->x = (ULONG)l;
    Rect->y = (ULONG)t;
    Rect->width = (ULONG)(r - l);
    Rect->height = (ULONG)(b - t);
    return TRUE;
}

/* Posts TRANSFER_TO_HOST_2D + RESOURCE_FLUSH for Rect without waiting. */
static void VgpuPostFlush(VGPU_HW *Hw, const VGPU_RECT *Rect)
{
    VGPU_TRANSFER_TO_HOST_2D *xfer = (VGPU_TRANSFER_TO_HOST_2D *)VgpuSlotCmd(Hw, VGPU_SLOT_TRANSFER);
    VGPU_RESOURCE_FLUSH *flush = (VGPU_RESOURCE_FLUSH *)VgpuSlotCmd(Hw, VGPU_SLOT_FLUSH);
    PHYSICAL_ADDRESS none;

    none.QuadPart = 0;

    RtlZeroMemory(xfer, sizeof(*xfer));
    xfer->hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    xfer->r = *Rect;
    xfer->offset = (ULONGLONG)Rect->y * Hw->Stride + (ULONGLONG)Rect->x * 4;
    xfer->resource_id = Hw->ResourceId;

    RtlZeroMemory(flush, sizeof(*flush));
    flush->hdr.type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    flush->r = *Rect;
    flush->resource_id = Hw->ResourceId;

    if (!VgpuPost(Hw, VGPU_SLOT_TRANSFER, sizeof(*xfer), none, 0, sizeof(VGPU_CTRL_HDR)))
    {
        return;
    }
    VgpuPost(Hw, VGPU_SLOT_FLUSH, sizeof(*flush), none, 0, sizeof(VGPU_CTRL_HDR));
    virtqueue_kick(Hw->CtrlVq);
}

static VOID VgpuFlushDpc(PKDPC Dpc, PVOID Context, PVOID Arg1, PVOID Arg2)
{
    VGPU_HW *Hw = (VGPU_HW *)Context;
    VGPU_RECT rect;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);

    KeAcquireSpinLockAtDpcLevel(&Hw->Lock);
    if (Hw->ScanoutActive && !Hw->Broken)
    {
        VgpuReclaim(Hw);
        /* The previous pair is still with the host: leave the box for the
         * next tick rather than queueing behind it. */
        if (Hw->InFlight == 0 && VgpuTakeDirty(Hw, &rect))
        {
            VgpuPostFlush(Hw, &rect);
        }
    }
    KeReleaseSpinLockFromDpcLevel(&Hw->Lock);
}

/* ------------------------------------------------------------------------ */
/* Framebuffer                                                               */
/* ------------------------------------------------------------------------ */

static void VgpuFreeFramebuffer(VGPU_HW *Hw)
{
    if (Hw->Entries)
    {
        MmFreeContiguousMemory(Hw->Entries);
        Hw->Entries = NULL;
    }
    if (Hw->FbVa)
    {
        MmUnmapLockedPages(Hw->FbVa, Hw->FbMdl);
        Hw->FbVa = NULL;
    }
    if (Hw->FbMdl)
    {
        MmFreePagesFromMdl(Hw->FbMdl);
        ExFreePool(Hw->FbMdl);
        Hw->FbMdl = NULL;
    }
    Hw->FbSize = 0;
    Hw->NumEntries = 0;
}

/* Allocates Size bytes of (not necessarily contiguous) RAM, maps it and
 * builds the backing-entry list, merging physically adjacent pages. */
static BOOLEAN VgpuTryAllocFramebuffer(VGPU_HW *Hw, ULONG Size)
{
    PHYSICAL_ADDRESS low, high, skip;
    PPFN_NUMBER pfns;
    ULONG pages, runs, i, e;

    low.QuadPart = 0;
    high.QuadPart = -1;
    skip.QuadPart = 0;

    Hw->FbMdl = MmAllocatePagesForMdlEx(low, high, skip, Size, MmCached, 0);
    if (Hw->FbMdl == NULL)
    {
        return FALSE;
    }
    if (MmGetMdlByteCount(Hw->FbMdl) < Size)
    {
        /* MmAllocatePagesForMdlEx may return less than asked for. */
        VgpuFreeFramebuffer(Hw);
        return FALSE;
    }

    Hw->FbVa = MmMapLockedPagesSpecifyCache(Hw->FbMdl, KernelMode, MmCached, NULL, FALSE, NormalPagePriority);
    if (Hw->FbVa == NULL)
    {
        VgpuFreeFramebuffer(Hw);
        return FALSE;
    }

    pfns = MmGetMdlPfnArray(Hw->FbMdl);
    pages = Size >> PAGE_SHIFT;
    runs = 0;
    for (i = 0; i < pages; i++)
    {
        if (i == 0 || pfns[i] != pfns[i - 1] + 1)
        {
            runs++;
        }
    }

    Hw->Entries = (VGPU_MEM_ENTRY *)VgpuAllocContiguous(runs * sizeof(VGPU_MEM_ENTRY));
    if (Hw->Entries == NULL)
    {
        VgpuFreeFramebuffer(Hw);
        return FALSE;
    }
    Hw->EntriesPa = MmGetPhysicalAddress(Hw->Entries);

    e = 0;
    for (i = 0; i < pages; i++)
    {
        if (i == 0 || pfns[i] != pfns[i - 1] + 1)
        {
            if (i != 0)
            {
                e++;
            }
            Hw->Entries[e].addr = (ULONGLONG)pfns[i] << PAGE_SHIFT;
            Hw->Entries[e].length = 0;
        }
        Hw->Entries[e].length += PAGE_SIZE;
    }

    Hw->NumEntries = runs;
    Hw->FbSize = Size;
    RtlZeroMemory(Hw->FbVa, Size);
    return TRUE;
}

static NTSTATUS VgpuAllocFramebuffer(VGPU_HW *Hw)
{
    ULONGLONG want = (ULONGLONG)Hw->PrefWidth * Hw->PrefHeight;
    ULONGLONG sizes[3];
    ULONG i;

    if (want < VGPU_FB_DEFAULT_PIXELS)
    {
        want = VGPU_FB_DEFAULT_PIXELS;
    }
    want *= 4;
    if (want > VGPU_FB_MAX_BYTES)
    {
        want = VGPU_FB_MAX_BYTES;
    }

    /* Fall back to smaller buffers if memory is tight. */
    sizes[0] = want;
    sizes[1] = 1920ULL * 1200 * 4;
    sizes[2] = 1024ULL * 768 * 4;

    for (i = 0; i < ARRAYSIZE(sizes); i++)
    {
        ULONG size = (ULONG)ROUND_TO_PAGES(sizes[i]);
        if (i > 0 && sizes[i] >= sizes[0])
        {
            continue;
        }
        if (VgpuTryAllocFramebuffer(Hw, size))
        {
            VGPU_LOG("framebuffer: %u KiB in %u ranges", size / 1024, Hw->NumEntries);
            return STATUS_SUCCESS;
        }
    }
    VGPU_LOG("could not allocate a framebuffer");
    return STATUS_INSUFFICIENT_RESOURCES;
}

/* ------------------------------------------------------------------------ */
/* Interface                                                                 */
/* ------------------------------------------------------------------------ */

long VgpuHwCreate(const VGPU_HW_INIT *Init, VGPU_HW **pHw)
{
    VGPU_HW *Hw;
    ULONG i;

    *pHw = NULL;
    Hw = (VGPU_HW *)VgpuMemAllocNonpaged(NULL, sizeof(*Hw));
    if (Hw == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlCopyMemory(Hw->PciConfig, Init->PciConfig, sizeof(Hw->PciConfig));

    for (i = 0; i < Init->NumRanges && i < VGPU_MAX_RANGES; i++)
    {
        const VGPU_RANGE *r = &Init->Ranges[i];
        PHYSICAL_ADDRESS pa;
        int bar;

        if (r->Length == 0)
        {
            continue;
        }
        pa.QuadPart = (LONGLONG)r->Start;
        bar = virtio_get_bar_index((PPCI_COMMON_HEADER)Hw->PciConfig, pa);
        if (bar < 0 || bar >= PCI_TYPE0_ADDRESSES)
        {
            continue;
        }
        Hw->Bars[bar].Pa = pa;
        Hw->Bars[bar].Length = r->Length;
        Hw->Bars[bar].InIoSpace = r->InIoSpace ? TRUE : FALSE;
        VGPU_LOG("BAR %d: %I64x, %u bytes%s", bar, pa.QuadPart, r->Length, r->InIoSpace ? " (I/O)" : "");
    }

    KeInitializeSpinLock(&Hw->Lock);
    KeInitializeTimerEx(&Hw->Timer, SynchronizationTimer);
    KeInitializeDpc(&Hw->Dpc, VgpuFlushDpc, Hw);
    Hw->NextResourceId = 1;

    *pHw = Hw;
    return STATUS_SUCCESS;
}

/* Resets the device and frees the virtqueue. Leaves memory alone. */
static void VgpuVirtioDown(VGPU_HW *Hw)
{
    if (Hw->VioInit)
    {
        Hw->VioInit = FALSE;
        virtio_device_reset(&Hw->VioDev);
        if (Hw->CtrlVq)
        {
            virtio_delete_queues(&Hw->VioDev);
            Hw->CtrlVq = NULL;
        }
        virtio_device_shutdown(&Hw->VioDev);
    }
    RtlZeroMemory(Hw->SlotBusy, sizeof(Hw->SlotBusy));
    Hw->InFlight = 0;
    Hw->Broken = FALSE;
    Hw->ResourceId = 0;
}

/* Negotiates features, sets up the control queue and sets DRIVER_OK. */
static NTSTATUS VgpuVirtioUp(VGPU_HW *Hw)
{
    NTSTATUS status;
    u64 guestFeatures = 0;

    status = virtio_device_initialize(&Hw->VioDev, &VgpuSystemOps, Hw, FALSE);
    if (!NT_SUCCESS(status))
    {
        VGPU_LOG("virtio_device_initialize failed: %x", status);
        return status;
    }
    Hw->VioInit = TRUE;

    do
    {
        Hw->HostFeatures = virtio_get_features(&Hw->VioDev);
        if (!virtio_is_feature_enabled(Hw->HostFeatures, VIRTIO_F_VERSION_1))
        {
            VGPU_LOG("device does not offer VIRTIO_F_VERSION_1");
            status = STATUS_NOT_SUPPORTED;
            break;
        }
        virtio_feature_enable(guestFeatures, VIRTIO_F_VERSION_1);
        if (virtio_is_feature_enabled(Hw->HostFeatures, VIRTIO_F_ACCESS_PLATFORM))
        {
            virtio_feature_enable(guestFeatures, VIRTIO_F_ACCESS_PLATFORM);
        }

        status = virtio_set_features(&Hw->VioDev, guestFeatures);
        if (!NT_SUCCESS(status))
        {
            VGPU_LOG("virtio_set_features failed: %x", status);
            break;
        }

        /* Only the control queue (0) is used; the cursor is drawn by GDI. */
        status = virtio_find_queues(&Hw->VioDev, 1, &Hw->CtrlVq);
        if (!NT_SUCCESS(status))
        {
            VGPU_LOG("virtio_find_queues failed: %x", status);
            Hw->CtrlVq = NULL;
            break;
        }
        virtqueue_disable_cb(Hw->CtrlVq);

        virtio_device_ready(&Hw->VioDev);
    } while (0);

    if (!NT_SUCCESS(status))
    {
        virtio_add_status(&Hw->VioDev, VIRTIO_CONFIG_S_FAILED);
        VgpuVirtioDown(Hw);
    }
    return status;
}

long VgpuHwStart(VGPU_HW *Hw)
{
    NTSTATUS status;
    VGPU_RESP_DISPLAY_INFO info;
    KIRQL irql;
    BOOLEAN ok;
    LARGE_INTEGER due;

    if (Hw->Started)
    {
        return STATUS_SUCCESS;
    }

    do
    {
        Hw->SlotVa = (PUCHAR)VgpuAllocContiguous(PAGE_SIZE);
        Hw->Dirty = (PVIOGPUXP_DIRTY)VgpuMemAllocNonpaged(NULL, sizeof(VIOGPUXP_DIRTY));
        if (Hw->SlotVa == NULL || Hw->Dirty == NULL)
        {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        Hw->SlotPa = MmGetPhysicalAddress(Hw->SlotVa);
        VgpuResetDirty(Hw->Dirty,
                       VIOGPUXP_DIRTY_EMPTY_MIN,
                       VIOGPUXP_DIRTY_EMPTY_MIN,
                       VIOGPUXP_DIRTY_EMPTY_MAX,
                       VIOGPUXP_DIRTY_EMPTY_MAX);

        status = VgpuVirtioUp(Hw);
        if (!NT_SUCCESS(status))
        {
            break;
        }

        Hw->PrefWidth = 1024;
        Hw->PrefHeight = 768;
        KeAcquireSpinLock(&Hw->Lock, &irql);
        ok = VgpuCmdGetDisplayInfo(Hw, &info);
        KeReleaseSpinLock(&Hw->Lock, irql);
        if (!ok)
        {
            status = STATUS_DEVICE_NOT_READY;
            break;
        }
        if (info.pmodes[VGPU_SCANOUT].enabled && info.pmodes[VGPU_SCANOUT].r.width >= 640 &&
            info.pmodes[VGPU_SCANOUT].r.height >= 480 && info.pmodes[VGPU_SCANOUT].r.width <= 8192 &&
            info.pmodes[VGPU_SCANOUT].r.height <= 8192)
        {
            Hw->PrefWidth = info.pmodes[VGPU_SCANOUT].r.width;
            Hw->PrefHeight = info.pmodes[VGPU_SCANOUT].r.height;
        }
        VGPU_LOG("host preferred size %ux%u", Hw->PrefWidth, Hw->PrefHeight);

        status = VgpuAllocFramebuffer(Hw);
    } while (0);

    if (!NT_SUCCESS(status))
    {
        VgpuHwStop(Hw);
        return status;
    }

    Hw->Started = TRUE;

    due.QuadPart = -10000LL * VGPU_FLUSH_PERIOD_MS;
    KeSetTimerEx(&Hw->Timer, due, VGPU_FLUSH_PERIOD_MS, &Hw->Dpc);
    Hw->TimerStarted = TRUE;
    return STATUS_SUCCESS;
}

void VgpuHwStop(VGPU_HW *Hw)
{
    KIRQL irql;
    ULONG i;

    if (Hw->TimerStarted)
    {
        KeCancelTimer(&Hw->Timer);
        KeFlushQueuedDpcs();
        Hw->TimerStarted = FALSE;
    }

    if (Hw->VioInit)
    {
        KeAcquireSpinLock(&Hw->Lock, &irql);
        Hw->ScanoutActive = FALSE;
        if (Hw->CtrlVq && !Hw->Broken)
        {
            VgpuDestroyResource(Hw);
        }
        KeReleaseSpinLock(&Hw->Lock, irql);
    }
    Hw->Started = FALSE;
    VgpuVirtioDown(Hw);

    /* The device is reset: nothing can touch these any more. */
    VgpuFreeFramebuffer(Hw);
    if (Hw->SlotVa)
    {
        MmFreeContiguousMemory(Hw->SlotVa);
        Hw->SlotVa = NULL;
    }
    if (Hw->Dirty)
    {
        VgpuMemFreeNonpaged(NULL, Hw->Dirty);
        Hw->Dirty = NULL;
    }
    for (i = 0; i < PCI_TYPE0_ADDRESSES; i++)
    {
        if (Hw->Bars[i].Va)
        {
            MmUnmapIoSpace(Hw->Bars[i].Va, Hw->Bars[i].Length);
            Hw->Bars[i].Va = NULL;
        }
    }
    Hw->Width = Hw->Height = Hw->Stride = 0;
}

void VgpuHwPowerDown(VGPU_HW *Hw)
{
    KIRQL irql;

    if (!Hw->Started || Hw->PoweredDown)
    {
        return;
    }
    KeAcquireSpinLock(&Hw->Lock, &irql);
    Hw->ScanoutActive = FALSE;
    VgpuWaitIdle(Hw);
    KeReleaseSpinLock(&Hw->Lock, irql);
    Hw->PoweredDown = TRUE;
}

long VgpuHwPowerUp(VGPU_HW *Hw)
{
    ULONG width = Hw->Width;
    ULONG height = Hw->Height;
    NTSTATUS status;

    if (!Hw->Started || !Hw->PoweredDown)
    {
        return STATUS_SUCCESS;
    }
    Hw->PoweredDown = FALSE;

    /* The host may have reset the device while we were down (S3, or a
     * restore from hibernation), so always start it over. The framebuffer is
     * kept: the display driver holds its address. */
    VgpuVirtioDown(Hw);
    status = VgpuVirtioUp(Hw);
    if (!NT_SUCCESS(status))
    {
        return status;
    }
    if (width && height)
    {
        status = VgpuHwSetMode(Hw, width, height, TRUE);
    }
    return status;
}

void VgpuHwDestroy(VGPU_HW *Hw)
{
    if (Hw)
    {
        VgpuHwStop(Hw);
        VgpuMemFreeNonpaged(NULL, Hw);
    }
}

unsigned char VgpuHwInterrupt(VGPU_HW *Hw)
{
    /* Queue interrupts are suppressed; this acknowledges config-change
     * interrupts (host display events) so a shared line does not storm. */
    if (Hw == NULL || !Hw->VioInit || Hw->VioDev.isr == NULL)
    {
        return 0;
    }
    return virtio_read_isr_status(&Hw->VioDev) != 0;
}

void VgpuHwGetPreferredSize(VGPU_HW *Hw, unsigned long *Width, unsigned long *Height)
{
    *Width = Hw->PrefWidth;
    *Height = Hw->PrefHeight;
}

unsigned long VgpuHwGetFramebufferSize(VGPU_HW *Hw)
{
    return Hw->FbSize;
}

long VgpuHwSetMode(VGPU_HW *Hw, unsigned long Width, unsigned long Height, int NoClear)
{
    KIRQL irql;
    BOOLEAN ok;
    ULONG id;

    if (!Hw->Started)
    {
        return STATUS_DEVICE_NOT_READY;
    }
    if (Width == 0 || Height == 0 || (ULONGLONG)Width * Height * 4 > Hw->FbSize)
    {
        return STATUS_INVALID_PARAMETER;
    }

    if (!NoClear)
    {
        RtlZeroMemory(Hw->FbVa, (SIZE_T)Width * Height * 4);
    }

    KeAcquireSpinLock(&Hw->Lock, &irql);
    Hw->ScanoutActive = FALSE;

    ok = VgpuWaitIdle(Hw);
    if (ok)
    {
        VgpuDestroyResource(Hw);
        ok = !Hw->Broken;
    }
    if (ok)
    {
        id = Hw->NextResourceId++;
        ok = VgpuCmdCreate2D(Hw, id, Width, Height);
        if (ok)
        {
            Hw->ResourceId = id;
            ok = VgpuCmdAttachBacking(Hw, id) && VgpuCmdSetScanout(Hw, id, Width, Height);
        }
    }
    if (ok)
    {
        Hw->Width = Width;
        Hw->Height = Height;
        Hw->Stride = Width * 4;
        /* Present the whole new mode on the next tick. */
        VgpuResetDirty(Hw->Dirty, 0, 0, (LONG)Width, (LONG)Height);
        Hw->ScanoutActive = TRUE;
    }
    KeReleaseSpinLock(&Hw->Lock, irql);

    if (!ok)
    {
        VGPU_LOG("mode set %ux%u failed", Width, Height);
        return STATUS_UNSUCCESSFUL;
    }
    VGPU_LOG("mode set %ux%u", Width, Height);
    return STATUS_SUCCESS;
}

void VgpuHwDisableScanout(VGPU_HW *Hw)
{
    KIRQL irql;

    if (!Hw->Started)
    {
        return;
    }
    KeAcquireSpinLock(&Hw->Lock, &irql);
    if (Hw->ScanoutActive)
    {
        Hw->ScanoutActive = FALSE;
        if (VgpuWaitIdle(Hw))
        {
            VgpuCmdSetScanout(Hw, 0, 0, 0);
        }
    }
    KeReleaseSpinLock(&Hw->Lock, irql);
}

void *VgpuHwGetFramebuffer(VGPU_HW *Hw)
{
    return Hw->FbVa;
}

void *VgpuHwGetDirtyBlock(VGPU_HW *Hw)
{
    return Hw->Dirty;
}
