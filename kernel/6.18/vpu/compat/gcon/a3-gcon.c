// SPDX-License-Identifier: GPL-2.0
/*
 * A3 (MT6771) gcon clock gates: VDEC and VENC module clocks.
 *
 * The vendored codec driver asks for these by name before it can touch any
 * register - MT_CG_VDEC, MT_CG_VENC, MT_CG_SMI_COMMON, MT_CG_GALS_* - and the
 * device tree has vdec_gcon/venc_gcon as #clock-cells providers, but nothing in
 * mainline provides them, so the requests have nothing to resolve against. On
 * the device the clock list only had pg_dis/pg_vde/pg_ven (ours) and the
 * mm_smi_* family, which is why the codec window still read 0x00000000 after
 * the power domains came up.
 *
 * Tables below are copied from the vendor clk-mt6771.c:
 *
 *   vdec0_cg_regs / vdec_clks[]      clk-mt6771.c:1540-1578
 *   venc_global_con_cg_regs / ...    clk-mt6771.c:1580-1602
 *
 * and they match mainline clk-mt6779-vdec.c gate for gate, which is expected:
 * MT6771 and MT6779 share the VDEC/VENC block.
 *
 * Deliberately not implemented with mtk_clk_register_gates(): that helper needs
 * the node to be a syscon regmap and takes a struct device for its error
 * messages, neither of which fits a provider that has to exist without owning
 * the node (the codec driver is the platform driver for vdec_gcon). The ops
 * below reproduce mtk_clk_gate_ops_setclr_inv, which the vendor tables ask for:
 * the set register disables, the clear register enables, and the status
 * register reads 1 for off.
 */

#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/slab.h>

#include <dt-bindings/clock/mt6771-clk.h>

/*
 * Enable every gate we register, purely for hardware bring-up.
 *
 * The alternative would be writing 1 into /sys/kernel/debug/clk/<name>/clk_prepare_enable,
 * but that file is 0444 unless CONFIG_CLOCK_ALLOW_WRITE_DEBUGFS is set - on the
 * device it answered "Permission denied" even through sudo. A module parameter
 * has no such dependency:
 *
 *     modprobe a3-gcon enable_at_init=1
 */
/*
 * Boot-time hardware writes are refused unless this is set.
 *
 * Everything below writes registers that only behave once the block has power and
 * clocks: a3-gcon's gate enables and the vendor VDEC reset sequence, a3-scpsys'
 * MTCMOS power-on, a3-smi's bus test. Putting those switches in /etc/modprobe.d -
 * which is exactly what happened - makes every boot poke hardware in its
 * unpowered state, and an unpowered VDEC window stalls the bus: watchdog reset,
 * boot loop.
 *
 * So the switches stay, but they only take effect when this guard is also set.
 *
 *     insmod a3-gcon.ko vdec_reset=1 allow_boot_writes=1
 */
static bool allow_boot_writes;
module_param_named(allow_boot_writes, allow_boot_writes, bool, 0444);
MODULE_PARM_DESC(allow_boot_writes, "permit hardware writes at module init (default: off)");

static bool enable_at_init;
module_param(enable_at_init, bool, 0444);
MODULE_PARM_DESC(enable_at_init, "enable all registered gates at load time");

/*
 * Read a few registers of the video blocks through ioremap() + readl().
 *
 * Why this exists: every busybox devmem read on this board returned
 * 0x00000000, including from the gcon register that holds the clock-enable bits
 * we had just set - clk_summary reported enable_count=1 for vdec_cken while
 * 0x16000000 read back as zero. Either /dev/mem does not reach these windows or
 * the blocks are dead; an in-kernel read settles it.
 *
 *     modprobe a3-gcon enable_at_init=1 dump_regs=1
 */
static bool vdec_reset;
module_param(vdec_reset, bool, 0444);
MODULE_PARM_DESC(vdec_reset, "run the vendor H264_HAL_ResetHW sequence at load");

static bool dump_regs;
module_param(dump_regs, bool, 0444);
MODULE_PARM_DESC(dump_regs, "read and print VDEC/VENC registers through ioremap");

/*
 * Write/readback probe, off by default.
 *
 * Reading a block that has no clock returns zeros, and so does reading a block
 * whose registers are simply zero after reset - the two are indistinguishable
 * from a read alone. The only way to tell them apart is to write a known value
 * and read it back, which needs an in-kernel write because busybox devmem
 * proved unreliable here (it returned 0 for a register our own driver reads as
 * 0x80ffffdc).
 *
 * 0x16021108 is the VLD software-reset bit the vendor driver writes as 1 then 0
 * (videocodec_kernel_driver.c:767), so it is a safe register to poke.
 *
 *     modprobe a3-gcon enable_at_init=1 probe_rw=1
 */
static bool probe_rw;
module_param(probe_rw, bool, 0444);
MODULE_PARM_DESC(probe_rw, "write/readback probe the VDEC VLD reset register");

#define A3_PROBE_ADDR		0x16021108UL
#define A3_DUMP_VDEC_MAIN	0x16020000UL
#define A3_DUMP_VDEC_VLD	0x16021000UL
#define A3_DUMP_VENC_MAIN	0x17020000UL
#define A3_DUMP_WORDS		8

/*
 * H264_HAL_ResetHW, recovered from the vendor userspace library.
 *
 * The decoder block reads 0x00000000 for every register until this sequence has
 * run, which is why earlier attempts to program it did nothing. The sequence was
 * disassembled out of libvcodecdrv.so (vendor.img): H264_HAL_ResetHW at 0x3d99c,
 * called by H264_HAL_InitVDecHW at 0x3d948, which follows it with one extra write
 * of 0x0065ff10 to MISC+0x160. Verified on the device: after the sequence
 * MISC+0x000 reads 0xde801ee0 and MISC+0x004 reads back 0x10, the value step 15
 * wrote, while every word read zero before.
 *
 * Windows: SYS 0x16000000, MISC 0x16020000, VLD 0x16021000.
 */
static void a3_vdec_reset_hw(void)
{
	void __iomem *sys, *misc, *vld;
	int i;

	sys = ioremap(0x16000000, 0x1000);
	misc = ioremap(0x16020000, 0x1000);
	vld = ioremap(0x16021000, 0x1000);
	if (!sys || !misc || !vld) {
		pr_err("a3-gcon: cannot map VDEC windows\n");
		goto out;
	}

	writel(0x1, sys + 0x000);
	for (i = 0; i < 50000; i++)
		if (readl(vld + 0xf4) & (1u << 15))
			break;

	writel(0x101, vld + 0x108);
	writel(0x00000002, misc + 0x084);
	writel((readl(misc) & 0xff401ff0u) | 0x00800000u, misc);
	writel(0x000001f7, misc + 0x0c8);
	writel(0x13e3180, misc + 0x0cc);
	writel(0xffffffe1, misc + 0x178);
	writel(0x00000000, misc + 0x0f4);
	writel(0x00000002, misc + 0x084);

	writel(0x0, vld + 0x108);
	writel(0x1, sys + 0x018);
	writel(0x1, misc + 0x0ec);
	writel(0x0065ff10, misc + 0x160);
	writel(0x00000010, misc + 0x004);

	pr_info("a3-gcon: VDEC reset done, MISC=%08x MISC+4=%08x\n",
		readl(misc), readl(misc + 0x004));
out:
	if (sys) iounmap(sys);
	if (misc) iounmap(misc);
	if (vld) iounmap(vld);
}

static void a3_dump_block(unsigned long phys, const char *what)
{
	void __iomem *b;
	int i;

	b = ioremap(phys, 0x1000);
	if (!b) {
		pr_err("a3-gcon: cannot ioremap %#lx (%s)\n", phys, what);
		return;
	}

	pr_info("a3-gcon: %s @%#lx:", what, phys);
	for (i = 0; i < A3_DUMP_WORDS; i++)
		pr_cont(" [%02x]=%08x", i * 4, readl(b + i * 4));
	pr_cont("\n");

	iounmap(b);
}

#define A3_VDEC_NR_CLK		3
#define A3_VENC_GCON_NR_CLK	VENC_GCON_NR_CLK

struct a3_gate {
	struct clk_hw hw;
	void __iomem *base;
	u32 set_off;
	u32 clr_off;
	u32 sta_off;
	u32 shift;
};

static int a3_gate_enable(struct clk_hw *hw)
{
	struct a3_gate *g = container_of(hw, struct a3_gate, hw);

	/* inverted: clearing the bit turns the clock on - clk-gate.c setclr_inv */
	writel(BIT(g->shift), g->base + g->clr_off);
	return 0;
}

static void a3_gate_disable(struct clk_hw *hw)
{
	struct a3_gate *g = container_of(hw, struct a3_gate, hw);

	writel(BIT(g->shift), g->base + g->set_off);
}

static int a3_gate_is_enabled(struct clk_hw *hw)
{
	struct a3_gate *g = container_of(hw, struct a3_gate, hw);

	return !(readl(g->base + g->sta_off) & BIT(g->shift));
}

static const struct clk_ops a3_gate_ops = {
	.enable = a3_gate_enable,
	.disable = a3_gate_disable,
	.is_enabled = a3_gate_is_enabled,
};

/*
 * Symbols we drive from the debugfs trigger, resolved at run time with
 * symbol_get() so this module loads whether or not a3-scpsys / a3-smi are
 * present yet (module load order is not deterministic on this board).
 */
extern int a3_scpsys_power_on(void);
extern s32 smi_bus_prepare_enable(const u32 id, const char *user);


static struct clk_hw *a3_gate_hws[8];
static int a3_gate_num;

struct a3_gate_desc {
	int id;
	const char *name;
	const char *parent;
	u32 set_off, clr_off, sta_off, shift;
};

/* clk-mt6771.c:1540-1560 - vdec0 and vdec1 register blocks */
static const struct a3_gate_desc a3_vdec_gates[] = {
	{ VDEC_VDEC,   "vdec_cken",      "mm_sel", 0x00, 0x04, 0x00, 0 },
	{ VDEC_LARB1,  "vdec_larb1_cken", "mm_sel", 0x08, 0x0c, 0x08, 0 },
};

/* clk-mt6771.c:1580-1602 - one block, three gates at 0, 4 and 8 */
static const struct a3_gate_desc a3_venc_gates[] = {
	{ VENC_GCON_LARB,   "venc_larb",   "mm_sel", 0x04, 0x08, 0x00, 0 },
	{ VENC_GCON_VENC,   "venc_venc",   "mm_sel", 0x04, 0x08, 0x00, 4 },
	{ VENC_GCON_JPGENC, "venc_jpgenc", "mm_sel", 0x04, 0x08, 0x00, 8 },
};

static int a3_register_gates(struct device_node *node,
			     const struct a3_gate_desc *descs, unsigned int n,
			     unsigned int nr_clk)
{
	struct clk_hw_onecell_data *clk_data;
	void __iomem *base;
	unsigned int i;
	int ret;

	base = of_iomap(node, 0);
	if (!base) {
		pr_err("%pOF: cannot map registers\n", node);
		return -ENOMEM;
	}

	clk_data = kzalloc(struct_size(clk_data, hws, nr_clk), GFP_KERNEL);
	if (!clk_data) {
		ret = -ENOMEM;
		goto err_unmap;
	}
	clk_data->num = nr_clk;
	for (i = 0; i < nr_clk; i++)
		clk_data->hws[i] = ERR_PTR(-ENOENT);

	for (i = 0; i < n; i++) {
		const struct a3_gate_desc *d = &descs[i];
		struct clk_init_data init = {};
		struct a3_gate *g;
		const char *parent = d->parent;

		g = kzalloc(sizeof(*g), GFP_KERNEL);
		if (!g) {
			ret = -ENOMEM;
			goto err_free;
		}

		g->base = base;
		g->set_off = d->set_off;
		g->clr_off = d->clr_off;
		g->sta_off = d->sta_off;
		g->shift = d->shift;

		init.name = d->name;
		init.ops = &a3_gate_ops;
		init.flags = CLK_SET_RATE_PARENT;
		init.parent_names = d->parent ? &parent : NULL;
		init.num_parents = d->parent ? 1 : 0;

		g->hw.init = &init;

		ret = clk_hw_register(NULL, &g->hw);
		if (ret) {
			pr_err("%pOF: register %s failed %d\n", node, d->name, ret);
			kfree(g);
			goto err_free;
		}
		clk_data->hws[d->id] = &g->hw;
		if (a3_gate_num < ARRAY_SIZE(a3_gate_hws))
			a3_gate_hws[a3_gate_num++] = &g->hw;
	}

	ret = of_clk_add_hw_provider(node, of_clk_hw_onecell_get, clk_data);
	if (ret) {
		pr_err("%pOF: add clock provider failed %d\n", node, ret);
		goto err_free;
	}

	pr_info("a3-gcon: registered %u gates for %pOF\n", n, node);

	if (enable_at_init && !allow_boot_writes) {
		pr_info("a3-gcon: enable_at_init ignored, set allow_boot_writes=1 to permit\n");
	} else if (enable_at_init) {
		for (i = 0; i < n; i++) {
			struct clk_hw *hw = clk_data->hws[descs[i].id];

			ret = clk_prepare_enable(hw->clk);
			pr_info("a3-gcon: %s -> %d\n", descs[i].name, ret);
			ret = 0;
		}
	}
	return 0;

err_free:
	for (i = 0; i < nr_clk; i++)
		if (!IS_ERR_OR_NULL(clk_data->hws[i]))
			kfree(container_of(clk_data->hws[i], struct a3_gate, hw));
	kfree(clk_data);
err_unmap:
	iounmap(base);
	return ret;
}

int a3_gcon_enable_all(void)
{
	int i, ret;

	for (i = 0; i < a3_gate_num; i++) {
		ret = clk_prepare_enable(a3_gate_hws[i]->clk);
		if (ret)
			return ret;
	}
	return 0;
}
EXPORT_SYMBOL_GPL(a3_gcon_enable_all);

/*
 * Debugfs trigger that runs the whole bring-up in the order the vendor driver
 * uses, then dumps the video registers:
 *
 *   power domains (a3-scpsys) -> module clocks (this module) -> SMI LARBs
 *   -> read 0x16020000 / 0x16021000 / 0x17020000
 *
 * Needed because module load order is not deterministic: on 2026-08-12 the SMI
 * module autoloaded at 6.1 s and dumped before a3-gcon had even registered the
 * gates, which made a working (or non-working) block look identical to a dead
 * one. This file makes the order explicit and repeatable:
 *
 *   echo 1 > /sys/kernel/debug/a3-vpu/run
 */
static int a3_vpu_run(void)
{
	int (*scpsys_on)(void);
	s32 (*smi_on)(const u32 id, const char *user);
	int ret;

	scpsys_on = (int (*)(void))symbol_get(a3_scpsys_power_on);
	if (scpsys_on) {
		ret = scpsys_on();
		symbol_put(a3_scpsys_power_on);
		pr_info("a3-gcon: scpsys power on -> %d\n", ret);
	} else {
		pr_warn("a3-gcon: a3-scpsys not available, domains not powered\n");
	}

	ret = a3_gcon_enable_all();
	pr_info("a3-gcon: module clocks -> %d\n", ret);

	smi_on = (s32 (*)(const u32, const char *))symbol_get(smi_bus_prepare_enable);
	if (smi_on) {
		pr_info("a3-gcon: larb0 -> %d, larb1 -> %d, larb4 -> %d\n",
			smi_on(0, "a3-vpu"), smi_on(1, "a3-vpu"),
			smi_on(4, "a3-vpu"));
		symbol_put(smi_bus_prepare_enable);
	} else {
		pr_warn("a3-gcon: a3-smi not available\n");
	}

	a3_dump_block(A3_DUMP_VDEC_MAIN, "VDEC main");
	a3_dump_block(A3_DUMP_VDEC_VLD,  "VDEC VLD");
	a3_dump_block(A3_DUMP_VENC_MAIN, "VENC main");
	return 0;
}

/*
 * Writable module parameter rather than a private debugfs file: the standard
 * interface for "poke this driver" is /sys/module/<mod>/parameters/<name>, and
 * it needs no debugfs mount, no custom path and no extra kernel config.
 *
 *     echo 1 | sudo tee /sys/module/a3-gcon/parameters/run
 */
static int a3_run_set(const char *val, const struct kernel_param *kp)
{
	a3_vpu_run();
	return 0;
}

static const struct kernel_param_ops a3_run_ops = {
	.set = a3_run_set,
};

module_param_cb(run, &a3_run_ops, NULL, 0200);
MODULE_PARM_DESC(run, "write anything to run the bring-up sequence and dump the video registers");

static int __init a3_gcon_init(void)
{
	struct device_node *np;
	int ret;

	np = of_find_compatible_node(NULL, NULL, "mediatek,vdec_gcon");
	if (np) {
		ret = a3_register_gates(np, a3_vdec_gates,
					ARRAY_SIZE(a3_vdec_gates), A3_VDEC_NR_CLK);
		of_node_put(np);
		if (ret)
			return ret;
	} else {
		pr_warn("a3-gcon: no mediatek,vdec_gcon node\n");
	}

	np = of_find_compatible_node(NULL, NULL, "mediatek,venc_gcon");
	if (np) {
		ret = a3_register_gates(np, a3_venc_gates,
					ARRAY_SIZE(a3_venc_gates),
					A3_VENC_GCON_NR_CLK);
		of_node_put(np);
		if (ret)
			return ret;
	} else {
		pr_warn("a3-gcon: no mediatek,venc_gcon node\n");
	}

	if (vdec_reset && allow_boot_writes) {
		a3_vdec_reset_hw();
	} else if (vdec_reset) {
		pr_info("a3-gcon: vdec_reset ignored, set allow_boot_writes=1 to permit writes at init\n");
	}

	if (dump_regs) {
		a3_dump_block(A3_DUMP_VDEC_MAIN, "VDEC main");
		a3_dump_block(A3_DUMP_VDEC_VLD,  "VDEC VLD");
		a3_dump_block(A3_DUMP_VENC_MAIN, "VENC main");
	}

	if (probe_rw) {
		void __iomem *b = ioremap(A3_PROBE_ADDR, 0x1000);
		u32 before, after, back;

		if (!b) {
			pr_err("a3-gcon: cannot ioremap %#lx\n", A3_PROBE_ADDR);
		} else {
			before = readl(b);
			writel(0x1, b);
			after = readl(b);
			writel(0x0, b);
			back = readl(b);
			pr_info("a3-gcon: rw probe @%#lx before=%08x wrote 1 -> %08x, wrote 0 -> %08x%s\n",
				A3_PROBE_ADDR, before, after, back,
				after == 0x1 ? " (BUS ALIVE)" : " (write did not stick)");
			iounmap(b);
		}
	}

	return 0;
}

/*
 * The provider has to appear without owning the device tree node: vdec_gcon is
 * already the platform device the vendored codec driver binds to, and a second
 * platform driver for the same compatible would simply lose that race. Matching
 * no node and registering the clocks ourselves keeps both alive - the codec
 * driver keeps its device, and its devm_clk_get() finds these gates.
 */
module_init(a3_gcon_init);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MT6771 VDEC/VENC gcon clock gates (vendor tables)");
