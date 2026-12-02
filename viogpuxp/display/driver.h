/*
 * viogpuxpdd: GDI display driver for the viogpuxp miniport (Windows 7 XPDM).
 *
 * The primary surface is an engine-managed 32bpp DIB over the miniport's
 * framebuffer, so GDI does all the drawing. The driver hooks every drawing
 * call that can touch the screen only to record the bounding box of what
 * changed in the miniport's dirty block (see viogpuxp_shared.h).
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <stddef.h>
#include <stdarg.h>
#include <string.h>
#include <windef.h>
#include <wingdi.h>
#include <winddi.h>
#include <devioctl.h>
#include <ntddvdeo.h>
#include <intrin.h>

#include "viogpuxp_shared.h"

#define VIOGPUXP_ALLOC_TAG 'dxGV'

#define VIOGPUXP_HOOKS                                                                                       \
    (HOOK_BITBLT | HOOK_COPYBITS | HOOK_STRETCHBLT | HOOK_STRETCHBLTROP | HOOK_PLGBLT | HOOK_TEXTOUT |      \
     HOOK_PAINT | HOOK_STROKEPATH | HOOK_FILLPATH | HOOK_STROKEANDFILLPATH | HOOK_LINETO | HOOK_ALPHABLEND | \
     HOOK_TRANSPARENTBLT | HOOK_GRADIENTFILL)

typedef struct _PDEV
{
    HANDLE hDriver;      /* the miniport */
    HDEV hdevEng;        /* GDI's handle for this PDEV */
    HSURF hsurfEng;      /* the primary surface */
    HPALETTE hpalDefault;
    ULONG ulMode;        /* miniport mode index */
    LONG cxScreen;
    LONG cyScreen;
    LONG lDelta;
    PVOID pvScreen;      /* framebuffer, kernel VA from the miniport */
    PVIOGPUXP_DIRTY pDirty;
} PDEV, *PPDEV;

/* enable.c */
BOOL QueryModes(HANDLE hDriver, PVIDEO_MODE_INFORMATION *ppModes, ULONG *pcModes);

/* draw.c */
void MarkDirtyFull(PPDEV ppdev);
