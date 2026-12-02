/*
 * viogpuxpdd: drawing hooks.
 *
 * Every hook lets GDI draw (the primary is an engine-managed DIB, so the
 * Eng* call does the work) and then widens the miniport's dirty box by the
 * bounds of the destination. Bounds are conservative: when they cannot be
 * known cheaply, the clip bounds or the whole screen are used.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "driver.h"

static __inline void AtomicMin(volatile LONG *p, LONG v)
{
    LONG old = *p;
    while (v < old)
    {
        LONG prev = _InterlockedCompareExchange((volatile long *)p, v, old);
        if (prev == old)
        {
            break;
        }
        old = prev;
    }
}

static __inline void AtomicMax(volatile LONG *p, LONG v)
{
    LONG old = *p;
    while (v > old)
    {
        LONG prev = _InterlockedCompareExchange((volatile long *)p, v, old);
        if (prev == old)
        {
            break;
        }
        old = prev;
    }
}

static void MarkDirty(PPDEV ppdev, LONG left, LONG top, LONG right, LONG bottom)
{
    PVIOGPUXP_DIRTY d = ppdev->pDirty;

    if (left < 0)
        left = 0;
    if (top < 0)
        top = 0;
    if (right > ppdev->cxScreen)
        right = ppdev->cxScreen;
    if (bottom > ppdev->cyScreen)
        bottom = ppdev->cyScreen;
    if (left >= right || top >= bottom)
    {
        return;
    }
    AtomicMin(&d->Left, left);
    AtomicMin(&d->Top, top);
    AtomicMax(&d->Right, right);
    AtomicMax(&d->Bottom, bottom);
}

void MarkDirtyFull(PPDEV ppdev)
{
    if (ppdev->pDirty)
    {
        MarkDirty(ppdev, 0, 0, ppdev->cxScreen, ppdev->cyScreen);
    }
}

/* The PDEV if pso is our primary surface, else NULL (a hook can be called
 * with a DIB destination when the screen is only the source). */
static PPDEV ScreenPdev(SURFOBJ *pso)
{
    PPDEV ppdev;

    if (pso == NULL)
    {
        return NULL;
    }
    ppdev = (PPDEV)pso->dhpdev;
    if (ppdev == NULL || ppdev->pDirty == NULL || pso->hsurf != ppdev->hsurfEng)
    {
        return NULL;
    }
    return ppdev;
}

static void Normalize(RECTL *r)
{
    LONG t;
    if (r->left > r->right)
    {
        t = r->left;
        r->left = r->right;
        r->right = t;
    }
    if (r->top > r->bottom)
    {
        t = r->top;
        r->top = r->bottom;
        r->bottom = t;
    }
}

/* Marks prcl (or the whole screen if NULL), intersected with the clip. */
static void MarkRect(SURFOBJ *pso, const RECTL *prcl, CLIPOBJ *pco)
{
    PPDEV ppdev = ScreenPdev(pso);
    RECTL r;

    if (ppdev == NULL)
    {
        return;
    }
    if (prcl)
    {
        r = *prcl;
        Normalize(&r);
    }
    else
    {
        r.left = 0;
        r.top = 0;
        r.right = ppdev->cxScreen;
        r.bottom = ppdev->cyScreen;
    }
    if (pco && pco->iDComplexity != DC_TRIVIAL)
    {
        if (r.left < pco->rclBounds.left)
            r.left = pco->rclBounds.left;
        if (r.top < pco->rclBounds.top)
            r.top = pco->rclBounds.top;
        if (r.right > pco->rclBounds.right)
            r.right = pco->rclBounds.right;
        if (r.bottom > pco->rclBounds.bottom)
            r.bottom = pco->rclBounds.bottom;
    }
    MarkDirty(ppdev, r.left, r.top, r.right, r.bottom);
}

static void UnionRect(RECTL *acc, const RECTL *r)
{
    RECTL n = *r;
    Normalize(&n);
    if (n.left >= n.right || n.top >= n.bottom)
    {
        return;
    }
    if (acc->left >= acc->right || acc->top >= acc->bottom)
    {
        *acc = n;
        return;
    }
    if (n.left < acc->left)
        acc->left = n.left;
    if (n.top < acc->top)
        acc->top = n.top;
    if (n.right > acc->right)
        acc->right = n.right;
    if (n.bottom > acc->bottom)
        acc->bottom = n.bottom;
}

/* FIX is 28.4 fixed point. Rounds outwards and adds pad pixels. */
static void FixBoundsToRect(LONG xl, LONG yt, LONG xr, LONG yb, LONG pad, RECTL *r)
{
    r->left = (xl >> 4) - pad;
    r->top = (yt >> 4) - pad;
    r->right = ((xr + 15) >> 4) + 1 + pad;
    r->bottom = ((yb + 15) >> 4) + 1 + pad;
}

/* Path bounds, or the whole screen for wide geometric strokes whose extent
 * depends on the pen transform. Either way the clip still applies. */
static void MarkPath(SURFOBJ *pso, PATHOBJ *ppo, CLIPOBJ *pco, LINEATTRS *pla)
{
    RECTFX fx;
    RECTL r;

    if (ScreenPdev(pso) == NULL)
    {
        return;
    }
    if (ppo == NULL || (pla && (pla->fl & LA_GEOMETRIC)))
    {
        MarkRect(pso, NULL, pco);
        return;
    }
    PATHOBJ_vGetBounds(ppo, &fx);
    FixBoundsToRect(fx.xLeft, fx.yTop, fx.xRight, fx.yBottom, 2, &r);
    MarkRect(pso, &r, pco);
}

BOOL APIENTRY DrvBitBlt(SURFOBJ *psoTrg,
                        SURFOBJ *psoSrc,
                        SURFOBJ *psoMask,
                        CLIPOBJ *pco,
                        XLATEOBJ *pxlo,
                        RECTL *prclTrg,
                        POINTL *pptlSrc,
                        POINTL *pptlMask,
                        BRUSHOBJ *pbo,
                        POINTL *pptlBrush,
                        ROP4 rop4)
{
    BOOL b = EngBitBlt(psoTrg, psoSrc, psoMask, pco, pxlo, prclTrg, pptlSrc, pptlMask, pbo, pptlBrush, rop4);
    MarkRect(psoTrg, prclTrg, pco);
    return b;
}

BOOL APIENTRY DrvCopyBits(SURFOBJ *psoDest,
                          SURFOBJ *psoSrc,
                          CLIPOBJ *pco,
                          XLATEOBJ *pxlo,
                          RECTL *prclDest,
                          POINTL *pptlSrc)
{
    BOOL b = EngCopyBits(psoDest, psoSrc, pco, pxlo, prclDest, pptlSrc);
    MarkRect(psoDest, prclDest, pco);
    return b;
}

BOOL APIENTRY DrvStretchBlt(SURFOBJ *psoDest,
                            SURFOBJ *psoSrc,
                            SURFOBJ *psoMask,
                            CLIPOBJ *pco,
                            XLATEOBJ *pxlo,
                            COLORADJUSTMENT *pca,
                            POINTL *pptlHTOrg,
                            RECTL *prclDest,
                            RECTL *prclSrc,
                            POINTL *pptlMask,
                            ULONG iMode)
{
    BOOL b =
        EngStretchBlt(psoDest, psoSrc, psoMask, pco, pxlo, pca, pptlHTOrg, prclDest, prclSrc, pptlMask, iMode);
    MarkRect(psoDest, prclDest, pco);
    return b;
}

BOOL APIENTRY DrvStretchBltROP(SURFOBJ *psoDest,
                               SURFOBJ *psoSrc,
                               SURFOBJ *psoMask,
                               CLIPOBJ *pco,
                               XLATEOBJ *pxlo,
                               COLORADJUSTMENT *pca,
                               POINTL *pptlHTOrg,
                               RECTL *prclDest,
                               RECTL *prclSrc,
                               POINTL *pptlMask,
                               ULONG iMode,
                               BRUSHOBJ *pbo,
                               DWORD rop4)
{
    BOOL b = EngStretchBltROP(psoDest,
                              psoSrc,
                              psoMask,
                              pco,
                              pxlo,
                              pca,
                              pptlHTOrg,
                              prclDest,
                              prclSrc,
                              pptlMask,
                              iMode,
                              pbo,
                              rop4);
    MarkRect(psoDest, prclDest, pco);
    return b;
}

BOOL APIENTRY DrvPlgBlt(SURFOBJ *psoTrg,
                        SURFOBJ *psoSrc,
                        SURFOBJ *psoMsk,
                        CLIPOBJ *pco,
                        XLATEOBJ *pxlo,
                        COLORADJUSTMENT *pca,
                        POINTL *pptlBrushOrg,
                        POINTFIX *pptfx,
                        RECTL *prcl,
                        POINTL *pptl,
                        ULONG iMode)
{
    BOOL b = EngPlgBlt(psoTrg, psoSrc, psoMsk, pco, pxlo, pca, pptlBrushOrg, pptfx, prcl, pptl, iMode);

    if (pptfx && ScreenPdev(psoTrg))
    {
        /* A parallelogram A, B, C with D = B + C - A. */
        LONG dx = pptfx[1].x + pptfx[2].x - pptfx[0].x;
        LONG dy = pptfx[1].y + pptfx[2].y - pptfx[0].y;
        LONG xl = min(min(pptfx[0].x, pptfx[1].x), min(pptfx[2].x, dx));
        LONG xr = max(max(pptfx[0].x, pptfx[1].x), max(pptfx[2].x, dx));
        LONG yt = min(min(pptfx[0].y, pptfx[1].y), min(pptfx[2].y, dy));
        LONG yb = max(max(pptfx[0].y, pptfx[1].y), max(pptfx[2].y, dy));
        RECTL r;
        FixBoundsToRect(xl, yt, xr, yb, 1, &r);
        MarkRect(psoTrg, &r, pco);
    }
    else
    {
        MarkRect(psoTrg, NULL, pco);
    }
    return b;
}

BOOL APIENTRY DrvTextOut(SURFOBJ *pso,
                         STROBJ *pstro,
                         FONTOBJ *pfo,
                         CLIPOBJ *pco,
                         RECTL *prclExtra,
                         RECTL *prclOpaque,
                         BRUSHOBJ *pboFore,
                         BRUSHOBJ *pboOpaque,
                         POINTL *pptlOrg,
                         MIX mix)
{
    BOOL b = EngTextOut(pso, pstro, pfo, pco, prclExtra, prclOpaque, pboFore, pboOpaque, pptlOrg, mix);

    if (ScreenPdev(pso))
    {
        RECTL acc = {0, 0, 0, 0};
        if (pstro)
        {
            UnionRect(&acc, &pstro->rclBkGround);
        }
        if (prclOpaque)
        {
            UnionRect(&acc, prclOpaque);
        }
        /* prclExtra: underline/strikeout rectangles, ended by an empty one. */
        if (prclExtra)
        {
            for (; prclExtra->left || prclExtra->top || prclExtra->right || prclExtra->bottom; prclExtra++)
            {
                UnionRect(&acc, prclExtra);
            }
        }
        if (acc.left < acc.right && acc.top < acc.bottom)
        {
            MarkRect(pso, &acc, pco);
        }
        else
        {
            MarkRect(pso, NULL, pco);
        }
    }
    return b;
}

BOOL APIENTRY DrvPaint(SURFOBJ *pso, CLIPOBJ *pco, BRUSHOBJ *pbo, POINTL *pptlBrushOrg, MIX mix)
{
    BOOL b = EngPaint(pso, pco, pbo, pptlBrushOrg, mix);
    MarkRect(pso, pco ? &pco->rclBounds : NULL, pco);
    return b;
}

BOOL APIENTRY DrvStrokePath(SURFOBJ *pso,
                            PATHOBJ *ppo,
                            CLIPOBJ *pco,
                            XFORMOBJ *pxo,
                            BRUSHOBJ *pbo,
                            POINTL *pptlBrushOrg,
                            LINEATTRS *plineattrs,
                            MIX mix)
{
    BOOL b = EngStrokePath(pso, ppo, pco, pxo, pbo, pptlBrushOrg, plineattrs, mix);
    MarkPath(pso, ppo, pco, plineattrs);
    return b;
}

BOOL APIENTRY DrvFillPath(SURFOBJ *pso,
                          PATHOBJ *ppo,
                          CLIPOBJ *pco,
                          BRUSHOBJ *pbo,
                          POINTL *pptlBrushOrg,
                          MIX mix,
                          FLONG flOptions)
{
    BOOL b = EngFillPath(pso, ppo, pco, pbo, pptlBrushOrg, mix, flOptions);
    MarkPath(pso, ppo, pco, NULL);
    return b;
}

BOOL APIENTRY DrvStrokeAndFillPath(SURFOBJ *pso,
                                   PATHOBJ *ppo,
                                   CLIPOBJ *pco,
                                   XFORMOBJ *pxo,
                                   BRUSHOBJ *pboStroke,
                                   LINEATTRS *plineattrs,
                                   BRUSHOBJ *pboFill,
                                   POINTL *pptlBrushOrg,
                                   MIX mixFill,
                                   FLONG flOptions)
{
    BOOL b =
        EngStrokeAndFillPath(pso, ppo, pco, pxo, pboStroke, plineattrs, pboFill, pptlBrushOrg, mixFill, flOptions);
    MarkPath(pso, ppo, pco, plineattrs);
    return b;
}

BOOL APIENTRY DrvLineTo(SURFOBJ *pso,
                        CLIPOBJ *pco,
                        BRUSHOBJ *pbo,
                        LONG x1,
                        LONG y1,
                        LONG x2,
                        LONG y2,
                        RECTL *prclBounds,
                        MIX mix)
{
    BOOL b = EngLineTo(pso, pco, pbo, x1, y1, x2, y2, prclBounds, mix);
    RECTL r;

    r.left = min(x1, x2) - 1;
    r.top = min(y1, y2) - 1;
    r.right = max(x1, x2) + 2;
    r.bottom = max(y1, y2) + 2;
    MarkRect(pso, &r, pco);
    return b;
}

BOOL APIENTRY DrvAlphaBlend(SURFOBJ *psoDest,
                            SURFOBJ *psoSrc,
                            CLIPOBJ *pco,
                            XLATEOBJ *pxlo,
                            RECTL *prclDest,
                            RECTL *prclSrc,
                            BLENDOBJ *pBlendObj)
{
    BOOL b = EngAlphaBlend(psoDest, psoSrc, pco, pxlo, prclDest, prclSrc, pBlendObj);
    MarkRect(psoDest, prclDest, pco);
    return b;
}

BOOL APIENTRY DrvTransparentBlt(SURFOBJ *psoDst,
                                SURFOBJ *psoSrc,
                                CLIPOBJ *pco,
                                XLATEOBJ *pxlo,
                                RECTL *prclDst,
                                RECTL *prclSrc,
                                ULONG iTransColor,
                                ULONG ulReserved)
{
    BOOL b = EngTransparentBlt(psoDst, psoSrc, pco, pxlo, prclDst, prclSrc, iTransColor, ulReserved);
    MarkRect(psoDst, prclDst, pco);
    return b;
}

BOOL APIENTRY DrvGradientFill(SURFOBJ *psoDest,
                              CLIPOBJ *pco,
                              XLATEOBJ *pxlo,
                              TRIVERTEX *pVertex,
                              ULONG nVertex,
                              PVOID pMesh,
                              ULONG nMesh,
                              RECTL *prclExtents,
                              POINTL *pptlDitherOrg,
                              ULONG ulMode)
{
    BOOL b = EngGradientFill(psoDest, pco, pxlo, pVertex, nVertex, pMesh, nMesh, prclExtents, pptlDitherOrg, ulMode);
    MarkRect(psoDest, prclExtents, pco);
    return b;
}
