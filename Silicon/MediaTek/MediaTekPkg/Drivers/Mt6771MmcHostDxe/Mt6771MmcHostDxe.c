/** @file

  OPPO A3 (MT6771) eMMC DXE host driver.

  Installs EFI_MMC_HOST_PROTOCOL so that
  EmbeddedPkg/Universal/MmcDxe/MmcDxe.inf can enumerate the non-removable
  eMMC and publish BlockIo. This driver is PIO-only and assumes LK has already
  configured clocks, regulators and pinmux before UEFI handoff.

  Register names/bit definitions and the low-level PIO model were derived from
  the GPL-2.0-only MediaTek MSDC WIP driver in edk2-mtk, branch origin/next-msdc:

    Silicon/MediaTek/MediaTekPkg/Drivers/MsdcDxe/MsdcDxe.h
    Silicon/MediaTek/MediaTekPkg/Drivers/MsdcDxe/MsdcDxe.c
    Silicon/MediaTek/MediaTekPkg/Drivers/MsdcDxe/MsdcUtils.c

  Copyright (c) 2025, Arseniy Velikanov <me@adomerle.pw> (register definitions
    and low-level MSDC access model; GPL-2.0-only)
  SPDX-License-Identifier: GPL-2.0-only

**/

#include "Mt6771MmcHostDxe.h"

#include <Library/BaseMemoryLib.h>
#include <Library/PrintLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Library/DevicePathLib.h>

//
// 0 = leave LK's MSDC tuning alone (default). 1 = apply the MT6789-derived
// PATCH_BIT quirks that edk2-mtk next-msdc used; only for experiments.
//
#define MMC_USE_MT6789_QUIRKS   0
#define MMC_SCREEN_TRACE        TRUE

//
// Per-command / per-read tracing. Off by default: the block stack issues
// hundreds of reads during partition scan, the ConOut flood is slow at
// TPL_CALLBACK and was the last thing before the board rebooted. Only the GPT
// summary from Mt6771MmcDiagDxe is printed while this is 0.
//
#define MMC_VERBOSE_TRACE       0

//
// eMMC clock gates. Vendor DT: clocks = <&infracfg_ao INFRACFG_AO_MSDC0_SCK_CG>,
// <&infracfg_ao INFRACFG_AO_MSDC0_CG>; vendor clk-mt6771.c maps both to the
// infra1 gate group:
//   GATE_INFRA1(INFRACFG_AO_MSDC0_CG,     ..., 2)
//   GATE_INFRA1(INFRACFG_AO_MSDC0_SCK_CG, ..., 6)
// infra1 set/clr/sta = 0x88 / 0x8C / 0x94 in INFRA_AO (0x10001000).
//
#define MT6771_INFRA_AO_BASE    0x10001000u
#define INFRA1_CG_SET           0x0088u
#define INFRA1_CG_STA           0x0094u
#define INFRA1_MSDC0_BIT        BIT2
#define INFRA1_MSDC0_SCK_BIT    BIT6

//
// eMMC supply: vendor DT vmmc-supply = <&mt_pmic_vemc_ldo_reg> (MT6358 LDO_VEMC,
// 3.3 V). LK powers it before loading boot.img; this firmware has no LDO control
// yet, so the rail is assumed to stay on. TODO: drive LDO_VEMC through the MT6358
// PMIC wrapper if the card stays silent.
//

STATIC UINTN  mMmcTraceCount;

#define MMC_TRACE_LINES  160
STATIC CHAR16  mMmcTraceBuf[MMC_TRACE_LINES][112];
STATIC UINTN   mMmcTraceUsed;
STATIC UINTN   mMmcReplays;

//
// Print to the UEFI console: the RELEASE build routes DEBUG() to the unwired
// UART0, so on-screen tracing is the only way to see what the card init does.
//
STATIC
VOID
MmcTrace (
  IN CONST CHAR16  *Format,
  ...
  )
{
  VA_LIST  Args;
  CHAR16   Buffer[160];

  //
  // Screen output is disabled on purpose: the USB diagnostics need the whole
  // screen, and the MMC trace was pushing them off. Set to TRUE to debug eMMC.
  //
  if ((!MMC_SCREEN_TRACE) || (!MMC_VERBOSE_TRACE)) {
    return;
  }
  if ((gST == NULL) || (gST->ConOut == NULL)) {
    return;
  }
  VA_START (Args, Format);
  UnicodeVSPrint (Buffer, sizeof (Buffer), Format, Args);
  VA_END (Args);

  //
  // Buffer for replay: drivers are dispatched before BDS clears the screen,
  // so printing now would be wiped before anyone can read it.
  //
  if (mMmcTraceUsed < MMC_TRACE_LINES) {
    StrCpyS (mMmcTraceBuf[mMmcTraceUsed], 112, Buffer);
    mMmcTraceUsed++;
  }
  gST->ConOut->OutputString (gST->ConOut, Buffer);
}

#if MMC_VERBOSE_TRACE
STATIC
VOID
MmcTraceDump (
  VOID
  )
{
  UINTN  i;

  if (mMmcReplays >= 1) {
    return;
  }
  mMmcReplays++;

  if ((gST == NULL) || (gST->ConOut == NULL)) {
    return;
  }

  gST->ConOut->OutputString (gST->ConOut, L"\r\n==== A3 MMC trace ====\r\n");
  for (i = 0; i < mMmcTraceUsed; i++) {
    gST->ConOut->OutputString (gST->ConOut, mMmcTraceBuf[i]);
  }
  gST->ConOut->OutputString (gST->ConOut, L"==== end MMC trace ====\r\n");
}
#endif

#if MMC_VERBOSE_TRACE
STATIC
VOID
EFIAPI
MmcTraceReplayEvent (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  gBS->SetTimer (Event, TimerCancel, 0);
  MmcTraceDump ();
}
#endif


STATIC UINTN  mPioReadFails;
STATIC UINTN  mReadTraceCount;
STATIC BOOLEAN mSectorDumped;
STATIC BOOLEAN mTraceQuiet;
STATIC UINTN   mPostReads;
STATIC UINTN   mWriteTraceCount;
STATIC MT6771_MMC_HOST_DATA  mHost;
STATIC EFI_HANDLE             mHostHandle;

STATIC EFI_GUID gMt6771EmmcHostDevicePathGuid = {
  0x4bb9b3e8, 0x5f66, 0x49c9, { 0x9a, 0x51, 0x67, 0xa2, 0x03, 0x8e, 0x5c, 0x21 }
};

STATIC
UINT32
MsdcRead (
  IN UINT32 Offset
  )
{
  return MmioRead32 (mHost.MsdcBase + Offset);
}

STATIC
VOID
MsdcWrite (
  IN UINT32 Offset,
  IN UINT32 Value
  )
{
  MmioWrite32 (mHost.MsdcBase + Offset, Value);
}

#if MMC_USE_MT6789_QUIRKS
STATIC
UINT32
TopRead (
  IN UINT32 Offset
  )
{
  return MmioRead32 (mHost.TopBase + Offset);
}

STATIC
VOID
TopWrite (
  IN UINT32 Offset,
  IN UINT32 Value
  )
{
  MmioWrite32 (mHost.TopBase + Offset, Value);
}
#endif /* MMC_USE_MT6789_QUIRKS */

STATIC
VOID
MsdcSetBits (
  IN UINT32 Offset,
  IN UINT32 Mask
  )
{
  MsdcWrite (Offset, MsdcRead (Offset) | Mask);
}

STATIC
VOID
MsdcClearBits (
  IN UINT32 Offset,
  IN UINT32 Mask
  )
{
  MsdcWrite (Offset, MsdcRead (Offset) & ~Mask);
}

#if MMC_USE_MT6789_QUIRKS
STATIC
VOID
TopSetBits (
  IN UINT32 Offset,
  IN UINT32 Mask
  )
{
  if (mHost.UseTop) {
    TopWrite (Offset, TopRead (Offset) | Mask);
  }
}

STATIC
VOID
TopClearBits (
  IN UINT32 Offset,
  IN UINT32 Mask
  )
{
  if (mHost.UseTop) {
    TopWrite (Offset, TopRead (Offset) & ~Mask);
  }
}
#endif /* MMC_USE_MT6789_QUIRKS */

STATIC
EFI_STATUS
WaitRegisterBitsClear (
  IN UINTN   Base,
  IN UINT32  Offset,
  IN UINT32  Mask,
  IN UINT32  TimeoutUs
  )
{
  UINT32  Value;
  UINT32  Elapsed;

  Value = 0;
  for (Elapsed = 0; Elapsed < TimeoutUs; Elapsed += 10) {
    Value = MmioRead32 (Base + Offset);
    if ((Value & Mask) == 0) {
      return EFI_SUCCESS;
    }
    MicroSecondDelay (10);
  }

  DEBUG ((DEBUG_ERROR, "Mt6771Mmc: timeout clearing 0x%08x at 0x%p+0x%x (0x%08x)\n",
          Mask, (VOID *)Base, Offset, Value));
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
WaitRegisterBitsSet (
  IN UINTN   Base,
  IN UINT32  Offset,
  IN UINT32  Mask,
  IN UINT32  TimeoutUs
  )
{
  UINT32  Value;
  UINT32  Elapsed;

  Value = 0;
  for (Elapsed = 0; Elapsed < TimeoutUs; Elapsed += 10) {
    Value = MmioRead32 (Base + Offset);
    if ((Value & Mask) != 0) {
      return EFI_SUCCESS;
    }
    MicroSecondDelay (10);
  }

  DEBUG ((DEBUG_ERROR, "Mt6771Mmc: timeout waiting 0x%08x at 0x%p+0x%x (0x%08x)\n",
          Mask, (VOID *)Base, Offset, Value));
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
MsdcResetHardware (
  VOID
  )
{
  EFI_STATUS  Status;

  MsdcSetBits (MSDC_CFG, MSDC_CFG_RST);
  Status = WaitRegisterBitsClear (mHost.MsdcBase, MSDC_CFG, MSDC_CFG_RST,
                                  MT6771_BUSY_WAIT_TIMEOUT_US);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  MsdcSetBits (MSDC_FIFOCS, MSDC_FIFOCS_CLR);
  Status = WaitRegisterBitsClear (mHost.MsdcBase, MSDC_FIFOCS, MSDC_FIFOCS_CLR,
                                  MT6771_BUSY_WAIT_TIMEOUT_US);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  MsdcWrite (MSDC_INT, 0xffffffffu);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
MsdcSetBusWidth (
  IN UINT32 Width
  )
{
  UINT32  Value;

  switch (Width) {
    case 1:
      Value = MSDC_BUS_WIDTH_1;
      break;
    case 4:
      Value = MSDC_BUS_WIDTH_4;
      break;
    case 8:
      Value = MSDC_BUS_WIDTH_8;
      break;
    default:
      return EFI_INVALID_PARAMETER;
  }

  Value <<= SDC_CFG_BUS_WIDTH_SHIFT;
  MsdcWrite (
    SDC_CFG,
    (MsdcRead (SDC_CFG) & ~(3u << SDC_CFG_BUS_WIDTH_SHIFT)) |
    (Value & (3u << SDC_CFG_BUS_WIDTH_SHIFT))
    );
  mHost.BusWidth = Width;
  return EFI_SUCCESS;
}

STATIC
VOID
MsdcSetTimeout (
  VOID
  )
{
  UINT32  Cfg;
  UINT32  Timeout;

  //
  // Conservative data timeout: 100 ms worth of card time plus
  // 3 * 2^20 controller clocks, copied from next-msdc:MsdcDxe.c.
  //
  Timeout = 0;
  if (mHost.SclkHz != 0) {
    Timeout = 100000000u / mHost.SclkHz;
    Timeout += 3u << SCLK_CYCLES_SHIFT;
    Timeout = (Timeout + (1u << SCLK_CYCLES_SHIFT) - 1u) >> SCLK_CYCLES_SHIFT;
    if (Timeout > 0) {
      Timeout--;
    }
    if (Timeout > 0xff) {
      Timeout = 0xff;
    }
  }

  Cfg = MsdcRead (SDC_CFG) & ~(0xffu << 24);
  MsdcWrite (SDC_CFG, Cfg | (Timeout << 24));
}

/**
  Adopt the card clock that LK already programmed instead of guessing a source
  frequency. The MediaTek MMC compatible flags say clk_div_bits=12 for MT8183/
  MT6779, so the divider occupies MSDC_CFG bits 8..19 and the mode bits 20..21.
  We only read the register: this is required because Linux mainline warns that
  claiming the wrong source clock overclocks the card and causes I/O errors.
**/
STATIC
EFI_STATUS
MsdcAdoptLkClock (
  OUT UINT32  *SclkHz
  )
{
  UINT32  Cfg;
  UINT32  Mode;
  UINT32  Div;
  UINT32  Source;

  Cfg = MsdcRead (MSDC_CFG);
  Mode = (Cfg >> MSDC_CFG_CKMD_SHIFT) & 0x3u;
  Div  = (Cfg >> MSDC_CFG_CKDIV_SHIFT) & 0xfffu;
  Source = FixedPcdGet32 (PcdMsdcSourceClockHz);

  switch (Mode) {
  case 0: /* divide mode: source / (4 * (div+1)) */
    if (Div == 0xFFFu) return EFI_INVALID_PARAMETER;
    *SclkHz = Source / (4u * (Div + 1u));
    break;
  case 1: /* no divide */
    *SclkHz = Source;
    break;
  case 2: /* DDR, divide by 4/(div+1) */
    if (Div == 0xFFFu) return EFI_INVALID_PARAMETER;
    *SclkHz = Source / (4u * (Div + 1u));
    break;
  default:
    return EFI_UNSUPPORTED;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
MsdcSetClock (
  IN UINT32 RequestedHz
  )
{
  EFI_STATUS  Status;
  UINT32      Cfg;
  UINT32      Div;
  UINT32      Mode;

  //
  // Do NOT call any EDK2 clock protocol. LK is assumed to have selected
  // clk_msdcpll (~400 MHz) and enabled hclk. SourceClockHz is a PCD so a
  // board bring-up can correct it without code changes.
  //
  if ((RequestedHz == 0) || (mHost.SourceClockHz == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  if (RequestedHz >= mHost.SourceClockHz) {
    Mode         = MSDC_MCLK_NO_DIV;
    Div          = 0;
    mHost.SclkHz = mHost.SourceClockHz;
  } else if (RequestedHz >= (mHost.SourceClockHz >> 1)) {
    Mode         = MSDC_MCLK_DIV;
    Div          = 0;
    mHost.SclkHz = mHost.SourceClockHz >> 1;
  } else {
    Mode = MSDC_MCLK_DIV;
    Div  = (mHost.SourceClockHz + ((RequestedHz << 2) - 1u)) / (RequestedHz << 2);
    if (Div == 0) {
      Div = 1;
    }
    mHost.SclkHz = (mHost.SourceClockHz >> 2) / Div;
  }

  Cfg  = MsdcRead (MSDC_CFG);
  Cfg &= ~(3u << MSDC_CFG_CKMD_SHIFT);
  Cfg &= ~(0xfffu << MSDC_CFG_CKDIV_SHIFT);
  Cfg &= ~MSDC_CFG_HS400CKMD;
  Cfg |= (Mode << MSDC_CFG_CKMD_SHIFT) | (Div << MSDC_CFG_CKDIV_SHIFT);

  MsdcClearBits (MSDC_CFG, MSDC_CFG_CCKPD);
  MsdcWrite (MSDC_CFG, Cfg);

  Status = WaitRegisterBitsSet (mHost.MsdcBase, MSDC_CFG, MSDC_CFG_CCKSB,
                                MT6771_BUSY_WAIT_TIMEOUT_US);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Mt6771Mmc: clock not stable: %r\n", Status));
    return Status;
  }

  //
  // Keep the clock pad powered after programming the divider: vendor sd.c
  // (4373-4375) toggles CKPDN and finishes with it CLEARED, i.e. the card
  // clock keeps running. Gating it here would stop the clock that the
  // identification commands still need.
  //
  MsdcClearBits (MSDC_CFG, MSDC_CFG_CCKPD);
  MsdcSetTimeout ();

  DEBUG ((DEBUG_INFO, "Mt6771Mmc: source=%uHz request=%uHz sclk=%uHz mode=%u div=%u\n",
          mHost.SourceClockHz, RequestedHz, mHost.SclkHz, Mode, Div));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
MsdcWaitCommandDone (
  OUT UINT32 *IntStatus
  )
{
  EFI_STATUS  Status;
  UINT32      Value;
  UINT32      Elapsed;

  Value = 0;
  for (Elapsed = 0; Elapsed < MT6771_CMD_WAIT_TIMEOUT_US; Elapsed += 10) {
    Value = MsdcRead (MSDC_INT);
    if ((Value & MSDC_INT_CMDSTS) != 0) {
      *IntStatus = Value;
      MsdcWrite (MSDC_INT, Value & MSDC_INT_CMDSTS);
      if ((Value & MSDC_INT_CMDRDY) != 0) {
        return EFI_SUCCESS;
      }
      //
      // Capture RESP0 even on error. With CMD1/R3 (OCR, no CRC) a
      // CMDCRCERR can be a mis-detected completion, and without a response
      // dump the trace only shows resp0=0, which is indistinguishable from a
      // card that never answered. Reading RESP0 is harmless.
      //
      mHost.Response[0] = MsdcRead (SDC_RESP0);

      if ((Value & (MSDC_INT_CMDTMO | MSDC_INT_ACMDTMO)) != 0) {
        return EFI_TIMEOUT;
      }
      if ((Value & (MSDC_INT_CMDCRCERR | MSDC_INT_ACMDCRCERR)) != 0) {
        return EFI_CRC_ERROR;
      }
      return EFI_DEVICE_ERROR;
    }
    MicroSecondDelay (10);
  }

  *IntStatus = Value;
  Status = EFI_TIMEOUT;
  DEBUG ((DEBUG_ERROR, "Mt6771Mmc: command timeout, MSDC_INT=0x%08x\n", Value));
  return Status;
}

STATIC
EFI_STATUS
MsdcWaitDataDone (
  OUT UINT32 *IntStatus
  )
{
  EFI_STATUS  Status;
  UINT32      Value;
  UINT32      Elapsed;

  Value = 0;
  for (Elapsed = 0; Elapsed < MT6771_DAT_WAIT_TIMEOUT_US; Elapsed += 10) {
    Value = MsdcRead (MSDC_INT);
    if ((Value & MSDC_INT_DATTMO) != 0) {
      *IntStatus = Value;
      MsdcWrite (MSDC_INT, Value & MSDC_INT_DATSTS);
      return EFI_TIMEOUT;
    }
    if ((Value & MSDC_INT_DATCRCERR) != 0) {
      *IntStatus = Value;
      MsdcWrite (MSDC_INT, Value & MSDC_INT_DATSTS);
      return EFI_CRC_ERROR;
    }
    if ((Value & MSDC_INT_XFER_COMPL) != 0) {
      *IntStatus = Value;
      return EFI_SUCCESS;
    }
    MicroSecondDelay (10);
  }

  *IntStatus = Value;
  Status = EFI_TIMEOUT;
  DEBUG ((DEBUG_ERROR, "Mt6771Mmc: data timeout, MSDC_INT=0x%08x\n", Value));
  return Status;
}


STATIC
EFI_STATUS
MsdcPumpTxFifo (
  IN OUT UINT8  **Buffer,
  IN OUT UINTN  *Remaining
  )
{
  UINTN  Space;
  UINTN  Chunk;
  UINT8  *Byte;

  Byte = *Buffer;
  while (*Remaining > 0) {
    Space = (MsdcRead (MSDC_FIFOCS) & MSDC_FIFO_TXBYTES_MASK) >>
            MSDC_FIFO_TXBYTES_SHIFT;
    if (Space >= MT6771_MSDC_FIFO_SIZE) {
      break;
    }
    Space = MT6771_MSDC_FIFO_SIZE - Space;
    Chunk = (*Remaining < Space) ? *Remaining : Space;

    if ((Chunk >= 4) && (((UINTN)Byte & 3u) == 0)) {
      Chunk &= ~3u;
      while (Chunk >= 4) {
        MmioWrite32 (mHost.MsdcBase + MSDC_TXDATA, *(UINT32 *)Byte);
        Byte += 4;
        *Remaining -= 4;
        Chunk -= 4;
      }
    }
    while (Chunk > 0) {
      MmioWrite32 (mHost.MsdcBase + MSDC_TXDATA, *Byte++);
      (*Remaining)--;
      Chunk--;
    }
  }

  *Buffer = Byte;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
MsdcPioRead (
  IN VOID   *Buffer,
  IN UINTN  Length
  )
{
  UINT8   *Byte = Buffer;
  UINTN   Remaining;
  UINT32  Ints;
  UINT32  Elapsed;
  UINT32  Word;
  UINTN   Copy;
  BOOLEAN XferDone;

  if ((Buffer == NULL) || ((Length % MT6771_MSDC_BLOCK_SIZE) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  Remaining = Length;
  XferDone  = FALSE;

  //
  // Unit-independent PIO drain, following mtk-sd.c which only uses
  // MSDC_FIFOCS.RXCNT as a "FIFO non-empty" flag (mtk-sd.c:1306) and never
  // relies on its unit. The old code waited for XFER_COMPL first and then
  // drained the FIFO once; if XFER_COMPL arrived before every byte was in the
  // FIFO the drain stopped early and the read failed, which made MmcDxe issue
  // CMD12 and time out.
  //
  for (Elapsed = 0; Elapsed < MT6771_DAT_WAIT_TIMEOUT_US; Elapsed += 10) {
    Ints = MsdcRead (MSDC_INT);

    if ((Ints & (MSDC_INT_DATTMO | MSDC_INT_DATCRCERR)) != 0) {
      MsdcWrite (MSDC_INT, Ints & MSDC_INT_DATSTS);
      return ((Ints & MSDC_INT_DATCRCERR) != 0) ? EFI_CRC_ERROR : EFI_TIMEOUT;
    }
    if ((Ints & MSDC_INT_XFER_COMPL) != 0) {
      XferDone = TRUE;
    }

    if ((MsdcRead (MSDC_FIFOCS) & MSDC_FIFO_RXBYTES_MASK) != 0) {
      Word = MmioRead32 (mHost.MsdcBase + MSDC_RXDATA);
      Copy = (Remaining >= 4) ? 4 : Remaining;
      Byte[0] = (UINT8)(Word & 0xFF);
      if (Copy > 1) Byte[1] = (UINT8)((Word >> 8) & 0xFF);
      if (Copy > 2) Byte[2] = (UINT8)((Word >> 16) & 0xFF);
      if (Copy > 3) Byte[3] = (UINT8)((Word >> 24) & 0xFF);
      Byte      += Copy;
      Remaining -= Copy;
      if (Remaining == 0) {
        break;
      }
      continue;
    }

    if (XferDone && (Remaining == 0)) {
      break;
    }

    MicroSecondDelay (10);
  }

  if (Remaining != 0) {
    //
    // One-line diagnosis of the data path: INT tells us whether XFER_COMPL
    // or a data error ever arrived, FIFOCS whether the RX FIFO ever filled,
    // and MSDC_CFG whether PIO mode is actually selected.
    //
    if (mPioReadFails < 4) {
      mPioReadFails++;
      MmcTrace (
        L"PIO read short: left=%u len=%u INT=%08x FIFOCS=%08x CFG=%08x\r\n",
        Remaining, Length,
        MsdcRead (MSDC_INT), MsdcRead (MSDC_FIFOCS), MsdcRead (MSDC_CFG)
        );
    }
    //
    // Vendor resets the controller after a data error (sd.c:1442) so the next
    // command is not issued while the data state machine is stuck mid-transfer.
    //
    MsdcResetHardware ();
    return EFI_DEVICE_ERROR;
  }

  MsdcWrite (MSDC_INT, MSDC_INT_XFER_COMPL);
  return EFI_SUCCESS;
}
STATIC
EFI_STATUS
MsdcPioWrite (
  IN VOID   *Buffer,
  IN UINTN  Length
  )
{
  EFI_STATUS  Status;
  UINT8       *Byte;
  UINTN       Remaining;
  UINT32      IntStatus;

  if ((Buffer == NULL) || ((Length % MT6771_MSDC_BLOCK_SIZE) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  Byte      = Buffer;
  Remaining = Length;

  while (TRUE) {
    MsdcPumpTxFifo (&Byte, &Remaining);
    Status = MsdcWaitDataDone (&IntStatus);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "Mt6771Mmc: write data error/timeout %r, left=%u\n",
              Status, Remaining));
    }

    MsdcWrite (MSDC_INT, IntStatus & MSDC_INT_XFER_COMPL);
    MsdcClearBits (MSDC_INTEN, MSDC_INT_DATSTS);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    if (Remaining != 0) {
      DEBUG ((DEBUG_ERROR, "Mt6771Mmc: XFER_COMPL with %u bytes left\n", Remaining));
      return EFI_DEVICE_ERROR;
    }
    return EFI_SUCCESS;
  }
}

STATIC
BOOLEAN
EFIAPI
Mt6771MmcIsCardPresent (
  IN EFI_MMC_HOST_PROTOCOL *This
  )
{
  return TRUE;
}

STATIC
BOOLEAN
EFIAPI
Mt6771MmcIsReadOnly (
  IN EFI_MMC_HOST_PROTOCOL *This
  )
{
  return FALSE;
}

STATIC
EFI_STATUS
EFIAPI
Mt6771MmcBuildDevicePath (
  IN  EFI_MMC_HOST_PROTOCOL    *This,
  OUT EFI_DEVICE_PATH_PROTOCOL **DevicePath
  )
{
  VENDOR_DEVICE_PATH  *Node;

  if (DevicePath == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Node = AllocateZeroPool (sizeof (VENDOR_DEVICE_PATH));
  if (Node == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Node->Header.Type     = HARDWARE_DEVICE_PATH;
  Node->Header.SubType  = HW_VENDOR_DP;
  SetDevicePathNodeLength (&Node->Header, sizeof (VENDOR_DEVICE_PATH));

  //
  // Stable vendor DP GUID. MmcDxe appends this node to an End node.
  //
  CopyMem (&Node->Guid, &gMt6771EmmcHostDevicePathGuid, sizeof (EFI_GUID));

  *DevicePath = (EFI_DEVICE_PATH_PROTOCOL *)Node;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
Mt6771MmcNotifyState (
  IN EFI_MMC_HOST_PROTOCOL *This,
  IN MMC_STATE             State
  )
{
  //
  // Print the buffered trace synchronously once the card reaches the transfer
  // state. No timer is used: periodic ConOut from TPL_CALLBACK previously
  // rebooted the board, and a one-shot timer is still unnecessary because
  // MmcDxe calls this hook right after identification finishes.
  //
  //
  // Do not dump here: the one-shot timer owns the single dump. Dumping from
  // NotifyState consumed the mMmcReplays budget and made the timer return
  // immediately, which is why the trace disappeared in build #143.
  //
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
Mt6771MmcSendCommand (
  IN EFI_MMC_HOST_PROTOCOL *This,
  IN MMC_CMD               Cmd,
  IN UINT32                Argument
  )
{
  EFI_STATUS  Status;
  UINT32      Index;
  UINT32      RawCmd;
  UINT32      ResponseType;
  UINT32      IntStatus;
  UINT32      TraceInt;

  Index = MMC_GET_INDX (Cmd);
  if (Index > 0x3f) {
    return EFI_INVALID_PARAMETER;
  }

  if (Index == 23) {
    mHost.PendingBlocks = Argument;
  }

  mHost.LastCommand = Cmd;
  ZeroMem (mHost.Response, sizeof (mHost.Response));

  RawCmd = Index & 0x3f;

  if ((Cmd & MMC_CMD_NO_CRC_RESPONSE) != 0) {
    //
    // No CRC does NOT mean no response: CMD1/ACMD41 return OCR as R3 and CMD5
    // returns R4. Using response type 0 here makes the controller skip the
    // response entirely, so OCR reads back as 0 and MmcDxe aborts with
    // "Card initialisation failure" right after CMD1.
    //
    switch (Index) {
      case 1:
      case 41:
        ResponseType = 3;   // R3 (OCR)
        break;
      case 5:
        ResponseType = 4;   // R4 (SDIO OCR)
        break;
      default:
        ResponseType = 0;
        break;
    }
  } else if ((Cmd & MMC_CMD_LONG_RESPONSE) != 0) {
    ResponseType = 2;
  } else {
    ResponseType = 1;
  }

  //
  // CMD12 is an R1b stop command on eMMC; mainline mtk-sd uses response type 7.
  // See mtk-sd.c:msdc_cmd_find_resp() and msdc_cmd_prepare_raw_cmd().
  //
  if (Index == 12) {
    ResponseType = 7;
  }
  RawCmd |= ResponseType << SDC_CMD_RSP_TYPE_SHIFT;

  switch (Index) {
    case 8:
      //
      // eMMC CMD8 sends EXTCSD as a 512-byte data block.
      // See MmcIdentification.c:EmmcIdentificationMode().
      //
      RawCmd |= SDC_CMD_SINGLE_BLK | (MT6771_MSDC_BLOCK_SIZE << SDC_CMD_BLK_SIZE_SHIFT);
      MsdcWrite (SDC_BLK_NUM, 1);
      break;
    case 17:
      RawCmd |= SDC_CMD_SINGLE_BLK | (MT6771_MSDC_BLOCK_SIZE << SDC_CMD_BLK_SIZE_SHIFT);
      MsdcWrite (SDC_BLK_NUM, 1);
      break;
    case 18:
      RawCmd |= SDC_CMD_MULTIPLE_BLK | (MT6771_MSDC_BLOCK_SIZE << SDC_CMD_BLK_SIZE_SHIFT);
      //
      // MmcDxe issues CMD23 with the block count just before CMD18/CMD25.
      // Use the controller's AutoCMD23 mode (mtk-sd.c rawcmd bit 29).
      //
      RawCmd |= BIT29;
      if (mHost.PendingBlocks > 0) {
        MsdcWrite (SDC_BLK_NUM, mHost.PendingBlocks);
      }
      break;
    case 24:
      RawCmd |= SDC_CMD_RW | SDC_CMD_SINGLE_BLK |
                (MT6771_MSDC_BLOCK_SIZE << SDC_CMD_BLK_SIZE_SHIFT);
      MsdcWrite (SDC_BLK_NUM, 1);
      break;
    case 25:
      RawCmd |= SDC_CMD_RW | SDC_CMD_MULTIPLE_BLK |
                (MT6771_MSDC_BLOCK_SIZE << SDC_CMD_BLK_SIZE_SHIFT);
      RawCmd |= BIT29;
      if (mHost.PendingBlocks > 0) {
        MsdcWrite (SDC_BLK_NUM, mHost.PendingBlocks);
      }
      break;
    case 12:
      RawCmd |= SDC_CMD_STOP_CMD;
      break;
    default:
      break;
  }

  //
  // Do NOT soft-reset the controller before every command. The vendor
  // (mtk-sd.c) only resets on a previous error or when the FIFO is non-empty;
  // a full MSDC_CFG_RST before CMD1 clears the response-sampling state LK
  // left configured and makes the R3 OCR response appear as a CRC error.
  // Clear stale command status/interrupts instead.
  //
  if ((MsdcRead (MSDC_FIFOCS) & 0x00FF00FFu) != 0) {
    Status = MsdcResetHardware ();
    if (EFI_ERROR (Status)) return Status;
  } else {
    MsdcSetBits (MSDC_FIFOCS, MSDC_FIFOCS_CLR);
    MsdcWrite (MSDC_INT, 0xffffffffu);
  }

  //
  // Enable the command/data interrupt masks like the vendor driver does
  // (sd.c sets cmd_ints_mask before writing SDC_CMD, plus the data mask for
  // data commands). We poll MSDC_INT rather than taking an IRQ, but the mask
  // must still be open for the controller to report completion and errors.
  //
  MsdcSetBits (MSDC_INTEN, MSDC_INT_CMDSTS);
  if ((Index == 8) || (Index == 17) || (Index == 18) ||
      (Index == 24) || (Index == 25)) {
    MsdcSetBits (MSDC_INTEN, MSDC_INT_DATSTS);
  }
  //
  // Wait until the controller can accept a new command, exactly like
  // mtk-sd.c:msdc_cmd_is_ready(): CMDBUSY must be clear for every command,
  // and for R1b or data commands SDCBUSY must be clear as well. Without this
  // a command written while the previous one is still being processed is
  // dropped by the controller and later shows up as a spurious timeout
  // (that is what we saw for CMD16 and CMD12).
  //
  Status = WaitRegisterBitsClear (mHost.MsdcBase, SDC_STS, SDC_STS_CMDBUSY, 20000u);
  if (EFI_ERROR (Status)) {
    MmcTrace (L"MMC: CMD%u CMDBUSY stuck %r\r\n", Index, Status);
    return Status;
  }
  if ((ResponseType == 7) || (Index == 8) || (Index == 17) || (Index == 18) ||
      (Index == 24) || (Index == 25)) {
    Status = WaitRegisterBitsClear (mHost.MsdcBase, SDC_STS, SDC_STS_BUSY, 20000u);
    if (EFI_ERROR (Status)) {
      MmcTrace (L"MMC: CMD%u SDCBUSY stuck %r\r\n", Index, Status);
      return Status;
    }
  }

  MsdcWrite (SDC_ARG, Argument);
  MsdcWrite (SDC_CMD, RawCmd);

  DEBUG ((DEBUG_BLKIO, "Mt6771Mmc: CMD%d arg=0x%08x raw=0x%08x\n",
          Index, Argument, RawCmd));

  Status = MsdcWaitCommandDone (&IntStatus);

  //
  // Capture the response BEFORE tracing. The trace used to print
  // mHost.Response[0] while it was still zeroed, so every line showed
  // resp0=00000000 even for perfectly answered commands.
  //
  if (ResponseType != 0) {
    if (ResponseType == 2) {
      //
      // R2 is 128 bits. EDK2's CSD struct (EmbeddedPkg/Universal/MmcDxe/
      // MmcDxe.h) declares fields in increasing CSD bit order, so Buffer[0]
      // (offset 0..3) must hold CSD[31:0] and Buffer[3] CSD[127:96].
      // Keep Response[0] = SDC_RESP0 accordingly.
      //
      mHost.Response[0] = MsdcRead (SDC_RESP0);
      mHost.Response[1] = MsdcRead (SDC_RESP1);
      mHost.Response[2] = MsdcRead (SDC_RESP2);
      mHost.Response[3] = MsdcRead (SDC_RESP3);
    } else {
      mHost.Response[0] = MsdcRead (SDC_RESP0);
    }
  }

  if (!mTraceQuiet && (mMmcTraceCount < 32)) {
    TraceInt = MsdcRead (MSDC_INT);
    MmcTrace (
      L"MMC CMD%u arg=%08x raw=%04x -> %r INT=%08x r0=%08x r1=%08x r2=%08x r3=%08x\r\n",
      MMC_GET_INDX (Cmd), Argument, RawCmd, Status, TraceInt,
      mHost.Response[0], mHost.Response[1], mHost.Response[2], mHost.Response[3]
      );
    mMmcTraceCount++;
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
Mt6771MmcReceiveResponse (
  IN  EFI_MMC_HOST_PROTOCOL *This,
  IN  MMC_RESPONSE_TYPE     Type,
  OUT UINT32                *Buffer
  )
{
  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // Only R2 (CID/CSD) is 128 bits. Callers of the other types pass a single
  // UINT32 (EDK2 MmcDxe hands in a 4-byte OCR union), so copying all four
  // words overruns their buffer by 12 bytes and corrupts the caller stack.
  //
  if ((Type == MMC_RESPONSE_TYPE_CID) || (Type == MMC_RESPONSE_TYPE_CSD)) {
    CopyMem (Buffer, mHost.Response, sizeof (mHost.Response));
  } else {
    Buffer[0] = mHost.Response[0];
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
Mt6771MmcReadBlockData (
  IN  EFI_MMC_HOST_PROTOCOL *This,
  IN  EFI_LBA               Lba,
  IN  UINTN                 Length,
  OUT UINT32                *Buffer
  )
{
  EFI_STATUS  Status;

  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (!mTraceQuiet && (mReadTraceCount < 8)) {
    mReadTraceCount++;
    MmcTrace (L"MMC: ReadBlockData lba=%u len=%u\r\n", (UINT32)Lba, Length);
  }

  Status = MsdcPioRead (Buffer, Length);

  //
  // Dump the first 16 bytes of the first successful sector read (CMD17) so we
  // can tell real media data from garbage without guessing.
  //
  if (!EFI_ERROR (Status) && !mSectorDumped && (Lba == 0) &&
      (mHost.LastCommand != 0) && (MMC_GET_INDX (mHost.LastCommand) == 17) &&
      (Length >= 16)) {
    UINT8 *B = (UINT8 *)Buffer;
    mSectorDumped = TRUE;
    MmcTrace (
      L"MMC: LBA0 head %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x\r\n",
      B[0], B[1], B[2], B[3], B[4], B[5], B[6], B[7],
      B[8], B[9], B[10], B[11], B[12], B[13], B[14], B[15]
      );
  }

  //
  // EXT_CSD read (CMD8/SEND_EXTCSD): force DEVICE_TYPE (EXT_CSD byte 196) to
  // 0 = backward-compatible only.
  //
  // Why: this host has no HS/DDR pad tuning. EDK2 InitializeEmmcDevice()
  // returns early only when ECSD DEVICE_TYPE is EMMCBACKWARD
  // (MmcIdentification.c:271). Otherwise it writes EXT_CSD BUS_WIDTH=6,
  // which is 8-bit DDR, and asks for SetIos(52000000, 8, ...). Our controller
  // samples SDR, so the card's DDR data fails CRC -- exactly what runner #138
  // showed (commands fine, ReadBlockData -> CRC Error).
  //
  // Declaring no HS/DDR keeps card and controller on 1-bit SDR at the
  // identification clock, which the EXTCSD read itself already proves works.
  //
  if (!EFI_ERROR (Status) &&
      (mHost.LastCommand != 0) &&
      (MMC_GET_INDX (mHost.LastCommand) == 8) &&
      (Length >= 197)) {
    UINT8 *Ecsd = (UINT8 *)Buffer;
    if (Ecsd[196] != 0) {
      UINT8 OrigType = Ecsd[196];
      Ecsd[196] = 0;
      MmcTrace (L"MMC: EXT_CSD DEVICE_TYPE %02x -> 00 (backward only)\r\n", OrigType);
      MmcTrace (
        L"MMC: EXT_CSD SEC_COUNT=%02x%02x%02x%02x C_SIZE=%02x%02x%02x%02x\r\n",
        Ecsd[215], Ecsd[214], Ecsd[213], Ecsd[212],
        Ecsd[73], Ecsd[72], Ecsd[71], Ecsd[70]
        );

      //
      // Select the user data area. EXT_CSD PARTITION_CONFIG (byte 179) bits
      // [2:0] choose which area a normal read/write hits; 0 = user data area,
      // 1/2 = boot partition 1/2, 3 = RPMB. If LK or Android left a boot
      // partition selected, CMD17 returns that area, which on this device is
      // erased (all zeros) even though EXT_CSD still reads fine -- exactly the
      // symptom in the #144 log (SEC_COUNT correct, LBA0 head all zeros).
      //
      MmcTrace (L"MMC: EXT_CSD PARTITION_CONFIG=%02x BUS_WIDTH=%02x HS_TIMING=%02x\r\n",
                Ecsd[179], Ecsd[183], Ecsd[185]);
      if ((Ecsd[179] & 0x07u) != 0) {
        UINT32 SwitchArg;
        SwitchArg = (3u << 24) | (179u << 16) | (0u << 8) | 1u;
        Mt6771MmcSendCommand (This, MMC_CMD6, SwitchArg);
        Ecsd[179] &= (UINT8)~0x07u;
        MmcTrace (L"MMC: user area selected\r\n");
      }
    }
  }

  if (!mTraceQuiet && (mReadTraceCount < 8)) {
    MmcTrace (L"MMC: ReadBlockData -> %r INT=%08x FIFOCS=%08x\r\n",
              Status, MsdcRead (MSDC_INT), MsdcRead (MSDC_FIFOCS));
  }
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
Mt6771MmcWriteBlockData (
  IN  EFI_MMC_HOST_PROTOCOL *This,
  IN  EFI_LBA               Lba,
  IN  UINTN                 Length,
  IN  UINT32                *Buffer
  )
{
  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  return MsdcPioWrite (Buffer, Length);
}

STATIC
EFI_STATUS
EFIAPI
Mt6771MmcSetIos (
  IN EFI_MMC_HOST_PROTOCOL *This,
  IN UINT32                BusClockFreq,
  IN UINT32                BusWidth,
  IN UINT32                TimingMode
  )
{
  EFI_STATUS  Status;

  //
  // MmcDxe calls SetIos(0, 1, EMMCBACKWARD) at the start of identification.
  // BusClockFreq==0 means "identification clock" (<=400 kHz per spec).
  // LK leaves MSDC at its boot (high) clock, which makes CMD0/CMD1 fail with
  // CRC errors while the card is still in idle.
  //
  // Only lower the clock when the clock adopted from LK is faster than the
  // 400 kHz identification limit. If it is already slow enough, leave it.

  if (BusClockFreq == 0) {
    BusClockFreq = 260000u;
  }

  Status = MsdcSetClock (BusClockFreq);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return MsdcSetBusWidth (BusWidth);
}

STATIC
BOOLEAN
EFIAPI
Mt6771MmcIsMultiBlock (
  IN EFI_MMC_HOST_PROTOCOL *This
  )
{
  return TRUE;
}


//
// ---------------------------------------------------------------------------
// Direct BlockIo
//
// EDK2's MmcDxe installs a BlockIo but leaves the media size at zero on this
// controller (observed: blk=512 last=0 present=1 while the same media reads a
// perfect protective MBR). Rather than depend on its internal state machine we
// run the identification sequence ourselves -- the exact command order that the
// MMC trace shows working -- and publish our own EFI_BLOCK_IO_PROTOCOL.
// ---------------------------------------------------------------------------
STATIC EFI_BLOCK_IO_MEDIA  mBlkMedia;
STATIC EFI_BLOCK_IO_PROTOCOL mBlkIo;
STATIC EFI_MMC_HOST_PROTOCOL *mOwnHost;

STATIC
EFI_STATUS
EFIAPI
A3BlkReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                 ExtendedVerification
  )
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
A3BlkReadBlocks (
  IN  EFI_BLOCK_IO_PROTOCOL  *This,
  IN  UINT32                  MediaId,
  IN  EFI_LBA                 Lba,
  IN  UINTN                   BufferSize,
  OUT VOID                   *Buffer
  )
{
  UINT8       *Out = (UINT8 *)Buffer;
  EFI_STATUS   Status;

  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if ((BufferSize % MT6771_MSDC_BLOCK_SIZE) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  //
  // Log the first block requests coming from the disk stack. If the boot hangs
  // during partition scanning this shows the exact request it died on.
  //
  if (mPostReads < 48) {
    MmcTrace (L"MMC: blk read lba=%u size=%u\r\n", (UINT32)Lba, BufferSize);
    mPostReads++;
  }

  while (BufferSize > 0) {
    if (Lba > mBlkMedia.LastBlock) {
      if (mPostReads < 52) {
        MmcTrace (L"MMC: blk read past end lba=%u\r\n", (UINT32)Lba);
        mPostReads++;
      }
      return EFI_INVALID_PARAMETER;
    }
    Status = mOwnHost->SendCommand (mOwnHost, MMC_CMD17, (UINT32)Lba);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    Status = mOwnHost->ReadBlockData (mOwnHost, Lba, MT6771_MSDC_BLOCK_SIZE,
                                      (UINT32 *)Out);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    Out        += MT6771_MSDC_BLOCK_SIZE;
    BufferSize -= MT6771_MSDC_BLOCK_SIZE;
    Lba++;
  }

  return EFI_SUCCESS;
}

//
// Read every block back after writing it and fail with EFI_DEVICE_ERROR on a
// mismatch. XFER_COMPL from the controller only means the data left the FIFO
// and the card answered with a good CRC; it does not prove the card programmed
// the block. The read-back costs one extra CMD17 per block (about 160 us at
// 26 MHz 1-bit) and turns a silent ESP corruption into a visible error, which
// matters because whatever rEFInd writes here is the only copy of its state.
// Set to 0 if the extra reads ever turn out to dominate a workload.
// Numeric on purpose: EDK2 defines TRUE as ((BOOLEAN)(1==1)), which is not a
// valid #if expression.
//
#define A3_VERIFY_WRITES  1

STATIC
EFI_STATUS
EFIAPI
A3BlkWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                  MediaId,
  IN EFI_LBA                 Lba,
  IN UINTN                   BufferSize,
  IN VOID                   *Buffer
  )
{
  UINT8       *In;
  EFI_STATUS   Status;
  UINT64       Blocks;
#if A3_VERIFY_WRITES
  UINT8        Verify[MT6771_MSDC_BLOCK_SIZE];
#endif

  //
  // The media is not removable, so a stale MediaId means the caller cached a
  // handle from a previous enumeration: refuse rather than write to a device
  // the caller no longer owns.
  //
  if (MediaId != mBlkMedia.MediaId) {
    return EFI_MEDIA_CHANGED;
  }
  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if ((BufferSize % MT6771_MSDC_BLOCK_SIZE) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  //
  // Validate the WHOLE range before the first block goes out. A read that hits
  // the end of the media halfway can simply fail, but a write cannot: aborting
  // after three blocks would leave a half-applied filesystem update behind.
  // A zero-length request is legal and does nothing.
  //
  Blocks = (UINT64)(BufferSize / MT6771_MSDC_BLOCK_SIZE);
  if (Blocks == 0) {
    return EFI_SUCCESS;
  }
  if ((Lba > mBlkMedia.LastBlock) ||
      (Blocks > ((UINT64)mBlkMedia.LastBlock - (UINT64)Lba + 1))) {
    if (mWriteTraceCount < 16) {
      mWriteTraceCount++;
      MmcTrace (L"MMC: blk write past end lba=%u blocks=%u\r\n",
                (UINT32)Lba, (UINT32)Blocks);
    }
    return EFI_INVALID_PARAMETER;
  }

  //
  // Log the first write requests, mirroring the read trace: enough to see what
  // rEFInd/GRUB asked for, not enough to flood ConOut.
  //
  if (mWriteTraceCount < 16) {
    mWriteTraceCount++;
    MmcTrace (L"MMC: blk write lba=%u size=%u\r\n", (UINT32)Lba, BufferSize);
  }

  In = (UINT8 *)Buffer;
  while (BufferSize > 0) {
    //
    // CMD24 (WRITE_BLOCK) and the 512-byte data block are single-block
    // transfers; SendCommand programs SDC_CMD with SDC_CMD_RW + SINGLE_BLK,
    // so the controller starts the data phase and WriteBlockData can push the
    // payload into the TX FIFO.
    //
    Status = mOwnHost->SendCommand (mOwnHost, MMC_CMD24, (UINT32)Lba);
    if (EFI_ERROR (Status)) {
      MmcTrace (L"MMC: CMD24 lba=%u failed %r\r\n", (UINT32)Lba, Status);
      return Status;
    }

    Status = mOwnHost->WriteBlockData (mOwnHost, Lba, MT6771_MSDC_BLOCK_SIZE,
                                       (UINT32 *)In);
    if (EFI_ERROR (Status)) {
      MmcTrace (L"MMC: write data lba=%u failed %r\r\n", (UINT32)Lba, Status);
      //
      // A failed data phase can leave the controller's data state machine
      // mid-transfer with an empty FIFO, in which case the next SendCommand's
      // "FIFO not empty" check would not reset it either and the following
      // command would just time out. MsdcPioRead resets for exactly this
      // reason after a short read; do the same here.
      //
      MsdcResetHardware ();
      return Status;
    }

#if A3_VERIFY_WRITES
    //
    // The CMD17 below is issued through SendCommand, which waits for SDCBUSY
    // (DAT0) to drop. That is the card's programming window, so a successful
    // read-back also proves the block was actually programmed, not just
    // accepted.
    //
    Status = mOwnHost->SendCommand (mOwnHost, MMC_CMD17, (UINT32)Lba);
    if (!EFI_ERROR (Status)) {
      Status = mOwnHost->ReadBlockData (mOwnHost, Lba, MT6771_MSDC_BLOCK_SIZE,
                                        (UINT32 *)Verify);
    }
    if (EFI_ERROR (Status)) {
      MmcTrace (L"MMC: write verify read lba=%u failed %r\r\n",
                (UINT32)Lba, Status);
      return Status;
    }
    if (CompareMem (Verify, In, MT6771_MSDC_BLOCK_SIZE) != 0) {
      MmcTrace (L"MMC: write verify MISMATCH lba=%u\r\n", (UINT32)Lba);
      return EFI_DEVICE_ERROR;
    }
#endif

    In         += MT6771_MSDC_BLOCK_SIZE;
    BufferSize -= MT6771_MSDC_BLOCK_SIZE;
    Lba++;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
A3BlkFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  )
{
  //
  // Every write in this driver is already synchronous, so there is nothing
  // left to flush here: A3BlkWriteBlocks() waits for XFER_COMPL inside
  // MsdcPioWrite(), and then issues a CMD17 for its read-back, whose
  // SendCommand waits for SDCBUSY (DAT0) to drop - i.e. the card's programming
  // window - before returning. By the time a caller reaches FlushBlocks the
  // data is on the eMMC and no write is in flight.
  //
  // This would need real work only if A3_VERIFY_WRITES were turned off and an
  // asynchronous/multi-block write path were added later; in that case poll
  // CMD13 (SEND_STATUS, argument RCA << 16) until READY_FOR_DATA is set.
  //
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
Mt6771MmcInitCardAndInstallBlockIo (
  IN EFI_MMC_HOST_PROTOCOL  *Host
  )
{
  EFI_STATUS  Status;
  UINT32      Ocr;
  UINT32      Rca;
  UINT32      Retry;
  UINT8      *Ecsd;
  UINT32      SectorCount;
  EFI_HANDLE  Handle;

  mOwnHost = Host;

  Status = Host->SendCommand (Host, MMC_CMD0, 0);
  if (EFI_ERROR (Status)) {
    MmcTrace (L"MMC: CMD0 failed %r\r\n", Status);
    return Status;
  }

  Retry = 200;
  do {
    Status = Host->SendCommand (Host, MMC_CMD1, 0x40FF8080u);
    if (EFI_ERROR (Status)) {
      MmcTrace (L"MMC: CMD1 failed %r\r\n", Status);
      return Status;
    }
    Host->ReceiveResponse (Host, MMC_RESPONSE_TYPE_OCR, &Ocr);
    if ((Ocr & BIT31) != 0) {
      break;
    }
    MicroSecondDelay (1000);
  } while (--Retry != 0);

  if ((Ocr & BIT31) == 0) {
    MmcTrace (L"MMC: card never powered up, Ocr=%08x\r\n", Ocr);
    return EFI_TIMEOUT;
  }

  Status = Host->SendCommand (Host, MMC_CMD2, 0);
  if (EFI_ERROR (Status)) {
    MmcTrace (L"MMC: CMD2 failed %r\r\n", Status);
    return Status;
  }

  Rca    = 0x0001u;
  Status = Host->SendCommand (Host, MMC_CMD3, Rca << 16);
  if (EFI_ERROR (Status)) {
    MmcTrace (L"MMC: CMD3 failed %r\r\n", Status);
    return Status;
  }

  Status = Host->SendCommand (Host, MMC_CMD9, Rca << 16);
  if (EFI_ERROR (Status)) {
    MmcTrace (L"MMC: CMD9 failed %r\r\n", Status);
    return Status;
  }

  Status = Host->SendCommand (Host, MMC_CMD7, Rca << 16);
  if (EFI_ERROR (Status)) {
    MmcTrace (L"MMC: CMD7 failed %r\r\n", Status);
    return Status;
  }

  // 1-bit bus width, then read EXT_CSD for the sector count.
  Host->SendCommand (Host, MMC_CMD6, (3u << 24) | (183u << 16) | (0u << 8) | 1u);

  Ecsd = AllocatePool (MT6771_MSDC_BLOCK_SIZE);
  if (Ecsd == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  ZeroMem (Ecsd, MT6771_MSDC_BLOCK_SIZE);

  Status = Host->SendCommand (Host, MMC_CMD8, 0);
  if (!EFI_ERROR (Status)) {
    Status = Host->ReadBlockData (Host, 0, MT6771_MSDC_BLOCK_SIZE, (UINT32 *)Ecsd);
  }
  if (EFI_ERROR (Status)) {
    MmcTrace (L"MMC: EXT_CSD read failed %r\r\n", Status);
    FreePool (Ecsd);
    return Status;
  }

  SectorCount = *(UINT32 *)(Ecsd + 212);
  MmcTrace (L"MMC: own BlockIo: SEC_COUNT=%u (%u MB)\r\n",
            SectorCount, SectorCount / 2048u);
  FreePool (Ecsd);

  if (SectorCount < 2) {
    MmcTrace (L"MMC: SEC_COUNT too small, not publishing BlockIo\r\n");
    return EFI_DEVICE_ERROR;
  }

  Status = Host->SendCommand (Host, MMC_CMD16, MT6771_MSDC_BLOCK_SIZE);
  if (EFI_ERROR (Status)) {
    MmcTrace (L"MMC: CMD16 failed %r\r\n", Status);
    return Status;
  }

  //
  // Identification is done, so raise the card clock. It ran at 260 kHz, which
  // makes PartitionDxe/FAT probing crawl (about 32 KB/s) and the Shell appear
  // to hang. 26 MHz is the legacy eMMC limit and LK itself read boot.img at
  // about 50 MHz on this board, so 1-bit SDR at 26 MHz is safe.
  //
  MsdcSetClock (26000000u);
  MmcTrace (L"MMC: data clock set to %uHz\r\n", mHost.SclkHz);

  ZeroMem (&mBlkMedia, sizeof (mBlkMedia));
  mBlkMedia.MediaId          = 1;
  mBlkMedia.MediaPresent     = TRUE;
  mBlkMedia.BlockSize        = MT6771_MSDC_BLOCK_SIZE;
  mBlkMedia.LastBlock        = (EFI_LBA)SectorCount - 1;
  mBlkMedia.IoAlign          = 0;
  mBlkMedia.LogicalBlocksPerPhysicalBlock = 1;
  //
  // The media really is writable now: A3BlkWriteBlocks() drives CMD24 through
  // the MSDC PIO write path and verifies each block by reading it back.
  // ReadOnly must stay FALSE so consumers that legitimately write - rEFInd
  // creates EFI/BOOT/vars/ at startup - are not told to skip the attempt.
  // (The variable store still lives in the FV; nothing here depends on it.)
  //
  mBlkMedia.ReadOnly         = FALSE;

  mBlkIo.Revision    = EFI_BLOCK_IO_PROTOCOL_REVISION;
  mBlkIo.Media       = &mBlkMedia;
  mBlkIo.Reset       = A3BlkReset;
  mBlkIo.ReadBlocks  = A3BlkReadBlocks;
  mBlkIo.WriteBlocks = A3BlkWriteBlocks;
  mBlkIo.FlushBlocks = A3BlkFlushBlocks;

  {
    VENDOR_DEVICE_PATH        VenHw;
    EFI_DEVICE_PATH_PROTOCOL  *Dp;

    ZeroMem (&VenHw, sizeof (VenHw));
    VenHw.Header.Type    = HARDWARE_DEVICE_PATH;
    VenHw.Header.SubType = HW_VENDOR_DP;
    VenHw.Header.Length[0] = (UINT8)(sizeof (VENDOR_DEVICE_PATH) & 0xFF);
    VenHw.Header.Length[1] = (UINT8)(sizeof (VENDOR_DEVICE_PATH) >> 8);
    CopyMem (&VenHw.Guid, &gMt6771EmmcHostDevicePathGuid, sizeof (EFI_GUID));

    Dp = AppendDevicePathNode (NULL, (EFI_DEVICE_PATH_PROTOCOL *)&VenHw);
    if (Dp == NULL) {
      MmcTrace (L"MMC: device path alloc failed\r\n");
      return EFI_OUT_OF_RESOURCES;
    }

    Handle = NULL;
    Status = gBS->InstallMultipleProtocolInterfaces (
                    &Handle,
                    &gEfiBlockIoProtocolGuid,
                    &mBlkIo,
                    &gEfiDevicePathProtocolGuid,
                    Dp,
                    NULL
                    );
  }
  if (EFI_ERROR (Status)) {
    MmcTrace (L"MMC: BlockIo install failed %r\r\n", Status);
    return Status;
  }

  MmcTrace (L"MMC: BlockIo installed, last=%u\r\n", (UINT32)mBlkMedia.LastBlock);

  //
  // Stop per-command tracing now: the block stack will issue hundreds of CMD17
  // reads and would scroll the useful lines away.
  //
  mTraceQuiet = TRUE;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
Mt6771MmcHostInit (
  VOID
  )
{
  EFI_STATUS  Status;

  MmcTrace (
    L"MSDC regs before: CFG=%08x SDC_CFG=%08x PS=%08x INTEN=%08x\r\n",
    MmioRead32 (FixedPcdGet32 (PcdMsdcMmioRegBase) + MSDC_CFG),
    MmioRead32 (FixedPcdGet32 (PcdMsdcMmioRegBase) + SDC_CFG),
    MmioRead32 (FixedPcdGet32 (PcdMsdcMmioRegBase) + MSDC_PS),
    MmioRead32 (FixedPcdGet32 (PcdMsdcMmioRegBase) + MSDC_INTEN)
    );

  mHost.MsdcBase      = FixedPcdGet32 (PcdMsdcMmioRegBase);
  mHost.TopBase       = FixedPcdGet32 (PcdMsdcTopMmioRegBase);
  mHost.UseTop        = FixedPcdGetBool (PcdMsdcUseTop);
  //
  // Open the eMMC clock gates first: LK may have left them closed, and a
  // controller without clocks never answers a command.
  //
  MmioWrite32 (
    MT6771_INFRA_AO_BASE + INFRA1_CG_SET,
    (UINT32)(INFRA1_MSDC0_BIT | INFRA1_MSDC0_SCK_BIT)
    );
  MicroSecondDelay (1000);

  MmcTrace (
    L"INFRA1 CG sta=%08x (msdc0 b2, sck b6)\r\n",
    MmioRead32 (MT6771_INFRA_AO_BASE + INFRA1_CG_STA)
    );

  mHost.SourceClockHz = FixedPcdGet32 (PcdMsdcSourceClockHz);
  mHost.BusWidth      = 1;

  //
  // Leave clock/pin/regulator setup to LK. We only select PIO and reset the
  // controller. Clock is set later by MmcDxe through SetIos().
  //
  MsdcSetBits (MSDC_CFG, MSDC_CFG_MODE);
  MsdcSetBits (MSDC_CFG, MSDC_CFG_PIO);

  //
  // Both the MT6771 vendor driver (drivers/mmc/host/mediatek/ComboA/sd.c:
  // msdc_init_hw) and Linux mtk-sd.c configure SDC_CFG.SDIO=1 and
  // SDC_CFG.SDIOIDE=0 unconditionally unless MMC_CAP2_NO_SDIO is set. The
  // comment there says SDIO mode must be enabled for CMD5; LK also sets it
  // during its MSDC init. This platform does not advertise NO_SDIO, so mirror
  // that configuration before any command is sent.
  //
  MsdcSetBits (SDC_CFG, SDC_CFG_SDIO);
  MsdcClearBits (SDC_CFG, SDC_CFG_SDIOIDE);

  Status = MsdcResetHardware ();
  if (EFI_ERROR (Status)) {
    return Status;
  }

  MsdcWrite (MSDC_INTEN, 0);

  //
  // The PATCH_* values below were taken from the MT6789 WIP driver and are NOT
  // MT6771 tuning. Writing them may disturb a controller that LK already
  // configured, so they are opt-in. Default: keep whatever LK programmed.
  //
#if MMC_USE_MT6789_QUIRKS
  MsdcWrite (MSDC_IOCON, 0);
  MsdcWrite (MSDC_PATCH_BIT0, 0x403c0046u);
  MsdcWrite (MSDC_PATCH_BIT1, 0xffff4089u);
  MsdcSetBits (MSDC_PATCH_BIT0, BIT10);
  MsdcSetBits (EMMC50_CFG0, EMMC50_CFG0_CRCSTSSEL);
  MsdcSetBits (MSDC_PATCH_BIT1, BIT8 | BIT9);
  MsdcClearBits (SDC_FIFO_CFG, SDC_FIFO_CFG_WRVALIDSEL);
  MsdcClearBits (SDC_FIFO_CFG, SDC_FIFO_CFG_RDVALIDSEL);
  MsdcClearBits (MSDC_PATCH_BIT1, MSDC_PB1_BUSYCHECKSEL);

  if (mHost.UseTop) {
    TopWrite (TOP_CTRL, 0);
    TopWrite (TOP_CMD, 0);
    TopSetBits (TOP_CTRL, SDC_RX_ENH_EN);
    TopSetBits (TOP_CTRL, PAD_DAT_RD_RXDLY_SEL);
    TopClearBits (TOP_CTRL, DATA_K_VALUE_SEL);
    TopSetBits (TOP_CMD, PAD_CMD_RD_RXDLY_SEL);
  } else {
    MsdcSetBits (SDC_ADV_CFG0, SDC_RX_ENHANCE_EN);
  }

  MsdcSetBits (MSDC_PATCH_BIT2, BIT2 | BIT3);
  MsdcClearBits (MSDC_PATCH_BIT2, MSDC_PB2_CFGRESP);
  MsdcSetBits (MSDC_PATCH_BIT2, MSDC_PB2_CFGCRCSTS);
#endif /* MMC_USE_MT6789_QUIRKS */

  //
  // EDK2 MmcDxe does NOT lower the card clock before CMD0/CMD1:
  // MmcIdentification.c calls Host->SetIos(0,1,EMMCBACKWARD) only inside
  // EmmcIdentificationMode(), i.e. AFTER CMD1 has already succeeded. So the
  // identification commands run at whatever clock this init leaves behind.
  //
  // LK leaves MSDC at its boot clock (observed MSDC_CFG CKDIV=1 => 50 MHz with
  // a 400 MHz msdcpll). The eMMC spec requires <=400 kHz for identification;
  // at 50 MHz CMD1 returns a garbage OCR (observed resp0=0x900, no PowerUp
  // bit) and the controller reports RSPCRCERR.
  //
  // Report what LK had configured, then program the 400 kHz identification
  // clock. MsdcSetClock only touches MSDC_CFG CKDIV/CKMOD and leaves LK top
  // pad tuning alone.
  //
  {
    UINT32 LkSclk = 0;
    if (!EFI_ERROR (MsdcAdoptLkClock (&LkSclk))) {
      MmcTrace (L"MSDC: LK left card clock at %uHz\r\n", LkSclk);
    }
  }

  Status = MsdcSetClock (260000u);
  if (EFI_ERROR (Status)) {
    MmcTrace (L"MSDC: identification clock failed %r\r\n", Status);
    return Status;
  }
  MmcTrace (L"MSDC: identification clock set to %uHz\r\n", mHost.SclkHz);
  MsdcSetTimeout ();

  MmcTrace (
    L"MSDC regs after : CFG=%08x SDC_CFG=%08x PS=%08x INTEN=%08x\r\n",
    MmioRead32 (mHost.MsdcBase + MSDC_CFG),
    MmioRead32 (mHost.MsdcBase + SDC_CFG),
    MmioRead32 (mHost.MsdcBase + MSDC_PS),
    MmioRead32 (mHost.MsdcBase + MSDC_INTEN)
    );

  return MsdcSetBusWidth (1);
}

EFI_STATUS
EFIAPI
Mt6771MmcHostDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_MMC_HOST_PROTOCOL  *Host;
  EFI_STATUS              Status;
  EFI_MMC_HOST_PROTOCOL   Template = {
    MMC_HOST_PROTOCOL_REVISION,
    Mt6771MmcIsCardPresent,
    Mt6771MmcIsReadOnly,
    Mt6771MmcBuildDevicePath,
    Mt6771MmcNotifyState,
    Mt6771MmcSendCommand,
    Mt6771MmcReceiveResponse,
    Mt6771MmcReadBlockData,
    Mt6771MmcWriteBlockData,
    Mt6771MmcSetIos,
    Mt6771MmcIsMultiBlock
  };

  Status = Mt6771MmcHostInit ();
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Mt6771Mmc: init failed: %r\n", Status));
    return Status;
  }

  Host = AllocateCopyPool (sizeof (EFI_MMC_HOST_PROTOCOL), &Template);
  if (Host == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Host->IsCardPresent  = Mt6771MmcIsCardPresent;
  Host->IsReadOnly     = Mt6771MmcIsReadOnly;
  Host->BuildDevicePath = Mt6771MmcBuildDevicePath;
  Host->NotifyState     = Mt6771MmcNotifyState;
  Host->SendCommand     = Mt6771MmcSendCommand;
  Host->ReceiveResponse = Mt6771MmcReceiveResponse;
  Host->ReadBlockData   = Mt6771MmcReadBlockData;
  Host->WriteBlockData  = Mt6771MmcWriteBlockData;
  Host->SetIos          = Mt6771MmcSetIos;
  Host->IsMultiBlock    = Mt6771MmcIsMultiBlock;
#if MMC_VERBOSE_TRACE
  {
    EFI_EVENT  TraceEvent = NULL;
    if (!EFI_ERROR (gBS->CreateEvent (
                      EVT_TIMER | EVT_NOTIFY_SIGNAL,
                      TPL_CALLBACK,
                      MmcTraceReplayEvent,
                      NULL,
                      &TraceEvent
                      )))
    {
      gBS->SetTimer (TraceEvent, TimerRelative, 50000000u);
    }
  }

#endif

  mHostHandle = NULL;
  Status = gBS->InstallProtocolInterface (
                  &mHostHandle,
                  &gEmbeddedMmcHostProtocolGuid,
                  EFI_NATIVE_INTERFACE,
                  Host
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Mt6771Mmc: install MmcHost failed: %r\n", Status));
    FreePool (Host);
    return Status;
  }

  //
  // Publish our own BlockIo as well. EDK2 MmcDxe leaves the media size at 0
  // on this controller even though the same media reads a perfect protective
  // MBR, so we size the device ourselves from EXT_CSD and expose it directly.
  //
  Mt6771MmcInitCardAndInstallBlockIo (Host);

  DEBUG ((DEBUG_INFO, "Mt6771Mmc: installed at 0x%x (top 0x%x), source=%uHz\n",
          mHost.MsdcBase, mHost.TopBase, mHost.SourceClockHz));
  return EFI_SUCCESS;
}
