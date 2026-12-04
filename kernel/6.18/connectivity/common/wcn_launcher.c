// SPDX-License-Identifier: GPL-2.0
/*
 * In-kernel stand-in for the stock Android wmt_loader + wmt_launcher.
 *
 * On stock the WMT driver is driven by two vendor daemons:
 *   wmt_loader:   /dev/wmtdetect COMBO_IOCTL_GET_SOC_CHIP_ID, then
 *                 COMBO_IOCTL_SET_CHIP_ID with that ID (no external combo
 *                 chip), then COMBO_IOCTL_DO_MODULE_INIT, which in
 *                 kernel-object mode runs mtk_wcn_common_drv_init().
 *   wmt_launcher: /dev/stpwmt WMT_IOCTL_SET_STP_MODE (BTIF full mode, FM over
 *                 the common interface), then answers the WMT core's
 *                 "srh_patch" request with WMT_IOCTL_SET_PATCH_NUM /
 *                 WMT_IOCTL_SET_PATCH_INFO and writes "ok".
 * This file does the same from the WMT module itself. The MT6771 core issues
 * only "srh_patch" (srh_rom_patch is MT6765/MT6761 only; open_stp/close_stp
 * and baud_* are UART-only).
 *
 * Patch list: the stock vendor/firmware ROMv4 patches for chip 0x0788.
 * Download order and patch count come from header byte 24
 * ((count << 4) | seq); the RAM address bytes are 0 + header bytes 25..27
 * (the launcher's rule as seen on the MT6797 trace, same header layout).
 * The WMT core loads each file by this name with request_firmware().
 */

#include <linux/firmware.h>
#include <linux/kthread.h>
#include <linux/slab.h>
#include <linux/stddef.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include "osal_typedef.h"
#include "osal.h"
#include "wmt_dev.h"
#include "wmt_core.h"
#include "wmt_lib.h"
#include "wcn_launcher.h"
#include "wmt_detect.h"
#include "wmt_plat.h"
#include "mtk_wcn_cmb_stub.h"

/* [A3] Runtime tune block, defaults first so a missing file changes nothing. */
A3_TUNE g_a3_tune = {
	.patch_strip = 0,
	.skip_mcuclk4 = 1,
	.reset_mode = 2,
	.stp_resync = 1,
	.launcher_pwr_on = 0,
	.patch_count = 0,
	.quiet_ms = 0,
	.per_patch_reset = 1,
	.settle_ms = 0,
	.stp_full_mode = 1,
	.reassert_full = 0,
	.wait_last_evt = 0,
	.rx_timeout_assert = 0,
	.table_retries = 0,
	.clear_assert_flag = 1,
	.skip_patch = 0,
	.clear_assert_state = 1,
	.psm_enable = 0,
	.loaded = 0,
};

#define A3_TUNE_FILE "A3_WMT.conf"

static int a3_tune_key(const char *key)
{
	if (!strcmp(key, "patch_strip"))
		return offsetof(A3_TUNE, patch_strip) / sizeof(int);
	if (!strcmp(key, "skip_mcuclk4"))
		return offsetof(A3_TUNE, skip_mcuclk4) / sizeof(int);
	if (!strcmp(key, "reset_mode"))
		return offsetof(A3_TUNE, reset_mode) / sizeof(int);
	if (!strcmp(key, "stp_resync"))
		return offsetof(A3_TUNE, stp_resync) / sizeof(int);
	if (!strcmp(key, "launcher_pwr_on"))
		return offsetof(A3_TUNE, launcher_pwr_on) / sizeof(int);
	if (!strcmp(key, "patch_count"))
		return offsetof(A3_TUNE, patch_count) / sizeof(int);
	if (!strcmp(key, "quiet_ms"))
		return offsetof(A3_TUNE, quiet_ms) / sizeof(int);
	if (!strcmp(key, "per_patch_reset"))
		return offsetof(A3_TUNE, per_patch_reset) / sizeof(int);
	if (!strcmp(key, "settle_ms"))
		return offsetof(A3_TUNE, settle_ms) / sizeof(int);
	if (!strcmp(key, "stp_full_mode"))
		return offsetof(A3_TUNE, stp_full_mode) / sizeof(int);
	if (!strcmp(key, "reassert_full"))
		return offsetof(A3_TUNE, reassert_full) / sizeof(int);
	if (!strcmp(key, "wait_last_evt"))
		return offsetof(A3_TUNE, wait_last_evt) / sizeof(int);
	if (!strcmp(key, "rx_timeout_assert"))
		return offsetof(A3_TUNE, rx_timeout_assert) / sizeof(int);
	if (!strcmp(key, "table_retries"))
		return offsetof(A3_TUNE, table_retries) / sizeof(int);
	if (!strcmp(key, "clear_assert_flag"))
		return offsetof(A3_TUNE, clear_assert_flag) / sizeof(int);
	if (!strcmp(key, "skip_patch"))
		return offsetof(A3_TUNE, skip_patch) / sizeof(int);
	if (!strcmp(key, "clear_assert_state"))
		return offsetof(A3_TUNE, clear_assert_state) / sizeof(int);
	if (!strcmp(key, "psm_enable"))
		return offsetof(A3_TUNE, psm_enable) / sizeof(int);
	return -1;
}

/*
 * [A3] Clear the firmware assert flag that the previous boot left in EMI.
 *
 * stp_core.c: mtk_wcn_stp_assert_timeout_handle() reads that flag and, when it is set, treats
 * the situation as a pending core dump ("EMI assert flag was set. To do coredump"), saves the
 * STP context and queues the dump worker. The flag lives in the CONSYS EMI window at
 * EXP_APMEM_CTRL_ASSERT_FLAG (0x100), and EMI is explicitly documented to survive a CONSYS
 * power cycle - so ONE failed bring-up leaves the flag set for every boot after it.
 *
 * The device log shows the consequence: the first line of this boot is
 *   mtk_wcn_stp_assert_timeout_handle: EMI assert flag was set. To do coredump.
 * followed by "assert flag stuck, letting opId(3) through" and coredump:2 in the driver state.
 * Every command is then filtered through a coredump state the driver only has because of a
 * crash that happened in an earlier session.
 *
 * Clearing it at load means each boot starts from the chip's real state.
 */
/*
 * [A3] Re-read the tune file. Called on every CONSYS power-on so a configuration experiment
 * needs no reboot:
 *
 *     echo 0 > /dev/wmtWifi      # func_off -> CONSYS powers down
 *     vi /lib/firmware/A3_WMT.conf
 *     echo 1 > /dev/wmtWifi      # func_on  -> sw_init re-reads and re-delivers
 *
 * Only the run-time tune is re-read this way. WMT_SOC.cfg is parsed once by wmt_conf init at
 * module load, so co_clock_flag still needs a real reboot.
 */
void a3_tune_reload(void)
{
	g_a3_tune.loaded = 0;
	a3_tune_load();
}

static void a3_clear_emi_assert_flag(void)
{
	UINT32 flag = 0xffffffff;
	INT32 ret;

	/* EXP_APMEM_CTRL_ASSERT_FLAG in platform/include/mtk_wcn_consys_hw.h */
	ret = wmt_plat_get_dump_info(0x100);
	if (ret >= 0)
		flag = (UINT32)ret;

	pr_info("wcn-launcher: EMI assert flag at +0x100 = 0x%08x\n", flag);

	if (!g_a3_tune.clear_assert_flag) {
		pr_info("wcn-launcher: clear_assert_flag=0, leaving it\n");
		return;
	}

	if (wmt_plat_write_emi_l(0x100, 0))
		pr_warn("wcn-launcher: could not clear the EMI assert flag\n");
	else
		pr_info("wcn-launcher: EMI assert flag cleared\n");
}

void a3_tune_load(void)
{
	const struct firmware *fw = NULL;
	char *buf;
	int *slots = (int *)&g_a3_tune;
	int ret;

	if (g_a3_tune.loaded)
		return;
	g_a3_tune.loaded = 1;

	ret = request_firmware(&fw, A3_TUNE_FILE, NULL);
	if (ret || !fw) {
		pr_info("wcn-launcher: no %s, using compiled defaults\n", A3_TUNE_FILE);
		return;
	}

	buf = kmalloc(fw->size + 1, GFP_KERNEL);
	if (!buf) {
		release_firmware(fw);
		return;
	}
	memcpy(buf, fw->data, fw->size);
	buf[fw->size] = '\0';

	/*
	 * Walk the lines by hand: the kernel has no strtok_r here, and the format is trivial -
	 * key=value, one per line, '#' lines ignored because a key never starts with '#'.
	 */
	{
		char *p = buf;

		while (*p) {
			char *eol = strchr(p, '\n');
			char *cr, *eq;
			int idx, val;

			if (eol)
				*eol = '\0';
			cr = strchr(p, '\r');
			if (cr)
				*cr = '\0';

			if (*p == '#')
				eq = NULL;
			else
				eq = strchr(p, '=');
			if (eq) {
				*eq = '\0';
				idx = a3_tune_key(p);
				if (idx < 0)
					pr_info("wcn-launcher: %s: unknown key %s\n", A3_TUNE_FILE, p);
				else if (!kstrtoint(eq + 1, 0, &val)) {
					slots[idx] = val;
					pr_info("wcn-launcher: %s: %s = %d\n", A3_TUNE_FILE, p, val);
				}
			}

			if (!eol)
				break;
			p = eol + 1;
		}
	}

	kfree(buf);
	release_firmware(fw);
	pr_info("wcn-launcher: tune: strip=%d skip_mcuclk4=%d reset_mode=%d stp_resync=%d pwr_on=%d count=%d quiet=%d perreset=%d settle=%d stpfull=%d reassert=%d lastevt=%d rxassert=%d retries=%d clearassert=%d skippatch=%d clearastate=%d psm=%d\n",
		g_a3_tune.patch_strip, g_a3_tune.skip_mcuclk4, g_a3_tune.reset_mode,
		g_a3_tune.stp_resync, g_a3_tune.launcher_pwr_on, g_a3_tune.patch_count,
		g_a3_tune.quiet_ms, g_a3_tune.per_patch_reset, g_a3_tune.settle_ms,
		g_a3_tune.stp_full_mode, g_a3_tune.reassert_full, g_a3_tune.wait_last_evt,
		g_a3_tune.rx_timeout_assert, g_a3_tune.table_retries, g_a3_tune.clear_assert_flag,
		g_a3_tune.skip_patch, g_a3_tune.clear_assert_state, g_a3_tune.psm_enable);
}

extern UINT32 hif_info;	/* wmt_dev.c, set once the STP mode is configured */

static const char *const wcn_patches[] = {
	"ROMv4_be_patch_1_0_hdr.bin",
	"ROMv4_be_patch_1_1_hdr.bin",
};

static P_WMT_PATCH_INFO wcn_patch_info;
static struct task_struct *wcn_launcher_task;

/* Body of the stock WMT_IOCTL_SET_STP_MODE handler (wmt_dev.c). */
static INT32 wcn_set_stp_mode(ULONG arg)
{
	P_OSAL_OP pOp;
	P_WMT_HIF_CONF pHif;
	INT32 iRet;

	if (hif_info == 1)
		return 0;

	iRet = wmt_lib_set_hif(arg);
	if (iRet) {
		pr_err("wcn-launcher: wmt_lib_set_hif(0x%lx) fail %d\n", arg, iRet);
		return iRet;
	}
	pOp = wmt_lib_get_free_op();
	if (!pOp) {
		pr_err("wcn-launcher: no free op\n");
		return -ENOMEM;
	}
	pOp->op.opId = WMT_OPID_HIF_CONF;
	pHif = wmt_lib_get_hif();
	osal_memcpy(&pOp->op.au4OpData[0], pHif, sizeof(WMT_HIF_CONF));
	pOp->op.u4InfoBit = WMT_OP_HIF_BIT;
	pOp->signal.timeoutValue = 0;
	if (wmt_lib_put_act_op(pOp) == MTK_WCN_BOOL_FALSE) {
		pr_err("wcn-launcher: WMT_OPID_HIF_CONF failed\n");
		return -EFAULT;
	}
	hif_info = 1;
	pr_info("wcn-launcher: STP mode 0x%lx set (BTIF full, FM common)\n", arg);

	/*
	 * [A3] Power the chip on here, at init - the vendor does exactly this on this device.
	 *
	 * Evidence, from the vendor image itself (/etc/init/init_connectivity.rc):
	 *
	 *   service wmt_launcher /vendor/bin/wmt_launcher -p /vendor/firmware/ -o 1
	 *
	 * and the launcher's own option text for -o: "Power on MTK WCN chip while boot up",
	 * which it implements as "create pwr on thread" (both strings are in the binary).
	 *
	 * So on stock the CONSYS power-on, the ROMv4 patch download and the whole WMT init run
	 * at boot, separately from any WiFi request. This port skipped that stage and let
	 * func_on(WIFI) do the power-on and the patching inside the very operation that then had
	 * to talk to the restarted MCU - which is why the WMT link was dead right after every
	 * patch, no matter how the reset was timed.
	 *
	 * Fire and forget: the WMT core runs the op on its own thread and logs the result.
	 */
	if (g_a3_tune.launcher_pwr_on) {
		P_OSAL_OP pwrOp = wmt_lib_get_free_op();

		if (!pwrOp) {
			pr_err("wcn-launcher: no free op for WMT_OPID_PWR_ON\n");
		} else {
			pwrOp->op.opId = WMT_OPID_PWR_ON;
			pwrOp->op.u4InfoBit = WMT_OP_HIF_BIT;
			pwrOp->signal.timeoutValue = 0;
			if (wmt_lib_put_act_op(pwrOp) == MTK_WCN_BOOL_FALSE)
				pr_err("wcn-launcher: WMT_OPID_PWR_ON failed\n");
			else
				pr_info("wcn-launcher: WMT_OPID_PWR_ON issued (stock -o 1: CONSYS + ROM patch at boot)\n");
		}
	} else {
	/*
	 * [A3] No power-on from the launcher, matching the same-SoC port that works.
	 *
	 * Its in-kernel stand-in for wmt_loader/wmt_launcher does exactly four things: set the SoC
	 * chip id, run the common driver init, answer "srh_patch", and set the STP mode. It never
	 * raises WMT_OPID_PWR_ON at boot, so the first power-on happens inside func_on(WIFI) when
	 * userspace asks for Wi-Fi - one power-on, one patch download, one owner.
	 *
	 * Issuing it here as well creates the state this port kept tripping over: a power-on that
	 * cannot finish leaves DRV_STS_POWER_ON set, and the later func_on then gets
	 * "already powered on" (-1) and gives up before the probe is even queued.
	 */
	pr_info("wcn-launcher: no boot-time power-on (launcher_pwr_on=0, as the working port)\n");
	}
	return 0;
}

static INT32 wcn_srh_patch(VOID)
{
	const UINT32 n = ARRAY_SIZE(wcn_patches);
	P_WMT_PATCH_INFO info;
	const struct firmware *fw;
	UINT32 i, cnt, seq;
	INT32 ret;

	info = kcalloc(n, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	for (i = 0; i < n; i++) {
		ret = request_firmware(&fw, wcn_patches[i], NULL);
		if (ret) {
			pr_err("wcn-launcher: %s: request_firmware %d\n", wcn_patches[i], ret);
			goto fail;
		}
		if (fw->size < sizeof(WMT_PATCH)) {
			pr_err("wcn-launcher: %s too small (%zu)\n", wcn_patches[i], fw->size);
			release_firmware(fw);
			ret = -EINVAL;
			goto fail;
		}
		cnt = fw->data[24] >> 4;
		seq = fw->data[24] & 0xf;
		if (cnt != n || seq == 0 || seq > n || info[seq - 1].dowloadSeq) {
			pr_err("wcn-launcher: %s: header byte 24 = 0x%02x (count %u seq %u), expected %u patches\n",
			       wcn_patches[i], fw->data[24], cnt, seq, n);
			release_firmware(fw);
			ret = -EINVAL;
			goto fail;
		}
		info[seq - 1].dowloadSeq = seq;
		/*
		 * The target address is the 4 bytes at offset 0x18 of a patch header, with
		 * the low byte cleared. Reference: hataketsu/redmi9-lancelot-mainline
		 * src/wmt_loader.c, read_patch_addr() reads offset 0x18 and then does
		 * info.addRess[0] = 0, because that low byte encodes sequence/type rather
		 * than an address bit - on that board all four patch files end in 0x11 while
		 * pointing at four different targets. Ours are 0x21 and 0x22, i.e.
		 * (count << 4 | seq), which is also the nibble pair read just above.
		 *
		 * Do NOT byte-swap: the vendor wmt_launcher reads the field straight from
		 * the file ("read patch info:0x%02x,..." against raw header bytes) and the
		 * kernel hands addressByte[0..3] to the command unchanged.
		 */
#if A3_FORCE_SINGLE_PATCH_TAG
		/* [A3] declare a complete single-patch set: count 1, seq 1 */
		info[seq - 1].addRess[0] = 0x11;
#elif A3_T1100_PATCH_MODE && A3_KEEP_ADDR_LOW_BYTE
		info[seq - 1].addRess[0] = fw->data[24];
#else
		info[seq - 1].addRess[0] = 0;
#endif
		info[seq - 1].addRess[1] = fw->data[25];
		info[seq - 1].addRess[2] = fw->data[26];
		info[seq - 1].addRess[3] = fw->data[27];
		strscpy(info[seq - 1].patchName, wcn_patches[i], sizeof(info[seq - 1].patchName));
		pr_info("wcn-launcher: %s seq %u address %02x %02x %02x %02x (%zu bytes)\n",
			wcn_patches[i], seq, info[seq - 1].addRess[0], info[seq - 1].addRess[1],
			info[seq - 1].addRess[2], info[seq - 1].addRess[3], fw->size);
		release_firmware(fw);
	}

	kfree(wcn_patch_info);
	wcn_patch_info = info;
	wmt_lib_set_patch_num(n);		/* WMT_IOCTL_SET_PATCH_NUM */
	wmt_lib_set_patch_info(wcn_patch_info);	/* WMT_IOCTL_SET_PATCH_INFO, all set */
	return 0;
fail:
	kfree(info);
	return ret;
}

static int wcn_launcher_thread(void *unused)
{
	P_OSAL_EVENT ev = wmt_lib_get_cmd_event();

	while (!kthread_should_stop()) {
		PUINT8 cmd;
		INT32 ret;

		ret = wait_event_interruptible(ev->waitQueue,
					       kthread_should_stop() ||
					       wmt_lib_get_cmd_status() == MTK_WCN_BOOL_TRUE);
		if (kthread_should_stop())
			break;
		if (ret < 0)
			continue;

		cmd = wmt_lib_get_cmd();	/* takes the command, as WMT_read() does */
		if (!cmd)
			continue;
		if (!strcmp(cmd, "srh_patch")) {
			ret = wcn_srh_patch();
		} else {
			pr_warn("wcn-launcher: unsupported request '%s'\n", cmd);
			ret = -EINVAL;
		}
		/* as WMT_write(): "ok" -> 0, anything else -> -1 */
		wmt_lib_trigger_cmd_signal(ret ? -1 : 0);
	}
	return 0;
}

INT32 wcn_launcher_start(VOID)
{
	UINT32 chipid;
	INT32 ret;

	a3_tune_load();

	/*
	 * [A3] Print every switch that changes behaviour, at boot, so any log can be checked against
	 * the configuration it claims to be. One round was wasted because a leftover
	 * A3_FORCE_SINGLE_PATCH_TAG was still 1 and nothing in the log said so.
	 */
	pr_info("wcn-launcher: A3 switches: T1100_PATCH_MODE=%d ONE_PATCH=%d KEEP_ADDR_LOW=%d FORCE_TAG_11=%d"
		" RESET_AFTER_PATCH=%d STP_RESYNC_AFTER_PATCH=%d SUPPRESS_STP_RST=%d ASSERT_BYPASS=%d EARLY_MEM_DUMP=%d"
		" POST_PATCH_BEST_EFFORT=%d\n",
		A3_T1100_PATCH_MODE, A3_T1100_ONE_PATCH, A3_KEEP_ADDR_LOW_BYTE,
		A3_FORCE_SINGLE_PATCH_TAG, A3_RESET_AFTER_PATCH_SET, A3_STP_RESYNC_AFTER_PATCH,
		A3_SUPPRESS_STP_RST, A3_ASSERT_FLAG_BYPASS, A3_EARLY_MEM_DUMP,
		A3_POST_PATCH_BEST_EFFORT);

	/* wmt_loader: COMBO_IOCTL_GET_SOC_CHIP_ID + COMBO_IOCTL_SET_CHIP_ID */
	chipid = wmt_plat_get_soc_chipid();
	mtk_wcn_wmt_set_chipid(chipid);
	wmt_detect_set_chip_type(chipid);

	/* wmt_loader: COMBO_IOCTL_DO_MODULE_INIT (kernel-object mode) */
	ret = mtk_wcn_common_drv_init();
	a3_clear_emi_assert_flag();
	if (ret) {
		pr_err("wcn-launcher: common driver init failed %d\n", ret);
		return ret;
	}

	wcn_launcher_task = kthread_run(wcn_launcher_thread, NULL, "wcn_launcher");
	if (IS_ERR(wcn_launcher_task)) {
		ret = PTR_ERR(wcn_launcher_task);
		wcn_launcher_task = NULL;
		pr_err("wcn-launcher: thread failed %d\n", ret);
		return ret;
	}

	/* wmt_launcher: WMT_IOCTL_SET_STP_MODE */
	return wcn_set_stp_mode((WMT_FM_COMM << 4) | STP_BTIF_FULL);
}

VOID wcn_launcher_stop(VOID)
{
	if (wcn_launcher_task) {
		kthread_stop(wcn_launcher_task);
		wcn_launcher_task = NULL;
	}
	kfree(wcn_patch_info);
	wcn_patch_info = NULL;
}
