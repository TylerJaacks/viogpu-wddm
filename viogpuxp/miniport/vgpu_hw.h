/*
 * Interface between the VideoPort half of the miniport (miniport.c, built
 * against miniport.h/video.h) and the virtio-gpu half (vgpu_hw.c, built
 * against ntddk.h and VirtioLib). The two header sets cannot share a
 * translation unit, so this header uses only plain C types.
 */

#pragma once

#define VGPU_MAX_RANGES 16

typedef struct _VGPU_RANGE
{
    unsigned long long Start;
    unsigned long Length;
    int InIoSpace;
} VGPU_RANGE;

typedef struct _VGPU_HW_INIT
{
    unsigned char PciConfig[256]; /* the device's PCI configuration space */
    unsigned long NumRanges;
    VGPU_RANGE Ranges[VGPU_MAX_RANGES]; /* the resources PnP assigned */
} VGPU_HW_INIT;

typedef struct _VGPU_HW VGPU_HW;

/* Status codes are NTSTATUS values; >= 0 is success. */

/* PASSIVE_LEVEL. Allocates the state; touches no hardware. */
long VgpuHwCreate(const VGPU_HW_INIT *Init, VGPU_HW **Hw);

/* PASSIVE_LEVEL. Brings the device up: virtio negotiation, the control queue,
 * display info, the framebuffer and its backing list, and the flush timer. */
long VgpuHwStart(VGPU_HW *Hw);

/* PASSIVE_LEVEL. Stops the timer, resets the device and frees everything
 * VgpuHwStart allocated. Safe to call on a device that never started. */
void VgpuHwStop(VGPU_HW *Hw);

/* PASSIVE_LEVEL. Frees the state. */
void VgpuHwDestroy(VGPU_HW *Hw);

/* DIRQL. Acknowledges the device interrupt; returns nonzero if it was ours. */
unsigned char VgpuHwInterrupt(VGPU_HW *Hw);

/* The host's preferred size for scanout 0 (from GET_DISPLAY_INFO). */
void VgpuHwGetPreferredSize(VGPU_HW *Hw, unsigned long *Width, unsigned long *Height);

/* Bytes of framebuffer memory: a mode fits if Width * Height * 4 <= this. */
unsigned long VgpuHwGetFramebufferSize(VGPU_HW *Hw);

/* PASSIVE_LEVEL. (Re)creates the scanout resource at Width x Height, 32bpp,
 * backed by the framebuffer, and starts presenting it. Unless NoClear is set
 * the visible part of the framebuffer is zeroed first. */
long VgpuHwSetMode(VGPU_HW *Hw, unsigned long Width, unsigned long Height, int NoClear);

/* PASSIVE_LEVEL. Stops presenting (detaches scanout 0). The framebuffer and
 * its contents are kept, so a later VgpuHwSetMode can restore the screen. */
void VgpuHwDisableScanout(VGPU_HW *Hw);

/* PASSIVE_LEVEL. The adapter is leaving D0: stop presenting and drain the
 * queue. Nothing is freed. */
void VgpuHwPowerDown(VGPU_HW *Hw);

/* PASSIVE_LEVEL. The adapter is back in D0 after VgpuHwPowerDown: reset and
 * renegotiate the device (the host may have reset it) and restore the mode
 * that was set, keeping the framebuffer contents and address. */
long VgpuHwPowerUp(VGPU_HW *Hw);

/* Kernel virtual addresses valid from VgpuHwStart until VgpuHwStop. */
void *VgpuHwGetFramebuffer(VGPU_HW *Hw);
void *VgpuHwGetDirtyBlock(VGPU_HW *Hw);
