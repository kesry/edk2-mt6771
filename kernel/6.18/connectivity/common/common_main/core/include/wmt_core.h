/*
 * Copyright (C) 2016 MediaTek Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See http://www.gnu.org/licenses/gpl-2.0.html for more details.
 */
/*! \file
*    \brief  Declaration of library functions
*
*    Any definitions in this file will be shared among GLUE Layer and internal Driver Stack.
*/




#ifndef _WMT_CORE_H_
#define _WMT_CORE_H_

/*
 * [A3] Runtime tune block.
 *
 * One flashed image, several experiments: the values below are read once from
 * /lib/firmware/A3_WMT.conf at launcher start, so a hypothesis can be tested by editing that
 * file and rebooting instead of rebuilding and reflashing the whole system. Anything absent from
 * the file keeps the compiled default, which is the behaviour the previous build had.
 *
 *   patch_strip=N    bytes of ROMv4 header to skip (0 = compiled default)
 *   skip_mcuclk4=0|1 send set_mcuclk_table_4 after the patches
 *   reset_mode=0|1|2 after the patch set: 0 nothing, 1 SPM partial (iso+rst), 2 CPU warm reset
 *   stp_resync=0|1   rebuild the STP channel after the patch set
 *   launcher_pwr_on=0|1  raise WMT_OPID_PWR_ON at boot (stock -o 1)
 *   patch_count=N    deliver only the first N ROMv4 patches (0 = the whole set)
 *   quiet_ms=N       quiet wait after each patch before the WMT reset (0 = compiled 150)
 *   per_patch_reset=0|1  send the WMT reset after each patch (0 = only after the set)
 *   settle_ms=N      wait before the first command after the patch set (0 = none)
 *   stp_full_mode=0|1  STP mode the post-patch resync restores (1 = BTIF full, as the driver
 *                    runs after the pre-patch switch; 0 = MAND, what stp_init starts with)
 *   reassert_full=0|1  after the resync, send the full-mode sequence to the MCU again. The mode
 *                    is set on the chip by WMT commands, so a restarted MCU may be back in MAND
 *                    while the host is in full mode - this puts both sides back on full.
 *   wait_last_evt=0|1  read the WMT_PATCH_EVT that follows the last fragment. The vendor always
 *                    reads it; this port skips it, but that decision was made while the strip was
 *                    still wrong, so the case "correct patch, event does arrive" was never tested.
 *   rx_timeout_assert=0|1  on an STP RX timeout, raise the in-band assert (1, vendor behaviour)
 *                    or not (0). The assert tears STP down, so with 1 the FIRST timeout during
 *                    bring-up closes the transport and every retry after it cannot even be sent.
 *   table_retries=N  extra attempts for every init table (0 = one attempt, as now). The
 *                    reference port gave its post-patch reset 3 attempts with a pause, which is
 *                    what lets a slow MCU answer on the second or third try.
 *   psm_enable=0|1  enable WMT power save at the end of power-on. Off by default: the reference
 *                    port found that a sleeping firmware stops answering the HIF aperture, and the
 *                    device log shows PSM disable failing with STP status 0.
 *   clear_assert_state=0|1  before every init table, clear the STP coredump/assert state.
 *                    The STP parser sets it when the MCU reports an assert, and while it is set
 *                    wmt_ctrl_rx returns immediately with zero bytes - so every table after the
 *                    first real failure "fails" without ever waiting, and the log cannot show
 *                    which command actually went wrong.
 *   skip_patch=0|1   do not download the ROM patches at all (0 = deliver them, as now).
 *                    Answers the one question left: is the patch what makes the MCU stop answering
 *                    WMT, or would it be silent anyway?
 *   clear_assert_flag=0|1  clear the firmware assert flag left in EMI by the previous boot
 *                    (EMI survives a power cycle, so one failed bring-up leaves the stack in
 *                    coredump mode forever). 1 = clear at load, which is the default.
 */
typedef struct {
	int patch_strip;
	int skip_mcuclk4;
	int reset_mode;
	int stp_resync;
	int launcher_pwr_on;
	int patch_count;
	int quiet_ms;
	int per_patch_reset;
	int settle_ms;
	int stp_full_mode;
	int reassert_full;
	int wait_last_evt;
	int rx_timeout_assert;
	int table_retries;
	int clear_assert_flag;
	int skip_patch;
	int clear_assert_state;
	int psm_enable;
	int loaded;
} A3_TUNE, *P_A3_TUNE;

extern A3_TUNE g_a3_tune;
void a3_tune_load(void);

/*
 * [A3] 1 = after the per-patch patch set, rebuild the STP channel (close/open/EN/RDY/MODE/EN)
 * before sending anything else. The last patch makes the MCU jump into the patched code, which
 * leaves the host's STP sequence stale; rebuilding is the reference port's measured fix
 * (their section 75.1). No MCU reset is involved, so the patch stays in place.
 */
#ifndef A3_STP_RESYNC_AFTER_PATCH
#define A3_STP_RESYNC_AFTER_PATCH 1
#endif

/* [A3] 1 = after a READY timeout, drive MCIF commands to read MCU memory. Off: the link is dead there. */
#ifndef A3_LATE_MEM_DUMP
#define A3_LATE_MEM_DUMP 0
#endif

/* [A3] 1 = launcher raises WMT_OPID_PWR_ON at boot (stock -o 1). 0 = the working port behaviour. */
#ifndef A3_LAUNCHER_PWR_ON
#define A3_LAUNCHER_PWR_ON 0
#endif

/* [A3] 1 = read the patch area right after driver-own (4 MCIF commands inside the start window). */
#ifndef A3_EARLY_MEM_DUMP
#define A3_EARLY_MEM_DUMP 0
#endif

/*
 * [A3] 1 = tell the ROM the set is a complete single-patch set: the nibble pair in the address
 * byte becomes 0x11 (count 1, seq 1) regardless of what the file header says.
 *
 * Measured, with everything else identical:
 *   one patch, tag from file (0x21 = count 2) : patch applies and runs (cpupcr 0x608ac240 ->
 *                                               0x609b611c) but the WLAN block is gone afterwards
 *   two patches, tags 0x21/0x22               : block alive (driver-own count 15) but the patch is
 *                                               never applied (cpupcr 0x1170)
 * The ROM evidently treats count as a promise: it applies a set only when it believes the set is
 * complete, and a set it believes is complete is the only way to get both halves at once.
 */
#ifndef A3_FORCE_SINGLE_PATCH_TAG
#define A3_FORCE_SINGLE_PATCH_TAG 0
#endif

/*
 * [A3] Inside A3_T1100_PATCH_MODE: 1 = deliver only the first patch file, as the reference port
 * does; 0 = deliver the whole set.
 *
 * The reference files are a single patch (their header byte 24 is 0x11: count 1, seq 1). Ours are
 * a set of two - 0x21 and 0x22, i.e. count 2 - so delivering only the first one hands the ROM an
 * incomplete set. That is what the last run looks like: the patch does run (cpupcr 0x608ac240 ->
 * 0x609b611c, the 0x6xxxxxxx region the reference also reported) and then the WLAN block is gone
 * (WHLPCR reads 0, WCIR 0x10000804, driver-own fails after 513 polls).
 */
#ifndef A3_T1100_ONE_PATCH
#define A3_T1100_ONE_PATCH 1
#endif

/*
 * [A3] Inside A3_T1100_PATCH_MODE: 1 keeps the low byte of u4PatchAddr as the reference port
 * does, 0 zeroes it.
 *
 * Measured, same recipe otherwise:
 *   low byte kept (0x21) : MCU executes (cpupcr leaves 0x1170 and moves), but the body lands at
 *                          EMI+0x78021 and the WLAN block stays inaccessible (WHLPCR reads 0,
 *                          driver-own fails 504 polls, WCIR 0x10000804)
 *   low byte zeroed      : body lands at EMI+0x78000 as verified, WLAN window alive
 *                          (WHLPCR bit8 set, driver-own count 13), but the MCU stayed at 0x1170
 * Combining them - reference last-fragment handling with a zeroed low byte - is the one
 * combination not yet run.
 */
#ifndef A3_KEEP_ADDR_LOW_BYTE
#define A3_KEEP_ADDR_LOW_BYTE 0
#endif

/*
 * [A3] 1 = use the reference port's exact patch-loading recipe, as a set:
 *   header 48 (no checksum skip), address low byte kept, no EVT wait on the last fragment,
 *   and only the first patch file delivered.
 * Each of these was tried alone in this port and failed; the reference ran them together and
 * its MCU came up patched. Testing them apart is not testing their recipe.
 */
#ifndef A3_T1100_PATCH_MODE
#define A3_T1100_PATCH_MODE 0
#endif

/* [A3] 1 = a stuck STP coredump flag must not block power-on / func-on / the WLAN probe. */
#ifndef A3_ASSERT_FLAG_BYPASS
#define A3_ASSERT_FLAG_BYPASS 1
#endif

/*
 * [A3] 0 = do NOT reset the MCU after the ROM patch set.
 *
 * The reset was added because the WMT link dies after the patches, and it did revive the link
 * (reset ack "yes"). But it also costs the thing that matters: the reference port measured that a
 * partial reset drops the ROM patch mark (section 75.3), and the device shows the consequence -
 * cpupcr stays inside the ROM range (0x156xx) for the whole READY wait, i.e. the MCU never enters
 * the downloaded RAM code, because the ROM it is running has no patch to jump to.
 *
 * Their working configuration performs no MCU reset at all. With every WMT-dependent step now
 * allowed to fail (A3_POST_PATCH_BEST_EFFORT) the power-on no longer needs the link to succeed,
 * and the WLAN probe talks over MCIF anyway - so the reset can go and the patch mark can survive.
 */
#ifndef A3_RESET_AFTER_PATCH_SET
#define A3_RESET_AFTER_PATCH_SET 1
#endif

/* [A3] 1 = do not let a failing STP-triggered whole-chip reset keep tearing down power-on. */
#ifndef A3_SUPPRESS_STP_RST
#define A3_SUPPRESS_STP_RST 1
#endif

/*
 * [A3] A dead WMT link after the ROM patch must not stop the WLAN bring-up.
 *
 * The patch restarts the MCU, after which it stops answering WMT/STP commands, while the WLAN
 * driver talks to the firmware over MCIF (HIF registers + CQDMA) and needs none of that. Kept in
 * this header because both wmt_ic_soc.c (the init scripts) and wmt_core.c (the last STP step
 * before func_on) have to agree on it.
 */
#ifndef A3_POST_PATCH_BEST_EFFORT
#define A3_POST_PATCH_BEST_EFFORT 1
#endif

#include "wmt_ctrl.h"
#include "wmt_exp.h"
#include "wmt_plat.h"
#include "osal.h"
/*******************************************************************************
*                         C O M P I L E R   F L A G S
********************************************************************************
*/
#if defined(MT6620E3) || defined(MT6620E6)	/* need modify this part */
#define CFG_CORE_MT6620_SUPPORT 1	/* whether MT6620 is supported or not */
#else
#define CFG_CORE_MT6620_SUPPORT 1	/* whether MT6620 is supported or not */
#endif

#if defined(MT6628)
#define CFG_CORE_MT6628_SUPPORT 1	/* whether MT6628 is supported or not */
#else
#define CFG_CORE_MT6628_SUPPORT 1	/* whether MT6628 is supported or not */
#endif

#if defined(MT6630)
#define CFG_CORE_MT6630_SUPPORT 1	/* whether MT6630 is supported or not */
#else
#define CFG_CORE_MT6630_SUPPORT 1	/* whether MT6630 is supported or not */
#endif

#if defined(MT6632)
#define CFG_CORE_MT6632_SUPPORT 1	/* whether MT6632 is supported or not */
#else
#define CFG_CORE_MT6632_SUPPORT 1	/* whether MT6632 is supported or not */
#endif

#define CFG_CORE_SOC_SUPPORT 1
/* TODO:[ChangeFeature][George] move this definition outside so that wmt_dev can remove wmt_core.h inclusion. */
#define defaultPatchName "mt66xx_patch_hdr.bin"

/*******************************************************************************
*                                 M A C R O S
********************************************************************************
*/

#define BCNT_PATCH_BUF_HEADROOM (8)

#define BCNT_PATCH_BUF_CHECKSUM (2)

#define DWCNT_HIF_CONF    (4)
#define DWCNT_STRAP_CONF  (4)
#define DWCNT_RESERVED    (8)
#define DWCNT_CTRL_DATA  (16)


#if 0				/* TODO: [obsolete][GeorgeKuo]: remove ubsolete definitions */
#define WMT_SET (1)
#define WMT_QUERY (0)
#define WMT_PKT_FMT_RAW (1)
#define WMT_PKT_FMT_STP (0)
#endif

#define WMT_FUNC_CTRL_ON  (MTK_WCN_BOOL_TRUE)
#define WMT_FUNC_CTRL_OFF (MTK_WCN_BOOL_FALSE)

#define WMT_HDR_LEN             (4)	/* header length */
#define WMT_STS_LEN             (1)	/* status length */
#define WMT_FLAG_LEN            (1)
#define WMT_HIF_UART_INFO_LEN   (4)
#define WMT_FUNC_CTRL_PARAM_LEN (1)
#define WMT_LPBK_CMD_LEN        (5)
#define WMT_LPBK_BUF_LEN        (1024+WMT_LPBK_CMD_LEN)
#define WMT_DEFAULT_BAUD_RATE   (115200)

#define INIT_CMD(c, e, s) {.cmd = c, .cmdSz = sizeof(c), .evt = e, .evtSz = sizeof(e), .str = s}

/*******************************************************************************
*                    E X T E R N A L   R E F E R E N C E S
********************************************************************************
*/

/*******************************************************************************
*                              C O N S T A N T S
********************************************************************************
*/

/*******************************************************************************
*                             D A T A   T Y P E S
********************************************************************************
*/

typedef enum _ENUM_WMT_FM_T {
	WMT_FM_INVALID = 0,
	WMT_FM_I2C = 1,
	WMT_FM_COMM = 2,
	WMT_FM_MAX
} ENUM_WMT_FM_T, *P_ENUM_WMT_FM_T;

typedef enum _ENUM_WMT_HIF_T {
	WMT_HIF_UART = 0,
	WMT_HIF_SDIO = 1,
	WMT_HIF_BTIF = 2,
	WMT_HIF_MAX
} ENUM_WMT_HIF_T, *P_ENUM_WMT_HIF_T;

#if 0				/* [George] moved to wmt_exp.h for hif_sdio's use */
typedef enum {
	WMT_SDIO_SLOT_INVALID = 0,
	WMT_SDIO_SLOT_SDIO1 = 1,	/* Wi-Fi dedicated SDIO1 */
	WMT_SDIO_SLOT_SDIO2 = 2,
	WMT_SDIO_SLOT_MAX
} WMT_SDIO_SLOT_NUM;

typedef enum {
	WMT_SDIO_FUNC_STP = 0,
	WMT_SDIO_FUNC_WIFI = 1,
	WMT_SDIO_FUNC_MAX
} WMT_SDIO_FUNC_TYPE;
#endif

typedef enum _ENUM_WMT_OPID_T {
	WMT_OPID_HIF_CONF = 0,
	WMT_OPID_PWR_ON = 1,
	WMT_OPID_PWR_OFF = 2,
	WMT_OPID_FUNC_ON = 3,
	WMT_OPID_FUNC_OFF = 4,
	WMT_OPID_REG_RW = 5,	/* TODO:[ChangeFeature][George] is this OP obsoleted? */
	WMT_OPID_EXIT = 6,
	WMT_OPID_PWR_SV = 7,
	WMT_OPID_DSNS = 8,
	WMT_OPID_LPBK = 9,
	WMT_OPID_CMD_TEST = 10,
	WMT_OPID_HW_RST = 11,
	WMT_OPID_SW_RST = 12,
	WMT_OPID_BAUD_RST = 13,
	WMT_OPID_STP_RST = 14,
	WMT_OPID_THERM_CTRL = 15,
	WMT_OPID_EFUSE_RW = 16,
	WMT_OPID_GPIO_CTRL = 17,
	WMT_OPID_SDIO_CTRL = 18,
	WMT_OPID_FW_COREDMP = 19,
	WMT_OPID_GPIO_STATE = 20,
	WMT_OPID_BGW_DS = 21,
	WMT_OPID_SET_MCU_CLK = 22,
	WMT_OPID_ADIE_LPBK_TEST = 23,
#ifdef CONFIG_MTK_COMBO_ANT
	WMT_OPID_ANT_RAM_DOWN = 24,
	WMT_OPID_ANT_RAM_STA_GET = 25,
#endif
#if CFG_WMT_LTE_COEX_HANDLING
	WMT_OPID_IDC_MSG_HANDLING = 26,
#endif
	WMT_OPID_TRIGGER_STP_ASSERT = 27,
	WMT_OPID_FLASH_PATCH_DOWN = 28,
	WMT_OPID_FLASH_PATCH_VER_GET = 29,
	WMT_OPID_UTC_TIME_SYNC = 30,
	WMT_OPID_FW_LOG_CTRL = 31,
	WMT_OPID_WLAN_PROBE = 32,
	WMT_OPID_WLAN_REMOVE = 33,
	WMT_OPID_GPS_MCU_CTRL = 34,
	WMT_OPID_TRY_PWR_OFF = 35,
	WMT_OPID_BLANK_STATUS_CTRL = 36,
	WMT_OPID_MET_CTRL = 37,
	WMT_OPID_MAX
} ENUM_WMT_OPID_T, *P_ENUM_WMT_OPID_T;

typedef OSAL_OP_DAT WMT_OP;
typedef P_OSAL_OP_DAT P_WMT_OP;

typedef enum _ENUM_WMT_UART_FC_T {
	WMT_UART_NO_FC = 0,
	WMT_UART_MTK_SW_FC = 1,
	WMT_UART_LUX_SW_FC = 2,
	WMT_UART_HW_FC = 3,
	WMT_UART_MAX
} ENUM_WMT_UART_FC_T, *P_ENUM_UART_FC_T;


typedef struct _WMT_HIF_CONF {
	UINT32 hifType;		/* HIF Type */
	UINT32 uartFcCtrl;	/* UART FC config */
	UINT32 au4HifConf[DWCNT_HIF_CONF];	/* HIF Config */
	UINT32 au4StrapConf[DWCNT_STRAP_CONF];	/* Strap Config */
} WMT_HIF_CONF, *P_WMT_HIF_CONF;

typedef INT32(*WMT_OPID_FUNC) (P_WMT_OP);

struct WMT_BYTE_ARRAY {
	UINT32 size;
	PUINT8 data;
};

typedef struct _WMT_GEN_CONF {
	UINT8 cfgExist;

	UINT8 coex_wmt_ant_mode;
	UINT8 coex_wmt_ant_mode_ex;
	UINT8 coex_wmt_ext_component;
	UINT8 coex_wmt_wifi_time_ctl;
	UINT8 coex_wmt_ext_pta_dev_on;
	/*combo chip and LTE coex filter mode setting */
	UINT8 coex_wmt_filter_mode;

	UINT8 coex_bt_rssi_upper_limit;
	UINT8 coex_bt_rssi_mid_limit;
	UINT8 coex_bt_rssi_lower_limit;
	UINT8 coex_bt_pwr_high;
	UINT8 coex_bt_pwr_mid;
	UINT8 coex_bt_pwr_low;

	UINT8 coex_wifi_rssi_upper_limit;
	UINT8 coex_wifi_rssi_mid_limit;
	UINT8 coex_wifi_rssi_lower_limit;
	UINT8 coex_wifi_pwr_high;
	UINT8 coex_wifi_pwr_mid;
	UINT8 coex_wifi_pwr_low;

	UINT8 coex_ext_pta_hi_tx_tag;
	UINT8 coex_ext_pta_hi_rx_tag;
	UINT8 coex_ext_pta_lo_tx_tag;
	UINT8 coex_ext_pta_lo_rx_tag;
	UINT16 coex_ext_pta_sample_t1;
	UINT16 coex_ext_pta_sample_t2;
	UINT8 coex_ext_pta_wifi_bt_con_trx;

	UINT32 coex_misc_ext_pta_on;
	UINT32 coex_misc_ext_feature_set;
	/*GPS LNA setting */
	UINT8 wmt_gps_lna_pin;
	UINT8 wmt_gps_lna_enable;
	/*Power on sequence */
	UINT8 pwr_on_rtc_slot;
	UINT8 pwr_on_ldo_slot;
	UINT8 pwr_on_rst_slot;
	UINT8 pwr_on_off_slot;
	UINT8 pwr_on_on_slot;
	UINT8 co_clock_flag;

	/*deep sleep feature flag*/
	UINT8 disable_deep_sleep_cfg;

	/* Combo chip side SDIO driving setting */
	UINT32 sdio_driving_cfg;

	/* Combo chip WiFi path setting */
	UINT16 coex_wmt_wifi_path;
	/* Combo chip WiFi eLAN gain setting */
	UINT8  coex_wmt_ext_elna_gain_p1_support;
	UINT32 coex_wmt_ext_elna_gain_p1_D0;
	UINT32 coex_wmt_ext_elna_gain_p1_D1;
	UINT32 coex_wmt_ext_elna_gain_p1_D2;
	UINT32 coex_wmt_ext_elna_gain_p1_D3;
	PINT8  coex_wmt_antsel_invert_support;
	UINT8  coex_wmt_ext_epa_mode;

	struct WMT_BYTE_ARRAY *coex_wmt_epa_elna;

	UINT8 bt_tssi_from_wifi;
	UINT16 bt_tssi_target;

	UINT8 coex_config_bt_ctrl;
	UINT8 coex_config_bt_ctrl_mode;
	UINT8 coex_config_bt_ctrl_rw;

	UINT8 coex_config_addjust_opp_time_ratio;
	UINT8 coex_config_addjust_opp_time_ratio_bt_slot;
	UINT8 coex_config_addjust_opp_time_ratio_wifi_slot;

	UINT8 coex_config_addjust_ble_scan_time_ratio;
	UINT8 coex_config_addjust_ble_scan_time_ratio_bt_slot;
	UINT8 coex_config_addjust_ble_scan_time_ratio_wifi_slot;

} WMT_GEN_CONF, *P_WMT_GEN_CONF;

typedef enum _ENUM_DRV_STS_ {
#if 0
	DRV_STS_INVALID = 0,
	DRV_STS_UNREG = 1,	/* Initial State */
#endif
	DRV_STS_POWER_OFF = 0,	/* initial state */
	DRV_STS_POWER_ON = 1,	/* powered on, only WMT */
	DRV_STS_FUNC_ON = 2,	/* FUNC ON */
	DRV_STS_MAX
} ENUM_DRV_STS, *P_ENUM_DRV_STS;

typedef enum _WMT_IC_PIN_ID_ {
	WMT_IC_PIN_AUDIO = 0,
	WMT_IC_PIN_EEDI = 1,
	WMT_IC_PIN_EEDO = 2,
	WMT_IC_PIN_GSYNC = 3,
	WMT_IC_PIN_MAX
} WMT_IC_PIN_ID, *P_WMT_IC_PIN_ID;


typedef enum _WMT_IC_PIN_STATE_ {
	WMT_IC_PIN_EN = 0,
	WMT_IC_PIN_DIS = 1,
	WMT_IC_AIF_0 = 2,	/* = CMB_STUB_AIF_0, */
	WMT_IC_AIF_1 = 3,	/* = CMB_STUB_AIF_1, */
	WMT_IC_AIF_2 = 4,	/* = CMB_STUB_AIF_2, */
	WMT_IC_AIF_3 = 5,	/* = CMB_STUB_AIF_3, */
	WMT_IC_PIN_MUX = 6,
	WMT_IC_PIN_GPIO = 7,
	WMT_IC_PIN_GPIO_HIGH = 8,
	WMT_IC_PIN_GPIO_LOW = 9,
	WMT_IC_PIN_STATE_MAX
} WMT_IC_PIN_STATE, *P_WMT_IC_PIN_STATE;

typedef enum _WMT_CO_CLOCK_ {
	WMT_CO_CLOCK_DIS = 0,
	WMT_CO_CLOCK_EN = 1,
	WMT_CO_CLOCK_DCXO = 2,
	WMT_CO_CLOCK_MAX
} WMT_CO_CLOCK, *P_WMT_CO_CLOCK;


typedef INT32(*SW_INIT) (P_WMT_HIF_CONF pWmtHifConf);
typedef INT32(*SW_DEINIT) (P_WMT_HIF_CONF pWmtHifConf);
typedef INT32(*IC_PIN_CTRL) (WMT_IC_PIN_ID id, WMT_IC_PIN_STATE state, UINT32 flag);
typedef INT32(*IC_VER_CHECK) (VOID);
typedef INT32(*CO_CLOCK_CTRL) (WMT_CO_CLOCK on);
typedef MTK_WCN_BOOL(*IS_QUICK_SLEEP_SUPPORT) (VOID);
typedef MTK_WCN_BOOL(*IS_AEE_DUMP_SUPPORT) (VOID);
typedef MTK_WCN_BOOL(*TRIGGER_STP_ASSERT) (VOID);
typedef MTK_WCN_BOOL(*DEEP_SLEEP_CONTROL) (INT32 value);


typedef struct _WMT_IC_OPS_ {
	UINT32 icId;
	SW_INIT sw_init;
	SW_DEINIT sw_deinit;
	IC_PIN_CTRL ic_pin_ctrl;
	IC_VER_CHECK ic_ver_check;
	CO_CLOCK_CTRL co_clock_ctrl;
	IS_QUICK_SLEEP_SUPPORT is_quick_sleep;
	IS_AEE_DUMP_SUPPORT is_aee_dump_support;
	TRIGGER_STP_ASSERT trigger_stp_assert;
	DEEP_SLEEP_CONTROL deep_sleep_ctrl;
} WMT_IC_OPS, *P_WMT_IC_OPS;

typedef struct _WMT_CTX_ {
	ENUM_DRV_STS eDrvStatus[WMTDRV_TYPE_MAX];	/* Controlled driver status */
	UINT32 wmtInfoBit;	/* valid info bit */
	WMT_HIF_CONF wmtHifConf;	/* HIF information */

	/* Pointer to WMT_IC_OPS. Shall be assigned to a correct table in stp_init
	 * if and only if getting chip id successfully. hwver and fwver are kept in
	 * WMT-IC module only.
	 */
	P_WMT_IC_OPS p_ic_ops;
	UINT32 wmtBlankStatus;	/* Controlled blank status */
} WMT_CTX, *P_WMT_CTX;

/* TODO:[ChangeFeature][George] remove WMT_PKT. replace it with hardcoded arrays. */
/* Using this struct relies on compiler's implementation and pack() settings */
typedef struct _WMT_PKT_ {
	UINT8 eType;		/* WMT_PKT_TYPE_* */
	UINT8 eOpCode;		/* OPCODE_* */
	UINT16 u2SduLen;	/* 2 bytes length, little endian */
	UINT8 aucParam[32];
} WMT_PKT, *P_WMT_PKT;

/* WMT Packet Format */
typedef enum _ENUM_WMT_PKT_TYPE {
	WMT_PKT_TYPE_INVALID = 0,
	WMT_PKT_TYPE_CMD = 1,
	WMT_PKT_TYPE_EVENT = 2,
	WMT_PKT_TYPE_MAX
} ENUM_WMT_PKT_TYPE, *P_ENUM_WMT_PKT_TYPE;

typedef enum _ENUM_OPCODE {
	OPCODE_INVALID = 0,
	OPCODE_PATCH = 1,
	OPCODE_TEST = 2,
	OPCODE_WAKEUP = 3,
	OPCODE_HIF = 4,
	OPCODE_STRAP_CONF = 5,
	OPCODE_FUNC_CTRL = 6,
	OPCODE_RESET = 7,
	OPCODE_INT = 8,
	OPCODE_MAX
} ENUM_OPCODE, *P_ENUM_OPCODE;

typedef enum {
	WMT_STP_CONF_EN = 0,
	WMT_STP_CONF_RDY = 1,
	WMT_STP_CONF_MODE = 2,
	WMT_STP_CONF_MAX
} WMT_STP_CONF_TYPE;

struct init_script {
	PUINT8 cmd;
	UINT32 cmdSz;
	PUINT8 evt;
	UINT32 evtSz;
	PUINT8 str;
};

typedef struct _WMT_PATCH {
	UINT8 ucDateTime[16];
	UINT8 ucPLat[4];
	UINT16 u2HwVer;
	UINT16 u2SwVer;
	UINT32 u4PatchVer;
} WMT_PATCH, *P_WMT_PATCH;

struct wmt_rom_patch {
	UINT8 ucDateTime[16];
	UINT8 ucPLat[4];
	UINT16 u2HwVer;
	UINT16 u2SwVer;
	UINT32 u4PatchAddr;
	UINT32 u4PatchType;
	UINT32 u4CRC[4];
};


/*******************************************************************************
*                            P U B L I C   D A T A
********************************************************************************
*/

/*******************************************************************************
*                           P R I V A T E   D A T A
********************************************************************************
*/

/*******************************************************************************
*                  F U N C T I O N   D E C L A R A T I O N S
********************************************************************************
*/

extern INT32 wmt_core_init(VOID);
extern INT32 wmt_core_deinit(VOID);

/*****************************************************************************
* FUNCTION
*  mtk_wcn_wmtd
* DESCRIPTION
*  deinit STP kernel
* PARAMETERS
*  void
* RETURNS
*  INT32    0 = success, others = failure
*****************************************************************************/
extern INT32 wmt_core_opid(P_WMT_OP pWmtOp);

extern INT32 wmt_core_ctrl(ENUM_WMT_CTRL_T ctrId, PULONG pPa1, PULONG pPa2);
extern INT32 wmt_core_rx_flush(UINT32 type);
extern INT32 wmt_core_stp_resync(VOID);

extern INT32 wmt_core_func_ctrl_cmd(ENUM_WMTDRV_TYPE_T type, MTK_WCN_BOOL fgEn);

extern INT32 wmt_core_reg_rw_raw(UINT32 isWrite, UINT32 offset, PUINT32 pVal, UINT32 mask);

extern VOID wmt_core_dump_data(PUINT8 pData, PUINT8 pTitle, UINT32 len);

extern MTK_WCN_BOOL wmt_core_patch_check(UINT32 u4PatchVer, UINT32 u4HwVer);

extern INT32 wmt_core_init_script_retry(struct init_script *script, INT32 count, INT32 retry, INT32 dump_err_log);

extern INT32 wmt_core_init_script(struct init_script *script, INT32 count);

extern INT32 wmt_core_rx(PUINT8 pBuf, UINT32 bufLen, PUINT32 readSize);

extern INT32
wmt_core_tx(const PUINT8 pData, UINT32 size, PUINT32 writtenSize, MTK_WCN_BOOL bRawFlag);
extern MTK_WCN_BOOL wmt_core_is_quick_ps_support(VOID);

extern MTK_WCN_BOOL wmt_core_get_aee_dump_flag(VOID);
extern MTK_WCN_BOOL wmt_core_trigger_stp_assert(VOID);
#ifdef CONFIG_MTK_COMBO_CHIP_DEEP_SLEEP_SUPPORT
extern MTK_WCN_BOOL wmt_core_deep_sleep_ctrl(INT32 value);
#endif
extern VOID wmt_core_set_coredump_state(ENUM_DRV_STS state);

#if CFG_CORE_INTERNAL_TXRX
extern INT32 wmt_core_lpbk_do_stp_init(void);
extern INT32 wmt_core_lpbk_do_stp_deinit(void);
#endif

extern VOID wmt_core_set_coredump_state(ENUM_DRV_STS state);
extern ENUM_DRV_STS wmt_core_get_drv_status(ENUM_WMTDRV_TYPE_T type);
#if CFG_WMT_LTE_COEX_HANDLING
extern VOID wmt_core_set_flag_for_test(UINT32 enable);
extern UINT32 wmt_core_get_flag_for_test(VOID);
#endif

#if CFG_CORE_MT6620_SUPPORT
extern WMT_IC_OPS wmt_ic_ops_mt6620;
#endif

#if CFG_CORE_MT6628_SUPPORT
extern WMT_IC_OPS wmt_ic_ops_mt6628;
#endif

#if CFG_CORE_MT6630_SUPPORT
extern WMT_IC_OPS wmt_ic_ops_mt6630;
#endif

#if CFG_CORE_MT6632_SUPPORT
extern WMT_IC_OPS wmt_ic_ops_mt6632;
#endif

#if CFG_CORE_SOC_SUPPORT
extern WMT_IC_OPS wmt_ic_ops_soc;
#endif

extern P_WMT_GEN_CONF wmt_get_gen_conf_pointer(VOID);

VOID wmt_core_set_blank_status(UINT32 on_off_flag);
extern UINT32 wmt_core_get_blank_status(VOID);

INT32 wmt_blank_status_ctrl(UINT32 on_off_flag);

/*******************************************************************************
*                              F U N C T I O N S
********************************************************************************
*/

static _osal_inline_ MTK_WCN_BOOL wmt_core_ic_ops_check(P_WMT_IC_OPS p_ops)
{
	if (!p_ops)
		return MTK_WCN_BOOL_FALSE;
	if ((p_ops->sw_init == NULL)
	    || (p_ops->sw_deinit == NULL)
	    || (p_ops->ic_ver_check == NULL)
	    || (p_ops->ic_pin_ctrl == NULL)) {
		return MTK_WCN_BOOL_FALSE;
	}
	return MTK_WCN_BOOL_TRUE;
}

#endif				/* _WMT_CORE_H_ */
