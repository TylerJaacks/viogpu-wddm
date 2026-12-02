/*
 * viogpuxp: XPDM (VideoPort) miniport for the virtio GPU on Windows 7.
 *
 * Windows 7 has no WDDM display-only model (that arrived with WDDM 1.2 in
 * Windows 8), so this is the classic XPDM split: this VideoPort miniport owns
 * the device, and viogpuxpdd.dll, a GDI display driver, draws. This file
 * holds the VideoPort entry points; everything that talks virtio is in
 * vgpu_hw.c, behind vgpu_hw.h.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <dderror.h>
#include <devioctl.h>
#include <miniport.h>
#include <ntddvdeo.h>
#include <video.h>

#include "vgpu_hw.h"
#include "viogpuxp_shared.h"

#define VIOGPUXP_MAX_MODES 32
#define VIOGPUXP_NO_MODE   ((ULONG)-1)

typedef struct _VIOGPUXP_MODE
{
    ULONG Width;
    ULONG Height;
} VIOGPUXP_MODE;

typedef struct _HW_DEVICE_EXTENSION
{
    VGPU_HW *Hw;
    BOOLEAN Started;
    ULONG NumModes;
    VIOGPUXP_MODE Modes[VIOGPUXP_MAX_MODES];
    ULONG CurrentMode;
} HW_DEVICE_EXTENSION, *PHW_DEVICE_EXTENSION;

/* Offered in addition to the host's preferred size, when they fit in the
 * framebuffer. */
static const VIOGPUXP_MODE StandardModes[] = {
    {640, 480},   {800, 600},   {1024, 768},  {1152, 864},  {1280, 720},  {1280, 768},
    {1280, 800},  {1280, 960},  {1280, 1024}, {1360, 768},  {1366, 768},  {1400, 1050},
    {1440, 900},  {1600, 900},  {1600, 1200}, {1680, 1050}, {1920, 1080}, {1920, 1200},
    {2048, 1152}, {2560, 1440}, {2560, 1600}, {3840, 2160},
};

ULONG DriverEntry(PVOID Context1, PVOID Context2);

static VP_STATUS HwVidFindAdapter(PVOID HwDeviceExtension,
                                  PVOID HwContext,
                                  PWSTR ArgumentString,
                                  PVIDEO_PORT_CONFIG_INFO ConfigInfo,
                                  PUCHAR Again);
static BOOLEAN HwVidInitialize(PVOID HwDeviceExtension);
static BOOLEAN HwVidInterrupt(PVOID HwDeviceExtension);
static BOOLEAN HwVidStartIO(PVOID HwDeviceExtension, PVIDEO_REQUEST_PACKET RequestPacket);
static VP_STATUS HwVidGetPowerState(PVOID HwDeviceExtension, ULONG HwId, PVIDEO_POWER_MANAGEMENT VideoPowerControl);
static VP_STATUS HwVidSetPowerState(PVOID HwDeviceExtension, ULONG HwId, PVIDEO_POWER_MANAGEMENT VideoPowerControl);
static VP_STATUS HwVidGetVideoChildDescriptor(PVOID HwDeviceExtension,
                                              PVIDEO_CHILD_ENUM_INFO ChildEnumInfo,
                                              PVIDEO_CHILD_TYPE VideoChildType,
                                              PUCHAR pChildDescriptor,
                                              PULONG UId,
                                              PULONG pUnused);

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#endif

ULONG DriverEntry(PVOID Context1, PVOID Context2)
{
    VIDEO_HW_INITIALIZATION_DATA init;

    VideoPortZeroMemory(&init, sizeof(init));
    init.HwInitDataSize = sizeof(init);
    init.HwFindAdapter = HwVidFindAdapter;
    init.HwInitialize = HwVidInitialize;
    init.HwInterrupt = HwVidInterrupt;
    init.HwStartIO = HwVidStartIO;
    init.HwGetPowerState = HwVidGetPowerState;
    init.HwSetPowerState = HwVidSetPowerState;
    /* VideoPort treats a miniport as PnP only if all three of
     * HwGetPowerState, HwSetPowerState and HwGetVideoChildDescriptor are
     * set. Without the last one it runs legacy detection from DriverEntry,
     * HwFindAdapter fails there, and the device reports Code 37. */
    init.HwGetVideoChildDescriptor = HwVidGetVideoChildDescriptor;
    init.HwDeviceExtensionSize = sizeof(HW_DEVICE_EXTENSION);
    init.AdapterInterfaceType = PCIBus;

    return VideoPortInitialize(Context1, Context2, &init, NULL);
}

static VP_STATUS HwVidFindAdapter(PVOID HwDeviceExtension,
                                  PVOID HwContext,
                                  PWSTR ArgumentString,
                                  PVIDEO_PORT_CONFIG_INFO ConfigInfo,
                                  PUCHAR Again)
{
    PHW_DEVICE_EXTENSION ext = (PHW_DEVICE_EXTENSION)HwDeviceExtension;
    VIDEO_ACCESS_RANGE ranges[VGPU_MAX_RANGES];
    VGPU_HW_INIT hwInit;
    USHORT vendorId = 0x1AF4;
    USHORT deviceId = 0x1050;
    ULONG slot = 0;
    ULONG i, n;
    VP_STATUS status;

    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(ArgumentString);

    *Again = FALSE;
    if (ConfigInfo->Length < sizeof(VIDEO_PORT_CONFIG_INFO))
    {
        return ERROR_INVALID_PARAMETER;
    }

    /* For a PnP device this returns the resources the PnP manager assigned. */
    VideoPortZeroMemory(ranges, sizeof(ranges));
    status = VideoPortGetAccessRanges(ext, 0, NULL, VGPU_MAX_RANGES, ranges, &vendorId, &deviceId, &slot);
    if (status != NO_ERROR)
    {
        VideoDebugPrint((0, "viogpuxp: VideoPortGetAccessRanges failed: %d\n", status));
        return status;
    }

    VideoPortZeroMemory(&hwInit, sizeof(hwInit));
    n = VideoPortGetBusData(ext, PCIConfiguration, 0, hwInit.PciConfig, 0, sizeof(hwInit.PciConfig));
    if (n < 64)
    {
        VideoDebugPrint((0, "viogpuxp: could not read PCI config space (%u bytes)\n", n));
        return ERROR_DEV_NOT_EXIST;
    }

    for (i = 0; i < VGPU_MAX_RANGES; i++)
    {
        if (ranges[i].RangeLength == 0)
        {
            continue;
        }
        hwInit.Ranges[hwInit.NumRanges].Start = (unsigned long long)ranges[i].RangeStart.QuadPart;
        hwInit.Ranges[hwInit.NumRanges].Length = ranges[i].RangeLength;
        hwInit.Ranges[hwInit.NumRanges].InIoSpace = (ranges[i].RangeInIoSpace & 1) != 0;
        hwInit.NumRanges++;
    }

    if (VgpuHwCreate(&hwInit, &ext->Hw) < 0)
    {
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    /* No VGA emulation, no VDM access. */
    ConfigInfo->NumEmulatorAccessEntries = 0;
    ConfigInfo->EmulatorAccessEntries = NULL;
    ConfigInfo->EmulatorAccessEntriesContext = 0;
    ConfigInfo->VdmPhysicalVideoMemoryAddress.QuadPart = 0;
    ConfigInfo->VdmPhysicalVideoMemoryLength = 0;
    ConfigInfo->HardwareStateSize = 0;

    ext->CurrentMode = VIOGPUXP_NO_MODE;
    return NO_ERROR;
}

static void AddMode(PHW_DEVICE_EXTENSION ext, ULONG Width, ULONG Height, ULONG FbSize)
{
    ULONG i;

    if (ext->NumModes >= VIOGPUXP_MAX_MODES || (ULONGLONG)Width * Height * 4 > FbSize)
    {
        return;
    }
    for (i = 0; i < ext->NumModes; i++)
    {
        if (ext->Modes[i].Width == Width && ext->Modes[i].Height == Height)
        {
            return;
        }
    }
    ext->Modes[ext->NumModes].Width = Width;
    ext->Modes[ext->NumModes].Height = Height;
    ext->NumModes++;
}

/* Mode 0 is the host's preferred size; the display driver falls back to it
 * when the requested mode is not in the list. */
static void BuildModeList(PHW_DEVICE_EXTENSION ext)
{
    unsigned long prefW, prefH, fbSize;
    ULONG i;

    VgpuHwGetPreferredSize(ext->Hw, &prefW, &prefH);
    fbSize = VgpuHwGetFramebufferSize(ext->Hw);

    ext->NumModes = 0;
    AddMode(ext, prefW, prefH, fbSize);
    if (ext->NumModes == 0)
    {
        AddMode(ext, 1024, 768, fbSize);
    }
    for (i = 0; i < sizeof(StandardModes) / sizeof(StandardModes[0]); i++)
    {
        AddMode(ext, StandardModes[i].Width, StandardModes[i].Height, fbSize);
    }
}

static BOOLEAN HwVidInitialize(PVOID HwDeviceExtension)
{
    PHW_DEVICE_EXTENSION ext = (PHW_DEVICE_EXTENSION)HwDeviceExtension;
    long status;

    status = VgpuHwStart(ext->Hw);
    if (status < 0)
    {
        VideoDebugPrint((0, "viogpuxp: device start failed: %x\n", status));
        return FALSE;
    }
    BuildModeList(ext);
    ext->Started = TRUE;
    return TRUE;
}

static BOOLEAN HwVidInterrupt(PVOID HwDeviceExtension)
{
    PHW_DEVICE_EXTENSION ext = (PHW_DEVICE_EXTENSION)HwDeviceExtension;
    return VgpuHwInterrupt(ext->Hw) ? TRUE : FALSE;
}

static void FillModeInfo(PHW_DEVICE_EXTENSION ext, ULONG Index, PVIDEO_MODE_INFORMATION Info)
{
    const VIOGPUXP_MODE *m = &ext->Modes[Index];

    VideoPortZeroMemory(Info, sizeof(*Info));
    Info->Length = sizeof(*Info);
    Info->ModeIndex = Index;
    Info->VisScreenWidth = m->Width;
    Info->VisScreenHeight = m->Height;
    Info->ScreenStride = m->Width * 4;
    Info->NumberOfPlanes = 1;
    Info->BitsPerPlane = VIOGPUXP_BPP;
    Info->Frequency = 60;
    /* 96 DPI */
    Info->XMillimeter = m->Width * 254 / 960;
    Info->YMillimeter = m->Height * 254 / 960;
    Info->NumberRedBits = 8;
    Info->NumberGreenBits = 8;
    Info->NumberBlueBits = 8;
    Info->RedMask = VIOGPUXP_RED_MASK;
    Info->GreenMask = VIOGPUXP_GREEN_MASK;
    Info->BlueMask = VIOGPUXP_BLUE_MASK;
    Info->AttributeFlags = VIDEO_MODE_COLOR | VIDEO_MODE_GRAPHICS;
    Info->VideoMemoryBitmapWidth = m->Width;
    Info->VideoMemoryBitmapHeight = m->Height;
}

static BOOLEAN HwVidStartIO(PVOID HwDeviceExtension, PVIDEO_REQUEST_PACKET Rp)
{
    PHW_DEVICE_EXTENSION ext = (PHW_DEVICE_EXTENSION)HwDeviceExtension;
    VP_STATUS status = ERROR_INVALID_FUNCTION;
    ULONG info = 0;

    if (!ext->Started)
    {
        Rp->StatusBlock->Status = ERROR_DEV_NOT_EXIST;
        Rp->StatusBlock->Information = 0;
        return TRUE;
    }

    switch (Rp->IoControlCode)
    {
        case IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES:
            {
                PVIDEO_NUM_MODES out = (PVIDEO_NUM_MODES)Rp->OutputBuffer;
                if (Rp->OutputBufferLength < sizeof(VIDEO_NUM_MODES))
                {
                    status = ERROR_INSUFFICIENT_BUFFER;
                    break;
                }
                out->NumModes = ext->NumModes;
                out->ModeInformationLength = sizeof(VIDEO_MODE_INFORMATION);
                info = sizeof(VIDEO_NUM_MODES);
                status = NO_ERROR;
            }
            break;

        case IOCTL_VIDEO_QUERY_AVAIL_MODES:
            {
                PVIDEO_MODE_INFORMATION out = (PVIDEO_MODE_INFORMATION)Rp->OutputBuffer;
                ULONG need = ext->NumModes * sizeof(VIDEO_MODE_INFORMATION);
                ULONG i;
                if (Rp->OutputBufferLength < need)
                {
                    status = ERROR_INSUFFICIENT_BUFFER;
                    break;
                }
                for (i = 0; i < ext->NumModes; i++)
                {
                    FillModeInfo(ext, i, &out[i]);
                }
                info = need;
                status = NO_ERROR;
            }
            break;

        case IOCTL_VIDEO_QUERY_CURRENT_MODE:
            if (Rp->OutputBufferLength < sizeof(VIDEO_MODE_INFORMATION))
            {
                status = ERROR_INSUFFICIENT_BUFFER;
                break;
            }
            if (ext->CurrentMode == VIOGPUXP_NO_MODE)
            {
                status = ERROR_INVALID_PARAMETER;
                break;
            }
            FillModeInfo(ext, ext->CurrentMode, (PVIDEO_MODE_INFORMATION)Rp->OutputBuffer);
            info = sizeof(VIDEO_MODE_INFORMATION);
            status = NO_ERROR;
            break;

        case IOCTL_VIDEO_SET_CURRENT_MODE:
            {
                ULONG mode;
                int noClear;
                if (Rp->InputBufferLength < sizeof(VIDEO_MODE))
                {
                    status = ERROR_INSUFFICIENT_BUFFER;
                    break;
                }
                mode = ((PVIDEO_MODE)Rp->InputBuffer)->RequestedMode;
                noClear = (mode & VIDEO_MODE_NO_ZERO_MEMORY) != 0;
                mode &= ~(VIDEO_MODE_NO_ZERO_MEMORY | VIDEO_MODE_MAP_MEM_LINEAR);
                if (mode >= ext->NumModes)
                {
                    status = ERROR_INVALID_PARAMETER;
                    break;
                }
                if (VgpuHwSetMode(ext->Hw, ext->Modes[mode].Width, ext->Modes[mode].Height, noClear) < 0)
                {
                    status = ERROR_INVALID_PARAMETER;
                    break;
                }
                ext->CurrentMode = mode;
                status = NO_ERROR;
            }
            break;

        case IOCTL_VIDEO_MAP_VIDEO_MEMORY:
            {
                /* The display driver runs in kernel mode and uses the
                 * framebuffer's system-space address directly. */
                PVIDEO_MEMORY_INFORMATION out = (PVIDEO_MEMORY_INFORMATION)Rp->OutputBuffer;
                if (Rp->OutputBufferLength < sizeof(VIDEO_MEMORY_INFORMATION) ||
                    Rp->InputBufferLength < sizeof(VIDEO_MEMORY))
                {
                    status = ERROR_INSUFFICIENT_BUFFER;
                    break;
                }
                out->VideoRamBase = VgpuHwGetFramebuffer(ext->Hw);
                out->VideoRamLength = VgpuHwGetFramebufferSize(ext->Hw);
                out->FrameBufferBase = out->VideoRamBase;
                out->FrameBufferLength = out->VideoRamLength;
                info = sizeof(VIDEO_MEMORY_INFORMATION);
                status = NO_ERROR;
            }
            break;

        case IOCTL_VIDEO_UNMAP_VIDEO_MEMORY:
            status = NO_ERROR;
            break;

        case IOCTL_VIDEO_RESET_DEVICE:
            /* The framebuffer stays allocated; the next mode set brings the
             * same contents back. */
            VgpuHwDisableScanout(ext->Hw);
            status = NO_ERROR;
            break;

        case VIOGPUXP_IOCTL_GET_SHARED_INFO:
            {
                PVIOGPUXP_SHARED_INFO out = (PVIOGPUXP_SHARED_INFO)Rp->OutputBuffer;
                if (Rp->OutputBufferLength < sizeof(VIOGPUXP_SHARED_INFO))
                {
                    status = ERROR_INSUFFICIENT_BUFFER;
                    break;
                }
                out->Version = VIOGPUXP_SHARED_VERSION;
                out->Reserved = 0;
                out->Dirty = (PVIOGPUXP_DIRTY)VgpuHwGetDirtyBlock(ext->Hw);
                info = sizeof(VIOGPUXP_SHARED_INFO);
                status = NO_ERROR;
            }
            break;

        default:
            break;
    }

    Rp->StatusBlock->Status = status;
    Rp->StatusBlock->Information = info;
    return TRUE;
}

static VP_STATUS HwVidGetPowerState(PVOID HwDeviceExtension, ULONG HwId, PVIDEO_POWER_MANAGEMENT VideoPowerControl)
{
    UNREFERENCED_PARAMETER(HwDeviceExtension);

    if (HwId != DISPLAY_ADAPTER_HW_ID)
    {
        return ERROR_DEVICE_REINITIALIZATION_NEEDED;
    }
    switch (VideoPowerControl->PowerState)
    {
        case VideoPowerOn:
        case VideoPowerStandBy:
        case VideoPowerSuspend:
        case VideoPowerOff:
        case VideoPowerHibernate:
        case VideoPowerShutdown:
            return NO_ERROR;
        default:
            return ERROR_DEVICE_REINITIALIZATION_NEEDED;
    }
}

static VP_STATUS HwVidSetPowerState(PVOID HwDeviceExtension, ULONG HwId, PVIDEO_POWER_MANAGEMENT VideoPowerControl)
{
    PHW_DEVICE_EXTENSION ext = (PHW_DEVICE_EXTENSION)HwDeviceExtension;

    if (HwId != DISPLAY_ADAPTER_HW_ID || !ext->Started)
    {
        return NO_ERROR;
    }
    switch (VideoPowerControl->PowerState)
    {
        case VideoPowerOn:
            if (VgpuHwPowerUp(ext->Hw) < 0)
            {
                VideoDebugPrint((0, "viogpuxp: device did not come back from a power transition\n"));
            }
            break;
        case VideoPowerOff:
        case VideoPowerHibernate:
        case VideoPowerShutdown:
            VgpuHwPowerDown(ext->Hw);
            break;
        default:
            /* Standby/suspend are monitor states; the adapter stays in D0. */
            break;
    }
    return NO_ERROR;
}

/* The device has no child devices to report: virtio-gpu has no DDC channel,
 * so Windows uses a default monitor. Implementing this at all is what makes
 * VideoPort treat the miniport as PnP (see DriverEntry). */
static VP_STATUS HwVidGetVideoChildDescriptor(PVOID HwDeviceExtension,
                                              PVIDEO_CHILD_ENUM_INFO ChildEnumInfo,
                                              PVIDEO_CHILD_TYPE VideoChildType,
                                              PUCHAR pChildDescriptor,
                                              PULONG UId,
                                              PULONG pUnused)
{
    UNREFERENCED_PARAMETER(HwDeviceExtension);
    UNREFERENCED_PARAMETER(ChildEnumInfo);
    UNREFERENCED_PARAMETER(VideoChildType);
    UNREFERENCED_PARAMETER(pChildDescriptor);
    UNREFERENCED_PARAMETER(UId);
    UNREFERENCED_PARAMETER(pUnused);
    return ERROR_NO_MORE_DEVICES;
}
