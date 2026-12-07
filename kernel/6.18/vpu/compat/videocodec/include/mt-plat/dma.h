/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Shadow of the MediaTek <mt-plat/dma.h>.
 *
 * The MTK header is the legacy "mt65xx GDMA" driver interface: a pile of
 * enums/structs plus extern declarations for mt65xx_req_gdma() and friends.
 * The VDEC/VENC stack includes it (<mt-plat/dma.h> from
 * mt6771/videocodec_kernel_driver.c) but uses none of it: all video codec
 * data movement goes through the SMI/LARB bus masters and user mappings, not
 * through the APDMA engine.  grep for mt65xx_ / mt_*_gdma / MAX_DMA in the
 * vendored sources returns nothing but this include.
 *
 * So the compile-time surface is just "the header exists and does not pull in
 * private MTK internals".  Kept the two defines mainline's asm/dma.h also
 * needs, since the vendor header defined them and other MTK headers may
 * expect them.
 */
#ifndef __MT_DMA_H__
#define __MT_DMA_H__

#include <linux/types.h>

/* From the vendor's <asm/dma.h> fallback, same values. */
#ifndef MAX_DMA_ADDRESS
#define MAX_DMA_ADDRESS		(0xFFFFFFFF)
#endif
#ifndef MAX_DMA_CHANNELS
#define MAX_DMA_CHANNELS	(0)
#endif

#endif /* __MT_DMA_H__ */
