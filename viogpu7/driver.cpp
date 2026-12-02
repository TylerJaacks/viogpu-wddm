/*
 * Copyright (C) 2019-2022 Red Hat, Inc.
 *
 * Written By: Vadim Rozenfeld <vrozenfe@redhat.com>
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met :
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and / or other materials provided with the distribution.
 * 3. Neither the names of the copyright holders nor the names of their contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.IN NO EVENT SHALL THE COPYRIGHT HOLDERS OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include "driver.h"
#include "viogpu7.h"
#include "helper.h"
#include "baseobj.h"
#include "viogpu_pnp_fixup.h"

#pragma code_seg(push)
#pragma code_seg("INIT")

int nDebugLevel;
int virtioDebugLevel;
int bDebugPrint;
int bBreakAlways;

tDebugPrintFunc VirtioDebugPrintProc;

/* The trace level: DebugLevel under the service's Parameters key, if set. */
static void ReadDebugLevel(PUNICODE_STRING RegistryPath)
{
    WCHAR path[256];
    UNICODE_STRING name, value;
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    ULONG len;

    if (!NT_SUCCESS(RtlStringCbPrintfW(path, sizeof(path), L"%wZ\\Parameters", RegistryPath)))
        return;
    RtlInitUnicodeString(&name, path);
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&key, KEY_QUERY_VALUE, &oa)))
        return;
    RtlInitUnicodeString(&value, L"DebugLevel");
    if (NT_SUCCESS(ZwQueryValueKey(key, &value, KeyValuePartialInformation, info, sizeof(buf), &len)) &&
        info->Type == REG_DWORD && info->DataLength == sizeof(ULONG))
    {
        nDebugLevel = (int)*(ULONG *)info->Data;
    }
    ZwClose(key);
}

void InitializeDebugPrints(IN PDRIVER_OBJECT DriverObject, IN PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(DriverObject);
    bDebugPrint = 1;
#if DBG
    virtioDebugLevel = 0x5;
    bBreakAlways = 1;
    nDebugLevel = TRACE_LEVEL_INFORMATION;
#else
    virtioDebugLevel = 0x2;
    bBreakAlways = 0;
    nDebugLevel = TRACE_LEVEL_ERROR;
#endif
#if defined(COM_DEBUG)
    VirtioDebugPrintProc = DebugPrintFuncSerial;
#else
    VirtioDebugPrintProc = DebugPrintFuncKdPrint;
#endif
    ReadDebugLevel(RegistryPath);
}

extern "C" NTSTATUS DriverEntry(_In_ DRIVER_OBJECT *pDriverObject, _In_ UNICODE_STRING *pRegistryPath)
{
    PAGED_CODE();
    WPP_INIT_TRACING(pDriverObject, pRegistryPath);

    DbgPrint(TRACE_LEVEL_INFORMATION, ("---> viogpu7 (WDDM 1.1) built %s %s\n", __DATE__, __TIME__));

    DRIVER_INITIALIZATION_DATA InitialData = {0};

    /* WDDM 1.1: the Windows 7 DDI version. */
    InitialData.Version = DXGKDDI_INTERFACE_VERSION_WIN7;

    InitialData.DxgkDdiAddDevice = VioGpu7AddDevice;
    InitialData.DxgkDdiStartDevice = VioGpu7StartDevice;
    InitialData.DxgkDdiStopDevice = VioGpu7StopDevice;
    InitialData.DxgkDdiRemoveDevice = VioGpu7RemoveDevice;
    InitialData.DxgkDdiDispatchIoRequest = VioGpu7DispatchIoRequest;
    InitialData.DxgkDdiInterruptRoutine = VioGpu7InterruptRoutine;
    InitialData.DxgkDdiDpcRoutine = VioGpu7DpcRoutine;
    InitialData.DxgkDdiQueryChildRelations = VioGpu7QueryChildRelations;
    InitialData.DxgkDdiQueryChildStatus = VioGpu7QueryChildStatus;
    InitialData.DxgkDdiQueryDeviceDescriptor = VioGpu7QueryDeviceDescriptor;
    InitialData.DxgkDdiSetPowerState = VioGpu7SetPowerState;
    InitialData.DxgkDdiNotifyAcpiEvent = V7DdiNotifyAcpiEvent;
    InitialData.DxgkDdiResetDevice = VioGpu7ResetDevice;
    InitialData.DxgkDdiUnload = VioGpu7Unload;
    InitialData.DxgkDdiQueryInterface = VioGpu7QueryInterface;
    InitialData.DxgkDdiControlEtwLogging = V7DdiControlEtwLogging;

    InitialData.DxgkDdiQueryAdapterInfo = VioGpu7QueryAdapterInfo;
    InitialData.DxgkDdiCreateDevice = V7DdiCreateDevice;
    InitialData.DxgkDdiCreateAllocation = V7DdiCreateAllocation;
    InitialData.DxgkDdiDestroyAllocation = V7DdiDestroyAllocation;
    InitialData.DxgkDdiDescribeAllocation = V7DdiDescribeAllocation;
    InitialData.DxgkDdiGetStandardAllocationDriverData = V7DdiGetStandardAllocationDriverData;
    InitialData.DxgkDdiAcquireSwizzlingRange = V7DdiAcquireSwizzlingRange;
    InitialData.DxgkDdiReleaseSwizzlingRange = V7DdiReleaseSwizzlingRange;
    InitialData.DxgkDdiPatch = V7DdiPatch;
    InitialData.DxgkDdiSubmitCommand = V7DdiSubmitCommand;
    InitialData.DxgkDdiPreemptCommand = V7DdiPreemptCommand;
    InitialData.DxgkDdiBuildPagingBuffer = V7DdiBuildPagingBuffer;
    InitialData.DxgkDdiSetPalette = V7DdiSetPalette;
    InitialData.DxgkDdiSetPointerPosition = VioGpu7SetPointerPosition;
    InitialData.DxgkDdiSetPointerShape = VioGpu7SetPointerShape;
    InitialData.DxgkDdiResetFromTimeout = V7DdiResetFromTimeout;
    InitialData.DxgkDdiRestartFromTimeout = V7DdiRestartFromTimeout;
    InitialData.DxgkDdiEscape = VioGpu7Escape;
    InitialData.DxgkDdiCollectDbgInfo = V7DdiCollectDbgInfo;
    InitialData.DxgkDdiQueryCurrentFence = V7DdiQueryCurrentFence;
    InitialData.DxgkDdiIsSupportedVidPn = VioGpu7IsSupportedVidPn;
    InitialData.DxgkDdiRecommendFunctionalVidPn = VioGpu7RecommendFunctionalVidPn;
    InitialData.DxgkDdiEnumVidPnCofuncModality = VioGpu7EnumVidPnCofuncModality;
    InitialData.DxgkDdiSetVidPnSourceAddress = V7DdiSetVidPnSourceAddress;
    InitialData.DxgkDdiSetVidPnSourceVisibility = VioGpu7SetVidPnSourceVisibility;
    InitialData.DxgkDdiCommitVidPn = VioGpu7CommitVidPn;
    InitialData.DxgkDdiUpdateActiveVidPnPresentPath = VioGpu7UpdateActiveVidPnPresentPath;
    InitialData.DxgkDdiRecommendMonitorModes = VioGpu7RecommendMonitorModes;
    InitialData.DxgkDdiRecommendVidPnTopology = VioGpu7RecommendVidPnTopology;
    InitialData.DxgkDdiGetScanLine = V7DdiGetScanLine;
    InitialData.DxgkDdiStopCapture = V7DdiStopCapture;
    InitialData.DxgkDdiControlInterrupt = V7DdiControlInterrupt;
    InitialData.DxgkDdiDestroyDevice = V7DdiDestroyDevice;
    InitialData.DxgkDdiOpenAllocation = V7DdiOpenAllocation;
    InitialData.DxgkDdiCloseAllocation = V7DdiCloseAllocation;
    InitialData.DxgkDdiRender = V7DdiRender;
    InitialData.DxgkDdiPresent = V7DdiPresent;
    InitialData.DxgkDdiCreateContext = V7DdiCreateContext;
    InitialData.DxgkDdiDestroyContext = V7DdiDestroyContext;

    NTSTATUS Status = DxgkInitialize(pDriverObject, pRegistryPath, &InitialData);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("DxgkInitialize failed with Status: 0x%X\n", Status));
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return Status;
}
// END: Init Code
#pragma code_seg(pop)

#pragma code_seg(push)
#pragma code_seg("PAGE")

//
// PnP DDIs
//

VOID VioGpu7Unload(VOID)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_INFORMATION, ("<--> %s\n", __FUNCTION__));
    WPP_CLEANUP(NULL);
}

NTSTATUS
VioGpu7AddDevice(_In_ DEVICE_OBJECT *pPhysicalDeviceObject, _Outptr_ PVOID *ppDeviceContext)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    if ((pPhysicalDeviceObject == NULL) || (ppDeviceContext == NULL))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("One of pPhysicalDeviceObject (%p), ppDeviceContext (%p) is NULL",
                  pPhysicalDeviceObject,
                  ppDeviceContext));
        return STATUS_INVALID_PARAMETER;
    }
    *ppDeviceContext = NULL;

    VioGpu7 *pVioGpu7 = new (NonPagedPoolNx) VioGpu7(pPhysicalDeviceObject);
    if (pVioGpu7 == NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("pVioGpu7 failed to be allocated"));
        return STATUS_NO_MEMORY;
    }

    *ppDeviceContext = pVioGpu7;

    VioGpuInstallDisplayFixup(pPhysicalDeviceObject);

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s ppDeviceContext = %p\n", __FUNCTION__, pVioGpu7));
    return STATUS_SUCCESS;
}

NTSTATUS
VioGpu7RemoveDevice(_In_ VOID *pDeviceContext)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s 0x%p\n", __FUNCTION__, pDeviceContext));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(pDeviceContext);

    if (pVioGpu7)
    {
        VioGpuRemoveDisplayFixup(pVioGpu7->GetPhysicalDevice());
        delete pVioGpu7;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return STATUS_SUCCESS;
}

NTSTATUS
VioGpu7StartDevice(_In_ VOID *pDeviceContext,
                     _In_ DXGK_START_INFO *pDxgkStartInfo,
                     _In_ DXGKRNL_INTERFACE *pDxgkInterface,
                     _Out_ ULONG *pNumberOfViews,
                     _Out_ ULONG *pNumberOfChildren)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(pDeviceContext != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(pDeviceContext);
    {
        NTSTATUS _st = pVioGpu7->StartDevice(pDxgkStartInfo, pDxgkInterface, pNumberOfViews, pNumberOfChildren);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
VioGpu7StopDevice(_In_ VOID *pDeviceContext)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(pDeviceContext != NULL);
    DbgPrint(TRACE_LEVEL_INFORMATION, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(pDeviceContext);
    {
        NTSTATUS _st = pVioGpu7->StopDevice();
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
VioGpu7DispatchIoRequest(_In_ VOID *pDeviceContext,
                           _In_ ULONG VidPnSourceId,
                           _In_ VIDEO_REQUEST_PACKET *pVideoRequestPacket)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(pDeviceContext != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(pDeviceContext);
    if (!pVioGpu7->IsDriverActive())
    {
        VIOGPU_LOG_ASSERTION1("VioGpu7 (0x%I64x) is being called when not active!", pVioGpu7);
        return STATUS_UNSUCCESSFUL;
    }
    {
        NTSTATUS _st = pVioGpu7->DispatchIoRequest(VidPnSourceId, pVideoRequestPacket);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
VioGpu7SetPowerState(_In_ VOID *pDeviceContext,
                       _In_ ULONG HardwareUid,
                       _In_ DEVICE_POWER_STATE DevicePowerState,
                       _In_ POWER_ACTION ActionType)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(pDeviceContext != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(pDeviceContext);
    if (!pVioGpu7->IsDriverActive())
    {
        return STATUS_SUCCESS;
    }
    {
        NTSTATUS _st = pVioGpu7->SetPowerState(HardwareUid, DevicePowerState, ActionType);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
VioGpu7QueryChildRelations(_In_ VOID *pDeviceContext,
                             _Out_writes_bytes_(ChildRelationsSize) DXGK_CHILD_DESCRIPTOR *pChildRelations,
                             _In_ ULONG ChildRelationsSize)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(pDeviceContext != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(pDeviceContext);
    {
        NTSTATUS _st = pVioGpu7->QueryChildRelations(pChildRelations, ChildRelationsSize);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
VioGpu7QueryChildStatus(_In_ VOID *pDeviceContext,
                          _Inout_ DXGK_CHILD_STATUS *pChildStatus,
                          _In_ BOOLEAN NonDestructiveOnly)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(pDeviceContext != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(pDeviceContext);
    {
        NTSTATUS _st = pVioGpu7->QueryChildStatus(pChildStatus, NonDestructiveOnly);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
VioGpu7QueryDeviceDescriptor(_In_ VOID *pDeviceContext,
                               _In_ ULONG ChildUid,
                               _Inout_ DXGK_DEVICE_DESCRIPTOR *pDeviceDescriptor)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(pDeviceContext != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(pDeviceContext);
    if (!pVioGpu7->IsDriverActive())
    {
        DbgPrint(TRACE_LEVEL_WARNING, ("VIOGPU (%p) is being called when not active!", pVioGpu7));
        return STATUS_UNSUCCESSFUL;
    }
    {
        NTSTATUS _st = pVioGpu7->QueryDeviceDescriptor(ChildUid, pDeviceDescriptor);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
APIENTRY
VioGpu7QueryAdapterInfo(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(hAdapter != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(hAdapter);
    {
        NTSTATUS _st = pVioGpu7->QueryAdapterInfo(pQueryAdapterInfo);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
APIENTRY
VioGpu7SetPointerPosition(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_SETPOINTERPOSITION *pSetPointerPosition)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(hAdapter != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(hAdapter);
    if (!pVioGpu7->IsDriverActive())
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("VioGpu (%p) is being called when not active!", pVioGpu7));
        VioGpuDbgBreak();
        return STATUS_UNSUCCESSFUL;
    }
    {
        NTSTATUS _st = pVioGpu7->SetPointerPosition(pSetPointerPosition);
        (void)_st;
        return _st;
    }
}

NTSTATUS
APIENTRY
VioGpu7SetPointerShape(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_SETPOINTERSHAPE *pSetPointerShape)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(hAdapter != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(hAdapter);
    if (!pVioGpu7->IsDriverActive())
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("<---> %s VioGpu (%p) is being called when not active!\n", __FUNCTION__, pVioGpu7));
        return STATUS_UNSUCCESSFUL;
    }
    {
        NTSTATUS _st = pVioGpu7->SetPointerShape(pSetPointerShape);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
APIENTRY
VioGpu7Escape(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_ESCAPE *pEscape)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(hAdapter != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(hAdapter);
    if (!pVioGpu7->IsDriverActive())
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("<---> %s VioGpu (%p) is being called when not active!\n", __FUNCTION__, pVioGpu7));
        return STATUS_UNSUCCESSFUL;
    }
    {
        NTSTATUS _st = pVioGpu7->Escape(pEscape);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
APIENTRY
VioGpu7IsSupportedVidPn(_In_ CONST HANDLE hAdapter, _Inout_ DXGKARG_ISSUPPORTEDVIDPN *pIsSupportedVidPn)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(hAdapter != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(hAdapter);
    if (!pVioGpu7->IsDriverActive())
    {
        DbgPrint(TRACE_LEVEL_WARNING, ("VIOGPU (%p) is being called when not active!", pVioGpu7));
        return STATUS_UNSUCCESSFUL;
    }
    {
        NTSTATUS _st = pVioGpu7->IsSupportedVidPn(pIsSupportedVidPn);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
APIENTRY
VioGpu7RecommendFunctionalVidPn(_In_ CONST HANDLE hAdapter,
                                  _In_ CONST DXGKARG_RECOMMENDFUNCTIONALVIDPN *CONST pRecommendFunctionalVidPn)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(hAdapter != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(hAdapter);
    if (!pVioGpu7->IsDriverActive())
    {
        VIOGPU_LOG_ASSERTION1("VIOGPU (%p) is being called when not active!", pVioGpu7);
        return STATUS_UNSUCCESSFUL;
    }
    {
        NTSTATUS _st = pVioGpu7->RecommendFunctionalVidPn(pRecommendFunctionalVidPn);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
VioGpu7QueryInterface(_In_ CONST PVOID pDeviceContext, _In_ CONST PQUERY_INTERFACE pQueryInterface)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(pDeviceContext != NULL);
    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(pDeviceContext);
    {
        NTSTATUS _st = pVioGpu7->QueryInterface(pQueryInterface);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
APIENTRY
VioGpu7RecommendVidPnTopology(_In_ CONST HANDLE hAdapter,
                                _In_ CONST DXGKARG_RECOMMENDVIDPNTOPOLOGY *CONST pRecommendVidPnTopology)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(hAdapter != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(hAdapter);
    if (!pVioGpu7->IsDriverActive())
    {
        VIOGPU_LOG_ASSERTION1("VIOGPU (%p) is being called when not active!", pVioGpu7);
        return STATUS_UNSUCCESSFUL;
    }
    {
        NTSTATUS _st = pVioGpu7->RecommendVidPnTopology(pRecommendVidPnTopology);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
APIENTRY
VioGpu7RecommendMonitorModes(_In_ CONST HANDLE hAdapter,
                               _In_ CONST DXGKARG_RECOMMENDMONITORMODES *CONST pRecommendMonitorModes)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(hAdapter != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(hAdapter);
    if (!pVioGpu7->IsDriverActive())
    {
        VIOGPU_LOG_ASSERTION1("VIOGPU (%p) is being called when not active!", pVioGpu7);
        return STATUS_UNSUCCESSFUL;
    }
    {
        NTSTATUS _st = pVioGpu7->RecommendMonitorModes(pRecommendMonitorModes);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
APIENTRY
VioGpu7EnumVidPnCofuncModality(_In_ CONST HANDLE hAdapter,
                                 _In_ CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY *CONST pEnumCofuncModality)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(hAdapter != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(hAdapter);
    if (!pVioGpu7->IsDriverActive())
    {
        VIOGPU_LOG_ASSERTION1("VIOGPU (%p) is being called when not active!", pVioGpu7);
        return STATUS_UNSUCCESSFUL;
    }
    {
        NTSTATUS _st = pVioGpu7->EnumVidPnCofuncModality(pEnumCofuncModality);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
APIENTRY
VioGpu7SetVidPnSourceVisibility(_In_ CONST HANDLE hAdapter,
                                  _In_ CONST DXGKARG_SETVIDPNSOURCEVISIBILITY *pSetVidPnSourceVisibility)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(hAdapter != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(hAdapter);
    if (!pVioGpu7->IsDriverActive())
    {
        VIOGPU_LOG_ASSERTION1("VIOGPU (%p) is being called when not active!", pVioGpu7);
        return STATUS_UNSUCCESSFUL;
    }
    {
        NTSTATUS _st = pVioGpu7->SetVidPnSourceVisibility(pSetVidPnSourceVisibility);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
APIENTRY
VioGpu7CommitVidPn(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_COMMITVIDPN *CONST pCommitVidPn)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(hAdapter != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(hAdapter);
    if (!pVioGpu7->IsDriverActive())
    {
        VIOGPU_LOG_ASSERTION1("VIOGPU (%p) is being called when not active!", pVioGpu7);
        return STATUS_UNSUCCESSFUL;
    }
    {
        NTSTATUS _st = pVioGpu7->CommitVidPn(pCommitVidPn);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

NTSTATUS
APIENTRY
VioGpu7UpdateActiveVidPnPresentPath(_In_ CONST HANDLE hAdapter,
                                      _In_ CONST DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *CONST pUpdateActiveVidPnPresentPath)
{
    PAGED_CODE();
    VIOGPU_ASSERT_CHK(hAdapter != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(hAdapter);
    if (!pVioGpu7->IsDriverActive())
    {
        VIOGPU_LOG_ASSERTION1("VIOGPU (%p) is being called when not active!", pVioGpu7);
        return STATUS_UNSUCCESSFUL;
    }
    {
        NTSTATUS _st = pVioGpu7->UpdateActiveVidPnPresentPath(pUpdateActiveVidPnPresentPath);
        if (!NT_SUCCESS(_st))
            DbgPrint(TRACE_LEVEL_ERROR, ("viogpu7: %s -> 0x%X\n", __FUNCTION__, _st));
        return _st;
    }
}

// END: Paged Code
#pragma code_seg(pop)

#pragma code_seg(push)
#pragma code_seg()
// BEGIN: Non-Paged Code

VOID VioGpu7DpcRoutine(_In_ VOID *pDeviceContext)
{
    VIOGPU_ASSERT_CHK(pDeviceContext != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(pDeviceContext);
    if (!pVioGpu7->IsHardwareInit())
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("VioGpu (%p) is being called when not active!", pVioGpu7));
        return;
    }
    pVioGpu7->DpcRoutine();
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

BOOLEAN
VioGpu7InterruptRoutine(_In_ VOID *pDeviceContext, _In_ ULONG MessageNumber)
{
    VIOGPU_ASSERT_CHK(pDeviceContext != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(pDeviceContext);
    {
        NTSTATUS _st = pVioGpu7->InterruptRoutine(MessageNumber);
        (void)_st;
        return _st;
    }
}

VOID VioGpu7ResetDevice(_In_ VOID *pDeviceContext)
{
    VIOGPU_ASSERT_CHK(pDeviceContext != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VioGpu7 *pVioGpu7 = reinterpret_cast<VioGpu7 *>(pDeviceContext);
    pVioGpu7->ResetDevice();
}

#if defined(COM_DEBUG)

#ifndef RHEL_DEBUG_PORT
#define RHEL_DEBUG_PORT  ((PUCHAR)0x3F8)
#endif
#define TEMP_BUFFER_SIZE 256

void DebugPrintFuncSerial(const char *format, ...)
{
    char buf[TEMP_BUFFER_SIZE];
    NTSTATUS status;
    size_t len;
    va_list list;
    va_start(list, format);
    status = RtlStringCbVPrintfA(buf, sizeof(buf), format, list);
    if (status == STATUS_SUCCESS)
    {
        len = strlen(buf);
    }
    else
    {
        len = 2;
        buf[0] = 'O';
        buf[1] = '\n';
    }
    if (len)
    {
        WRITE_PORT_BUFFER_UCHAR(RHEL_DEBUG_PORT, (PUCHAR)buf, (ULONG)len);
        WRITE_PORT_UCHAR(RHEL_DEBUG_PORT, '\r');
    }
    va_end(list);
}
#endif

void DebugPrintFuncKdPrint(const char *format, ...)
{
    va_list list;
    va_start(list, format);
    vDbgPrintEx(DPFLTR_DEFAULT_ID, 9 | DPFLTR_MASK, format, list);
    va_end(list);
}

#pragma code_seg(pop) // End Non-Paged Code
