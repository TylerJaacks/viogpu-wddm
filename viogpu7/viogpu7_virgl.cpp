/*
 * viogpu7: host rendering through virgl, engine side. See "Hardware
 * rendering through virgl" in viogpu7/README.md and viogpu7_virgl.h.
 *
 * Every allocation a virgl stream uses gets a host 3D texture whose backing
 * is the allocation's own memory, so keeping the two copies coherent is a
 * TRANSFER_TO/FROM_HOST_3D that the host carries out: the guest CPU copies
 * nothing. All of this runs on the engine worker, in submission order with
 * the CPU blits and fills.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "helper.h"
#include "driver.h"
#include "viogpu7.h"

#define VIRGL_BIND_DEPTH_STENCIL (1u << 0)
#define VIRGL_BIND_RENDER_TARGET (1u << 1)
#define VIRGL_BIND_SAMPLER_VIEW  (1u << 3)
#define VIRGL_BIND_VERTEX_BUFFER (1u << 4)
#define VIRGL_BIND_CUSTOM        (1u << 17) /* a query buffer: the host writes results into its backing */
#define VIRGL_BIND_INDEX_BUFFER  (1u << 5)
#define VIRGL_BIND_CONSTANT_BUFFER (1u << 6)
#define PIPE_BUFFER     0
#define PIPE_TEXTURE_2D 2
#define VIRGL_FORMAT_R8_UNORM 64

/* virgl's sub-context setup, sent once per host context */
#define VIRGL_CMD0(cmd, obj, len) ((cmd) | ((obj) << 8) | ((len) << 16))
#define VIRGL_CCMD_SET_SUB_CTX    28
#define VIRGL_CCMD_CREATE_SUB_CTX 29

BOOLEAN V7Engine::VirglEnabled(void)
{
    return m_pHw && virtio_is_feature_enabled(m_pHw->m_u64GuestFeatures, VIRTIO_GPU_F_VIRGL);
}

V7Op *V7Engine::NewVirglOp(ULONG dwords, ULONG numRelocs, ULONG numAllocs)
{
    SIZE_T head = FIELD_OFFSET(V7Op, Rects) + sizeof(RECT);
    SIZE_T size = head + (SIZE_T)dwords * 4 + (SIZE_T)numRelocs * 4 + (SIZE_T)numAllocs * sizeof(V7Allocation *) +
                  numAllocs;
    V7Op *op = (V7Op *)ExAllocatePoolWithTag(NonPagedPool, size, V7_TAG);
    if (!op)
        return NULL;
    RtlZeroMemory(op, size);
    op->Type = V7_OP_VIRGL;
    PUCHAR p = (PUCHAR)op + head;
    op->Virgl.Allocs = (V7Allocation **)p;
    p += (SIZE_T)numAllocs * sizeof(V7Allocation *);
    op->Virgl.Stream = (ULONG *)p;
    p += (SIZE_T)dwords * 4;
    op->Virgl.Relocs = (ULONG *)p;
    p += (SIZE_T)numRelocs * 4;
    op->Virgl.Flags = p;
    op->Virgl.Dwords = dwords;
    op->Virgl.NumRelocs = numRelocs;
    op->Virgl.NumAllocs = numAllocs;
    return op;
}

/* ---- virtio commands ---- */

void V7Engine::CmdCreate3D(UINT id, UINT target, UINT format, UINT bind, UINT width, UINT height, UINT depth,
                           UINT arraySize, UINT lastLevel)
{
    PGPU_VBUFFER vbuf;
    PGPU_CMD_RES_CREATE_3D cmd = (PGPU_CMD_RES_CREATE_3D)AllocCmd(&vbuf, sizeof(*cmd));
    if (!cmd)
        return;
    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_3D;
    cmd->res_id = id;
    cmd->target = target;
    cmd->format = format;
    cmd->bind = bind;
    cmd->width = width;
    cmd->height = height;
    cmd->depth = depth;
    cmd->array_size = arraySize;
    cmd->last_level = lastLevel;
    Queue(vbuf);
}

void V7Engine::CmdTransfer3D(BOOLEAN toHost, UINT ctx, V7Allocation *alloc)
{
    PGPU_VBUFFER vbuf;
    PGPU_CMD_TRANSFER_HOST_3D cmd = (PGPU_CMD_TRANSFER_HOST_3D)AllocCmd(&vbuf, sizeof(*cmd));
    if (!cmd)
        return;
    {
        static LONG n;
        if (InterlockedIncrement(&n) <= 40)
            DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: transfer %s ctx %u res %u %ux%u stride %u (seg %u addr %llx)\n",
                                               toHost ? "to host" : "from host", ctx, alloc->ResourceId,
                                               alloc->Info.Width, alloc->Info.Height, alloc->Info.Pitch,
                                               alloc->SegmentId, alloc->SegmentAddress));
    }
    cmd->hdr.type = toHost ? VIRTIO_GPU_CMD_TRANSFER_TO_HOST_3D : VIRTIO_GPU_CMD_TRANSFER_FROM_HOST_3D;
    cmd->hdr.ctx_id = ctx;
    cmd->resource_id = alloc->ResourceId;
    UINT32 w = alloc->Info.Width, h = alloc->Info.Height;
    V7VgHostShape(alloc->Info.Format, &w, &h);
    cmd->box.width = w;
    cmd->box.height = h;
    cmd->box.depth = alloc->Info.Depth > 1 ? alloc->Info.Depth : 1;
    cmd->stride = alloc->Info.Pitch;
    cmd->layer_stride = alloc->Info.Depth > 1 ? alloc->Info.SlicePitch : 0;
    Queue(vbuf);
}

void V7Engine::CmdCtxCreate(UINT ctx)
{
    PGPU_VBUFFER vbuf;
    PGPU_CMD_CTX_CREATE cmd = (PGPU_CMD_CTX_CREATE)AllocCmd(&vbuf, sizeof(*cmd));
    if (!cmd)
        return;
    cmd->hdr.type = VIRTIO_GPU_CMD_CTX_CREATE;
    cmd->hdr.ctx_id = ctx;
    cmd->nlen = 7;
    RtlCopyMemory(cmd->debug_name, "viogpu7", 7);
    Queue(vbuf);
}

void V7Engine::CmdCtxAttach(UINT ctx, UINT id)
{
    PGPU_VBUFFER vbuf;
    PGPU_CMD_CTX_RESOURCE cmd = (PGPU_CMD_CTX_RESOURCE)AllocCmd(&vbuf, sizeof(*cmd));
    if (!cmd)
        return;
    cmd->hdr.type = VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE;
    cmd->hdr.ctx_id = ctx;
    cmd->resource_id = id;
    Queue(vbuf);
}

void V7Engine::CmdSubmit3D(UINT ctx, PVOID buf, ULONG size)
{
    PGPU_VBUFFER vbuf;
    PGPU_CMD_SUBMIT cmd = (PGPU_CMD_SUBMIT)AllocCmd(&vbuf, sizeof(*cmd));
    if (!cmd)
    {
        delete[] reinterpret_cast<PBYTE>(buf);
        return;
    }
    cmd->hdr.type = VIRTIO_GPU_CMD_SUBMIT_3D;
    cmd->hdr.ctx_id = ctx;
    cmd->size = size;
    vbuf->data_buf = buf; /* freed with the vbuf */
    vbuf->data_size = size;
    Queue(vbuf);
}

/* Every command queued so far has completed (worker only). */
void V7Engine::WaitIdle(void)
{
    LARGE_INTEGER ms;
    ms.QuadPart = -10000;
    for (ULONG i = 0; i < 5000 && m_CompletedSeq < m_IssuedSeq; i++)
        KeDelayExecutionThread(KernelMode, FALSE, &ms);
}

/* ---- coherency ---- */

void V7Engine::SyncToGuest(V7Allocation *alloc)
{
    if (!alloc || !alloc->HostDirty || !alloc->ResourceId)
        return;
    CmdTransfer3D(FALSE, alloc->LastCtx, alloc);
    WaitIdle();
    alloc->HostDirty = FALSE;
}

void V7Engine::UploadToHost(V7Allocation *alloc)
{
    if (!alloc || !alloc->ResourceId)
        return;
    CmdTransfer3D(TRUE, alloc->LastCtx, alloc);
    alloc->GuestDirty = FALSE;
    alloc->Version++;
}

/*
 * The guest pages behind an allocation, as virtio memory entries: one
 * contiguous range in the memory segment, or the aperture pages it is
 * mapped at (merged where contiguous). Re-attached when the allocation
 * moves or the aperture mapping changes.
 */
BOOLEAN V7Engine::AttachBacking(V7Allocation *alloc)
{
    if (alloc->BackingAttached && alloc->BackingAddress == alloc->SegmentAddress &&
        (alloc->SegmentId == V7_SEGMENT_ID || alloc->BackingGen == m_GartGen))
        return TRUE;
    if (alloc->BackingAttached)
    {
        CmdDetachBacking(alloc->ResourceId);
        alloc->BackingAttached = FALSE;
    }
    ULONG pages = (ULONG)((alloc->Info.Size + PAGE_SIZE - 1) / PAGE_SIZE);
    PGPU_MEM_ENTRY ents = reinterpret_cast<PGPU_MEM_ENTRY>(
        new (NonPagedPoolNx) BYTE[(SIZE_T)max(pages, 1) * sizeof(GPU_MEM_ENTRY) + PAGE_SIZE]);
    if (!ents)
        return FALSE;
    ULONG n = 0;
    if (alloc->SegmentId == V7_SEGMENT_ID)
    {
        ents[0].addr = (ULONGLONG)m_SegPa.QuadPart + (alloc->SegmentAddress - V7_SEGMENT_BASE);
        ents[0].length = (ULONG)alloc->Info.Size;
        ents[0].padding = 0;
        n = 1;
    }
    else
    {
        ULONGLONG off = alloc->SegmentAddress - V7_APERTURE_BASE;
        ULONG first = (ULONG)(off / PAGE_SIZE);
        if ((ULONGLONG)first + pages > V7_APERTURE_PAGES)
        {
            delete[] reinterpret_cast<PBYTE>(ents);
            return FALSE;
        }
        for (ULONG i = 0; i < pages; i++)
        {
            PFN_NUMBER pfn = m_GartPfn[first + i];
            if (!pfn)
            {
                delete[] reinterpret_cast<PBYTE>(ents);
                return FALSE;
            }
            ULONGLONG pa = (ULONGLONG)pfn << PAGE_SHIFT;
            if (n && ents[n - 1].addr + ents[n - 1].length == pa)
            {
                ents[n - 1].length += PAGE_SIZE;
            }
            else
            {
                ents[n].addr = pa;
                ents[n].length = PAGE_SIZE;
                ents[n].padding = 0;
                n++;
            }
        }
    }
    {
        static LONG k;
        if (InterlockedIncrement(&k) <= 40)
            DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: backing for res %u: %u entries, first %llx+%x, size %llx\n",
                                               alloc->ResourceId, n, ents[0].addr, ents[0].length, alloc->Info.Size));
    }
    CmdAttachBacking(alloc->ResourceId, ents, n); /* takes ents */
    alloc->BackingAttached = TRUE;
    alloc->BackingAddress = alloc->SegmentAddress;
    alloc->BackingGen = m_GartGen;
    return TRUE;
}

/* ---- streams ---- */

void V7Engine::ExecVirgl(V7Op *op)
{
    V7Device *ctx = op->Virgl.Dev;
    if (!ctx || !VirglEnabled())
        return;

    if (!ctx->VirglCtx)
    {
        ctx->VirglCtx = ++m_NextVirglCtx;
        CmdCtxCreate(ctx->VirglCtx);
        ctx->UploadRes = m_pHw->m_Idr.GetId();
        /* One bind flag only: virglrenderer rejects combinations ("Invalid
         * texture bind flags"), and GL binds a buffer to any target anyway. */
        CmdCreate3D(ctx->UploadRes, PIPE_BUFFER, VIRGL_FORMAT_R8_UNORM, VIRGL_BIND_VERTEX_BUFFER, V7VG_UPLOAD_SIZE, 1);
        CmdCtxAttach(ctx->VirglCtx, ctx->UploadRes);
        ULONG *init = reinterpret_cast<ULONG *>(new (NonPagedPoolNx) BYTE[16]);
        if (init)
        {
            init[0] = VIRGL_CMD0(VIRGL_CCMD_CREATE_SUB_CTX, 0, 1);
            init[1] = 1;
            init[2] = VIRGL_CMD0(VIRGL_CCMD_SET_SUB_CTX, 0, 1);
            init[3] = 1;
            CmdSubmit3D(ctx->VirglCtx, init, 16);
        }
        DbgPrint(TRACE_LEVEL_INFORMATION, ("viogpu7: virgl context %u for process %p, upload buffer %u\n",
                                           ctx->VirglCtx, ctx->Pid, ctx->UploadRes));
    }
    ULONGLONG ctxBit = 1ull << (ctx->VirglCtx % 64);

    /* Resources, attachments and uploads, before the stream */
    for (ULONG i = 0; i < op->Virgl.NumAllocs; i++)
    {
        V7Allocation *a = op->Virgl.Allocs[i];
        if (!a)
            continue;
        EnsureHostResource(a);
        if (!a->Host3D || !a->ResourceId || !a->BackingAttached)
        {
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: virgl stream uses allocation %p without a host texture "
                                         "(format %u, resident %d, segment %u)\n",
                                         a, a->Info.Format, a->Resident, a->SegmentId));
            op->Virgl.Allocs[i] = NULL;
            continue;
        }
        if (!(a->CtxMask & ctxBit))
        {
            CmdCtxAttach(ctx->VirglCtx, a->ResourceId);
            a->CtxMask |= ctxBit;
        }
        a->LastCtx = ctx->VirglCtx;
        {
            static LONG n;
            if (InterlockedIncrement(&n) <= 40)
                DbgPrint(TRACE_LEVEL_VERBOSE,
                         ("viogpu7: stream alloc %u: %p res %u fmt %u %ux%u flags %x guest %d host %d\n", i, a,
                          a->ResourceId, a->Info.Format, a->Info.Width, a->Info.Height, op->Virgl.Flags[i],
                          a->GuestDirty, a->HostDirty));
        }
        if (a->GuestDirty || (op->Virgl.Flags[i] & V7VG_AF_UPLOAD))
            UploadToHost(a);
    }

    /* Group textures: create them, copy changed members in (one stream) */
    ULONG groupDwords = 0;
    PULONG groupStream = SyncGroups(op, ctx->VirglCtx, &groupDwords);
    if (groupStream)
        CmdSubmit3D(ctx->VirglCtx, groupStream, groupDwords * 4); /* takes it */

    /* Resource handles: allocation-list index -> host resource */
    PULONG s = reinterpret_cast<PULONG>(new (NonPagedPoolNx) BYTE[(SIZE_T)op->Virgl.Dwords * 4]);
    if (!s)
        return;
    RtlCopyMemory(s, op->Virgl.Stream, (SIZE_T)op->Virgl.Dwords * 4);
    for (ULONG r = 0; r < op->Virgl.NumRelocs; r++)
    {
        ULONG at = op->Virgl.Relocs[r];
        if (at >= op->Virgl.Dwords)
            continue;
        ULONG idx = s[at];
        if (idx == V7VG_RELOC_UPLOAD)
            s[at] = ctx->UploadRes;
        else if ((idx & ~(V7VG_QUERY_SLOTS - 1)) == V7VG_RELOC_QUERY)
            s[at] = QueryRes(ctx, idx & (V7VG_QUERY_SLOTS - 1));
        else if ((idx & V7VG_RELOC_GROUP) && (idx & ~V7VG_RELOC_GROUP) < op->Virgl.NumAllocs &&
                 op->Virgl.Allocs[idx & ~V7VG_RELOC_GROUP] && op->Virgl.Allocs[idx & ~V7VG_RELOC_GROUP]->Group)
            s[at] = op->Virgl.Allocs[idx & ~V7VG_RELOC_GROUP]->Group->ResourceId;
        else if (idx < op->Virgl.NumAllocs && op->Virgl.Allocs[idx])
            s[at] = op->Virgl.Allocs[idx]->ResourceId;
        else
            s[at] = 0;
    }
    CmdSubmit3D(ctx->VirglCtx, s, op->Virgl.Dwords * 4); /* takes s */

    /* After: what the stream wrote is newer on the host */
    for (ULONG i = 0; i < op->Virgl.NumAllocs; i++)
    {
        V7Allocation *a = op->Virgl.Allocs[i];
        if (!a)
            continue;
        if (op->Virgl.Flags[i] & V7VG_AF_RENDER)
        {
            a->HostDirty = TRUE;
            a->Version++;
        }
        if (op->Virgl.Flags[i] & V7VG_AF_READBACK)
        {
            /* The fence of this batch retires after the transfer has
             * completed, so a lock that waits for it sees the pixels. */
            CmdTransfer3D(FALSE, ctx->VirglCtx, a);
            a->HostDirty = FALSE;
        }
    }
}

/* ---- queries ---- */

/* The device's query page, made on first use (from an escape or the
 * worker, whichever comes first). */
PUCHAR V7Engine::QueryMem(V7Device *dev)
{
    if (dev->QueryMem)
        return (PUCHAR)dev->QueryMem;
    PVOID m = NULL;
    for (ULONG i = 0; i < ARRAYSIZE(m_QuerySpare) && !m; i++)
        m = InterlockedExchangePointer(&m_QuerySpare[i], NULL);
    if (!m)
        m = ExAllocatePoolWithTag(NonPagedPoolNx, PAGE_SIZE, V7_TAG); /* page-aligned */
    if (!m)
        return NULL;
    RtlZeroMemory(m, PAGE_SIZE);
    if (InterlockedCompareExchangePointer(&dev->QueryMem, m, NULL) != NULL)
        ExFreePoolWithTag(m, V7_TAG);
    return (PUCHAR)dev->QueryMem;
}

NTSTATUS V7Engine::QueryEscape(V7Device *dev, V7GL_QUERY *q)
{
    if (!dev || dev->Kind != V7_KIND_DEVICE || q->Slot >= V7VG_QUERY_SLOTS)
        return STATUS_INVALID_PARAMETER;
    PUCHAR m = QueryMem(dev);
    if (!m)
        return STATUS_NO_MEMORY;
    volatile ULONG *st = (volatile ULONG *)(m + q->Slot * V7VG_QUERY_SLOT_SIZE);
    /* The host keeps a query buffer's contents host-side and writes the
     * result there: zero both copies on reset, fetch on read. The slot's
     * host buffer exists once a stream has named it (worker). */
    UINT res = dev->QueryRes[q->Slot], ctx = dev->VirglCtx;
    if (q->Reset)
    {
        st[0] = st[1] = st[2] = st[3] = 0;
        KeMemoryBarrier();
        if (res && ctx)
            m_pHw->TransferBuffer(TRUE, ctx, res, V7VG_QUERY_SLOT_SIZE);
    }
    else if (res && ctx)
    {
        m_pHw->TransferBuffer(FALSE, ctx, res, V7VG_QUERY_SLOT_SIZE);
        KeMemoryBarrier();
    }
    q->State = st[0];
    q->ResultSize = st[1];
    q->Result = st[2] | ((ULONGLONG)st[3] << 32);
    return STATUS_SUCCESS;
}

/* The host buffer of a query slot, created and attached to the device's
 * context on first use (worker, before the stream that names it). */
UINT V7Engine::QueryRes(V7Device *dev, ULONG slot)
{
    if (slot >= V7VG_QUERY_SLOTS)
        return 0;
    if (dev->QueryRes[slot])
        return dev->QueryRes[slot];
    PUCHAR m = QueryMem(dev);
    PGPU_MEM_ENTRY ents = m ? reinterpret_cast<PGPU_MEM_ENTRY>(new (NonPagedPoolNx) BYTE[sizeof(GPU_MEM_ENTRY)]) : NULL;
    if (!ents)
        return 0;
    UINT id = m_pHw->m_Idr.GetId();
    CmdCreate3D(id, PIPE_BUFFER, VIRGL_FORMAT_R8_UNORM, VIRGL_BIND_CUSTOM, V7VG_QUERY_SLOT_SIZE, 1);
    ents[0].addr = (ULONGLONG)MmGetPhysicalAddress(m + slot * V7VG_QUERY_SLOT_SIZE).QuadPart;
    ents[0].length = V7VG_QUERY_SLOT_SIZE;
    ents[0].padding = 0;
    CmdAttachBacking(id, ents, 1); /* takes ents */
    CmdCtxAttach(dev->VirglCtx, id);
    dev->QueryRes[slot] = id;
    DbgPrint(TRACE_LEVEL_INFORMATION, ("viogpu7: query slot %u of context %u: resource %u\n", slot, dev->VirglCtx, id));
    return id;
}

/* At DestroyDevice: the device's work has completed. */
void V7Engine::DestroyVirglContext(V7Device *ctx)
{
    for (ULONG i = 0; i < V7VG_QUERY_SLOTS; i++)
    {
        if (ctx->QueryRes[i])
        {
            m_pHw->m_CtrlQueue.DestroyResource(ctx->QueryRes[i], NULL, NULL);
            m_pHw->m_Idr.PutId(ctx->QueryRes[i]);
            ctx->QueryRes[i] = 0;
        }
    }
    if (ctx->QueryMem)
    {
        PVOID m = InterlockedExchangePointer(&ctx->QueryMem, NULL);
        ULONG i = 0;
        while (i < ARRAYSIZE(m_QuerySpare) && InterlockedCompareExchangePointer(&m_QuerySpare[i], m, NULL) != NULL)
            i++;
        /* no spare place left: keep it rather than free memory the host
         * might still write */
    }
    if (!ctx->VirglCtx)
        return;
    if (ctx->UploadRes)
    {
        m_pHw->m_CtrlQueue.DestroyResource(ctx->UploadRes, NULL, NULL);
        m_pHw->m_Idr.PutId(ctx->UploadRes);
        ctx->UploadRes = 0;
    }
    m_pHw->m_CtrlQueue.DestroyCtx(ctx->VirglCtx, NULL, NULL);
    ctx->VirglCtx = 0;
}

/*
 * Group textures (V7Group): every texture with several levels or faces has
 * one host texture for all of them, which the stream's sampler views use.
 * Each member keeps its own host texture (backed by its allocation, as any
 * other); when one changed since the last copy, RESOURCE_COPY_REGION copies
 * it into its level/face on the host. Returns a virgl stream to submit
 * before the op's own, or NULL.
 */
PULONG V7Engine::SyncGroups(V7Op *op, UINT ctx, PULONG dwords)
{
    *dwords = 0;
    ULONG need = 0;
    for (ULONG i = 0; i < op->Virgl.NumAllocs; i++)
        if (op->Virgl.Allocs[i] && op->Virgl.Allocs[i]->Group)
            need++;
    if (!need)
        return NULL;
    PULONG s = reinterpret_cast<PULONG>(new (NonPagedPoolNx) BYTE[(SIZE_T)need * 14 * 4]);
    if (!s)
        return NULL;
    ULONG n = 0;
    ULONGLONG ctxBit = 1ull << (ctx % 64);
    for (ULONG i = 0; i < op->Virgl.NumAllocs; i++)
    {
        V7Allocation *a = op->Virgl.Allocs[i];
        if (!a || !a->Group || !a->ResourceId)
            continue;
        V7Group *g = a->Group;
        if (!g->ResourceId)
        {
            UINT fmt = V7VgFormat(g->Format);
            UINT target = g->Type == V7_GROUP_CUBE ? 4 : g->Type == V7_GROUP_VOLUME ? 3 : 2;
            g->ResourceId = m_pHw->m_Idr.GetId();
            CmdCreate3D(g->ResourceId, target, fmt, 1u << 3 /* sampler view */, g->Width, g->Height,
                        g->Type == V7_GROUP_VOLUME ? g->Depth : 1, g->Type == V7_GROUP_CUBE ? 6 : 1,
                        g->Levels ? g->Levels - 1 : 0);
            RtlZeroMemory(g->Copied, sizeof(g->Copied));
        }
        if (!(g->CtxMask & ctxBit))
        {
            CmdCtxAttach(ctx, g->ResourceId);
            g->CtxMask |= ctxBit;
        }
        UINT idx = a->Info.GroupIndex % (6 * 16);
        if (g->Copied[idx] == a->Version)
            continue;
        g->Copied[idx] = a->Version;
        UINT levels = g->Levels ? g->Levels : 1;
        s[n++] = 17 | (13u << 16); /* VIRGL_CCMD_RESOURCE_COPY_REGION */
        s[n++] = g->ResourceId;
        s[n++] = idx % levels;     /* dst level */
        s[n++] = 0;
        s[n++] = 0;
        s[n++] = g->Type == V7_GROUP_CUBE ? idx / levels : 0; /* dst z: the cube face */
        s[n++] = a->ResourceId;
        s[n++] = 0;
        s[n++] = 0;
        s[n++] = 0;
        s[n++] = 0;
        s[n++] = a->Info.Width;
        s[n++] = a->Info.Height;
        s[n++] = a->Info.Depth > 1 ? a->Info.Depth : 1;
    }
    if (!n)
    {
        delete[] reinterpret_cast<PBYTE>(s);
        return NULL;
    }
    *dwords = n;
    return s;
}

void V7Engine::GroupRelease(V7Engine *e, V7Group *g)
{
    if (InterlockedDecrement(&g->Refs) != 0)
        return;
    if (g->ResourceId)
    {
        e->CmdUnref(g->ResourceId);
        e->m_pHw->m_Idr.PutId(g->ResourceId);
    }
    ExFreePoolWithTag(g, V7_TAG);
}
