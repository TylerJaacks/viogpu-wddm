/*
 * viogpu7: the full-WDDM (1.1) half of the Windows 7 driver.
 *
 * viogpu7.cpp (derived from viogpudo) owns the virtio device, the VidPN and
 * the monitor. This half adds what a full WDDM driver needs on top:
 *
 *  - Memory: one CPU-visible memory segment, a physically contiguous block
 *    of guest RAM. (Windows 7's VidMm will not pin a scanout primary in an
 *    aperture-only layout.) A surface's placement comes from DxgkDdiPatch
 *    and SetVidPnSourceAddress; for surfaces that are scanned out the driver
 *    keeps a virtio-gpu 2D resource whose backing is that contiguous range.
 *  - Execution: Present/BuildPagingBuffer build command batches in driver
 *    memory and stamp a cookie into the DMA buffer's private data;
 *    SubmitCommand queues the batch under its fence. A worker thread runs the
 *    batches in order (CPU blits and fills, virtio transfer/flush/scanout).
 *    Every virtio command carries a sequence number; a fence is reported as
 *    DMA_COMPLETED once every command queued before its end has completed, so
 *    fences retire strictly in order.
 *  - VSync: a 60 Hz timer stands in for the CRTC interrupt.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include "viogpu.h"
#include "viogpu_queue.h"
#include "viogpu7_virgl.h"

#define V7_TAG 'E7GV' /* pool tag for engine memory */

class VioGpu7;
class VioGpu7Hw;
class V7Engine;

/* Segment layout:
 *  1: memory segment backed by contiguous RAM -- scanout primaries live here;
 *  2: aperture segment -- VidMm maps other surfaces' system pages into it
 *     (paging MAP/UNMAP), which is how GDI's shadow surface becomes readable. */
#define V7_SEGMENT_ID            1
#define V7_APERTURE_ID           2
#define V7_APERTURE_BASE         0x100000000ULL
#define V7_APERTURE_SIZE         (256ULL * 1024 * 1024)
#define V7_APERTURE_PAGES        (V7_APERTURE_SIZE / PAGE_SIZE)
#define V7_SEGMENT_BASE          0x40000000ULL /* GPU-logical base of the segment */
#define V7_SEGMENT_SIZE_MAX      (128ULL * 1024 * 1024)
#define V7_SEGMENT_SIZE_MIN      (8ULL * 1024 * 1024)
#define V7_SEGMENT_SIZE_STEP     (8ULL * 1024 * 1024)

#define V7_DMA_BUFFER_SIZE       (256 * 1024) /* also the UMD command buffer: virgl streams */
#define V7_PAGING_BUFFER_SIZE    (64 * 1024)
#define V7_ALLOCATION_LIST_SIZE  256
#define V7_PATCH_LIST_SIZE       256

#define V7_VSYNC_PERIOD_100NS    166667 /* ~60 Hz */


/* The host texture for all levels and faces of one texture (host
 * rendering): its members' own host textures are copied into it on the
 * host when they changed (V7Engine::SyncGroups). */
struct V7Group
{
    volatile LONG Refs; /* member allocations */
    UINT Type;          /* V7_GROUP_* */
    UINT Format;        /* D3DDDIFORMAT */
    UINT Levels, Layers;
    UINT Width, Height, Depth;
    UINT ResourceId;    /* 0 until first used (worker) */
    ULONGLONG CtxMask;
    ULONG Copied[6 * 16]; /* members' Version at the last copy */
};

/* One allocation. hAllocation and hDeviceSpecificAllocation both point here. */
struct V7Allocation
{
    V7_ALLOC_INFO Info;

    /* Placement in the memory segment, from Patch / SetVidPnSourceAddress.
     * Resident is FALSE while the allocation lives in system memory. */
    volatile BOOLEAN Resident;
    UINT SegmentId;           /* V7_SEGMENT_ID or V7_APERTURE_ID */
    ULONGLONG SegmentAddress; /* GPU-logical address within that segment */

    /* virtio-gpu resource used for scanout; 0 while none (worker only). */
    UINT ResourceId;
    BOOLEAN BackingAttached;
    ULONGLONG BackingAddress; /* SegmentAddress the backing was attached at */

    BOOLEAN DestroyPending;

    /* Host rendering (virgl): ResourceId is then a 3D texture whose backing
     * is this allocation's memory. Worker only. */
    BOOLEAN Host3D;
    BOOLEAN HostDirty;  /* the GPU wrote it: the host copy is newer */
    BOOLEAN GuestDirty; /* the CPU wrote it: the guest copy is newer */
    ULONG BackingGen;   /* aperture mapping generation the backing was built at */
    ULONGLONG CtxMask;  /* virgl contexts (id % 64) it is attached to */
    UINT LastCtx;       /* the virgl context that last used it: transfers go
                         * through it, so they see that context's rendering */
    V7Group *Group;     /* the texture it is a level or face of, if any */
    ULONG Version;      /* bumped whenever the host copy changes */
};

/* Present and Render receive a context handle, or a device handle when the
 * caller (Windows 7's CDD) submits through its device without creating a
 * context. Both objects therefore begin with the adapter pointer. */
#define V7_KIND_DEVICE  0x44374756u /* 'VG7D' */
#define V7_KIND_CONTEXT 0x43374756u /* 'VG7C' */

struct V7Device
{
    VioGpu7 *pAdapter; /* must be first */
    ULONG Kind;        /* V7_KIND_DEVICE */
    HANDLE hDxgkDevice;
    BOOLEAN SystemDevice;
    /* Host rendering. Windows 7 calls Render with the device handle, so the
     * virgl context belongs to the device. */
    UINT VirglCtx;  /* created on the first virgl submission */
    UINT UploadRes; /* its upload buffer (V7VG_UPLOAD_SIZE) */
    /* Query slots (V7VG_QUERY_SLOTS): one page the host writes results
     * into, and the host buffer of each slot once used. */
    PVOID volatile QueryMem;
    UINT QueryRes[V7VG_QUERY_SLOTS];
    HANDLE Pid;     /* the process that made the device (for the logs) */
};

struct V7Context
{
    VioGpu7 *pAdapter; /* must be first */
    ULONG Kind;        /* V7_KIND_CONTEXT */
    V7Device *pDevice;
    UINT NodeOrdinal;
    BOOLEAN SystemContext;
};

static __forceinline VioGpu7 *V7AdapterFromDeviceOrContext(HANDLE h)
{
    return *reinterpret_cast<VioGpu7 **>(h);
}

/* ------------------------------------------------------------------------ */
/* Command batches                                                           */
/* ------------------------------------------------------------------------ */

enum V7_OP_TYPE
{
    V7_OP_BLT = 1,     /* copy rects between two allocations (CPU) */
    V7_OP_COLORFILL,   /* fill rects of an allocation (CPU) */
    V7_OP_MAP,         /* MAP_APERTURE_SEGMENT */
    V7_OP_UNMAP,       /* UNMAP_APERTURE_SEGMENT */
    V7_OP_FILL,        /* paging FILL: fill a segment range */
    V7_OP_TRANSFER,    /* paging TRANSFER between the segment and/or an MDL */
    V7_OP_DESTROY,     /* release an allocation's resource, then free it */
    V7_OP_VIRGL,       /* a virgl command stream from the UMD (host rendering) */
};

/* One step of a batch. Variable length: rects follow BLT/COLORFILL. */
struct V7Op
{
    LIST_ENTRY Link;
    V7_OP_TYPE Type;
    union
    {
        struct
        {
            V7Allocation *Src;
            V7Allocation *Dst;
            RECT SrcRect;
            RECT DstRect;
            ULONG NumRects; /* destination sub-rects in Rects[] */
        } Blt;
        struct
        {
            V7Allocation *Dst;
            ULONG Color;
            ULONG NumRects;
        } ColorFill;
        struct
        {
            PMDL Mdl;
            ULONG MdlOffsetPages;
            ULONG AperturePage;
            ULONG NumPages;
        } Map;
        struct
        {
            ULONG AperturePage;
            ULONG NumPages;
        } Unmap;
        struct
        {
            ULONGLONG SegmentAddress; /* GPU-logical, either segment */
            SIZE_T Size;
            ULONG Pattern;
        } Fill;
        struct
        {
            SIZE_T Size;
            /* A side is either a segment byte offset or an MDL + offset. */
            BOOLEAN SrcIsMdl;
            ULONGLONG SrcSegmentAddress; /* GPU-logical, either segment */
            PMDL SrcMdl;
            ULONGLONG SrcMdlOffset; /* bytes */
            BOOLEAN DstIsMdl;
            ULONGLONG DstSegmentAddress;
            PMDL DstMdl;
            ULONGLONG DstMdlOffset; /* bytes */
            V7Allocation *Alloc;    /* the allocation being paged */
        } Transfer;
        struct
        {
            V7Allocation *Alloc;
        } Destroy;
        struct
        {
            V7Device *Dev;
            ULONG Dwords, NumRelocs, NumAllocs;
            ULONG *Stream;          /* these point into the op's tail */
            ULONG *Relocs;
            V7Allocation **Allocs;
            UCHAR *Flags;
        } Virgl;
    };
    RECT Rects[1];
};

enum V7_BATCH_STATE
{
    V7_BATCH_PARKED = 1, /* built; its pointer is in a DMA buffer's private data */
    V7_BATCH_SUBMITTED,  /* handed to the worker */
    V7_BATCH_RECLAIMED,  /* never submitted; freed when its slot was reused */
};

struct V7Batch
{
    LIST_ENTRY Link;   /* m_Parked while built and not yet executed */
    volatile LONG State;
    BOOLEAN Paging;
    LIST_ENTRY Ops;
};

/* Stamped into DMA buffer private data: the batch the buffer stands for. */
typedef struct _V7_DMA_PRIVATE
{
    V7Batch *Batch;
} V7_DMA_PRIVATE;

/* Submission ring entry (written at up to DIRQL by SubmitCommand). */
struct V7Submission
{
    V7Batch *Batch; /* NULL: nothing to run, just retire the fence */
    UINT Fence;     /* 0: internal batch */
};
#define V7_RING_SIZE 1024

/* ------------------------------------------------------------------------ */
/* Engine                                                                    */
/* ------------------------------------------------------------------------ */

class V7Engine
{
  public:
    V7Engine();
    ~V7Engine();

    NTSTATUS Start(VioGpu7 *pAdapter, VioGpu7Hw *pHw);
    void Stop(void);

    /* Building (PASSIVE). */
    V7Op *NewOp(V7_OP_TYPE type, ULONG numRects);
    static void FreeOp(V7Op *op);
    /* A fresh batch stamped into priv, reclaiming whatever unsubmitted batch
     * the slot still names. */
    V7Batch *StampBatch(PVOID priv, ULONG privSize);
    /* Paging: VidMm batches several operations into one paging buffer and
     * hands back the same, unadvanced private-data slot for each, so a slot
     * naming the open paging batch continues it. */
    V7Batch *PagingBatch(PVOID priv, ULONG privSize);
    void AddOp(V7Batch *batch, V7Op *op)
    {
        InsertTailList(&batch->Ops, &op->Link);
    }
    void FreeBatch(V7Batch *batch);

    /* Submission (up to DIRQL; never blocks or allocates). */
    void Submit(PVOID priv, ULONG privSize, UINT fence, BOOLEAN paging);
    /* An internal batch with no fence (PASSIVE). */
    void QueueInternal(V7Op *op);

    void Preempt(UINT preemptionFence);
    UINT LastCompletedFence(void)
    {
        return (UINT)m_LastCompletedFence;
    }
    void ResetFromTimeout(void);
    /* Frees an allocation behind any queued work (PASSIVE). */
    void ReleaseAllocationQueued(V7Allocation *alloc)
    {
        ReleaseAllocation(alloc);
    }

    /* Scanout (any IRQL up to DIRQL). */
    void SetPrimary(V7Allocation *alloc, PHYSICAL_ADDRESS address);
    PHYSICAL_ADDRESS GetScanoutAddress(void)
    {
        return m_ScanoutAddress;
    }

    /* The memory segment (valid after Start). */
    PHYSICAL_ADDRESS SegmentPhysicalAddress(void)
    {
        return m_SegPa;
    }
    SIZE_T SegmentSize(void)
    {
        return m_SegSize;
    }
    /* Patch: where an allocation sits for the buffer about to run. */
    static void NotePlacement(V7Allocation *alloc, UINT segmentId, LARGE_INTEGER address)
    {
        if (!alloc)
            return;
        alloc->Resident = (segmentId == V7_SEGMENT_ID || segmentId == V7_APERTURE_ID);
        if (alloc->Resident)
        {
            alloc->SegmentId = segmentId;
            alloc->SegmentAddress = (ULONGLONG)address.QuadPart;
        }
    }

    /* Called from the DPC for each completed command, and by the adapter's
     * DPC routine afterwards. */
    static void CommandDone(void *ctx, void *cmd, void *resp);
    BOOLEAN TakeNotifyDpc(void)
    {
        return InterlockedExchange(&m_NeedNotifyDpc, 0) != 0;
    }

    void EnableVSync(BOOLEAN enable)
    {
        m_VSyncEnabled = enable;
    }

    /* Host rendering (viogpu7_virgl.cpp) */
    BOOLEAN VirglEnabled(void);
    V7Op *NewVirglOp(ULONG dwords, ULONG numRelocs, ULONG numAllocs);
    void DestroyVirglContext(V7Device *dev);
    /* V7GL_OP_QUERY for a device (any thread, PASSIVE). */
    NTSTATUS QueryEscape(V7Device *dev, struct _V7GL_QUERY *q);
    static void GroupRelease(V7Engine *e, V7Group *g);
    void GetScanLine(BOOLEAN *pInVBlank, UINT *pScanLine, UINT height);

  private:
    static VOID WorkerThread(PVOID ctx);
    void WorkerLoop(void);
    void Execute(V7Batch *batch);
    void ExecBlt(V7Op *op);
    void ExecColorFill(V7Op *op);
    void ExecFill(V7Op *op);
    void ExecTransfer(V7Op *op);
    void ExecDestroy(V7Op *op);
    void ExecVirgl(V7Op *op);
    PUCHAR QueryMem(V7Device *dev);
    UINT QueryRes(V7Device *dev, ULONG slot);
    /* Query pages of destroyed devices, for the next ones: the host may
     * still write a late result into one, so they are freed at Stop only. */
    PVOID volatile m_QuerySpare[8];
    void ApplyScanout(void);
    void SyncToGuest(V7Allocation *alloc);
    void UploadToHost(V7Allocation *alloc);
    void WaitIdle(void);
    BOOLEAN AttachBacking(V7Allocation *alloc);
    void CmdCreate3D(UINT id, UINT target, UINT format, UINT bind, UINT width, UINT height, UINT depth = 1,
                     UINT arraySize = 1, UINT lastLevel = 0);
    PULONG SyncGroups(V7Op *op, UINT ctx, PULONG dwords);
    void CmdTransfer3D(BOOLEAN toHost, UINT ctx, V7Allocation *alloc);
    void CmdCtxCreate(UINT ctx);
    void CmdCtxAttach(UINT ctx, UINT id);
    void CmdSubmit3D(UINT ctx, PVOID buf, ULONG size);
    ULONG m_GartGen;
    ULONG m_NextVirglCtx;

    /* Segment access: a GPU-logical address in either segment to a kernel
     * VA, or NULL unless size bytes from there are mapped contiguously. */
    PUCHAR GpuVa(ULONGLONG address, SIZE_T size);
    PUCHAR AllocVa(V7Allocation *alloc);
    void ExecMap(V7Op *op);
    void ExecUnmap(V7Op *op);
    void UnmapView(ULONG page, ULONG count);

    /* Host resources for scanout (worker). */
    void EnsureHostResource(V7Allocation *alloc);
    void ReleaseHostResource(V7Allocation *alloc);
    void PushToHost(V7Allocation *alloc, const RECT *rects, ULONG count, const RECT *bounds);

    /* virtio commands with completion tracking (worker, PASSIVE). */
    PVOID AllocCmd(PGPU_VBUFFER *vbuf, int size);
    void Queue(PGPU_VBUFFER vbuf);
    void CmdCreate2D(UINT id, UINT format, UINT width, UINT height);
    void CmdUnref(UINT id);
    void CmdAttachBacking(UINT id, PGPU_MEM_ENTRY ents, UINT nents);
    void CmdDetachBacking(UINT id);
    void CmdSetScanout(UINT id, UINT width, UINT height);
    void CmdTransfer2D(UINT id, ULONGLONG offset, const RECT *r);
    void CmdFlush(UINT id, const RECT *r);

    /* Fences. */
    void RetireFences(BOOLEAN fromDpc);
    void NotifyInterrupt(const DXGKARGCB_NOTIFY_INTERRUPT_DATA *data);
    void ReleaseAllocation(V7Allocation *alloc);
    static BOOLEAN SyncNotify(PVOID ctx);
    static VOID VSyncDpc(PKDPC dpc, PVOID ctx, PVOID a1, PVOID a2);
    static VOID KickDpc(PKDPC dpc, PVOID ctx, PVOID a1, PVOID a2);

  private:
    VioGpu7 *m_pAdapter;
    VioGpu7Hw *m_pHw;
    BOOLEAN m_Started;

    KSPIN_LOCK m_Lock;      /* m_Parked, m_PagingBatch, internal queue */
    LIST_ENTRY m_Parked;    /* built, not yet executed */
    LIST_ENTRY m_Internal;  /* internal ops, run before the next ring entry */
    V7Batch *volatile m_PagingBatch;

    /* Single producer (SubmitCommand) / single consumer (worker) ring. */
    V7Submission m_Ring[V7_RING_SIZE];
    volatile LONG m_RingHead;
    LONG m_RingTail;
    KSPIN_LOCK m_MarkLock;  /* m_Marks and fence reporting */

    /* Fence retirement: (fence, last command seq) pairs, in order. */
    struct FenceMark
    {
        LIST_ENTRY Link;
        UINT Fence;
        LONGLONG Seq;
    };
    LIST_ENTRY m_Marks;
    volatile LONGLONG m_IssuedSeq;    /* worker */
    volatile LONGLONG m_CompletedSeq; /* DPC */
    volatile LONG m_LastCompletedFence;
    volatile LONG m_LastSubmittedFence;
    volatile LONG m_PreemptFence; /* 0: none pending */
    volatile LONG m_NeedNotifyDpc;

    /* Aperture GART: per page, its PFN and kernel VA (a partial MDL view
     * starting at that page is recorded in m_GartMdl). */
    PFN_NUMBER *m_GartPfn;
    PVOID *m_GartVa;
    PMDL *m_GartMdl;

    /* The memory segment */
    PUCHAR m_SegVa;
    PHYSICAL_ADDRESS m_SegPa;
    SIZE_T m_SegSize;

    /* Worker */
    PETHREAD m_pThread;
    KEVENT m_WorkEvent;
    volatile LONG m_StopThread;
    KDPC m_KickDpc;

    /* Scanout and vsync */
    KSPIN_LOCK m_ScanoutLock;
    V7Allocation *volatile m_PendingPrimary;

    /* Debug builds: time spent per op type, logged every 5 seconds */
    LONGLONG m_StatTicks[8];
    ULONG m_StatCount[8];
    ULONGLONG m_StatPixels;
    ULONG m_StatScanouts, m_StatBatches;
    LONGLONG m_StatStart;
    void StatsTick(void);
    volatile LONG m_PrimaryChanged;
    PHYSICAL_ADDRESS m_PendingAddress;
    V7Allocation *m_ScanoutAlloc; /* worker */
    PHYSICAL_ADDRESS m_ScanoutAddress;
    KTIMER m_VSyncTimer;
    KDPC m_VSyncDpc;
    volatile BOOLEAN m_VSyncEnabled;
    LARGE_INTEGER m_VSyncBase;
};
