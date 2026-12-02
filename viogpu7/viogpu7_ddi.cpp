/*
 * viogpu7: WDDM 1.1 DDIs for memory management and scheduling.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "helper.h"
#include "driver.h"
#include "viogpu7.h"
#include "baseobj.h"

#define V7_DDI_TAG 'D7GV'

/* Handed to the user-mode driver through DXGKQAITYPE_UMDRIVERPRIVATE. */
typedef struct _V7_UMD_PRIVATE
{
    UINT32 Magic; /* 'V7UM' */
    UINT32 Version;
    UINT32 SegmentSizeMB;
    UINT32 Reserved;
} V7_UMD_PRIVATE;

static VioGpu7 *Adapter(HANDLE h)
{
    return reinterpret_cast<VioGpu7 *>(h);
}

/* ------------------------------------------------------------------------ */
/* Adapter info                                                              */
/* ------------------------------------------------------------------------ */

static NTSTATUS V7QueryAdapterInfoImpl(VioGpu7 *pAdapter, CONST DXGKARG_QUERYADAPTERINFO *pQuery);

NTSTATUS V7QueryAdapterInfo(VioGpu7 *pAdapter, CONST DXGKARG_QUERYADAPTERINFO *pQuery)
{
    PAGED_CODE();
    NTSTATUS status = V7QueryAdapterInfoImpl(pAdapter, pQuery);
    DbgPrint(TRACE_LEVEL_ERROR,
             ("viogpu7: QueryAdapterInfo type=%d in=%u out=%u -> 0x%X\n",
              pQuery->Type,
              pQuery->InputDataSize,
              pQuery->OutputDataSize,
              status));
    return status;
}

static NTSTATUS V7QueryAdapterInfoImpl(VioGpu7 *pAdapter, CONST DXGKARG_QUERYADAPTERINFO *pQuery)
{
    switch (pQuery->Type)
    {
        case DXGKQAITYPE_DRIVERCAPS:
            {
                if (pQuery->OutputDataSize < sizeof(DXGK_DRIVERCAPS))
                {
                    return STATUS_BUFFER_TOO_SMALL;
                }
                DXGK_DRIVERCAPS *caps = (DXGK_DRIVERCAPS *)pQuery->pOutputData;
                RtlZeroMemory(caps, pQuery->OutputDataSize);
                caps->HighestAcceptableAddress.QuadPart = (LONGLONG)0xFFFFFFFFFFLL;
                caps->MaxAllocationListSlotId = V7_ALLOCATION_LIST_SIZE;
                caps->ApertureSegmentCommitLimit = (SIZE_T)V7_APERTURE_SIZE;
                /* A 64x64 cursor through the virtio-gpu cursor queue, unless
                 * the HWCursor registry value turns it off; then the desktop
                 * draws the pointer. */
                if (pAdapter->IsPointerEnabled())
                {
                    caps->MaxPointerWidth = POINTER_SIZE;
                    caps->MaxPointerHeight = POINTER_SIZE;
                    caps->PointerCaps.Monochrome = 1;
                    caps->PointerCaps.Color = 1;
                    caps->PointerCaps.MaskedColor = 1;
                }
                caps->InterruptMessageNumber = 0;
                caps->NumberOfSwizzlingRanges = 0;
                caps->MaxOverlays = 0;
                caps->GammaRampCaps.Value = 0;
                caps->PresentationCaps.Value = 0;
                caps->PresentationCaps.AlignmentShift = 0;
                caps->MaxQueuedFlipOnVSync = 1;
                caps->FlipCaps.Value = 0;
                caps->FlipCaps.FlipOnVSyncMmIo = 1;
                caps->SchedulingCaps.Value = 0;
                caps->MemoryManagementCaps.Value = 0;
                caps->GpuEngineTopology.NbAsymetricProcessingNodes = 1;
                caps->WDDMVersion = DXGKDDI_WDDMv1;
                return STATUS_SUCCESS;
            }

        case DXGKQAITYPE_QUERYSEGMENT:
            {
                if (pQuery->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT))
                {
                    return STATUS_BUFFER_TOO_SMALL;
                }
                DXGK_QUERYSEGMENTOUT *out = (DXGK_QUERYSEGMENTOUT *)pQuery->pOutputData;
                if (out->pSegmentDescriptor == NULL)
                {
                    /* First call: how many segments. */
                    out->NbSegment = 2;
                    return STATUS_SUCCESS;
                }
                /* A memory segment of contiguous guest RAM, CPU-visible at
                 * its physical address. */
                DXGK_SEGMENTDESCRIPTOR *d = &out->pSegmentDescriptor[0];
                RtlZeroMemory(d, sizeof(*d));
                d->BaseAddress.QuadPart = (LONGLONG)V7_SEGMENT_BASE;
                d->CpuTranslatedAddress = pAdapter->m_Engine.SegmentPhysicalAddress();
                d->Size = pAdapter->m_Engine.SegmentSize();
                d->NbOfBanks = 0;
                d->pBankRangeTable = NULL;
                d->CommitLimit = d->Size;
                d->Flags.Value = 0;
                d->Flags.CpuVisible = 1;
                d->Flags.CacheCoherent = 1;

                /* The aperture: other surfaces' system pages, mapped by
                 * MAP_APERTURE_SEGMENT. */
                DXGK_SEGMENTDESCRIPTOR *ap = &out->pSegmentDescriptor[1];
                RtlZeroMemory(ap, sizeof(*ap));
                ap->BaseAddress.QuadPart = (LONGLONG)V7_APERTURE_BASE;
                ap->Size = (SIZE_T)V7_APERTURE_SIZE;
                ap->CommitLimit = (SIZE_T)V7_APERTURE_SIZE;
                ap->Flags.Value = 0;
                ap->Flags.Aperture = 1;
                ap->Flags.CacheCoherent = 1;

                out->NbSegment = 2;
                out->PagingBufferSegmentId = 0;
                out->PagingBufferSize = V7_PAGING_BUFFER_SIZE;
                out->PagingBufferPrivateDataSize = sizeof(V7_DMA_PRIVATE);
                return STATUS_SUCCESS;
            }

        case DXGKQAITYPE_UMDRIVERPRIVATE:
            {
                if (pQuery->OutputDataSize < sizeof(V7_UMD_PRIVATE))
                {
                    return STATUS_BUFFER_TOO_SMALL;
                }
                V7_UMD_PRIVATE *p = (V7_UMD_PRIVATE *)pQuery->pOutputData;
                RtlZeroMemory(p, sizeof(*p));
                p->Magic = 'MU7V';
                p->Version = 1;
                p->SegmentSizeMB = (UINT32)(pAdapter->m_Engine.SegmentSize() >> 20);
                return STATUS_SUCCESS;
            }

        default:
            return STATUS_NOT_SUPPORTED;
    }
}

/* ------------------------------------------------------------------------ */
/* Devices and contexts                                                      */
/* ------------------------------------------------------------------------ */

static void FillContextInfo(UINT *dmaSize, UINT *segSet, UINT *privSize, UINT *allocList, UINT *patchList)
{
    *dmaSize = V7_DMA_BUFFER_SIZE;
    /* DMA buffers in the aperture. Left in plain system memory (0), VidMm
     * treats the GPU as able to read system memory directly and stops
     * paging presents' sources: GDI's shadow surface reaches the driver as
     * "segment 0, address 0". */
    *segSet = 1u << (V7_APERTURE_ID - 1);
    *privSize = sizeof(V7_DMA_PRIVATE);
    *allocList = V7_ALLOCATION_LIST_SIZE;
    *patchList = V7_PATCH_LIST_SIZE;
}

NTSTATUS APIENTRY V7DdiCreateDevice(CONST HANDLE hAdapter, DXGKARG_CREATEDEVICE *pCreateDevice)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    PAGED_CODE();
    V7Device *dev = new (NonPagedPoolNx) V7Device;
    if (!dev)
    {
        return STATUS_NO_MEMORY;
    }
    RtlZeroMemory(dev, sizeof(*dev));
    dev->Kind = V7_KIND_DEVICE;
    dev->Pid = PsGetCurrentProcessId();
    dev->pAdapter = Adapter(hAdapter);
    dev->hDxgkDevice = pCreateDevice->hDevice;
    dev->SystemDevice = pCreateDevice->Flags.SystemDevice;
    dev->pAdapter->PublishMemorySize();

    if (pCreateDevice->pInfo)
    {
        DXGK_DEVICEINFO *info = pCreateDevice->pInfo;
        RtlZeroMemory(info, sizeof(*info));
        FillContextInfo(&info->DmaBufferSize,
                        &info->DmaBufferSegmentSet,
                        &info->DmaBufferPrivateDataSize,
                        &info->AllocationListSize,
                        &info->PatchLocationListSize);
    }
    pCreateDevice->hDevice = dev;
    DbgPrint(TRACE_LEVEL_INFORMATION, ("viogpu7: CreateDevice %p system=%d\n", dev, dev->SystemDevice));
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiDestroyDevice(CONST HANDLE hDevice)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    PAGED_CODE();
    V7Device *dev = reinterpret_cast<V7Device *>(hDevice);
    dev->pAdapter->m_Engine.DestroyVirglContext(dev);
    delete dev;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiCreateContext(CONST HANDLE hDevice, DXGKARG_CREATECONTEXT *pCreateContext)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    PAGED_CODE();
    V7Context *ctx = new (NonPagedPoolNx) V7Context;
    if (!ctx)
    {
        return STATUS_NO_MEMORY;
    }
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Kind = V7_KIND_CONTEXT;
    ctx->pDevice = reinterpret_cast<V7Device *>(hDevice);
    ctx->pAdapter = ctx->pDevice->pAdapter;
    ctx->NodeOrdinal = pCreateContext->NodeOrdinal;
    ctx->SystemContext = pCreateContext->Flags.SystemContext;

    DXGK_CONTEXTINFO *ci = &pCreateContext->ContextInfo;
    RtlZeroMemory(ci, sizeof(*ci));
    FillContextInfo(&ci->DmaBufferSize,
                    &ci->DmaBufferSegmentSet,
                    &ci->DmaBufferPrivateDataSize,
                    &ci->AllocationListSize,
                    &ci->PatchLocationListSize);
    pCreateContext->hContext = ctx;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiDestroyContext(CONST HANDLE hContext)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    PAGED_CODE();
    delete reinterpret_cast<V7Context *>(hContext);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------------ */
/* Allocations                                                               */
/* ------------------------------------------------------------------------ */

static UINT BytesPerPixel(D3DDDIFORMAT f)
{
    switch (f)
    {
        case D3DDDIFMT_A8R8G8B8:
        case D3DDDIFMT_X8R8G8B8:
        case D3DDDIFMT_A8B8G8R8:
        case D3DDDIFMT_X8B8G8R8:
            return 4;
        case D3DDDIFMT_R5G6B5:
        case D3DDDIFMT_X1R5G5B5:
        case D3DDDIFMT_A1R5G5B5:
            return 2;
        case D3DDDIFMT_P8:
            return 1;
        default:
            return 4;
    }
}

static void FillInfo(V7_ALLOC_INFO *info, V7_ALLOC_TYPE type, UINT w, UINT h, D3DDDIFORMAT fmt)
{
    RtlZeroMemory(info, sizeof(*info));
    info->Magic = V7_ALLOC_MAGIC;
    info->Type = type;
    info->Width = w;
    info->Height = h;
    info->Format = fmt;
    info->BytesPerPixel = BytesPerPixel(fmt);
    /* Pitch is exactly width * bpp: a virtio-gpu 2D resource has no stride
     * of its own, so a scanned-out surface must be tightly packed. */
    info->Pitch = w * info->BytesPerPixel;
    info->Size = ROUND_TO_PAGES((ULONGLONG)info->Pitch * h);
}

NTSTATUS APIENTRY V7DdiGetStandardAllocationDriverData(CONST HANDLE hAdapter,
                                                         DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA *pData)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    PAGED_CODE();
    UNREFERENCED_PARAMETER(hAdapter);
    V7_ALLOC_INFO info;

    switch (pData->StandardAllocationType)
    {
        case D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE:
            {
                D3DKMDT_SHAREDPRIMARYSURFACEDATA *p = pData->pCreateSharedPrimarySurfaceData;
                FillInfo(&info, V7_ALLOC_PRIMARY, p->Width, p->Height, p->Format);
                info.VidPnSourceId = p->VidPnSourceId;
                break;
            }
        case D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE:
            {
                D3DKMDT_SHADOWSURFACEDATA *p = pData->pCreateShadowSurfaceData;
                FillInfo(&info, V7_ALLOC_SHADOW, p->Width, p->Height, p->Format);
                p->Pitch = info.Pitch;
                break;
            }
        case D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE:
            {
                D3DKMDT_STAGINGSURFACEDATA *p = pData->pCreateStagingSurfaceData;
                FillInfo(&info, V7_ALLOC_STAGING, p->Width, p->Height, D3DDDIFMT_X8R8G8B8);
                p->Pitch = info.Pitch;
                break;
            }
        case D3DKMDT_STANDARDALLOCATION_GDISURFACE:
            {
                D3DKMDT_GDISURFACEDATA *p = pData->pCreateGdiSurfaceData;
                FillInfo(&info, V7_ALLOC_GDI, p->Width, p->Height, p->Format);
                p->Pitch = info.Pitch;
                break;
            }
        default:
            return STATUS_NOT_SUPPORTED;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE,
             ("viogpu7: StandardAllocation type=%d %ux%u fmt=%u buf=%p\n",
              pData->StandardAllocationType, info.Width, info.Height, info.Format, pData->pAllocationPrivateDriverData));
    pData->ResourcePrivateDriverDataSize = 0;
    if (pData->pAllocationPrivateDriverData == NULL)
    {
        pData->AllocationPrivateDriverDataSize = sizeof(V7_ALLOC_INFO);
        return STATUS_SUCCESS;
    }
    if (pData->AllocationPrivateDriverDataSize < sizeof(V7_ALLOC_INFO))
    {
        return STATUS_BUFFER_TOO_SMALL;
    }
    RtlCopyMemory(pData->pAllocationPrivateDriverData, &info, sizeof(info));
    pData->AllocationPrivateDriverDataSize = sizeof(V7_ALLOC_INFO);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiCreateAllocation(CONST HANDLE hAdapter, DXGKARG_CREATEALLOCATION *pCreate)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    PAGED_CODE();
    UNREFERENCED_PARAMETER(hAdapter);

    /* A texture with several levels or faces: one group for its allocations
     * (they all arrive in this call). */
    V7Group *group = NULL;
    for (UINT i = 0; i < pCreate->NumAllocations; i++)
    {
        const DXGK_ALLOCATIONINFO *ai = &pCreate->pAllocationInfo[i];
        const V7_ALLOC_INFO *info = (const V7_ALLOC_INFO *)ai->pPrivateDriverData;
        if (ai->PrivateDriverDataSize >= sizeof(V7_ALLOC_INFO) && info && info->Magic == V7_ALLOC_MAGIC &&
            info->GroupType != V7_GROUP_NONE && !group)
        {
            group = (V7Group *)ExAllocatePoolWithTag(NonPagedPool, sizeof(V7Group), V7_TAG);
            if (!group)
                return STATUS_NO_MEMORY;
            RtlZeroMemory(group, sizeof(*group));
            group->Type = info->GroupType;
            group->Format = info->Format;
            group->Levels = info->GroupLevels ? info->GroupLevels : 1;
            group->Layers = info->GroupType == V7_GROUP_CUBE ? 6 : 1;
            group->Width = info->GroupWidth;
            group->Height = info->GroupHeight;
            group->Depth = info->GroupDepth ? info->GroupDepth : 1;
        }
    }

    for (UINT i = 0; i < pCreate->NumAllocations; i++)
    {
        DXGK_ALLOCATIONINFO *ai = &pCreate->pAllocationInfo[i];
        if (ai->PrivateDriverDataSize < sizeof(V7_ALLOC_INFO) || ai->pPrivateDriverData == NULL ||
            ((V7_ALLOC_INFO *)ai->pPrivateDriverData)->Magic != V7_ALLOC_MAGIC)
        {
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: CreateAllocation without driver data\n"));
            for (UINT j = 0; j < i; j++)
            {
                delete reinterpret_cast<V7Allocation *>(pCreate->pAllocationInfo[j].hAllocation);
            }
            return STATUS_INVALID_PARAMETER;
        }

        V7Allocation *alloc = new (NonPagedPoolNx) V7Allocation;
        if (!alloc)
        {
            for (UINT j = 0; j < i; j++)
            {
                delete reinterpret_cast<V7Allocation *>(pCreate->pAllocationInfo[j].hAllocation);
            }
            return STATUS_NO_MEMORY;
        }
        RtlZeroMemory(alloc, sizeof(*alloc));
        RtlCopyMemory(&alloc->Info, ai->pPrivateDriverData, sizeof(V7_ALLOC_INFO));
        if (group && alloc->Info.GroupType != V7_GROUP_NONE)
        {
            alloc->Group = group;
            InterlockedIncrement(&group->Refs);
        }
        if (alloc->Info.Size == 0)
        {
            alloc->Info.Size = PAGE_SIZE;
        }

        ai->Alignment = 0;
        ai->Size = (SIZE_T)alloc->Info.Size;
        ai->PitchAlignedSize = 0;
        ai->HintedBank.Value = 0;
        /* Scanout primaries must be in the memory segment (contiguous, so the
         * host resource backing is one range); anything else may also be
         * mapped through the aperture. */
        UINT segs;
        ai->PreferredSegment.Value = 0;
        if (alloc->Info.Type == V7_ALLOC_PRIMARY)
        {
            segs = 1u << (V7_SEGMENT_ID - 1);
            ai->PreferredSegment.SegmentId0 = V7_SEGMENT_ID;
        }
        else
        {
            /* Aperture only: offered the memory segment as well, VidMm keeps
             * GDI's shadow surface in system memory (segment 0 in the DMA
             * allocation list) where the driver cannot reach it. */
            segs = 1u << (V7_APERTURE_ID - 1);
            ai->PreferredSegment.SegmentId0 = V7_APERTURE_ID;
        }
        ai->SupportedReadSegmentSet = segs;
        ai->SupportedWriteSegmentSet = segs;
        ai->EvictionSegmentSet = 0; /* evict to system memory */
        ai->MaximumRenamingListLength = 0;
        ai->Flags.Value = 0;
        ai->Flags.CpuVisible = 1;
        ai->pAllocationUsageHint = NULL;
        ai->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
        ai->hAllocation = alloc;

        DbgPrint(TRACE_LEVEL_VERBOSE,
                 ("viogpu7: CreateAllocation %p type=%u %ux%u fmt=%u size=%llu\n",
                  alloc,
                  alloc->Info.Type,
                  alloc->Info.Width,
                  alloc->Info.Height,
                  alloc->Info.Format,
                  alloc->Info.Size));
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiDestroyAllocation(CONST HANDLE hAdapter, CONST DXGKARG_DESTROYALLOCATION *pDestroy)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    PAGED_CODE();
    VioGpu7 *pAdapter = Adapter(hAdapter);
    for (UINT i = 0; i < pDestroy->NumAllocations; i++)
    {
        V7Allocation *alloc = reinterpret_cast<V7Allocation *>(pDestroy->pAllocationList[i]);
        if (alloc)
        {
            /* The engine frees it after anything already queued that might
             * still reference it. */
            pAdapter->m_Engine.ReleaseAllocationQueued(alloc);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiDescribeAllocation(CONST HANDLE hAdapter, DXGKARG_DESCRIBEALLOCATION *pDescribe)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    PAGED_CODE();
    UNREFERENCED_PARAMETER(hAdapter);
    V7Allocation *alloc = reinterpret_cast<V7Allocation *>(pDescribe->hAllocation);
    pDescribe->Width = alloc->Info.Width;
    pDescribe->Height = alloc->Info.Height;
    pDescribe->Format = (D3DDDIFORMAT)alloc->Info.Format;
    pDescribe->MultisampleMethod.NumSamples = 0;
    pDescribe->MultisampleMethod.NumQualityLevels = 0;
    /* Exactly the VidPN target modes' VSyncFreq (60/1): dxgkrnl compares the
     * rationals when a primary is made the display mode, and 60000/1000
     * fails that (DXGI reports a mode change in progress). */
    pDescribe->RefreshRate.Numerator = 60;
    pDescribe->RefreshRate.Denominator = 1;
    pDescribe->PrivateDriverFormatAttribute = 0;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiOpenAllocation(CONST HANDLE hDevice, CONST DXGKARG_OPENALLOCATION *pOpen)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    PAGED_CODE();
    V7Device *dev = reinterpret_cast<V7Device *>(hDevice);
    PDXGKRNL_INTERFACE dxgk = dev->pAdapter->GetDxgkInterface();

    for (UINT i = 0; i < pOpen->NumAllocations; i++)
    {
        DXGK_OPENALLOCATIONINFO *oi = &pOpen->pOpenAllocation[i];
        DXGKARGCB_GETHANDLEDATA get = {};
        get.hObject = oi->hAllocation;
        get.Type = DXGK_HANDLE_ALLOCATION;
        /* Our allocation object; device-specific handles are the same. */
        oi->hDeviceSpecificAllocation = dxgk->DxgkCbGetHandleData(&get);
        DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: OpenAllocation kmt=%x -> %p\n", oi->hAllocation, oi->hDeviceSpecificAllocation));
        if (!oi->hDeviceSpecificAllocation)
        {
            return STATUS_INVALID_HANDLE;
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiCloseAllocation(CONST HANDLE hDevice, CONST DXGKARG_CLOSEALLOCATION *pClose)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    PAGED_CODE();
    UNREFERENCED_PARAMETER(hDevice);
    UNREFERENCED_PARAMETER(pClose);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------------ */
/* Paging                                                                    */
/* ------------------------------------------------------------------------ */

static BOOLEAN OurSegment(UINT id)
{
    return id == V7_SEGMENT_ID || id == V7_APERTURE_ID;
}

/* Every operation leaves a token in the DMA buffer so it is never empty. */
static NTSTATUS EmitToken(PVOID *ppDma, UINT *pDmaSize)
{
    if (*pDmaSize < sizeof(ULONGLONG))
    {
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    }
    *(ULONGLONG *)*ppDma = 0x3756474956474F56ULL; /* "VOGVIGV7" */
    *ppDma = (PUCHAR)*ppDma + sizeof(ULONGLONG);
    *pDmaSize -= sizeof(ULONGLONG);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiBuildPagingBuffer(CONST HANDLE hAdapter, DXGKARG_BUILDPAGINGBUFFER *pBuild)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    PAGED_CODE();
    VioGpu7 *pAdapter = Adapter(hAdapter);
    V7Engine *eng = &pAdapter->m_Engine;
    V7Op *op = NULL;

    switch (pBuild->Operation)
    {
        case DXGK_OPERATION_MAP_APERTURE_SEGMENT:
            if (pBuild->MapApertureSegment.SegmentId != V7_APERTURE_ID)
                break;
            op = eng->NewOp(V7_OP_MAP, 0);
            if (!op)
                return STATUS_NO_MEMORY;
            op->Map.Mdl = pBuild->MapApertureSegment.pMdl;
            op->Map.MdlOffsetPages = pBuild->MapApertureSegment.MdlOffset;
            op->Map.AperturePage = (ULONG)pBuild->MapApertureSegment.OffsetInPages;
            op->Map.NumPages = (ULONG)pBuild->MapApertureSegment.NumberOfPages;
            break;

        case DXGK_OPERATION_UNMAP_APERTURE_SEGMENT:
            if (pBuild->UnmapApertureSegment.SegmentId != V7_APERTURE_ID)
                break;
            op = eng->NewOp(V7_OP_UNMAP, 0);
            if (!op)
                return STATUS_NO_MEMORY;
            op->Unmap.AperturePage = (ULONG)pBuild->UnmapApertureSegment.OffsetInPages;
            op->Unmap.NumPages = (ULONG)pBuild->UnmapApertureSegment.NumberOfPages;
            break;

        case DXGK_OPERATION_FILL:
            if (!OurSegment(pBuild->Fill.Destination.SegmentId))
                break;
            op = eng->NewOp(V7_OP_FILL, 0);
            if (!op)
                return STATUS_NO_MEMORY;
            op->Fill.SegmentAddress = (ULONGLONG)pBuild->Fill.Destination.SegmentAddress.QuadPart;
            op->Fill.Size = pBuild->Fill.FillSize;
            op->Fill.Pattern = pBuild->Fill.FillPattern;
            break;

        case DXGK_OPERATION_TRANSFER:
            {
                op = eng->NewOp(V7_OP_TRANSFER, 0);
                if (!op)
                    return STATUS_NO_MEMORY;
                ULONGLONG xoff = pBuild->Transfer.TransferOffset;
                op->Transfer.Size = pBuild->Transfer.TransferSize;
                op->Transfer.Alloc = reinterpret_cast<V7Allocation *>(pBuild->Transfer.hAllocation);
                /* Segment id 0 means system memory described by an MDL, whose
                 * transfer starts MdlOffset pages in. */
                if (pBuild->Transfer.Source.SegmentId == 0)
                {
                    op->Transfer.SrcIsMdl = TRUE;
                    op->Transfer.SrcMdl = pBuild->Transfer.Source.pMdl;
                    op->Transfer.SrcMdlOffset =
                        (ULONGLONG)pBuild->Transfer.MdlOffset * PAGE_SIZE + (xoff % PAGE_SIZE);
                }
                else
                {
                    op->Transfer.SrcSegmentAddress = (ULONGLONG)pBuild->Transfer.Source.SegmentAddress.QuadPart + xoff;
                }
                if (pBuild->Transfer.Destination.SegmentId == 0)
                {
                    op->Transfer.DstIsMdl = TRUE;
                    op->Transfer.DstMdl = pBuild->Transfer.Destination.pMdl;
                    op->Transfer.DstMdlOffset =
                        (ULONGLONG)pBuild->Transfer.MdlOffset * PAGE_SIZE + (xoff % PAGE_SIZE);
                }
                else
                {
                    op->Transfer.DstSegmentAddress = (ULONGLONG)pBuild->Transfer.Destination.SegmentAddress.QuadPart + xoff;
                }
                break;
            }

        case DXGK_OPERATION_DISCARD_CONTENT:
        case DXGK_OPERATION_READ_PHYSICAL:
        case DXGK_OPERATION_WRITE_PHYSICAL:
        default:
            /* Nothing to do, but the buffer still needs to be submittable. */
            break;
    }

    V7Batch *batch = eng->PagingBatch(pBuild->pDmaBufferPrivateData, pBuild->DmaBufferPrivateDataSize);
    if (op)
    {
        if (!batch)
        {
            V7Engine::FreeOp(op);
            return STATUS_NO_MEMORY;
        }
        eng->AddOp(batch, op);
    }
    return EmitToken(&pBuild->pDmaBuffer, &pBuild->DmaSize);
}

/* ------------------------------------------------------------------------ */
/* Present / Render / Patch / Submit                                         */
/* ------------------------------------------------------------------------ */

static V7Allocation *ListAlloc(DXGK_ALLOCATIONLIST *list, UINT index)
{
    return reinterpret_cast<V7Allocation *>(list[index].hDeviceSpecificAllocation);
}

NTSTATUS APIENTRY V7DdiPresent(CONST HANDLE hContext, DXGKARG_PRESENT *pPresent)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    PAGED_CODE();
    V7Engine *eng = &V7AdapterFromDeviceOrContext(hContext)->m_Engine;
    V7Batch *batch = eng->StampBatch(pPresent->pDmaBufferPrivateData, pPresent->DmaBufferPrivateDataSize);

    if (!batch)
    {
        DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: Present flags=%x priv=%p size=%u: no batch\n", pPresent->Flags.Value, pPresent->pDmaBufferPrivateData, pPresent->DmaBufferPrivateDataSize));
        /* A flip needs no work in the DMA buffer: the new primary arrives
         * through SetVidPnSourceAddress. */
        if (pPresent->Flags.Flip)
        {
            if (pPresent->pDmaBuffer && pPresent->DmaSize >= sizeof(ULONGLONG))
                return EmitToken(&pPresent->pDmaBuffer, &pPresent->DmaSize);
            return STATUS_SUCCESS;
        }
        return STATUS_NO_MEMORY;
    }

    if (pPresent->Flags.Blt)
    {
        V7Allocation *src = ListAlloc(pPresent->pAllocationList, DXGK_PRESENT_SOURCE_INDEX);
        V7Allocation *dst = ListAlloc(pPresent->pAllocationList, DXGK_PRESENT_DESTINATION_INDEX);
        UINT n = pPresent->SubRectCnt ? pPresent->SubRectCnt : 1;
        V7Op *op = eng->NewOp(V7_OP_BLT, n);
        if (!op)
            return STATUS_NO_MEMORY;
        op->Blt.Src = src;
        op->Blt.Dst = dst;
        op->Blt.SrcRect = pPresent->SrcRect;
        op->Blt.DstRect = pPresent->DstRect;
        op->Blt.NumRects = n;
        for (UINT i = 0; i < n; i++)
        {
            op->Rects[i] = pPresent->SubRectCnt ? pPresent->pDstSubRects[i] : pPresent->DstRect;
        }
        eng->AddOp(batch, op);
    }
    else if (pPresent->Flags.ColorFill)
    {
        V7Allocation *dst = ListAlloc(pPresent->pAllocationList, DXGK_PRESENT_DESTINATION_INDEX);
        UINT n = pPresent->SubRectCnt ? pPresent->SubRectCnt : 1;
        V7Op *op = eng->NewOp(V7_OP_COLORFILL, n);
        if (!op)
            return STATUS_NO_MEMORY;
        op->ColorFill.Dst = dst;
        op->ColorFill.Color = pPresent->Color;
        op->ColorFill.NumRects = n;
        for (UINT i = 0; i < n; i++)
        {
            op->Rects[i] = pPresent->SubRectCnt ? pPresent->pDstSubRects[i] : pPresent->DstRect;
        }
        eng->AddOp(batch, op);
    }
    /* Flip: the new primary arrives through SetVidPnSourceAddress
     * (FlipOnVSyncMmIo), so the DMA buffer has nothing to do. */

    /* Reference every allocation the present uses through a patch location.
     * Without one, VidMm does not page the source in: GDI's shadow surface
     * reaches DxgkDdiPatch still at segment 0, address 0. Each slot is an
     * 8-byte field in the DMA buffer that Patch would receive the address in. */
    PUCHAR dmaStart = (PUCHAR)pPresent->pDmaBuffer;
    UINT indices[2] = {DXGK_PRESENT_SOURCE_INDEX, DXGK_PRESENT_DESTINATION_INDEX};
    UINT used = 0;
    for (UINT k = 0; k < 2; k++)
    {
        if (!(pPresent->Flags.Blt || (pPresent->Flags.ColorFill && indices[k] == DXGK_PRESENT_DESTINATION_INDEX)))
        {
            continue;
        }
        if (used >= pPresent->PatchLocationListOutSize || pPresent->DmaSize < sizeof(ULONGLONG))
        {
            break;
        }
        D3DDDI_PATCHLOCATIONLIST *pl = pPresent->pPatchLocationListOut;
        RtlZeroMemory(pl, sizeof(*pl));
        pl->AllocationIndex = indices[k];
        pl->SlotId = used;
        pl->PatchOffset = (UINT)((PUCHAR)pPresent->pDmaBuffer - dmaStart);
        *(ULONGLONG *)pPresent->pDmaBuffer = 0;
        pPresent->pDmaBuffer = (PUCHAR)pPresent->pDmaBuffer + sizeof(ULONGLONG);
        pPresent->DmaSize -= sizeof(ULONGLONG);
        pPresent->pPatchLocationListOut++;
        used++;
    }

    return EmitToken(&pPresent->pDmaBuffer, &pPresent->DmaSize);
}

/* One 8-byte patch slot per allocation in the list: without a patch
 * location VidMm does not page an allocation in, and Patch reports where
 * each one is. */
static void EmitPatchSlots(DXGKARG_RENDER *r)
{
    PUCHAR start = (PUCHAR)r->pDmaBuffer;
    for (UINT i = 0; i < r->AllocationListSize && i < r->PatchLocationListOutSize; i++)
    {
        if (r->DmaSize < 2 * sizeof(ULONGLONG)) /* keep room for the token */
            break;
        D3DDDI_PATCHLOCATIONLIST *pl = r->pPatchLocationListOut;
        RtlZeroMemory(pl, sizeof(*pl));
        pl->AllocationIndex = i;
        pl->SlotId = i;
        pl->PatchOffset = (UINT)((PUCHAR)r->pDmaBuffer - start);
        *(ULONGLONG *)r->pDmaBuffer = 0;
        r->pDmaBuffer = (PUCHAR)r->pDmaBuffer + sizeof(ULONGLONG);
        r->DmaSize -= sizeof(ULONGLONG);
        r->pPatchLocationListOut++;
    }
}

/* A virgl stream from the UMD (viogpu7_virgl.h) -> a V7_OP_VIRGL op. */
static NTSTATUS BuildVirglOp(V7Engine *eng, V7Device *dev, DXGKARG_RENDER *r, V7Op **out)
{
    *out = NULL;
    V7VG_HDR h;
    if (r->CommandLength < sizeof(h))
        return STATUS_SUCCESS;
    __try
    {
        RtlCopyMemory(&h, r->pCommand, sizeof(h));
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (h.Magic != V7VG_MAGIC)
        return STATUS_SUCCESS; /* not a virgl stream: nothing to run */
    ULONGLONG flagBytes = ((ULONGLONG)h.NumAllocs + 3) & ~3ull;
    ULONGLONG need = sizeof(h) + (ULONGLONG)h.NumRelocs * 4 + flagBytes + (ULONGLONG)h.Dwords * 4;
    if (h.NumAllocs > r->AllocationListSize || need > r->CommandLength || h.Dwords == 0)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: bad virgl stream (%u dwords, %u relocs, %u allocs, %u bytes)\n",
                                     h.Dwords, h.NumRelocs, h.NumAllocs, r->CommandLength));
        return STATUS_INVALID_PARAMETER;
    }
    V7Op *op = eng->NewVirglOp(h.Dwords, h.NumRelocs, h.NumAllocs);
    if (!op)
        return STATUS_NO_MEMORY;
    const UCHAR *p = (const UCHAR *)r->pCommand + sizeof(h);
    __try
    {
        RtlCopyMemory(op->Virgl.Relocs, p, (SIZE_T)h.NumRelocs * 4);
        p += (SIZE_T)h.NumRelocs * 4;
        RtlCopyMemory(op->Virgl.Flags, p, h.NumAllocs);
        p += (SIZE_T)flagBytes;
        RtlCopyMemory(op->Virgl.Stream, p, (SIZE_T)h.Dwords * 4);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        V7Engine::FreeOp(op);
        return STATUS_INVALID_PARAMETER;
    }
    for (UINT i = 0; i < h.NumAllocs; i++)
        op->Virgl.Allocs[i] = reinterpret_cast<V7Allocation *>(r->pAllocationList[i].hDeviceSpecificAllocation);
    op->Virgl.Dev = dev;
    *out = op;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiRender(CONST HANDLE hContext, DXGKARG_RENDER *pRender)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    PAGED_CODE();
    V7Engine *eng = &V7AdapterFromDeviceOrContext(hContext)->m_Engine;
    /* Windows 7 passes the device here (a context where one exists). */
    V7Context *ctx = reinterpret_cast<V7Context *>(hContext);
    V7Device *dev = ctx->Kind == V7_KIND_CONTEXT ? ctx->pDevice : reinterpret_cast<V7Device *>(hContext);
    V7Op *op = NULL;
    if (dev->Kind == V7_KIND_DEVICE && eng->VirglEnabled())
    {
        NTSTATUS st = BuildVirglOp(eng, dev, pRender, &op);
        if (!NT_SUCCESS(st))
            return st;
    }
    V7Batch *batch = eng->StampBatch(pRender->pDmaBufferPrivateData, pRender->DmaBufferPrivateDataSize);
    if (!batch)
    {
        if (op)
            V7Engine::FreeOp(op);
        return STATUS_NO_MEMORY;
    }
    if (op)
        eng->AddOp(batch, op);
    EmitPatchSlots(pRender);
    return EmitToken(&pRender->pDmaBuffer, &pRender->DmaSize);
}

NTSTATUS APIENTRY V7DdiPatch(CONST HANDLE hAdapter, CONST DXGKARG_PATCH *pPatch)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    UNREFERENCED_PARAMETER(hAdapter);
    /* Called in submission order with each allocation's final placement for
     * this buffer; VidMm will not move an allocation a pending buffer uses,
     * so recording it on the allocation is enough. */
    for (UINT i = 0; i < pPatch->AllocationListSize; i++)
    {
        const DXGK_ALLOCATIONLIST *e = &pPatch->pAllocationList[i];
        DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: Patch[%u] alloc=%p seg=%u addr=%llx\n", i, e->hDeviceSpecificAllocation, (UINT)e->SegmentId, (ULONGLONG)e->PhysicalAddress.QuadPart));
        V7Engine::NotePlacement(reinterpret_cast<V7Allocation *>(e->hDeviceSpecificAllocation),
                                e->SegmentId,
                                *(LARGE_INTEGER *)&e->PhysicalAddress);
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiSubmitCommand(CONST HANDLE hAdapter, CONST DXGKARG_SUBMITCOMMAND *pSubmit)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    VioGpu7 *pAdapter = Adapter(hAdapter);
    pAdapter->m_Engine.Submit(pSubmit->pDmaBufferPrivateData,
                              pSubmit->DmaBufferPrivateDataSize,
                              pSubmit->SubmissionFenceId,
                              pSubmit->Flags.Paging);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiPreemptCommand(CONST HANDLE hAdapter, CONST DXGKARG_PREEMPTCOMMAND *pPreempt)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    Adapter(hAdapter)->m_Engine.Preempt(pPreempt->PreemptionFenceId);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiQueryCurrentFence(CONST HANDLE hAdapter, DXGKARG_QUERYCURRENTFENCE *pFence)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    pFence->CurrentFence = Adapter(hAdapter)->m_Engine.LastCompletedFence();
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiResetFromTimeout(CONST HANDLE hAdapter)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    DbgPrint(TRACE_LEVEL_INFORMATION, ("viogpu7: ResetFromTimeout\n"));
    Adapter(hAdapter)->m_Engine.ResetFromTimeout();
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiRestartFromTimeout(CONST HANDLE hAdapter)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    UNREFERENCED_PARAMETER(hAdapter);
    DbgPrint(TRACE_LEVEL_INFORMATION, ("viogpu7: RestartFromTimeout\n"));
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiCollectDbgInfo(CONST HANDLE hAdapter, CONST DXGKARG_COLLECTDBGINFO *pInfo)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pInfo);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------------ */
/* Display: source address, vsync, scan line                                 */
/* ------------------------------------------------------------------------ */

NTSTATUS APIENTRY V7DdiSetVidPnSourceAddress(CONST HANDLE hAdapter, CONST DXGKARG_SETVIDPNSOURCEADDRESS *pSet)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    VioGpu7 *pAdapter = Adapter(hAdapter);
    if (pSet->VidPnSourceId != 0)
    {
        return STATUS_INVALID_PARAMETER;
    }
    pAdapter->m_Engine.SetPrimary(reinterpret_cast<V7Allocation *>(pSet->hAllocation), pSet->PrimaryAddress);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiControlInterrupt(CONST HANDLE hAdapter, CONST DXGK_INTERRUPT_TYPE type, BOOLEAN enable)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    if (type == DXGK_INTERRUPT_CRTC_VSYNC)
    {
        Adapter(hAdapter)->m_Engine.EnableVSync(enable);
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS APIENTRY V7DdiGetScanLine(CONST HANDLE hAdapter, DXGKARG_GETSCANLINE *pScanLine)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    VioGpu7 *pAdapter = Adapter(hAdapter);
    pAdapter->m_Engine.GetScanLine(&pScanLine->InVerticalBlank, &pScanLine->ScanLine, pAdapter->GetCurrentHeight());
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------------ */
/* Required by DxgkInitialize; nothing to do on this device.                 */
/* ------------------------------------------------------------------------ */

NTSTATUS APIENTRY V7DdiSetPalette(CONST HANDLE hAdapter, CONST DXGKARG_SETPALETTE *pSetPalette)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(pSetPalette);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiAcquireSwizzlingRange(CONST HANDLE hAdapter, DXGKARG_ACQUIRESWIZZLINGRANGE *p)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(p);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS APIENTRY V7DdiReleaseSwizzlingRange(CONST HANDLE hAdapter, CONST DXGKARG_RELEASESWIZZLINGRANGE *p)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(p);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS APIENTRY V7DdiStopCapture(CONST HANDLE hAdapter, CONST DXGKARG_STOPCAPTURE *p)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(p);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY V7DdiNotifyAcpiEvent(IN_CONST_PVOID pContext,
                                         IN_DXGK_EVENT_TYPE EventType,
                                         IN_ULONG Event,
                                         IN_PVOID Argument,
                                         OUT_PULONG AcpiFlags)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    UNREFERENCED_PARAMETER(pContext);
    UNREFERENCED_PARAMETER(EventType);
    UNREFERENCED_PARAMETER(Event);
    UNREFERENCED_PARAMETER(Argument);
    *AcpiFlags = 0;
    return STATUS_SUCCESS;
}

VOID APIENTRY V7DdiControlEtwLogging(IN_BOOLEAN Enable, IN_ULONG Flags, IN_UCHAR Level)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("viogpu7: %s\n", __FUNCTION__));
    UNREFERENCED_PARAMETER(Enable);
    UNREFERENCED_PARAMETER(Flags);
    UNREFERENCED_PARAMETER(Level);
}
