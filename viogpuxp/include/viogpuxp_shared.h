/*
 * Contract between the viogpuxp miniport (viogpuxp.sys) and its GDI display
 * driver (viogpuxpdd.dll).
 *
 * Both halves run in kernel mode. The miniport owns the framebuffer and a
 * small "dirty block" in nonpaged system memory and hands their kernel
 * addresses to the display driver, which draws into the framebuffer and
 * records the bounding box of what it touched in the dirty block. A periodic
 * DPC in the miniport takes the box and pushes that region to the host
 * (TRANSFER_TO_HOST_2D + RESOURCE_FLUSH). The display driver never issues an
 * IOCTL per drawing call.
 *
 * Only the types shared by miniport.h and winddi.h environments are used here.
 */

#pragma once

/* FILE_DEVICE_VIDEO, function codes 0x800+ are reserved for vendors. */
#define VIOGPUXP_IOCTL_GET_SHARED_INFO CTL_CODE(FILE_DEVICE_VIDEO, 0x901, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define VIOGPUXP_SHARED_VERSION 1

/*
 * Sentinels for an empty box. The display driver lowers Left/Top with an
 * atomic min and raises Right/Bottom with an atomic max; the miniport takes
 * each field with an atomic exchange back to its sentinel. A field the
 * miniport finds still at its sentinel while another is set (an update raced
 * with the take) is widened to the screen edge, so a race can only flush too
 * much, never too little.
 */
#define VIOGPUXP_DIRTY_EMPTY_MIN ((LONG)0x7FFFFFFF)
#define VIOGPUXP_DIRTY_EMPTY_MAX ((LONG)(-0x7FFFFFFF - 1))

typedef struct _VIOGPUXP_DIRTY
{
    volatile LONG Left;   /* inclusive */
    volatile LONG Top;    /* inclusive */
    volatile LONG Right;  /* exclusive */
    volatile LONG Bottom; /* exclusive */
} VIOGPUXP_DIRTY, *PVIOGPUXP_DIRTY;

typedef struct _VIOGPUXP_SHARED_INFO
{
    ULONG Version;  /* VIOGPUXP_SHARED_VERSION */
    ULONG Reserved;
    PVIOGPUXP_DIRTY Dirty;
} VIOGPUXP_SHARED_INFO, *PVIOGPUXP_SHARED_INFO;

/* The only pixel format offered: 32bpp, bytes B,G,R,X in memory. */
#define VIOGPUXP_BPP        32
#define VIOGPUXP_RED_MASK   0x00FF0000
#define VIOGPUXP_GREEN_MASK 0x0000FF00
#define VIOGPUXP_BLUE_MASK  0x000000FF
