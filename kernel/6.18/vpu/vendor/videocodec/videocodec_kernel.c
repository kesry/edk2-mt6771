/*
 * Copyright (C) 2015 MediaTek Inc.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 */

#include <linux/uaccess.h>
#include <linux/module.h>
#include <linux/fs.h>
#include <linux/platform_device.h>
#include <linux/cdev.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/sched.h>
#include <linux/wait.h>
#include <linux/spinlock.h>
#include <linux/delay.h>
/* #include <linux/earlysuspend.h> */
#include <linux/mm.h>
#include <linux/vmalloc.h>
#include <linux/dma-mapping.h>
#include <linux/slab.h>
/* #include <linux/aee.h> */
#include <linux/timer.h>
#include <linux/cache.h>
/* #include <linux/printk.h> */
#include <linux/highmem.h>

#ifdef pr_fmt
#undef pr_fmt
#endif
#define pr_fmt(fmt) "["KBUILD_MODNAME"]" fmt

/*
 * A3 port: replace the vendor's hand-rolled pgd/pud/pmd/pte walk.
 *
 * The original code called pte_offset_map(current->mm, va) and read pte_val()
 * directly. On 6.18 pte_offset_map() is a macro that calls ___pte_offset_map(),
 * which is not exported to modules, so a module cannot walk page tables at all
 * (the build fails in modpost with `"___pte_offset_map" undefined`).
 *
 * get_user_pages_fast() is the exported, supported way to turn a user address
 * into a struct page; page_to_phys() then gives the physical address the
 * hardware needs. Behavioural difference the caller must be aware of: the page
 * is pinned only for the duration of this call. That matches what the vendor
 * code relied on (the buffer is already mapped and owned by userspace for the
 * lifetime of the job), and it cannot be stronger here anyway - the physical
 * address is what gets programmed into VDEC/VENC.
 */
unsigned long pmem_user_v2p_video(unsigned long va)
{
	unsigned long pageOffset = (va & (PAGE_SIZE - 1));
	struct page *page = NULL;
	unsigned long pa;

	if (current == NULL) {
		pr_info("[ERROR] %s, current is NULL!\n", __func__);
		return 0;
	}

	if (current->mm == NULL) {
		pr_info("[ERROR] v2p, mm is NULL! tgid=0x%x, name=%s\n",
				current->tgid, current->comm);
		return 0;
	}

	if (get_user_pages_fast(va & PAGE_MASK, 1, 0, &page) != 1) {
		pr_info("[ERROR] v2p, va=0x%lx, no page (not mapped or not a normal page)!\n",
				va);
		return 0;
	}

	pa = page_to_phys(page) | pageOffset;
	put_page(page);
	return pa;
}
EXPORT_SYMBOL(pmem_user_v2p_video);
