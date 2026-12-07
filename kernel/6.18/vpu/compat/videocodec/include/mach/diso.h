/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Shadow of the MediaTek <mach/diso.h> ("display ISO" / D-ISO power domain).
 *
 * Reached only under CONFIG_MTK_HIBERNATION, which we do not define.  The
 * vendored VDEC/VENC driver includes it but calls nothing from it (grep for
 * diso_ in the stack: only the include line).  MTK's DISO is a hand-rolled
 * power-isolation controller for the MM subsystem; mainline covers the same
 * hardware through the mediatek power-domain / MTCMOS drivers, which the DT
 * vdec_gcon / venc_gcon nodes reference via power-domains.
 */
#ifndef _MACH_DISO_H_
#define _MACH_DISO_H_

/* nothing required by the vendored sources */

#endif /* _MACH_DISO_H_ */
