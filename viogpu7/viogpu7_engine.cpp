/*
 * viogpu7: the command engine (see viogpu7_wddm.h for the model).
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "helper.h"
#include "driver.h"
#include "viogpu7.h"
#include "baseobj.h"


UINT ColorFormat(UINT format);

V7Engine::V7Engine()
    : m_pAdapter(NULL), m_pHw(NULL), m_Started(FALSE), m_PagingBatch(NULL), m_RingHead(0), m_RingTail(0),
      m_IssuedSeq(0), m_CompletedSeq(0), m_LastCompletedFence(0), m_LastSubmittedFence(0), m_PreemptFence(0),
      m_NeedNotifyDpc(0), m_GartPfn(NULL), m_GartVa(NULL), m_GartMdl(NULL), m_SegVa(NULL), m_SegSize(0), m_pThread(NULL), m_StopThread(0),
      m_PendingPrimary(NULL), m_PrimaryChanged(0), m_ScanoutAlloc(NULL), m_VSyncEnabled(FALSE)
{
    for (ULONG i = 0; i < ARRAYSIZE(m_QuerySpare); i++)
    {
        m_QuerySpare[i] = NULL;
    }
    KeInitializeSpinLock(&m_Lock);
    KeInitializeSpinLock(&m_MarkLock);
    RtlZeroMemory(m_StatTicks, sizeof(m_StatTicks));
    RtlZeroMemory(m_StatCount, sizeof(m_StatCount));
    m_StatPixels = 0;
    m_StatScanouts = m_StatBatches = 0;
    m_StatStart = 0;
    m_GartGen = 1;
    m_NextVirglCtx = 0;
    KeInitializeSpinLock(&m_ScanoutLock);
    InitializeListHead(&m_Parked);
    InitializeListHead(&m_Internal);
    InitializeListHead(&m_Marks);
    KeInitializeEvent(&m_WorkEvent, SynchronizationEvent, FALSE);
    KeInitializeDpc(&m_KickDpc, KickDpc, this);
    KeInitializeTimerEx(&m_VSyncTimer, NotificationTimer);
    KeInitializeDpc(&m_VSyncDpc, VSyncDpc, this);
    m_PendingAddress.QuadPart = 0;
    m_ScanoutAddress.QuadPart = 0;
    m_VSyncBase.QuadPart = 0;
    m_SegPa.QuadPart = 0;
    RtlZeroMemory(m_Ring, sizeof(m_Ring));
}

V7Engine::~V7Engine()
{
    Stop();
}

NTSTATUS V7Engine::Start(VioGpu7 *pAdapter, VioGpu7Hw *pHw)
{
    PAGED_CODE();
    HANDLE thread;
    NTSTATUS status;
    LARGE_INTEGER due;

    if (m_Started)
    {
        return STATUS_SUCCESS;
    }
    m_pAdapter = pAdapter;
    m_pHw = pHw;

    {
        SIZE_T n = (SIZE_T)V7_APERTURE_PAGES;
        m_GartPfn = (PFN_NUMBER *)ExAllocatePoolWithTag(NonPagedPool, n * sizeof(PFN_NUMBER), V7_TAG);
        m_GartVa = (PVOID *)ExAllocatePoolWithTag(NonPagedPool, n * sizeof(PVOID), V7_TAG);
        m_GartMdl = (PMDL *)ExAllocatePoolWithTag(NonPagedPool, n * sizeof(PMDL), V7_TAG);
        if (!m_GartPfn || !m_GartVa || !m_GartMdl)
        {
            Stop();
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        RtlZeroMemory(m_GartPfn, n * sizeof(PFN_NUMBER));
        RtlZeroMemory(m_GartVa, n * sizeof(PVOID));
        RtlZeroMemory(m_GartMdl, n * sizeof(PMDL));
    }

    /* The memory segment: physically contiguous, so a surface's virtio-gpu
     * backing is one range. Take the largest size the system can give. */
    {
        PHYSICAL_ADDRESS low, high, boundary;
        low.QuadPart = 0;
        high.QuadPart = (LONGLONG)0xFFFFFFFFFFLL;
        boundary.QuadPart = 0;
        /* Physical memory may be fragmented by the time the display driver
         * starts; take the largest block on offer. VidMm evicts to system
         * memory when the segment is full. */
        for (SIZE_T size = (SIZE_T)V7_SEGMENT_SIZE_MAX; size >= (SIZE_T)V7_SEGMENT_SIZE_MIN;
             size -= (SIZE_T)V7_SEGMENT_SIZE_STEP)
        {
            m_SegVa = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(size, low, high, boundary, MmCached);
            if (!m_SegVa)
            {
                m_SegVa = (PUCHAR)MmAllocateContiguousMemory(size, high);
            }
            if (m_SegVa)
            {
                m_SegSize = size;
                break;
            }
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: no %llu MiB contiguous block\n", (ULONGLONG)(size >> 20)));
        }
        if (!m_SegVa)
        {
            Stop();
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        m_SegPa = MmGetPhysicalAddress(m_SegVa);
        RtlZeroMemory(m_SegVa, m_SegSize);
        DbgPrint(TRACE_LEVEL_INFORMATION,
                 ("viogpu7: memory segment %llu MiB at PA %llx\n", (ULONGLONG)(m_SegSize >> 20), m_SegPa.QuadPart));
    }

    m_StopThread = 0;
    status = PsCreateSystemThread(&thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, WorkerThread, this);
    if (!NT_SUCCESS(status))
    {
        Stop();
        return status;
    }
    ObReferenceObjectByHandle(thread, THREAD_ALL_ACCESS, NULL, KernelMode, (PVOID *)&m_pThread, NULL);
    ZwClose(thread);

    KeQueryTickCount(&m_VSyncBase);
    m_VSyncBase.QuadPart = KeQueryInterruptTime();
    due.QuadPart = -(LONGLONG)V7_VSYNC_PERIOD_100NS;
    KeSetTimerEx(&m_VSyncTimer, due, 16, &m_VSyncDpc);

    m_Started = TRUE;
    DbgPrint(TRACE_LEVEL_INFORMATION, ("viogpu7: engine started\n"));
    return STATUS_SUCCESS;
}

void V7Engine::Stop(void)
{
    if (m_Started)
    {
        KeCancelTimer(&m_VSyncTimer);
        KeFlushQueuedDpcs();
        InterlockedExchange(&m_StopThread, 1);
        KeSetEvent(&m_WorkEvent, IO_NO_INCREMENT, FALSE);
        if (m_pThread)
        {
            KeWaitForSingleObject(m_pThread, Executive, KernelMode, FALSE, NULL);
            ObDereferenceObject(m_pThread);
            m_pThread = NULL;
        }
        m_Started = FALSE;
    }
    for (ULONG i = 0; i < ARRAYSIZE(m_QuerySpare); i++)
    {
        PVOID p = InterlockedExchangePointer(&m_QuerySpare[i], NULL);
        if (p)
        {
            ExFreePoolWithTag(p, V7_TAG);
        }
    }
    if (m_GartVa && m_GartMdl)
    {
        UnmapView(0, (ULONG)V7_APERTURE_PAGES);
    }
    if (m_GartPfn)
    {
        ExFreePoolWithTag(m_GartPfn, V7_TAG);
        m_GartPfn = NULL;
    }
    if (m_GartVa)
    {
        ExFreePoolWithTag(m_GartVa, V7_TAG);
        m_GartVa = NULL;
    }
    if (m_GartMdl)
    {
        ExFreePoolWithTag(m_GartMdl, V7_TAG);
        m_GartMdl = NULL;
    }
    if (m_SegVa)
    {
        MmFreeContiguousMemory(m_SegVa);
        m_SegVa = NULL;
        m_SegSize = 0;
    }
}

/* ------------------------------------------------------------------------ */
/* Building                                                                  */
/* ------------------------------------------------------------------------ */

V7Op *V7Engine::NewOp(V7_OP_TYPE type, ULONG numRects)
{
    SIZE_T size = FIELD_OFFSET(V7Op, Rects) + (SIZE_T)max(numRects, 1) * sizeof(RECT);
    V7Op *op = (V7Op *)ExAllocatePoolWithTag(NonPagedPool, size, V7_TAG);
    if (op)
    {
        RtlZeroMemory(op, size);
        op->Type = type;
    }
    return op;
}

void V7Engine::FreeOp(V7Op *op)
{
    ExFreePoolWithTag(op, V7_TAG);
}

void V7Engine::FreeBatch(V7Batch *batch)
{
    while (!IsListEmpty(&batch->Ops))
    {
        FreeOp(CONTAINING_RECORD(RemoveHeadList(&batch->Ops), V7Op, Link));
    }
    ExFreePoolWithTag(batch, V7_TAG);
}

static V7Batch *SlotBatch(PVOID priv, ULONG privSize)
{
    if (priv == NULL || privSize < sizeof(V7_DMA_PRIVATE))
    {
        return NULL;
    }
    return ((V7_DMA_PRIVATE *)priv)->Batch;
}

V7Batch *V7Engine::StampBatch(PVOID priv, ULONG privSize)
{
    KIRQL irql;
    V7Batch *old = SlotBatch(priv, privSize);
    V7Batch *batch;

    if (priv == NULL || privSize < sizeof(V7_DMA_PRIVATE))
    {
        return NULL;
    }

    /* A DMA buffer that was built but never submitted still names its
     * batch; reclaim it unrun. Only trust the pointer if it is parked. */
    KeAcquireSpinLock(&m_Lock, &irql);
    if (old)
    {
        for (PLIST_ENTRY e = m_Parked.Flink; e != &m_Parked; e = e->Flink)
        {
            V7Batch *b = CONTAINING_RECORD(e, V7Batch, Link);
            if (b == old && b != m_PagingBatch &&
                InterlockedCompareExchange(&b->State, V7_BATCH_RECLAIMED, V7_BATCH_PARKED) == V7_BATCH_PARKED)
            {
                RemoveEntryList(&b->Link);
                KeReleaseSpinLock(&m_Lock, irql);
                FreeBatch(b);
                KeAcquireSpinLock(&m_Lock, &irql);
                break;
            }
        }
    }
    KeReleaseSpinLock(&m_Lock, irql);

    batch = (V7Batch *)ExAllocatePoolWithTag(NonPagedPool, sizeof(V7Batch), V7_TAG);
    if (!batch)
    {
        ((V7_DMA_PRIVATE *)priv)->Batch = NULL;
        return NULL;
    }
    RtlZeroMemory(batch, sizeof(*batch));
    InitializeListHead(&batch->Ops);
    batch->State = V7_BATCH_PARKED;

    KeAcquireSpinLock(&m_Lock, &irql);
    InsertTailList(&m_Parked, &batch->Link);
    KeReleaseSpinLock(&m_Lock, irql);

    ((V7_DMA_PRIVATE *)priv)->Batch = batch;
    return batch;
}

V7Batch *V7Engine::PagingBatch(PVOID priv, ULONG privSize)
{
    V7Batch *current = m_PagingBatch;
    if (current && SlotBatch(priv, privSize) == current && current->State == V7_BATCH_PARKED)
    {
        return current;
    }
    V7Batch *batch = StampBatch(priv, privSize);
    if (batch)
    {
        batch->Paging = TRUE;
        m_PagingBatch = batch;
    }
    return batch;
}

/* ------------------------------------------------------------------------ */
/* Submission                                                                */
/* ------------------------------------------------------------------------ */

void V7Engine::Submit(PVOID priv, ULONG privSize, UINT fence, BOOLEAN paging)
{
    V7Batch *batch = SlotBatch(priv, privSize);
    LONG head = m_RingHead;

    if (batch && InterlockedCompareExchange(&batch->State, V7_BATCH_SUBMITTED, V7_BATCH_PARKED) != V7_BATCH_PARKED)
    {
        batch = NULL; /* already consumed: run nothing, still retire the fence */
    }
    if (priv && privSize >= sizeof(V7_DMA_PRIVATE))
    {
        ((V7_DMA_PRIVATE *)priv)->Batch = NULL;
    }
    if (paging || batch == m_PagingBatch)
    {
        InterlockedCompareExchangePointer((PVOID volatile *)&m_PagingBatch, NULL, batch);
    }

    if (head - m_RingTail >= V7_RING_SIZE)
    {
        /* Cannot happen with dxgkrnl's in-flight limits; drop the work but
         * keep the fence moving. */
        DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: submission ring full, fence %u runs nothing\n", fence));
        batch = NULL;
    }
    m_Ring[head % V7_RING_SIZE].Batch = batch;
    m_Ring[head % V7_RING_SIZE].Fence = fence;
    KeMemoryBarrier();
    InterlockedExchange(&m_LastSubmittedFence, (LONG)fence);
    InterlockedIncrement(&m_RingHead);
    KeInsertQueueDpc(&m_KickDpc, NULL, NULL);
}

void V7Engine::QueueInternal(V7Op *op)
{
    KIRQL irql;
    KeAcquireSpinLock(&m_Lock, &irql);
    InsertTailList(&m_Internal, &op->Link);
    KeReleaseSpinLock(&m_Lock, irql);
    KeSetEvent(&m_WorkEvent, IO_NO_INCREMENT, FALSE);
}

void V7Engine::Preempt(UINT preemptionFence)
{
    InterlockedExchange(&m_PreemptFence, (LONG)preemptionFence);
    KeInsertQueueDpc(&m_KickDpc, NULL, NULL);
}

void V7Engine::SetPrimary(V7Allocation *alloc, PHYSICAL_ADDRESS address)
{
    LARGE_INTEGER a;
    a.QuadPart = address.QuadPart;
    NotePlacement(alloc, V7_SEGMENT_ID, a);
    m_PendingAddress = address;
    m_ScanoutAddress = address;
    InterlockedExchangePointer((PVOID volatile *)&m_PendingPrimary, alloc);
    InterlockedExchange(&m_PrimaryChanged, 1);
    KeInsertQueueDpc(&m_KickDpc, NULL, NULL);
}

VOID V7Engine::KickDpc(PKDPC dpc, PVOID ctx, PVOID a1, PVOID a2)
{
    UNREFERENCED_PARAMETER(dpc);
    UNREFERENCED_PARAMETER(a1);
    UNREFERENCED_PARAMETER(a2);
    V7Engine *e = (V7Engine *)ctx;
    KeSetEvent(&e->m_WorkEvent, IO_NO_INCREMENT, FALSE);
}

void V7Engine::ResetFromTimeout(void)
{
    KIRQL irql;
    /* Everything submitted is abandoned; dxgkrnl resubmits what it wants. */
    m_RingTail = m_RingHead;
    KeAcquireSpinLock(&m_MarkLock, &irql);
    while (!IsListEmpty(&m_Marks))
    {
        ExFreePoolWithTag(CONTAINING_RECORD(RemoveHeadList(&m_Marks), FenceMark, Link), V7_TAG);
    }
    m_LastCompletedFence = m_LastSubmittedFence;
    m_PreemptFence = 0;
    KeReleaseSpinLock(&m_MarkLock, irql);
}

/* ------------------------------------------------------------------------ */
/* Worker                                                                    */
/* ------------------------------------------------------------------------ */

VOID V7Engine::WorkerThread(PVOID ctx)
{
    ((V7Engine *)ctx)->WorkerLoop();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

void V7Engine::WorkerLoop(void)
{
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);

    for (;;)
    {
        KeWaitForSingleObject(&m_WorkEvent, Executive, KernelMode, FALSE, NULL);
        if (m_StopThread)
        {
            break;
        }

        for (;;)
        {
            KIRQL irql;
            BOOLEAN did = FALSE;

            /* Internal ops (allocation teardown) first: they carry no fence. */
            KeAcquireSpinLock(&m_Lock, &irql);
            while (!IsListEmpty(&m_Internal))
            {
                V7Op *op = CONTAINING_RECORD(RemoveHeadList(&m_Internal), V7Op, Link);
                KeReleaseSpinLock(&m_Lock, irql);
                if (op->Type == V7_OP_DESTROY)
                {
                    ExecDestroy(op);
                }
                FreeOp(op);
                did = TRUE;
                KeAcquireSpinLock(&m_Lock, &irql);
            }
            KeReleaseSpinLock(&m_Lock, irql);

            if (InterlockedExchange(&m_PrimaryChanged, 0))
            {
                ApplyScanout();
                did = TRUE;
            }

            if (m_RingTail != m_RingHead)
            {
                KeMemoryBarrier();
                V7Submission sub = m_Ring[m_RingTail % V7_RING_SIZE];
                m_RingTail++;

                if (sub.Batch)
                {
                    KeAcquireSpinLock(&m_Lock, &irql);
                    RemoveEntryList(&sub.Batch->Link);
                    KeReleaseSpinLock(&m_Lock, irql);
                    Execute(sub.Batch);
                    FreeBatch(sub.Batch);
                }

                FenceMark *mark = (FenceMark *)ExAllocatePoolWithTag(NonPagedPool, sizeof(FenceMark), V7_TAG);
                if (mark)
                {
                    mark->Fence = sub.Fence;
                    mark->Seq = m_IssuedSeq;
                    KeAcquireSpinLock(&m_MarkLock, &irql);
                    InsertTailList(&m_Marks, &mark->Link);
                    KeReleaseSpinLock(&m_MarkLock, irql);
                }
                did = TRUE;
            }

            RetireFences(FALSE);
            StatsTick();
            if (!did)
            {
                break;
            }
        }
    }
}

void V7Engine::Execute(V7Batch *batch)
{
    m_StatBatches++;
    for (PLIST_ENTRY e = batch->Ops.Flink; e != &batch->Ops; e = e->Flink)
    {
        V7Op *op = CONTAINING_RECORD(e, V7Op, Link);
#if DBG
        LONGLONG t0 = KeQueryPerformanceCounter(NULL).QuadPart;
#endif
        switch (op->Type)
        {
            case V7_OP_BLT:
                ExecBlt(op);
                break;
            case V7_OP_COLORFILL:
                ExecColorFill(op);
                break;
            case V7_OP_MAP:
                ExecMap(op);
                break;
            case V7_OP_UNMAP:
                ExecUnmap(op);
                break;
            case V7_OP_FILL:
                ExecFill(op);
                break;
            case V7_OP_TRANSFER:
                ExecTransfer(op);
                break;
            case V7_OP_VIRGL:
                ExecVirgl(op);
                break;
            default:
                break;
        }
#if DBG
        if (op->Type < 8)
        {
            m_StatTicks[op->Type] += KeQueryPerformanceCounter(NULL).QuadPart - t0;
            m_StatCount[op->Type]++;
        }
#endif
    }
}

/* Debug builds: one line every 5 seconds on where the engine's time went. */
void V7Engine::StatsTick(void)
{
#if DBG
    LARGE_INTEGER f;
    LONGLONG now = KeQueryPerformanceCounter(&f).QuadPart;
    if (!m_StatStart)
    {
        m_StatStart = now;
        return;
    }
    if (now - m_StatStart < 5 * f.QuadPart)
        return;
    LONGLONG us = f.QuadPart / 1000000 ? f.QuadPart / 1000000 : 1;
    LONGLONG span = (now - m_StatStart) / us;
    DbgPrint(TRACE_LEVEL_INFORMATION,
             ("viogpu7: engine %lld ms: %u batches, %u scanout updates, commands %lld issued %lld done, fence %u/%u; "
              "blt %u ops %lld ms (%llu Kpx), "
              "colorfill %u ops %lld ms, fill %u/%lld ms, transfer %u/%lld ms, map %u/%lld ms\n",
              span / 1000, m_StatBatches, m_StatScanouts, m_IssuedSeq, m_CompletedSeq, m_LastCompletedFence,
              m_LastSubmittedFence,
              m_StatCount[V7_OP_BLT], m_StatTicks[V7_OP_BLT] / us / 1000, m_StatPixels / 1000,
              m_StatCount[V7_OP_COLORFILL], m_StatTicks[V7_OP_COLORFILL] / us / 1000,
              m_StatCount[V7_OP_FILL], m_StatTicks[V7_OP_FILL] / us / 1000,
              m_StatCount[V7_OP_TRANSFER], m_StatTicks[V7_OP_TRANSFER] / us / 1000,
              m_StatCount[V7_OP_MAP], m_StatTicks[V7_OP_MAP] / us / 1000));
    RtlZeroMemory(m_StatTicks, sizeof(m_StatTicks));
    RtlZeroMemory(m_StatCount, sizeof(m_StatCount));
    m_StatPixels = 0;
    m_StatScanouts = m_StatBatches = 0;
    m_StatStart = now;
#endif
}

/* ------------------------------------------------------------------------ */
/* The memory segment                                                        */
/* ------------------------------------------------------------------------ */

PUCHAR V7Engine::GpuVa(ULONGLONG address, SIZE_T size)
{
    if (address >= V7_APERTURE_BASE && address < V7_APERTURE_BASE + V7_APERTURE_SIZE)
    {
        ULONGLONG off = address - V7_APERTURE_BASE;
        ULONGLONG page = off / PAGE_SIZE;
        if (!m_GartVa || m_GartVa[page] == NULL || size > V7_APERTURE_SIZE - off)
        {
            return NULL;
        }
        PUCHAR va = (PUCHAR)m_GartVa[page] + (off % PAGE_SIZE);
        /* Require the whole range in one contiguous view. */
        ULONGLONG last = (off + (size ? size - 1 : 0)) / PAGE_SIZE;
        for (ULONGLONG p = page + 1; p <= last; p++)
        {
            if (m_GartVa[p] != (PUCHAR)m_GartVa[p - 1] + PAGE_SIZE)
            {
                return NULL;
            }
        }
        return va;
    }
    if (address >= V7_SEGMENT_BASE)
    {
        ULONGLONG off = address - V7_SEGMENT_BASE;
        if (m_SegVa && off <= m_SegSize && size <= m_SegSize - off)
        {
            return m_SegVa + off;
        }
    }
    return NULL;
}

PUCHAR V7Engine::AllocVa(V7Allocation *alloc)
{
    if (!alloc || !alloc->Resident)
    {
        return NULL;
    }
    return GpuVa(alloc->SegmentAddress, (SIZE_T)alloc->Info.Size);
}

void V7Engine::ExecMap(V7Op *op)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: MAP page=%u n=%u\n", op->Map.AperturePage, op->Map.NumPages));
    ULONG first = op->Map.AperturePage;
    ULONG count = op->Map.NumPages;
    PMDL src = op->Map.Mdl;

    if (!src || count == 0 || (ULONGLONG)first + count > V7_APERTURE_PAGES)
    {
        return;
    }
    PPFN_NUMBER pfns = MmGetMdlPfnArray(src);
    for (ULONG i = 0; i < count; i++)
    {
        m_GartPfn[first + i] = pfns[op->Map.MdlOffsetPages + i];
    }
    m_GartGen++; /* host textures over these pages re-attach their backing */

    /* A kernel view of exactly these pages, through a partial MDL. */
    PUCHAR base = (PUCHAR)MmGetMdlVirtualAddress(src) + (SIZE_T)op->Map.MdlOffsetPages * PAGE_SIZE;
    PMDL part = IoAllocateMdl(base, count * PAGE_SIZE, FALSE, FALSE, NULL);
    PVOID va = NULL;
    if (part)
    {
        IoBuildPartialMdl(src, part, base, count * PAGE_SIZE);
        va = MmMapLockedPagesSpecifyCache(part, KernelMode, MmCached, NULL, FALSE, NormalPagePriority);
        if (!va)
        {
            IoFreeMdl(part);
            part = NULL;
        }
    }
    UnmapView(first, count);
    if (va)
    {
        m_GartMdl[first] = part;
        for (ULONG i = 0; i < count; i++)
        {
            m_GartVa[first + i] = (PUCHAR)va + (SIZE_T)i * PAGE_SIZE;
        }
    }
    else
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: cannot map %u aperture pages\n", count));
    }
}

/* Tears down the views that start inside [page, page + count). */
void V7Engine::UnmapView(ULONG page, ULONG count)
{
    for (ULONG i = page; i < page + count && i < V7_APERTURE_PAGES; i++)
    {
        PMDL part = m_GartMdl[i];
        if (part)
        {
            ULONG pages = (ULONG)(MmGetMdlByteCount(part) / PAGE_SIZE);
            MmUnmapLockedPages(m_GartVa[i], part);
            IoFreeMdl(part);
            m_GartMdl[i] = NULL;
            for (ULONG j = 0; j < pages && i + j < V7_APERTURE_PAGES; j++)
            {
                m_GartVa[i + j] = NULL;
            }
        }
    }
}

void V7Engine::ExecUnmap(V7Op *op)
{
    m_GartGen++;
    ULONG first = op->Unmap.AperturePage;
    ULONG count = op->Unmap.NumPages;
    if ((ULONGLONG)first + count > V7_APERTURE_PAGES)
    {
        return;
    }
    UnmapView(first, count);
    for (ULONG i = 0; i < count; i++)
    {
        m_GartPfn[first + i] = 0;
        m_GartVa[first + i] = NULL;
    }
}

void V7Engine::ExecFill(V7Op *op)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: FILL addr=%llx size=%llx\n", op->Fill.SegmentAddress, (ULONGLONG)op->Fill.Size));
    PULONG va = (PULONG)GpuVa(op->Fill.SegmentAddress, op->Fill.Size);
    if (!va)
    {
        return;
    }
    for (SIZE_T i = 0; i < op->Fill.Size / sizeof(ULONG); i++)
    {
        va[i] = op->Fill.Pattern;
    }
}

/* Copies Size bytes; either side is a segment range or an MDL range. */
void V7Engine::ExecTransfer(V7Op *op)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: TRANSFER size=%llx srcMdl=%d dstMdl=%d\n", (ULONGLONG)op->Transfer.Size, op->Transfer.SrcIsMdl, op->Transfer.DstIsMdl));
    SIZE_T size = op->Transfer.Size;
    PUCHAR s, d;
    /* Paging out an allocation the GPU drew: its guest copy first */
    if (op->Transfer.Alloc && !op->Transfer.SrcIsMdl)
        SyncToGuest(op->Transfer.Alloc);

    if (op->Transfer.SrcIsMdl)
    {
        s = (PUCHAR)MmGetSystemAddressForMdlSafe(op->Transfer.SrcMdl, NormalPagePriority);
        s = s ? s + op->Transfer.SrcMdlOffset : NULL;
    }
    else
    {
        s = GpuVa(op->Transfer.SrcSegmentAddress, size);
    }
    if (op->Transfer.DstIsMdl)
    {
        d = (PUCHAR)MmGetSystemAddressForMdlSafe(op->Transfer.DstMdl, NormalPagePriority);
        d = d ? d + op->Transfer.DstMdlOffset : NULL;
    }
    else
    {
        d = GpuVa(op->Transfer.DstSegmentAddress, size);
    }
    if (!s || !d)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: TRANSFER outside the segment\n"));
        return;
    }
    RtlMoveMemory(d, s, size);
    if (op->Transfer.Alloc && !op->Transfer.DstIsMdl && op->Transfer.Alloc->Host3D)
        op->Transfer.Alloc->GuestDirty = TRUE; /* paged in: the guest copy is current */
}

/* ------------------------------------------------------------------------ */
/* 2D operations (CPU)                                                       */
/* ------------------------------------------------------------------------ */

static void ClipRect(RECT *r, LONG w, LONG h)
{
    r->left = max(r->left, 0);
    r->top = max(r->top, 0);
    r->right = min(r->right, w);
    r->bottom = min(r->bottom, h);
}

void V7Engine::ExecBlt(V7Op *op)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: BLT %p -> %p rects=%u\n", op->Blt.Src, op->Blt.Dst, op->Blt.NumRects));
    V7Allocation *src = op->Blt.Src, *dst = op->Blt.Dst;
    PUCHAR sva = AllocVa(src), dva = AllocVa(dst);
    RECT bounds = {MAXLONG, MAXLONG, MINLONG, MINLONG};
    ULONG bpp;

    if (!sva || !dva || src->Info.BytesPerPixel != dst->Info.BytesPerPixel)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: BLT skipped (src %p res=%d seg=%u addr=%llx | dst %p)\n", sva, src->Resident, src->SegmentId, src->SegmentAddress, dva));
        return;
    }
    bpp = dst->Info.BytesPerPixel;
    /* Host rendering: read what the GPU drew before the CPU uses it */
    SyncToGuest(src);
    SyncToGuest(dst);
    LONG dx = op->Blt.SrcRect.left - op->Blt.DstRect.left;
    LONG dy = op->Blt.SrcRect.top - op->Blt.DstRect.top;

    for (ULONG i = 0; i < op->Blt.NumRects; i++)
    {
        RECT r = op->Rects[i];
        ClipRect(&r, (LONG)dst->Info.Width, (LONG)dst->Info.Height);
        /* Keep the source inside its surface too. */
        r.left = max(r.left, -dx);
        r.top = max(r.top, -dy);
        r.right = min(r.right, (LONG)src->Info.Width - dx);
        r.bottom = min(r.bottom, (LONG)src->Info.Height - dy);
        if (r.left >= r.right || r.top >= r.bottom)
        {
            continue;
        }
        SIZE_T rowBytes = (SIZE_T)(r.right - r.left) * bpp;
        LONG rows = r.bottom - r.top;
        m_StatPixels += (ULONGLONG)(r.right - r.left) * rows;
        /* Overlapping copies within one surface go bottom-up when moving down. */
        BOOLEAN reverse = (src == dst && dy < 0);
        for (LONG k = 0; k < rows; k++)
        {
            LONG y = reverse ? (r.bottom - 1 - k) : (r.top + k);
            PUCHAR d = dva + (SIZE_T)y * dst->Info.Pitch + (SIZE_T)r.left * bpp;
            PUCHAR s = sva + (SIZE_T)(y + dy) * src->Info.Pitch + (SIZE_T)(r.left + dx) * bpp;
            RtlMoveMemory(d, s, rowBytes);
        }
        bounds.left = min(bounds.left, r.left);
        bounds.top = min(bounds.top, r.top);
        bounds.right = max(bounds.right, r.right);
        bounds.bottom = max(bounds.bottom, r.bottom);
    }
    if (bounds.left < bounds.right)
    {
        if (dst->Host3D)
            dst->GuestDirty = TRUE;
        PushToHost(dst, op->Rects, op->Blt.NumRects, &bounds);
    }
}

void V7Engine::ExecColorFill(V7Op *op)
{
    V7Allocation *dst = op->ColorFill.Dst;
    PUCHAR dva = AllocVa(dst);
    RECT bounds = {MAXLONG, MAXLONG, MINLONG, MINLONG};

    if (!dva || dst->Info.BytesPerPixel != 4)
    {
        return;
    }
    SyncToGuest(dst);
    for (ULONG i = 0; i < op->ColorFill.NumRects; i++)
    {
        RECT r = op->Rects[i];
        ClipRect(&r, (LONG)dst->Info.Width, (LONG)dst->Info.Height);
        if (r.left >= r.right || r.top >= r.bottom)
        {
            continue;
        }
        for (LONG y = r.top; y < r.bottom; y++)
        {
            PULONG p = (PULONG)(dva + (SIZE_T)y * dst->Info.Pitch) + r.left;
            for (LONG x = r.left; x < r.right; x++)
            {
                *p++ = op->ColorFill.Color;
            }
        }
        bounds.left = min(bounds.left, r.left);
        bounds.top = min(bounds.top, r.top);
        bounds.right = max(bounds.right, r.right);
        bounds.bottom = max(bounds.bottom, r.bottom);
    }
    if (bounds.left < bounds.right)
    {
        if (dst->Host3D)
            dst->GuestDirty = TRUE;
        PushToHost(dst, op->Rects, op->ColorFill.NumRects, &bounds);
    }
}

/* ------------------------------------------------------------------------ */
/* Host resources and scanout                                                */
/* ------------------------------------------------------------------------ */

void V7Engine::EnsureHostResource(V7Allocation *alloc)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: EnsureHostResource %p resident=%d addr=%llx res=%u att=%d\n", alloc, alloc->Resident, alloc->SegmentAddress, alloc->ResourceId, alloc->BackingAttached));
    if (!alloc->Resident || !AllocVa(alloc))
    {
        return;
    }
    UINT32 hostW = alloc->Info.Width, hostH = alloc->Info.Height;
    UINT vgFormat = VirglEnabled() ? V7VgHostShape(alloc->Info.Format, &hostW, &hostH) : 0;
    if (vgFormat)
    {
        /* Host rendering: a 3D texture, which also serves for scanout. */
        if (alloc->ResourceId == 0)
        {
            UINT bind = 1u << 3; /* sampler view */
            if (V7VgIsDepth(alloc->Info.Format))
                bind |= 1u << 0; /* depth/stencil */
            else if (vgFormat != 9 && vgFormat != 10 && vgFormat != 12 && (vgFormat < 105 || vgFormat > 108) &&
                     !V7VgIsVideo(alloc->Info.Format))
                bind |= 1u << 1; /* render target */
            alloc->ResourceId = m_pHw->m_Idr.GetId();
            if (alloc->Info.Depth > 1)
                CmdCreate3D(alloc->ResourceId, 3 /* PIPE_TEXTURE_3D */, vgFormat, 1u << 3, alloc->Info.Width,
                            alloc->Info.Height, alloc->Info.Depth);
            else
                CmdCreate3D(alloc->ResourceId, 2 /* PIPE_TEXTURE_2D */, vgFormat, bind, hostW, hostH);
            alloc->Host3D = TRUE;
            alloc->Version = 1;
            alloc->GuestDirty = TRUE; /* whatever the guest memory holds */
            alloc->HostDirty = FALSE;
            alloc->CtxMask = 0;
        }
        AttachBacking(alloc);
        return;
    }
    if (alloc->SegmentId != V7_SEGMENT_ID || alloc->Info.BytesPerPixel != 4)
    {
        return;
    }
    if (alloc->ResourceId == 0)
    {
        alloc->ResourceId = m_pHw->m_Idr.GetId();
        CmdCreate2D(alloc->ResourceId, ColorFormat(alloc->Info.Format), alloc->Info.Width, alloc->Info.Height);
    }
    if (alloc->BackingAttached && alloc->BackingAddress != alloc->SegmentAddress)
    {
        /* The surface moved within the segment. */
        CmdDetachBacking(alloc->ResourceId);
        alloc->BackingAttached = FALSE;
    }
    if (!alloc->BackingAttached)
    {
        /* One contiguous range. Whole pages: the queue walks data buffers a
         * page at a time. */
        PGPU_MEM_ENTRY ents = reinterpret_cast<PGPU_MEM_ENTRY>(new (NonPagedPoolNx) BYTE[PAGE_SIZE]);
        if (!ents)
        {
            return;
        }
        RtlZeroMemory(ents, PAGE_SIZE);
        ents[0].addr = (ULONGLONG)m_SegPa.QuadPart + (alloc->SegmentAddress - V7_SEGMENT_BASE);
        ents[0].length = (ULONG)alloc->Info.Size;
        CmdAttachBacking(alloc->ResourceId, ents, 1);
        alloc->BackingAttached = TRUE;
        alloc->BackingAddress = alloc->SegmentAddress;
    }
}

void V7Engine::ReleaseHostResource(V7Allocation *alloc)
{
    if (alloc->ResourceId)
    {
        if (alloc->BackingAttached)
        {
            CmdDetachBacking(alloc->ResourceId);
            alloc->BackingAttached = FALSE;
        }
        CmdUnref(alloc->ResourceId);
        m_pHw->m_Idr.PutId(alloc->ResourceId);
        alloc->ResourceId = 0;
        alloc->Host3D = alloc->HostDirty = alloc->GuestDirty = FALSE;
    }
}

/* After a CPU write to alloc: if it is on screen, show the change. */
void V7Engine::PushToHost(V7Allocation *alloc, const RECT *rects, ULONG count, const RECT *bounds)
{
    UNREFERENCED_PARAMETER(rects);
    UNREFERENCED_PARAMETER(count);
    if (alloc != m_ScanoutAlloc)
    {
        return;
    }
    EnsureHostResource(alloc);
    if (!alloc->ResourceId || !alloc->BackingAttached)
    {
        return;
    }
    ULONGLONG offset = (ULONGLONG)bounds->top * alloc->Info.Pitch + (ULONGLONG)bounds->left * 4;
    CmdTransfer2D(alloc->ResourceId, offset, bounds);
    CmdFlush(alloc->ResourceId, bounds);
    alloc->GuestDirty = FALSE; /* it was synced before the write; now the rect is too */
}

void V7Engine::ApplyScanout(void)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: ApplyScanout pending=%p\n", m_PendingPrimary));
    V7Allocation *alloc = m_PendingPrimary;
    m_ScanoutAlloc = alloc;
    if (!alloc)
    {
        return;
    }
    EnsureHostResource(alloc);
    if (!alloc->ResourceId || !alloc->BackingAttached)
    {
        return; /* not resident: the next blit or flip applies it */
    }
    m_StatScanouts++;
    RECT full = {0, 0, (LONG)alloc->Info.Width, (LONG)alloc->Info.Height};
    /* A frame the GPU rendered is already on the host: show it as it is. */
    if (!alloc->HostDirty)
    {
        CmdTransfer2D(alloc->ResourceId, 0, &full);
        alloc->GuestDirty = FALSE;
    }
    CmdSetScanout(alloc->ResourceId, alloc->Info.Width, alloc->Info.Height);
    CmdFlush(alloc->ResourceId, &full);
}

void V7Engine::ExecDestroy(V7Op *op)
{
    V7Allocation *alloc = op->Destroy.Alloc;
    if (alloc == m_ScanoutAlloc)
    {
        m_ScanoutAlloc = NULL;
    }
    if (alloc == m_PendingPrimary)
    {
        InterlockedCompareExchangePointer((PVOID volatile *)&m_PendingPrimary, NULL, alloc);
    }
    ReleaseHostResource(alloc);
    if (alloc->Group)
        GroupRelease(this, alloc->Group);
    delete alloc;
}

void V7Engine::ReleaseAllocation(V7Allocation *alloc)
{
    V7Op *op = NewOp(V7_OP_DESTROY, 0);
    if (!op)
    {
        return; /* leak rather than free under a running batch */
    }
    op->Destroy.Alloc = alloc;
    QueueInternal(op);
}

/* ------------------------------------------------------------------------ */
/* virtio commands                                                           */
/* ------------------------------------------------------------------------ */

PVOID V7Engine::AllocCmd(PGPU_VBUFFER *vbuf, int size)
{
    PVOID cmd = m_pHw->m_CtrlQueue.AllocCmd(vbuf, size);
    if (cmd)
    {
        RtlZeroMemory(cmd, size);
        (*vbuf)->complete_cb = CommandDone;
        (*vbuf)->complete_ctx = this;
        (*vbuf)->auto_release = true;
    }
    return cmd;
}

void V7Engine::Queue(PGPU_VBUFFER vbuf)
{
    InterlockedIncrement64(&m_IssuedSeq);
    m_pHw->m_CtrlQueue.QueueBuffer(vbuf);
}

void V7Engine::CmdCreate2D(UINT id, UINT format, UINT width, UINT height)
{
    PGPU_VBUFFER vbuf;
    PGPU_RES_CREATE_2D cmd = (PGPU_RES_CREATE_2D)AllocCmd(&vbuf, sizeof(*cmd));
    if (!cmd)
        return;
    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
    cmd->resource_id = id;
    cmd->format = format;
    cmd->width = width;
    cmd->height = height;
    Queue(vbuf);
}

void V7Engine::CmdUnref(UINT id)
{
    PGPU_VBUFFER vbuf;
    PGPU_RES_UNREF cmd = (PGPU_RES_UNREF)AllocCmd(&vbuf, sizeof(*cmd));
    if (!cmd)
        return;
    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
    cmd->resource_id = id;
    Queue(vbuf);
}

void V7Engine::CmdAttachBacking(UINT id, PGPU_MEM_ENTRY ents, UINT nents)
{
    PGPU_VBUFFER vbuf;
    PGPU_RES_ATTACH_BACKING cmd = (PGPU_RES_ATTACH_BACKING)AllocCmd(&vbuf, sizeof(*cmd));
    if (!cmd)
    {
        delete[] reinterpret_cast<PBYTE>(ents);
        return;
    }
    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
    cmd->resource_id = id;
    cmd->nr_entries = nents;
    vbuf->data_buf = ents; /* freed with the vbuf */
    vbuf->data_size = sizeof(*ents) * nents;
    Queue(vbuf);
}

void V7Engine::CmdDetachBacking(UINT id)
{
    PGPU_VBUFFER vbuf;
    PGPU_RES_DETACH_BACKING cmd = (PGPU_RES_DETACH_BACKING)AllocCmd(&vbuf, sizeof(*cmd));
    if (!cmd)
        return;
    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING;
    cmd->resource_id = id;
    Queue(vbuf);
}

void V7Engine::CmdSetScanout(UINT id, UINT width, UINT height)
{
    PGPU_VBUFFER vbuf;
    PGPU_SET_SCANOUT cmd = (PGPU_SET_SCANOUT)AllocCmd(&vbuf, sizeof(*cmd));
    if (!cmd)
        return;
    cmd->hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
    cmd->scanout_id = 0;
    cmd->resource_id = id;
    cmd->r.width = width;
    cmd->r.height = height;
    Queue(vbuf);
}

void V7Engine::CmdTransfer2D(UINT id, ULONGLONG offset, const RECT *r)
{
    PGPU_VBUFFER vbuf;
    PGPU_RES_TRANSF_TO_HOST_2D cmd = (PGPU_RES_TRANSF_TO_HOST_2D)AllocCmd(&vbuf, sizeof(*cmd));
    if (!cmd)
        return;
    cmd->hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    cmd->resource_id = id;
    cmd->offset = offset;
    cmd->r.x = r->left;
    cmd->r.y = r->top;
    cmd->r.width = r->right - r->left;
    cmd->r.height = r->bottom - r->top;
    Queue(vbuf);
}

void V7Engine::CmdFlush(UINT id, const RECT *r)
{
    PGPU_VBUFFER vbuf;
    PGPU_RES_FLUSH cmd = (PGPU_RES_FLUSH)AllocCmd(&vbuf, sizeof(*cmd));
    if (!cmd)
        return;
    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    cmd->resource_id = id;
    cmd->r.x = r->left;
    cmd->r.y = r->top;
    cmd->r.width = r->right - r->left;
    cmd->r.height = r->bottom - r->top;
    Queue(vbuf);
}

/* ------------------------------------------------------------------------ */
/* Fences and interrupts                                                     */
/* ------------------------------------------------------------------------ */

/* complete_cb of every engine command; runs in the adapter's DPC. */
void V7Engine::CommandDone(void *ctx, void *cmd, void *resp)
{
    V7Engine *e = (V7Engine *)ctx;
    PGPU_CTRL_HDR r = (PGPU_CTRL_HDR)resp;
    if (r && r->type >= VIRTIO_GPU_RESP_ERR_UNSPEC)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("viogpu7: command %x failed: %x\n", cmd ? ((PGPU_CTRL_HDR)cmd)->type : 0, r->type));
    }
    InterlockedIncrement64(&e->m_CompletedSeq);
    e->RetireFences(TRUE);
}

struct V7NotifyCtx
{
    PDXGKRNL_INTERFACE Dxgk;
    const DXGKARGCB_NOTIFY_INTERRUPT_DATA *Data;
};

BOOLEAN V7Engine::SyncNotify(PVOID ctx)
{
    V7NotifyCtx *c = (V7NotifyCtx *)ctx;
    c->Dxgk->DxgkCbNotifyInterrupt(c->Dxgk->DeviceHandle, const_cast<DXGKARGCB_NOTIFY_INTERRUPT_DATA *>(c->Data));
    return TRUE;
}

void V7Engine::NotifyInterrupt(const DXGKARGCB_NOTIFY_INTERRUPT_DATA *data)
{
    PDXGKRNL_INTERFACE dxgk = m_pAdapter->GetDxgkInterface();
    V7NotifyCtx c = {dxgk, data};
    BOOLEAN ret;
    dxgk->DxgkCbSynchronizeExecution(dxgk->DeviceHandle, SyncNotify, &c, 0, &ret);
}

/* Retires every fence whose commands have all completed, in order, and
 * answers a pending preemption once the engine is idle. Reports go out under
 * m_MarkLock so the worker and the DPC can never report out of order. */
void V7Engine::RetireFences(BOOLEAN fromDpc)
{
    KIRQL irql;
    BOOLEAN notified = FALSE;
    LONG newFence = 0;

    KeAcquireSpinLock(&m_MarkLock, &irql);
    LONGLONG done = m_CompletedSeq;
    while (!IsListEmpty(&m_Marks))
    {
        FenceMark *m = CONTAINING_RECORD(m_Marks.Flink, FenceMark, Link);
        if (m->Seq > done)
        {
            break;
        }
        RemoveEntryList(&m->Link);
        if (m->Fence != 0)
        {
            newFence = (LONG)m->Fence;
        }
        ExFreePoolWithTag(m, V7_TAG);
    }

    if (newFence != 0 && (LONG)(newFence - m_LastCompletedFence) > 0)
    {
        DXGKARGCB_NOTIFY_INTERRUPT_DATA n = {};
        n.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
        n.DmaCompleted.SubmissionFenceId = (UINT)newFence;
        n.DmaCompleted.NodeOrdinal = 0;
        n.DmaCompleted.EngineOrdinal = 0;
        NotifyInterrupt(&n);
        m_LastCompletedFence = newFence;
        notified = TRUE;
    }

    LONG preempt = m_PreemptFence;
    if (preempt != 0 && IsListEmpty(&m_Marks) && m_RingTail == m_RingHead)
    {
        DXGKARGCB_NOTIFY_INTERRUPT_DATA n = {};
        n.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
        n.DmaPreempted.PreemptionFenceId = (UINT)preempt;
        n.DmaPreempted.LastCompletedFenceId = (UINT)m_LastCompletedFence;
        n.DmaPreempted.NodeOrdinal = 0;
        n.DmaPreempted.EngineOrdinal = 0;
        NotifyInterrupt(&n);
        InterlockedCompareExchange(&m_PreemptFence, 0, preempt);
        notified = TRUE;
    }
    KeReleaseSpinLock(&m_MarkLock, irql);

    if (notified)
    {
        InterlockedExchange(&m_NeedNotifyDpc, 1);
        if (!fromDpc)
        {
            PDXGKRNL_INTERFACE dxgk = m_pAdapter->GetDxgkInterface();
            dxgk->DxgkCbQueueDpc(dxgk->DeviceHandle);
        }
    }
}

VOID V7Engine::VSyncDpc(PKDPC dpc, PVOID ctx, PVOID a1, PVOID a2)
{
    UNREFERENCED_PARAMETER(dpc);
    UNREFERENCED_PARAMETER(a1);
    UNREFERENCED_PARAMETER(a2);
    V7Engine *e = (V7Engine *)ctx;
    if (!e->m_VSyncEnabled)
    {
        return;
    }
    DXGKARGCB_NOTIFY_INTERRUPT_DATA n = {};
    n.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
    n.CrtcVsync.VidPnTargetId = 0;
    n.CrtcVsync.PhysicalAddress = e->m_ScanoutAddress;
    e->NotifyInterrupt(&n);
    InterlockedExchange(&e->m_NeedNotifyDpc, 1);
    PDXGKRNL_INTERFACE dxgk = e->m_pAdapter->GetDxgkInterface();
    dxgk->DxgkCbQueueDpc(dxgk->DeviceHandle);
}

void V7Engine::GetScanLine(BOOLEAN *pInVBlank, UINT *pScanLine, UINT height)
{
    ULONGLONG t = (KeQueryInterruptTime() - (ULONGLONG)m_VSyncBase.QuadPart) % V7_VSYNC_PERIOD_100NS;
    /* The last ~5% of the frame is "vertical blank". */
    ULONGLONG active = V7_VSYNC_PERIOD_100NS * 95 / 100;
    if (t >= active)
    {
        *pInVBlank = TRUE;
        *pScanLine = 0;
    }
    else
    {
        *pInVBlank = FALSE;
        *pScanLine = (UINT)(t * max(height, 1) / active);
    }
}
