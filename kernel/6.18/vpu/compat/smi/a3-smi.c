// SPDX-License-Identifier: GPL-2.0
/*
 * A3 (MT6771) SMI LARB control - the piece the codec's power path needs.
 *
 * Why this exists: the vendored codec driver calls
 *
 *     smi_bus_prepare_enable(SMI_LARB1, "VDEC");      videocodec_kernel_driver.c:567
 *     smi_bus_prepare_enable(SMI_LARB4, "VENC");      videocodec_kernel_driver.c:670
 *
 * before it enables the module clock and touches any register, and our compat
 * layer answered both with a no-op. That is why every VDEC/VENC register window
 * still read 0x00000000 even after the MTCMOS domains and the gcon gates were
 * up: without the LARB the IP has no path to memory, so it stays unusable.
 *
 * What the vendor does (smi_drv.c:189 smi_bus_prepare_enable):
 *
 *     clk_prepare_enable(smi_dev[id]->clks[0]);
 *     mtk_smi_clk_enable(smi_dev[id]);          -- per-LARB register writes
 *
 * This module reproduces exactly that, driven by the device tree the board
 * already carries (smi_larbN nodes with their clocks), and the per-LARB values
 * are copied from the vendor mt6771/smi_conf.h - LARB1 and LARB4 are the two the
 * codec needs, the rest follow the same table.
 *
 * The vendor's smi_drv.c is kept in ../../vendor/smi as the reference; it cannot
 * be compiled on 6.18 (its own device model, MMPROFILE and MMDVFS hooks).
 */

#include <linux/clk.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>

/* vendor enums - vendor/smi/mt6771/smi_port.h */
#define A3_SMI_LARB_NUM		7
#define A3_SMI_COMMON		7	/* SMI_LARB_NUM + 0 */

/* vendor/smi/smi_reg.h:83-84 */
#define A3_SMI_LARB_CMD_THRT_CON	0x24
#define A3_SMI_LARB_SW_FLAG		0x40

/*
 * Per-LARB configuration, copied from vendor/smi/mt6771/smi_conf.h:56-90.
 * Only the two values every LARB writes and the LARB1/4 throttle value are
 * needed: idle LARBs take {CMD_THRT_CON, SW_FLAG}, and SW_FLAG=1 alone is what
 * the vendor writes for the ones without a throttle setting.
 */
struct a3_larb_conf {
	u32 thrt_con;		/* 0 = do not write it */
	u32 sw_flag;
};

static const struct a3_larb_conf a3_larb_conf[A3_SMI_LARB_NUM] = {
	/* LARB1 (VDEC) and the entries that reuse its values */
	[1] = { 0x300246, 0x1 },
	[2] = { 0x300246, 0x1 },
	[4] = { 0x300246, 0x1 },
	[5] = { 0x300246, 0x1 },
	[0] = { 0, 0x1 },
	[3] = { 0, 0x1 },
	[6] = { 0, 0x1 },
};

struct a3_smi_dev {
	struct device *dev;
	void __iomem *base;
	struct clk_bulk_data *clks;
	int num_clks;
	bool clk_ready;
	int clk_attempts;
	u32 users;
};

/*
 * Bring the two LARBs the codec needs up at load and dump the video registers.
 *
 * This is the bring-up shortcut while there is no userspace HAL yet: nothing in
 * the kernel calls smi_bus_prepare_enable() unless a decode starts, so without
 * this switch the LARB path can only be exercised by the vendored driver.
 *
 *     modprobe a3-smi power_on_test=1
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

static bool power_on_test;
module_param(power_on_test, bool, 0444);
MODULE_PARM_DESC(power_on_test, "enable LARB0/1/4 and dump VDEC/VENC registers");

static void a3_dump_block(unsigned long phys, const char *what)
{
	void __iomem *b;
	int i;

	b = ioremap(phys, 0x1000);
	if (!b) {
		pr_err("a3-smi: cannot ioremap %#lx (%s)\n", phys, what);
		return;
	}

	pr_info("a3-smi: %s @%#lx:", what, phys);
	for (i = 0; i < 8; i++)
		pr_cont(" [%02x]=%08x", i * 4, readl(b + i * 4));
	pr_cont("\n");

	iounmap(b);
}

/* defined below, but a3_smi_init() runs the bring-up test before it */
s32 smi_bus_prepare_enable(const u32 id, const char *user);

/*
 * The vendor codec powers up with
 *
 *     clk MT_SCP_SYS_DIS        (power domain, a3-scpsys)
 *     smi_bus_prepare_enable(SMI_LARB1, "VDEC")
 *     clk MT_SCP_SYS_VDE
 *     clk MT_CG_VDEC
 *
 * so this symbol is the natural place to make sure the parts that live in other
 * modules are up: when the codec asks for a LARB, its power domain and its
 * module clocks must already be on, otherwise the LARB is enabled into a block
 * that has no clocks and every register reads zero. Doing it here means the
 * vendored driver powers itself up correctly on its own, with no bring-up
 * script, no debugfs trigger and no dependence on module load order.
 */
extern int a3_scpsys_power_on(void);
extern int a3_gcon_enable_all(void);

static struct a3_smi_dev *a3_smi[A3_SMI_LARB_NUM + 1];
static DEFINE_MUTEX(a3_smi_lock);

static int a3_smi_parse(struct device_node *node, struct a3_smi_dev *s)
{
	struct platform_device *pdev;
	int i, n;
	const char *name;

	pdev = of_find_device_by_node(node);
	if (!pdev)
		return -EPROBE_DEFER;

	s->dev = &pdev->dev;
	s->base = of_iomap(node, 0);

	/* clocks come from the node's clock-names, as in the vendor driver */
	n = of_property_count_strings(node, "clock-names");
	if (n <= 0)
		return 0;

	s->clks = devm_kcalloc(s->dev, n, sizeof(*s->clks), GFP_KERNEL);
	if (!s->clks)
		return -ENOMEM;

	for (i = 0; i < n; i++) {
		if (of_property_read_string_index(node, "clock-names", i, &name))
			continue;
		s->clks[i].id = devm_kstrdup(s->dev, name, GFP_KERNEL);
		if (!s->clks[i].id)
			return -ENOMEM;
	}
	s->num_clks = n;

	/*
	 * Do not fail here and do not silently drop them either: at module load the
	 * clock providers (a3-scpsys, a3-gcon) may not be registered yet, which is
	 * exactly what happened on the device - larb1..6 reported "0 clocks"
	 * because a3-smi was loaded first. Acquire lazily instead, in
	 * smi_bus_prepare_enable(), by which point the codec is really powering on.
	 */
	s->clk_ready = false;
	s->clk_attempts = 0;

	return 0;
}

static int __init a3_smi_init(void)
{
	struct device_node *np;
	int id, ret = 0;

	for (id = 0; id <= A3_SMI_LARB_NUM; id++) {
		struct a3_smi_dev *s;
		char name[24];

		if (id == A3_SMI_COMMON)
			snprintf(name, sizeof(name), "smi-common");
		else
			snprintf(name, sizeof(name), "smi_larb%d", id);

		np = of_find_node_by_name(NULL, name);
		if (!np) {
			pr_debug("a3-smi: no %s node\n", name);
			continue;
		}

		s = kzalloc(sizeof(*s), GFP_KERNEL);
		if (!s) {
			of_node_put(np);
			return -ENOMEM;
		}

		ret = a3_smi_parse(np, s);
		of_node_put(np);
		if (ret) {
			kfree(s);
			pr_debug("a3-smi: %s not ready (%d)\n", name, ret);
			continue;
		}
		a3_smi[id] = s;
		pr_info("a3-smi: %s ready (%d clocks)\n", name, s->num_clks);
	}

	if (power_on_test && !allow_boot_writes) {
		pr_info("a3-smi: power_on_test ignored, set allow_boot_writes=1 to permit\n");
	} else if (power_on_test) {
		smi_bus_prepare_enable(0, "test");
		smi_bus_prepare_enable(1, "test");
		smi_bus_prepare_enable(4, "test");

		a3_dump_block(0x16020000, "VDEC main");
		a3_dump_block(0x16021000, "VDEC VLD");
		a3_dump_block(0x17020000, "VENC main");
	}

	return 0;
}

/*
 * Same signature and semantics as the vendor symbol, so the vendored codec
 * driver links against this without a single source change.
 */
s32 smi_bus_prepare_enable(const u32 id, const char *user)
{
	struct a3_smi_dev *s;
	int ret;

	if (id > A3_SMI_LARB_NUM || !a3_smi[id])
		return -ENODEV;

	s = a3_smi[id];

	/*
	 * Pull up what the video blocks need before the LARB: domains first, then
	 * the module clocks.
	 */
	if (id <= 1 || id == 4) {
		/*
		 * Direct calls on purpose, not symbol_get(): this makes a3-gcon and
		 * a3-scpsys real link-time dependencies, so depmod records them and the
		 * kernel loads them before this module. a3-gcon has neither an
		 * of_device_table nor an importer otherwise, which is why it silently
		 * never loaded at boot and the gates were never enabled - the dump read
		 * zeros from an unclocked block.
		 */
		a3_scpsys_power_on();
		a3_gcon_enable_all();
	}

	mutex_lock(&a3_smi_lock);

	/* lazy acquisition - the clock providers may appear after this module */
	if (!s->clk_ready && s->num_clks && s->clk_attempts < 5) {
		s->clk_attempts++;
		if (!devm_clk_bulk_get_optional(s->dev, s->num_clks, s->clks)) {
			s->clk_ready = true;
			dev_info(s->dev, "clocks resolved on attempt %d\n",
				 s->clk_attempts);
		} else {
			dev_dbg(s->dev, "clocks not ready (attempt %d)\n",
				s->clk_attempts);
		}
	}

	if (s->users++ == 0) {
		ret = s->clk_ready ?
		      clk_bulk_prepare_enable(s->num_clks, s->clks) : 0;
		if (ret) {
			s->users--;
			mutex_unlock(&a3_smi_lock);
			dev_err(s->dev, "clocks on failed %d\n", ret);
			return ret;
		}

		/* per-LARB configuration - vendor/smi/mt6771/smi_conf.h */
		if (id < A3_SMI_LARB_NUM && s->base) {
			const struct a3_larb_conf *c = &a3_larb_conf[id];

			if (c->thrt_con)
				writel(c->thrt_con,
				       s->base + A3_SMI_LARB_CMD_THRT_CON);
			writel(c->sw_flag, s->base + A3_SMI_LARB_SW_FLAG);
		}
		dev_info(s->dev, "enabled by %s\n", user ? user : "?");
	}
	mutex_unlock(&a3_smi_lock);
	return 0;
}
EXPORT_SYMBOL_GPL(smi_bus_prepare_enable);

s32 smi_bus_disable_unprepare(const u32 id, const char *user)
{
	struct a3_smi_dev *s;

	if (id > A3_SMI_LARB_NUM || !a3_smi[id])
		return -ENODEV;

	s = a3_smi[id];

	mutex_lock(&a3_smi_lock);
	if (s->users && --s->users == 0) {
		if (s->clk_ready)
			clk_bulk_disable_unprepare(s->num_clks, s->clks);
		dev_info(s->dev, "disabled by %s\n", user ? user : "?");
	}
	mutex_unlock(&a3_smi_lock);
	return 0;
}
EXPORT_SYMBOL_GPL(smi_bus_disable_unprepare);

/* the other vendor entry points the codec stack references are diagnostic only */
s32 smi_debug_bus_hang_detect(bool is_wait, const char *user)
{
	return 0;
}
EXPORT_SYMBOL_GPL(smi_debug_bus_hang_detect);

s32 smi_sysram_enable(const u32 id, const bool enable, const char *user)
{
	return 0;
}
EXPORT_SYMBOL_GPL(smi_sysram_enable);

bool smi_mm_first_get(void)
{
	return false;
}
EXPORT_SYMBOL_GPL(smi_mm_first_get);

module_init(a3_smi_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MT6771 SMI LARB enable (vendor tables)");
