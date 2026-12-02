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

#pragma once
#include "helper.h"

extern "C" DRIVER_INITIALIZE DriverEntry;

VOID VioGpu7Unload(VOID);

NTSTATUS
VioGpu7AddDevice(_In_ DEVICE_OBJECT *pPhysicalDeviceObject, _Outptr_ PVOID *ppDeviceContext);

NTSTATUS
VioGpu7RemoveDevice(_In_ VOID *pDeviceContext);

NTSTATUS
VioGpu7StartDevice(_In_ VOID *pDeviceContext,
                     _In_ DXGK_START_INFO *pDxgkStartInfo,
                     _In_ DXGKRNL_INTERFACE *pDxgkInterface,
                     _Out_ ULONG *pNumberOfViews,
                     _Out_ ULONG *pNumberOfChildren);

NTSTATUS
VioGpu7StopDevice(_In_ VOID *pDeviceContext);

VOID VioGpu7ResetDevice(_In_ VOID *pDeviceContext);

NTSTATUS
VioGpu7DispatchIoRequest(_In_ VOID *pDeviceContext,
                           _In_ ULONG VidPnSourceId,
                           _In_ VIDEO_REQUEST_PACKET *pVideoRequestPacket);

NTSTATUS
VioGpu7SetPowerState(_In_ VOID *pDeviceContext,
                       _In_ ULONG HardwareUid,
                       _In_ DEVICE_POWER_STATE DevicePowerState,
                       _In_ POWER_ACTION ActionType);

NTSTATUS
VioGpu7QueryChildRelations(_In_ VOID *pDeviceContext,
                             _Out_writes_bytes_(ChildRelationsSize) DXGK_CHILD_DESCRIPTOR *pChildRelations,
                             _In_ ULONG ChildRelationsSize);

NTSTATUS
VioGpu7QueryChildStatus(_In_ VOID *pDeviceContext,
                          _Inout_ DXGK_CHILD_STATUS *pChildStatus,
                          _In_ BOOLEAN NonDestructiveOnly);

NTSTATUS
VioGpu7QueryDeviceDescriptor(_In_ VOID *pDeviceContext,
                               _In_ ULONG ChildUid,
                               _Inout_ DXGK_DEVICE_DESCRIPTOR *pDeviceDescriptor);

BOOLEAN
VioGpu7InterruptRoutine(_In_ VOID *pDeviceContext, _In_ ULONG MessageNumber);

VOID VioGpu7DpcRoutine(_In_ VOID *pDeviceContext);

NTSTATUS
APIENTRY
VioGpu7QueryAdapterInfo(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo);

NTSTATUS
APIENTRY
VioGpu7SetPointerPosition(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_SETPOINTERPOSITION *pSetPointerPosition);

NTSTATUS
APIENTRY
VioGpu7SetPointerShape(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_SETPOINTERSHAPE *pSetPointerShape);

NTSTATUS
APIENTRY
VioGpu7Escape(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_ESCAPE *pEscape);

NTSTATUS
VioGpu7QueryInterface(_In_ CONST PVOID pDeviceContext, _In_ CONST PQUERY_INTERFACE pQueryInterface);


NTSTATUS
APIENTRY
VioGpu7IsSupportedVidPn(_In_ CONST HANDLE hAdapter, _Inout_ DXGKARG_ISSUPPORTEDVIDPN *pIsSupportedVidPn);

NTSTATUS
APIENTRY
VioGpu7RecommendFunctionalVidPn(_In_ CONST HANDLE hAdapter,
                                  _In_ CONST DXGKARG_RECOMMENDFUNCTIONALVIDPN *CONST pRecommendFunctionalVidPn);

NTSTATUS
APIENTRY
VioGpu7RecommendVidPnTopology(_In_ CONST HANDLE hAdapter,
                                _In_ CONST DXGKARG_RECOMMENDVIDPNTOPOLOGY *CONST pRecommendVidPnTopology);

NTSTATUS
APIENTRY
VioGpu7RecommendMonitorModes(_In_ CONST HANDLE hAdapter,
                               _In_ CONST DXGKARG_RECOMMENDMONITORMODES *CONST pRecommendMonitorModes);

NTSTATUS
APIENTRY
VioGpu7EnumVidPnCofuncModality(_In_ CONST HANDLE hAdapter,
                                 _In_ CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY *CONST pEnumCofuncModality);

NTSTATUS
APIENTRY
VioGpu7SetVidPnSourceVisibility(_In_ CONST HANDLE hAdapter,
                                  _In_ CONST DXGKARG_SETVIDPNSOURCEVISIBILITY *pSetVidPnSourceVisibility);

NTSTATUS
APIENTRY
VioGpu7CommitVidPn(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_COMMITVIDPN *CONST pCommitVidPn);

NTSTATUS
APIENTRY
VioGpu7UpdateActiveVidPnPresentPath(_In_ CONST HANDLE hAdapter,
                                      _In_ CONST DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *CONST pUpdateActiveVidPnPresentPath);

/* viogpu7_ddi.cpp */
DXGKDDI_CREATEDEVICE V7DdiCreateDevice;
DXGKDDI_DESTROYDEVICE V7DdiDestroyDevice;
DXGKDDI_CREATECONTEXT V7DdiCreateContext;
DXGKDDI_DESTROYCONTEXT V7DdiDestroyContext;
DXGKDDI_CREATEALLOCATION V7DdiCreateAllocation;
DXGKDDI_DESTROYALLOCATION V7DdiDestroyAllocation;
DXGKDDI_DESCRIBEALLOCATION V7DdiDescribeAllocation;
DXGKDDI_GETSTANDARDALLOCATIONDRIVERDATA V7DdiGetStandardAllocationDriverData;
DXGKDDI_OPENALLOCATIONINFO V7DdiOpenAllocation;
DXGKDDI_CLOSEALLOCATION V7DdiCloseAllocation;
DXGKDDI_BUILDPAGINGBUFFER V7DdiBuildPagingBuffer;
DXGKDDI_PRESENT V7DdiPresent;
DXGKDDI_RENDER V7DdiRender;
DXGKDDI_PATCH V7DdiPatch;
DXGKDDI_SUBMITCOMMAND V7DdiSubmitCommand;
DXGKDDI_PREEMPTCOMMAND V7DdiPreemptCommand;
DXGKDDI_QUERYCURRENTFENCE V7DdiQueryCurrentFence;
DXGKDDI_RESETFROMTIMEOUT V7DdiResetFromTimeout;
DXGKDDI_RESTARTFROMTIMEOUT V7DdiRestartFromTimeout;
DXGKDDI_COLLECTDBGINFO V7DdiCollectDbgInfo;
DXGKDDI_SETVIDPNSOURCEADDRESS V7DdiSetVidPnSourceAddress;
DXGKDDI_CONTROLINTERRUPT V7DdiControlInterrupt;
DXGKDDI_GETSCANLINE V7DdiGetScanLine;
DXGKDDI_SETPALETTE V7DdiSetPalette;
DXGKDDI_ACQUIRESWIZZLINGRANGE V7DdiAcquireSwizzlingRange;
DXGKDDI_RELEASESWIZZLINGRANGE V7DdiReleaseSwizzlingRange;
DXGKDDI_STOPCAPTURE V7DdiStopCapture;
DXGKDDI_NOTIFY_ACPI_EVENT V7DdiNotifyAcpiEvent;
DXGKDDI_CONTROL_ETW_LOGGING V7DdiControlEtwLogging;
