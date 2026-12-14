// SPDX-License-Identifier: GPL-2.0
/*
 * a3_ccci_probe - read the modem memory map LK published, and print it.
 *
 * This is step S1 of the modem port (docs/modem-port.md). The whole point is to
 * answer one question on real hardware: does the kernel see the tag list that LK
 * built? If it does, the chain "LK -> device tree -> kernel" works and the rest
 * of the port is driver work. If it does not, nothing above matters.
 *
 * Where the data comes from:
 *
 *   LK loads the md1img image into reserved memory, then builds a list of tags
 *   describing that memory (MD1 SMEM, phy capture buffer, cache offsets, ...) at
 *   a fixed carve-out - mblock-15-ccci_tag_mem at 0x9d5e0000 on this board - and
 *   publishes a struct _ccci_lk_info_v2 in /chosen/ccci,modem_info_v2 holding
 *   that address, the size, the tag count and the load status.
 *
 *   A tag is a fixed 76-byte record: a 64-byte name, then three u32 offsets
 *   (where its data sits, how big it is, where the next tag is). Nothing here is
 *   specific to one board except the property name.
 *
 * The real driver (drivers/misc/mediatek/eccci + ccci_util, ~67k lines from a 4.14
 * tree) consumes the same records through find_ccci_tag_inf(). This module exists
 * so that the data can be checked before that port starts, and so that a wrong
 * DTB is diagnosed in one boot instead of inside a 58k-line driver.
 *
 * Output: one summary line at boot, the full dump in dmesg, and the same dump at
 * /proc/a3_ccci for a console that scrolled past it.
 */

#include <linux/types.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/string.h>

/* struct _ccci_lk_info_v2, ccci_util_lib_fo.c:75 in the android10 tree */
struct a3_ccci_lk_info {
	u64 base;
	u32 size;
	s32 err_no;
	s32 version;
	s32 tag_num;
	u32 ld_flag;
	s32 ld_md_errno[4];
};

/* struct _ccci_tag_v2, ccci_util_lib_fo.c:92 */
#define A3_CCCI_TAG_NAME_LEN 64
struct a3_ccci_tag {
	char name[A3_CCCI_TAG_NAME_LEN];
	u32 data_offset;
	u32 data_size;
	u32 next_offset;
};

#define A3_CCCI_LK_INFO_VER_V2   2
#define A3_CCCI_MAX_LK_INFO_SIZE 0x10000
#define A3_CCCI_MAX_TAGS         64
#define A3_CCCI_DUMP_BYTES       16

struct a3_ccci_dump {
	bool have_info;
	struct a3_ccci_lk_info info;
	u32 dt_tag_mem_base;      /* from /reserved-memory/mblock-15-ccci_tag_mem */
	bool dt_tag_mem_found;
	int tags_read;
	struct {
		char name[A3_CCCI_TAG_NAME_LEN];
		u32 data_size;
		u32 first_u32;
		u8 raw[A3_CCCI_DUMP_BYTES];
		u32 raw_len;
	} tag[A3_CCCI_MAX_TAGS];
};

static struct a3_ccci_dump *a3_dump;

static bool __init read_chosen_property(struct a3_ccci_lk_info *out, int *len_out)
{
	struct device_node *chosen;
	const void *prop;
	int len = 0;

	chosen = of_find_node_by_path("/chosen");
	if (!chosen) {
		pr_err("a3-ccci: no /chosen node\n");
		return false;
	}
	prop = of_get_property(chosen, "ccci,modem_info_v2", &len);
	if (!prop || len < (int)sizeof(*out)) {
		pr_err("a3-ccci: /chosen/ccci,modem_info_v2 is %s (len %d, need %zu)\n",
		       prop ? "too short" : "missing", len, sizeof(*out));
		return false;
	}
	memcpy(out, prop, sizeof(*out));
	*len_out = len;
	return true;
}

static bool __init read_dt_tag_mem(u32 *base)
{
	struct device_node *rm;
	struct resource res;

	rm = of_find_node_by_path("/reserved-memory/mblock-15-ccci_tag_mem");
	if (!rm)
		rm = of_find_node_by_path("/reserved-memory/mblock-15-ccci_tag_mem@9d5e0000");
	if (!rm) {
		pr_warn("a3-ccci: no mblock-15-ccci_tag_mem node to compare against\n");
		return false;
	}
	/*
	 * of_address_to_resource() is the long-standing way to read a "reg"
	 * without doing #address-cells/#size-cells arithmetic by hand - ramoops
	 * and friends read reserved-memory ranges the same way. Translation
	 * through the parent is the identity here: /reserved-memory has no
	 * ranges property.
	 */
	if (of_address_to_resource(rm, 0, &res) != 0)
		return false;
	*base = (u32)res.start;
	return true;
}

/*
 * Walk the chain and fill the dump.
 *
 * Tags are chained, not indexed: the first record sits at the start of the
 * carve-out and each record carries the offset of the next. Follow the chain
 * rather than stepping by sizeof(struct) - the 76-byte record size is not the
 * stride.
 */
static int __init a3_walk_tags(struct a3_ccci_dump *d, void __iomem *mapped,
			       u32 info_size, int tag_num)
{
	u32 off = 0;
	int i;

	for (i = 0; i < tag_num && i < A3_CCCI_MAX_TAGS; i++) {
		struct a3_ccci_tag tag;
		u32 val = 0;

		if (off + sizeof(tag) > info_size) {
			pr_warn("a3-ccci: tag %d is past the %u-byte area\n", i, info_size);
			break;
		}
		memcpy_fromio(&tag, (u8 __iomem *)mapped + off, sizeof(tag));
		tag.name[A3_CCCI_TAG_NAME_LEN - 1] = '\0';

		(void)strscpy(d->tag[i].name, tag.name, sizeof(d->tag[i].name));
		d->tag[i].data_size = tag.data_size;

		if (tag.data_size >= 4 && tag.data_offset + 4 <= info_size) {
			memcpy_fromio(&val, (u8 __iomem *)mapped + tag.data_offset, 4);
			d->tag[i].first_u32 = val;
		}

		d->tag[i].raw_len = min_t(u32, tag.data_size, A3_CCCI_DUMP_BYTES);
		if (d->tag[i].raw_len && tag.data_offset + d->tag[i].raw_len <= info_size)
			memcpy_fromio(d->tag[i].raw,
				      (u8 __iomem *)mapped + tag.data_offset,
				      d->tag[i].raw_len);
		else
			d->tag[i].raw_len = 0;   /* nothing copied; do not print zeros */

		if (tag.next_offset <= off || tag.next_offset >= info_size) {
			/*
			 * The last tag points back outside the area (or at itself);
			 * stop here but keep what was read - a short chain is a
			 * finding, not a failure.
			 */
			d->tags_read = i + 1;
			if (i + 1 < tag_num)
				pr_warn("a3-ccci: chain ended at tag %d of %d "
					"(next_offset 0x%x)\n", i + 1, tag_num,
					tag.next_offset);
			return d->tags_read;
		}
		off = tag.next_offset;
	}
	d->tags_read = i;
	return d->tags_read;
}

static int a3_ccci_show(struct seq_file *m, void *unused)
{
	struct a3_ccci_dump *d = a3_dump;
	int i;

	if (!d || !d->have_info) {
		seq_puts(m, "no /chosen/ccci,modem_info_v2 in this device tree\n");
		return 0;
	}

	seq_printf(m, "lk_info  : base=0x%llx size=0x%x version=%d tags=%d "
		   "errno=%d ld_flag=0x%x\n",
		   (unsigned long long)d->info.base, d->info.size,
		   d->info.version, d->info.tag_num, d->info.err_no,
		   d->info.ld_flag);
	seq_printf(m, "dt mblock: %s0x%x\n",
		   d->dt_tag_mem_found ? "" : "(not found) ",
		   d->dt_tag_mem_base);
	if (d->dt_tag_mem_found &&
	    (u32)d->info.base == d->dt_tag_mem_base)
		seq_puts(m, "match    : tag list sits in mblock-15\n");
	else if (d->dt_tag_mem_found)
		seq_puts(m, "match    : MISMATCH - tag list is not in mblock-15\n");

	seq_printf(m, "ld_md_errno[4]: %d %d %d %d\n",
		   d->info.ld_md_errno[0], d->info.ld_md_errno[1],
		   d->info.ld_md_errno[2], d->info.ld_md_errno[3]);
	seq_printf(m, "tags read: %d\n", d->tags_read);

	for (i = 0; i < d->tags_read; i++) {
		seq_printf(m, "  %-2d %-28s size=%-6u u32[0]=0x%08x",
			   i, d->tag[i].name, d->tag[i].data_size,
			   d->tag[i].first_u32);
		if (d->tag[i].raw_len) {
			u32 k;

			seq_puts(m, " raw=");
			for (k = 0; k < d->tag[i].raw_len; k++)
				seq_printf(m, "%02x", d->tag[i].raw[k]);
		}
		seq_puts(m, "\n");
	}
	return 0;
}

static int __init a3_ccci_probe_init(void)
{
	struct a3_ccci_lk_info info;
	struct a3_ccci_dump *d;
	void __iomem *mapped;
	bool by_ioremap = false;
	int prop_len = 0;
	int i;

	d = kzalloc(sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;

	if (!read_chosen_property(&info, &prop_len)) {
		pr_err("a3-ccci: no LK modem info in the device tree - the DTB "\
		       "lost /chosen/ccci,modem_info_v2 (docs/modem-port.md)\n");
		/* Keep the module so /proc/a3_ccci can say the same thing. */
		a3_dump = d;
		proc_create_single("a3_ccci", 0444, NULL, a3_ccci_show);
		return 0;
	}

	memcpy(&d->info, &info, sizeof(info));
	d->have_info = true;
	d->dt_tag_mem_found = read_dt_tag_mem(&d->dt_tag_mem_base);
	a3_dump = d;

	pr_info("a3-ccci: LK info: base=0x%llx size=0x%x version=%d tags=%d "
		"errno=%d ld_flag=0x%x (property %d bytes)\n",
		(unsigned long long)info.base, info.size, info.version,
		info.tag_num, info.err_no, info.ld_flag, prop_len);

	if (info.version < A3_CCCI_LK_INFO_VER_V2)
		pr_warn("a3-ccci: tag version %d is older than v2; the record "
			"layout below assumes the 64-byte name format\n",
			info.version);

	if (!info.base || info.size == 0 || info.size > A3_CCCI_MAX_LK_INFO_SIZE) {
		pr_err("a3-ccci: refusing to map base=0x%llx size=0x%x\n",
		       (unsigned long long)info.base, info.size);
		proc_create_single("a3_ccci", 0444, NULL, a3_ccci_show);
		return 0;
	}

	/*
	 * mblock-15-ccci_tag_mem has no "no-map" property, so it is ordinary
	 * reserved RAM and still lives in the linear map: memremap(WB) hands back
	 * the linear alias. Fall back to ioremap for the case where the carve-out
	 * is ever marked no-map, which is how ccci_util's ccci_map_phy_addr()
	 * behaves (it uses a write-combined mapping either way).
	 */
	mapped = (void __iomem *)memremap(info.base, info.size, MEMREMAP_WB);
	if (!mapped) {
		pr_warn("a3-ccci: memremap(WB) failed, trying ioremap\n");
		mapped = ioremap(info.base, info.size);
		by_ioremap = true;
	}
	if (!mapped) {
		pr_err("a3-ccci: cannot map 0x%llx+0x%x\n",
		       (unsigned long long)info.base, info.size);
		proc_create_single("a3_ccci", 0444, NULL, a3_ccci_show);
		return 0;
	}

	a3_walk_tags(d, mapped, info.size, info.tag_num);

	for (i = 0; i < d->tags_read; i++)
		pr_info("a3-ccci: tag %-2d %-28s size=%-6u u32[0]=0x%08x\n",
			i, d->tag[i].name, d->tag[i].data_size,
			d->tag[i].first_u32);

	/* memremap and ioremap need their own unmapping calls. */
	if (by_ioremap)
		iounmap(mapped);
	else
		memunmap(mapped);

	proc_create_single("a3_ccci", 0444, NULL, a3_ccci_show);
	pr_info("a3-ccci: %d of %d tags read; full dump at /proc/a3_ccci\n",
		d->tags_read, info.tag_num);
	return 0;
}

/*
 * late_initcall: the device tree has been unflattened and the reserved-memory
 * nodes exist by then, and nothing below depends on the modem being up (it is
 * not - that needs the eccci driver).
 */
late_initcall(a3_ccci_probe_init);
MODULE_DESCRIPTION("A3: dump the modem memory map LK published in /chosen");
MODULE_LICENSE("GPL");
