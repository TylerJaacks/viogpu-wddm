/*
 * viogpu7: GL escapes (viogpu7_gl.h), direct synchronous access to the
 * host's virgl renderer for bring-up of hardware rendering.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "helper.h"
#include "driver.h"
#include "viogpu7.h"
#include "viogpu7_gl.h"

#pragma code_seg(push)
#pragma code_seg("PAGE")

#define V7GL_WAIT_MS 5000

/* Waits for a fenced command queued with VioGpuWaitCtxCompleteCB. */
static NTSTATUS V7GlWait(PVIOGPU_WAIT_CTX wait)
{
    LARGE_INTEGER timeout;
    timeout.QuadPart = Int32x32To64(V7GL_WAIT_MS, -10000);
    NTSTATUS st = KeWaitForSingleObject(&wait->event, Executive, KernelMode, FALSE, &timeout);
    VioGpuWaitCtxFinish(wait, NULL, NULL, st);
    return st == STATUS_TIMEOUT ? STATUS_IO_TIMEOUT : STATUS_SUCCESS;
}

V7GlRes *VioGpu7Hw::GlFindRes(ULONG resId)
{
    for (UINT i = 0; i < V7GL_MAX_RES; i++)
        if (m_GlRes[i].ResId == resId)
            return &m_GlRes[i];
    return NULL;
}

NTSTATUS VioGpu7Hw::GlInfo(V7GL_INFO *p)
{
    p->HostFeatures = m_u64HostFeatures;
    p->GuestFeatures = m_u64GuestFeatures;
    p->Virgl = virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_VIRGL) ? 1 : 0;
    p->NumCapsets = m_u32NumCapsets;
    p->CapsSize = 0;
    ULONG capsMax = 0;
    for (ULONG i = 0; i < m_u32NumCapsets && i < V7GL_MAX_CAPSETS; i++)
    {
        PGPU_VBUFFER vbuf = NULL;
        if (!m_CtrlQueue.AskCapsetInfo(&vbuf, i) || !vbuf)
            return STATUS_IO_TIMEOUT;
        PGPU_RESP_CAPSET_INFO r = (PGPU_RESP_CAPSET_INFO)vbuf->resp_buf;
        p->Capsets[i].Id = r->capset_id;
        p->Capsets[i].MaxVersion = r->capset_max_version;
        p->Capsets[i].MaxSize = r->capset_max_size;
        if (r->capset_id == p->CapsId)
            capsMax = r->capset_max_size;
        m_CtrlQueue.ReleaseBuffer(vbuf);
    }
    if (p->CapsId && capsMax)
    {
        PGPU_VBUFFER vbuf = NULL;
        if (!m_CtrlQueue.AskCapset(&vbuf, p->CapsId, capsMax, p->CapsVersion) || !vbuf)
            return STATUS_IO_TIMEOUT;
        ULONG n = min(capsMax, (ULONG)V7GL_MAX_CAPS_SIZE);
        RtlCopyMemory(p->Caps, ((PGPU_RESP_CAPSET)vbuf->resp_buf)->capset_data, n);
        p->CapsSize = n;
        m_CtrlQueue.ReleaseBuffer(vbuf);
    }
    return STATUS_SUCCESS;
}

NTSTATUS VioGpu7Hw::GlResCreate(V7GL_RES *p)
{
    V7GlRes *slot = GlFindRes(0);
    if (!slot || !p->BackingSize || p->BackingSize > 64 * 1024 * 1024)
        return STATUS_INSUFFICIENT_RESOURCES;
    PHYSICAL_ADDRESS high;
    high.QuadPart = (LONGLONG)-1;
    PVOID va = MmAllocateContiguousMemory(p->BackingSize, high);
    if (!va)
        return STATUS_NO_MEMORY;
    RtlZeroMemory(va, p->BackingSize);
    PGPU_MEM_ENTRY ent = reinterpret_cast<PGPU_MEM_ENTRY>(new (NonPagedPoolNx) BYTE[sizeof(GPU_MEM_ENTRY)]);
    if (!ent)
    {
        MmFreeContiguousMemory(va);
        return STATUS_NO_MEMORY;
    }

    UINT resId = (UINT)m_Idr.GetId();
    VIOGPU_RESOURCE_3D_OPTIONS o = {0};
    o.target = p->Target;
    o.format = p->Format;
    o.bind = p->Bind;
    o.width = p->Width;
    o.height = p->Height;
    o.depth = p->Depth ? p->Depth : 1;
    o.array_size = p->ArraySize ? p->ArraySize : 1;
    o.last_level = p->LastLevel;
    o.nr_samples = p->NrSamples;
    o.flags = p->Flags;
    m_CtrlQueue.CreateResource3D(resId, &o);

    ent->addr = MmGetPhysicalAddress(va).QuadPart;
    ent->length = p->BackingSize;
    ent->padding = 0;
    m_CtrlQueue.AttachBacking(resId, ent, 1); /* takes ent */
    if (p->CtxId)
        m_CtrlQueue.CtxResource(true, p->CtxId, resId);

    slot->ResId = resId;
    slot->CtxId = p->CtxId;
    slot->Va = va;
    slot->Size = p->BackingSize;
    p->ResId = resId;
    DbgPrint(TRACE_LEVEL_INFORMATION,
             ("viogpu7: GL resource %u: target %u format %u bind %x %ux%u backing %u\n",
              resId, p->Target, p->Format, p->Bind, p->Width, p->Height, p->BackingSize));
    return STATUS_SUCCESS;
}

NTSTATUS VioGpu7Hw::GlResDestroy(ULONG resId)
{
    V7GlRes *r = GlFindRes(resId);
    if (!resId || !r)
        return STATUS_INVALID_PARAMETER;
    if (r->CtxId)
        m_CtrlQueue.CtxResource(false, r->CtxId, resId);
    m_CtrlQueue.DetachBacking(resId);
    PVIOGPU_WAIT_CTX wait = VioGpuAllocWaitCtx();
    if (wait)
    {
        InterlockedIncrement(&wait->refCount);
        m_CtrlQueue.DestroyResource(resId, VioGpuWaitCtxCompleteCB, wait);
        V7GlWait(wait); /* the backing must outlive the host's use of it */
    }
    else
    {
        m_CtrlQueue.DestroyResource(resId, NULL, NULL);
    }
    MmFreeContiguousMemory(r->Va);
    m_Idr.PutId(resId);
    RtlZeroMemory(r, sizeof(*r));
    return STATUS_SUCCESS;
}

NTSTATUS VioGpu7Hw::GlSubmit(V7GL_SUBMIT *p, UINT size)
{
    if (!p->Dwords || FIELD_OFFSET(V7GL_SUBMIT, Cmd) + (SIZE_T)p->Dwords * 4 > size)
        return STATUS_INVALID_BUFFER_SIZE;
    ULONG bytes = p->Dwords * 4;
    PBYTE buf = new (NonPagedPoolNx) BYTE[bytes]; /* freed with the vbuf */
    if (!buf)
        return STATUS_NO_MEMORY;
    RtlCopyMemory(buf, p->Cmd, bytes);
    PVIOGPU_WAIT_CTX wait = VioGpuAllocWaitCtx();
    if (!wait)
    {
        delete[] buf;
        return STATUS_NO_MEMORY;
    }
    InterlockedIncrement(&wait->refCount);
    if (!m_CtrlQueue.SubmitCommand(buf, bytes, p->CtxId, FALSE, 0, VioGpuWaitCtxCompleteCB, wait))
    {
        delete[] buf;
        InterlockedDecrement(&wait->refCount);
        VioGpuWaitCtxFinish(wait, NULL, NULL, STATUS_SUCCESS);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return V7GlWait(wait);
}

NTSTATUS VioGpu7Hw::GlTransfer(V7GL_TRANSFER *p, UINT size)
{
    V7GlRes *r = GlFindRes(p->ResId);
    if (!p->ResId || !r)
        return STATUS_INVALID_PARAMETER;
    if (FIELD_OFFSET(V7GL_TRANSFER, Data) + (SIZE_T)p->DataSize > size ||
        (SIZE_T)p->Offset + p->DataSize > r->Size)
        return STATUS_INVALID_BUFFER_SIZE;
    if (p->ToHost)
        RtlCopyMemory((PBYTE)r->Va + p->Offset, p->Data, p->DataSize);

    VIOGPU_TRANSFER_CMD t = {0};
    t.res_id = p->ResId;
    t.box.x = p->X;
    t.box.y = p->Y;
    t.box.z = p->Z;
    t.box.width = p->W;
    t.box.height = p->H;
    t.box.depth = p->D ? p->D : 1;
    t.offset = p->Offset;
    t.level = p->Level;
    t.stride = p->Stride;
    t.layer_stride = p->LayerStride;
    PVIOGPU_WAIT_CTX wait = VioGpuAllocWaitCtx();
    if (!wait)
        return STATUS_NO_MEMORY;
    InterlockedIncrement(&wait->refCount);
    if (!m_CtrlQueue.TransferHostCmd(p->ToHost != 0, p->CtxId, FALSE, 0, &t, VioGpuWaitCtxCompleteCB, wait))
    {
        InterlockedDecrement(&wait->refCount);
        VioGpuWaitCtxFinish(wait, NULL, NULL, STATUS_SUCCESS);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    NTSTATUS st = V7GlWait(wait);
    if (NT_SUCCESS(st) && !p->ToHost)
        RtlCopyMemory(p->Data, (PBYTE)r->Va + p->Offset, p->DataSize);
    return st;
}

NTSTATUS VioGpu7Hw::TransferBuffer(BOOLEAN toHost, UINT ctx, UINT resId, UINT bytes)
{
    VIOGPU_TRANSFER_CMD t = {0};
    t.res_id = resId;
    t.box.width = bytes;
    t.box.height = 1;
    t.box.depth = 1;
    PVIOGPU_WAIT_CTX wait = VioGpuAllocWaitCtx();
    if (!wait)
        return STATUS_NO_MEMORY;
    InterlockedIncrement(&wait->refCount);
    if (!m_CtrlQueue.TransferHostCmd(toHost, ctx, FALSE, 0, &t, VioGpuWaitCtxCompleteCB, wait))
    {
        InterlockedDecrement(&wait->refCount);
        VioGpuWaitCtxFinish(wait, NULL, NULL, STATUS_SUCCESS);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return V7GlWait(wait);
}

NTSTATUS VioGpu7Hw::GlEscape(PVOID data, UINT size)
{
    PAGED_CODE();
    V7GL_HDR *h = (V7GL_HDR *)data;
    NTSTATUS st = STATUS_INVALID_PARAMETER;
    if (!virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_VIRGL) && h->Op != V7GL_OP_INFO)
    {
        h->Status = STATUS_NOT_SUPPORTED;
        return STATUS_SUCCESS;
    }
    ExAcquireFastMutex(&m_GlLock);
    switch (h->Op)
    {
        case V7GL_OP_INFO:
            if (size >= sizeof(V7GL_INFO))
                st = GlInfo((V7GL_INFO *)data);
            break;
        case V7GL_OP_CTX_CREATE:
            if (size >= sizeof(V7GL_CTX))
            {
                V7GL_CTX *c = (V7GL_CTX *)data;
                UCHAR name[64] = "viogpu7";
                c->CtxId = 1000 + ++m_GlNextCtx; /* apart from the devices' contexts (V7Engine) */
                m_CtrlQueue.CreateCtx(c->CtxId, c->CapsetId, name);
                st = STATUS_SUCCESS;
            }
            break;
        case V7GL_OP_CTX_DESTROY:
            if (size >= sizeof(V7GL_CTX))
            {
                m_CtrlQueue.DestroyCtx(((V7GL_CTX *)data)->CtxId, NULL, NULL);
                st = STATUS_SUCCESS;
            }
            break;
        case V7GL_OP_RES_CREATE:
            if (size >= sizeof(V7GL_RES))
                st = GlResCreate((V7GL_RES *)data);
            break;
        case V7GL_OP_RES_DESTROY:
            if (size >= sizeof(V7GL_RES))
                st = GlResDestroy(((V7GL_RES *)data)->ResId);
            break;
        case V7GL_OP_SUBMIT:
            if (size >= sizeof(V7GL_SUBMIT))
                st = GlSubmit((V7GL_SUBMIT *)data, size);
            break;
        case V7GL_OP_TRANSFER:
            if (size >= sizeof(V7GL_TRANSFER))
                st = GlTransfer((V7GL_TRANSFER *)data, size);
            break;
        case V7GL_OP_SCANOUT:
            if (size >= sizeof(V7GL_SCANOUT))
            {
                V7GL_SCANOUT *s = (V7GL_SCANOUT *)data;
                if (GlFindRes(s->ResId))
                {
                    m_CtrlQueue.SetScanout(0, s->ResId, s->Width, s->Height, 0, 0);
                    m_CtrlQueue.ResFlush(s->ResId, s->Width, s->Height, 0, 0);
                    st = STATUS_SUCCESS;
                }
            }
            break;
    }
    ExReleaseFastMutex(&m_GlLock);
    DbgPrint(NT_SUCCESS(st) ? TRACE_LEVEL_VERBOSE : TRACE_LEVEL_ERROR,
             ("viogpu7: GL op %u -> 0x%X\n", h->Op, st));
    h->Status = st;
    return STATUS_SUCCESS;
}

#pragma code_seg(pop)
