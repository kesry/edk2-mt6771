/*
* Copyright (C) 2011-2014 MediaTek Inc.
*
* This program is free software: you can redistribute it and/or modify it under the terms of the
* GNU General Public License version 2 as published by the Free Software Foundation.
*
* This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
* without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
* See the GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License along with this program.
* If not, see <http://www.gnu.org/licenses/>.
*/

/*! \file
*    \brief  Declaration of library functions
*
*    Any definitions in this file will be shared among GLUE Layer and internal Driver Stack.
*/

/*******************************************************************************
*                         C O M P I L E R   F L A G S
********************************************************************************
*/

/*******************************************************************************
*                                 M A C R O S
********************************************************************************
*/
#ifdef DFT_TAG
#undef DFT_TAG
#endif
#define DFT_TAG         "[WMT-IC]"
#define CFG_IC_SOC 1

/*******************************************************************************
*                    E X T E R N A L   R E F E R E N C E S
********************************************************************************
*/
#include "osal_typedef.h"
#include "wmt_ic.h"
#include "wmt_core.h"
#include "wmt_lib.h"
#include "stp_core.h"
#include "mtk_wcn_consys_hw.h"

/* [A3] defined in wcn_launcher.c (same module): re-read the tune file. */
extern void a3_tune_reload(void);
#include "wmt_step.h"

/*******************************************************************************
*                              C O N S T A N T S
********************************************************************************
*/

#define DEFAULT_PATCH_FRAG_SIZE (1000)

/*
 * [A3] Experiment switch, ON for this build - never tested before.
 *
 * The last fragment is the only one that differs from the other 314: 94 bytes of
 * data, 79 bytes on the wire, FRAG_LAST. Every other fragment carries 1005 bytes
 * and is acknowledged with a WMT packet; the last one is not, and the chip then
 * hangs (consys_hang_debug_info runs) and the driver times out.
 *
 * With 1 the patch body is zero-filled up to a whole DEFAULT_PATCH_FRAG_SIZE, so
 * every fragment is 1005 bytes on the wire and only the FRAG_LAST flag marks the
 * end. If the ROM wants uniform fragments, this is the fix; if it still hangs,
 * fragment size is not the discriminator and this must go back to 0.
 */
#define A3_PAD_PATCH_TO_FRAG 0

/*
 * [A3] Experiment switch, ON for this build.
 *
 * The MT6771 ROM acknowledges fragments 0..313 and then goes silent on the last
 * one. Measured with the STP packet dump: every mid fragment comes back as a
 * 4-byte BTIF frame followed by "ad 40 05 xx", i.e. a 5-byte WMT packet; the last
 * one gets only the BTIF frame "84 00 00 84" and then the 2 s RX timeout fires in
 * mtk_wcn_soc_normal_patch_dwn().
 *
 * The vendor code (Android 11 in /workspace/test/vg3, and the older cosmo tree)
 * waits for WMT_PATCH_EVT after every fragment without exception, and every byte
 * of that path - constants, command templates, ROMv4 address bytes, init tables,
 * firmware files - matches what we run. So the remaining explanation is that this
 * ROM does not answer the last fragment: it starts executing the patch instead.
 *
 * With 1, the last fragment is sent and not awaited. The experiment is honest
 * either way: if init_table_3 and the second patch then run normally, the last
 * fragment was fine all along. If they fail, the ROM really did reject it and the
 * problem is in the data, not in the ack.
 */
#define A3_NO_EVT_ON_LAST_FRAG 1

/*
 * [A3] 1 = do not send set_mcuclk_table_4 after the patch set.
 *
 * It is the first WMT command after the patches and the first one that fails. The reference port
 * names it as the first thing to bypass (their 84.4): stock runs the same step and keeps its MCIF,
 * so the step itself may not be the cause - but skipping it is the cheapest way to learn whether
 * the MCU dies on it or before it.
 */
#ifndef A3_SKIP_MCUCLK4
#define A3_SKIP_MCUCLK4 1
#endif

/*
 * [A3] Experiment switch: continue past a failed RF calibration.
 *
 * Calibration is currently the last step that fails (patch download and the WMT
 * reset both pass now). Failing here costs the whole power-on, so there is no way to
 * see whether WiFi firmware download, /dev/wmtWifi and wlan0 would work without it.
 *
 * This does not fake success: it logs loudly, still powers the paldo rails down the
 * same way, and lets sw_init continue. A WiFi that comes up this way is uncalibrated
 * (RF power/frequency response is not trimmed) - good enough to prove the rest of the
 * path and to compare against, not good enough to ship.
 */
#define A3_SKIP_RF_CALIBRATION 1

/*
 * [A3] Experiment switch, off by default.
 *
 * When 1, mtk_wcn_soc_sw_init() skips the ROM patch download entirely and goes
 * straight to init_table_3 ("WMT reset"), which is exactly what the
 * non-multi-patch build of this function already does - see the #else branch
 * below, whose comment reads "If patch download fail, we just ignore this error
 * and let chip init process goes on".
 *
 * Why: the MT6771 ROM never acknowledges the LAST fragment of the first patch
 * ("read WMT_PATCH_EVT length(5, 0) fail(-1) frag(314, 74)"), and every detail of
 * the download path has been checked against the Android 11 vendor source in
 * /workspace/test/vg3 and found identical. Running without the patch answers a
 * different, more useful question: does WLAN come up on this chip without it?
 * If it does, the patch is not on the critical path and WiFi can ship first.
 */
#define A3_SKIP_ROM_PATCH_DWN 0
/*
 * [A3] Treat the WMT reset that follows the ROM patch as best effort.
 *
 * With the patch body finally correct and the last fragment carrying the vendor flag
 * 0x3, the ROM acknowledges the download and starts executing the patch:

 *   [A3] last fragment 314/314: flag 0x03, 72 bytes
 *   [A3] patch done: cpupcr 0x60272b08 -> 0x6037ee5c (MCU executing)
 *
 * and then the very next step fails:
 *
 *   mtk_wcn_soc_sw_init(1371): init_table_3 fail(-1)
 *   wmt_core_stp_init(897): sw_init fail:-8
 *   opfunc_pwr_on(1169): wmt_core_stp_init fail (-10)
 *
 * init_table_3 is the WMT_RESET_CMD table. It used to pass only because the MCU never
 * left the ROM download loop, where the reset is answered; now that the patched code
 * runs, the event no longer arrives. The t1100-ubuntu port hit the same thing and made
 * the reset best effort - send it, log whether an EVT came back, continue either way
 * ("WMT_RESET_CMD - best-effort: send, if no EVT log it and continue (iRet = 0), STP
 * stays open", their section 54.1).
 *
 * Nothing is faked: the log says the ack is missing, and every later step still has to
 * work on its own. If the reset really is required, the following coex/co-clock/
 * calibration steps will fail and say so.
 */
#define A3_RESET_BEST_EFFORT 1
/*
 * [A3] Do not abandon the power-on when a later patch cannot be downloaded.
 *
 * Measured after the previous change:
 *
 *   patch 0: skipping 50 header bytes, body 314072 bytes, first body word 0x60500096
 *   [A3] last fragment 314/314: flag 0x03, 72 bytes
 *   [A3] patch done: cpupcr 0x60272b08 -> 0x6037ee5c (MCU executing)
 *   mtk_wcn_soc_normal_patch_dwn(3018): wmt patch address EVT fail(-1),size(0)
 *   mtk_wcn_soc_sw_init(1390): patch dwn fail (-1),patch_index(1)
 *   wmt_core_stp_init(897): sw_init fail:-7
 *
 * The first patch is applied and the MCU runs it - which is exactly why the second one
 * cannot be delivered any more: the address command for patch 1 is a ROM command, and
 * the ROM is no longer what is executing. The 2000-jiffy RX timeout says the chip never
 * answered it. The t1100-ubuntu port recorded the same wall (their section 66.4: "with
 * one reset per set the second patch loads immediately ... but 1_0 download -> -1").
 *
 * So a failed patch beyond index 0 is logged and skipped instead of failing sw_init:
 * the first patch is the larger of the two and is already running, and everything after
 * this point - coex, co-clock, calibration, the WLAN probe - can still be measured. If
 * the chip needs the second patch, the following steps will fail on their own and name
 * themselves; nothing here pretends the download succeeded.
 */
#define A3_PATCH_BEST_EFFORT 1
/*
 * [A3] Deliver every ROM patch before the MCU is allowed to run any of them.
 *
 * Measured: with the last fragment of patch 0 flagged 0x3 the MCU jumps into the patch as
 * soon as it lands, and then nothing works any more - every later WMT command times out
 * (set_mcuclk_table_4, set_chipid_script, set_wifi_ext_component_table,
 * bt_tssi_from_wifi_table, init_coex all fail with -1) and even the patch-1 address
 * command is ignored, because opening a download window is a ROM operation and the ROM is
 * no longer running.
 *
 * The reference port loads both patches and resets once per set (its "t1100_patch_reset_each=0"
 * and its working sequence "CONSYS + two ROMv4 patches over BTIF/STP"), which is the same
 * idea from the other side. So with this switch on:
 *
 *   - a non-final patch ends with flag 0x2 (middle), so the ROM keeps the download window
 *     open and accepts the next patch's address command;
 *   - init_table_3 is not interleaved between patches, it runs once after the loop;
 *   - only the final patch's last fragment carries 0x3, which is what lets the MCU leave
 *     the ROM with both patches already in EMI.
 */
#define A3_PATCH_ALL_AT_ONCE 0

/*
 * [A3] Stay quiet for a moment after the patch set has been handed over.
 *
 * The reference port's successful configuration is built around exactly this: its
 * t1100_quiet_ms=100 keeps MCIF/STP/register traffic away from the chip right after
 * power-on and after the patch, and its section 97 credits that quiet window - not a
 * protocol change - for the step that finally worked: "in that run WIFI_START went out
 * with seq=33 instead of seq=3 because the diagnostic dumps themselves drove MCIF
 * commands, and by the time of the start the MCU was already busy with them".
 *
 * Here every WMT command right after the patch goes unanswered while the chip is
 * demonstrably alive. So: no STP, no register reads, no logging for A3_QUIET_MS after the
 * last patch, then resync STP and continue.
 */
#define A3_QUIET_AFTER_PATCH 1
#define A3_QUIET_MS 150
/*
 * [A3] Finish power-on even when the post-patch WMT commands go unanswered.
 *
 * Measured with both patches delivered (last fragment of the second one flagged 0x03):
 *
 *   patch dwn:0 frag(230, 284) ok
 *   [A3] patch done: cpupcr 0x00001170 -> 0x00001170 (MCU idle in ROM)
 *   [A3] init_table_3 (WMT reset) got no ack (-1), continuing best-effort
 *   set_mcuclk_table_4 fail(-1)
 *   set_chipid_script fail(-1)
 *   set_wifi_ext_component_table fail(-1)
 *   bt_tssi_from_wifi_table fail(-1)
 *   init_coex fail(-1)
 *   wmt_core_stp_init(897): sw_init fail:-10
 *
 * Every one of those is a WMT/STP command, and the MCU stops answering them once the patch
 * set has been handed over. What matters for WiFi is a different channel: the WLAN driver
 * speaks to the firmware over MCIF on the HIF registers (0x180f0000 and the CQDMA engine),
 * not over WMT. sw_init returning an error only prevents func_on and therefore the probe -
 * the probe itself has never needed a healthy WMT link.
 *
 * So after the patch stage the remaining init steps are logged and allowed to fail. This is
 * the same trade the reference port made: its working bring-up walks past a pile of failed
 * WMT steps and the radio still comes up (their section 86).
 *
 * Clearly marked, so no later reader mistakes a broken WMT link for a working one.
 */
#ifndef A3_POST_PATCH_BEST_EFFORT
#define A3_POST_PATCH_BEST_EFFORT 1
#endif

/* Set by the patch loop in mtk_wcn_soc_sw_init(): is the patch being sent the final one?
 * UINT8/1 rather than BOOLEAN/TRUE: those types are not in scope this early in the file
 * (build #592 failed on exactly that).
 */
static UINT8 g_a3_patch_is_last = 1;
#define WMT_PATCH_FRAG_1ST (0x1)
#define WMT_PATCH_FRAG_MID (0x2)
#define WMT_PATCH_FRAG_LAST (0x3)
/*
 * [A3] Experiment switch.
 *
 * Measured: fragments flagged 0x1 and 0x2 are acknowledged, the one flagged 0x3 is
 * not, and the host then forces a coredump and assert. Zero-filling the body so the
 * last fragment has exactly the same 1005 bytes on the wire changed nothing, so it is
 * the flag value itself that the ROM rejects, not the shape of the fragment.
 *
 * If this ROM numbers its fragment flags from zero (first 0, middle 1, last 2), then
 * 0x1 and 0x2 are in range and 0x3 is out of range - which is exactly the observed
 * pattern. With this set to 1 the last fragment goes out as 0x2 instead of 0x3.
 *
 * CONFIRMED on device (run544): with 0x2 the last fragment is acknowledged, both ROM
 * patches download (patch dwn:0 frag(315, 94) ok and frag(230, 306) ok) and
 * init_table_3 / WMT reset succeeds. Keep this at 1; the vendor constants below are
 * wrong for this ROM.
 */
/*
 * [A3] Back to the vendor's last-fragment flag.
 *
 * This was 1 for a long time, which sends the last fragment as 0x2 instead of 0x3,
 * because with 0x3 the ROM never answered WMT_PATCH_EVT. That measurement was taken
 * while the patch body being sent was wrong: the kernel stripped sizeof(WMT_PATCH) = 28
 * bytes and shipped the header itself, so the last fragment contained garbage and the
 * ROM had every reason to stay silent. With the body fixed (see the hdrLen comment in
 * mtk_wcn_soc_patch_dwn: 48 + 2 bytes of header, first body word 0x60500096 confirmed
 * at EMI+0x78000 with devmem) the vendor value is the one to try - the ROM has to be
 * told the download is complete, otherwise it never jumps into the patch.
 */
#define A3_LAST_FRAG_FLAG 0

#define A3_LAST_FRAG_FLAG_VALUE (A3_LAST_FRAG_FLAG ? 0x2 : WMT_PATCH_FRAG_LAST)

#define CFG_CHECK_WMT_RESULT (1)
/* BT Port 2 Feature. this command does not need
 *  after coex command is downconfirmed by LC,
 */
#define CFG_WMT_BT_PORT2 (0)

#define CFG_SET_OPT_REG (0)
#define CFG_WMT_I2S_DBGUART_SUPPORT (0)
#define CFG_SET_OPT_REG_SWLA (0)
#define CFG_SET_OPT_REG_MCUCLK (0)
#define CFG_SET_OPT_REG_MCUIRQ (0)

#define CFG_SUBSYS_COEX_NEED 0

#define CFG_WMT_COREDUMP_ENABLE 0

#define CFG_WMT_MULTI_PATCH (1)

#define CFG_WMT_CRYSTAL_TIMING_SET (0)

#define CFG_WMT_SDIO_DRIVING_SET (0)

#define CFG_WMT_UART_HIF_USE (0)

#define CFG_WMT_WIFI_5G_SUPPORT (1)

#define CFG_WMT_PATCH_DL_OPTM (1)
#if CFG_WMT_LTE_COEX_HANDLING
#define CFG_WMT_FILTER_MODE_SETTING (1)
#else
#define CFG_WMT_FILTER_MODE_SETTING (0)
#endif
/* #define MTK_WCN_CMB_MERGE_INTERFACE_SUPPORT (0) */

#define CFG_WMT_POWER_ON_DLM  (1)
/*******************************************************************************
*                             D A T A   T Y P E S
********************************************************************************
*/

/*******************************************************************************
*                           P R I V A T E   D A T A
********************************************************************************
*/

static UINT8 gFullPatchName[NAME_MAX + 1];
static const WMT_IC_INFO_S *gp_soc_info;
static WMT_PATCH gp_soc_patch_info;
static WMT_CO_CLOCK gCoClockEn = WMT_CO_CLOCK_DIS;
#if 0
static UINT8 WMT_WAKEUP_DIS_GATE_CMD[] = { 0x1, 0x3, 0x01, 0x00, 0x04 };
static UINT8 WMT_WAKEUP_DIS_GATE_EVT[] = { 0x2, 0x3, 0x02, 0x0, 0x0, 0x04 };

static UINT8 WMT_WAKEUP_EN_GATE_CMD[] = { 0x1, 0x3, 0x01, 0x00, 0x05 };
static UINT8 WMT_WAKEUP_EN_GATE_EVT[] = { 0x2, 0x3, 0x02, 0x0, 0x0, 0x05 };
#endif

#if CFG_WMT_UART_HIF_USE
static UINT8 WMT_QUERY_BAUD_CMD[] = { 0x01, 0x04, 0x01, 0x00, 0x02 };
static UINT8 WMT_QUERY_BAUD_EVT_115200[] = { 0x02, 0x04, 0x06, 0x00, 0x00, 0x02, 0x00, 0xC2, 0x01, 0x00 };
static UINT8 WMT_QUERY_BAUD_EVT_X[] = { 0x02, 0x04, 0x06, 0x00, 0x00, 0x02, 0xAA, 0xAA, 0xAA, 0xBB };
static UINT8 WMT_SET_BAUD_CMD_X[] = { 0x01, 0x04, 0x05, 0x00, 0x01, 0xAA, 0xAA, 0xAA, 0xBB };
static UINT8 WMT_SET_BAUD_EVT[] = { 0x02, 0x04, 0x02, 0x00, 0x00, 0x01 };
static UINT8 WMT_SET_WAKEUP_WAKE_CMD_RAW[] = { 0xFF };
static UINT8 WMT_SET_WAKEUP_WAKE_EVT[] = { 0x02, 0x03, 0x02, 0x00, 0x00, 0x03 };
#endif
static UINT8 WMT_QUERY_STP_CMD[] = { 0x01, 0x04, 0x01, 0x00, 0x04 };
static UINT8 WMT_QUERY_STP_EVT_DEFAULT[] = { 0x02, 0x04, 0x06, 0x00, 0x00, 0x04, 0x11, 0x00, 0x00, 0x00 };
static UINT8 WMT_QUERY_STP_EVT[] = { 0x02, 0x04, 0x06, 0x00, 0x00, 0x04, 0xDB, 0x0E, 0x68, 0x01 };
static UINT8 WMT_PATCH_CMD[] = { 0x01, 0x01, 0x00, 0x00, 0x00 };
static UINT8 WMT_PATCH_EVT[] = { 0x02, 0x01, 0x01, 0x00, 0x00 };
static UINT8 WMT_RESET_CMD[] = { 0x01, 0x07, 0x01, 0x00, 0x04 };
static UINT8 WMT_RESET_EVT[] = { 0x02, 0x07, 0x01, 0x00, 0x00 };

static UINT8 WMT_SET_CHIP_ID_CMD[] = { 0x01, 0x02, 0x05, 0x00, 0x11, 0x00, 0x00, 0x00, 0x00 };
static UINT8 WMT_SET_CHIP_ID_EVT[] = { 0x02, 0x02, 0x01, 0x00, 0x00};

#if CFG_WMT_BT_PORT2
static UINT8 WMT_BTP2_CMD[] = { 0x01, 0x10, 0x03, 0x00, 0x01, 0x03, 0x01 };
static UINT8 WMT_BTP2_EVT[] = { 0x02, 0x10, 0x01, 0x00, 0x00 };
#endif

static UINT8 WMT_QUERY_A_DIE_CMD[] = { 0x01, 0x02, 0x01, 0x00, 0x12 };
static UINT8 WMT_QUERY_A_DIE_EVT[] = { 0x02, 0x02, 0x05, 0x00, 0x00 };

/*soc patial patch address cmd & evt need firmware owner provide*/
#if CFG_WMT_MULTI_PATCH
static UINT8 WMT_PATCH_ADDRESS_CMD[] = {
		0x01, 0x08, 0x10, 0x00,
		0x01, 0x01, 0x00, 0x01,
		0x3c, 0x02, 0x09, 0x02,
		0x00, 0x00, 0x00, 0x00,
		0xff, 0xff, 0xff, 0xff
};
static UINT8 WMT_PATCH_ADDRESS_EVT[] = { 0x02, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x01 };

static UINT8 WMT_PATCH_P_ADDRESS_CMD[] = {
		0x01, 0x08, 0x10, 0x00,
		0x01, 0x01, 0x00, 0x01,
		0xc4, 0x04, 0x09, 0x02,
		0x00, 0x3f, 0x00, 0x01,
		0xff, 0xff, 0xff, 0xff
};
static UINT8 WMT_PATCH_P_ADDRESS_EVT[] = { 0x02, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x01 };

static UINT8 WMT_PATCH_PDA_CFG_CMD[] = {
		0x01, 0x01, 0x11, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00,	/*Target address*/
		0x00, 0x00, 0x00, 0x00,	/*Download size*/
		0x00, 0x00, 0x00, 0x00,	/*Scramble key*/
		0x2f, 0x02, 0x02, 0x00	/*Configuration*/
};
static UINT8 WMT_PATCH_PDA_CFG_EVT[] = { 0x02, 0x01, 0x01, 0x00, 0x00};

static UINT8 WMT_PATCH_ADDRESS_CMD_NEW[] = { 0x01, 0x01, 0x05, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00};

static UINT8 WMT_PATCH_ADDRESS_EVT_NEW[] = { 0x02, 0x01, 0x01, 0x00, 0x00};
#endif

/*coex cmd/evt++*/
static UINT8 WMT_COEX_SETTING_CONFIG_CMD[] = { 0x01, 0x10, 0x02, 0x00, 0x01, 0x00 };
static UINT8 WMT_COEX_SETTING_CONFIG_EVT[] = { 0x02, 0x10, 0x01, 0x00, 0x00 };

#if CFG_SUBSYS_COEX_NEED
static UINT8 WMT_BT_COEX_SETTING_CONFIG_CMD[] = { 0x01, 0x10, 0x0B,
	0x00, 0x02,
	0x00, 0x00, 0x00, 0x00,
	0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0xAA
};
static UINT8 WMT_BT_COEX_SETTING_CONFIG_EVT[] = { 0x02, 0x10, 0x01, 0x00, 0x00 };

static UINT8 WMT_WIFI_COEX_SETTING_CONFIG_CMD[] = { 0x01, 0x10, 0x0C,
	0x00, 0x03,
	0x00, 0x00, 0x00, 0x00, 0x00,
	0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0xAA
};
static UINT8 WMT_WIFI_COEX_SETTING_CONFIG_EVT[] = { 0x02, 0x10, 0x01, 0x00, 0x00 };

static UINT8 WMT_PTA_COEX_SETTING_CONFIG_CMD[] = { 0x01, 0x10, 0x0A,
	0x00, 0x04,
	0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xEE, 0xFF, 0xFF, 0xFE
};
static UINT8 WMT_PTA_COEX_SETTING_CONFIG_EVT[] = { 0x02, 0x10, 0x01, 0x00, 0x00 };

static UINT8 WMT_MISC_COEX_SETTING_CONFIG_CMD[] = { 0x01, 0x10, 0x09,
	0x00, 0x05,
	0xAA, 0xAA, 0xAA, 0xAA,
	0xBB, 0xBB, 0xBB, 0xBB
};
static UINT8 WMT_MISC_COEX_SETTING_CONFIG_EVT[] = { 0x02, 0x10, 0x01, 0x00, 0x00 };
#else
static UINT8 WMT_COEX_WIFI_PATH_CMD[] = { 0x01, 0x10, 0x03, 0x00, 0x1A, 0x0F, 0x00 };
static UINT8 WMT_COEX_WIFI_PATH_EVT[] = { 0x02, 0x10, 0x01, 0x00, 0x00 };

static UINT8 WMT_COEX_EXT_ELAN_GAIN_P1_CMD[] = { 0x01, 0x10, 0x12, 0x00, 0x1B, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
static UINT8 WMT_COEX_EXT_ELAN_GAIN_P1_EVT[] = { 0x02, 0x10, 0x01, 0x00, 0x00 };

static UINT8 WMT_COEX_EXT_EPA_MODE_CMD[] = { 0x01, 0x10, 0x02, 0x00, 0x1D, 0x00 };
static UINT8 WMT_COEX_EXT_EPA_MODE_EVT[] = { 0x02, 0x10, 0x01, 0x00, 0x00 };
#endif

static UINT8 WMT_EPA_SETTING_CONFIG_CMD[] = { 0x01, 0x02, 0x02, 0x00, 0x0E, 0x00 };
static UINT8 WMT_EPA_SETTING_CONFIG_EVT[] = { 0x02, 0x02, 0x01, 0x00, 0x00 };

static UINT8 WMT_EPA_ELNA_SETTING_CONFIG_EVT[] = { 0x02, 0x10, 0x01, 0x00, 0x00 };

/*coex cmd/evt--*/
static UINT8 WMT_SET_STP_CMD[] = { 0x01, 0x04, 0x05, 0x00, 0x03, 0xDB, 0x0E, 0x68, 0x01 };
static UINT8 WMT_SET_STP_EVT[] = { 0x02, 0x04, 0x02, 0x00, 0x00, 0x03 };
static UINT8 WMT_STRAP_CONF_CMD_FM_COMM[] = { 0x01, 0x05, 0x02, 0x00, 0x02, 0x02 };
static UINT8 WMT_STRAP_CONF_EVT[] = { 0x02, 0x05, 0x02, 0x00, 0x00, 0x02 };

#if 0
static UINT8 WMT_SET_OSC32K_BYPASS_CMD[] = { 0x01, 0x0A, 0x01, 0x00, 0x05 };
static UINT8 WMT_SET_OSC32K_BYPASS_EVT[] = { 0x02, 0x0A, 0x01, 0x00, 0x00 };
#endif

#if 0
/* to enable dump feature */
static UINT8 WMT_CORE_DUMP_EN_CMD[] = { 0x01, 0x0F, 0x02, 0x00, 0x03, 0x01 };
static UINT8 WMT_CORE_DUMP_EN_EVT[] = { 0x02, 0x0F, 0x01, 0x00, 0x00 };

/* to get system stack dump when f/w assert */
static UINT8 WMT_CORE_DUMP_LEVEL_01_CMD[] = { 0x1, 0x0F, 0x07, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
static UINT8 WMT_CORE_DUMP_LEVEL_01_EVT[] = { 0x2, 0x0F, 0x01, 0x00, 0x00 };

/* to get task and system stack dump when f/w assert */
static UINT8 WMT_CORE_DUMP_LEVEL_02_CMD[] = { 0x1, 0x0F, 0x07, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
static UINT8 WMT_CORE_DUMP_LEVEL_02_EVT[] = { 0x2, 0x0F, 0x01, 0x00, 0x00 };

/* to get bt related memory dump when f/w assert */
static UINT8 WMT_CORE_DUMP_LEVEL_03_CMD[] = { 0x1, 0x0F, 0x07, 0x00, 0x03, 0x00, 0x00, 0x09, 0xF0, 0x00, 0x0A };
static UINT8 WMT_CORE_DUMP_LEVEL_03_EVT[] = { 0x2, 0x0F, 0x01, 0x00, 0x00 };
#endif
/* to get full dump when f/w assert */
static UINT8 WMT_CORE_DUMP_LEVEL_04_CMD[] = { 0x1, 0x0F, 0x07, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
static UINT8 WMT_CORE_DUMP_LEVEL_04_EVT[] = { 0x2, 0x0F, 0x01, 0x00, 0x00 };

static UINT8 WMT_CORE_CO_CLOCK_CMD[] = { 0x1, 0x0A, 0x02, 0x00, 0x08, 0x03 };
static UINT8 WMT_CORE_CO_CLOCK_EVT[] = { 0x2, 0x0A, 0x01, 0x00, 0x00 };

static UINT8 WMT_CORE_START_RF_CALIBRATION_CMD[] = { 0x1, 0x14, 0x1, 0x00, 0x01 };
static UINT8 WMT_CORE_START_RF_CALIBRATION_EVT[] = { 0x2, 0x14, 0x02, 0x00, 0x00, 0x01 };

#if (MTK_WCN_CMB_MERGE_INTERFACE_SUPPORT)
static UINT8 WMT_SET_I2S_SLAVE_REG_CMD[] = { 0x01, 0x08, 0x10, 0x00	/*length */
	    , 0x01		/* op: w */
	    , 0x01		/*type: reg */
	    , 0x00		/*rev */
	    , 0x01		/*1 registers */
	    , 0x78, 0x00, 0x05, 0x80	/*addr:0x80050078 */
	    , 0x00, 0x00, 0x11, 0x01	/*value:0x11010000 */
	    , 0x00, 0x00, 0x77, 0x07	/*mask:0x07770000 */
};

static UINT8 WMT_SET_I2S_SLAVE_REG_EVT[] = { 0x02, 0x08, 0x04, 0x00	/*length */
	    , 0x00		/*S: 0 */
	    , 0x00		/*type: reg */
	    , 0x00		/*rev */
	    , 0x01		/*1 registers */
};

static UINT8 WMT_SET_DAI_TO_PAD_REG_CMD[] = { 0x01, 0x08, 0x10, 0x00	/*length */
	    , 0x01		/* op: w */
	    , 0x01		/*type: reg */
	    , 0x00		/*rev */
	    , 0x01		/*1 registers */
	    , 0x74, 0x00, 0x05, 0x80	/*addr:0x80050074 */
	    , 0x44, 0x44, 0x00, 0x00	/*value:0x11010000 */
	    , 0x77, 0x77, 0x00, 0x00	/*mask:0x07770000 */
};

static UINT8 WMT_SET_DAI_TO_PAD_REG_EVT[] = { 0x02, 0x08, 0x04, 0x00	/*length */
	    , 0x00		/*S: 0 */
	    , 0x00		/*type: reg */
	    , 0x00		/*rev */
	    , 0x01		/*1 registers */
};

static UINT8 WMT_SET_DAI_REG_CMD[] = { 0x01, 0x08, 0x10, 0x00	/*length */
	    , 0x01		/* op: w */
	    , 0x01		/*type: reg */
	    , 0x00		/*rev */
	    , 0x01		/*1 registers */
	    , 0xA0, 0x00, 0x05, 0x80	/*addr:0x80050074 */
	    , 0x04, 0x00, 0x00, 0x00	/*value:0x11010000 */
	    , 0x04, 0x00, 0x00, 0x00	/*mask:0x07770000 */
};

static UINT8 WMT_SET_DAI_REG_EVT[] = { 0x02, 0x08, 0x04, 0x00	/*length */
	    , 0x00		/*S: 0 */
	    , 0x00		/*type: reg */
	    , 0x00		/*rev */
	    , 0x01		/*1 registers */
};
#endif

#if !(CFG_IC_SOC)		/* For MT6628 no need to set ALLEINT registers, done in f/w */
/* enable all interrupt */
static UINT8 WMT_SET_ALLINT_REG_CMD[] = { 0x01, 0x08, 0x10, 0x00	/*length */
	    , 0x01		/* op: w */
	    , 0x01		/*type: reg */
	    , 0x00		/*rev */
	    , 0x01		/*1 registers */
	    , 0x00, 0x03, 0x05, 0x80	/*addr:0x80050300 */
	    , 0x00, 0xC4, 0x00, 0x00	/*value:0x0000C400 */
	    , 0x00, 0xC4, 0x00, 0x00	/*mask:0x0000C400 */
};

static UINT8 WMT_SET_ALLINT_REG_EVT[] = { 0x02, 0x08, 0x04, 0x00	/*length */
	    , 0x00		/*S: 0 */
	    , 0x00		/*type: reg */
	    , 0x00		/*rev */
	    , 0x01		/*1 registers */
};

#endif

#if CFG_SET_OPT_REG_SWLA	/* enable swla: eesk(7) eecs(8) oscen(19) sck0(24) scs0(25)  */
static UINT8 WMT_SET_SWLA_REG_CMD[] = { 0x01, 0x08, 0x1C, 0x00	/*length */
	    , 0x01		/* op: w */
	    , 0x01		/*type: reg */
	    , 0x00		/*rev */
	    , 0x02		/*2 registers */
	    , 0x10, 0x01, 0x05, 0x80	/*addr:0x80050110 */
	    , 0x10, 0x10, 0x01, 0x00	/*value:0x00011010 */
	    , 0xF0, 0xF0, 0x0F, 0x00	/*mask:0x000FF0F0 */
	    , 0x40, 0x01, 0x05, 0x80	/*addr:0x80050140 */
	    , 0x00, 0x10, 0x01, 0x00	/*value:0x00011000 */
	    , 0x00, 0xF0, 0x0F, 0x00	/*mask:0x000FF000 */
};

static UINT8 WMT_SET_SWLA_REG_EVT[] = { 0x02, 0x08, 0x04, 0x00	/*length */
	    , 0x00		/*S: 0 */
	    , 0x00		/*type: reg */
	    , 0x00		/*rev */
	    , 0x02		/*2 registers */
};
#endif

#if CFG_SET_OPT_REG_MCUCLK	/* enable mcu clk: antsel_4, eedi */
static UINT8 WMT_SET_MCUCLK_REG_CMD[] = { 0x01, 0x08, (4 + 12 * 4), 0x00	/*length */
	    , 0x01		/* op: w */
	    , 0x01		/* type: reg */
	    , 0x00		/* rev */
	    , 0x04		/* 4 registers */
	    , 0x00, 0x04, 0x00, 0x80	/* addr:0x8000 0400 */
	    , 0x00, 0x14, 0x00, 0x00	/* value:0x0000 1400(osc, hclk), 0x0000 1501(PLL, en) */
	    , 0xFF, 0xFF, 0x00, 0x00	/* mask:0x0000 FFFF */
	    , 0x80, 0x01, 0x05, 0x80	/* addr:0x8005 0180 */
	    , 0x12, 0x13, 0x00, 0x00	/* value:0x0000 1312(osc, hclk), 0x0000 1a19(PLL, en) */
	    , 0xFF, 0xFF, 0x00, 0x00	/* mask:0x0000 FFFF */
	    , 0x00, 0x01, 0x05, 0x80	/* addr:0x8005 0100 */
	    , 0x00, 0x00, 0x02, 0x00	/* value:0x0002 0000 */
	    , 0x00, 0x00, 0x0F, 0x00	/* mask:0x000F 0000 */
	    , 0x10, 0x01, 0x05, 0x80	/* addr:0x8005 0110 */
	    , 0x02, 0x00, 0x00, 0x00	/* value:0x0000 0002 */
	    , 0x0F, 0x00, 0x00, 0x00	/* mask:0x0000 000F */
};

static UINT8 WMT_SET_MCUCLK_REG_EVT[] = { 0x02, 0x08, 0x04, 0x00	/*length */
	    , 0x00		/* S: 0 */
	    , 0x00		/* type: reg */
	    , 0x00		/* rev */
	    , 0x04		/* 4 registers */
};
#endif

#if CFG_WMT_I2S_DBGUART_SUPPORT	/* register write for debug uart */
static UINT8 WMT_SET_DBGUART_REG_CMD[] = { 0x01, 0x08, 0x1C, 0x00	/*length */
	    , 0x01		/* op: w */
	    , 0x01		/*type: reg */
	    , 0x00		/*rev */
	    , 0x02		/*2 registers */
	    , 0x30, 0x01, 0x05, 0x80	/*addr:0x80050130 */
	    , 0x00, 0x00, 0x00, 0x00	/*value:0x00000000 */
	    , 0xF0, 0x0F, 0x00, 0x00	/*mask:0x00000FF0 */
	    , 0x40, 0x01, 0x05, 0x80	/*addr:0x80050140 */
	    , 0x00, 0x01, 0x00, 0x00	/*value:0x00000100 */
	    , 0x00, 0x01, 0x00, 0x00	/*mask:0x00000100 */
};

static UINT8 WMT_SET_DBGUART_REG_EVT[] = { 0x02, 0x08, 0x04, 0x00	/*length */
	    , 0x00		/*S: 0 */
	    , 0x00		/*type: reg */
	    , 0x00		/*rev */
	    , 0x02		/*2 registers */
};
#endif

#if CFG_SET_OPT_REG_MCUIRQ	/* enable mcu irq: antsel_4, wlan_act */
#if 1				/* Ray */
static UINT8 WMT_SET_MCUIRQ_REG_CMD[] = { 0x01, 0x08, (4 + 12 * 4), 0x00	/*length */
	    , 0x01		/* op: w */
	    , 0x01		/* type: reg */
	    , 0x00		/* rev */
	    , 0x04		/* 4 registers */
	    , 0x00, 0x04, 0x00, 0x80	/* addr:0x8000_0400 */
	    , 0x03, 0x14, 0x00, 0x00	/* value:0x0000_1403 check confg debug flag 3 low word */
	    , 0xFF, 0xFF, 0x00, 0x00	/* mask:0x0000_FFFF */
	    /* cirq_int_n */
	    , 0x10, 0x01, 0x05, 0x80	/* addr:0x8005_0110 */
	    , 0x02, 0x00, 0x00, 0x00	/* value:0x0000_0002 set EEDI as cirq_int_n debug flag (monitor flag2) */
	    , 0x07, 0x00, 0x00, 0x00	/* mask:0x0000_0007 */
	    , 0x00, 0x01, 0x05, 0x80	/* addr:0x8005_0100 */
	    , 0x00, 0x00, 0x02, 0x00	/* value:0x0002_0000 (ANTSEL4=>monitor flag 0, ahb_x2_gt_ck debug flag) */
	    , 0x00, 0x00, 0x07, 0x00	/* mask:0x0007_0000 */
	    /* 1.    ARM irq_b, monitor flag 0 */
	    , 0x80, 0x01, 0x05, 0x80	/* addr:0x8005_0180 */
	    , 0x1F, 0x1E, 0x00, 0x00	/* value:0x0000_1E1F check mcusys debug flag */
	    , 0x7F, 0x7F, 0x00, 0x00	/* mask:0x0000_7F7F */
};

static UINT8 WMT_SET_MCUIRQ_REG_EVT[] = { 0x02, 0x08, 0x04, 0x00	/*length */
	    , 0x00		/* S: 0 */
	    , 0x00		/* type: reg */
	    , 0x00		/* rev */
	    , 0x04		/* 5 registers */
};
#elif 0				/* KC */
static UINT8 WMT_SET_MCUIRQ_REG_CMD[] = { 0x01, 0x08, (4 + 12 * 5), 0x00	/*length */
	    , 0x01		/* op: w */
	    , 0x01		/* type: reg */
	    , 0x00		/* rev */
	    , 0x05		/* 5 registers */
	    , 0x00, 0x04, 0x00, 0x80	/* addr:0x8000_0400 */
	    , 0x00, 0x02, 0x00, 0x00	/* value:0x0000_0200 [15:8]=0x2 arm irq_b, 0xA irq_bus[5] bt_timcon_irq_b */
	    , 0x00, 0xFF, 0x00, 0x00	/* mask:0x0000_FF00 */
	    /* 1.    ARM irq_b, monitor flag 0 */
	    , 0x80, 0x01, 0x05, 0x80	/* addr:0x8005_0180 */
	    , 0x18, 0x00, 0x00, 0x00	/* value:0x0000_0018 [6:0]=001_1000 (monitor flag 0 select, MCUSYS, SEL:8) */
	    , 0x7F, 0x00, 0x00, 0x00	/* mask:0x0000_007F */
	    , 0x00, 0x01, 0x05, 0x80	/* addr:0x8005_0100 */
	    , 0x00, 0x00, 0x02, 0x00	/* value:0x0002_0000 (ANTSEL4=>monitor flag 0) */
	    , 0x00, 0x00, 0x07, 0x00	/* mask:0x0007_0000 */
	    /* 2.    irq_bus[5] bt_timcon_irq_b monitor flag 15 */
	    , 0xB0, 0x01, 0x05, 0x80	/* addr:0x8005_01B0 */
	    , 0x00, 0x00, 0x00, 0x16	/* value:0x1600_0000 [30:24]=001_0110 (monitor flag 15 select, MCUSYS, SEL:6) */
	    , 0x00, 0x00, 0x00, 0x7F	/* mask:0x7F00_0000 */
	    , 0x30, 0x01, 0x05, 0x80	/* addr:0x8005_0130 */
	    , 0x00, 0x20, 0x00, 0x00	/* value:0x0000_2000 (WLAN_ACT=>monitor flag 15) */
	    , 0x00, 0x70, 0x00, 0x00	/* mask:0x0000_7000 */
};

static UINT8 WMT_SET_MCUIRQ_REG_EVT[] = { 0x02, 0x08, 0x04, 0x00	/*length */
	    , 0x00		/* S: 0 */
	    , 0x00		/* type: reg */
	    , 0x00		/* rev */
	    , 0x05		/* 5 registers */
};
#endif
#endif

#if CFG_WMT_CRYSTAL_TIMING_SET
static UINT8 WMT_SET_CRYSTAL_TRIMING_CMD[] = { 0x01, 0x12, 0x02, 0x00, 0x01, 0x00 };
static UINT8 WMT_SET_CRYSTAL_TRIMING_EVT[] = { 0x02, 0x12, 0x02, 0x00, 0x01, 0x00 };

static UINT8 WMT_GET_CRYSTAL_TRIMING_CMD[] = { 0x01, 0x12, 0x02, 0x00, 0x00, 0x00 };
static UINT8 WMT_GET_CRYSTAL_TRIMING_EVT[] = { 0x02, 0x12, 0x02, 0x00, 0x00, 0x00 };
#endif

#ifdef CFG_WMT_READ_EFUSE_VCN33
static UINT8 WMT_GET_EFUSE_VCN33_CMD[] = { 0x01, 0x12, 0x02, 0x00, 0x04, 0x00 };
static UINT8 WMT_GET_EFUSE_VCN33_EVT[] = { 0x02, 0x12, 0x02, 0x00, 0x04, 0x00 };
#endif

/* set sdio driving */
#if CFG_WMT_SDIO_DRIVING_SET
static UINT8 WMT_SET_SDIO_DRV_REG_CMD[] = { 0x01, 0x08, 0x10, 0x00	/*length */
	    , 0x01		/* op: w */
	    , 0x01		/*type: reg */
	    , 0x00		/*rev */
	    , 0x01		/*1 registers */
	    , 0x50, 0x00, 0x05, 0x80	/*addr:0x80050050 */
	    , 0x44, 0x44, 0x04, 0x00	/*value:0x00044444 */
	    , 0x77, 0x77, 0x07, 0x00	/*mask:0x00077777 */
};

static UINT8 WMT_SET_SDIO_DRV_REG_EVT[] = { 0x02, 0x08, 0x04, 0x00	/*length */
	    , 0x00		/*S: 0 */
	    , 0x00		/*type: reg */
	    , 0x00		/*rev */
	    , 0x01		/*1 registers */
};
#endif

#if CFG_WMT_WIFI_5G_SUPPORT
static UINT8 WMT_GET_SOC_ADIE_CHIPID_CMD[] = { 0x01, 0x13, 0x04, 0x00, 0x02, 0x04, 0x24, 0x00 };
static UINT8 WMT_GET_SOC_ADIE_CHIPID_EVT[] = {
		0x02, 0x13, 0x09, 0x00, 0x00, 0x02, 0x04, 0x24,
		0x00, 0x00, 0x00, 0x00, 0x00
};
static UINT8 WMT_GET_SOC_6625_L_CMD[] = { 0x01, 0x13, 0x04, 0x00, 0x02, 0x04, 0x20, 0x01 };
static UINT8 WMT_GET_SOC_6625_L_EVT[] = {
		0x02, 0x13, 0x09, 0x00, 0x00, 0x02, 0x04, 0x20,
		0x01, 0x00, 0x00, 0x00, 0x00
};
#endif

#if CFG_WMT_PATCH_DL_OPTM
static UINT8 WMT_SET_MCU_CLK_EN_CMD[] = {
		0x01, 0x08, 0x10, 0x00,
		0x01, 0x01, 0x00, 0x01,
		0x34, 0x03, 0x00, 0x80,
		0x00, 0x00, 0x01, 0x00,
		0xff, 0xff, 0xff, 0xff
};
static UINT8 WMT_SET_MCU_CLK_EN_EVT[] = { 0x02, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x01 };

static UINT8 WMT_SET_MCU_CLK_138_CMD[] = {
		0x01, 0x08, 0x10, 0x00,
		0x01, 0x01, 0x00, 0x01,
		0x0c, 0x01, 0x00, 0x80,
		0x59, 0x4d, 0x84, 0x00,
		0xff, 0xff, 0xff, 0xff
};
static UINT8 WMT_SET_MCU_CLK_138_EVT[] = { 0x02, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x01 };

static UINT8 WMT_SET_MCU_CLK_26_CMD[] = {
		0x01, 0x08, 0x10, 0x00,
		0x01, 0x01, 0x00, 0x01,
		0x0c, 0x01, 0x00, 0x80,
		0x00, 0x4d, 0x84, 0x00,
		0xff, 0xff, 0xff, 0xff
};
static UINT8 WMT_SET_MCU_CLK_26_EVT[] = { 0x02, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x01 };

static UINT8 WMT_SET_MCU_CLK_DIS_CMD[] = {
		0x01, 0x08, 0x10, 0x00,
		0x01, 0x01, 0x00, 0x01,
		0x34, 0x03, 0x00, 0x80,
		0x00, 0x00, 0x00, 0x00,
		0xff, 0xff, 0xff, 0xff
};
static UINT8 WMT_SET_MCU_CLK_DIS_EVT[] = { 0x02, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x01 };

/*only for 6797,enable high clock frequency*/
/*CLK EN*/
static UINT8 WMT_SET_MCU_CLK_EN_6797[] = {
	0x01, 0x08, 0x10, 0x00, 0x01, 0x01, 0x00, 0x01,
	0x10, 0x11, 0x02, 0x81, 0x00, 0x00, 0x00, 0x10,
	0x00, 0x00, 0x00, 0x10
};
/*RATIO SET*/
static UINT8 WMT_SET_MCU_RATIO_SET_6797[] = {
	0x01, 0x08, 0x10, 0x00, 0x01, 0x01, 0x00, 0x01,
	0x0c, 0x01, 0x00, 0x80, 0x40, 0x00, 0x00, 0x00,
	0xc0, 0x00, 0x00, 0x00
};
/*DIV SET*/
static UINT8 WMT_SET_MCU_DIV_SET_6797[] = {
	0x01, 0x08, 0x10, 0x00, 0x01, 0x01, 0x00, 0x01,
	0x18, 0x11, 0x02, 0x80, 0x07, 0x00, 0x00, 0x00,
	0x3f, 0x00, 0x00, 0x00
};
/*HCLK SET*/
static UINT8 WMT_SET_MCU_HCLK_SET_6797[] = {
	0x01, 0x08, 0x10, 0x00, 0x01, 0x01, 0x00, 0x01,
	0x00, 0x11, 0x02, 0x81, 0x04, 0x00, 0x00, 0x00,
	0x07, 0x00, 0x00, 0x00
};

/*Change clock to 26MHz*/
/*HCLK DIS*/
static UINT8 WMT_SET_MCU_HCLK_DIS_6797[] = {
	0x01, 0x08, 0x10, 0x00, 0x01, 0x01, 0x00, 0x01,
	0x00, 0x11, 0x02, 0x81, 0x00, 0x00, 0x00, 0x00,
	0x07, 0x00, 0x00, 0x00
};
/*RATIO DIS*/
static UINT8 WMT_SET_MCU_RATIO_DIS_6797[] = {
	0x01, 0x08, 0x10, 0x00, 0x01, 0x01, 0x00, 0x01,
	0x0c, 0x01, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00,
	0xc0, 0x00, 0x00, 0x00
};
/*CLK DIS*/
static UINT8 WMT_SET_MCU_CLK_DIS_6797[] = {
	0x01, 0x08, 0x10, 0x00, 0x01, 0x01, 0x00, 0x01,
	0x10, 0x11, 0x02, 0x81, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x10
};

static UINT8 WMT_SET_MCU_CLK_EVT_6797[] = {
	0x02, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x01
};

#endif


static UINT8 WMT_COEX_CONFIG_BT_CTRL_CMD[] = {
		0x01, 0x10, 0x04, 0x00, 0x1A, 0x00, 0x00, 0x00 };
static UINT8 WMT_COEX_CONFIG_ADDJUST_OPP_TIME_RATIO_CMD[] = {
		0x01, 0x10, 0x04, 0x00, 0x1B, 0x00, 0x00, 0x00 };
static UINT8 WMT_COEX_CONFIG_ADDJUST_BLE_SCAN_TIME_RATIO_CMD[] = {
		0x01, 0x10, 0x04, 0x00, 0x1C, 0x00, 0x00, 0x00 };

static UINT8 WMT_COEX_SPLIT_MODE_EVT[] = { 0x02, 0x10, 0x01, 0x00, 0x00 };

#if CFG_WMT_FILTER_MODE_SETTING
static UINT8 WMT_COEX_TDM_REQ_ANTSEL_NUM_CMD[] = { 0x01, 0x10, 0x02, 0x00, 0x14, 0x00 };
static UINT8 WMT_COEX_FILTER_SPEC_CMD_TEST[] = {
		0x01, 0x10, 0x45, 0x00, 0x11, 0x00, 0x00, 0x01,
		0x00, 0x11, 0x11, 0x16, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x63, 0x63, 0x63, 0x00, 0x39, 0x43, 0x63,
		0x63, 0x02, 0x02, 0x03, 0x00, 0x01, 0x01, 0x01,
		0x01, 0x0e, 0x0e, 0x0e, 0x00, 0x0a, 0x0c, 0x0e,
		0x0e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static UINT8 WMT_COEX_LTE_FREQ_IDX_TABLE_CMD[] = {
		0x01, 0x10, 0x21, 0x00, 0x12, 0xfc, 0x08, 0x15,
		0x09, 0x2e, 0x09, 0x47, 0x09, 0xc4, 0x09, 0xd4,
		0x09, 0xe3, 0x09, 0x5a, 0x0a, 0x14, 0x09, 0x2d,
		0x09, 0x46, 0x09, 0x60, 0x09, 0xd3, 0x09, 0xe2,
		0x09, 0x59, 0x0a, 0x8B, 0x0a};
static UINT8 WMT_COEX_LTE_CHAN_UNSAFE_CMD[] = { 0x01, 0x10, 0x02, 0x00, 0x13, 0x00 };
static UINT8 WMT_COEX_IS_LTE_L_CMD[] = { 0x01, 0x10, 0x02, 0x00, 0x21, 0x01 };

#if 0
static UINT8 WMT_COEX_SPLIT_FILTER_CMD_TEST[] = {
		0x01, 0x10, 0x19, 0x00, 0x0F, 0x00, 0x00, 0x00,
		0x00, 0x6c, 0x09, 0x8a, 0x09, 0x8a, 0x09, 0x9e,
		0x09, 0x01, 0x07, 0x07, 0x0b, 0x07, 0x07, 0x00,
		0x32, 0x27, 0x4e, 0x27, 0x32
};

static UINT8 WMT_COEX_FILTER_SPEC_CMD_TEST[] = {
		0x01, 0x10, 0x45, 0x00, 0x11, 0x00, 0x00, 0x01,
		0x00, 0x07, 0x07, 0x07, 0x54, 0x54, 0x00, 0x00,
		0x00, 0x50, 0x50, 0x50, 0x54, 0x54, 0x39, 0x39,
		0x39, 0x02, 0x02, 0x02, 0x0e, 0x0e, 0x01, 0x01,
		0x01, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0a, 0x0a,
		0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00
};

static UINT8 WMT_COEX_LTE_FREQ_IDX_TABLE_CMD_TEST[] = {
		0x01, 0x10, 0x21, 0x00, 0x12, 0xfc, 0x08, 0x15,
		0x09, 0x2e, 0x09, 0x47, 0x09, 0xc4, 0x09, 0xdd,
		0x09, 0xf6, 0x09, 0x0f, 0xaf, 0x14, 0x09, 0x2d,
		0x09, 0x46, 0x09, 0x5f, 0x09, 0xdd, 0x09, 0xf5,
		0x09, 0x0d, 0x0a, 0x27, 0x0a
};
static UINT8 WMT_COEX_LTE_CHAN_UNSAFE_CMD_TEST[] = { 0x01, 0x10, 0x02, 0x00, 0x13, 0x00 };
static UINT8 WMT_COEX_EXT_COMPONENT_CMD_TEST[] = { 0x01, 0x10, 0x03, 0x00, 0x0d, 0x7f, 0x03 };
#endif

static UINT8 WMT_COEX_FILTER_SPEC_CMD_0[] = {
		0x01, 0x10, 0x45, 0x00, 0x11, 0x00, 0x00, 0x01,
		0x00, 0x16, 0x16, 0x16, 0x16, 0x00, 0x00, 0x00,
		0x00, 0x63, 0x63, 0x63, 0x63, 0x3c, 0x3c, 0x3c,
		0x3c, 0x04, 0x04, 0x04, 0x04, 0x01, 0x01, 0x01,
		0x01, 0x0e, 0x0e, 0x0e, 0x0e, 0x0b, 0x0b, 0x0b,
		0x0b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00
};

static UINT8 WMT_COEX_LTE_FREQ_IDX_TABLE_CMD_0[] = {
		0x01, 0x10, 0x21, 0x00, 0x12, 0xfc, 0x08, 0x15,
		0x09, 0x2e, 0x09, 0x47, 0x09, 0xc4, 0x09, 0xdd,
		0x09, 0xf6, 0x09, 0x0f, 0x0a, 0x14, 0x09, 0x2d,
		0x09, 0x46, 0x09, 0x5f, 0x09, 0xdd, 0x09, 0xf5,
		0x09, 0x0d, 0x0a, 0x27, 0x0a
};
static UINT8 WMT_COEX_IS_LTE_PROJ_CMD[] = { 0x01, 0x10, 0x02, 0x00, 0x15, 0x01 };

static UINT8 WMT_COEX_FILTER_SPEC_CMD_6752[] = {
		0x01, 0x10, 0x45, 0x00, 0x11, 0x00, 0x00, 0x01,
		0x00, 0x11, 0x11, 0x16, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x63, 0x63, 0x63, 0x00, 0x39, 0x43, 0x63,
		0x63, 0x02, 0x02, 0x03, 0x00, 0x01, 0x01, 0x01,
		0x01, 0x0E, 0x0E, 0x0E, 0x00, 0x0A, 0x0C, 0x0E,
		0x0E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00
};

static UINT8 WMT_COEX_LTE_FREQ_IDX_TABLE_CMD_6752[] = {
		0x01, 0x10, 0x21, 0x00, 0x12, 0xFC, 0x08, 0x15,
		0x09, 0x2E, 0x09, 0x47, 0x09, 0xC4, 0x09, 0xD4,
		0x09, 0xE3, 0x09, 0x5A, 0x0A, 0x14, 0x09, 0x2D,
		0x09, 0x46, 0x09, 0x60, 0x09, 0xD3, 0x09, 0xE2,
		0x09, 0x59, 0x0A, 0x8B, 0x0A
};
#endif

static UINT8 WMT_BT_TSSI_FROM_WIFI_CONFIG_CMD[] = {
		0x01, 0x02, 0x04, 0x00, 0x0D, 0x01, 0x1E, 0x00
};

static UINT8 WMT_BT_TSSI_FROM_WIFI_EVENT[] = {
		0x02, 0x02, 0x01, 0x00, 0x00
};

#if CFG_WMT_POWER_ON_DLM
static UINT8 WMT_POWER_CTRL_DLM_CMD1[] = {
		0x01, 0x08, 0x10, 0x00,
		0x01, 0x01, 0x00, 0x01,
		0x60, 0x00, 0x10, 0x80,
		0x00, 0x00, 0x00, 0x00,
		0x00, 0x0f, 0x00, 0x00
};

static UINT8 WMT_POWER_CTRL_DLM_CMD2[] = {
		0x01, 0x08, 0x10, 0x00,
		0x01, 0x01, 0x00, 0x01,
		0x60, 0x00, 0x10, 0x80,
		0x00, 0x00, 0x00, 0x00,
		0xf0, 0x00, 0x00, 0x00
};

static UINT8 WMT_POWER_CTRL_DLM_CMD3[] = {
		0x01, 0x08, 0x10, 0x00,
		0x01, 0x01, 0x00, 0x01,
		0x60, 0x00, 0x10, 0x80,
		0x00, 0x00, 0x00, 0x00,
		0x08, 0x00, 0x00, 0x00
};
static UINT8 WMT_POWER_CTRL_DLM_EVT[] = { 0x02, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x01 };
#endif

#if (!CFG_IC_SOC)

/* stp sdio init scripts */
static struct init_script init_table_1_1[] = {
	/* table_1_1 is only applied to common SDIO interface */
	INIT_CMD(WMT_SET_ALLINT_REG_CMD, WMT_SET_ALLINT_REG_EVT, "enable all interrupt"),
	/* applied to MT6628 ? */
	INIT_CMD(WMT_WAKEUP_DIS_GATE_CMD, WMT_WAKEUP_DIS_GATE_EVT, "disable gating"),
};

#endif

static struct init_script init_table_1_2[] = {
	INIT_CMD(WMT_QUERY_STP_CMD, WMT_QUERY_STP_EVT_DEFAULT, "query stp default"),
};

#if CFG_WMT_UART_HIF_USE
static struct init_script init_table_2[] = {
	INIT_CMD(WMT_QUERY_BAUD_CMD, WMT_QUERY_BAUD_EVT_X, "query baud X"),
};
#endif

static struct init_script init_table_3[] = {
	INIT_CMD(WMT_RESET_CMD, WMT_RESET_EVT, "wmt reset"),
#if CFG_WMT_BT_PORT2
	INIT_CMD(WMT_BTP2_CMD, WMT_BTP2_EVT, "set bt port2"),
#endif
};

static struct init_script set_chipid_script[] = {
	INIT_CMD(WMT_SET_CHIP_ID_CMD, WMT_SET_CHIP_ID_EVT, "wmt set chipid"),
};

#if CFG_WMT_CRYSTAL_TIMING_SET
static struct init_script set_crystal_timing_script[] = {
	INIT_CMD(WMT_SET_CRYSTAL_TRIMING_CMD, WMT_SET_CRYSTAL_TRIMING_EVT, "set crystal trim value"),
};

static struct init_script get_crystal_timing_script[] = {
	INIT_CMD(WMT_GET_CRYSTAL_TRIMING_CMD, WMT_GET_CRYSTAL_TRIMING_EVT, "get crystal trim value"),
};
#endif
#ifdef CFG_WMT_READ_EFUSE_VCN33
static struct init_script get_efuse_vcn33_script[] = {
	INIT_CMD(WMT_GET_EFUSE_VCN33_CMD, WMT_GET_EFUSE_VCN33_EVT, "get efuse vcn33 value"),
};
#endif

static struct init_script get_a_die_script[] = {
	INIT_CMD(WMT_QUERY_A_DIE_CMD, WMT_QUERY_A_DIE_EVT, "query A-die"),
};

static struct init_script init_table_4[] = {
	INIT_CMD(WMT_SET_STP_CMD, WMT_SET_STP_EVT, "set stp"),
};

static struct init_script init_table_5[] = {
	INIT_CMD(WMT_QUERY_STP_CMD, WMT_QUERY_STP_EVT, "query stp"),
};

static struct init_script init_table_5_1[] = {
	INIT_CMD(WMT_STRAP_CONF_CMD_FM_COMM, WMT_STRAP_CONF_EVT, "configure FM comm"),
};

static struct init_script init_table_6[] = {
	INIT_CMD(WMT_CORE_DUMP_LEVEL_04_CMD, WMT_CORE_DUMP_LEVEL_04_EVT, "setup core dump level"),
};

static struct init_script calibration_table[] = {
	INIT_CMD(WMT_CORE_START_RF_CALIBRATION_CMD, WMT_CORE_START_RF_CALIBRATION_EVT, "start RF calibration data"),
};

#if CFG_WMT_PATCH_DL_OPTM
static struct init_script set_mcuclk_table_1[] = {
	INIT_CMD(WMT_SET_MCU_CLK_EN_CMD, WMT_SET_MCU_CLK_EN_EVT, "enable set mcu clk"),
	INIT_CMD(WMT_SET_MCU_CLK_138_CMD, WMT_SET_MCU_CLK_138_EVT, "set mcu clk to 138.67MH"),
};

static struct init_script set_mcuclk_table_2[] = {
	INIT_CMD(WMT_SET_MCU_CLK_26_CMD, WMT_SET_MCU_CLK_26_EVT, "set mcu clk to 26MH"),
	INIT_CMD(WMT_SET_MCU_CLK_DIS_CMD, WMT_SET_MCU_CLK_DIS_EVT, "disable set mcu clk"),
};

static struct init_script set_mcuclk_table_3[] = {
	INIT_CMD(WMT_SET_MCU_CLK_EN_6797, WMT_SET_MCU_CLK_EVT_6797, "enable set mcu clk"),
	INIT_CMD(WMT_SET_MCU_RATIO_SET_6797, WMT_SET_MCU_CLK_EVT_6797, "mcu ratio set"),
	INIT_CMD(WMT_SET_MCU_DIV_SET_6797, WMT_SET_MCU_CLK_EVT_6797, "mcu div set"),
	INIT_CMD(WMT_SET_MCU_HCLK_SET_6797, WMT_SET_MCU_CLK_EVT_6797, "set mcu clk to hclk"),
};
static struct init_script set_mcuclk_table_4[] = {
	INIT_CMD(WMT_SET_MCU_HCLK_DIS_6797, WMT_SET_MCU_CLK_EVT_6797, "disable mcu hclk"),
	INIT_CMD(WMT_SET_MCU_RATIO_DIS_6797, WMT_SET_MCU_CLK_EVT_6797, "disable mcu ratio set"),
	INIT_CMD(WMT_SET_MCU_CLK_DIS_6797, WMT_SET_MCU_CLK_EVT_6797, "disable mcu clk set"),
};

#endif

static UINT8 WMT_COEX_EXT_COMPONENT_CMD[] = {0x01, 0x10, 0x03, 0x00, 0x0d, 0x00, 0x00};

static struct init_script set_wifi_ext_component_table[] = {
	INIT_CMD(WMT_COEX_EXT_COMPONENT_CMD, WMT_COEX_SPLIT_MODE_EVT, "wifi ext component"),
};

#if CFG_WMT_FILTER_MODE_SETTING
static struct init_script set_wifi_lte_coex_table_1[] = {
	INIT_CMD(WMT_COEX_FILTER_SPEC_CMD_6752, WMT_COEX_SPLIT_MODE_EVT, "wifi lte coex filter spec"),
	INIT_CMD(WMT_COEX_LTE_FREQ_IDX_TABLE_CMD_6752, WMT_COEX_SPLIT_MODE_EVT, "wifi lte freq idx"),
	INIT_CMD(WMT_COEX_IS_LTE_PROJ_CMD, WMT_COEX_SPLIT_MODE_EVT, "set LTE project"),
};

static struct init_script set_wifi_lte_coex_table_2[] = {
	INIT_CMD(WMT_COEX_FILTER_SPEC_CMD_TEST, WMT_COEX_SPLIT_MODE_EVT, "wifi lte coex filter"),
	INIT_CMD(WMT_COEX_LTE_FREQ_IDX_TABLE_CMD, WMT_COEX_SPLIT_MODE_EVT, "wifi lte freq id table"),
	INIT_CMD(WMT_COEX_LTE_CHAN_UNSAFE_CMD, WMT_COEX_SPLIT_MODE_EVT, "wifi lte unsafe channel"),
	INIT_CMD(WMT_COEX_IS_LTE_L_CMD, WMT_COEX_SPLIT_MODE_EVT, "wifi coex is L branch"),
};

static struct init_script set_wifi_lte_coex_table_3[] = {
	INIT_CMD(WMT_COEX_IS_LTE_PROJ_CMD, WMT_COEX_SPLIT_MODE_EVT, "set LTE project"),
};

static struct init_script set_wifi_lte_coex_table_0[] = {
#if 0
	INIT_CMD(WMT_COEX_SPLIT_FILTER_CMD_TEST, WMT_COEX_SPLIT_MODE_EVT, "wifi lte coex split filter"),
	INIT_CMD(WMT_COEX_FILTER_SPEC_CMD_TEST, WMT_COEX_SPLIT_MODE_EVT, "wifi lte coex filter spec"),
	INIT_CMD(WMT_COEX_LTE_FREQ_IDX_TABLE_CMD_TEST, WMT_COEX_SPLIT_MODE_EVT, "wifi lte freq idx"),
	INIT_CMD(WMT_COEX_LTE_CHAN_UNSAFE_CMD_TEST, WMT_COEX_SPLIT_MODE_EVT, "wifi lte channel unsafe"),
	INIT_CMD(WMT_COEX_EXT_COMPONENT_CMD_TEST, WMT_COEX_SPLIT_MODE_EVT, "wifi coex ext component"),
#endif
	INIT_CMD(WMT_COEX_FILTER_SPEC_CMD_0, WMT_COEX_SPLIT_MODE_EVT, "def wifi lte coex filter spec"),
	INIT_CMD(WMT_COEX_LTE_FREQ_IDX_TABLE_CMD_0, WMT_COEX_SPLIT_MODE_EVT, "def wifi lte freq idx"),
};

static struct init_script get_tdm_req_antsel_num_table[] = {
	INIT_CMD(WMT_COEX_TDM_REQ_ANTSEL_NUM_CMD, WMT_COEX_SPLIT_MODE_EVT, "get tdm req antsel num"),
};
#endif

static struct init_script bt_tssi_from_wifi_table[] = {
	INIT_CMD(WMT_BT_TSSI_FROM_WIFI_CONFIG_CMD, WMT_BT_TSSI_FROM_WIFI_EVENT, "get bt tssi value from wifi"),
};

static struct init_script coex_config_addjust_table[] = {
	INIT_CMD(WMT_COEX_CONFIG_BT_CTRL_CMD, WMT_COEX_SPLIT_MODE_EVT, "coex config bt ctrl"),
	INIT_CMD(WMT_COEX_CONFIG_ADDJUST_OPP_TIME_RATIO_CMD, WMT_COEX_SPLIT_MODE_EVT, "opp time ratio"),
	INIT_CMD(WMT_COEX_CONFIG_ADDJUST_BLE_SCAN_TIME_RATIO_CMD, WMT_COEX_SPLIT_MODE_EVT, "ble scan time ratio"),

};

#if CFG_SET_OPT_REG
static struct init_script set_registers[] = {
	/* INIT_CMD(WMT_SET_GPS_REG_CMD, WMT_SET_GPS_REG_EVT, "set wmt registers"), */
	/* INIT_CMD(WMT_SET_SDIODRV_REG_CMD, WMT_SET_SDIODRV_REG_EVT, "set SDIO driving registers") */
#if CFG_WMT_I2S_DBGUART_SUPPORT
	INIT_CMD(WMT_SET_DBGUART_REG_CMD, WMT_SET_DBGUART_REG_EVT, "set debug uart registers"),
#endif
#if CFG_SET_OPT_REG_SWLA
	INIT_CMD(WMT_SET_SWLA_REG_CMD, WMT_SET_SWLA_REG_EVT, "set swla registers"),
#endif
#if CFG_SET_OPT_REG_MCUCLK
	INIT_CMD(WMT_SET_MCUCLK_REG_CMD, WMT_SET_MCUCLK_REG_EVT, "set mcuclk dbg registers"),
#endif
#if CFG_SET_OPT_REG_MCUIRQ
	INIT_CMD(WMT_SET_MCUIRQ_REG_CMD, WMT_SET_MCUIRQ_REG_EVT, "set mcu irq dbg registers"),
#endif
};
#endif

static struct init_script coex_table[] = {
	INIT_CMD(WMT_COEX_SETTING_CONFIG_CMD, WMT_COEX_SETTING_CONFIG_EVT, "coex_wmt"),

#if CFG_SUBSYS_COEX_NEED
/* no need in MT6628 */
	INIT_CMD(WMT_BT_COEX_SETTING_CONFIG_CMD, WMT_BT_COEX_SETTING_CONFIG_EVT, "coex_bt"),
	INIT_CMD(WMT_WIFI_COEX_SETTING_CONFIG_CMD, WMT_WIFI_COEX_SETTING_CONFIG_EVT, "coex_wifi"),
	INIT_CMD(WMT_PTA_COEX_SETTING_CONFIG_CMD, WMT_PTA_COEX_SETTING_CONFIG_EVT, "coex_ext_pta"),
	INIT_CMD(WMT_MISC_COEX_SETTING_CONFIG_CMD, WMT_MISC_COEX_SETTING_CONFIG_EVT, "coex_misc"),
#else
	INIT_CMD(WMT_COEX_WIFI_PATH_CMD, WMT_COEX_WIFI_PATH_EVT, "wifi path"),
	INIT_CMD(WMT_COEX_EXT_ELAN_GAIN_P1_CMD, WMT_COEX_EXT_ELAN_GAIN_P1_EVT, "wifi elan gain p1"),
	INIT_CMD(WMT_COEX_EXT_EPA_MODE_CMD, WMT_COEX_EXT_EPA_MODE_EVT, "wifi ext epa mode"),
#endif
};

static struct init_script epa_table[] = {
	INIT_CMD(WMT_EPA_SETTING_CONFIG_CMD, WMT_EPA_SETTING_CONFIG_EVT, "coex_wmt_epa"),
};

static struct init_script osc_type_table[] = {
	INIT_CMD(WMT_CORE_CO_CLOCK_CMD, WMT_CORE_CO_CLOCK_EVT, "osc_type"),
};

#if (MTK_WCN_CMB_MERGE_INTERFACE_SUPPORT)
static struct init_script merge_pcm_table[] = {
	INIT_CMD(WMT_SET_I2S_SLAVE_REG_CMD, WMT_SET_I2S_SLAVE_REG_EVT, "I2S_Slave"),
	INIT_CMD(WMT_SET_DAI_TO_PAD_REG_CMD, WMT_SET_DAI_TO_PAD_REG_EVT, "DAI_PAD"),
	INIT_CMD(WMT_SET_DAI_REG_CMD, WMT_SET_DAI_REG_EVT, "DAI_EVT"),
};
#endif

#if CFG_WMT_SDIO_DRIVING_SET
static struct init_script sdio_driving_table[] = {
	INIT_CMD(WMT_SET_SDIO_DRV_REG_CMD, WMT_SET_SDIO_DRV_REG_EVT, "sdio_driving"),
};
#endif

#if CFG_WMT_POWER_ON_DLM
static struct init_script wmt_power_on_dlm_table[] = {
	INIT_CMD(WMT_POWER_CTRL_DLM_CMD1, WMT_POWER_CTRL_DLM_EVT, "power on dlm cmd1"),
	INIT_CMD(WMT_POWER_CTRL_DLM_CMD2, WMT_POWER_CTRL_DLM_EVT, "power on dlm cmd2"),
	INIT_CMD(WMT_POWER_CTRL_DLM_CMD3, WMT_POWER_CTRL_DLM_EVT, "power on dlm cmd3")
};
#endif

/* SOC Chip Version and Info Table */
static const WMT_IC_INFO_S mtk_wcn_soc_info_table[] = {
	{
	 .u4HwVer = 0x8A00,
	 .cChipName = WMT_IC_NAME_DEFAULT,
	 .cChipVersion = WMT_IC_VER_E1,
	 .cPatchNameExt = WMT_IC_PATCH_E1_EXT,
	 /* need to refine? */
	 .eWmtHwVer = WMTHWVER_E1,
	 .bWorkWithoutPatch = MTK_WCN_BOOL_FALSE,
	 .bPsmSupport = MTK_WCN_BOOL_TRUE,
	 },
	{
	 .u4HwVer = 0x8A01,
	 .cChipName = WMT_IC_NAME_DEFAULT,
	 .cChipVersion = WMT_IC_VER_E2,
	 .cPatchNameExt = WMT_IC_PATCH_E1_EXT,
	 .eWmtHwVer = WMTHWVER_E2,
	 .bWorkWithoutPatch = MTK_WCN_BOOL_FALSE,
	 .bPsmSupport = MTK_WCN_BOOL_TRUE,
	 },
	{
	 .u4HwVer = 0x8B00,
	 .cChipName = WMT_IC_NAME_DEFAULT,
	 .cChipVersion = WMT_IC_VER_E2,
	 .cPatchNameExt = WMT_IC_PATCH_E1_EXT,
	 .eWmtHwVer = WMTHWVER_E2,
	 .bWorkWithoutPatch = MTK_WCN_BOOL_FALSE,
	 .bPsmSupport = MTK_WCN_BOOL_TRUE,
	 },
	{
	 .u4HwVer = 0x8B01,
	 .cChipName = WMT_IC_NAME_DEFAULT,
	 .cChipVersion = WMT_IC_VER_E3,
	 .cPatchNameExt = WMT_IC_PATCH_E1_EXT,
	 .eWmtHwVer = WMTHWVER_E3,
	 .bWorkWithoutPatch = MTK_WCN_BOOL_FALSE,
	 .bPsmSupport = MTK_WCN_BOOL_TRUE,
	 },
	{
	 .u4HwVer = 0x8C00,
	 .cChipName = WMT_IC_NAME_DEFAULT,
	 .cChipVersion = WMT_IC_VER_E2,
	 .cPatchNameExt = WMT_IC_PATCH_E1_EXT,
	 .eWmtHwVer = WMTHWVER_E2,
	 .bWorkWithoutPatch = MTK_WCN_BOOL_FALSE,
	 .bPsmSupport = MTK_WCN_BOOL_TRUE,
	 }
};

/*******************************************************************************
*                  F U N C T I O N   D E C L A R A T I O N S
********************************************************************************
*/
static MTK_WCN_BOOL mtk_wcn_soc_trigger_assert(VOID);

static INT32 mtk_wcn_soc_sw_init(P_WMT_HIF_CONF pWmtHifConf);

static INT32 mtk_wcn_soc_sw_deinit(P_WMT_HIF_CONF pWmtHifConf);

static INT32 mtk_wcn_soc_pin_ctrl(WMT_IC_PIN_ID id, WMT_IC_PIN_STATE state, UINT32 flag);

static INT32 mtk_wcn_soc_aif_ctrl(WMT_IC_PIN_STATE state, UINT32 flag);

static INT32 mtk_wcn_soc_ver_check(VOID);

static const WMT_IC_INFO_S *mtk_wcn_soc_find_wmt_ic_info(const UINT32 hw_ver);

static INT32 wmt_stp_init_coex(VOID);

static INT32 wmt_stp_init_epa(VOID);

static INT32 wmt_stp_init_epa_elna(VOID);

static INT32 wmt_stp_init_epa_elna_invert_cr(VOID);

#if CFG_WMT_FILTER_MODE_SETTING
static INT32 wmt_stp_wifi_lte_coex(VOID);
#endif

#if CFG_WMT_MULTI_PATCH
static INT32 mtk_wcn_soc_patch_dwn(UINT32 index);
static INT32 mtk_wcn_soc_patch_info_prepare(VOID);
static UINT32 mtk_wcn_soc_get_patch_num(VOID);
/* [A3] defined in platform/wmt_plat_alps.c, same module */
extern UINT32 wmt_plat_read_cpupcr(VOID);

static INT32 mtk_wcn_soc_normal_patch_dwn(PUINT8 pPatchBuf, UINT32 patchSize, PUINT8 addressByte);
static INT32 mtk_wcn_soc_pda_patch_dwn(PUINT8 pPatchBuf, UINT32 patchSize, PUINT8 addressByte);
#else
static INT32 mtk_wcn_soc_patch_dwn(VOID);
#endif

static INT32 mtk_wcn_soc_co_clock_ctrl(WMT_CO_CLOCK on);

#if CFG_WMT_CRYSTAL_TIMING_SET
static INT32 mtk_wcn_soc_crystal_triming_set(VOID);
#endif

static MTK_WCN_BOOL mtk_wcn_soc_quick_sleep_flag_get(VOID);

static MTK_WCN_BOOL mtk_wcn_soc_aee_dump_flag_get(VOID);

#if CFG_WMT_SDIO_DRIVING_SET
static INT32 mtk_wcn_soc_set_sdio_driving(void);
#endif
/*******************************************************************************
*                            P U B L I C   D A T A
********************************************************************************
*/

/* SOC Operation Function Table */
WMT_IC_OPS wmt_ic_ops_soc = {
	.icId = 0x0000,		/* soc may have mt6572/82/71/83,but they have the same sw init flow */
	.sw_init = mtk_wcn_soc_sw_init,
	.sw_deinit = mtk_wcn_soc_sw_deinit,
	.ic_pin_ctrl = mtk_wcn_soc_pin_ctrl,
	.ic_ver_check = mtk_wcn_soc_ver_check,
	.co_clock_ctrl = mtk_wcn_soc_co_clock_ctrl,
	.is_quick_sleep = mtk_wcn_soc_quick_sleep_flag_get,
	.is_aee_dump_support = mtk_wcn_soc_aee_dump_flag_get,
	.trigger_stp_assert = mtk_wcn_soc_trigger_assert,
	.deep_sleep_ctrl = NULL,
};

/*******************************************************************************
*                              F U N C T I O N S
********************************************************************************
*/

static INT32 _wmt_soc_mode_ctrl(UINT32 mode)
{
	INT32 iRet = -1;
	unsigned long ctrlPa1;
	unsigned long ctrlPa2;

	/* only consider full mode situation for the moment */
	if (mode != MTKSTP_BTIF_FULL_MODE)
		return -1;

	/* 1. Query chip STP default options */
	iRet = wmt_core_init_script(init_table_1_2, osal_array_size(init_table_1_2));
	if (iRet) {
		WMT_ERR_FUNC("init_table_1_2 fail(%d)\n", iRet);
		osal_assert(0);
		return -2;
	}

	/* 2. Set chip STP options */
	iRet = wmt_core_init_script(init_table_4, osal_array_size(init_table_4));
	if (iRet) {
		WMT_ERR_FUNC("init_table_4 fail(%d)\n", iRet);
		return -3;
	}

	/* 3. Enable host full mode */
	ctrlPa1 = WMT_STP_CONF_MODE;
	ctrlPa2 = MTKSTP_BTIF_FULL_MODE;
	iRet = wmt_core_ctrl(WMT_CTRL_STP_CONF, &ctrlPa1, &ctrlPa2);
	ctrlPa1 = WMT_STP_CONF_EN;
	ctrlPa2 = 1;
	iRet += wmt_core_ctrl(WMT_CTRL_STP_CONF, &ctrlPa1, &ctrlPa2);
	if (iRet) {
		WMT_ERR_FUNC("enable host STP-BTIF-FULL mode fail(%d)\n", iRet);
		return -4;
	}
	WMT_DBG_FUNC("enable host STP-BTIF-FULL mode\n");

	/*4. wait for 10ms, enough for chip do mechanism switch.(at least 2ms is needed) */
	osal_sleep_ms(10);

	/* 5. Query chip STP options */
	iRet = wmt_core_init_script(init_table_5, osal_array_size(init_table_5));
	if (iRet) {
		WMT_ERR_FUNC("init_table_5 fail(%d)\n", iRet);
		return -5;
	}

	return 0;
}

static INT32 mtk_wcn_soc_sw_init(P_WMT_HIF_CONF pWmtHifConf)
{
	INT32 iRet = -1;
	unsigned long ctrlPa1;
	unsigned long ctrlPa2;
	UINT32 hw_ver;
	WMT_CTRL_DATA ctrlData;
	UINT32 chipid = 0;
#ifdef CFG_WMT_READ_EFUSE_VCN33
	UINT32 efuse_d3_vcn33 = 2; /*default voltage is 3.5V*/
#endif
#if CFG_WMT_MULTI_PATCH
	UINT32 patch_num = 0;
	UINT32 patch_index = 0;
#endif
#if CFG_WMT_WIFI_5G_SUPPORT
	UINT32 dDieChipid = 0;
	UINT32 aDieChipid = 0;
	UINT8 evtbuf[20];
	UINT32 u4Res;
	UINT32 pmicChipid = 0;
#endif
	P_WMT_GEN_CONF pWmtGenConf = NULL;
	P_CONSYS_EMI_ADDR_INFO emiInfo = NULL;

	WMT_DBG_FUNC(" start\n");

	osal_assert(gp_soc_info != NULL);
	if ((gp_soc_info == NULL)
	    || (pWmtHifConf == NULL)
	    ) {
		WMT_ERR_FUNC("null pointers: gp_soc_info(0x%p), pWmtHifConf(0x%p)\n", gp_soc_info, pWmtHifConf);
		return -1;
	}

	hw_ver = gp_soc_info->u4HwVer;

	/* 4 <3.2> start init for BTIF */
	if (pWmtHifConf->hifType == WMT_HIF_BTIF) {

		emiInfo = mtk_wcn_consys_soc_get_emi_phy_add();
		if (!emiInfo) {
			WMT_ERR_FUNC("get emi info fail!\n");
			return -1;
		}
		/* non-PDA mode, enable full mode before patch download */
		if (!emiInfo->pda_dl_patch_flag) {
			/*
			 * [A3] The reference port brackets this switch with its own markers (their 84.3:
			 * "before-stp-full", "after-stp-full"), because the WLAN window is one of the
			 * things the full-mode transition could take away.
			 */
			a3_consys_state("before-stp-full");
			iRet = _wmt_soc_mode_ctrl(MTKSTP_BTIF_FULL_MODE);
			a3_consys_state("after-stp-full");
			if (iRet)
				return iRet;
		}
	}

#if CFG_WMT_POWER_ON_DLM
	if (wmt_ic_ops_soc.icId != 0x6765 &&
	    wmt_ic_ops_soc.icId != 0x3967 &&
	    wmt_ic_ops_soc.icId != 0x6761) {
		iRet = wmt_core_init_script(wmt_power_on_dlm_table,
				osal_array_size(wmt_power_on_dlm_table));
		if (iRet)
			WMT_ERR_FUNC("wmt_power_on_dlm_table fail(%d)\n", iRet);
		WMT_DBG_FUNC("wmt_power_on_dlm_table ok\n");
	}
#endif

	/*
	 * [A3] Dump the switches that live in this file. They are local defines, so the launcher
	 * cannot print them, and three rounds were lost to a switch that was silently still at its
	 * old value while the code looked right.
	 */
	WMT_INFO_FUNC("[A3] runtime tune: strip=%d (0=compiled) skip_mcuclk4=%d reset_mode=%d stp_resync=%d launcher_pwr_on=%d patch_count=%d quiet_ms=%d per_patch_reset=%d settle_ms=%d stp_full_mode=%d reassert_full=%d wait_last_evt=%d rx_timeout_assert=%d table_retries=%d loaded=%d\n",
		      g_a3_tune.patch_strip, g_a3_tune.skip_mcuclk4, g_a3_tune.reset_mode,
		      g_a3_tune.stp_resync, g_a3_tune.launcher_pwr_on, g_a3_tune.patch_count,
		      g_a3_tune.quiet_ms, g_a3_tune.per_patch_reset, g_a3_tune.settle_ms,
		      g_a3_tune.stp_full_mode, g_a3_tune.reassert_full, g_a3_tune.wait_last_evt,
		      g_a3_tune.rx_timeout_assert, g_a3_tune.table_retries, g_a3_tune.loaded);

	a3_consys_state("sw-init-start");

	/* [A3] Pick up any change to /lib/firmware/A3_WMT.conf: this runs on every power-on. */
	a3_tune_reload();

	/* 6. download patch */
#if CFG_WMT_MULTI_PATCH
	/* 6.1 Let launcher to search patch info */
	/* 6.2 Read patch number */
	/* If patch number is 0, it's first time connys power on */
	patch_num = mtk_wcn_soc_get_patch_num();
	if (patch_num == 0) {
		iRet = mtk_wcn_soc_patch_info_prepare();
		if (iRet) {
			WMT_ERR_FUNC("patch info perpare fail(%d)\n", iRet);
			return -6;
		}
		patch_num = mtk_wcn_soc_get_patch_num();
		if (patch_num == 0) {
			WMT_ERR_FUNC("patch_num is 0\n");
			return -6;
		}
	}
#if CFG_WMT_PATCH_DL_OPTM
	if (wmt_ic_ops_soc.icId != 0x6765 &&
	    wmt_ic_ops_soc.icId != 0x3967 &&
	    wmt_ic_ops_soc.icId != 0x6761) {
		if (wmt_ic_ops_soc.icId == 0x0279 ||
		    wmt_ic_ops_soc.icId == 0x0507 ||
		    wmt_ic_ops_soc.icId == 0x0713 ||
		    wmt_ic_ops_soc.icId == 0x0788 ||
		    wmt_ic_ops_soc.icId == 0x0688) {
			iRet = wmt_core_init_script(set_mcuclk_table_3, osal_array_size(set_mcuclk_table_3));
			if (iRet)
				WMT_ERR_FUNC("set_mcuclk_table_3 fail(%d)\n", iRet);
		} else {
			iRet = wmt_core_init_script(set_mcuclk_table_1, osal_array_size(set_mcuclk_table_1));
			if (iRet)
				WMT_ERR_FUNC("set_mcuclk_table_1 fail(%d)\n", iRet);
		}
	}
#endif
	/* 6.3 Multi-patch Patch download */
#if A3_SKIP_ROM_PATCH_DWN
	WMT_INFO_FUNC("[A3] ROM patch download skipped (A3_SKIP_ROM_PATCH_DWN=1)\n");
	WMT_STEP_DO_ACTIONS_FUNC(STEP_TRIGGER_POINT_POWER_ON_BEFORE_CONNSYS_RESET);
	iRet = wmt_core_init_script(init_table_3, osal_array_size(init_table_3));
	if (iRet) {
		WMT_ERR_FUNC("init_table_3 fail(%d)\n", iRet);
		return -8;
	}
#else
	WMT_STEP_DO_ACTIONS_FUNC(STEP_TRIGGER_POINT_POWER_ON_BEFORE_SEND_DOWNLOAD_PATCH);
	if (g_a3_tune.skip_patch) {
		WMT_INFO_FUNC("[A3] skip_patch=1: ROM patches NOT delivered, going straight to the WMT reset\n");
		patch_num = 0;
	}
#if A3_T1100_PATCH_MODE && A3_T1100_ONE_PATCH
	/* [A3] reference recipe delivers one patch file, the seq-1 one */
	if (patch_num > 1) {
		WMT_INFO_FUNC("[A3] t1100 recipe: delivering only the first of %d patches\n", patch_num);
		patch_num = 1;
	}
#endif
	/*
	 * [A3] Runtime patch_count from A3_WMT.conf: 0 = deliver the whole set, N > 0 = deliver only
	 * the first N. The window dies exactly when the last patch (the one carrying FRAG_LAST) makes
	 * the MCU jump, so delivering only the first one tells whether the second is what kills it.
	 */
	if (g_a3_tune.patch_count > 0 && g_a3_tune.patch_count < (int)patch_num) {
		WMT_INFO_FUNC("[A3] patch_count=%d: delivering only the first %d of %u patches\n",
			      g_a3_tune.patch_count, g_a3_tune.patch_count, patch_num);
		patch_num = g_a3_tune.patch_count;
	}
	WMT_INFO_FUNC("[A3] %d ROM patch(es) to deliver\n", patch_num);
	for (patch_index = 0; patch_index < patch_num; patch_index++) {
#if A3_PATCH_ALL_AT_ONCE
		g_a3_patch_is_last = (patch_index == (patch_num - 1));
#endif
		iRet = mtk_wcn_soc_patch_dwn(patch_index);
		if (iRet) {
#if A3_PATCH_BEST_EFFORT
			if (patch_index > 0) {
				/* Should not happen any more: the ROM stays in download
				 * mode until the last patch, so every address command is
				 * answered. Keep the fallback in case it does.
				 */
				WMT_INFO_FUNC("[A3] patch %d failed (%d) - continuing with %d\n",
					      patch_index, iRet, patch_index - 1);
				continue;
			}
#endif
			WMT_ERR_FUNC("patch dwn fail (%d),patch_index(%d)\n", iRet, patch_index);
			return -7;
		}
#if !A3_PATCH_ALL_AT_ONCE
		if (patch_index == (patch_num - 1))
			WMT_STEP_DO_ACTIONS_FUNC(STEP_TRIGGER_POINT_POWER_ON_BEFORE_CONNSYS_RESET);

#if A3_QUIET_AFTER_PATCH
		/*
		 * [A3] The reference port measured this exactly (their 83.2). The STP reinit it used
		 * to run between patches is what broke the channel - "stp reinit ... hwcode
		 * 0x00000000 (ret -3)" - and replacing it with a quiet wait is what made the WMT
		 * reset after each patch get acknowledged:
		 *
		 *   seq 1: 315 fragments, quiet end, after quiet hwcode 0x00000788 (ret 0),
		 *          reset ack after patch 0: yes
		 *   seq 2: 230 fragments, the same, reset ack after patch 1: yes
		 *
		 * So: no STP traffic, no STP reinit, no MCU reset toggling - wait, then reset.
		 */
		{
			int qms = g_a3_tune.quiet_ms > 0 ? g_a3_tune.quiet_ms : A3_QUIET_MS;

			osal_sleep_ms(qms);
			WMT_INFO_FUNC("[A3] quiet end after patch %d (%d ms), sending the WMT reset\n",
				      patch_index, qms);
		}
#endif
		if (!g_a3_tune.per_patch_reset) {
			WMT_INFO_FUNC("[A3] per_patch_reset=0: no WMT reset after patch %d\n", patch_index);
		} else {
			INT32 iRetReset = -1;
			int try_no;

			/*
			 * [A3] Drop the WMT_PATCH_EVT we deliberately did not read.
			 *
			 * A3_NO_EVT_ON_LAST_FRAG = 1 skips the last fragment's event, so one 5-byte
			 * WMT_PATCH_EVT stays in the receive queue per patch. init_table_3 then reads THAT
			 * event instead of its own WMT_RESET_EVT - both are five bytes and the content is
			 * not compared - so the ack can be a stale patch event, and every later command is
			 * one transaction out of step. The log matches:
			 *
			 *   reset ack after patch 1: yes (try 0, ret 0)
			 *   set_mcuclk_table_4 fail(-1)
			 *   set_chipid_script fail(-1) ... osc_type: evt len err(rx:0, exp:5)
			 *
			 * Draining before the reset makes the ack real; draining after it clears whatever
			 * the reset itself left behind.
			 */
			if (!wmt_core_rx_flush(0))
				WMT_INFO_FUNC("[A3] rx drained before the reset of patch %d\n", patch_index);
			a3_consys_state(patch_index ? "after-patch-1" : "after-patch-0");

			for (try_no = 0; try_no < 3; try_no++) {
				iRetReset = wmt_core_init_script(init_table_3, osal_array_size(init_table_3));
				WMT_INFO_FUNC("[A3] reset ack after patch %d: %s (try %d, ret %d)\n",
					      patch_index, iRetReset ? "no" : "yes", try_no, iRetReset);
				if (!iRetReset)
					break;
				osal_sleep_ms(A3_QUIET_MS);
			}
			if (!wmt_core_rx_flush(0))
				WMT_INFO_FUNC("[A3] rx drained after the reset of patch %d\n", patch_index);
			a3_consys_state(patch_index ? "after-reset-1" : "after-reset-0");
			iRet = iRetReset;
		}
		if (!g_a3_tune.per_patch_reset)
			iRet = 0;
		if (iRet) {
#if A3_RESET_BEST_EFFORT
			WMT_INFO_FUNC("[A3] init_table_3 (WMT reset) got no ack (%d), continuing best-effort\n",
				      iRet);
			iRet = 0;
#else
			WMT_ERR_FUNC("init_table_3 fail(%d)\n", iRet);
			return -8;
#endif
		}
#endif
	}
#endif

#if A3_PATCH_ALL_AT_ONCE
	/*
	 * [A3] One WMT reset for the whole set.
	 *
	 * With the num/seq byte in the address command the ROM knows two patches are coming, so
	 * it withholds the last fragment of patch 0 (measured: "read WMT_PATCH_EVT length(5,0)
	 * fail(-1)" on frag 314) and only finishes the set once the second one arrives. The
	 * reset therefore belongs after the loop, once, not between patches.
	 */
	/*
	 * [A3] Drain the receive queue before waiting for anything else.
	 *
	 * The patch stage deliberately does not read the event of every last fragment, and a
	 * WMT_PATCH_EVT left sitting in the STP receive queue is read by the next command that
	 * waits for an answer. The ids and lengths do not match, the driver reports "no ack",
	 * and from that point the queue is out of step - which is exactly the pattern in the
	 * logs: every command after the patch times out while the chip is demonstrably alive.
	 *
	 * Draining is the honest fix for "we chose not to read it": throw the leftovers away
	 * instead of letting them corrupt the next transaction.
	 */
	if (wmt_core_rx_flush(0))
		WMT_WARN_FUNC("[A3] rx flush after the patch set failed\n");
	else
		WMT_INFO_FUNC("[A3] rx queue drained after the patch set\n");

#if A3_QUIET_AFTER_PATCH
	/* Let the MCU settle first: no STP traffic, no register reads. */
	osal_sleep_ms(A3_QUIET_MS);
	WMT_INFO_FUNC("[A3] quiet end after the patch set (%d ms), then reset the MCU\n",
		      A3_QUIET_MS);
#endif

#if A3_RESET_AFTER_PATCH_SET
	/*
	 * [A3] Reset the MCU after the patch set, then rebuild STP - because the patch makes the
	 * MCU restart and nothing else brings it back to a state that answers.
	 *
	 * The device shows the consequence plainly: after the last patch fragment the STP layer
	 * sits in a retransmit storm (rxack/txack/txseq=7/7/1, "Resend from0->0", retry 1..8, then
	 * tx timeout), every WMT command times out, and the WLAN probe - which only needs MCIF -
	 * never gets a chance because power-on keeps failing.
	 *
	 * The reference port measured the remedy on this board (their sections 75.1/75.2):
	 * isolation plus reset on SPM 0x1000632c, without power gating, followed by an STP rebuild,
	 * after which the chip answers again on the first read ("hwcode 0x00000788 (ret 0)",
	 * STP codes 0/0/0/0) and the patch in EMI survives because nothing is power gated.
	 */
	consys_hw_spm_partial_reset();
	wmt_core_stp_resync();
	osal_sleep_ms(50);
#endif

	/*
	 * [A3] Reset the host side of STP before talking to the MCU again.
	 *
	 * The patch makes the MCU restart, so its STP sequence state starts from zero while the
	 * host keeps counting from where it was. Every command after that goes out with a
	 * sequence the restarted MCU does not expect, and is simply dropped - which is exactly
	 * what the device shows: hwcode, fragments and address commands are answered before the
	 * patch, and after it nothing is, while cpupcr proves the chip is alive.
	 *
	 * mtk_wcn_stp_flush_context() runs stp_rest_ctx_state(), which zeroes txseq/txack/rxack/
	 * expected_rxseq and puts the parser back in MTKSTP_SYNC - the same primitive
	 * wmt_lib_sw_rst() uses when it resets STP ("Reset STP data structure"). The reference
	 * port does the equivalent by hand ("stp_reset_seq_state + close/open/MODE/EN", their
	 * section 75.1); flushing the context is the in-tree way to say the same thing.
	 */
	WMT_INFO_FUNC("[A3] flushing the STP context the MCU restart invalidated\n");
	mtk_wcn_stp_flush_context();
	osal_sleep_ms(20);
	{
		INT32 iRetReset = -1;
		int try_no;

		for (try_no = 0; try_no < 3; try_no++) {
			iRetReset = wmt_core_init_script(init_table_3, osal_array_size(init_table_3));
			WMT_INFO_FUNC("[A3] reset ack after the patch set: %s (try %d, ret %d)\n",
				      iRetReset ? "no" : "yes", try_no, iRetReset);
			if (!iRetReset)
				break;
			osal_sleep_ms(A3_QUIET_MS);
		}
		iRet = iRetReset;
	}
	if (iRet) {
#if A3_RESET_BEST_EFFORT
		WMT_INFO_FUNC("[A3] set reset got no ack (%d), continuing best-effort\n", iRet);
		iRet = 0;
#else
		WMT_ERR_FUNC("init_table_3 fail(%d)\n", iRet);
		return -8;
#endif
	}
#endif

#if !A3_PATCH_ALL_AT_ONCE && A3_STP_RESYNC_AFTER_PATCH
	/*
	 * [A3] Bring the MCU back after the patch set, then rebuild STP - in that order.
	 *
	 * Measured state with the patches finally correct (EMI+0x78000 = 0, +0x14 = 0x60500096,
	 * both per-patch resets acknowledged):
	 *
	 *   reset ack after patch 1: yes (try 0, ret 0)
	 *   set_mcuclk_table_4 fail(-1)
	 *   set_chipid_script fail(-1)
	 *   set_wifi_ext_component_table fail(-1)
	 *   bt_tssi_from_wifi_table fail(-1)
	 *   init_coex fail(-1)
	 *   osc_type: evt len err(rx:0, exp:5)
	 *   WLAN block: WCIR 0x10000804, WHLPCR 0, driver-own fails 512 polls, cpupcr pinned
	 *   at 0xF00B1C3E inside patch 0's own body
	 *
	 * The last patch carries FRAG_LAST, so the ROM applies the set and the MCU starts running
	 * the patched code; from that moment nothing services WMT any more. Rebuilding STP alone
	 * does not help (that was measured in the previous build: STP resync done (ret 0), then the
	 * same eight failures). The reference port hit this exact wall and its fix, section 75.1, is
	 * a warm MCU reset followed by the STP rebuild:
	 *
	 *   spm: iso+rst asserted 0x10e, released 0x10d
	 *   warm reset from wmt_drv: hwcode 0x00000788 (ret 0), STP codes 0/0/0/0
	 *
	 * and the patch survives it because EMI outlives a CONSYS power cycle (their 66.2), so the
	 * restarted ROM finds the body we just delivered.
	 */
	WMT_INFO_FUNC("[A3] patch set delivered, restoring the MCU\n");
	osal_sleep_ms(A3_QUIET_MS);
	if (g_a3_tune.reset_mode == 1) {
		WMT_INFO_FUNC("[A3] reset_mode=1: SPM partial reset (iso+rst, no power gating)\n");
		consys_hw_spm_partial_reset();
	} else if (g_a3_tune.reset_mode == 2) {
		WMT_INFO_FUNC("[A3] reset_mode=2: CPU warm reset (AP_RGU bit only)\n");
		consys_hw_warm_reset();
	} else {
		WMT_INFO_FUNC("[A3] reset_mode=0: no reset after the patch set\n");
	}
	WMT_INFO_FUNC("[A3] cpupcr after the reset: 0x%08x (0x1170 = ROM idle, 0x6xxxxxxx = patched code)\n",
		      mtk_wcn_consys_read_cpupcr());

	/*
	 * [A3] Only rebuild STP - and only reset its sequence state - if the MCU was actually reset.
	 *
	 * mtk_wcn_stp_flush_context() calls stp_rest_ctx_state(), which zeroes the STP sequence:
	 *
	 *     txseq = 0, txack = 7, rxack = 7, expected_rxseq = 0, parser.state = MTKSTP_SYNC
	 *
	 * i.e. it pretends STP has just started. That is correct after a MCU reset, because the MCU
	 * really does restart its counters - but it used to run unconditionally, including with
	 * reset_mode = 0 where the MCU was never reset and is still counting from the last fragment it
	 * acknowledged (over 545 by then). From that point the host sent seq 0, 1, 2 ... while the MCU
	 * expected 546, 547 ... and dropped every frame. That is exactly the observed shape: the entire
	 * patch transfer succeeds, and not one command after it is ever answered.
	 *
	 * Stock never rebuilds STP mid-run, so with no MCU reset nothing may be flushed here.
	 */
	if (g_a3_tune.stp_resync) {
		wmt_core_stp_resync();
		mtk_wcn_stp_flush_context();
	}

	/*
	 * [A3] The full-mode switch is a WMT command (init_table_1_2, init_table_4), not a host-side
	 * bit: mtk_wcn_soc_sw_init() told the chip to go to full mode before the patch download. If
	 * the MCU restarted when it applied the patch, it may be back in its default MAND mode while
	 * the host believes full mode - and then every frame is framed differently on the two sides,
	 * which is exactly what "every command after the patches fails" looks like.
	 *
	 * This re-sends the sequence so both sides agree again. osal_assert inside the helper only
	 * prints, so a chip that does not answer here costs log lines, not a crash.
	 */
	if (g_a3_tune.reassert_full) {
		INT32 iRetFull;

		WMT_INFO_FUNC("[A3] reassert_full: sending the full-mode sequence after the patch set\n");
		iRetFull = _wmt_soc_mode_ctrl(MTKSTP_BTIF_FULL_MODE);
		WMT_INFO_FUNC("[A3] reassert_full: ret %d\n", iRetFull);
		a3_consys_state("after-reassert-full");
	}
	osal_sleep_ms(50);
	WMT_INFO_FUNC("[A3] MCU restored and STP rebuilt after the patch set\n");
	a3_consys_state("after-mcu-restore");
#endif

	/*
	 * [A3] Let the MCU finish whatever the patch started before the next command.
	 *
	 * Every command after the patch set fails today, and the first of them goes out within a few
	 * hundred milliseconds of the MCU jumping into the patched code. If the patched code is still
	 * initialising, those commands are simply not read. The reference port never hit this because
	 * its patches were delivered by 'modprobe wmt_drv' and the Wi-Fi probe happened much later,
	 * with the whole module load in between - a gap this port does not have when the patch and the
	 * probe happen inside the same func_on(WIFI).
	 */
	if (g_a3_tune.settle_ms > 0) {
		WMT_INFO_FUNC("[A3] settling %d ms before the first post-patch command\n",
			      g_a3_tune.settle_ms);
		osal_sleep_ms(g_a3_tune.settle_ms);
		a3_consys_state("after-settle");
	}

#if CFG_WMT_PATCH_DL_OPTM
	if (wmt_ic_ops_soc.icId != 0x6765 &&
	    wmt_ic_ops_soc.icId != 0x3967 &&
	    wmt_ic_ops_soc.icId != 0x6761) {
		if (wmt_ic_ops_soc.icId == 0x0279 ||
		    wmt_ic_ops_soc.icId == 0x0507 ||
		    wmt_ic_ops_soc.icId == 0x0713 ||
		    wmt_ic_ops_soc.icId == 0x0788 ||
		    wmt_ic_ops_soc.icId == 0x0688) {
			a3_consys_state("before-mcuclk4");
			if (g_a3_tune.skip_mcuclk4) {
				WMT_INFO_FUNC("[A3] set_mcuclk_table_4 skipped (skip_mcuclk4=1)\n");
				iRet = 0;
			} else {
				iRet = wmt_core_init_script(set_mcuclk_table_4, osal_array_size(set_mcuclk_table_4));
				if (iRet)
					WMT_ERR_FUNC("set_mcuclk_table_4 fail(%d)\n", iRet);
			}
			a3_consys_state("after-mcuclk4");
		} else {
			iRet = wmt_core_init_script(set_mcuclk_table_2, osal_array_size(set_mcuclk_table_2));
			if (iRet)
				WMT_ERR_FUNC("set_mcuclk_table_2 fail(%d)\n", iRet);
		}
	}
#endif

#else
	/* 6.3 Patch download */
	WMT_STEP_DO_ACTIONS_FUNC(STEP_TRIGGER_POINT_POWER_ON_BEFORE_SEND_DOWNLOAD_PATCH);
	iRet = mtk_wcn_soc_patch_dwn();
	/* If patch download fail, we just ignore this error and let chip init process goes on */
	if (iRet)
		WMT_ERR_FUNC("patch dwn fail (%d), just omit\n", iRet);

	/* 6.4. WMT Reset command */
	WMT_STEP_DO_ACTIONS_FUNC(STEP_TRIGGER_POINT_POWER_ON_BEFORE_CONNSYS_RESET);
	iRet = wmt_core_init_script(init_table_3, osal_array_size(init_table_3));
	if (iRet) {
		WMT_ERR_FUNC("init_table_3 fail(%d)\n", iRet);
		return -8;
	}
#endif

	/* PDA mode, enable full mode after patch download */
	if (pWmtHifConf->hifType == WMT_HIF_BTIF &&
	    emiInfo->pda_dl_patch_flag) {
		iRet = _wmt_soc_mode_ctrl(MTKSTP_BTIF_FULL_MODE);
		if (iRet)
			return iRet;
	}

	chipid = wmt_plat_get_soc_chipid();
	WMT_SET_CHIP_ID_CMD[5] = chipid & 0xff;
	WMT_SET_CHIP_ID_CMD[6] = (chipid >> 8) & 0xff;
	iRet = wmt_core_init_script(set_chipid_script, osal_array_size(set_chipid_script));
	if (iRet)
		WMT_ERR_FUNC("wmt_core:set_chipid_script %s(%d)\n", iRet ? "fail" : "ok", iRet);

	if (wmt_ic_ops_soc.icId == 0x6765 || wmt_ic_ops_soc.icId == 0x3967) {
		iRet = wmt_core_init_script_retry(get_a_die_script, osal_array_size(get_a_die_script), 1, 0);
		if (iRet) {
			WMT_ERR_FUNC("get_a_die_script fail(%d)\n", iRet);
#ifndef CFG_WMT_EVB
			osal_dbg_assert_aee("Connsys A-die is not exist", "Please check Connsys A-die\0");
#endif
			return -21;
		}
	}

#ifdef CFG_WMT_READ_EFUSE_VCN33
	/*get CrystalTiming value before set it */
	iRet = wmt_core_tx(get_efuse_vcn33_script[0].cmd, get_efuse_vcn33_script[0].cmdSz, &u4Res,
			MTK_WCN_BOOL_FALSE);
	if (iRet || (u4Res != get_efuse_vcn33_script[0].cmdSz)) {
		WMT_ERR_FUNC("WMT-CORE: write (%s) iRet(%d) cmd len err(%d, %d)\n",
				 get_efuse_vcn33_script[0].str, iRet, u4Res, get_efuse_vcn33_script[0].cmdSz);
	}
	/* EVENT BUF */
	osal_memset(get_efuse_vcn33_script[0].evt, 0, get_efuse_vcn33_script[0].evtSz);
	iRet = wmt_core_rx(get_efuse_vcn33_script[0].evt, get_efuse_vcn33_script[0].evtSz, &u4Res);
	if (iRet || (u4Res != get_efuse_vcn33_script[0].evtSz)) {
		WMT_ERR_FUNC("WMT-CORE: read (%s) iRet(%d) evt len err(rx:%d, exp:%d)\n",
				 get_efuse_vcn33_script[0].str, iRet, u4Res, get_efuse_vcn33_script[0].evtSz);
		mtk_wcn_stp_dbg_dump_package();
	}
	efuse_d3_vcn33 = WMT_GET_EFUSE_VCN33_EVT[5] & 0x03;
	WMT_INFO_FUNC("Read efuse to set PMIC voltage:(%d)\n", efuse_d3_vcn33);
	wmt_set_pmic_voltage(efuse_d3_vcn33);
#endif
	pWmtGenConf = wmt_get_gen_conf_pointer();
	if (wmt_ic_ops_soc.icId == 0x0279 ||
		wmt_ic_ops_soc.icId == 0x0507 ||
		wmt_ic_ops_soc.icId == 0x0713 ||
		wmt_ic_ops_soc.icId == 0x0788 ||
		wmt_ic_ops_soc.icId == 0x0688) {
		/* add WMT_COXE_CONFIG_EXT_COMPONENT_OPCODE command for 2G4 eLNA demand*/
		if (pWmtGenConf->coex_wmt_ext_component) {
			WMT_INFO_FUNC("coex_wmt_ext_component:0x%x\n", pWmtGenConf->coex_wmt_ext_component);
			set_wifi_ext_component_table[0].cmd[5] = pWmtGenConf->coex_wmt_ext_component;
		}
		iRet = wmt_core_init_script(set_wifi_ext_component_table,
				osal_array_size(set_wifi_ext_component_table));
		if (iRet)
			WMT_ERR_FUNC("wmt_core:set_wifi_ext_component_table %s(%d)\n",
					iRet ? "fail" : "ok", iRet);
	}

#if CFG_WMT_FILTER_MODE_SETTING
	if ((wmt_ic_ops_soc.icId == 0x6580) ||
		(wmt_ic_ops_soc.icId == 0x8163) ||
		(wmt_ic_ops_soc.icId == 0x6752) ||
		(wmt_ic_ops_soc.icId == 0x6582) ||
		(wmt_ic_ops_soc.icId == 0x6592) ||
		(wmt_ic_ops_soc.icId == 0x0279) ||
		(wmt_ic_ops_soc.icId == 0x0507) ||
		(wmt_ic_ops_soc.icId == 0x0326) ||
		(wmt_ic_ops_soc.icId == 0x0551) ||
		(wmt_ic_ops_soc.icId == 0x0321) ||
		(wmt_ic_ops_soc.icId == 0x0335) ||
		(wmt_ic_ops_soc.icId == 0x0688) ||
		(wmt_ic_ops_soc.icId == 0x0713) ||
		(wmt_ic_ops_soc.icId == 0x0788) ||
		(wmt_ic_ops_soc.icId == 0x0699) ||
		(wmt_ic_ops_soc.icId == 0x0337) ||
		(wmt_ic_ops_soc.icId == 0x6765) ||
		(wmt_ic_ops_soc.icId == 0x3967) ||
		(wmt_ic_ops_soc.icId == 0x6761) ||
		(wmt_ic_ops_soc.icId == 0x0633)) {
		wmt_stp_wifi_lte_coex();
		WMT_DBG_FUNC("wmt_stp_wifi_lte_coex done!\n");
	}
	if ((wmt_ic_ops_soc.icId == 0x6582) || (wmt_ic_ops_soc.icId == 0x6592)) {
		/*get gpio tdm req antsel number */
		ctrlPa1 = 0;
		ctrlPa2 = 0;
		wmt_core_ctrl(WMT_CTRL_GET_TDM_REQ_ANTSEL, &ctrlPa1, &ctrlPa2);
		WMT_INFO_FUNC("get GPIO TDM REQ ANTSEL number(%d)\n", ctrlPa1);
		/*set gpio tdm req antsel number to firmware */
		WMT_COEX_TDM_REQ_ANTSEL_NUM_CMD[5] = ctrlPa1;
		iRet = wmt_core_init_script(get_tdm_req_antsel_num_table,
		    osal_array_size(get_tdm_req_antsel_num_table));
		if (iRet)
			WMT_ERR_FUNC("get_tdm_req_antsel_num_table fail(%d)\n", iRet);
	}
#endif
	WMT_INFO_FUNC("bt_tssi_from_wifi=%d, bt_tssi_target=%d\n",
		      pWmtGenConf->bt_tssi_from_wifi, pWmtGenConf->bt_tssi_target);
	if (pWmtGenConf->bt_tssi_from_wifi) {
		if (wmt_ic_ops_soc.icId == 0x0713 ||
		    wmt_ic_ops_soc.icId == 0x6765 ||
		    wmt_ic_ops_soc.icId == 0x3967 ||
		    wmt_ic_ops_soc.icId == 0x6761 ||
		    wmt_ic_ops_soc.icId == 0x0788)
			WMT_BT_TSSI_FROM_WIFI_CONFIG_CMD[4] = 0x10;

		WMT_BT_TSSI_FROM_WIFI_CONFIG_CMD[5] = pWmtGenConf->bt_tssi_from_wifi;
		WMT_BT_TSSI_FROM_WIFI_CONFIG_CMD[6] = (pWmtGenConf->bt_tssi_target & 0x00FF) >> 0;
		WMT_BT_TSSI_FROM_WIFI_CONFIG_CMD[7] = (pWmtGenConf->bt_tssi_target & 0xFF00) >> 8;
		iRet = wmt_core_init_script(bt_tssi_from_wifi_table, osal_array_size(bt_tssi_from_wifi_table));
		if (iRet)
			WMT_ERR_FUNC("bt_tssi_from_wifi_table fail(%d)\n", iRet);
	}

	/* init epa before start RF calibration */
	/* for chip 0x6739 */
	iRet = wmt_stp_init_epa();

	if (iRet) {
		WMT_ERR_FUNC("init_epa fail(%d)\n", iRet);
		return -20;
	}

	/* for chip 0x6779 */
	iRet = wmt_stp_init_epa_elna();

	if (iRet) {
		WMT_ERR_FUNC("init_epa_elna fail(%d)\n", iRet);
		return -22;
	}

	iRet = wmt_stp_init_epa_elna_invert_cr();

	if (iRet) {
		WMT_ERR_FUNC("init_invert_cr fail(%d)\n", iRet);
#if A3_POST_PATCH_BEST_EFFORT
		iRet = 0;
#else
		return -23;
#endif
	}

	/* init coex before start RF calibration */
	if (wmt_ic_ops_soc.icId == 0x6765 ||
		wmt_ic_ops_soc.icId == 0x6761 ||
		wmt_ic_ops_soc.icId == 0x6768 ||
		wmt_ic_ops_soc.icId == 0x6785) {
		iRet = wmt_stp_init_coex();
		if (iRet) {
#if A3_POST_PATCH_BEST_EFFORT
			WMT_ERR_FUNC("init_coex fail(%d) - WMT link is dead, continuing: the WLAN\n", iRet);
			WMT_ERR_FUNC("probe uses MCIF, not WMT. See A3_POST_PATCH_BEST_EFFORT\n");
			iRet = 0;
#else
			WMT_ERR_FUNC("init_coex fail(%d)\n", iRet);
			return -10;
#endif
		}
		WMT_DBG_FUNC("init_coex ok\n");
	}

	/* 7. start RF calibration data */
	ctrlPa1 = BT_PALDO;
	ctrlPa2 = PALDO_ON;
	iRet = wmt_core_ctrl(WMT_CTRL_SOC_PALDO_CTRL, &ctrlPa1, &ctrlPa2);
	ctrlPa1 = WIFI_PALDO;
	ctrlPa2 = PALDO_ON;
	iRet = wmt_core_ctrl(WMT_CTRL_SOC_PALDO_CTRL, &ctrlPa1, &ctrlPa2);

	WMT_STEP_DO_ACTIONS_FUNC(STEP_TRIGGER_POINT_POWER_ON_BEFORE_BT_WIFI_CALIBRATION);
#if A3_SKIP_RF_CALIBRATION
	WMT_ERR_FUNC("[A3] RF calibration skipped (A3_SKIP_RF_CALIBRATION=1) - the WiFi that comes up is UNCALIBRATED\n");
#else
	iRet = wmt_core_init_script(calibration_table, osal_array_size(calibration_table));
	if (iRet) {
		/* pwrap_read(0x0210,&ctrlPa1); */
		/* pwrap_read(0x0212,&ctrlPa2); */
		/* WMT_ERR_FUNC("power status: 210:(%d),212:(%d)!\n", ctrlPa1, ctrlPa2); */
		WMT_ERR_FUNC("calibration_table fail(%d)\n", iRet);
#if A3_POST_PATCH_BEST_EFFORT
		iRet = 0;
#else
		return -9;
#endif
	}
#endif

	ctrlPa1 = BT_PALDO;
	ctrlPa2 = PALDO_OFF;
	iRet = wmt_core_ctrl(WMT_CTRL_SOC_PALDO_CTRL, &ctrlPa1, &ctrlPa2);
	ctrlPa1 = WIFI_PALDO;
	ctrlPa2 = PALDO_OFF;
	iRet = wmt_core_ctrl(WMT_CTRL_SOC_PALDO_CTRL, &ctrlPa1, &ctrlPa2);

	/* turn off VCN28 after reading efuse */
	ctrlPa1 = EFUSE_PALDO;
	ctrlPa2 = PALDO_OFF;
	iRet = wmt_core_ctrl(WMT_CTRL_SOC_PALDO_CTRL, &ctrlPa1, &ctrlPa2);

	if (wmt_ic_ops_soc.icId != 0x6765 &&
	    wmt_ic_ops_soc.icId != 0x3967 &&
	    wmt_ic_ops_soc.icId != 0x6768 &&
	    wmt_ic_ops_soc.icId != 0x6785 &&
	    wmt_ic_ops_soc.icId != 0x6761) {
		iRet = wmt_stp_init_coex();
		if (iRet) {
#if A3_POST_PATCH_BEST_EFFORT
			WMT_ERR_FUNC("init_coex fail(%d) - WMT link is dead, continuing: the WLAN probe\n", iRet);
			WMT_ERR_FUNC("uses MCIF, not WMT. See A3_POST_PATCH_BEST_EFFORT\n");
			iRet = 0;
#else
			WMT_ERR_FUNC("init_coex fail(%d)\n", iRet);
			return -10;
#endif
		}
		WMT_DBG_FUNC("init_coex ok\n");
	}

	if (wmt_ic_ops_soc.icId == 0x0788) {
		WMT_INFO_FUNC("coex_config_bt_ctrl:0x%x\n", pWmtGenConf->coex_config_bt_ctrl);
		coex_config_addjust_table[0].cmd[5] = pWmtGenConf->coex_config_bt_ctrl;
		WMT_INFO_FUNC("coex_config_bt_ctrl_mode:0x%x\n", pWmtGenConf->coex_config_bt_ctrl_mode);
		coex_config_addjust_table[0].cmd[6] = pWmtGenConf->coex_config_bt_ctrl_mode;
		WMT_INFO_FUNC("coex_config_bt_ctrl_rw:0x%x\n", pWmtGenConf->coex_config_bt_ctrl_rw);
		coex_config_addjust_table[0].cmd[7] = pWmtGenConf->coex_config_bt_ctrl_rw;

		WMT_INFO_FUNC("coex_config_addjust_opp_time_ratio:0x%x\n",
				pWmtGenConf->coex_config_addjust_opp_time_ratio);
		coex_config_addjust_table[1].cmd[5] = pWmtGenConf->coex_config_addjust_opp_time_ratio;
		WMT_INFO_FUNC("coex_config_addjust_opp_time_ratio_bt_slot:0x%x\n",
				pWmtGenConf->coex_config_addjust_opp_time_ratio_bt_slot);
		coex_config_addjust_table[1].cmd[6] =
			pWmtGenConf->coex_config_addjust_opp_time_ratio_bt_slot;
		WMT_INFO_FUNC("coex_config_addjust_opp_time_ratio_wifi_slot:0x%x\n",
				pWmtGenConf->coex_config_addjust_opp_time_ratio_wifi_slot);
		coex_config_addjust_table[1].cmd[7] =
			pWmtGenConf->coex_config_addjust_opp_time_ratio_wifi_slot;

		WMT_INFO_FUNC("coex_config_addjust_ble_scan_time_ratio:0x%x\n",
				pWmtGenConf->coex_config_addjust_ble_scan_time_ratio);
		coex_config_addjust_table[2].cmd[5] =
			pWmtGenConf->coex_config_addjust_ble_scan_time_ratio;
		WMT_INFO_FUNC("coex_config_addjust_ble_scan_time_ratio_bt_slot:0x%x\n",
				pWmtGenConf->coex_config_addjust_ble_scan_time_ratio_bt_slot);
		coex_config_addjust_table[2].cmd[6] =
			pWmtGenConf->coex_config_addjust_ble_scan_time_ratio_bt_slot;
		WMT_INFO_FUNC("coex_config_addjust_ble_scan_time_ratio_wifi_slot:0x%x\n",
				pWmtGenConf->coex_config_addjust_ble_scan_time_ratio_wifi_slot);
		coex_config_addjust_table[2].cmd[7] =
			pWmtGenConf->coex_config_addjust_ble_scan_time_ratio_wifi_slot;

		iRet = wmt_core_init_script(coex_config_addjust_table,
				osal_array_size(coex_config_addjust_table));
		if (iRet)
			WMT_ERR_FUNC("wmt_core:coex_config_addjust_table %s(%d)\n",
					iRet ? "fail" : "ok", iRet);
	}

#if CFG_WMT_CRYSTAL_TIMING_SET
	mtk_wcn_soc_crystal_triming_set();
#endif

#if CFG_WMT_SDIO_DRIVING_SET
	mtk_wcn_soc_set_sdio_driving();
#endif

	if (wmt_ic_ops_soc.icId != 0x6765 &&
	    wmt_ic_ops_soc.icId != 0x3967 &&
	    wmt_ic_ops_soc.icId != 0x6761) {
		if (mtk_wcn_soc_co_clock_get() == WMT_CO_CLOCK_EN) {
			WMT_INFO_FUNC("co-clock enabled.\n");

			iRet = wmt_core_init_script(osc_type_table, osal_array_size(osc_type_table));
			if (iRet) {
				WMT_ERR_FUNC("osc_type_table fail(%d), continues anyway\n", iRet);
#if A3_POST_PATCH_BEST_EFFORT
				iRet = 0;
#else
				return -11;
#endif
			}
		} else {
			WMT_WARN_FUNC("co-clock disabled.\n");
		}
	}
#if (MTK_WCN_CMB_MERGE_INTERFACE_SUPPORT)
	iRet = wmt_core_init_script(merge_pcm_table, osal_array_size(merge_pcm_table));
	if (iRet) {
		WMT_ERR_FUNC("merge_pcm_table fail(%d), continues anyway\n", iRet);
#if A3_POST_PATCH_BEST_EFFORT
		iRet = 0;
#else
		return -12;
#endif
	}
#endif

	/* 15. Set FM strap */
	WMT_STRAP_CONF_CMD_FM_COMM[5] = (UINT8) pWmtHifConf->au4StrapConf[0];
	WMT_STRAP_CONF_EVT[5] = (UINT8) pWmtHifConf->au4StrapConf[0];
	iRet = wmt_core_init_script(init_table_5_1, osal_array_size(init_table_5_1));
	if (iRet) {
		WMT_ERR_FUNC("init_table_5_1 fm mode(%d) fail(%d)\n", pWmtHifConf->au4StrapConf[0], iRet);
#if A3_POST_PATCH_BEST_EFFORT
		/*
		 * [A3] This step configures the FM strap, which WiFi does not use. It arrives here
		 * after the ROM patch has been delivered, i.e. exactly in the window where the WMT
		 * link is out of step, and it was the last thing keeping func_on from running - and
		 * therefore keeping the WLAN probe from ever executing. FM can be fixed later; it
		 * must not decide whether WiFi gets a probe.
		 */
		WMT_ERR_FUNC("[A3] fm strap failed - irrelevant for WiFi, continuing to the WLAN probe\n");
		iRet = 0;
#else
		return -13;
#endif
	}
	WMT_DBG_FUNC("set fm mode (%d) ok\n", pWmtHifConf->au4StrapConf[0]);

#if CFG_SET_OPT_REG		/*set registers */
	iRet = wmt_core_init_script(set_registers, osal_array_size(set_registers));
	if (iRet) {
		WMT_ERR_FUNC("set_registers fail(%d)", iRet);
		#if A3_POST_PATCH_BEST_EFFORT
		iRet = 0;
		#else
		return -14;
		#endif
	}
#endif

#if CFG_WMT_COREDUMP_ENABLE
	/*Open Core Dump Function @QC begin */
	mtk_wcn_stp_coredump_flag_ctrl(1);
#endif
	if (wmt_ic_ops_soc.icId != 0x6765 &&
	    wmt_ic_ops_soc.icId != 0x3967 &&
	    wmt_ic_ops_soc.icId != 0x6761) {
		if (mtk_wcn_stp_coredump_flag_get() != 0) {
			iRet = wmt_core_init_script(init_table_6, osal_array_size(init_table_6));
			if (iRet) {
				WMT_ERR_FUNC("init_table_6 core dump setting fail(%d)\n", iRet);
				#if A3_POST_PATCH_BEST_EFFORT
				iRet = 0;
				#else
				return -15;
				#endif
			}
			WMT_DBG_FUNC("enable soc_consys firmware coredump\n");
		} else {
			WMT_DBG_FUNC("disable soc_consys firmware coredump\n");
		}
	}

#if CFG_WMT_WIFI_5G_SUPPORT
	dDieChipid = wmt_ic_ops_soc.icId;
	WMT_DBG_FUNC("current SOC chipid is 0x%x\n", dDieChipid);
	if (dDieChipid == 0X6592) {
		/* read A die chipid by wmt cmd */
		iRet =
		    wmt_core_tx((PUINT8) &WMT_GET_SOC_ADIE_CHIPID_CMD[0], sizeof(WMT_GET_SOC_ADIE_CHIPID_CMD), &u4Res,
				MTK_WCN_BOOL_FALSE);
		if (iRet || (u4Res != sizeof(WMT_GET_SOC_ADIE_CHIPID_CMD))) {
			WMT_ERR_FUNC("wmt_core:read A die chipid CMD fail(%d),size(%d)\n", iRet, u4Res);
			#if A3_POST_PATCH_BEST_EFFORT
			iRet = 0;
			#else
			return -16;
			#endif
		}
		osal_memset(evtbuf, 0, sizeof(evtbuf));
		iRet = wmt_core_rx(evtbuf, sizeof(WMT_GET_SOC_ADIE_CHIPID_EVT), &u4Res);
		if (iRet || (u4Res != sizeof(WMT_GET_SOC_ADIE_CHIPID_EVT))) {
			WMT_ERR_FUNC("wmt_core:read A die chipid EVT fail(%d),size(%d)\n", iRet, u4Res);
			WMT_INFO_FUNC("buf:[%2X,%2X,%2X,%2X,%2X] evt:[%2X,%2X,%2X,%2X,%2X]\n",
					evtbuf[0], evtbuf[1], evtbuf[2], evtbuf[3], evtbuf[4],
					WMT_GET_SOC_ADIE_CHIPID_EVT[0],
					WMT_GET_SOC_ADIE_CHIPID_EVT[1],
					WMT_GET_SOC_ADIE_CHIPID_EVT[2],
					WMT_GET_SOC_ADIE_CHIPID_EVT[3],
					WMT_GET_SOC_ADIE_CHIPID_EVT[4]);
			mtk_wcn_stp_dbg_dump_package();
			#if A3_POST_PATCH_BEST_EFFORT
			iRet = 0;
			#else
			return -17;
			#endif
		}

		osal_memcpy(&aDieChipid, &evtbuf[u4Res - 2], 2);
		WMT_INFO_FUNC("get SOC A die chipid(0x%x)\n", aDieChipid);

		if (aDieChipid == 0x6625) {
			iRet =
			    wmt_core_tx((PUINT8) &WMT_GET_SOC_6625_L_CMD[0], sizeof(WMT_GET_SOC_6625_L_CMD), &u4Res,
					MTK_WCN_BOOL_FALSE);
			if (iRet || (u4Res != sizeof(WMT_GET_SOC_6625_L_CMD)))
				WMT_ERR_FUNC("wmt_core:read A die efuse CMD fail(%d),size(%d)\n", iRet, u4Res);
			osal_memset(evtbuf, 0, sizeof(evtbuf));
			iRet = wmt_core_rx(evtbuf, sizeof(WMT_GET_SOC_6625_L_EVT), &u4Res);
			if (iRet || (u4Res != sizeof(WMT_GET_SOC_6625_L_EVT))) {
				WMT_ERR_FUNC("wmt_core:read A die efuse EVT fail(%d),size(%d)\n", iRet, u4Res);
				WMT_INFO_FUNC("buf:[%2X,%2X,%2X,%2X] evt:[%2X,%2X,%2X,%2X]\n",
						evtbuf[0], evtbuf[1], evtbuf[2], evtbuf[3],
						WMT_GET_SOC_6625_L_EVT[0],
						WMT_GET_SOC_6625_L_EVT[1],
						WMT_GET_SOC_6625_L_EVT[2],
						WMT_GET_SOC_6625_L_EVT[3]);
				mtk_wcn_stp_dbg_dump_package();
			}
			WMT_INFO_FUNC("read SOC Adie Efuse(0x120) value:0x%2x,0x%2x,0x%2x,0x%2x -> %s\n",
				      evtbuf[u4Res - 4], evtbuf[u4Res - 3], evtbuf[u4Res - 2], evtbuf[u4Res - 1],
				      evtbuf[u4Res - 2] == 0x31 ? "MT6625L" : "MT6625");
		}
		/* get PMIC chipid */

		ctrlData.ctrlId = WMT_CTRL_SOC_PALDO_CTRL;
		ctrlData.au4CtrlData[0] = PMIC_CHIPID_PALDO;
		ctrlData.au4CtrlData[1] = 0;
		iRet = wmt_ctrl(&ctrlData);
		if (iRet < 0) {
			WMT_ERR_FUNC("wmt_core: read PMIC chipid fail(%d)\n", iRet);
			#if A3_POST_PATCH_BEST_EFFORT
			iRet = 0;
			#else
			return -18;
			#endif
		}
		pmicChipid = ctrlData.au4CtrlData[2];
		WMT_INFO_FUNC("current PMIC chipid(0x%x)\n", pmicChipid);

		/* MT6625 & MT6322, write 1 to 0x0414[12] */
		/* MT6625 & MT6323, assert */
		/* MT6627 & (MT6322 or MT6323),write 0 to 0x0414[12] */

		switch (aDieChipid) {
		case 0x6625:
			if (pmicChipid == 0x6322 || pmicChipid == 0x6356) {
				WMT_INFO_FUNC("wmt-core:enable wifi 5G support\n");
				ctrlPa1 = WIFI_5G_PALDO;
				ctrlPa2 = PALDO_ON;
				wmt_core_ctrl(WMT_CTRL_SOC_PALDO_CTRL, &ctrlPa1, &ctrlPa2);
			} else if (pmicChipid == 0x6323) {
				osal_assert(0);
			} else {
				WMT_WARN_FUNC("wmt-core: unknown PMIC chipid\n");
			}
			break;
		case 0x6627:
			if ((pmicChipid == 0x6322) || (pmicChipid == 0x6323)) {
				WMT_INFO_FUNC("wmt-core: disable wifi 5G support\n");
				ctrlPa1 = WIFI_5G_PALDO;
				ctrlPa2 = PALDO_OFF;
				wmt_core_ctrl(WMT_CTRL_SOC_PALDO_CTRL, &ctrlPa1, &ctrlPa2);
			} else {
				WMT_WARN_FUNC("wmt-core: unknown PMIC chipid\n");
			}
			break;
		default:
			WMT_WARN_FUNC("wmt-core: unknown A die chipid(0x%x)\n", aDieChipid);
			break;
		}
	}
#endif

#if 1
	ctrlData.ctrlId = WMT_CTRL_SET_STP_DBG_INFO;
	ctrlData.au4CtrlData[0] = wmt_ic_ops_soc.icId;
	ctrlData.au4CtrlData[1] = (SIZE_T) gp_soc_info->cChipVersion;
	ctrlData.au4CtrlData[2] = (SIZE_T) &gp_soc_patch_info;
	iRet = wmt_ctrl(&ctrlData);
	if (iRet) {
		WMT_ERR_FUNC("set dump info fail(%d)\n", iRet);
		#if A3_POST_PATCH_BEST_EFFORT
		iRet = 0;
		#else
		return -19;
		#endif
	}
#endif

#if CFG_WMT_PS_SUPPORT
	osal_assert(gp_soc_info != NULL);
	if (gp_soc_info != NULL) {
		/*
		 * [A3] Keep power save off during bring-up.
		 *
		 * The device log ends with
		 *   [AF FUNC ON]status(... coredump:2 wmt:2 ... stp:0)
		 *   _stp_psm_disable: ERROR! ***PSM Disable Fail***
		 * i.e. the STP driver status is off and the PSM state machine cannot be torn down, and from
		 * there wmt_core_tx writes 0 bytes - the command never leaves the host.
		 *
		 * The reference port reached the same conclusion from the other side (its 0045): a sleeping
		 * firmware stops answering the HIF aperture on this chip, so bring-up runs with power save
		 * off. This port enabled it at the end of every power-on instead.
		 */
		if (g_a3_tune.psm_enable && gp_soc_info->bPsmSupport != MTK_WCN_BOOL_FALSE) {
			WMT_INFO_FUNC("[A3] PSM enabled (psm_enable=1)\n");
			wmt_lib_ps_enable();
		} else {
			WMT_INFO_FUNC("[A3] PSM kept off for bring-up (psm_enable=0)\n");
			wmt_lib_ps_disable();
		}
	}
#endif

	WMT_STEP_DO_ACTIONS_FUNC(STEP_TRIGGER_POINT_POWER_ON_END);

	/* [A3] Last marker of the reference port's power-on trace (their 84.3: power-on-end). */
	a3_consys_state("power-on-end");

	return 0;
}

static INT32 mtk_wcn_soc_sw_deinit(P_WMT_HIF_CONF pWmtHifConf)
{
	WMT_DBG_FUNC(" start\n");

#if CFG_WMT_PS_SUPPORT
	osal_assert(gp_soc_info != NULL);
	if ((gp_soc_info != NULL)
	    && (gp_soc_info->bPsmSupport != MTK_WCN_BOOL_FALSE)) {
		wmt_lib_ps_disable();
	}
#endif

	gp_soc_info = NULL;

	return 0;
}

static INT32 mtk_wcn_soc_aif_ctrl(WMT_IC_PIN_STATE state, UINT32 flag)
{
	INT32 ret = -1;
	UINT32 val;

	if ((flag & WMT_LIB_AIF_FLAG_MASK) == WMT_LIB_AIF_FLAG_SHARE) {
		WMT_INFO_FUNC("PCM & I2S PIN SHARE\n");
#if 0
		switch (state) {
		case WMT_IC_AIF_0:
			/* BT_PCM_OFF & FM line in/out */
			val = 0x00000770;
			ret = wmt_core_reg_rw_raw(1, 0x80050140, &val, 0x00000FF0);
			val = 0x00000000;
			ret += wmt_core_reg_rw_raw(1, 0x80050150, &val, 0x00000800);
			break;

		case WMT_IC_AIF_1:
			/* BT_PCM_ON & FM line in/out */
			val = 0x00000700;
			ret = wmt_core_reg_rw_raw(1, 0x80050140, &val, 0x00000FF0);
			val = 0x00000000;
			ret += wmt_core_reg_rw_raw(1, 0x80050150, &val, 0x00000800);
			break;

		case WMT_IC_AIF_2:
			/* BT_PCM_OFF & FM I2S */
			val = 0x00000710;
			ret = wmt_core_reg_rw_raw(1, 0x80050140, &val, 0x00000FF0);
			val = 0x00000800;	/* 800:3-wire, 000: 4-wire */
			ret += wmt_core_reg_rw_raw(1, 0x80050150, &val, 0x00000800);
			break;
		default:
			WMT_ERR_FUNC("unsupported state (%d)\n", state);
			ret = -1;
			break;
		}
#else
		WMT_WARN_FUNC("TBD!!");
		ret = 0;
#endif
	} else {
		/*PCM & I2S separate */
		WMT_INFO_FUNC("PCM & I2S PIN SEPARATE\n");
#if 0
		switch (state) {
		case WMT_IC_AIF_0:
			/* BT_PCM_OFF & FM line in/out */
			val = 0x00000770;
			ret = wmt_core_reg_rw_raw(1, 0x80050140, &val, 0x00000FF0);
			val = 0x00000000;
			ret += wmt_core_reg_rw_raw(1, 0x80050150, &val, 0x00000800);
			break;

		case WMT_IC_AIF_1:
			/* BT_PCM_ON & FM line in/out */
			val = 0x00000700;
			ret = wmt_core_reg_rw_raw(1, 0x80050140, &val, 0x00000FF0);
			val = 0x00000000;
			ret += wmt_core_reg_rw_raw(1, 0x80050150, &val, 0x00000800);
			break;

		case WMT_IC_AIF_2:
			/* BT_PCM_OFF & FM I2S */
			val = 0x00000070;
			ret = wmt_core_reg_rw_raw(1, 0x80050140, &val, 0x00000FF0);
			val = 0x00000800;	/* 800:3-wire, 000: 4-wire */
			ret += wmt_core_reg_rw_raw(1, 0x80050150, &val, 0x00000800);

			break;
		case WMT_IC_AIF_3:
			val = 0x00000000;
			ret = wmt_core_reg_rw_raw(1, 0x80050140, &val, 0x00000FF0);
			val = 0x00000800;	/* 800:3-wire, 000: 4-wire */
			ret += wmt_core_reg_rw_raw(1, 0x80050150, &val, 0x00000800);

			break;
		default:
			WMT_ERR_FUNC("unsupported state (%d)\n", state);
			ret = -1;
			break;
		}
#else
		switch (state) {
		case WMT_IC_AIF_0:
			/* BT_PCM_OFF & FM line in/out */
			ret = 0;
			break;
		case WMT_IC_AIF_1:
			/* BT_PCM_ON & FM line in/out */
			ret = 0;
			break;

		case WMT_IC_AIF_2:
			/* BT_PCM_OFF & FM I2S */
			val = 0x01110000;
			ret = wmt_core_reg_rw_raw(1, 0x80050078, &val, 0x0FFF0000);

			break;
		case WMT_IC_AIF_3:
			ret = 0;
			break;

		default:
			WMT_ERR_FUNC("unsupported state (%d)\n", state);
			ret = -1;
			break;
		}
#endif
	}

	if (!ret)
		WMT_WARN_FUNC("new state(%d) fail(%d)\n", state, ret);
	WMT_INFO_FUNC("new state(%d) ok\n", state);

	return ret;
}

static INT32 mtk_wcn_soc_gps_sync_ctrl(WMT_IC_PIN_STATE state, UINT32 flag)
{
	INT32 iRet = -1;
	UINT32 uVal = 0;

	/* gen3(6631) CONSYS can not access reg:0x80050078 and no need to do GPS SYNC
	 * may cause bus hang
	 */
	if (wmt_ic_ops_soc.icId != 0x0279 &&
		wmt_ic_ops_soc.icId != 0x0507 &&
		wmt_ic_ops_soc.icId != 0x0713 &&
		wmt_ic_ops_soc.icId != 0x0788 &&
		wmt_ic_ops_soc.icId != 0x6765 &&
		wmt_ic_ops_soc.icId != 0x3967 &&
		wmt_ic_ops_soc.icId != 0x6761 &&
		wmt_ic_ops_soc.icId != 0x0688) {
		if (state == WMT_IC_PIN_MUX)
			uVal = 0x1 << 28;
		else
			uVal = 0x5 << 28;
		iRet = wmt_core_reg_rw_raw(1, 0x80050078, &uVal, 0x7 << 28);
		if (iRet)
			WMT_ERR_FUNC("gps_sync pin ctrl failed, iRet(%d)\n", iRet);
	} else
		WMT_INFO_FUNC("This chip no need to sync GPS and MODEM!\n");

	/* anyway, we return 0 */
	return 0;
}

static INT32 mtk_wcn_soc_pin_ctrl(WMT_IC_PIN_ID id, WMT_IC_PIN_STATE state, UINT32 flag)
{
	INT32 ret;

	WMT_DBG_FUNC("ic pin id:%d, state:%d, flag:0x%x\n", id, state, flag);

	ret = -1;
	switch (id) {
	case WMT_IC_PIN_AUDIO:
		ret = mtk_wcn_soc_aif_ctrl(state, flag);
		break;

	case WMT_IC_PIN_EEDI:
		WMT_WARN_FUNC("TBD!!");
		/* We just return 0 here, prevent from WMT-FUNC do other register read/write */
		ret = 0;
		break;

	case WMT_IC_PIN_EEDO:
		WMT_WARN_FUNC("TBD!!");
		/* We just return 0 here, prevent from WMT-FUNC do other register read/write */
		ret = 0;
		break;
	case WMT_IC_PIN_GSYNC:
		ret = mtk_wcn_soc_gps_sync_ctrl(state, flag);
		break;
	default:
		break;
	}
	WMT_INFO_FUNC("ret = (%d)\n", ret);

	return ret;
}

INT32 mtk_wcn_soc_co_clock_ctrl(WMT_CO_CLOCK on)
{
	INT32 iRet = 0;

	if ((on >= WMT_CO_CLOCK_DIS) && (on < WMT_CO_CLOCK_MAX)) {
		gCoClockEn = on;
	} else {
		WMT_DBG_FUNC("0x%x: error parameter:%d\n", wmt_ic_ops_soc.icId, on);
		iRet = -1;
	}
	WMT_DBG_FUNC("0x%x: Co-clock %s\n", wmt_ic_ops_soc.icId,
		     (gCoClockEn == WMT_CO_CLOCK_DIS) ? "disabled" : "enabled");

	return iRet;
}

static MTK_WCN_BOOL mtk_wcn_soc_quick_sleep_flag_get(VOID)
{
	return MTK_WCN_BOOL_TRUE;
}

static MTK_WCN_BOOL mtk_wcn_soc_aee_dump_flag_get(VOID)
{
	return MTK_WCN_BOOL_FALSE;
}
static MTK_WCN_BOOL mtk_wcn_soc_trigger_assert(VOID)
{
	INT32 ret = 0;
	UINT32 u4Res;
	UINT32 tstCmdSz = 0;
	UINT32 tstEvtSz = 0;
	UINT8 tstCmd[64];
	UINT8 tstEvt[64];
	UINT8 WMT_ASSERT_CMD[] = { 0x01, 0x02, 0x01, 0x00, 0x08 };
	UINT8 WMT_ASSERT_EVT[] = { 0x02, 0x02, 0x00, 0x00, 0x00 };

	WMT_INFO_FUNC("Send Assert command !\n");
	tstCmdSz = osal_sizeof(WMT_ASSERT_CMD);
	tstEvtSz = osal_sizeof(WMT_ASSERT_EVT);
	osal_memcpy(tstCmd, WMT_ASSERT_CMD, tstCmdSz);
	osal_memcpy(tstEvt, WMT_ASSERT_EVT, tstEvtSz);

	ret = wmt_core_tx((PUINT8) tstCmd, tstCmdSz, &u4Res, MTK_WCN_BOOL_FALSE);
	if (ret || (u4Res != tstCmdSz)) {
		WMT_ERR_FUNC("WMT-CORE: wmt_cmd_test iRet(%d) cmd len err(%d, %d)\n", ret, u4Res,
			     tstCmdSz);
		ret = -1;
	}
	return (ret == 0);
}

WMT_CO_CLOCK mtk_wcn_soc_co_clock_get(VOID)
{
	return gCoClockEn;
}

static INT32 mtk_wcn_soc_ver_check(VOID)
{
	UINT32 hw_ver;
	UINT32 fw_ver;
	INT32 iret;
	const WMT_IC_INFO_S *p_info;
	unsigned long ctrlPa1;
	unsigned long ctrlPa2;

	/* 1. identify chip versions: HVR(HW_VER) and FVR(FW_VER) */
	WMT_LOUD_FUNC("0x%x: before read hw_ver (hw version)\n", wmt_ic_ops_soc.icId);
	iret = wmt_core_reg_rw_raw(0, GEN_HVR, &hw_ver, GEN_VER_MASK);
	if (iret) {
		WMT_ERR_FUNC("0x%x: read hw_ver fail:%d\n", wmt_ic_ops_soc.icId, iret);
		return -2;
	}
	WMT_DBG_FUNC("0x%x: read hw_ver (hw version) (0x%x)\n", wmt_ic_ops_soc.icId, hw_ver);

	WMT_LOUD_FUNC("0x%x: before fw_ver (rom version)\n", wmt_ic_ops_soc.icId);
	wmt_core_reg_rw_raw(0, GEN_FVR, &fw_ver, GEN_VER_MASK);
	if (iret) {
		WMT_ERR_FUNC("0x%x: read fw_ver fail:%d\n", wmt_ic_ops_soc.icId, iret);
		return -2;
	}
	WMT_DBG_FUNC("0x%x: read fw_ver (rom version) (0x%x)\n", wmt_ic_ops_soc.icId, fw_ver);

	p_info = mtk_wcn_soc_find_wmt_ic_info(hw_ver);
	if (p_info == NULL) {
		WMT_ERR_FUNC("0x%x: hw_ver(0x%x) find wmt ic info fail\n", wmt_ic_ops_soc.icId);
		return -3;
	}
	WMT_WARN_FUNC("0x%x: ic info: %s.%s (0x%x/0x%x, WMTHWVER:%d, patch_ext:%s)\n",
		      wmt_ic_ops_soc.icId, p_info->cChipName, p_info->cChipVersion,
		      hw_ver, fw_ver, p_info->eWmtHwVer, p_info->cPatchNameExt);

	/* hw id & version */
	ctrlPa1 = (wmt_ic_ops_soc.icId << 16) | (hw_ver & 0x0000FFFF);
	/* translated hw version & fw rom version */
	ctrlPa2 = ((UINT32) (p_info->eWmtHwVer) << 16) | (fw_ver & 0x0000FFFF);

	iret = wmt_core_ctrl(WMT_CTRL_HWIDVER_SET, &ctrlPa1, &ctrlPa2);
	if (iret)
		WMT_WARN_FUNC("0x%x: WMT_CTRL_HWIDVER_SET fail(%d)\n", wmt_ic_ops_soc.icId, iret);

	gp_soc_info = p_info;
	return 0;
}

static const WMT_IC_INFO_S *mtk_wcn_soc_find_wmt_ic_info(const UINT32 hw_ver)
{
	/* match chipversion with u4HwVer item in mtk_wcn_soc_info_table */
	const UINT32 size = osal_array_size(mtk_wcn_soc_info_table);
	INT32 index = 0;

	/* George: reverse the search order to favor newer version products
	* TODO:[FixMe][GeorgeKuo] Remove full match once API wmt_lib_get_hwver()
	* is changed correctly in the future!!
	* Leave full match here is a workaround for GPS to distinguish E3/E4 ICs.
	*/
	index = size - 1;
	/* full match */
	while ((index >= 0) && (hw_ver != mtk_wcn_soc_info_table[index].u4HwVer))
		--index;
	if (index >= 0) {
		WMT_DBG_FUNC("found ic info(0x%x) by full match! index:%d\n", hw_ver, index);
		return &mtk_wcn_soc_info_table[index];
	}

	WMT_WARN_FUNC("find no ic info for (0x%x) by full match!try major num match!\n", hw_ver);

	/* George: The ONLY CORRECT method to find supported hw table. Match MAJOR
	 * NUM only can help us support future minor hw ECO, or fab switch, etc.
	 * FULL matching eliminate such flexibility and software package have to be
	 * updated EACH TIME even when minor hw ECO or fab switch!!!
	 */
	/* George: reverse the search order to favor newer version products */
	index = size - 1;
	/* major num match */
	while ((index >= 0) &&
		(MAJORNUM(hw_ver) != MAJORNUM(mtk_wcn_soc_info_table[index].u4HwVer))) {
		--index;
	}
	if (index >= 0) {
		WMT_DBG_FUNC("0x%x: found ic info for hw_ver(0x%x) by major num! index:%d\n",
			wmt_ic_ops_soc.icId, hw_ver, index);
		return &mtk_wcn_soc_info_table[index];
	}

	WMT_ERR_FUNC("0x%x: find no ic info for hw_ver(0x%x) by full match nor major num match!\n",
			wmt_ic_ops_soc.icId, hw_ver);
	WMT_ERR_FUNC("Set default chip version: E1!\n");
	return &mtk_wcn_soc_info_table[0];
}

#if CFG_WMT_FILTER_MODE_SETTING
static INT32 wmt_stp_wifi_lte_coex(VOID)
{
	INT32 iRet;
	unsigned long addr;
	WMT_GEN_CONF *pWmtGenConf;

	/*Get wmt config */
	iRet = wmt_core_ctrl(WMT_CTRL_GET_WMT_CONF, &addr, 0);
	if (iRet) {
		WMT_ERR_FUNC("ctrl GET_WMT_CONF fail(%d)\n", iRet);
		return -2;
	}
	WMT_DBG_FUNC("ctrl GET_WMT_CONF ok(0x%08lx)\n", addr);

	pWmtGenConf = (P_WMT_GEN_CONF) addr;

	/*Check if WMT.cfg exists */
	if (pWmtGenConf->cfgExist == 0) {
		WMT_INFO_FUNC("cfgExist == 0, skip config chip\n");
		/*if WMT.cfg not existed, still return success and adopt the default value */
		return 0;
	}

	osal_sleep_ms(5);

	if (pWmtGenConf->coex_wmt_filter_mode == 0) {
		WMT_STEP_DO_ACTIONS_FUNC(STEP_TRIGGER_POINT_POWER_ON_BEFORE_SET_WIFI_LTE_COEX);
		if ((wmt_ic_ops_soc.icId == 0x6752) ||
		    (wmt_ic_ops_soc.icId == 0x6580) ||
		    (wmt_ic_ops_soc.icId == 0x8163) ||
		    (wmt_ic_ops_soc.icId == 0x0326) ||
		    (wmt_ic_ops_soc.icId == 0x0551) ||
		    (wmt_ic_ops_soc.icId == 0x0699) ||
		    (wmt_ic_ops_soc.icId == 0x0321) ||
		    (wmt_ic_ops_soc.icId == 0x0335) ||
		    (wmt_ic_ops_soc.icId == 0x0337) ||
		    (wmt_ic_ops_soc.icId == 0x0633)) {
			iRet =
			    wmt_core_init_script(set_wifi_lte_coex_table_1, osal_array_size(set_wifi_lte_coex_table_1));
			WMT_DBG_FUNC("wmt_core:set_wifi_lte_coex_table_1 %s(%d)\n", iRet ? "fail" : "ok", iRet);
		} else if (wmt_ic_ops_soc.icId == 0x0279 ||
				wmt_ic_ops_soc.icId == 0x0507 ||
				wmt_ic_ops_soc.icId == 0x0713 ||
				wmt_ic_ops_soc.icId == 0x0788 ||
				wmt_ic_ops_soc.icId == 0x0688) {
			/* add WMT_COXE_CONFIG_EXT_COMPONENT_OPCODE command for 2G4 eLNA demand*/
			if (pWmtGenConf->coex_wmt_ext_component) {
				WMT_INFO_FUNC("coex_wmt_ext_component:0x%x\n", pWmtGenConf->coex_wmt_ext_component);
				set_wifi_lte_coex_table_2[0].cmd[5] = pWmtGenConf->coex_wmt_ext_component;
			}
			iRet =
			    wmt_core_init_script(set_wifi_lte_coex_table_2, osal_array_size(set_wifi_lte_coex_table_2));
			WMT_DBG_FUNC("wmt_core:set_wifi_lte_coex_table_2 %s(%d)\n", iRet ? "fail" : "ok", iRet);
		} else if (wmt_ic_ops_soc.icId == 0x6765 ||
			   wmt_ic_ops_soc.icId == 0x3967 ||
			   wmt_ic_ops_soc.icId == 0x6761) {
			iRet =
			    wmt_core_init_script(set_wifi_lte_coex_table_3,
					    osal_array_size(set_wifi_lte_coex_table_3));
			WMT_DBG_FUNC("wmt_core:set_wifi_lte_coex_table_3 %s(%d)\n",
					iRet ? "fail" : "ok", iRet);
		} else {
			iRet =
			    wmt_core_init_script(set_wifi_lte_coex_table_0, osal_array_size(set_wifi_lte_coex_table_0));
			WMT_DBG_FUNC("wmt_core:set_wifi_lte_coex_table_0 %s(%d)\n", iRet ? "fail" : "ok", iRet);
		}
	}

	return iRet;
}
#endif

static INT32 wmt_stp_init_coex(VOID)
{
	INT32 iRet;
	unsigned long addr;
	WMT_GEN_CONF *pWmtGenConf;

#define COEX_WMT  0

#if CFG_SUBSYS_COEX_NEED
	/* no need for MT6628 */
#define COEX_BT   1
#define COEX_WIFI 2
#define COEX_PTA  3
#define COEX_MISC 4
#else
#define COEX_WIFI_PATH 1
#define COEX_EXT_ELAN_GAIN_P1 2
#define COEX_EXT_EPA_MODE 3
#endif
#define WMT_COXE_CONFIG_ADJUST_ANTENNA_OPCODE 6

	/*Get wmt config */
	iRet = wmt_core_ctrl(WMT_CTRL_GET_WMT_CONF, &addr, 0);
	if (iRet) {
		WMT_ERR_FUNC("ctrl GET_WMT_CONF fail(%d)\n", iRet);
		return -2;
	}
	WMT_INFO_FUNC("ctrl GET_WMT_CONF ok(0x%08lx)\n", addr);

	pWmtGenConf = (P_WMT_GEN_CONF) addr;

	/*Check if WMT.cfg exists */
	if (pWmtGenConf->cfgExist == 0) {
		WMT_INFO_FUNC("cfgExist == 0, skip config chip\n");
		/*if WMT.cfg not existed, still return success and adopt the default value */
		return 0;
	}

	if (wmt_ic_ops_soc.icId == 0x6765 ||
		wmt_ic_ops_soc.icId == 0x6761 ||
		wmt_ic_ops_soc.icId == 0x6768 ||
		wmt_ic_ops_soc.icId == 0x6785) {
		WMT_INFO_FUNC("elna_gain_p1_support:0x%x\n", pWmtGenConf->coex_wmt_ext_elna_gain_p1_support);
		if (pWmtGenConf->coex_wmt_ext_elna_gain_p1_support != 1)
			return 0;
	}

	/*Dump the coex-related info */
	WMT_DBG_FUNC("coex_wmt_ant_mode:0x%x, coex_wmt_wifi_path:0x%x\n",
			pWmtGenConf->coex_wmt_ant_mode, pWmtGenConf->coex_wmt_wifi_path);
#if CFG_SUBSYS_COEX_NEED
	WMT_DBG_FUNC("coex_bt:0x%x 0x%x 0x%x 0x%x 0x%x 0x%x\n",
		     pWmtGenConf->coex_bt_rssi_upper_limit,
		     pWmtGenConf->coex_bt_rssi_mid_limit,
		     pWmtGenConf->coex_bt_rssi_lower_limit,
		     pWmtGenConf->coex_bt_pwr_high, pWmtGenConf->coex_bt_pwr_mid, pWmtGenConf->coex_bt_pwr_low);
	WMT_DBG_FUNC("coex_wifi:0x%x 0x%x 0x%x 0x%x 0x%x 0x%x\n",
		     pWmtGenConf->coex_wifi_rssi_upper_limit,
		     pWmtGenConf->coex_wifi_rssi_mid_limit,
		     pWmtGenConf->coex_wifi_rssi_lower_limit,
		     pWmtGenConf->coex_wifi_pwr_high, pWmtGenConf->coex_wifi_pwr_mid, pWmtGenConf->coex_wifi_pwr_low);
	WMT_DBG_FUNC("coex_ext_pta:0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x\n",
		     pWmtGenConf->coex_ext_pta_hi_tx_tag,
		     pWmtGenConf->coex_ext_pta_hi_rx_tag,
		     pWmtGenConf->coex_ext_pta_lo_tx_tag,
		     pWmtGenConf->coex_ext_pta_lo_rx_tag,
		     pWmtGenConf->coex_ext_pta_sample_t1,
		     pWmtGenConf->coex_ext_pta_sample_t2, pWmtGenConf->coex_ext_pta_wifi_bt_con_trx);
	WMT_DBG_FUNC("coex_misc:0x%x 0x%x 0x%x\n",
		     pWmtGenConf->coex_misc_ext_pta_on, pWmtGenConf->coex_misc_ext_feature_set);
#endif

	/*command adjustion due to WMT.cfg */
	coex_table[COEX_WMT].cmd[4] = WMT_COXE_CONFIG_ADJUST_ANTENNA_OPCODE;
	coex_table[COEX_WMT].cmd[5] = pWmtGenConf->coex_wmt_ant_mode;
	if (gWmtDbgLvl >= WMT_LOG_DBG)
		wmt_core_dump_data(&coex_table[COEX_WMT].cmd[0], coex_table[COEX_WMT].str, coex_table[COEX_WMT].cmdSz);

#if CFG_SUBSYS_COEX_NEED
	coex_table[COEX_BT].cmd[9] = pWmtGenConf->coex_bt_rssi_upper_limit;
	coex_table[COEX_BT].cmd[10] = pWmtGenConf->coex_bt_rssi_mid_limit;
	coex_table[COEX_BT].cmd[11] = pWmtGenConf->coex_bt_rssi_lower_limit;
	coex_table[COEX_BT].cmd[12] = pWmtGenConf->coex_bt_pwr_high;
	coex_table[COEX_BT].cmd[13] = pWmtGenConf->coex_bt_pwr_mid;
	coex_table[COEX_BT].cmd[14] = pWmtGenConf->coex_bt_pwr_low;
	if (gWmtDbgLvl >= WMT_LOG_DBG)
		wmt_core_dump_data(&coex_table[COEX_BT].cmd[0], coex_table[COEX_BT].str, coex_table[COEX_BT].cmdSz);

	coex_table[COEX_WIFI].cmd[10] = pWmtGenConf->coex_wifi_rssi_upper_limit;
	coex_table[COEX_WIFI].cmd[11] = pWmtGenConf->coex_wifi_rssi_mid_limit;
	coex_table[COEX_WIFI].cmd[12] = pWmtGenConf->coex_wifi_rssi_lower_limit;
	coex_table[COEX_WIFI].cmd[13] = pWmtGenConf->coex_wifi_pwr_high;
	coex_table[COEX_WIFI].cmd[14] = pWmtGenConf->coex_wifi_pwr_mid;
	coex_table[COEX_WIFI].cmd[15] = pWmtGenConf->coex_wifi_pwr_low;
	if (gWmtDbgLvl >= WMT_LOG_DBG)
		wmt_core_dump_data(&coex_table[COEX_WIFI].cmd[0],
				   coex_table[COEX_WIFI].str, coex_table[COEX_WIFI].cmdSz);

	coex_table[COEX_PTA].cmd[5] = pWmtGenConf->coex_ext_pta_hi_tx_tag;
	coex_table[COEX_PTA].cmd[6] = pWmtGenConf->coex_ext_pta_hi_rx_tag;
	coex_table[COEX_PTA].cmd[7] = pWmtGenConf->coex_ext_pta_lo_tx_tag;
	coex_table[COEX_PTA].cmd[8] = pWmtGenConf->coex_ext_pta_lo_rx_tag;
	coex_table[COEX_PTA].cmd[9] = ((pWmtGenConf->coex_ext_pta_sample_t1 & 0xff00) >> 8);
	coex_table[COEX_PTA].cmd[10] = ((pWmtGenConf->coex_ext_pta_sample_t1 & 0x00ff) >> 0);
	coex_table[COEX_PTA].cmd[11] = ((pWmtGenConf->coex_ext_pta_sample_t2 & 0xff00) >> 8);
	coex_table[COEX_PTA].cmd[12] = ((pWmtGenConf->coex_ext_pta_sample_t2 & 0x00ff) >> 0);
	coex_table[COEX_PTA].cmd[13] = pWmtGenConf->coex_ext_pta_wifi_bt_con_trx;
	if (gWmtDbgLvl >= WMT_LOG_DBG)
		wmt_core_dump_data(&coex_table[COEX_PTA].cmd[0], coex_table[COEX_PTA].str, coex_table[COEX_PTA].cmdSz);

	osal_memcpy(&coex_table[COEX_MISC].cmd[5], &pWmtGenConf->coex_misc_ext_pta_on,
		    sizeof(pWmtGenConf->coex_misc_ext_pta_on));
	osal_memcpy(&coex_table[COEX_MISC].cmd[9], &pWmtGenConf->coex_misc_ext_feature_set,
		    sizeof(pWmtGenConf->coex_misc_ext_feature_set));

	wmt_core_dump_data(&coex_table[COEX_MISC].cmd[0], coex_table[COEX_MISC].str, coex_table[COEX_MISC].cmdSz);
#else
	coex_table[COEX_WIFI_PATH].cmd[5] =
		(UINT8)((pWmtGenConf->coex_wmt_wifi_path & 0x00FF) >> 0);
	coex_table[COEX_WIFI_PATH].cmd[6] =
		(UINT8)((pWmtGenConf->coex_wmt_wifi_path & 0xFF00) >> 8);

	if (gWmtDbgLvl >= WMT_LOG_DBG) {
		wmt_core_dump_data(&coex_table[COEX_WIFI_PATH].cmd[0],
				coex_table[COEX_WIFI_PATH].str, coex_table[COEX_WIFI_PATH].cmdSz);
	}

	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[5] = pWmtGenConf->coex_wmt_ext_elna_gain_p1_support;
	/* wmt_ext_elna_gain_p1 D0*/
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[6] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D0 & 0x000000FF) >> 0);
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[7] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D0 & 0x0000FF00) >> 8);
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[8] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D0 & 0x00FF0000) >> 16);
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[9] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D0 & 0xFF000000) >> 24);
	/* wmt_ext_elna_gain_p1 D1*/
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[10] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D1 & 0x000000FF) >> 0);
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[11] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D1 & 0x0000FF00) >> 8);
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[12] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D1 & 0x00FF0000) >> 16);
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[13] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D1 & 0xFF000000) >> 24);
	/* wmt_ext_elna_gain_p1 D2*/
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[14] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D2 & 0x000000FF) >> 0);
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[15] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D2 & 0x0000FF00) >> 8);
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[16] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D2 & 0x00FF0000) >> 16);
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[17] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D2 & 0xFF000000) >> 24);
	/* wmt_ext_elna_gain_p1 D3*/
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[18] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D3 & 0x000000FF) >> 0);
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[19] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D3 & 0x0000FF00) >> 8);
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[20] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D3 & 0x00FF0000) >> 16);
	coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[21] =
		(UINT8)((pWmtGenConf->coex_wmt_ext_elna_gain_p1_D3 & 0xFF000000) >> 24);

	if (gWmtDbgLvl >= WMT_LOG_DBG) {
		wmt_core_dump_data(&coex_table[COEX_EXT_ELAN_GAIN_P1].cmd[0],
				   coex_table[COEX_EXT_ELAN_GAIN_P1].str,
				   coex_table[COEX_EXT_ELAN_GAIN_P1].cmdSz);
	}

	coex_table[COEX_EXT_EPA_MODE].cmd[5] = pWmtGenConf->coex_wmt_ext_epa_mode;
#endif

	iRet = wmt_core_init_script(coex_table, ARRAY_SIZE(coex_table));

	return iRet;
}

static INT32 wmt_stp_init_epa(VOID)
{
	INT32 iRet;
	unsigned long addr;
	WMT_GEN_CONF *pWmtGenConf;

	/*Get wmt config */
	iRet = wmt_core_ctrl(WMT_CTRL_GET_WMT_CONF, &addr, 0);
	if (iRet) {
		WMT_ERR_FUNC("ctrl GET_WMT_CONF fail(%d)\n", iRet);
		return -2;
	}
	WMT_DBG_FUNC("ctrl GET_WMT_CONF ok(0x%08lx)\n", addr);

	pWmtGenConf = (P_WMT_GEN_CONF) addr;

	/*Check if WMT.cfg exists */
	if (pWmtGenConf->cfgExist == 0) {
		WMT_DBG_FUNC("cfgExist == 0, skip config chip\n");
		/*if WMT.cfg not existed, still return success and adopt the default value */
		return 0;
	}

	WMT_INFO_FUNC("epa_mode:0x%x\n", pWmtGenConf->coex_wmt_ant_mode_ex);

	if (pWmtGenConf->coex_wmt_ant_mode_ex != 1)
		return 0;

	epa_table[0].cmd[5] = pWmtGenConf->coex_wmt_ant_mode_ex;
	if (gWmtDbgLvl >= WMT_LOG_DBG)
		wmt_core_dump_data(&epa_table[0].cmd[0], epa_table[0].str, epa_table[0].cmdSz);
	iRet = wmt_core_init_script(epa_table, ARRAY_SIZE(epa_table));

	return iRet;
}

static INT32 wmt_stp_init_epa_elna(VOID)
{
	INT32 iRet;
	unsigned long addr;
	WMT_GEN_CONF *pWmtGenConf;
	struct init_script script[1];
	struct WMT_BYTE_ARRAY *ba;
	INT32 cmd_size;
	INT32 data_size;
	PUINT8 cmd;
	UINT16 index = 0;

	/*Get wmt config */
	iRet = wmt_core_ctrl(WMT_CTRL_GET_WMT_CONF, &addr, 0);
	if (iRet) {
		WMT_ERR_FUNC("ctrl GET_WMT_CONF fail(%d)\n", iRet);
		return -2;
	}
	WMT_DBG_FUNC("ctrl GET_WMT_CONF ok(0x%08lx)\n", addr);

	pWmtGenConf = (P_WMT_GEN_CONF) addr;

	/*Check if WMT.cfg exists */
	if (pWmtGenConf->cfgExist == 0) {
		WMT_DBG_FUNC("cfgExist == 0, skip config chip\n");
		/*if WMT.cfg not existed, still return success and adopt the default value */
		return 0;
	}

	if (pWmtGenConf->coex_wmt_epa_elna == NULL)
		return 0;

	ba = pWmtGenConf->coex_wmt_epa_elna;

	/* cmd_size = direction(1) + op(1) + length(2) + coex op(1) + data */
	cmd_size = ba->size + 5;
	cmd = (PUINT8)osal_malloc(cmd_size);

	if (cmd == NULL) {
		WMT_ERR_FUNC("failed to malloc when init epa elna\n");
		return -1;
	}

	/* 0x1: direction, 0x10: op code */
	cmd[index++] = 0x1;
	cmd[index++] = 0x10;

	/* add 1 for coex op id */
	data_size = ba->size + 1;
	/* assign data length */
	cmd[index++] = (data_size & 0x00FF) >> 0;
	cmd[index++] = (data_size & 0xFF00) >> 8;
	/* assign coex op id: 0x1D */
	cmd[index++] = 0x1D;

	osal_memcpy(&cmd[index], ba->data, ba->size);

	script[0].cmd = cmd;
	script[0].cmdSz = cmd_size;
	script[0].evt = WMT_EPA_ELNA_SETTING_CONFIG_EVT;
	script[0].evtSz = sizeof(WMT_EPA_ELNA_SETTING_CONFIG_EVT);
	script[0].str = "coex_wmt_epa_elna";

	if (gWmtDbgLvl >= WMT_LOG_DBG)
		wmt_core_dump_data(&(script[0].cmd[0]), script[0].str,
			script[0].cmdSz);

	iRet = wmt_core_init_script(script, ARRAY_SIZE(script));

	osal_free(cmd);
	return iRet;
}

static INT32 wmt_stp_init_epa_elna_invert_cr(VOID)
{
	INT32 iRet;
	UINT32 uVal = 0;
	unsigned long addr;
	WMT_GEN_CONF *pWmtGenConf;
	UINT32 default_invert_cr[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	UINT32 default_invert_bit[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	PINT8 pbuf;
	long res;
	PINT8 tok1, tok2;
	UINT32 item1, item2, item_index;
	UINT32 invert_cr, invert_bit;

	mtk_wcn_consys_ic_get_ant_sel_cr_addr(default_invert_cr, default_invert_bit);

	/*Get wmt config */
	iRet = wmt_core_ctrl(WMT_CTRL_GET_WMT_CONF, &addr, 0);
	if (iRet) {
		WMT_ERR_FUNC("ctrl GET_WMT_CONF fail(%d)\n", iRet);
		return -2;
	}
	WMT_INFO_FUNC("ctrl GET_WMT_CONF ok(0x%08lx)\n", addr);

	pWmtGenConf = (P_WMT_GEN_CONF) addr;

	/*Check if WMT.cfg exists */
	if (pWmtGenConf->cfgExist == 0) {
		WMT_DBG_FUNC("cfgExist == 0, skip config chip\n");
		/*if WMT.cfg not existed, still return success and adopt the default value */
		return 0;
	}

	WMT_DBG_FUNC("pWmtGenConf->coex_wmt_antsel_invert_support=[%s]\n",
		pWmtGenConf->coex_wmt_antsel_invert_support);

	if (pWmtGenConf->coex_wmt_antsel_invert_support == NULL ||
			osal_strlen(pWmtGenConf->coex_wmt_antsel_invert_support) <= 0)
		return 0;

	pbuf = osal_malloc(osal_strlen(pWmtGenConf->coex_wmt_antsel_invert_support)+1);
	if (pbuf == NULL) {
		WMT_ERR_FUNC("init_invert_cr, malloc fail, size %d\n",
			osal_strlen(pWmtGenConf->coex_wmt_antsel_invert_support)+1);
		return -1;
	}

	osal_strcpy(pbuf, pWmtGenConf->coex_wmt_antsel_invert_support);

	while ((tok1 = osal_strsep(&pbuf, " /\\")) != NULL) {
		if (*tok1 == '\0')
			continue;
		if (!*tok1)
			continue;
		item1 = 0;
		item2 = 0;
		item_index = 0;
		while ((tok2 = osal_strsep(&tok1, " ,")) != NULL) {
			if (*tok2 == '\0')
				continue;
			if (!*tok2)
				continue;
			if ((osal_strlen(tok2) > 2) && ((*tok2) == '0') && (*(tok2 + 1) == 'x'))
				osal_strtol(tok2 + 2, 16, &res);
			else
				osal_strtol(tok2, 10, &res);
			if (item_index == 0)
				item1 = res;
			else if (item_index == 1)
				item2 = res;
			item_index++;
		}

		if (item_index != 1 && item_index != 2)
			continue;
		if ((item_index == 1) && (item1 > 7 || item1 < 0))
			continue;
		if ((item_index == 2) && (item2 > 31 || item2 < 0))
			continue;

		if (item_index == 1) {
			invert_cr = default_invert_cr[item1];
			invert_bit = default_invert_bit[item1];
		} else if (item_index == 2) {
			invert_cr = item1;
			invert_bit = item2;
		}

		if (invert_cr == 0)
			continue;

		uVal = 0;
		iRet = wmt_core_reg_rw_raw(0, invert_cr, &uVal, 0xFFFFFFFF);
		if (iRet) {
			WMT_ERR_FUNC("init_invert_cr, read 0x%x[%d](before write) fail(%d)\n",
				invert_cr, invert_bit, iRet);
			continue;
		}
		WMT_DBG_FUNC("init_invert_cr, 0x%x[%d](before write) = 0x%x\n",
			invert_cr, invert_bit, uVal);

		uVal = 0x1 << invert_bit;
		iRet = wmt_core_reg_rw_raw(1, invert_cr, &uVal, 0x1 << invert_bit);
		if (iRet) {
			WMT_ERR_FUNC("init_invert_cr, write 0x%x[%d]=1 fail(%d)\n",
				invert_cr, invert_bit, iRet);
			continue;
		}

		uVal = 0;
		iRet = wmt_core_reg_rw_raw(0, invert_cr, &uVal, 0xFFFFFFFF);
		if (iRet) {
			WMT_ERR_FUNC("init_invert_cr, read 0x%x[%d](after write) fail(%d)\n",
				invert_cr, invert_bit, iRet);
			continue;
		}
		WMT_DBG_FUNC("init_invert_cr, 0x%x[%d](after write) = 0x%x\n",
			invert_cr, invert_bit, uVal);
	}

	if (pbuf != NULL) {
		osal_free(pbuf);
		pbuf = NULL;
	}

	return 0;
}

#if CFG_WMT_SDIO_DRIVING_SET
static INT32 mtk_wcn_soc_set_sdio_driving(void)
{
	INT32 ret = 0;

	unsigned long addr;
	WMT_GEN_CONF *pWmtGenConf;
	UINT32 drv_val = 0;

	/*Get wmt config */
	ret = wmt_core_ctrl(WMT_CTRL_GET_WMT_CONF, &addr, 0);
	if (ret) {
		WMT_ERR_FUNC("ctrl GET_WMT_CONF fail(%d)\n", ret);
		return -1;
	}
	WMT_INFO_FUNC("ctrl GET_WMT_CONF ok(0x%08lx)\n", addr);

	pWmtGenConf = (P_WMT_GEN_CONF) addr;

	/*Check if WMT.cfg exists */
	if (pWmtGenConf->cfgExist == 0) {
		WMT_INFO_FUNC("cfgExist == 0, skip config chip\n");
		/*if WMT.cfg not existed, still return success and adopt the default value */
		return 0;
	}

	drv_val = pWmtGenConf->sdio_driving_cfg;

	/*Dump the sdio driving related info */
	WMT_INFO_FUNC("sdio driving:0x%x\n", drv_val);

	sdio_driving_table[0].cmd[12] = (UINT8) ((drv_val & 0x00000077UL) >> 0);	/* DAT0 and DAT1 */
	sdio_driving_table[0].cmd[13] = (UINT8) ((drv_val & 0x00007700UL) >> 8);	/* DAT2 and DAT3 */
	sdio_driving_table[0].cmd[14] = (UINT8) ((drv_val & 0x00070000UL) >> 16);	/* CMD */

	ret = wmt_core_init_script(sdio_driving_table, ARRAY_SIZE(sdio_driving_table));

	return ret;
}
#endif

#if CFG_WMT_CRYSTAL_TIMING_SET
static INT32 mtk_wcn_soc_crystal_triming_set(VOID)
{
	INT32 iRet = 0;
	PUINT8 pbuf = NULL;
	UINT32 bufLen = 0;
	WMT_CTRL_DATA ctrlData;
	UINT32 uCryTimOffset = 0x6D;
	MTK_WCN_BOOL bIsNvramExist = MTK_WCN_BOOL_FALSE;
	INT8 cCrystalTimingOffset = 0x0;
	UINT8 cCrystalTiming = 0x0;
	INT32 iCrystalTiming = 0x0;
	MTK_WCN_BOOL bIsCrysTrimEnabled = MTK_WCN_BOOL_FALSE;
	UINT32 u4Res;

	bIsNvramExist = MTK_WCN_BOOL_FALSE;
	 /**/ ctrlData.ctrlId = WMT_CTRL_CRYSTAL_TRIMING_GET;
	ctrlData.au4CtrlData[0] = (UINT32) "/data/nvram/APCFG/APRDEB/WIFI";
	ctrlData.au4CtrlData[1] = (UINT32) &pbuf;
	ctrlData.au4CtrlData[2] = (UINT32) &bufLen;

	iRet = wmt_ctrl(&ctrlData);
	if (iRet != 0) {
		WMT_ERR_FUNC("0x%x: WMT_CTRL_CRYSTAL_TRIMING_GET fail:%d\n", wmt_ic_ops_soc.icId, iRet);
		bIsNvramExist = MTK_WCN_BOOL_FALSE;
		bIsCrysTrimEnabled = MTK_WCN_BOOL_FALSE;
		cCrystalTimingOffset = 0x0;
		cCrystalTiming = 0x0;
		iRet = -1;
	} else {
		WMT_DBG_FUNC("0x%x: nvram pBuf(0x%08x), bufLen(%d)\n", wmt_ic_ops_soc.icId, pbuf, bufLen);
		if (bufLen < (uCryTimOffset + 1)) {
			WMT_ERR_FUNC("0x%x: nvram len(%d) too short, crystalTimging value offset(%d)\n",
				     wmt_ic_ops_soc.icId, bufLen, uCryTimOffset);
			bIsNvramExist = MTK_WCN_BOOL_FALSE;
			bIsCrysTrimEnabled = MTK_WCN_BOOL_FALSE;
			cCrystalTimingOffset = 0x0;
			cCrystalTiming = 0x0;
		} else {
			bIsNvramExist = MTK_WCN_BOOL_TRUE;
			cCrystalTimingOffset = *(pbuf + uCryTimOffset);
			if (cCrystalTimingOffset & 0x80) {
				bIsCrysTrimEnabled = MTK_WCN_BOOL_TRUE;
				cCrystalTimingOffset = (UINT8) cCrystalTimingOffset & 0x7f;
			}
			WMT_DBG_FUNC("cCrystalTimingOffset (%d), bIsCrysTrimEnabled(%d)\n", cCrystalTimingOffset,
				     bIsCrysTrimEnabled);
		}
		ctrlData.ctrlId = WMT_CTRL_CRYSTAL_TRIMING_PUT;
		ctrlData.au4CtrlData[0] = (UINT32) "/data/nvram/APCFG/APRDEB/WIFI";
		iRet = wmt_ctrl(&ctrlData);
		if (iRet != 0) {
			WMT_ERR_FUNC("0x%x: WMT_CTRL_CRYSTAL_TRIMING_PUT fail:%d\n", wmt_ic_ops_soc.icId, iRet);
			iRet = -2;
		} else {
			WMT_DBG_FUNC("0x%x: WMT_CTRL_CRYSTAL_TRIMING_PUT succeed\n", wmt_ic_ops_soc.icId);
		}
	}
	if ((bIsNvramExist == MTK_WCN_BOOL_TRUE) && (bIsCrysTrimEnabled == MTK_WCN_BOOL_TRUE)) {
		/*get CrystalTiming value before set it */
		iRet =
		    wmt_core_tx(get_crystal_timing_script[0].cmd, get_crystal_timing_script[0].cmdSz, &u4Res,
				MTK_WCN_BOOL_FALSE);
		if (iRet || (u4Res != get_crystal_timing_script[0].cmdSz)) {
			WMT_ERR_FUNC("WMT-CORE: write (%s) iRet(%d) cmd len err(%d, %d)\n",
				     get_crystal_timing_script[0].str, iRet, u4Res, get_crystal_timing_script[0].cmdSz);
			iRet = -3;
			goto done;
		}
		/* EVENT BUF */
		osal_memset(get_crystal_timing_script[0].evt, 0, get_crystal_timing_script[0].evtSz);
		iRet = wmt_core_rx(get_crystal_timing_script[0].evt, get_crystal_timing_script[0].evtSz, &u4Res);
		if (iRet || (u4Res != get_crystal_timing_script[0].evtSz)) {
			WMT_ERR_FUNC("WMT-CORE: read (%s) iRet(%d) evt len err(rx:%d, exp:%d)\n",
				     get_crystal_timing_script[0].str, iRet, u4Res, get_crystal_timing_script[0].evtSz);
			mtk_wcn_stp_dbg_dump_package();
			iRet = -4;
			goto done;
		}

		iCrystalTiming = WMT_GET_CRYSTAL_TRIMING_EVT[5] & 0x7f;
		if (cCrystalTimingOffset & 0x40) {
			/*nagative offset value */
			iCrystalTiming = iCrystalTiming + cCrystalTimingOffset - 128;
		} else {
			iCrystalTiming += cCrystalTimingOffset;
		}
		WMT_DBG_FUNC("iCrystalTiming (0x%x)\n", iCrystalTiming);
		if (iCrystalTiming > 0x7f)
			cCrystalTiming = 0x7f;
		else if (iCrystalTiming < 0)
			cCrystalTiming = 0;
		else
			cCrystalTiming = iCrystalTiming;
		WMT_DBG_FUNC("cCrystalTiming (0x%x)\n", cCrystalTiming);
		/* set_crystal_timing_script */
		WMT_SET_CRYSTAL_TRIMING_CMD[5] = cCrystalTiming;
		WMT_GET_CRYSTAL_TRIMING_EVT[5] = cCrystalTiming;

		iRet = wmt_core_init_script(set_crystal_timing_script, osal_array_size(set_crystal_timing_script));
		if (iRet) {
			WMT_ERR_FUNC("set_crystal_timing_script fail(%d)\n", iRet);
			iRet = -5;
		} else {
			WMT_DBG_FUNC("set crystal timing value (0x%x) succeed\n", WMT_SET_CRYSTAL_TRIMING_CMD[5]);
			iRet =
			    wmt_core_init_script(get_crystal_timing_script, osal_array_size(get_crystal_timing_script));
			if (iRet) {
				WMT_ERR_FUNC("get_crystal_timing_script fail(%d)\n", iRet);
				iRet = -6;
			} else {
				WMT_INFO_FUNC("succeed, updated crystal timing value (0x%x)\n",
					      WMT_GET_CRYSTAL_TRIMING_EVT[5]);
				iRet = 0x0;
			}
		}
	}
done:
	return iRet;
}
#endif

#if CFG_WMT_MULTI_PATCH
static INT32 mtk_wcn_soc_patch_info_prepare(VOID)
{
	INT32 iRet = -1;
	WMT_CTRL_DATA ctrlData;

	ctrlData.ctrlId = WMT_CTRL_PATCH_SEARCH;
	iRet = wmt_ctrl(&ctrlData);

	return iRet;
}

static UINT32 mtk_wcn_soc_get_patch_num(VOID)
{
	ULONG ctrlPa1 = 0;
	ULONG ctrlPa2 = 0;

	wmt_core_ctrl(WMT_CTRL_GET_PATCH_NUM, &ctrlPa1, &ctrlPa2);
	WMT_DBG_FUNC("patch total num = [%d]\n", ctrlPa1);
	return ctrlPa1;
}

static INT32 mtk_wcn_soc_normal_patch_dwn(PUINT8 pPatchBuf, UINT32 patchSize, PUINT8 addressByte)
{
	INT32 iRet = -1;
	UINT32 patchSizePerFrag = 0;
	UINT32 fragSeq;
	UINT32 fragNum;
	UINT16 fragSize = 0;
	UINT16 cmdLen;
	UINT32 offset;
	UINT32 u4Res;
	UINT8 evtBuf[8];
	UINT8 addressevtBuf[12];

	patchSizePerFrag = DEFAULT_PATCH_FRAG_SIZE;
	/* reserve 1st patch cmd space before patch body
	 *        |<-WMT_CMD: 5Bytes->|<-patch body: X Bytes (X=patchSize)----->|
	 */
	pPatchBuf -= sizeof(WMT_PATCH_CMD);

	fragNum = patchSize / patchSizePerFrag;
	fragNum += ((fragNum * patchSizePerFrag) == patchSize) ? 0 : 1;

	WMT_INFO_FUNC("normal patch download patch size(%d) fragNum(%d)\n", patchSize, fragNum);

	/*send wmt part patch address command */
	if (wmt_ic_ops_soc.icId == 0x6752 ||
		wmt_ic_ops_soc.icId == 0x8127 ||
		wmt_ic_ops_soc.icId == 0x7623 ||
		wmt_ic_ops_soc.icId == 0x6571 ||
		wmt_ic_ops_soc.icId == 0x0326 ||
		wmt_ic_ops_soc.icId == 0x0551 ||
		wmt_ic_ops_soc.icId == 0x0690 ||
		wmt_ic_ops_soc.icId == 0x0699 ||
		wmt_ic_ops_soc.icId == 0x0321 ||
		wmt_ic_ops_soc.icId == 0x0335 ||
		wmt_ic_ops_soc.icId == 0x0337 ||
		wmt_ic_ops_soc.icId == 0x8163 ||
		wmt_ic_ops_soc.icId == 0x6580 ||
		wmt_ic_ops_soc.icId == 0x8167 ||
		wmt_ic_ops_soc.icId == 0x0633) {
		/* ROMv2 patch RAM base */
		WMT_PATCH_ADDRESS_CMD[8] = 0x40;
		WMT_PATCH_P_ADDRESS_CMD[8] = 0xc8;
	}
	/*send wmt part patch address command */
	if (wmt_ic_ops_soc.icId == 0x0279) {
		/* ROMv3 patch RAM base */
		WMT_PATCH_ADDRESS_CMD[8] = 0x08;
		WMT_PATCH_ADDRESS_CMD[9] = 0x05;
		WMT_PATCH_P_ADDRESS_CMD[8] = 0x2c;
		WMT_PATCH_P_ADDRESS_CMD[9] = 0x0b;
	}

	if (wmt_ic_ops_soc.icId == 0x0507 ||
		wmt_ic_ops_soc.icId == 0x0713 ||
		wmt_ic_ops_soc.icId == 0x0788 ||
		wmt_ic_ops_soc.icId == 0x0688) {
		/* ROMv4 patch RAM base */
		WMT_PATCH_ADDRESS_CMD[8] = 0x18;
		WMT_PATCH_ADDRESS_CMD[9] = 0x05;
		WMT_PATCH_P_ADDRESS_CMD[8] = 0x7c;
		WMT_PATCH_P_ADDRESS_CMD[9] = 0x0b;
	}

	if (wmt_ic_ops_soc.icId == 0x6765 ||
	    wmt_ic_ops_soc.icId == 0x3967 ||
	    wmt_ic_ops_soc.icId == 0x6761) {
		/*send part patch address command */
		WMT_PATCH_ADDRESS_CMD_NEW[5] = addressByte[0];
		WMT_PATCH_ADDRESS_CMD_NEW[6] = addressByte[1];
		WMT_PATCH_ADDRESS_CMD_NEW[7] = addressByte[2];
		WMT_PATCH_ADDRESS_CMD_NEW[8] = addressByte[3];
		WMT_DBG_FUNC("4 bytes address command:0x%02x,0x%02x,0x%02x,0x%02x",
			     WMT_PATCH_ADDRESS_CMD_NEW[5],
			     WMT_PATCH_ADDRESS_CMD_NEW[6],
			     WMT_PATCH_ADDRESS_CMD_NEW[7],
			     WMT_PATCH_ADDRESS_CMD_NEW[8]);
		iRet = wmt_core_tx((PUINT8) &WMT_PATCH_ADDRESS_CMD_NEW[0], sizeof(WMT_PATCH_ADDRESS_CMD_NEW),
				   &u4Res, MTK_WCN_BOOL_FALSE);
		if (iRet || (u4Res != sizeof(WMT_PATCH_ADDRESS_CMD_NEW))) {
			WMT_ERR_FUNC("wmt_core:wmt part patch address CMD fail(%d),size(%d)\n", iRet, u4Res);
			return -1;
		}
		osal_memset(addressevtBuf, 0, sizeof(addressevtBuf));
		iRet = wmt_core_rx(addressevtBuf, sizeof(WMT_PATCH_ADDRESS_EVT_NEW), &u4Res);
		if (iRet || (u4Res != sizeof(WMT_PATCH_ADDRESS_EVT_NEW))) {
			WMT_ERR_FUNC("wmt_core:wmt patch address EVT fail(%d),size(%d)\n", iRet, u4Res);
			WMT_INFO_FUNC("buf:[%2X,%2X,%2X,%2X,%2X] evt:[%2X,%2X,%2X,%2X,%2X]\n",
					addressevtBuf[0], addressevtBuf[1], addressevtBuf[2],
					addressevtBuf[3], addressevtBuf[4],
					WMT_PATCH_ADDRESS_EVT_NEW[0], WMT_PATCH_ADDRESS_EVT_NEW[1],
					WMT_PATCH_ADDRESS_EVT_NEW[2], WMT_PATCH_ADDRESS_EVT_NEW[3],
					WMT_PATCH_ADDRESS_EVT_NEW[4]);
			mtk_wcn_stp_dbg_dump_package();
			return -1;
		}
		goto patch_download;
	}

	/*send wmt part patch address command */
	iRet =
	    wmt_core_tx((PUINT8) &WMT_PATCH_ADDRESS_CMD[0], sizeof(WMT_PATCH_ADDRESS_CMD), &u4Res, MTK_WCN_BOOL_FALSE);
	if (iRet || (u4Res != sizeof(WMT_PATCH_ADDRESS_CMD))) {
		WMT_ERR_FUNC("wmt_core:wmt patch address CMD fail(%d),size(%d)\n", iRet, u4Res);
		return -1;
	}
	osal_memset(addressevtBuf, 0, sizeof(addressevtBuf));
	iRet = wmt_core_rx(addressevtBuf, sizeof(WMT_PATCH_ADDRESS_EVT), &u4Res);
	if (iRet || (u4Res != sizeof(WMT_PATCH_ADDRESS_EVT))) {
		WMT_ERR_FUNC("wmt_core:wmt patch address EVT fail(%d),size(%d)\n", iRet, u4Res);
		mtk_wcn_stp_dbg_dump_package();
		return -1;
	}
#if CFG_CHECK_WMT_RESULT
	if (osal_memcmp(addressevtBuf, WMT_PATCH_ADDRESS_EVT, osal_sizeof(WMT_PATCH_ADDRESS_EVT)) != 0) {
		WMT_ERR_FUNC("wmt_core: write WMT_PATCH_ADDRESS_CMD status fail\n");
		return -1;
	}
#endif

	/*send part patch address command */
	WMT_PATCH_P_ADDRESS_CMD[12] = addressByte[0];
	WMT_PATCH_P_ADDRESS_CMD[13] = addressByte[1];
	WMT_PATCH_P_ADDRESS_CMD[14] = addressByte[2];
	WMT_PATCH_P_ADDRESS_CMD[15] = addressByte[3];
	WMT_DBG_FUNC("4 bytes address command:0x%02x,0x%02x,0x%02x,0x%02x",
		      WMT_PATCH_P_ADDRESS_CMD[12],
		      WMT_PATCH_P_ADDRESS_CMD[13], WMT_PATCH_P_ADDRESS_CMD[14], WMT_PATCH_P_ADDRESS_CMD[15]);
	iRet =
	    wmt_core_tx((PUINT8) &WMT_PATCH_P_ADDRESS_CMD[0], sizeof(WMT_PATCH_P_ADDRESS_CMD), &u4Res,
			MTK_WCN_BOOL_FALSE);
	if (iRet || (u4Res != sizeof(WMT_PATCH_P_ADDRESS_CMD))) {
		WMT_ERR_FUNC("wmt_core:wmt part patch address CMD fail(%d),size(%d)\n", iRet, u4Res);
		return -1;
	}
	osal_memset(addressevtBuf, 0, sizeof(addressevtBuf));
	iRet = wmt_core_rx(addressevtBuf, sizeof(WMT_PATCH_P_ADDRESS_EVT), &u4Res);
	if (iRet || (u4Res != sizeof(WMT_PATCH_P_ADDRESS_EVT))) {
		WMT_ERR_FUNC("wmt_core:wmt patch address EVT fail(%d),size(%d)\n", iRet, u4Res);
		mtk_wcn_stp_dbg_dump_package();
		return -1;
	}
#if CFG_CHECK_WMT_RESULT
	if (osal_memcmp(addressevtBuf, WMT_PATCH_P_ADDRESS_EVT, osal_sizeof(WMT_PATCH_ADDRESS_EVT)) != 0) {
		WMT_ERR_FUNC("wmt_core: write WMT_PATCH_ADDRESS_CMD status fail\n");
		return -1;
	}
#endif

patch_download:
	/* send all fragments */
	offset = sizeof(WMT_PATCH_CMD);
	fragSeq = 0;
	while (fragSeq < fragNum) {
		WMT_DBG_FUNC("patch size(%d) fragNum(%d)\n", patchSize, fragNum);
		if (fragSeq == (fragNum - 1)) {
			/* last fragment */
			fragSize = patchSize - fragSeq * patchSizePerFrag;
#if A3_PATCH_ALL_AT_ONCE
			/* Only the final patch of the set may tell the ROM the download is
			 * finished; otherwise the MCU leaves the ROM and the remaining
			 * patches can never be delivered.
			 */
			WMT_PATCH_CMD[4] = g_a3_patch_is_last ?
					   WMT_PATCH_FRAG_LAST : WMT_PATCH_FRAG_MID;
#else
			WMT_PATCH_CMD[4] = A3_LAST_FRAG_FLAG_VALUE;
#endif
			WMT_INFO_FUNC("[A3] last fragment %u/%u: flag 0x%02x, %u bytes\n",
				      fragSeq, fragNum - 1, WMT_PATCH_CMD[4], fragSize);
		} else {
			fragSize = patchSizePerFrag;
			WMT_PATCH_CMD[4] = (fragSeq == 0) ? WMT_PATCH_FRAG_1ST : WMT_PATCH_FRAG_MID;
		}
		/* update length field in CMD:flag+frag */
		cmdLen = 1 + fragSize;
		osal_memcpy(&WMT_PATCH_CMD[2], &cmdLen, 2);
		/* copy patch CMD to buf (overwrite last 5-byte in prev frag) */
		osal_memcpy(pPatchBuf + offset - sizeof(WMT_PATCH_CMD), WMT_PATCH_CMD, sizeof(WMT_PATCH_CMD));

		/* iRet =
		*(*kal_stp_tx)(pbuf + offset - sizeof(WMT_PATCH_CMD), fragSize + sizeof(WMT_PATCH_CMD),
		*&u4Res);
		*/
		iRet =
			wmt_core_tx(pPatchBuf + offset - sizeof(WMT_PATCH_CMD), fragSize + sizeof(WMT_PATCH_CMD),
				&u4Res, MTK_WCN_BOOL_FALSE);
		if (iRet || (u4Res != fragSize + sizeof(WMT_PATCH_CMD))) {
			WMT_ERR_FUNC("wmt_core: write fragSeq(%d) size(%d, %d) fail(%d)\n", fragSeq,
				     fragSize + sizeof(WMT_PATCH_CMD), u4Res, iRet);
			iRet = -1;
			break;
		}
		WMT_DBG_FUNC("wmt_core: write fragSeq(%d) size(%d, %d) ok\n",
			     fragSeq, fragSize + sizeof(WMT_PATCH_CMD), u4Res);

#if A3_NO_EVT_ON_LAST_FRAG
		/*
		 * [A3] wait_last_evt=1 falls through to the normal EVT read below, which is what the vendor
		 * always does. The skip was introduced while the strip was still wrong, so "correct patch,
		 * event does arrive" had never been tested.
		 */
		if (fragSeq == (fragNum - 1) && !g_a3_tune.wait_last_evt) {
			WMT_INFO_FUNC("[A3] last fragment (seq %d, %d bytes) sent; not waiting for its EVT\n",
				      fragSeq, fragSize);
			/* the ROM applies the patch here; give it time before the next command */
			osal_sleep_ms(100);
			offset += patchSizePerFrag;
			++fragSeq;
			continue;
		}
#endif

		osal_memset(evtBuf, 0, sizeof(evtBuf));
#if A3_T1100_PATCH_MODE
		/*
		 * [A3] After the last fragment the ROM applies the patch and jumps, so no
		 * WMT_PATCH_EVT comes back. Waiting for it makes wmt_core_rx time out, the assert
		 * handler fires and tears STP down, and every command after that fails. This is the
		 * reference port's finding, measured on this firmware family.
		 */
		if (fragSeq == (fragNum - 1)) {
			WMT_INFO_FUNC("[A3] last fragment sent, ROM applies the patch (no EVT expected)\n");
			osal_sleep_ms(100);
			iRet = 0;
			fragSeq++;
			break;
		}
#endif
		/* iRet = (*kal_stp_rx)(evtBuf, sizeof(WMT_PATCH_EVT), &u4Res); */
		iRet = wmt_core_rx(evtBuf, sizeof(WMT_PATCH_EVT), &u4Res);
		if (iRet || (u4Res != sizeof(WMT_PATCH_EVT))) {
			WMT_ERR_FUNC("wmt_core: read WMT_PATCH_EVT length(%d, %d) fail(%d)\n", sizeof(WMT_PATCH_EVT),
				     u4Res, iRet);
			mtk_wcn_stp_dbg_dump_package();
			iRet = -1;
			break;
		}
#if CFG_CHECK_WMT_RESULT
		if (osal_memcmp(evtBuf, WMT_PATCH_EVT, sizeof(WMT_PATCH_EVT)) != 0) {
			WMT_ERR_FUNC("wmt_core: compare WMT_PATCH_EVT error rx(%d):[%02X,%02X,%02X,%02X,%02X]\n",
				u4Res,
				evtBuf[0],
				evtBuf[1],
				evtBuf[2],
				evtBuf[3],
				evtBuf[4]);
			WMT_ERR_FUNC("wmt_core: exp(%d):[%02X,%02X,%02X,%02X,%02X]\n",
				sizeof(WMT_PATCH_EVT),
				WMT_PATCH_EVT[0],
				WMT_PATCH_EVT[1],
				WMT_PATCH_EVT[2],
				WMT_PATCH_EVT[3],
				WMT_PATCH_EVT[4]);
			iRet = -1;
			break;
		}
#endif
		WMT_DBG_FUNC("wmt_core: read WMT_PATCH_EVT length(%d, %d) ok\n", sizeof(WMT_PATCH_EVT), u4Res);
		offset += patchSizePerFrag;
		++fragSeq;
	}

	WMT_WARN_FUNC("wmt_core: patch dwn:%d frag(%d, %d) %s\n",
		      iRet, fragSeq, fragSize, (!iRet && (fragSeq == fragNum)) ? "ok" : "fail");

	if (fragSeq != fragNum)
		return -1;

	/*
	 * [A3] One line that says what the MCU is doing right after the download.
	 *
	 * cpupcr is the cheapest witness: it changes as the ROM/WiFi MCU executes. It read
	 * 0x00001170 unchanged across two reads a second apart while the patch body was
	 * still wrong, i.e. the MCU sat in ROM. With the body now correct
	 * (EMI+0x78000 = 0x60500096) this line answers the next question directly: did the
	 * ROM take the patch and start executing it once the last fragment carried the
	 * vendor flag 0x3?
	 */
	if (!iRet) {
		UINT32 u4Pcr1 = wmt_plat_read_cpupcr();

		osal_sleep_ms(10);
		WMT_INFO_FUNC("[A3] patch done: cpupcr 0x%08x -> 0x%08x (%s)\n",
			      u4Pcr1, wmt_plat_read_cpupcr(),
			      (u4Pcr1 == wmt_plat_read_cpupcr()) ? "MCU idle in ROM" : "MCU executing");
	}

	return 0;
}

static INT32 mtk_wcn_soc_pda_patch_dwn(PUINT8 pPatchBuf, UINT32 patchSize, PUINT8 addressByte)
{
#define PDAHDRLEN 12
	UINT32 u4Res;
	UINT8 evtBuf[8];
	INT32 iRet = -1;
	UINT32 fragSeq;
	UINT32 fragNum;
	UINT16 fragSize = 0;
	UINT32 patchSizePerFrag = 0;
	UINT32 offset;
	UINT8 pdaHdr[PDAHDRLEN];

	/* PDA download address, LSB */
	WMT_PATCH_PDA_CFG_CMD[5] = addressByte[0];
	WMT_PATCH_PDA_CFG_CMD[6] = addressByte[1];
	WMT_PATCH_PDA_CFG_CMD[7] = addressByte[2];
	WMT_PATCH_PDA_CFG_CMD[8] = addressByte[3];

	/* PDA download size, LSB */
	WMT_PATCH_PDA_CFG_CMD[9] = (patchSize & 0x000000FF);
	WMT_PATCH_PDA_CFG_CMD[10] = (patchSize & 0x0000FF00) >> 8;
	WMT_PATCH_PDA_CFG_CMD[11] = (patchSize & 0x00FF0000) >> 16;
	WMT_PATCH_PDA_CFG_CMD[12] = (patchSize & 0xFF000000) >> 24;

	iRet = wmt_core_tx((PUINT8) &WMT_PATCH_PDA_CFG_CMD[0], sizeof(WMT_PATCH_PDA_CFG_CMD), &u4Res,
			   MTK_WCN_BOOL_FALSE);
	if (iRet || (u4Res != sizeof(WMT_PATCH_PDA_CFG_CMD))) {
		WMT_ERR_FUNC("wmt_core:wmt part patch PDA config CMD fail(%d),size(%d)\n",
			     iRet, u4Res);
		return -1;
	}
	osal_memset(evtBuf, 0, sizeof(evtBuf));
	iRet = wmt_core_rx(evtBuf, sizeof(WMT_PATCH_PDA_CFG_EVT), &u4Res);
	if (iRet || (u4Res != sizeof(WMT_PATCH_PDA_CFG_EVT))) {
		WMT_ERR_FUNC("wmt_core:wmt patch PDA config EVT fail(%d),size(%d)\n",
			     iRet, u4Res);
		WMT_INFO_FUNC("buf:[%2X,%2X,%2X,%2X,%2X] evt:[%2X,%2X,%2X,%2X,%2X]\n",
				evtBuf[0], evtBuf[1], evtBuf[2], evtBuf[3], evtBuf[4],
				WMT_PATCH_PDA_CFG_EVT[0], WMT_PATCH_PDA_CFG_EVT[1],
				WMT_PATCH_PDA_CFG_EVT[2], WMT_PATCH_PDA_CFG_EVT[3],
				WMT_PATCH_PDA_CFG_EVT[4]);
		mtk_wcn_stp_dbg_dump_package();
		return -1;
	}

	patchSizePerFrag = DEFAULT_PATCH_FRAG_SIZE;
	fragNum = patchSize / patchSizePerFrag;
	fragNum += ((fragNum * patchSizePerFrag) == patchSize) ? 0 : 1;

	osal_memset(pdaHdr, 0, PDAHDRLEN);
	pdaHdr[0] = (patchSize + PDAHDRLEN) & 0x000000FF;
	pdaHdr[1] = ((patchSize + PDAHDRLEN) & 0x0000FF00) >> 8;
	pdaHdr[2] = ((patchSize + PDAHDRLEN) & 0x00FF0000) >> 16;
	pdaHdr[3] = ((patchSize + PDAHDRLEN) & 0xFF000000) >> 24;

	iRet = wmt_core_tx(pdaHdr, PDAHDRLEN, &u4Res, MTK_WCN_BOOL_TRUE);
	if (iRet || (u4Res != PDAHDRLEN)) {
		WMT_ERR_FUNC("wmt_core: set length:%d fails, u4Res:%d\n", PDAHDRLEN, u4Res);
		return -1;
	}

	/* send all fragments */
	offset = 0;
	fragSeq = 0;
	while (fragSeq < fragNum) {
		if (fragSeq == (fragNum - 1)) {
			/* last fragment */
			fragSize = patchSize - fragSeq * patchSizePerFrag;
		} else
			fragSize = patchSizePerFrag;

		iRet = wmt_core_tx(pPatchBuf + offset, fragSize, &u4Res, MTK_WCN_BOOL_TRUE);
		if (iRet || (u4Res != fragSize)) {
			WMT_ERR_FUNC("wmt_core: write fragSeq(%d) size(%d, %d) fail(%d)\n",
				     fragSeq, fragSize, u4Res, iRet);
			iRet = -1;
			break;
		}

		WMT_DBG_FUNC("wmt_core: write fragSeq(%d) size(%d, %d) ok\n",
			     fragSeq, fragSize, u4Res);

		offset += patchSizePerFrag;
		++fragSeq;
	}

	WMT_INFO_FUNC("wmt_core: patch dwn:%d frag(%d, %d) %s\n",
		      iRet, fragSeq, fragSize, (!iRet && (fragSeq == fragNum)) ? "ok" : "fail");

	if (fragSeq != fragNum)
		return -1;

	return 0;
}

static INT32 mtk_wcn_soc_patch_dwn(UINT32 index)
{
	INT32 iRet = -1;
	P_WMT_PATCH patchHdr = NULL;
	PUINT8 pBuf = NULL;
	PUINT8 pPatchBuf = NULL;
	UINT32 patchSize;
	PINT8 cDataTime = NULL;
	UINT16 u2HwVer = 0;
	UINT16 u2SwVer = 0;
	UINT32 u4PatchVer = 0;
	WMT_CTRL_DATA ctrlData;
	P_CONSYS_EMI_ADDR_INFO emiInfo;
	UINT8 addressByte[4];
	UINT32 hdrLen;

	/*1.check hardware information */
	if (gp_soc_info == NULL) {
		WMT_ERR_FUNC("null gp_soc_info!\n");
		return -1;
	}

	osal_memset(gFullPatchName, 0, osal_sizeof(gFullPatchName));

	ctrlData.ctrlId = WMT_CTRL_GET_PATCH_INFO;
	ctrlData.au4CtrlData[0] = index + 1;
	ctrlData.au4CtrlData[1] = (SIZE_T)&gFullPatchName;
	ctrlData.au4CtrlData[2] = (SIZE_T)&addressByte;
	iRet = wmt_ctrl(&ctrlData);
	WMT_DBG_FUNC("the %d time valid patch found: (%s)\n", index + 1, gFullPatchName);

	/* <2.2> read patch content */
	ctrlData.ctrlId = WMT_CTRL_GET_PATCH;
	ctrlData.au4CtrlData[0] = (SIZE_T)NULL;
	ctrlData.au4CtrlData[1] = (SIZE_T)&gFullPatchName;
	ctrlData.au4CtrlData[2] = (SIZE_T)&pBuf;
	ctrlData.au4CtrlData[3] = (SIZE_T)&patchSize;
	iRet = wmt_ctrl(&ctrlData);
	if (iRet) {
		WMT_ERR_FUNC("wmt_core: WMT_CTRL_GET_PATCH fail:%d\n", iRet);
		iRet -= 1;
		goto done;
	}

	/* |<-BCNT_PATCH_BUF_HEADROOM(8) bytes dummy allocated->|<-patch file->| */
	/* patch file with header:
	 * |<-patch header: 28 Bytes->|<-patch body: X Bytes ----->|
	 */
	/* [A3] room for the padded tail plus the 5-byte command headroom */
	pPatchBuf = osal_malloc(patchSize + DEFAULT_PATCH_FRAG_SIZE + sizeof(WMT_PATCH_CMD));
	if (pPatchBuf == NULL) {
		WMT_ERR_FUNC("vmalloc pPatchBuf for patch download fail\n");
		return -2;
	}
	osal_memset(pPatchBuf, 0, patchSize + DEFAULT_PATCH_FRAG_SIZE + sizeof(WMT_PATCH_CMD));
	osal_memcpy(pPatchBuf, pBuf, patchSize);
	/* check patch file information */
	patchHdr = (P_WMT_PATCH) pPatchBuf;

	/*
	 * [A3] How much of the file in front of the patch body has to be skipped.
	 *
	 * Measured on the device: after a "successful" download the chip had 0x000081CC at
	 * EMI+0x78000, which is u4PatchVer sitting at file offset 28 - i.e. this board's
	 * kernel was sending the header itself as the body. It strips sizeof(WMT_PATCH) =
	 * 28 bytes, but a ROMv4 patch file carries the larger struct wmt_rom_patch (48
	 * bytes: the same leading fields plus u4PatchAddr, u4PatchType and u4CRC[4]),
	 * followed by a 2-byte checksum, and only then the body:
	 *
	 *   ROMv4_be_patch_1_1_hdr.bin
	 *   0..47   struct wmt_rom_patch   (u4PatchAddr 0xf0078021 at offset 24)
	 *   48..49  checksum              (7f ff)
	 *   50..    body                  (96 00 50 60 80 08 5c f0 ...)
	 *
	 * The t1100-ubuntu port reached the same conclusion for the same firmware family:
	 * their patch header is 48 bytes and the body of this very file landed at
	 * EMI+0x78000 starting with 0x60500096 once the download was right. The vendor code
	 * strips BCNT_PATCH_BUF_CHECKSUM for 0x6765/0x3967/0x6761 for the same reason, so
	 * 0x0788 needs both pieces too.
	 *
	 * cpupcr and the EMI content are the check: 0x18070160 was stuck at 0x1170 and
	 * EMI+0x78000 held 0x000081CC, both of which say the MCU never left the ROM.
	 */
#if A3_T1100_PATCH_MODE
	/*
	 * [A3] Reference recipe, except the header length - measured, not copied.
	 *
	 * With hdrLen = 48 the MCU does run the patch (cpupcr left 0x1170 and moved through
	 * 0x02389c9c / 0x025408a4) and then halts at cpupcr = 0. The reason is visible in EMI:
	 *
	 *   EMI+0x78000 = 0x0096ff7f
	 *
	 * Those are the file's bytes at offset 48 (7f ff 96 00), i.e. the body starts at the two
	 * trailing checksum bytes, so the whole patch executes shifted by two bytes and jumps into
	 * nonsense. Our files carry BCNT_PATCH_BUF_CHECKSUM after the 48-byte struct wmt_rom_patch,
	 * so 50 is the alignment that lands 0x60500096 at EMI+0x78000, measured repeatedly, while
	 * the reference's file apparently does not.
	 *
	 * So keep the reference's last-fragment handling - that is what makes the ROM apply and
	 * jump at all - and use the header length this file needs.
	 */
	/*
	 * [A3] 28 + 2 = 30 for 0x0788, derived from a working same-SoC port rather than guessed.
	 *
	 * The Cosmo MT6771 unit brings Wi-Fi up with this driver, delivering 1_1 (seq 1, address
	 * 00 80 07 f0) and 1_0 (seq 2, 00 80 09 00) - our configuration exactly - and its firmware
	 * files are 2 bytes shorter than ours (314120 vs 314122 for 1_1). Its driver strips
	 * sizeof(WMT_PATCH) = 28 and lets the fragment sender put the 5-byte command over the last
	 * bytes before that, so the payload it streams is
	 *
	 *   [20 bytes of header tail][patch body 314072]
	 *
	 * Ours must produce the same payload from a file carrying 2 extra checksum bytes, so the
	 * strip has to be 28 + 2 = 30. Stripping 50 (body only) loses the 20 header bytes; stripping
	 * 28 shifts everything by the two checksum bytes.
	 */
	if (wmt_ic_ops_soc.icId == 0x0788)
		hdrLen = osal_sizeof(WMT_PATCH) + BCNT_PATCH_BUF_CHECKSUM;
	else
		hdrLen = osal_sizeof(WMT_PATCH);
#else
	/*
	 * [A3] Vendor default, matched against the MT6771 stock kernel source
	 * (CyberJalagam/kernel_oppo_mt6771, android-12, common_main/core/wmt_ic_soc.c):
	 *
	 *   patchSize -= sizeof(WMT_PATCH);     28 bytes, always
	 *   pPatchBuf += sizeof(WMT_PATCH);
	 *   then the extra checksum is stripped only for 0x6765 0x3967 0x6761 0x6768
	 *   0x6779 0x6785 0x8168 - not for 0x0788.
	 *
	 * This port special-cased 0x0788 to 48 + 2 = 50 on the theory that the ROMv4 header is
	 * 48 bytes, which came from a different firmware build. The vendor driver is the
	 * authority for this chip.
	 */
	/*
	 * [A3] 48 + 2 = 50 for 0x0788, decided by measurement over theory.
	 *
	 * With 28 - the vendor default - the body lands at EMI+0x78000 as 0x000081cc and the WLAN
	 * block is dead afterwards every time (WHLPCR reads 0, driver-own fails after ~500 polls,
	 * WCIR 0x10000804). With 50 that same address holds 0x60500096 and the block stays
	 * reachable (driver-own count 15, section-config accepted). Repeated across builds, so the
	 * two-byte checksum after the 48-byte ROMv4 header is real for this file and must be
	 * skipped; the vendor's own file evidently does not carry it.
	 */
	/*
	 * [A3] 28 + 2 = 30 for 0x0788 - three sources agree, byte for byte.
	 *
	 * The fragment sender writes its 5-byte command over file[hdrLen-5 .. hdrLen), so the
	 * payload the ROM receives begins at file[hdrLen]. With 30 our payload starts
	 *
	 *   00 00 00 00 00 00 00 00 3a 6f a8 bc 54 80 00 ff 50 04 7f ff   then 96 00 50 60
	 *
	 * which is exactly what the reference port read back from the MCU at 0xf0078000
	 * (+00 = 0, +04 = 0, +08 = 0xbca86f3a, +0c = 0xff008054, +10 = 0xff7f0450, +14 = 0x60500096).
	 *
	 * And the Cosmo MT6771 unit, whose driver is unmodified vendor code, strips 28 from a file
	 * that is 2 bytes shorter than ours (314120 vs 314122): 314120 - 28 = 314092 and
	 * 314122 - 30 = 314092, the same payload length, the same bytes.
	 *
	 * 50 (48 + 2) puts 0x60500096 at file[50] i.e. at payload offset 0 instead of 0x14, twenty
	 * bytes early; 28 keeps our two checksum bytes in the stream and shifts everything.
	 */
	/*
	 * [A3] 28 + 2 = 30, which is what stock does.
	 *
	 * Checked against the phone-side vendor source (Winkmoon/android_kernel_xinran_oppo_mt6771,
	 * android11, wmt_drv/common_main/core/wmt_ic_soc.c):
	 *
	 *     patchSize -= sizeof(WMT_PATCH);        // WMT_PATCH is 28 bytes there too
	 *     if (wmt_ic_ops_soc.options & OPT_PATCH_CHECKSUM)
	 *             patchSize -= 2;
	 *
	 * struct wmt_rom_patch (48 bytes) exists in that header as well, but the download path does not
	 * use it. An earlier attempt at 50 came from matching a dump in the reference port log that
	 * turned out to be an already-broken state; with 50 the MCU jumps into the patch body and stops
	 * answering the WMT reset, while with 30 it stays in ROM and acknowledges the reset - the
	 * behaviour stock depends on.
	 */
	if (wmt_ic_ops_soc.icId == 0x0788)
		hdrLen = osal_sizeof(WMT_PATCH) + BCNT_PATCH_BUF_CHECKSUM;
	else
		hdrLen = osal_sizeof(WMT_PATCH);
#endif

	/*
	 * [A3] Runtime override from /lib/firmware/A3_WMT.conf (patch_strip=N).
	 *
	 * The compiled value is 30 for this chip, derived from the reference port MCU dump; the
	 * override lets the other candidates (28 header only, 32, 48, 50) be tested by editing one
	 * line and rebooting. 0 keeps the compiled value.
	 */
	if (g_a3_tune.patch_strip > 0 && g_a3_tune.patch_strip < (INT32)patchSize)
		hdrLen = g_a3_tune.patch_strip;

	cDataTime = patchHdr->ucDateTime;
	u2HwVer = patchHdr->u2HwVer;
	u2SwVer = patchHdr->u2SwVer;
	u4PatchVer = patchHdr->u4PatchVer;

	cDataTime[15] = '\0';
	if (index == 0) {
		WMT_INFO_FUNC("[Patch]BuiltTime=%s,HVer=0x%x,SVer=0x%x,PhVer=0x%04x,Platform=%c%c%c%c\n",
				cDataTime, ((u2HwVer & 0x00ff) << 8) | ((u2HwVer & 0xff00) >> 8),
				((u2SwVer & 0x00ff) << 8) | ((u2SwVer & 0xff00) >> 8),
				((u4PatchVer & 0xff000000) >> 24) | ((u4PatchVer & 0x00ff0000) >> 16),
				patchHdr->ucPLat[0], patchHdr->ucPLat[1],
				patchHdr->ucPLat[2], patchHdr->ucPLat[3]);
	}
	osal_memcpy(&gp_soc_patch_info, patchHdr, osal_sizeof(WMT_PATCH));

	/* remove patch header (and, for 0x0788, the 2-byte checksum that follows it) */
	if (patchSize < hdrLen) {
		WMT_ERR_FUNC("error patch size %u < header %u\n", patchSize, hdrLen);
		iRet = -1;
		goto done;
	}
	WMT_INFO_FUNC("[A3] patch %d: skipping %u header bytes, body %u bytes, first body word 0x%08x\n",
		      index, hdrLen, patchSize - hdrLen,
		      *(UINT32 *)(pPatchBuf + hdrLen));
	patchSize -= hdrLen;
	pPatchBuf += hdrLen;

#if A3_PAD_PATCH_TO_FRAG
	{
		UINT32 paddedSize;

		paddedSize = ((patchSize + DEFAULT_PATCH_FRAG_SIZE - 1) / DEFAULT_PATCH_FRAG_SIZE) *
			     DEFAULT_PATCH_FRAG_SIZE;
		if (paddedSize != patchSize) {
			WMT_INFO_FUNC("[A3] padding patch body %u -> %u so every fragment is %u bytes\n",
				      patchSize, paddedSize, DEFAULT_PATCH_FRAG_SIZE);
			patchSize = paddedSize;
		}
	}
#endif

	if (wmt_ic_ops_soc.icId == 0x6765 ||
	    wmt_ic_ops_soc.icId == 0x3967 ||
	    wmt_ic_ops_soc.icId == 0x6761) {
		/* remove patch checksum:
		 * |<-patch checksum: 2Bytes->|<-patch body: X Bytes (X=patchSize)--->|
		 */
		pPatchBuf += BCNT_PATCH_BUF_CHECKSUM;
		patchSize -= BCNT_PATCH_BUF_CHECKSUM;
	}

	emiInfo = mtk_wcn_consys_soc_get_emi_phy_add();
	if (!emiInfo) {
		WMT_ERR_FUNC("get emi info fail!\n");
		iRet = -1;
		goto done;
	}

	/*
	 * [A3] Keep the address bytes userspace supplies.
	 *
	 * This briefly took the word from the patch header instead, on the theory that the low
	 * byte packs num/seq and the ROM needs it to know the set size. The device says
	 * otherwise, and the reference port measured it first (their section 66.1/66.3): with a
	 * packed low byte the chip jumps to a garbage address and asserts -
	 *
	 *   EVA=0xF0078029  assert_type=4  PC=0x8
	 *
	 * - and their fix was exactly to zero that byte. The value already arriving here is
	 * already the plain base address:
	 *
	 *   patch 0: address bytes from userspace 00 80 07 f0    (0xf0078000)
	 *   patch 1: address bytes from userspace 00 80 09 00    (0x00098000)
	 *
	 * After the override the driver reported "MCU executing" with cpupcr = 0x00014f12, which
	 * is inside the ROM range (0x594..0x18000) - an asserting MCU, not a patched one.
	 */
	WMT_INFO_FUNC("[A3] patch %d: address bytes %02x %02x %02x %02x (base address, kept)\n",
		      index, addressByte[0], addressByte[1], addressByte[2], addressByte[3]);

	if (emiInfo->pda_dl_patch_flag)
		iRet = mtk_wcn_soc_pda_patch_dwn(pPatchBuf, patchSize, addressByte);
	else
		iRet = mtk_wcn_soc_normal_patch_dwn(pPatchBuf, patchSize, addressByte);

done:
	if (patchHdr != NULL) {
		osal_free(patchHdr);
		pPatchBuf = NULL;
		patchHdr = NULL;
	}

	/* WMT_CTRL_FREE_PATCH always return 0 */
	ctrlData.ctrlId = WMT_CTRL_FREE_PATCH;
	ctrlData.au4CtrlData[0] = index + 1;
	wmt_ctrl(&ctrlData);

	return iRet;
}

#else
static INT32 mtk_wcn_soc_patch_dwn(VOID)
{
	INT32 iRet = -1;
	P_WMT_PATCH patchHdr;
	PUINT8 pbuf;
	UINT32 patchSize;
	UINT32 fragSeq;
	UINT32 fragNum;
	UINT16 fragSize = 0;
	UINT16 cmdLen;
	UINT32 offset;
	UINT32 u4Res;
	UINT8 evtBuf[8];
	PINT8 cDataTime = NULL;
	/*PINT8 cPlat = NULL; */
	UINT16 u2HwVer = 0;
	UINT16 u2SwVer = 0;
	UINT32 u4PatchVer = 0;
	UINT32 patchSizePerFrag = 0;
	WMT_CTRL_DATA ctrlData;

	/*1.check hardware information */
	if (gp_soc_info == NULL) {
		WMT_ERR_FUNC("null gp_soc_info!\n");
		return -1;
	}
	/* <2> search patch and read patch content */
	/* <2.1> search patch */
	ctrlData.ctrlId = WMT_CTRL_PATCH_SEARCH;
	iRet = wmt_ctrl(&ctrlData);
	if (iRet == 0) {
		/* patch with correct Hw Ver Major Num found */
		ctrlData.ctrlId = WMT_CTRL_GET_PATCH_NAME;
		ctrlData.au4CtrlData[0] = (UINT32) &gFullPatchName;
		iRet = wmt_ctrl(&ctrlData);

		WMT_INFO_FUNC("valid patch found: (%s)\n", gFullPatchName);
		/* <2.2> read patch content */
		ctrlData.ctrlId = WMT_CTRL_GET_PATCH;
		ctrlData.au4CtrlData[0] = (UINT32) NULL;
		ctrlData.au4CtrlData[1] = (UINT32) &gFullPatchName;

	} else {
		iRet -= 1;
		return iRet;
	}
	ctrlData.au4CtrlData[2] = (UINT32) &pbuf;
	ctrlData.au4CtrlData[3] = (UINT32) &patchSize;
	iRet = wmt_ctrl(&ctrlData);
	if (iRet) {
		WMT_ERR_FUNC("wmt_core: WMT_CTRL_GET_PATCH fail:%d\n", iRet);
		iRet -= 1;
		goto done;
	}

	/* |<-BCNT_PATCH_BUF_HEADROOM(8) bytes dummy allocated->|<-patch file->| */
	pbuf += BCNT_PATCH_BUF_HEADROOM;
	/* patch file with header:
	 * |<-patch header: 28 Bytes->|<-patch body: X Bytes ----->|
	 */
	patchHdr = (P_WMT_PATCH) pbuf;
	/* check patch file information */

	cDataTime = patchHdr->ucDateTime;
	u2HwVer = patchHdr->u2HwVer;
	u2SwVer = patchHdr->u2SwVer;
	u4PatchVer = patchHdr->u4PatchVer;
	/*cPlat = &patchHdr->ucPLat[0]; */

	cDataTime[15] = '\0';
	WMT_DBG_FUNC("===========================================\n");
	WMT_INFO_FUNC("[ConsysPatch]BuiltTime = %s, HVer = 0x%x, SVer = 0x%x, PhVer = 0x%04x,Platform = %c%c%c%c\n",
	cDataTime, ((u2HwVer & 0x00ff) << 8) | ((u2HwVer & 0xff00) >> 8),
	((u2SwVer & 0x00ff) << 8) | ((u2SwVer & 0xff00) >> 8),
	((u4PatchVer & 0xff000000) >> 24) | ((u4PatchVer & 0x00ff0000) >> 16),
	patchHdr->ucPLat[0], patchHdr->ucPLat[1], patchHdr->ucPLat[2], patchHdr->ucPLat[3]);
	WMT_DBG_FUNC("[Consys Patch] Hw Ver = 0x%x\n", ((u2HwVer & 0x00ff) << 8) | ((u2HwVer & 0xff00) >> 8));
	WMT_DBG_FUNC("[Consys Patch] Sw Ver = 0x%x\n", ((u2SwVer & 0x00ff) << 8) | ((u2SwVer & 0xff00) >> 8));
	WMT_DBG_FUNC("[Consys Patch] Ph Ver = 0x%04x\n",
		      ((u4PatchVer & 0xff000000) >> 24) | ((u4PatchVer & 0x00ff0000) >> 16));
	WMT_DBG_FUNC("[Consys Patch] Platform = %c%c%c%c\n", patchHdr->ucPLat[0], patchHdr->ucPLat[1],
		      patchHdr->ucPLat[2], patchHdr->ucPLat[3]);
	WMT_DBG_FUNC("===========================================\n");

	/* remove patch header:
	 * |<-patch body: X Bytes (X=patchSize)--->|
	 */
	if (patchSize < sizeof(WMT_PATCH)) {
		WMT_ERR_FUNC("error patch size\n");
		return -1;
	}
	patchSize -= sizeof(WMT_PATCH);
	pbuf += sizeof(WMT_PATCH);
	patchSizePerFrag = DEFAULT_PATCH_FRAG_SIZE;
	/* reserve 1st patch cmd space before patch body
	 *        |<-WMT_CMD: 5Bytes->|<-patch body: X Bytes (X=patchSize)----->|
	 */
	pbuf -= sizeof(WMT_PATCH_CMD);

	fragNum = patchSize / patchSizePerFrag;
	fragNum += ((fragNum * patchSizePerFrag) == patchSize) ? 0 : 1;

	WMT_DBG_FUNC("patch size(%d) fragNum(%d)\n", patchSize, fragNum);

	/* send all fragments */
	offset = sizeof(WMT_PATCH_CMD);
	fragSeq = 0;
	while (fragSeq < fragNum) {
		WMT_DBG_FUNC("patch size(%d) fragNum(%d)\n", patchSize, fragNum);
		if (fragSeq == (fragNum - 1)) {
			/* last fragment */
			fragSize = patchSize - fragSeq * patchSizePerFrag;
			WMT_PATCH_CMD[4] = WMT_PATCH_FRAG_LAST;
		} else {
			fragSize = patchSizePerFrag;
			WMT_PATCH_CMD[4] = (fragSeq == 0) ? WMT_PATCH_FRAG_1ST : WMT_PATCH_FRAG_MID;
		}
		/* update length field in CMD:flag+frag */
		cmdLen = 1 + fragSize;
		osal_memcpy(&WMT_PATCH_CMD[2], &cmdLen, 2);
		/* copy patch CMD to buf (overwrite last 5-byte in prev frag) */
		osal_memcpy(pbuf + offset - sizeof(WMT_PATCH_CMD), WMT_PATCH_CMD, sizeof(WMT_PATCH_CMD));

		/* iRet =
		*	(*kal_stp_tx)(pbuf + offset - sizeof(WMT_PATCH_CMD), fragSize + sizeof(WMT_PATCH_CMD),
		*	&u4Res);
		*/
		iRet =
		    wmt_core_tx(pbuf + offset - sizeof(WMT_PATCH_CMD), fragSize + sizeof(WMT_PATCH_CMD), &u4Res,
				MTK_WCN_BOOL_FALSE);
		if (iRet || (u4Res != fragSize + sizeof(WMT_PATCH_CMD))) {
			WMT_ERR_FUNC("wmt_core: write fragSeq(%d) size(%d, %d) fail(%d)\n", fragSeq,
				     fragSize + sizeof(WMT_PATCH_CMD), u4Res, iRet);
			iRet -= 1;
			break;
		}
		WMT_DBG_FUNC("wmt_core: write fragSeq(%d) size(%d, %d) ok\n",
			     fragSeq, fragSize + sizeof(WMT_PATCH_CMD), u4Res);

		osal_memset(evtBuf, 0, sizeof(evtBuf));
		/* iRet = (*kal_stp_rx)(evtBuf, sizeof(WMT_PATCH_EVT), &u4Res); */
		iRet = wmt_core_rx(evtBuf, sizeof(WMT_PATCH_EVT), &u4Res);
		if (iRet || (u4Res != sizeof(WMT_PATCH_EVT))) {
			WMT_ERR_FUNC("wmt_core: read WMT_PATCH_EVT length(%d, %d) fail(%d)\n", sizeof(WMT_PATCH_EVT),
				     u4Res, iRet);
			mtk_wcn_stp_dbg_dump_package();
			iRet -= 1;
			break;
		}
#if CFG_CHECK_WMT_RESULT
		if (osal_memcmp(evtBuf, WMT_PATCH_EVT, sizeof(WMT_PATCH_EVT)) != 0) {
			WMT_ERR_FUNC("wmt_core: compare WMT_PATCH_EVT error rx(%d):[%02X,%02X,%02X,%02X,%02X]\n",
				u4Res,
				evtBuf[0],
				evtBuf[1],
				evtBuf[2],
				evtBuf[3],
				evtBuf[4]);
			WMT_ERR_FUNC("wmt_core: exp(%d):[%02X,%02X,%02X,%02X,%02X]\n",
				sizeof(WMT_PATCH_EVT),
				WMT_PATCH_EVT[0],
				WMT_PATCH_EVT[1],
				WMT_PATCH_EVT[2],
				WMT_PATCH_EVT[3],
				WMT_PATCH_EVT[4]);
			iRet -= 1;
			break;
		}
#endif
		WMT_DBG_FUNC("wmt_core: read WMT_PATCH_EVT length(%d, %d) ok\n", sizeof(WMT_PATCH_EVT), u4Res);
		offset += patchSizePerFrag;
		++fragSeq;
	}

	WMT_WARN_FUNC("wmt_core: patch dwn:%d frag(%d, %d) %s\n",
		      iRet, fragSeq, fragSize, (!iRet && (fragSeq == fragNum)) ? "ok" : "fail");

	if (fragSeq != fragNum)
		iRet -= 1;
done:
	/* WMT_CTRL_FREE_PATCH always return 0 */
	wmt_core_ctrl(WMT_CTRL_FREE_PATCH, NULL, NULL);

	return iRet;
}

#endif

INT32 mtk_wcn_soc_rom_patch_dwn(UINT32 ip_ver)
{
	INT32 iRet = -1;
	struct wmt_rom_patch *patchHdr = NULL;
	PUINT8 pBuf = NULL;
	PUINT8 pPatchBuf = NULL;
	UINT32 patchSize;
	UINT8 addressByte[4];
	PINT8 cDataTime = NULL;
	UINT16 u2HwVer = 0;
	UINT16 u2SwVer = 0;
	UINT32 u4PatchType = 0;
	UINT32 type;
	UINT32 patchEmiOffset;
	PUINT8 patchAddr;
	WMT_CTRL_DATA ctrlData;
	P_CONSYS_EMI_ADDR_INFO emiInfo;

	for (type = WMTDRV_TYPE_BT; type < WMTDRV_TYPE_ANT; type++) {
		osal_memset(gFullPatchName, 0, osal_sizeof(gFullPatchName));

		ctrlData.ctrlId = WMT_CTRL_GET_ROM_PATCH_INFO;
		ctrlData.au4CtrlData[0] = type;
		ctrlData.au4CtrlData[1] = (SIZE_T)&gFullPatchName;
		ctrlData.au4CtrlData[2] = (SIZE_T)&addressByte;
		ctrlData.au4CtrlData[3] = ip_ver;
		iRet = wmt_ctrl(&ctrlData);
		if (iRet > 0) {
			WMT_INFO_FUNC("There is no need to download (%d) type patch!\n", type);
			continue;
		} else if (iRet < 0) {
			WMT_ERR_FUNC("failed to get patch (type: %d, ret: %d)\n", type, iRet);
			goto done;
		}

		/* <2.2> read patch content */
		ctrlData.ctrlId = WMT_CTRL_GET_PATCH;
		ctrlData.au4CtrlData[0] = (SIZE_T)NULL;
		ctrlData.au4CtrlData[1] = (SIZE_T)&gFullPatchName;
		ctrlData.au4CtrlData[2] = (SIZE_T)&pBuf;
		ctrlData.au4CtrlData[3] = (SIZE_T)&patchSize;
		iRet = wmt_ctrl(&ctrlData);
		if (iRet) {
			WMT_ERR_FUNC("wmt_core: WMT_CTRL_GET_PATCH fail:%d\n", iRet);
			iRet = -1;
			goto done;
		}

		/* |<-BCNT_PATCH_BUF_HEADROOM(8) bytes dummy allocated->|<-patch file->|
		 * patch file with header:
		 * |<-patch header: 32 Bytes->|<-patch body: X Bytes ----->|
		 */
		pPatchBuf = osal_malloc(patchSize);
		if (pPatchBuf == NULL) {
			WMT_ERR_FUNC("vmalloc pPatchBuf for patch download fail\n");
			iRet = -2;
			goto done;
		}
		osal_memcpy(pPatchBuf, pBuf, patchSize);
		/* check patch file information */
		patchHdr = (struct wmt_rom_patch *) pPatchBuf;

		cDataTime = patchHdr->ucDateTime;
		u2HwVer = patchHdr->u2HwVer;
		u2SwVer = patchHdr->u2SwVer;
		u4PatchType = patchHdr->u4PatchType;

		cDataTime[15] = '\0';
		WMT_INFO_FUNC("[RomPatch]BTime=%s,HVer=0x%x,SVer=0x%x,Platform=%c%c%c%c\n,Type=%x\n",
				cDataTime,
				((u2HwVer & 0x00ff) << 8) | ((u2HwVer & 0xff00) >> 8),
				((u2SwVer & 0x00ff) << 8) | ((u2SwVer & 0xff00) >> 8),
				patchHdr->ucPLat[0], patchHdr->ucPLat[1],
				patchHdr->ucPLat[2], patchHdr->ucPLat[3],
				u4PatchType);

		/* remove patch header:
		 * |<-patch body: X Bytes (X=patchSize)--->|
		 */
		if (patchSize < sizeof(struct wmt_rom_patch)) {
			WMT_ERR_FUNC("error patch size\n");
			iRet = -3;
			goto done;
		}
		patchSize -= sizeof(struct wmt_rom_patch);
		pPatchBuf += sizeof(struct wmt_rom_patch);

		patchEmiOffset = (addressByte[2] << 16) | (addressByte[1] << 8) | addressByte[0];

		emiInfo = mtk_wcn_consys_soc_get_emi_phy_add();
		if (!emiInfo) {
			WMT_ERR_FUNC("get emi info fail!\n");
			iRet = -4;
			goto done;
		}

		if (patchEmiOffset + patchSize < emiInfo->emi_size) {
			WMT_INFO_FUNC("[Rom Patch]Name=%s,EmiOffset=0x%x,Size=0x%x\n",
					gFullPatchName, patchEmiOffset, patchSize);

			patchAddr = ioremap_nocache(emiInfo->emi_ap_phy_addr + patchEmiOffset, patchSize);
			if (patchAddr) {
				osal_memcpy_toio(patchAddr, pPatchBuf, patchSize);
				iounmap(patchAddr);
			} else
				WMT_ERR_FUNC("ioremap_nocache fail\n");
		} else
			WMT_ERR_FUNC("The rom patch is too big to overflow on EMI\n");

done:
		if (patchHdr != NULL) {
			osal_free(patchHdr);
			pPatchBuf = NULL;
			patchHdr = NULL;
		}

		/* WMT_CTRL_FREE_PATCH always return 0 */
		ctrlData.ctrlId = WMT_CTRL_FREE_PATCH;
		ctrlData.au4CtrlData[0] = type;
		wmt_ctrl(&ctrlData);
		if (iRet)
			break;
	}

	return iRet;
}
