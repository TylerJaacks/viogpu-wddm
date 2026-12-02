/*
 * viogpuxpdd: driver, PDEV and surface lifecycle.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "driver.h"

static DRVFN gadrvfn[] = {
    {INDEX_DrvEnablePDEV, (PFN)DrvEnablePDEV},
    {INDEX_DrvCompletePDEV, (PFN)DrvCompletePDEV},
    {INDEX_DrvDisablePDEV, (PFN)DrvDisablePDEV},
    {INDEX_DrvEnableSurface, (PFN)DrvEnableSurface},
    {INDEX_DrvDisableSurface, (PFN)DrvDisableSurface},
    {INDEX_DrvAssertMode, (PFN)DrvAssertMode},
    {INDEX_DrvGetModes, (PFN)DrvGetModes},
    {INDEX_DrvDisableDriver, (PFN)DrvDisableDriver},
    {INDEX_DrvBitBlt, (PFN)DrvBitBlt},
    {INDEX_DrvCopyBits, (PFN)DrvCopyBits},
    {INDEX_DrvStretchBlt, (PFN)DrvStretchBlt},
    {INDEX_DrvStretchBltROP, (PFN)DrvStretchBltROP},
    {INDEX_DrvPlgBlt, (PFN)DrvPlgBlt},
    {INDEX_DrvTextOut, (PFN)DrvTextOut},
    {INDEX_DrvPaint, (PFN)DrvPaint},
    {INDEX_DrvStrokePath, (PFN)DrvStrokePath},
    {INDEX_DrvFillPath, (PFN)DrvFillPath},
    {INDEX_DrvStrokeAndFillPath, (PFN)DrvStrokeAndFillPath},
    {INDEX_DrvLineTo, (PFN)DrvLineTo},
    {INDEX_DrvAlphaBlend, (PFN)DrvAlphaBlend},
    {INDEX_DrvTransparentBlt, (PFN)DrvTransparentBlt},
    {INDEX_DrvGradientFill, (PFN)DrvGradientFill},
};

/* Default fonts and colour calibration, as in the WDK framebuffer sample. */
static const LOGFONTW SystemFont = {16, 7, 0, 0, 700, 0, 0, 0, ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                    DEFAULT_QUALITY, VARIABLE_PITCH | FF_DONTCARE, L"System"};
static const LOGFONTW HelveFont = {12, 9, 0, 0, 400, 0, 0, 0, ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_STROKE_PRECIS,
                                   PROOF_QUALITY, VARIABLE_PITCH | FF_DONTCARE, L"MS Sans Serif"};
static const LOGFONTW CourierFont = {12, 9, 0, 0, 400, 0, 0, 0, ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_STROKE_PRECIS,
                                     PROOF_QUALITY, FIXED_PITCH | FF_DONTCARE, L"Courier"};

BOOL APIENTRY DrvEnableDriver(ULONG iEngineVersion, ULONG cj, DRVENABLEDATA *pded)
{
    UNREFERENCED_PARAMETER(iEngineVersion);

    if (cj < sizeof(DRVENABLEDATA))
    {
        return FALSE;
    }
    pded->iDriverVersion = DDI_DRIVER_VERSION_NT5_01;
    pded->c = sizeof(gadrvfn) / sizeof(gadrvfn[0]);
    pded->pdrvfn = gadrvfn;
    return TRUE;
}

VOID APIENTRY DrvDisableDriver(VOID)
{
}

BOOL QueryModes(HANDLE hDriver, PVIDEO_MODE_INFORMATION *ppModes, ULONG *pcModes)
{
    VIDEO_NUM_MODES num;
    PVIDEO_MODE_INFORMATION modes;
    DWORD ret;
    ULONG size;

    *ppModes = NULL;
    *pcModes = 0;

    if (EngDeviceIoControl(hDriver, IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES, NULL, 0, &num, sizeof(num), &ret) != 0)
    {
        return FALSE;
    }
    if (num.NumModes == 0 || num.NumModes > 256 || num.ModeInformationLength != sizeof(VIDEO_MODE_INFORMATION))
    {
        return FALSE;
    }

    size = num.NumModes * sizeof(VIDEO_MODE_INFORMATION);
    modes = (PVIDEO_MODE_INFORMATION)EngAllocMem(FL_ZERO_MEMORY, size, VIOGPUXP_ALLOC_TAG);
    if (modes == NULL)
    {
        return FALSE;
    }
    if (EngDeviceIoControl(hDriver, IOCTL_VIDEO_QUERY_AVAIL_MODES, NULL, 0, modes, size, &ret) != 0)
    {
        EngFreeMem(modes);
        return FALSE;
    }

    *ppModes = modes;
    *pcModes = num.NumModes;
    return TRUE;
}

/* Picks the miniport mode matching the DEVMODE, or mode 0 (the host's
 * preferred size) when the DEVMODE names no size or one we do not offer:
 * a stale registry setting must not leave the machine without a display. */
static BOOL SelectMode(HANDLE hDriver, const DEVMODEW *pdm, VIDEO_MODE_INFORMATION *pMode)
{
    PVIDEO_MODE_INFORMATION modes;
    ULONG count, i, chosen = 0;

    if (!QueryModes(hDriver, &modes, &count))
    {
        return FALSE;
    }
    if (pdm && pdm->dmPelsWidth && pdm->dmPelsHeight)
    {
        for (i = 0; i < count; i++)
        {
            if (modes[i].VisScreenWidth == pdm->dmPelsWidth && modes[i].VisScreenHeight == pdm->dmPelsHeight &&
                (pdm->dmBitsPerPel == 0 || pdm->dmBitsPerPel == VIOGPUXP_BPP))
            {
                chosen = i;
                break;
            }
        }
    }
    *pMode = modes[chosen];
    EngFreeMem(modes);
    return TRUE;
}

DHPDEV APIENTRY DrvEnablePDEV(DEVMODEW *pdm,
                              LPWSTR pwszLogAddress,
                              ULONG cPat,
                              HSURF *phsurfPatterns,
                              ULONG cjCaps,
                              ULONG *pdevcaps,
                              ULONG cjDevInfo,
                              DEVINFO *pdi,
                              HDEV hdev,
                              LPWSTR pwszDeviceName,
                              HANDLE hDriver)
{
    PPDEV ppdev;
    VIDEO_MODE_INFORMATION mode;
    GDIINFO gdi;
    DEVINFO devinfo;

    UNREFERENCED_PARAMETER(pwszLogAddress);
    UNREFERENCED_PARAMETER(cPat);
    UNREFERENCED_PARAMETER(phsurfPatterns);
    UNREFERENCED_PARAMETER(hdev);
    UNREFERENCED_PARAMETER(pwszDeviceName);

    if (!SelectMode(hDriver, pdm, &mode))
    {
        return NULL;
    }

    ppdev = (PPDEV)EngAllocMem(FL_ZERO_MEMORY, sizeof(PDEV), VIOGPUXP_ALLOC_TAG);
    if (ppdev == NULL)
    {
        return NULL;
    }
    ppdev->hDriver = hDriver;
    ppdev->ulMode = mode.ModeIndex;
    ppdev->cxScreen = (LONG)mode.VisScreenWidth;
    ppdev->cyScreen = (LONG)mode.VisScreenHeight;
    ppdev->lDelta = (LONG)mode.ScreenStride;

    memset(&gdi, 0, sizeof(gdi));
    gdi.ulVersion = GDI_DRIVER_VERSION;
    gdi.ulTechnology = DT_RASDISPLAY;
    gdi.ulHorzSize = mode.XMillimeter;
    gdi.ulVertSize = mode.YMillimeter;
    gdi.ulHorzRes = mode.VisScreenWidth;
    gdi.ulVertRes = mode.VisScreenHeight;
    gdi.cBitsPixel = VIOGPUXP_BPP;
    gdi.cPlanes = 1;
    gdi.ulNumColors = (ULONG)-1;
    gdi.flRaster = 0;
    gdi.ulLogPixelsX = 96;
    gdi.ulLogPixelsY = 96;
    gdi.flTextCaps = TC_RA_ABLE;
    gdi.ulDACRed = 8;
    gdi.ulDACGreen = 8;
    gdi.ulDACBlue = 8;
    gdi.ulAspectX = 0x24;
    gdi.ulAspectY = 0x24;
    gdi.ulAspectXY = 0x33;
    gdi.xStyleStep = 1;
    gdi.yStyleStep = 1;
    gdi.denStyleStep = 3;
    gdi.ulNumPalReg = 0;
    gdi.ciDevice.Red.x = 6700;
    gdi.ciDevice.Red.y = 3300;
    gdi.ciDevice.Green.x = 2100;
    gdi.ciDevice.Green.y = 7100;
    gdi.ciDevice.Blue.x = 1400;
    gdi.ciDevice.Blue.y = 800;
    gdi.ciDevice.Cyan.x = 1750;
    gdi.ciDevice.Cyan.y = 3950;
    gdi.ciDevice.Magenta.x = 4050;
    gdi.ciDevice.Magenta.y = 2050;
    gdi.ciDevice.Yellow.x = 4400;
    gdi.ciDevice.Yellow.y = 5200;
    gdi.ciDevice.AlignmentWhite.x = 3127;
    gdi.ciDevice.AlignmentWhite.y = 3290;
    gdi.ciDevice.RedGamma = 20000;
    gdi.ciDevice.GreenGamma = 20000;
    gdi.ciDevice.BlueGamma = 20000;
    gdi.ulPrimaryOrder = PRIMARY_ORDER_CBA;
    gdi.ulHTPatternSize = HT_PATSIZE_4x4_M;
    gdi.ulHTOutputFormat = HT_FORMAT_32BPP;
    gdi.flHTFlags = HT_FLAG_ADDITIVE_PRIMS;
    gdi.ulVRefresh = mode.Frequency;
    gdi.ulBltAlignment = 0;
    gdi.ulPhysicalPixelCharacteristics = PPC_UNDEFINED;
    gdi.ulPhysicalPixelGamma = PPG_DEFAULT;
    memcpy(pdevcaps, &gdi, min(cjCaps, sizeof(gdi)));

    memset(&devinfo, 0, sizeof(devinfo));
    devinfo.flGraphicsCaps = GCAPS_OPAQUERECT;
    devinfo.lfDefaultFont = SystemFont;
    devinfo.lfAnsiVarFont = HelveFont;
    devinfo.lfAnsiFixFont = CourierFont;
    devinfo.cFonts = 0;
    devinfo.iDitherFormat = BMF_32BPP;
    devinfo.cxDither = 0;
    devinfo.cyDither = 0;
    devinfo.hpalDefault = EngCreatePalette(PAL_BITFIELDS,
                                           0,
                                           NULL,
                                           VIOGPUXP_RED_MASK,
                                           VIOGPUXP_GREEN_MASK,
                                           VIOGPUXP_BLUE_MASK);
    if (devinfo.hpalDefault == NULL)
    {
        EngFreeMem(ppdev);
        return NULL;
    }
    ppdev->hpalDefault = devinfo.hpalDefault;
    memcpy(pdi, &devinfo, min(cjDevInfo, sizeof(devinfo)));

    return (DHPDEV)ppdev;
}

VOID APIENTRY DrvCompletePDEV(DHPDEV dhpdev, HDEV hdev)
{
    ((PPDEV)dhpdev)->hdevEng = hdev;
}

VOID APIENTRY DrvDisablePDEV(DHPDEV dhpdev)
{
    PPDEV ppdev = (PPDEV)dhpdev;

    if (ppdev->hpalDefault)
    {
        EngDeletePalette(ppdev->hpalDefault);
    }
    EngFreeMem(ppdev);
}

static BOOL SetMode(PPDEV ppdev, BOOL bNoClear)
{
    VIDEO_MODE vm;
    DWORD ret;

    vm.RequestedMode = ppdev->ulMode | (bNoClear ? VIDEO_MODE_NO_ZERO_MEMORY : 0);
    return EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_SET_CURRENT_MODE, &vm, sizeof(vm), NULL, 0, &ret) == 0;
}

HSURF APIENTRY DrvEnableSurface(DHPDEV dhpdev)
{
    PPDEV ppdev = (PPDEV)dhpdev;
    VIDEO_MEMORY vmem;
    VIDEO_MEMORY_INFORMATION vmi;
    VIOGPUXP_SHARED_INFO shared;
    HBITMAP hbm;
    SIZEL sizl;
    DWORD ret;

    if (!SetMode(ppdev, FALSE))
    {
        return NULL;
    }

    vmem.RequestedVirtualAddress = NULL;
    if (EngDeviceIoControl(ppdev->hDriver,
                           IOCTL_VIDEO_MAP_VIDEO_MEMORY,
                           &vmem,
                           sizeof(vmem),
                           &vmi,
                           sizeof(vmi),
                           &ret) != 0)
    {
        return NULL;
    }
    if (vmi.FrameBufferBase == NULL || (ULONGLONG)ppdev->lDelta * ppdev->cyScreen > vmi.FrameBufferLength)
    {
        return NULL;
    }
    ppdev->pvScreen = vmi.FrameBufferBase;

    if (EngDeviceIoControl(ppdev->hDriver,
                           VIOGPUXP_IOCTL_GET_SHARED_INFO,
                           NULL,
                           0,
                           &shared,
                           sizeof(shared),
                           &ret) != 0 ||
        shared.Version != VIOGPUXP_SHARED_VERSION || shared.Dirty == NULL)
    {
        return NULL;
    }
    ppdev->pDirty = shared.Dirty;

    sizl.cx = ppdev->cxScreen;
    sizl.cy = ppdev->cyScreen;
    hbm = EngCreateBitmap(sizl, ppdev->lDelta, BMF_32BPP, BMF_TOPDOWN, ppdev->pvScreen);
    if (hbm == NULL)
    {
        return NULL;
    }
    if (!EngAssociateSurface((HSURF)hbm, ppdev->hdevEng, VIOGPUXP_HOOKS))
    {
        EngDeleteSurface((HSURF)hbm);
        return NULL;
    }
    ppdev->hsurfEng = (HSURF)hbm;
    return ppdev->hsurfEng;
}

VOID APIENTRY DrvDisableSurface(DHPDEV dhpdev)
{
    PPDEV ppdev = (PPDEV)dhpdev;

    if (ppdev->hsurfEng)
    {
        EngDeleteSurface(ppdev->hsurfEng);
        ppdev->hsurfEng = NULL;
    }
}

BOOL APIENTRY DrvAssertMode(DHPDEV dhpdev, BOOL bEnable)
{
    PPDEV ppdev = (PPDEV)dhpdev;
    DWORD ret;

    if (bEnable)
    {
        /* The framebuffer kept its contents and address, so restoring the
         * mode is enough; the miniport presents the whole screen again. */
        return SetMode(ppdev, TRUE);
    }
    EngDeviceIoControl(ppdev->hDriver, IOCTL_VIDEO_RESET_DEVICE, NULL, 0, NULL, 0, &ret);
    return TRUE;
}

ULONG APIENTRY DrvGetModes(HANDLE hDriver, ULONG cjSize, DEVMODEW *pdm)
{
    PVIDEO_MODE_INFORMATION modes;
    ULONG count, i, n;

    if (!QueryModes(hDriver, &modes, &count))
    {
        return 0;
    }
    if (pdm == NULL)
    {
        EngFreeMem(modes);
        return count * sizeof(DEVMODEW);
    }

    n = min(count, cjSize / sizeof(DEVMODEW));
    for (i = 0; i < n; i++)
    {
        memset(&pdm[i], 0, sizeof(DEVMODEW));
        memcpy(pdm[i].dmDeviceName, L"viogpuxp", sizeof(L"viogpuxp"));
        pdm[i].dmSpecVersion = DM_SPECVERSION;
        pdm[i].dmDriverVersion = DM_SPECVERSION;
        pdm[i].dmSize = sizeof(DEVMODEW);
        pdm[i].dmBitsPerPel = VIOGPUXP_BPP;
        pdm[i].dmPelsWidth = modes[i].VisScreenWidth;
        pdm[i].dmPelsHeight = modes[i].VisScreenHeight;
        pdm[i].dmDisplayFrequency = modes[i].Frequency;
        pdm[i].dmDisplayFlags = 0;
        pdm[i].dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_DISPLAYFLAGS;
    }
    EngFreeMem(modes);
    return n * sizeof(DEVMODEW);
}
