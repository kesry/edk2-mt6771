/** @file

  Internal header for the OPPO A3 (MT6771) microSD (MSDC1) DXE host driver.

  Where the register definitions come from
  ----------------------------------------
  The MSDC controller register file is identical on MSDC0 (eMMC) and MSDC1
  (microSD); only the "top" block differs. Every offset and bit below is copied
  verbatim from the already working eMMC driver of this repository,

    Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771MmcHostDxe/Mt6771MmcHostDxe.h

  which in turn derives them from the GPL-2.0-only MediaTek MSDC WIP driver in
  edk2-mtk, branch origin/next-msdc (MsdcDxe.h / MsdcDxe.c / MsdcUtils.c).
  Using the same definitions is deliberate: the eMMC path is proven on this
  board, so the SD driver speaks to the controller through the exact same
  register model instead of a second, unverified one.

  The blocks that are *not* shared and therefore carry their own citations:

    SDC_ADV_CFG0 INDEX_CHECK / ENDBIT_CHECK
      vendor ComboA/msdc_reg.h via kernel/6.18/patches/
      0006-a3-msdc1-check-endbit.patch (bits 15 / 14 at offset 0x64). Clearing
      them on MSDC1 is required for responses to be accepted at all; see
      docs/sdcard.md layer 3.

    MSDC1 base / top / clock source / card-detect behaviour
      Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb, node msdc@11240000:
        reg = <0 0x11240000 0 0x10000>, <0 0x11e10000 0 0x1000>
        interrupts = <0 0x4e 8>            (GIC SPI 78)
        bus-width = <4>, index = <1>, clk_src = <4>
      and the mainline board tree patch kernel/6.18/patches/0005-a3-mainline-dts.patch
      which declares the MSDC1 source clock as clk_msdc30 = 0xbebc200 (200 MHz).

  Copyright (c) 2026, kesry. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent

**/

#ifndef MT6771_SD_HOST_DXE_H_
#define MT6771_SD_HOST_DXE_H_

#include <Uefi.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiLib.h>

#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/MtkPmicWrapper.h>

#define MT6771_SD_BLOCK_SIZE 512u

#ifndef A3_SD_ARRAY_SIZE
#define A3_SD_ARRAY_SIZE(a) (sizeof (a) / sizeof ((a)[0]))
#endif
#define MT6771_SD_FIFO_SIZE  128u

//
// MSDC register offsets (identical for MSDC0 and MSDC1). Verbatim from
// Mt6771MmcHostDxe.h, which took them from origin/next-msdc:MsdcDxe.h.
//
#define MSDC_CFG         0x000u
#define MSDC_IOCON       0x004u
#define MSDC_PS          0x008u
#define MSDC_INT         0x00cu
#define MSDC_INTEN       0x010u
#define MSDC_FIFOCS      0x014u
#define MSDC_TXDATA      0x018u
#define MSDC_RXDATA      0x01cu
#define SDC_CFG          0x030u
#define SDC_CMD          0x034u
#define SDC_ARG          0x038u
#define SDC_STS          0x03cu
#define SDC_RESP0        0x040u
#define SDC_RESP1        0x044u
#define SDC_RESP2        0x048u
#define SDC_RESP3        0x04cu
#define SDC_BLK_NUM      0x050u
#define SDC_ADV_CFG0     0x064u

//
// SDC_ADV_CFG0 fields. INDEX_CHECK/ENDBIT_CHECK: vendor msdc_reg.h as quoted by
// kernel/6.18/patches/0006-a3-msdc1-check-endbit.patch. On MSDC1 both must be
// 0, otherwise the controller rejects perfectly good responses.
//
#define SDC_ADV_CFG0_ENDBIT_CHECK  BIT14
#define SDC_ADV_CFG0_INDEX_CHECK   BIT15
#define SDC_RX_ENHANCE_EN          BIT20

#define MSDC_CFG_MODE          BIT0
#define MSDC_CFG_CCKPD         BIT1
#define MSDC_CFG_RST           BIT2
#define MSDC_CFG_PIO           BIT3
#define MSDC_CFG_CCKSB         BIT7
#define MSDC_CFG_CKMD_SHIFT    20u
#define MSDC_CFG_CKDIV_SHIFT   8u

#define MSDC_INT_CMDRDY        BIT8
#define MSDC_INT_CMDTMO        BIT9
#define MSDC_INT_CMDCRCERR     BIT10
#define MSDC_INT_ACMDRDY       BIT3
#define MSDC_INT_ACMDTMO       BIT4
#define MSDC_INT_ACMDCRCERR    BIT5
#define MSDC_INT_XFER_COMPL    BIT12
#define MSDC_INT_DATTMO        BIT14
#define MSDC_INT_DATCRCERR     BIT15

#define MSDC_INT_CMDSTS (MSDC_INT_CMDRDY | MSDC_INT_CMDTMO | \
                         MSDC_INT_CMDCRCERR | MSDC_INT_ACMDRDY | \
                         MSDC_INT_ACMDTMO | MSDC_INT_ACMDCRCERR)
#define MSDC_INT_DATSTS (MSDC_INT_XFER_COMPL | MSDC_INT_DATTMO | MSDC_INT_DATCRCERR)

#define MSDC_FIFOCS_CLR         BIT31
#define MSDC_FIFO_RXBYTES_MASK  0xffu
#define MSDC_FIFO_TXBYTES_SHIFT 16u
#define MSDC_FIFO_TXBYTES_MASK  (0xffu << MSDC_FIFO_TXBYTES_SHIFT)

#define SDC_CFG_BUS_WIDTH_SHIFT 16u
#define SDC_CFG_SDIO            BIT19
#define SDC_CFG_SDIOIDE         BIT20

#define SDC_CMD_RSP_TYPE_SHIFT  7u
#define SDC_CMD_SINGLE_BLK      BIT11
#define SDC_CMD_MULTIPLE_BLK    BIT12
#define SDC_CMD_RW              BIT13
#define SDC_CMD_STOP_CMD        BIT14
#define SDC_CMD_BLK_SIZE_SHIFT  16u

#define SDC_STS_BUSY            BIT0
#define SDC_STS_CMDBUSY         BIT1

#define MSDC_BUS_WIDTH_1 0u
#define MSDC_BUS_WIDTH_4 1u
#define MSDC_BUS_WIDTH_8 2u

#define MSDC_MCLK_DIV    0u
#define MSDC_MCLK_NO_DIV 1u

#define SCLK_CYCLES_SHIFT 20u

//
// Interrupt/response types as programmed into SDC_CMD bits 9:7. Names follow
// mtk-sd.c:msdc_cmd_find_resp(): 0 = no response, 1 = 48-bit with CRC
// (R1/R5/R6/R7), 2 = 136-bit with CRC (R2), 3 = 48-bit without CRC (R3/R4),
// 7 = R1b (48-bit with CRC plus busy on DAT0).
//
#define SD_RESP_NONE 0u
#define SD_RESP_R1   1u
#define SD_RESP_R2   2u
#define SD_RESP_R3   3u
#define SD_RESP_R1B  7u

//
// Per-operation limits. Two rules on top of these, enforced in the .c:
//   * no single poll exceeds A3_SD_MAX_POLL_US (2 s), whatever it asks for,
//   * the whole bring-up shares a 5 s budget (A3_SD_INIT_BUDGET_US), after
//     which every wait returns EFI_TIMEOUT.
// The data limit used to be 5 s on its own, which allowed a single stuck FIFO to
// eat the entire allowance a boot may reasonably give a diagnostic driver.
//
#define MT6771_CMD_WAIT_TIMEOUT_US  2000000u
#define MT6771_DAT_WAIT_TIMEOUT_US  2000000u
#define MT6771_BUSY_WAIT_TIMEOUT_US 2000000u

//
// Clock gates. Same register as the eMMC driver but bits 4 / 16 instead of
// 2 / 6 (MSDC0) and 4 / 16 (MSDC1): vendor clk-mt6771.c maps INFRACFG_AO_MSDC1_CG and
// INFRACFG_AO_MSDC1_SCK_CG into the infra1 gate group. infra1 set/sta are
// 0x88 / 0x94 inside INFRA_AO (0x10001000), see Mt6771MmcHostDxe.c:55-59.
//
#define MT6771_INFRA_AO_BASE    0x10001000u
#define INFRA1_CG_SET           0x0088u
#define INFRA1_CG_STA           0x0094u
//
// INFRA3 is a third group in the same block, and MSDC1 has a gate there too:
// clk-mt6771.c:1199-1203 (INFRA3 group, infra3_cg_regs at :987-991 -> set/clr/sta
// = 0xc0/0xc4/0xc8)
//
//   GATE_INFRA3(INFRACFG_AO_MSDC0_SELF_CG, "infra_msdc0_self", "msdc50_0_sel", 0)
//   GATE_INFRA3(INFRACFG_AO_MSDC1_SELF_CG, "infra_msdc1_self", "msdc50_0_sel", 1)
//
// "SELF" is the block's own root clock, and the reasoning that used to justify
// writing it here ("MSDC0's self gate is already open because LK boots from
// eMMC, MSDC1's is therefore closed") is wrong on this board: sta3 reads 0x42,
// so MSDC0_SELF (bit 0) is *closed* while MSDC0 works. A self gate is therefore
// not what makes one of these blocks answer, and #1183 showed the write was
// actively harmful - see the clock-gate stage in the .c: gates are now written
// only into a window that does not answer.
//
#define INFRA3_CG_SET           0x00c0u
#define INFRA3_CG_STA           0x00c8u

//
// TOPCKGEN: the source mux of the MSDC1 card clock. Read-only here - this driver
// never programs the top clocks, because a wrong write to topckgen takes the
// whole SoC's clocks with it. The values are still worth reporting, because
// "the gate is open but the mux has no live parent" looks exactly like "the
// controller is dead".
//
//   register map: kernel/6.18/vpu/vendor/clk/clk-mt6771.c
//     CK_CFG_UPDATE = cksys + 0x004          (self-clearing update strobe)
//     CK_CFG_4      = cksys + 0x080
//     MUX_CLR_SET_UPD(TOP_MUX_MSDC30_1, ..., CK_CFG_4, ..., 16, 3, 23,
//                     CK_CFG_UPDATE, 18)     -> mux field bits 16..18, update bit 18
//     GATE_INFRA1(INFRACFG_AO_MSDC1_SCK_CG, "infra_msdc1_sck", "msdc30_1_sel", 16)
//   base: kernel/6.18/patches/0005-a3-mainline-dts.patch:998-1000
//     topckgen@10000000 { reg = <0x00 0x10000000 0x00 0x1000>; }
//
//
// Both addresses below are confirmed from the device tree LK ships
// (Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb):
//   topckgen@10000000     [mediatek,mt6765-topckgen syscon] reg = 0x10000000
//   apmixed@1000c000      [mediatek,apmixed syscon]          reg = 0x1000c000
// and the offsets from the vendor clock driver,
// kernel/6.18/vpu/vendor/clk/clk-mt6771.c:
//   :220-224  CK_CFG_4 = 0x80, CK_CFG_4_SET = 0x84, CK_CFG_4_CLR = 0x88
//   :78       CK_CFG_UPDATE = cksys + 0x004
//   :808-810  MUX_CLR_SET_UPD(TOP_MUX_MSDC30_1, ..., CK_CFG_4, ...,
//                              16, 3, 23, CLK_CFG_UPDATE, 18)
//             -> mux field bits 16..18, update strobe = CK_CFG_UPDATE bit 18
//   :579-586  msdc30_1_parents = clk26m, univpll_d3_d2, syspll_d3_d2,
//             syspll_d7, msdcpll_d2   (index 4 = 200 MHz, vendor
//             dt-bindings/mmc/mt6771-msdc.h: MSDC30_CLKSRC_200MHZ = 4)
//   :1937     PLL(APMIXED_MSDCPLL, "msdcpll", 0x0250, 0x025C, 0x1, 0, 0,
//             22, 0x0254, 24, 0x0, 0x0254, 0)
//             -> CON0 = apmixed + 0x250, CON1 = +0x254, PWR_CON0 = +0x25C
// LK's own DTB also names clk_msdcpll as a 400 MHz fixed clock, so
// msdcpll_d2 (mux index 4) is the 200 MHz source this driver assumes.
//
#define MT6771_TOPCKGEN_BASE     0x10000000u
#define TOPCK_CK_CFG_UPDATE      0x0004u
#define TOPCK_CK_CFG_4           0x0080u
#define TOPCK_MSDC30_1_SHIFT     16u
#define TOPCK_MSDC30_1_MASK      0x7u
#define TOPCK_UPDATE_MSDC30_1    BIT18
#define TOPCK_MSDC30_1_200MHZ    4u

#define MT6771_APMIXED_BASE      0x1000c000u
#define APMIXED_MSDCPLL_CON0     0x0250u
#define APMIXED_MSDCPLL_CON1     0x0254u
#define APMIXED_MSDCPLL_PWR      0x025cu
//
// Control PLLs, same PLL() table (clk-mt6771.c:1925-1936): mainpll CON0 0x220
// PWR 0x22C, univ2pll CON0 0x230 PWR 0x23C. Both must be up for the SoC to run.
//
//
// Control PLL registers, same PLL() table (clk-mt6771.c:1925-1936). Using a
// PLL that is known to run as the reference for the same read path is the only
// way to say whether a value means what it looks like.
//   mainpll  CON0 0x220  CON1 0x224  PWR 0x22C
//   univ2pll CON0 0x230  CON1 0x234  PWR 0x23C
// CON1 layout for this PLL family: PCW in bits 0..21, PD (power down) bit 24,
// and for the PLLs mainline waits on, the PLL_STB lock indication is bit 31 of
// CON1 (drivers/clk/mediatek/clk-mtk.c: mtk_clk_pll_wait_ready reads the
// pcw_reg and tests BIT(31)).
//
#define APMIXED_MAINPLL_CON0     0x0220u
#define APMIXED_MAINPLL_CON1     0x0224u
#define APMIXED_MAINPLL_PWR      0x022cu
#define APMIXED_UNIV2PLL_CON0    0x0230u
#define APMIXED_UNIV2PLL_CON1    0x0234u
#define APMIXED_UNIV2PLL_PWR     0x023cu
#define APMIXED_PLL_CON1_PD      BIT24
#define APMIXED_PLL_CON1_STB     BIT31

//
// Read-only controls for the two MSDC windows: MSDC0 (eMMC) is the one that
// works, MSDC1 (microSD) is the one that answers 0. The MSDC1 top block is the
// vendor's separate "mediatek,msdc1_top" register file at 0x11e10000 (LK DTB:
// reg = <0x11240000 0x10000>, <0x11e10000 0x1000>); the kernel patch
// kernel/6.18/patches/0004-a3-msdc1-skip-emmc-top.patch measured
// 0x11e10000 = 0x0000A000 and 0x11e10004 = 0x00000800 on the device, which is
// the reference for "is this window answering at all".
//
#define MT6771_MSDC0_BASE        0x11230000u
#define MT6771_MSDC1_TOP_BASE    0x11e10000u
//
// PWR_CON0 bits, used for reading only. The vendor PLL() table (clk-mt6771.c:
// 1937) puts the enable mask in CON0 bit 0 (`#define PLL_EN (0x1 << 0)`, :54) and
// PWR_CON0's own bits are PWR_ON bit0 / ISO_EN bit1 (:55-56); :2583 reads CON0
// bit 0 to decide whether MSDCPLL is running. Note "PLL_EN = PWR_CON0 bit4" is
// not a thing on this SoC - the driver used to decode that bit and it is
// meaningless.
//
// Nothing here is ever written: MSDCPLL also feeds the eMMC (msdc50_0_sel selects
// msdcpll_ck, clk-mt6771.c:570-577), so the card slot does not get to touch it.
//
#define APMIXED_PLL_PWR_ON       BIT0
#define APMIXED_PLL_ISO_EN       BIT1
#define APMIXED_PLL_EN           BIT4

// CK_CFG_4 set/clr shadows (clk-mt6771.c:220-224)
#define TOPCK_CK_CFG_4_SET       0x0084u
#define TOPCK_CK_CFG_4_CLR       0x0088u
#define INFRA1_MSDC1_CG_BIT     BIT4
#define INFRA1_MSDC1_SCK_BIT    BIT16
#define INFRA3_MSDC1_SELF_BIT   BIT1

//
// MT6358 PMIC registers behind the pwrap. Reached through
// gMediaTekPmicWrapperProtocolGuid (PmicWrapperDxe), the same 16-bit WACS2
// interface MT6358PmicDxe.c uses.
//
//   0x1d70 LDO_VMCH_EINT_SD_CFG : bit0 SD_EN, bit2 SD_POL
//          vendor mt-plat/mt6771/include/mach/upmu_hw.h:1584 /
//          :15248-15253, quoted in
//          kernel/6.18/patches/0008-a3-msdc1-vmch-sd-en.patch and in
//          docs/sdcard.md layer 7.
//   0x1cd8 LDO_VMCH_CON0, 0x1ce6 LDO_VMCH_CON1,
//   0x1cc4 LDO_VMC_CON0,  0x1cd2 LDO_VMC_CON1,
//   0x1e48 LDO_VMCH_ANA_CON0, 0x1e4c LDO_VMC_ANA_CON0
//          MT6358PmicDxe.h:22-30.
//
#define MT6358_LDO_VMCH_EINT_SD_CFG  0x1d70u
#define MT6358_LDO_VMCH_SD_EN        BIT0
#define MT6358_LDO_VMC_CON0          0x1cc4u
#define MT6358_LDO_VMC_CON1          0x1cd2u
#define MT6358_LDO_VMC_ANA_CON0      0x1e4cu
#define MT6358_LDO_VMCH_CON0         0x1cd8u
#define MT6358_LDO_VMCH_CON1         0x1ce6u
#define MT6358_LDO_VMCH_ANA_CON0     0x1e48u
#define MT6358_LDO_CON0_SW_OP_EN     BIT0
#define MT6358_LDO_CON1_STA          BIT15

typedef struct {
  UINTN    MsdcBase;
  UINTN    TopBase;
  UINT32   SourceClockHz;
  UINT32   SclkHz;
  UINT32   CmdTimeoutUs;     // SdSendCmd response timeout, shortened for the presence probe
  UINT32   BusWidth;
  UINT32   Rca;
  UINT32   Response[4];
  UINT64   SectorCount;
  BOOLEAN  HighCapacity;      // CSD v2.0 => block addressing (SDHC/SDXC)
  BOOLEAN  FourBitOk;         // SCR says the card supports a 4-bit bus
  BOOLEAN  WriteProtected;    // CSD TMP/PERM_WRITE_PROTECT, or the card refused
  BOOLEAN  CardReady;         // identification finished, media published
} A3_SD_HOST;

#endif // MT6771_SD_HOST_DXE_H_
