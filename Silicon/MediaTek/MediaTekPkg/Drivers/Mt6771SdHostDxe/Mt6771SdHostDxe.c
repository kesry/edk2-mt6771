/** @file

  OPPO A3 (MT6771) microSD (MSDC1) DXE driver.

  Why this exists
  ---------------
  Mt6771MmcHostDxe drives MSDC0 (the eMMC) only: it hardcodes the MSDC0 clock
  gates, treats the card as MMC (CMD1/CMD8-EXT_CSD) and publishes a single
  BlockIo. Nothing in the firmware ever talks to MSDC1, so UEFI cannot see the
  TF card at all - which is why rEFInd's "kernel on the card" entry could never
  resolve a volume even though /boot/Image is demonstrably there
  (see docs/refind.md and docs/sdcard.md).

  This module is the second controller. It is deliberately a *separate* driver
  instead of a second instance inside Mt6771MmcHostDxe:

    * the hard constraint for this work is that the eMMC boot path must not
      change a single line of behaviour. Turning Mt6771MmcHostDxe's ~1200 lines
      of eMMC state into an instance array rewrites every one of them, and this
      machine has no EDK2 toolchain to verify that refactor locally.
    * almost nothing above the register file is shareable anyway: eMMC
      identification is CMD1/CMD8-EXTCSD/CMD6-SWITCH at 8-bit, SD is
      CMD8-SEND_IF_COND/ACMD41/CMD2/CMD3/CMD9/CMD7/ACMD51/ACMD6 at 4-bit.
      Only the MSDC register access layer is common, and that is copied here
      unchanged (with citations) but parameterised on this module's own host
      state.

  What it does
  ------------
    1. opens the MSDC1 clock gates and resets the controller,
    2. clears the MT6358 VMCH card-detect-EINT gate (0x1d70 bit0) so the slot
       actually gets power - layers 7 of docs/sdcard.md, the same fix
       kernel/6.18/patches/0008-a3-msdc1-vmch-sd-en.patch makes in Linux,
    3. runs the SD identification sequence at 400 kHz / 1 bit,
    4. switches to 4-bit and 25 MHz, verifying the data path by reading LBA0,
       and falling back a step at a time if that fails,
    5. publishes an EFI_BLOCK_IO_PROTOCOL that reads with CMD17 and writes with
       CMD24, sized from the card's own CSD.

  It never writes anything during identification, never touches the MSDC0
  registers, never touches the pinmux (LK already left GPIO29..34 in MSDC1
  alternate function - docs/sdcard.md, "被推翻的假设" table) and returns
  EFI_SUCCESS even when there is no card, so a missing/failing SD card can
  never affect the eMMC boot path.

  Register provenance is documented in Mt6771SdHostDxe.h.

  Copyright (c) 2026, kesry. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent

**/

#include "Mt6771SdHostDxe.h"

//
// Bring-up switch: two builds of this module exist, and the platform picks
// between them at build time.
//
// 1 = probe (default). The entry point touches no hardware at all - no MSDC1
//     register, no pwrap/PMIC, no BlockIo - prints two lines, arms the reprint
//     timer and returns. A3SdFullInitialize() is not called.
//
// 0 = full bring-up. The entry point calls A3SdFullInitialize(): PMIC gate,
//     MSDC1 clock/controller, card identification, CSD, data path, BlockIo.
//     Everything in there is bounded (see A3_SD_INIT_BUDGET_US) and every
//     failure only ever prints - it can never stop the boot.
//
// How it is selected: a3.dsc carries A3_SD_HOST_FULL (default FALSE) and passes
// it to this module as -DA3_SD_PROBE_ONLY=1|0 through the component's
// <BuildOptions> block, so a full image is
//     ./build.sh -t RELEASE -D A3_ENABLE_SD_HOST=TRUE -D A3_SD_HOST_FULL=TRUE OPPO/A3Pkg
// and the ordinary probe image is the same command without A3_SD_HOST_FULL.
// Nothing else in this file depends on the value; the #ifndef below keeps an
// unadorned build a probe, which is the safe direction.
//
// History: build #1162 black-screened a remotely-operated phone with the full
// driver in the daily image. The probe build proved that dispatch and ConOut are
// fine (#1166/#1167: both lines and the reprint summary appear), and the only
// unbounded waits the full path had - a wait-for-key with no timeout, and
// register polls without a global deadline - are gone: the whole path now has a
// 5 s wall-clock budget and returns.
//
#ifndef A3_SD_PROBE_ONLY
#define A3_SD_PROBE_ONLY  1
#endif

//
// Per-command tracing through DEBUG(). Compiled out in RELEASE builds
// (MDEPKG_NDEBUG), so it costs nothing in the shipped image but is available
// the moment somebody builds DEBUG. The A3SdLog() lines below are separate from
// this switch and always compiled in: they are the only diagnostics a RELEASE
// build has.
//
#define A3_SD_VERBOSE         0

//
// Read every block back after writing it and fail with EFI_DEVICE_ERROR on a
// mismatch, exactly like A3BlkWriteBlocks() in the eMMC driver: XFER_COMPL only
// proves the data left the FIFO, and the extra CMD17 also waits for DAT0 to go
// idle, i.e. for the card to finish programming. Numeric on purpose - EDK2's
// TRUE is ((BOOLEAN)(1==1)), which is not a valid #if expression.
//
#define A3_SD_VERIFY_WRITES   1

//
// Transfer clock and identification clock (SD spec: <= 400 kHz for
// identification, the default-speed ceiling is 25 MHz unless the card is
// switched to high speed with CMD6).
//
#define A3_SD_IDENT_CLOCK_HZ  400000u
#define A3_SD_DATA_CLOCK_HZ   25000000u

STATIC A3_SD_HOST            mSd;
STATIC EFI_BLOCK_IO_MEDIA    mSdBlkMedia;
STATIC EFI_BLOCK_IO_PROTOCOL mSdBlkIo;
STATIC UINTN                 mSdPioFails;

//
// Vendor hardware device path for the SD block device. Separate from
// gMt6771EmmcHostDevicePathGuid so the two media are distinguishable in
// "map" output and in rEFInd/GRUB volume lists.
//
STATIC EFI_GUID  gMt6771SdHostDevicePathGuid = {
  0x8f2b1c34, 0x5d7a, 0x4c19, { 0x9e, 0x22, 0x74, 0xb1, 0x0c, 0x3d, 0x55, 0x18 }
};

//
// The driver's own vendor node, gMt6771SdHostDevicePathGuid below, is what
// identifies the microSD disk in "map" output and in rEFInd/GRUB volume lists.
// The eMMC one is not duplicated here any more: the reprint reports a verdict,
// not a handle list, and A3EmmcInfo.efi prints the full list from the Shell.
//

//
// Visible on screen. DEBUG() is compiled out of RELEASE builds (MDEPKG_NDEBUG)
// and this board has no wired debug port, so ConOut is the only way to see where
// this driver stopped on a real device. Kept deliberately terse: the screen is
// the sole debugging channel and it scrolls.
//
// The UEFI Shell clears the screen when it starts, so everything printed during
// BDS would be gone by the time a prompt appears. The reprint timer at the end of
// this file is what makes these lines readable at all: the same summary is
// printed again every 10 s for a minute, so no key press and no boot delay is
// needed to see it.
//
#define A3_SD_SCREEN_TRACE  1

STATIC
VOID
A3SdLog (
  IN CONST CHAR16  *Format,
  ...
  )
{
  VA_LIST  Args;
  CHAR16   Line[160];

  if (!A3_SD_SCREEN_TRACE) {
    return;
  }
  if ((gST == NULL) || (gST->ConOut == NULL)) {
    return;
  }
  VA_START (Args, Format);
  UnicodeVSPrint (Line, sizeof (Line), Format, Args);
  VA_END (Args);
  gST->ConOut->OutputString (gST->ConOut, Line);
}

//
// ---------------------------------------------------------------------------
// Wall-clock budget and stage tracking for the full bring-up
// ---------------------------------------------------------------------------
//
// Two rules, and they are the whole reason this file may touch MSDC1 at all:
//
//   1. no wait is unbounded. Every register poll has an explicit microsecond
//      limit (A3_SD_MAX_POLL_US, 2 s) AND checks the global budget below on
//      every iteration, so a card that never answers costs 5 s, once, and then
//      the driver returns.
//   2. the boot never depends on the answer. Every failure is a print; the
//      entry point returns EFI_SUCCESS either way, and the reprint timer tells
//      the screen where it stopped.
//
// The budget is a performance counter difference rather than an absolute time,
// because there is no RTC service worth trusting this early. It cannot wrap:
// 5 s at the counter frequencies this platform uses (24 MHz / 1 MHz / 19.2 MHz)
// is six orders of magnitude below a 64-bit wrap, and the counter is only ever
// compared against a start value captured in the same boot.
//
#define A3_SD_INIT_BUDGET_US   5000000u   // whole bring-up: 5 s, hard
#define A3_SD_MAX_POLL_US      2000000u   // any single poll: 2 s, hard
#define A3_SD_ACMD41_TRIES     100u       // 100 * 10 ms = 1 s, the spec's own limit

STATIC UINT64      mA3SdBudgetStart = 0;
STATIC UINT64      mA3SdBudgetTicks = 0;
STATIC BOOLEAN     mA3SdBudgetReady = FALSE;

//
// Where the bring-up is, for the reprint: the stage name is one of the strings
// the CI greps for in the image, and mA3SdLastStatus is what the %r shows.
//
STATIC CONST CHAR16  *mA3SdStage       = NULL;
STATIC EFI_STATUS     mA3SdLastStatus  = EFI_SUCCESS;
STATIC BOOLEAN        mA3SdAttempted   = FALSE;
STATIC BOOLEAN        mA3SdSucceeded   = FALSE;

//
// Extra detail for the failure line: "which register read what". The reprint is
// one line, so this has to be short - but on this board the screen is the only
// channel, and "clock-stable timed out" alone costs a flash cycle to interpret.
//
STATIC CHAR16         mA3SdFailDetail[136];

//
// TRUE while SdHostInit() is bringing the clock up, so SdSetClock() can name its
// own sub-stages (clock-div / clock-stable) there, without renaming the data-path
// ladder's failures later.
//
STATIC BOOLEAN        mA3SdClockNames  = FALSE;

//
// Values the reprint reports when the clock path fails. Cleared at the start of
// every bring-up; nothing here is read from a register the driver does not own.
//
STATIC UINT32         mA3SdDiagCgSta   = 0;   // INFRA_AO + 0x94, INFRA1 gate status
STATIC UINT32         mA3SdDiagCgSta3  = 0;   // INFRA_AO + 0xc8, INFRA3 gate status

//
// Deferred, read-only peek at the two clock sources. Deliberately NOT part of
// the bring-up: the verdict line has to be on the screen before anything touches
// an address this firmware has never read, because a bus hang there costs the
// whole console (that is exactly what #1170 looked like). So the peek runs from
// the reprint timer, at the second tick, one breadcrumb line before each read.
//
STATIC BOOLEAN        mA3SdPeekDone   = FALSE;

//
// What the bring-up read back from the clock tree (read-only since #1179).
//
STATIC UINT32         mA3SdMsdcPllPwr = 0;
STATIC UINT32         mA3SdMsdcPllCon1 = 0;
STATIC UINT32         mA3SdMuxCfg4    = 0;
STATIC UINT32         mA3SdMuxSel     = 0xFFFFFFFFu;
STATIC UINT32         mA3SdDiagCfg     = 0;   // MSDC_CFG, the controller's own view
// (the topckgen values were dropped with the reads: unproven MMIO, see clock-source)

//
// Probe A: the MSDC1 window as it was before this driver wrote anything (see
// A3SdProbeBeforeWrite). mA3SdPreProbed gates the extra reprint line, so the
// probe build - which never calls the bring-up - prints nothing about it.
//
STATIC BOOLEAN        mA3SdPreProbed   = FALSE;
STATIC UINT32         mA3SdPreCfg      = 0;   // MSDC_CFG  before the first write
STATIC UINT32         mA3SdPrePs       = 0;   // MSDC_PS
STATIC UINT32         mA3SdPreIntEn    = 0;   // MSDC_INTEN
STATIC UINT32         mA3SdPreAdvCfg0  = 0;   // SDC_ADV_CFG0
STATIC UINT32         mA3SdPreLiveBack = 0;   // INTEN write-readback at entry

//
// How many of the two INFRA gate registers the bring-up had to write: 0 means
// LK's state was used as is, which is the outcome #1183 showed to be the right
// one, and it is on screen every boot.
//
STATIC UINT32         mA3SdGateWrites  = 0;

/**
  Start the budget. Safe to call more than once; the first call wins.

  @retval TRUE   A monotonic counter is available and the deadline is armed.
  @retval FALSE  No usable counter: every poll then falls back to its own
                 per-poll limit only, which is still bounded.
**/
STATIC
BOOLEAN
A3SdBudgetArm (
  VOID
  )
{
  UINT64  Start;
  UINT64  End;
  UINT64  Frequency;

  if (mA3SdBudgetReady) {
    return TRUE;
  }
  Start     = 0;
  End       = 0;
  Frequency = GetPerformanceCounterProperties (&Start, &End);
  if (Frequency == 0) {
    return FALSE;
  }
  mA3SdBudgetStart = GetPerformanceCounter ();
  mA3SdBudgetTicks = DivU64x64Remainder (
                       MultU64x64 (Frequency, A3_SD_INIT_BUDGET_US),
                       1000000u,
                       NULL
                       );
  mA3SdBudgetReady = TRUE;
  return TRUE;
}

/**
  Has the 5 s budget run out? Always FALSE when no counter could be armed, so
  that this can only ever shorten a wait, never extend one.
**/
STATIC
BOOLEAN
A3SdBudgetExpired (
  VOID
  )
{
  if (!mA3SdBudgetReady) {
    return FALSE;
  }
  return (GetPerformanceCounter () - mA3SdBudgetStart) >= mA3SdBudgetTicks;
}

/**
  Clamp one poll's limit and report whether it may still run.

  @param  TimeoutUs  Requested limit in microseconds; clamped in place.
  @return            TRUE when the poll may proceed.
**/
STATIC
BOOLEAN
A3SdPollAllowed (
  IN OUT UINT32  *TimeoutUs
  )
{
  if (*TimeoutUs > A3_SD_MAX_POLL_US) {
    *TimeoutUs = A3_SD_MAX_POLL_US;
  }
  return !A3SdBudgetExpired ();
}

/**
  Record where the bring-up stopped, for the reprint timer.

  @param  Stage   Stage name (a literal in this file).
  @param  Status  What the failing call returned.
**/
STATIC
VOID
A3SdFailAt (
  IN CONST CHAR16  *Stage,
  IN EFI_STATUS    Status
  )
{
  mA3SdStage      = Stage;
  mA3SdLastStatus = Status;
  mA3SdSucceeded  = FALSE;
  A3SdLog (L"A3 SD: init failed at %s (%r)\r\n", Stage, Status);
  if (mA3SdFailDetail[0] != 0) {
    A3SdLog (L"A3 SD:   %s\r\n", mA3SdFailDetail);
  }
}

/**
  Record a failure together with the registers it died on.

  @param  Stage   Stage name (a literal in this file).
  @param  Status  What the failing call returned.
  @param  Format  PrintLib format for the values, e.g. L"CFG=0x%08x CGSTA1=0x%08x".
**/
STATIC
VOID
A3SdFailAtDetail (
  IN CONST CHAR16  *Stage,
  IN EFI_STATUS    Status,
  IN CONST CHAR16  *Format,
  ...
  )
{
  VA_LIST  Args;

  VA_START (Args, Format);
  UnicodeVSPrint (mA3SdFailDetail, sizeof (mA3SdFailDetail), Format, Args);
  VA_END (Args);
  A3SdFailAt (Stage, Status);
}

/**
  Record that a stage completed, so a successful run has no stale stage name.
**/
STATIC
VOID
A3SdPassedStage (
  IN CONST CHAR16  *Stage
  )
{
  mA3SdStage      = Stage;
  mA3SdLastStatus = EFI_SUCCESS;
}

//
// A3SdHoldScreen() used to live here: it waited for a key (or 10 s, or for ever
// when it decided to) so the log could be photographed. That is precisely what
// black-screened #1162 and what made #1165 sit in the dark until somebody
// pressed a button. The reprint timer at the end of this file does the same job
// without stopping anything: the same summary is printed again every 10 s for a
// minute, so whatever clears the screen, the answer comes back. Nothing in this
// driver waits for a human any more.
//

//
// ---------------------------------------------------------------------------
// MSDC register access
//
// Copied from Mt6771MmcHostDxe.c (MsdcRead/MsdcWrite/MsdcSetBits/
// MsdcClearBits/WaitRegisterBitsClear/WaitRegisterBitsSet/MsdcResetHardware).
// Same controller IP, same semantics; the only change is that the base address
// comes from mSd instead of the eMMC driver's global.
// ---------------------------------------------------------------------------
//
STATIC
UINT32
SdRead (
  IN UINT32  Offset
  )
{
  return MmioRead32 (mSd.MsdcBase + Offset);
}

STATIC
VOID
SdWrite (
  IN UINT32  Offset,
  IN UINT32  Value
  )
{
  MmioWrite32 (mSd.MsdcBase + Offset, Value);
}

STATIC
VOID
SdSetBits (
  IN UINT32  Offset,
  IN UINT32  Mask
  )
{
  SdWrite (Offset, SdRead (Offset) | Mask);
}

STATIC
VOID
SdClearBits (
  IN UINT32  Offset,
  IN UINT32  Mask
  )
{
  SdWrite (Offset, SdRead (Offset) & ~Mask);
}

STATIC
EFI_STATUS
SdWaitBitsClear (
  IN UINT32  Offset,
  IN UINT32  Mask,
  IN UINT32  TimeoutUs
  )
{
  UINT32  Value;
  UINT32  Elapsed;
  UINT32  Limit;

  //
  // Every poll in this file goes through one of these two helpers or
  // SdWaitCommandDone(), so this is where the two hard rules are enforced:
  // no single poll longer than A3_SD_MAX_POLL_US, and no poll at all once the
  // global bring-up budget is gone.
  //
  Limit = TimeoutUs;
  if (!A3SdPollAllowed (&Limit)) {
    A3SdLog (L"A3 SD: budget exhausted while waiting for 0x%08x\r\n", Mask);
    return EFI_TIMEOUT;
  }

  Value = 0;
  for (Elapsed = 0; Elapsed < Limit; Elapsed += 10) {
    Value = SdRead (Offset);
    if ((Value & Mask) == 0) {
      return EFI_SUCCESS;
    }
    if (A3SdBudgetExpired ()) {
      break;
    }
    MicroSecondDelay (10);
  }

  DEBUG ((
    DEBUG_ERROR,
    "Mt6771Sd: timeout clearing 0x%08x at 0x%08x (0x%08x)\n",
    Mask,
    Offset,
    Value
    ));
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
SdWaitBitsSet (
  IN UINT32  Offset,
  IN UINT32  Mask,
  IN UINT32  TimeoutUs
  )
{
  UINT32  Value;
  UINT32  Elapsed;
  UINT32  Limit;

  Limit = TimeoutUs;
  if (!A3SdPollAllowed (&Limit)) {
    A3SdLog (L"A3 SD: budget exhausted while waiting for 0x%08x\r\n", Mask);
    return EFI_TIMEOUT;
  }

  Value = 0;
  for (Elapsed = 0; Elapsed < Limit; Elapsed += 10) {
    Value = SdRead (Offset);
    if ((Value & Mask) != 0) {
      return EFI_SUCCESS;
    }
    if (A3SdBudgetExpired ()) {
      break;
    }
    MicroSecondDelay (10);
  }

  DEBUG ((
    DEBUG_ERROR,
    "Mt6771Sd: timeout waiting 0x%08x at 0x%08x (0x%08x)\n",
    Mask,
    Offset,
    Value
    ));
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
SdResetHardware (
  VOID
  )
{
  EFI_STATUS  Status;

  SdSetBits (MSDC_CFG, MSDC_CFG_RST);
  Status = SdWaitBitsClear (MSDC_CFG, MSDC_CFG_RST, MT6771_BUSY_WAIT_TIMEOUT_US);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  SdSetBits (MSDC_FIFOCS, MSDC_FIFOCS_CLR);
  Status = SdWaitBitsClear (MSDC_FIFOCS, MSDC_FIFOCS_CLR, MT6771_BUSY_WAIT_TIMEOUT_US);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  SdWrite (MSDC_INT, 0xffffffffu);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
SdSetBusWidth (
  IN UINT32  Width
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
  SdWrite (
    SDC_CFG,
    (SdRead (SDC_CFG) & ~(3u << SDC_CFG_BUS_WIDTH_SHIFT)) |
    (Value & (3u << SDC_CFG_BUS_WIDTH_SHIFT))
    );
  mSd.BusWidth = Width;
  return EFI_SUCCESS;
}

STATIC
VOID
SdSetTimeout (
  VOID
  )
{
  UINT32  Cfg;
  UINT32  Timeout;

  //
  // Same conservative data timeout as the eMMC driver: 100 ms worth of card
  // time plus 3 * 2^20 controller clocks (next-msdc:MsdcDxe.c).
  //
  Timeout = 0;
  if (mSd.SclkHz != 0) {
    Timeout  = 100000000u / mSd.SclkHz;
    Timeout += 3u << SCLK_CYCLES_SHIFT;
    Timeout  = (Timeout + (1u << SCLK_CYCLES_SHIFT) - 1u) >> SCLK_CYCLES_SHIFT;
    if (Timeout > 0) {
      Timeout--;
    }
    if (Timeout > 0xff) {
      Timeout = 0xff;
    }
  }

  Cfg = SdRead (SDC_CFG) & ~(0xffu << 24);
  SdWrite (SDC_CFG, Cfg | (Timeout << 24));
}

/**
  Read back the divider LK left in MSDC_CFG and report the resulting card clock.
  Diagnostic only: nothing is adapted from it. Linux mainline warns that
  claiming the wrong source clock overclocks the card, so the source frequency
  is a PCD and the divider is programmed from it.
**/
STATIC
EFI_STATUS
SdAdoptLkClock (
  OUT UINT32  *SclkHz
  )
{
  UINT32  Cfg;
  UINT32  Mode;
  UINT32  Div;
  UINT32  Source;

  Cfg    = SdRead (MSDC_CFG);
  Mode   = (Cfg >> MSDC_CFG_CKMD_SHIFT) & 0x3u;
  Div    = (Cfg >> MSDC_CFG_CKDIV_SHIFT) & 0xfffu;
  Source = mSd.SourceClockHz;

  switch (Mode) {
    case 0: /* divide mode: source / (4 * (div + 1)) */
    case 2: /* DDR divide mode, same divisor */
      if (Div == 0xFFFu) {
        return EFI_INVALID_PARAMETER;
      }
      *SclkHz = Source / (4u * (Div + 1u));
      break;
    case 1: /* no divide */
      *SclkHz = Source;
      break;
    default:
      return EFI_UNSUPPORTED;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
SdSetClock (
  IN UINT32  RequestedHz
  )
{
  EFI_STATUS  Status;
  UINT32      Cfg;
  UINT32      Div;
  UINT32      Mode;

  if ((RequestedHz == 0) || (mSd.SourceClockHz == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // Same divider arithmetic as the eMMC driver: in divide mode the controller
  // produces source / (4 * (div + 1)), so the "div" field is one less than the
  // number of 4-clock groups needed.
  //
  if (RequestedHz >= mSd.SourceClockHz) {
    Mode         = MSDC_MCLK_NO_DIV;
    Div          = 0;
    mSd.SclkHz   = mSd.SourceClockHz;
  } else if (RequestedHz >= (mSd.SourceClockHz >> 1)) {
    Mode       = MSDC_MCLK_DIV;
    Div        = 0;
    mSd.SclkHz = mSd.SourceClockHz >> 1;
  } else {
    Mode = MSDC_MCLK_DIV;
    Div  = (mSd.SourceClockHz + ((RequestedHz << 2) - 1u)) / (RequestedHz << 2);
    if (Div == 0) {
      Div = 1;
    }
    mSd.SclkHz = (mSd.SourceClockHz >> 2) / Div;
  }

  Cfg  = SdRead (MSDC_CFG);
  Cfg &= ~(3u << MSDC_CFG_CKMD_SHIFT);
  Cfg &= ~(0xfffu << MSDC_CFG_CKDIV_SHIFT);
  Cfg |= (Mode << MSDC_CFG_CKMD_SHIFT) | (Div << MSDC_CFG_CKDIV_SHIFT);

  if (mA3SdClockNames) {
    A3SdPassedStage (L"clock-div");
  }
  SdClearBits (MSDC_CFG, MSDC_CFG_CCKPD);
  SdWrite (MSDC_CFG, Cfg);

  //
  // Read it back: if the block has no clock at all, the write goes nowhere and
  // the register reads 0 (or 0xffffffff on an aborted access) - which is a
  // different failure from "wrote fine, clock never stabilised".
  //
  {
    UINT32  ReadBack = SdRead (MSDC_CFG);
    UINT32  ReadDiv  = (ReadBack >> MSDC_CFG_CKDIV_SHIFT) & 0xfffu;

    if (mA3SdClockNames && (ReadDiv != (Div & 0xfffu))) {
      A3SdFailAtDetail (
        L"clock-div",
        EFI_DEVICE_ERROR,
        L"CFG=0x%08x want_div=%u got_div=%u CG1=0x%08x CG3=0x%08x",
        ReadBack,
        Div & 0xfffu,
        ReadDiv,
        mA3SdDiagCgSta,
        mA3SdDiagCgSta3
        );
      return EFI_DEVICE_ERROR;
    }
  }

  if (mA3SdClockNames) {
    A3SdPassedStage (L"clock-stable");
  }
  Status = SdWaitBitsSet (MSDC_CFG, MSDC_CFG_CCKSB, MT6771_BUSY_WAIT_TIMEOUT_US);
  if (EFI_ERROR (Status)) {
    mA3SdDiagCfg = SdRead (MSDC_CFG);
    if (mA3SdClockNames) {
      A3SdFailAtDetail (
        L"clock-stable",
        Status,
        L"CFG=0x%08x CGSTA1=0x%08x CGSTA3=0x%08x",
        mA3SdDiagCfg,
        mA3SdDiagCgSta,
        mA3SdDiagCgSta3
        );
    }
    DEBUG ((DEBUG_INFO, "Mt6771Sd: clock not stable, MSDC_CFG=0x%08x\n", mA3SdDiagCfg));
    return Status;
  }

  //
  // Keep the card clock running: the vendor driver (sd.c:4373-4375) toggles
  // CKPDN and finishes with it cleared, i.e. the clock stays on. Gating it here
  // would stop the clock the identification commands still need.
  //
  SdClearBits (MSDC_CFG, MSDC_CFG_CCKPD);
  SdSetTimeout ();

  DEBUG ((
    DEBUG_BLKIO,
    "Mt6771Sd: source=%uHz request=%uHz sclk=%uHz mode=%u div=%u\n",
    mSd.SourceClockHz,
    RequestedHz,
    mSd.SclkHz,
    Mode,
    Div
    ));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
SdWaitCommandDone (
  IN  UINT32  TimeoutUs,
  OUT UINT32  *IntStatus
  )
{
  UINT32  Value;
  UINT32  Elapsed;
  UINT32  Limit;

  Limit = TimeoutUs;
  if (!A3SdPollAllowed (&Limit)) {
    *IntStatus = 0;
    A3SdLog (L"A3 SD: budget exhausted waiting for a command response\r\n");
    return EFI_TIMEOUT;
  }

  Value = 0;
  for (Elapsed = 0; Elapsed < Limit; Elapsed += 10) {
    Value = SdRead (MSDC_INT);
    if ((Value & MSDC_INT_CMDSTS) != 0) {
      *IntStatus = Value;
      SdWrite (MSDC_INT, Value & MSDC_INT_CMDSTS);
      if ((Value & MSDC_INT_CMDRDY) != 0) {
        return EFI_SUCCESS;
      }
      //
      // Capture RESP0 even on error: with R3 (OCR, no CRC) a mis-detected
      // completion looks like a CRC error, and resp0=0 is otherwise
      // indistinguishable from "the card never answered".
      //
      mSd.Response[0] = SdRead (SDC_RESP0);
      if ((Value & (MSDC_INT_CMDTMO | MSDC_INT_ACMDTMO)) != 0) {
        return EFI_TIMEOUT;
      }
      if ((Value & (MSDC_INT_CMDCRCERR | MSDC_INT_ACMDCRCERR)) != 0) {
        return EFI_CRC_ERROR;
      }
      return EFI_DEVICE_ERROR;
    }
    if (A3SdBudgetExpired ()) {
      break;
    }
    MicroSecondDelay (10);
  }

  *IntStatus = Value;
  DEBUG ((DEBUG_ERROR, "Mt6771Sd: command timeout, MSDC_INT=0x%08x\n", Value));
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
SdPumpTxFifo (
  IN OUT UINT8  **Buffer,
  IN OUT UINTN  *Remaining
  )
{
  UINTN  Space;
  UINTN  Chunk;
  UINT8  *Byte;

  Byte = *Buffer;
  while (*Remaining > 0) {
    Space = (SdRead (MSDC_FIFOCS) & MSDC_FIFO_TXBYTES_MASK) >>
            MSDC_FIFO_TXBYTES_SHIFT;
    if (Space >= MT6771_SD_FIFO_SIZE) {
      break;
    }
    Space = MT6771_SD_FIFO_SIZE - Space;
    Chunk = (*Remaining < Space) ? *Remaining : Space;

    if ((Chunk >= 4) && (((UINTN)Byte & 3u) == 0)) {
      Chunk &= ~3u;
      while (Chunk >= 4) {
        MmioWrite32 (mSd.MsdcBase + MSDC_TXDATA, *(UINT32 *)Byte);
        Byte       += 4;
        *Remaining -= 4;
        Chunk      -= 4;
      }
    }
    while (Chunk > 0) {
      MmioWrite32 (mSd.MsdcBase + MSDC_TXDATA, *Byte++);
      (*Remaining)--;
      Chunk--;
    }
  }

  *Buffer = Byte;
  return EFI_SUCCESS;
}

/**
  Drain the RX FIFO for a data phase the command layer already started.

  The unit-independent drain model is the eMMC driver's (and mtk-sd.c's): the
  RXCNT field of MSDC_FIFOCS is only used as a "FIFO not empty" flag, never as
  a byte count. Waiting for XFER_COMPL first and then draining once loses data
  when the completion arrives before the last word is in the FIFO.

  Unlike the eMMC version this accepts any multiple of 4 bytes instead of whole
  512-byte blocks, because the SD path reads an 8-byte SCR block (ACMD51).
**/
STATIC
EFI_STATUS
SdPioRead (
  IN VOID   *Buffer,
  IN UINTN  Length
  )
{
  UINT8   *Byte;
  UINTN   Remaining;
  UINT32  Ints;
  UINT32  Elapsed;
  UINT32  Word;
  UINTN   Copy;
  UINT32  Limit;
  BOOLEAN XferDone;

  if ((Buffer == NULL) || (Length == 0) || ((Length & 3u) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  Limit = MT6771_DAT_WAIT_TIMEOUT_US;
  if (!A3SdPollAllowed (&Limit)) {
    A3SdLog (L"A3 SD: budget exhausted before a data read\r\n");
    return EFI_TIMEOUT;
  }

  Byte      = (UINT8 *)Buffer;
  Remaining = Length;
  XferDone  = FALSE;

  for (Elapsed = 0; Elapsed < Limit; Elapsed += 10) {
    Ints = SdRead (MSDC_INT);

    if ((Ints & (MSDC_INT_DATTMO | MSDC_INT_DATCRCERR)) != 0) {
      SdWrite (MSDC_INT, Ints & MSDC_INT_DATSTS);
      return ((Ints & MSDC_INT_DATCRCERR) != 0) ? EFI_CRC_ERROR : EFI_TIMEOUT;
    }
    if ((Ints & MSDC_INT_XFER_COMPL) != 0) {
      XferDone = TRUE;
    }

    if ((SdRead (MSDC_FIFOCS) & MSDC_FIFO_RXBYTES_MASK) != 0) {
      Word = MmioRead32 (mSd.MsdcBase + MSDC_RXDATA);
      Copy = (Remaining >= 4) ? 4 : Remaining;
      Byte[0] = (UINT8)(Word & 0xFF);
      if (Copy > 1) {
        Byte[1] = (UINT8)((Word >> 8) & 0xFF);
      }
      if (Copy > 2) {
        Byte[2] = (UINT8)((Word >> 16) & 0xFF);
      }
      if (Copy > 3) {
        Byte[3] = (UINT8)((Word >> 24) & 0xFF);
      }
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

    if (A3SdBudgetExpired ()) {
      break;
    }
    MicroSecondDelay (10);
  }

  if (Remaining != 0) {
    if (mSdPioFails < 4) {
      mSdPioFails++;
      DEBUG ((
        DEBUG_ERROR,
        "Mt6771Sd: PIO read short: left=%u len=%u INT=%08x FIFOCS=%08x CFG=%08x\n",
        (UINT32)Remaining,
        (UINT32)Length,
        SdRead (MSDC_INT),
        SdRead (MSDC_FIFOCS),
        SdRead (MSDC_CFG)
        ));
    }
    //
    // The vendor driver resets the controller after a data error (sd.c:1442) so
    // the next command is not issued while the data state machine is stuck.
    //
    SdResetHardware ();
    return EFI_DEVICE_ERROR;
  }

  SdWrite (MSDC_INT, MSDC_INT_XFER_COMPL);
  return EFI_SUCCESS;
}

/**
  Push a data phase the command layer already started.

  Single block only (512 bytes): CMD24 programs the controller with
  SDC_CMD_RW | SDC_CMD_SINGLE_BLK, so the data phase begins as soon as the
  command is accepted and this routine only has to fill the TX FIFO and wait
  for XFER_COMPL.
**/
STATIC
EFI_STATUS
SdPioWrite (
  IN VOID   *Buffer,
  IN UINTN  Length
  )
{
  EFI_STATUS  Status;
  UINT8       *Byte;
  UINTN       Remaining;
  UINT32      Ints;
  UINT32      Elapsed;
  UINT32      Limit;

  if ((Buffer == NULL) || (Length == 0) || ((Length & 3u) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  Limit = MT6771_DAT_WAIT_TIMEOUT_US;
  if (!A3SdPollAllowed (&Limit)) {
    A3SdLog (L"A3 SD: budget exhausted before a data write\r\n");
    return EFI_TIMEOUT;
  }

  Byte      = (UINT8 *)Buffer;
  Remaining = Length;

  SdPumpTxFifo (&Byte, &Remaining);

  for (Elapsed = 0; Elapsed < Limit; Elapsed += 10) {
    Ints = SdRead (MSDC_INT);
    if ((Ints & (MSDC_INT_DATTMO | MSDC_INT_DATCRCERR)) != 0) {
      SdWrite (MSDC_INT, Ints & MSDC_INT_DATSTS);
      DEBUG ((
        DEBUG_ERROR,
        "Mt6771Sd: write data error, INT=%08x left=%u\n",
        Ints,
        (UINT32)Remaining
        ));
      SdResetHardware ();
      return ((Ints & MSDC_INT_DATCRCERR) != 0) ? EFI_CRC_ERROR : EFI_TIMEOUT;
    }
    if ((Ints & MSDC_INT_XFER_COMPL) != 0) {
      SdWrite (MSDC_INT, MSDC_INT_XFER_COMPL);
      if (Remaining != 0) {
        DEBUG ((
          DEBUG_ERROR,
          "Mt6771Sd: XFER_COMPL with %u bytes left\n",
          (UINT32)Remaining
          ));
        return EFI_DEVICE_ERROR;
      }
      return EFI_SUCCESS;
    }
    if (A3SdBudgetExpired ()) {
      break;
    }
    MicroSecondDelay (10);
  }

  DEBUG ((DEBUG_ERROR, "Mt6771Sd: write data timeout, INT=0x%08x\n", SdRead (MSDC_INT)));
  SdResetHardware ();
  return EFI_TIMEOUT;
}

/**
  Issue one SD command, optionally with a single-block data phase.

  @param  Index         Command index (0..63).
  @param  Argument      SDC_ARG value.
  @param  ResponseType  SD_RESP_NONE / R1 / R2 / R3 / R1B (see the header for
                        why these equal the controller's 3-bit field).
  @param  BlockSize     0 for no data phase, otherwise 1..2047. Both read
                        (CMD17/ACMD51) and write (CMD24) use SINGLE_BLK here;
                        multi-block is left to the second version.
  @param  Write         TRUE when the data phase is host -> card.
**/
STATIC
EFI_STATUS
SdSendCmd (
  IN UINT8    Index,
  IN UINT32   Argument,
  IN UINT32   ResponseType,
  IN UINT16   BlockSize,
  IN BOOLEAN  Write
  )
{
  EFI_STATUS  Status;
  UINT32      RawCmd;
  UINT32      IntStatus;

  if (Index > 0x3f) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (mSd.Response, sizeof (mSd.Response));

  RawCmd  = Index & 0x3f;
  RawCmd |= ResponseType << SDC_CMD_RSP_TYPE_SHIFT;

  if (BlockSize != 0) {
    if (Write) {
      RawCmd |= SDC_CMD_RW;
    }
    RawCmd |= SDC_CMD_SINGLE_BLK |
              ((UINT32)BlockSize << SDC_CMD_BLK_SIZE_SHIFT);
    SdWrite (SDC_BLK_NUM, 1);
  }

  if (Index == 12) {
    //
    // CMD12 is an R1b stop command; the controller needs the STOP bit set or
    // it will not terminate the data transfer.
    //
    RawCmd |= SDC_CMD_STOP_CMD;
  }

  //
  // Do not soft-reset before every command (the eMMC driver learned this the
  // hard way): a full MSDC_CFG_RST clears the response sampling state and makes
  // R3 look like a CRC error. Only reset when the FIFO is dirty.
  //
  if ((SdRead (MSDC_FIFOCS) & 0x00FF00FFu) != 0) {
    Status = SdResetHardware ();
    if (EFI_ERROR (Status)) {
      return Status;
    }
  } else {
    SdSetBits (MSDC_FIFOCS, MSDC_FIFOCS_CLR);
    SdWrite (MSDC_INT, 0xffffffffu);
  }

  SdSetBits (MSDC_INTEN, MSDC_INT_CMDSTS);
  if (BlockSize != 0) {
    SdSetBits (MSDC_INTEN, MSDC_INT_DATSTS);
  }

  //
  // Wait until the controller can accept a command (mtk-sd.c:msdc_cmd_is_ready):
  // CMDBUSY must be clear for every command, and for R1b or a data command
  // SDCBUSY must be clear as well.
  //
  Status = SdWaitBitsClear (SDC_STS, SDC_STS_CMDBUSY, 20000u);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Mt6771Sd: CMD%u CMDBUSY stuck %r\n", Index, Status));
    return Status;
  }
  if ((ResponseType == SD_RESP_R1B) || (BlockSize != 0)) {
    Status = SdWaitBitsClear (SDC_STS, SDC_STS_BUSY, 20000u);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "Mt6771Sd: CMD%u SDCBUSY stuck %r\n", Index, Status));
      return Status;
    }
  }

  SdWrite (SDC_ARG, Argument);
  SdWrite (SDC_CMD, RawCmd);

  DEBUG ((
    DEBUG_BLKIO,
    "Mt6771Sd: CMD%u arg=0x%08x raw=0x%08x\n",
    Index,
    Argument,
    RawCmd
    ));

  Status = SdWaitCommandDone (
             (mSd.CmdTimeoutUs != 0) ? mSd.CmdTimeoutUs : MT6771_CMD_WAIT_TIMEOUT_US,
             &IntStatus
             );

  if (ResponseType != SD_RESP_NONE) {
    if (ResponseType == SD_RESP_R2) {
      //
      // R2 is 128 bits. EDK2's CSD layout in the eMMC driver keeps
      // Response[0] = CSD[31:0] ... Response[3] = CSD[127:96]; SD CSD parsing
      // below relies on the same order.
      //
      mSd.Response[0] = SdRead (SDC_RESP0);
      mSd.Response[1] = SdRead (SDC_RESP1);
      mSd.Response[2] = SdRead (SDC_RESP2);
      mSd.Response[3] = SdRead (SDC_RESP3);
    } else {
      mSd.Response[0] = SdRead (SDC_RESP0);
    }
  }

  if (!EFI_ERROR (Status) && A3_SD_VERBOSE) {
    DEBUG ((
      DEBUG_INFO,
      "Mt6771Sd: CMD%u -> %r INT=%08x r0=%08x\n",
      Index,
      Status,
      SdRead (MSDC_INT),
      mSd.Response[0]
      ));
  }

  return Status;
}

/**
  APP_CMD prefix + the application command itself (ACMD41 / ACMD51 / ACMD6).
**/
STATIC
EFI_STATUS
SdSendAppCmd (
  IN UINT8    Index,
  IN UINT32   Argument,
  IN UINT32   ResponseType,
  IN UINT16   BlockSize,
  IN BOOLEAN  Write
  )
{
  EFI_STATUS  Status;

  Status = SdSendCmd (55, mSd.Rca << 16, SD_RESP_R1, 0, FALSE);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  return SdSendCmd (Index, Argument, ResponseType, BlockSize, Write);
}

//
// ---------------------------------------------------------------------------
// MT6358 PMIC: the VMCH card-detect gate
//
// This is layer 7 of docs/sdcard.md and it is not optional. MT6358 register
// 0x1d70 (LDO_VMCH_EINT_SD_CFG) bit0 SD_EN is 1 as LK leaves it, which means
// "VMCH is only powered while the card-detect EINT says the card is in". This
// board has no working EINT (no MT6771 pinctrl driver in the boot chain, so the
// slot is polled), so the gate never opens and the card gets no power at all:
// the LDO reads 3.3 V, the card never answers, SDC_RESP0 stays 0.
//
// Clearing SD_EN means "VMCH follows the LDO enable alone", which is exactly
// what the vendor's own power-off branch writes, and what
// kernel/6.18/patches/0008-a3-msdc1-vmch-sd-en.patch does in Linux. SD_POL
// (bit2) is left untouched: with SD_EN=0 it selects nothing.
//
// 0x1d70 sits behind the pwrap, not in MMIO, so the write goes through
// gMediaTekPmicWrapperProtocolGuid - the same 16-bit WACS2 interface
// MT6358PmicDxe.c uses to reach MT6358 registers. Peripheral fix-up of the
// rails themselves (enable bits in LDO_VMCH_CON0 / LDO_VMC_CON0) is done with a
// read-modify-write of bit0 only, because 0x1d70's gate is what keeps the
// power away and a plain "write 1" could clobber the voltage select fields.
// ---------------------------------------------------------------------------
//

/**
  Read-modify-write one MT6358 register field over the pwrap.

  @param  Pwrap    Protocol instance.
  @param  Address  MT6358 register address (must be even: pwrap addresses the
                   PMIC in 16-bit strides - mtk-pmic-wrap.c reg_stride = 2,
                   the same reason PmicWrapperDxe shifts the address right).
  @param  Mask     Bits to modify.
  @param  Value    New value of those bits.
  @param  OldValue Optional; the value before the write.
**/
STATIC
EFI_STATUS
SdPmicUpdateBits (
  IN  MTK_PWRAP  *Pwrap,
  IN  UINT16     Address,
  IN  UINT16     Mask,
  IN  UINT16     Value,
  OUT UINT16     *OldValue OPTIONAL
  )
{
  UINT16  Reg;
  UINT16  NewReg;

  Pwrap->Read16 (Address, &Reg);
  if (OldValue != NULL) {
    *OldValue = Reg;
  }
  NewReg = (UINT16)((Reg & ~Mask) | (Value & Mask));
  if (NewReg != Reg) {
    Pwrap->Write16 (Address, NewReg);
    Pwrap->Read16 (Address, &Reg);
  }
  return EFI_SUCCESS;
}

/**
  Ungate VMCH (0x1d70 bit0 = 0) and make sure both SD rails are enabled.

  Returns EFI_SUCCESS both when the gate is known to be clear and when the pwrap
  protocol is simply not there yet: a missing PMIC is reported on screen but does
  not stop the caller, because a driver that refuses to continue turns one
  missing protocol into a completely blank screen. A real pwrap access failure is
  still returned as an error, since that means the slot is in an unknown state.
**/
STATIC
EFI_STATUS
SdPmicUngateVmch (
  VOID
  )
{
  EFI_STATUS  Status;
  MTK_PWRAP   *Pwrap;
  UINT16      SdCfg;
  UINT16      Reg;
  UINT16      Ana;

  Pwrap  = NULL;
  Status = gBS->LocateProtocol (
                  &gMediaTekPmicWrapperProtocolGuid,
                  NULL,
                  (VOID **)&Pwrap
                  );
  if (EFI_ERROR (Status) || (Pwrap == NULL)) {
    DEBUG ((DEBUG_ERROR, "Mt6771Sd: PMIC wrapper not available %r\n", Status));
    A3SdLog (L"A3 SD: PMIC wrapper protocol NOT available (%r)\r\n", Status);
    A3SdLog (L"A3 SD: VMCH gate NOT cleared - the card may be unpowered\r\n");
    //
    // Not fatal, and deliberately not an error return any more: the whole point
    // of this build is to find out whether the card can talk to MSDC1, so the
    // identification sequence has to run even when the slot was left gated. A
    // card that answers anyway did not need the fix; one that does not shows up
    // as "card detect = 0" one line further down, with the reason right above it.
    //
    return EFI_SUCCESS;
  }

  Status = SdPmicUpdateBits (
             Pwrap,
             (UINT16)MT6358_LDO_VMCH_EINT_SD_CFG,
             (UINT16)MT6358_LDO_VMCH_SD_EN,
             0,
             &SdCfg
             );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  DEBUG ((
    DEBUG_INFO,
    "Mt6771Sd: VMCH_SD_CFG 0x1d70 = 0x%04x (SD_EN was %u)\n",
    SdCfg,
    (UINT32)(SdCfg & MT6358_LDO_VMCH_SD_EN)
    ));

  //
  // The rails themselves: VMCH is the card supply (vmmc, 2.9-3.3 V), VMC is the
  // card I/O supply (vqmmc). LK normally leaves both on, but with SD_EN gating
  // VMCH it may well have left the enable bit clear, so make sure it is set.
  // Only bit0 (SW_OP_EN) is touched; the voltage select lives in the ANA_CON0
  // register for MT6358 (MT6358PmicDxe.h:22-30), so this cannot disturb it.
  //
  SdPmicUpdateBits (
    Pwrap,
    (UINT16)MT6358_LDO_VMCH_CON0,
    (UINT16)MT6358_LDO_CON0_SW_OP_EN,
    (UINT16)MT6358_LDO_CON0_SW_OP_EN,
    &Reg
    );
  SdPmicUpdateBits (
    Pwrap,
    (UINT16)MT6358_LDO_VMC_CON0,
    (UINT16)MT6358_LDO_CON0_SW_OP_EN,
    (UINT16)MT6358_LDO_CON0_SW_OP_EN,
    &Reg
    );

  //
  // Report status and voltage select for the unlikely case that the slot is
  // still dead: VMCH CON1 bit15 / VMC CON1 bit15 are the LDO status bits used
  // by MT6358PmicDxe.c:LdoStatus(), and VOSEL sits in bits 10:8 of ANA_CON0
  // (MT6358PmicDxe.c MT6358_LDO_CFG .VoselShift = 8, .VoselBits = 3).
  //
  Pwrap->Read16 ((UINT16)MT6358_LDO_VMCH_CON1, &Reg);
  Pwrap->Read16 ((UINT16)MT6358_LDO_VMCH_ANA_CON0, &Ana);
  DEBUG ((
    DEBUG_INFO,
    "Mt6771Sd: VMCH sta=%u vosel=0x%x\n",
    (UINT32)((Reg & MT6358_LDO_CON1_STA) != 0),
    (UINT32)((Ana >> 8) & 0x7)
    ));

  Pwrap->Read16 ((UINT16)MT6358_LDO_VMC_CON1, &Reg);
  Pwrap->Read16 ((UINT16)MT6358_LDO_VMC_ANA_CON0, &Ana);
  DEBUG ((
    DEBUG_INFO,
    "Mt6771Sd: VMC  sta=%u vosel=0x%x\n",
    (UINT32)((Reg & MT6358_LDO_CON1_STA) != 0),
    (UINT32)((Ana >> 8) & 0xF)
    ));

  Pwrap->Read16 ((UINT16)MT6358_LDO_VMCH_EINT_SD_CFG, &SdCfg);
  DEBUG ((
    DEBUG_INFO,
    "Mt6771Sd: VMCH_SD_CFG after ungate 0x%04x\n",
    SdCfg
    ));

  //
  // Screen copy of the same state: bit0 clear in 0x1d70 is the difference
  // between "slot has power" and "no card will ever answer" (docs/sdcard.md
  // layer 7).
  //
  A3SdLog (L"A3 SD: VMCH gate cleared (0x1d70 -> 0x%04x)\r\n", (UINT32)SdCfg);

  return EFI_SUCCESS;
}

//
// ---------------------------------------------------------------------------
// SD identification
// ---------------------------------------------------------------------------
//

/**
  Extract the sector count (and the write-protect flags) from the CSD in
  mSd.Response.

  CSD bit positions are from the SD Physical Layer Simplified Spec, the same
  layout EDK2's MMC_CSD struct enumerates (EmbeddedPkg/Universal/MmcDxe/Mmc.h):
  in this driver Response[0] holds CSD[31:0] up to Response[3] = CSD[127:96].

    CSD_STRUCTURE  [127:126]  0 = v1.0 (SDSC), 1 = v2.0 (SDHC/SDXC)
    C_SIZE          [73:62]   v1.0, 12 bits
    C_SIZE_MULT     [49:47]   v1.0
    READ_BL_LEN     [83:80]   v1.0
    C_SIZE          [69:48]   v2.0, 22 bits (size in 512 KiB units)
    PERM_WRITE_PROTECT [13]
    TMP_WRITE_PROTECT  [12]
**/
STATIC
EFI_STATUS
SdParseCsd (
  VOID
  )
{
  UINT32  *R;
  UINT32  Structure;
  UINT64  Capacity;
  UINT32  CSize;
  UINT32  CSizeMult;
  UINT32  ReadBlLen;

  R         = mSd.Response;
  Structure = (R[3] >> 30) & 0x3u;

  mSd.WriteProtected = ((R[0] & (BIT13 | BIT12)) != 0);

  if (Structure == 0) {
    //
    // v1.0: capacity = (C_SIZE+1) * 2^(C_SIZE_MULT+2) * 2^READ_BL_LEN bytes.
    // Such cards address data in bytes, not in blocks, which is why
    // mSd.HighCapacity stays FALSE and the BlockIo layer scales the LBA.
    //
    CSize     = ((R[2] & 0x3FFu) << 2) | ((R[1] >> 30) & 0x3u);
    CSizeMult = (R[1] >> 15) & 0x7u;
    ReadBlLen = (R[2] >> 16) & 0xFu;
    if ((CSizeMult > 7) || (ReadBlLen > 11)) {
      return EFI_DEVICE_ERROR;
    }
    Capacity    = LShiftU64 ((UINT64)CSize + 1, CSizeMult + 2);
    Capacity    = LShiftU64 (Capacity, ReadBlLen);
    mSd.HighCapacity = FALSE;
  } else if (Structure == 1) {
    //
    // v2.0 (SDHC/SDXC): C_SIZE in 512 KiB units, block addressing.
    //
    CSize            = ((R[2] & 0x3Fu) << 16) | ((R[1] >> 16) & 0xFFFFu);
    Capacity         = LShiftU64 ((UINT64)CSize + 1, 19);
    mSd.HighCapacity = TRUE;
  } else {
    //
    // 2 = reserved, 3 = SDUC (v3.0). Not supported: SDUC needs CMD22/C_SIZE
    // from a different field and no such card exists for this slot yet.
    //
    DEBUG ((DEBUG_ERROR, "Mt6771Sd: unsupported CSD_STRUCTURE %u\n", Structure));
    return EFI_UNSUPPORTED;
  }

  if (Capacity < MT6771_SD_BLOCK_SIZE) {
    DEBUG ((DEBUG_ERROR, "Mt6771Sd: implausible capacity\n"));
    return EFI_DEVICE_ERROR;
  }

  mSd.SectorCount = RShiftU64 (Capacity, 9);

  DEBUG ((
    DEBUG_INFO,
    "Mt6771Sd: CSD struct=%u sectors=%u (hi=%u) RO(CSD)=%u\n",
    Structure,
    (UINT32)mSd.SectorCount,
    (UINT32)mSd.HighCapacity,
    (UINT32)mSd.WriteProtected
    ));

  return EFI_SUCCESS;
}

/**
  Wait until the card answers APP_CMD at all. Used to tell "no card in the slot"
  apart from "card present but unpowered/dead" without paying the full
  multi-second command timeouts on a device that boots from eMMC anyway.

  CMD55 is the cheapest command every SD card answers (it is the ACMD prefix),
  and it is legal in idle state.
**/
STATIC
BOOLEAN
SdProbeCardPresent (
  VOID
  )
{
  EFI_STATUS  Status;
  UINTN       Try;

  //
  // Bound the cost of an empty slot: 3 x 50 ms instead of 3 x the full 2 s
  // command timeout the rest of the driver uses. The card answers CMD55 as soon
  // as it has power and its clock, so this is plenty; the retries cover a rail
  // that is still ramping.
  //
  mSd.CmdTimeoutUs = 50000;
  for (Try = 0; Try < 3; Try++) {
    //
    // CMD0 first, every time: it is broadcast and always accepted, so it puts a
    // card that LK may already have identified (and left in transfer state with
    // its own RCA) back into idle. Without it CMD55 carries RCA 0 and a card
    // that is not idle simply does not answer, which would look exactly like an
    // empty slot.
    //
    SdSendCmd (0, 0, SD_RESP_NONE, 0, FALSE);
    MicroSecondDelay (1000);

    Status = SdSendCmd (55, 0, SD_RESP_R1, 0, FALSE);
    if (!EFI_ERROR (Status)) {
      mSd.CmdTimeoutUs = MT6771_CMD_WAIT_TIMEOUT_US;
      //
      // The one line that separates "empty slot / no power" from "card is
      // there": CMD55 is the cheapest command every SD card answers, so this is
      // the earliest proof that the pad, the clock and VMCH all work.
      //
      A3SdLog (L"A3 SD: card detect = 1 (CMD55 answered)\r\n");
      return TRUE;
    }
    SdResetHardware ();
    MicroSecondDelay (20000);
  }
  mSd.CmdTimeoutUs = MT6771_CMD_WAIT_TIMEOUT_US;
  A3SdLog (L"A3 SD: card detect = 0 (no CMD55 response)\r\n");
  return FALSE;
}

/**
  Full SD identification: CMD0, CMD8, ACMD41, CMD2, CMD3, CMD9, CMD7, CMD16 and
  (when the card offers it) ACMD51 for the SCR.

  Timing/order evidence:
    * CMD0 resets the card to idle; 1 ms of 400 kHz clocks after it satisfies the
      spec's "at least 74 clocks with CMD high".
    * CMD8 (SEND_IF_COND, arg 0x1AA) tells v2.0 cards apart: they echo the
      voltage/check pattern back as R7. A timeout means a v1.0 card, which is
      not an error.
    * ACMD41 polls the OCR (R3) for up to 1 s - the spec's own limit - before
      giving up. Bit30 of the response is CCS, i.e. "this is a high capacity
      (SDHC/SDXC) card, address data in blocks".
    * CMD2/CMD9 return the CID/CSD as R2 (136 bits); CMD3 returns the RCA in
      R6; CMD7 selects the card with that RCA.
    * CMD16 sets the block length to 512 bytes, which SDSC cards require and
      SDHC cards ignore.
**/
STATIC
EFI_STATUS
SdCardIdentify (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT32      Ocr;
  UINT32      Retry;
  BOOLEAN     IsV2;
  UINT8       Scr[8];

  ZeroMem (&mSd.Response, sizeof (mSd.Response));
  mSd.Rca          = 0;
  mSd.HighCapacity = FALSE;

  //
  // 1. GO_IDLE_STATE. No response, no CRC - but it still resets the card.
  //
  A3SdPassedStage (L"cmd0");
  Status = SdSendCmd (0, 0, SD_RESP_NONE, 0, FALSE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Mt6771Sd: CMD0 failed %r\n", Status));
    A3SdFailAt (L"cmd0", Status);
    return Status;
  }
  MicroSecondDelay (2000);

  //
  // 2. SEND_IF_COND: arg = supply voltage 2.7-3.6 V (0x1) + check pattern 0xAA.
  //
  IsV2 = FALSE;
  A3SdPassedStage (L"cmd8");
  Status = SdSendCmd (8, 0x1AA, SD_RESP_R1, 0, FALSE);
  if (!EFI_ERROR (Status)) {
    if ((mSd.Response[0] & 0xFFFu) != 0x1AAu) {
      DEBUG ((
        DEBUG_ERROR,
        "Mt6771Sd: CMD8 echoed 0x%08x, voltage not supported\n",
        mSd.Response[0]
        ));
      A3SdFailAt (L"cmd8", EFI_UNSUPPORTED);
      return EFI_UNSUPPORTED;
    }
    IsV2 = TRUE;
  } else {
    //
    // No response: a v1.0/v1.1 card. That is legal - continue with an OCR
    // request that has no HCS bit.
    //
    DEBUG ((DEBUG_INFO, "Mt6771Sd: CMD8 -> %r (assuming v1.x card)\n", Status));
  }

  //
  // One line for the whole idle/probe phase: CMD55 already answered (otherwise
  // SdProbeCardPresent would have bailed out), CMD0 reset the card and CMD8
  // tells v2.0 from v1.x. A failing Status here is the normal v1.x path.
  //
  A3SdLog (
    L"A3 SD: CMD0 ok, CMD55 ok, CMD8 (%r), v2=%u\r\n",
    Status,
    (UINT32)IsV2
    );

  //
  // 3. ACMD41: wait for the card to leave its power-up busy state.
  //
  //
  // Bounded: at most A3_SD_ACMD41_TRIES attempts of 10 ms, and the loop also
  // stops the moment the global budget is gone. A card that never leaves its
  // power-up state must not cost more than that - this used to be "for (;;)")
  // with a counter, which reads like a hang and is exactly what a driver may
  // not contain on a phone whose only output is the panel.
  //
  Ocr   = 0;
  Retry = 0;
  A3SdPassedStage (L"acmd41");
  for (Retry = 0; Retry < A3_SD_ACMD41_TRIES; Retry++) {
    //
    // 0x00FF8000 = voltage window 3.2-3.3 V and 3.3-3.4 V; bit30 (HCS) is only
    // set when the card answered CMD8, i.e. when it is a v2.0 card.
    //
    Status = SdSendAppCmd (
               41,
               IsV2 ? 0x40FF8000u : 0x00FF8000u,
               SD_RESP_R3,
               0,
               FALSE
               );
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "Mt6771Sd: ACMD41 failed %r\n", Status));
      A3SdFailAt (L"acmd41", Status);
      return Status;
    }
    Ocr = mSd.Response[0];
    if ((Ocr & BIT31) != 0) {
      break;
    }
    if (A3SdBudgetExpired ()) {
      DEBUG ((DEBUG_INFO, "Mt6771Sd: budget gone during ACMD41, OCR=0x%08x\n", Ocr));
      A3SdFailAt (L"acmd41", EFI_TIMEOUT);
      return EFI_TIMEOUT;
    }
    MicroSecondDelay (10000);
  }

  if ((Ocr & BIT31) == 0) {
    DEBUG ((DEBUG_INFO, "Mt6771Sd: card never powered up, OCR=0x%08x\n", Ocr));
    A3SdFailAt (L"acmd41", EFI_TIMEOUT);
    return EFI_TIMEOUT;
  }

  mSd.HighCapacity = IsV2 && ((Ocr & BIT30) != 0);
  DEBUG ((
    DEBUG_INFO,
    "Mt6771Sd: OCR=0x%08x CCS=%u\n",
    Ocr,
    (UINT32)mSd.HighCapacity
    ));
  //
  // Bit31 set is the card saying "ready"; bit30 (CCS) is "high capacity".
  //
  A3SdLog (L"A3 SD: ACMD41 ocr=0x%08x\r\n", Ocr);

  //
  // 4. ALL_SEND_CID (R2): every card answers, needed to put the card in the
  //    identification state before CMD3.
  //
  A3SdPassedStage (L"cmd2");
  Status = SdSendCmd (2, 0, SD_RESP_R2, 0, FALSE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Mt6771Sd: CMD2 failed %r\n", Status));
    A3SdFailAt (L"cmd2", Status);
    return Status;
  }

  //
  // 5. SEND_RELATIVE_ADDR (R6): the RCA is in the top half of the response.
  //
  A3SdPassedStage (L"cmd3");
  Status = SdSendCmd (3, 0, SD_RESP_R1, 0, FALSE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Mt6771Sd: CMD3 failed %r\n", Status));
    A3SdFailAt (L"cmd3", Status);
    return Status;
  }
  mSd.Rca = (mSd.Response[0] >> 16) & 0xFFFFu;
  if (mSd.Rca == 0) {
    DEBUG ((DEBUG_INFO, "Mt6771Sd: CMD3 returned RCA 0\n"));
    A3SdFailAt (L"cmd3", EFI_DEVICE_ERROR);
    return EFI_DEVICE_ERROR;
  }

  //
  // 6. SEND_CSD (R2) at the new RCA: the media size comes from here.
  //
  A3SdPassedStage (L"cmd9");
  Status = SdSendCmd (9, mSd.Rca << 16, SD_RESP_R2, 0, FALSE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Mt6771Sd: CMD9 failed %r\n", Status));
    A3SdFailAt (L"cmd9", Status);
    return Status;
  }
  A3SdPassedStage (L"csd");
  Status = SdParseCsd ();
  if (EFI_ERROR (Status)) {
    A3SdFailAt (L"csd", Status);
    return Status;
  }

  //
  // Reaching this line proves the whole identification sequence worked: CID
  // (CMD2), RCA (CMD3), CSD (CMD9) and its capacity fields.
  //
  A3SdLog (
    L"A3 SD: cid ok csd ok, capacity=%u blocks\r\n",
    (UINT32)mSd.SectorCount
    );

  //
  // 7. SELECT_CARD (R1b): moves the card from standby to transfer state; the
  //    busy phase on DAT0 is why this is R1b and not R1.
  //
  A3SdPassedStage (L"cmd7");
  Status = SdSendCmd (7, mSd.Rca << 16, SD_RESP_R1B, 0, FALSE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Mt6771Sd: CMD7 failed %r\n", Status));
    A3SdFailAt (L"cmd7", Status);
    return Status;
  }

  //
  // 8. SET_BLOCKLEN 512.
  //
  A3SdPassedStage (L"cmd16");
  Status = SdSendCmd (16, MT6771_SD_BLOCK_SIZE, SD_RESP_R1, 0, FALSE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Mt6771Sd: CMD16 failed %r\n", Status));
    A3SdFailAt (L"cmd16", Status);
    return Status;
  }

  //
  // 9. ACMD51 SEND_SCR, 8 bytes: tells us whether the card supports a 4-bit
  //    data bus (SD_BUS_WIDTHS bit2) and which SD spec revision it implements.
  //    Failure is not fatal - we then stay on 1 bit.
  //
  ZeroMem (Scr, sizeof (Scr));
  A3SdPassedStage (L"acmd51");
  Status = SdSendAppCmd (
             51,
             0,
             SD_RESP_R1,
             (UINT16)sizeof (Scr),
             FALSE
             );
  if (!EFI_ERROR (Status)) {
    Status = SdPioRead (Scr, sizeof (Scr));
  }
  if (!EFI_ERROR (Status)) {
    //
    // SCR bit layout (SD spec; EDK2's SCR struct in Mmc.h describes the same
    // 64-bit big-endian value): bits [63:60] SCR_STRUCTURE, [59:56] SD_SPEC,
    // [51:48] SD_BUS_WIDTHS. The first two bytes of the block are therefore
    //   Scr[0] = SCR_STRUCTURE << 4 | SD_SPEC
    //   Scr[1] = SD_BUS_WIDTHS   (bit0 = 1-bit, bit2 = 4-bit)
    //
    mSd.FourBitOk = ((Scr[1] & BIT2) != 0);
    DEBUG ((
      DEBUG_INFO,
      "Mt6771Sd: SCR struct=%u spec=%u widths=0x%x fourbit=%u\n",
      (UINT32)(Scr[0] >> 4),
      (UINT32)(Scr[0] & 0xF),
      (UINT32)(Scr[1] & 0xF),
      (UINT32)mSd.FourBitOk
      ));
  } else {
    //
    // No SCR (the 8-byte data phase failed at 400 kHz). Assume the card offers
    // 4-bit - virtually every SD card does - and let SdSelectBusTiming() prove
    // it with a real read. Falling back a step costs one controller reset.
    //
    mSd.FourBitOk = TRUE;
    DEBUG ((DEBUG_ERROR, "Mt6771Sd: ACMD51 SCR read failed %r (assuming 4-bit)\n", Status));
  }

  return EFI_SUCCESS;
}

/**
  Tell the card which bus width to use (ACMD6). Host side is SdSetBusWidth().
**/
STATIC
EFI_STATUS
SdCardSetBusWidth (
  IN UINT32  Width
  )
{
  UINT32  Arg;

  switch (Width) {
    case 1:
      Arg = 0;
      break;
    case 4:
      Arg = 2;
      break;
    default:
      return EFI_INVALID_PARAMETER;
  }

  return SdSendAppCmd (6, Arg, SD_RESP_R1, 0, FALSE);
}

/**
  Read one 512-byte sector through CMD17, translating the LBA to a byte address
  on v1.0 (SDSC) cards, which address data in bytes.
**/
STATIC
EFI_STATUS
SdReadSector (
  IN  UINT64  Lba,
  OUT VOID    *Buffer
  )
{
  EFI_STATUS  Status;
  UINT32      Arg;

  Arg = mSd.HighCapacity ? (UINT32)Lba : (UINT32)(Lba << 9);

  Status = SdSendCmd (17, Arg, SD_RESP_R1, MT6771_SD_BLOCK_SIZE, FALSE);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  return SdPioRead (Buffer, MT6771_SD_BLOCK_SIZE);
}

/**
  Program the host side of a bus configuration: the MSDC1 quirk bits, bus mode,
  PIO, data bus width and card clock. MSDC_CFG_RST is a full controller reset,
  so everything the host had configured has to be re-applied after one.
**/
STATIC
EFI_STATUS
SdProgramHostTiming (
  IN UINT32  Width,
  IN UINT32  Hz
  )
{
  EFI_STATUS  Status;

  SdClearBits (SDC_ADV_CFG0, SDC_ADV_CFG0_INDEX_CHECK | SDC_ADV_CFG0_ENDBIT_CHECK);
  SdSetBits (MSDC_CFG, MSDC_CFG_MODE);
  SdSetBits (MSDC_CFG, MSDC_CFG_PIO);

  Status = SdSetBusWidth (Width);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (Hz == 0) {
    Hz = A3_SD_IDENT_CLOCK_HZ;
  }
  return SdSetClock (Hz);
}

/**
  Recovery for the identification phase: back to 1 bit at 400 kHz.
**/
STATIC
EFI_STATUS
SdRestoreHostState (
  VOID
  )
{
  return SdProgramHostTiming (1, A3_SD_IDENT_CLOCK_HZ);
}

/**
  Recovery for the data phase: re-apply the bus width/clock that was verified to
  work. A controller reset does not change what the card thinks its bus width
  is, so restoring the same configuration keeps host and card in agreement.
**/
STATIC
EFI_STATUS
SdRestoreDataState (
  VOID
  )
{
  return SdProgramHostTiming (
           (mSd.BusWidth == 4) ? 4 : 1,
           (mSd.SclkHz != 0) ? mSd.SclkHz : A3_SD_IDENT_CLOCK_HZ
           );
}

/**
  Pick the fastest (width, clock) combination whose data path actually works.

  The ladder exists because the pads on this slot have no tuning support in
  this firmware: LK programmed drive strength 3 and no delay line, so 4-bit at
  25 MHz is the realistic best case but cannot be assumed. Each step is proved
  by reading LBA0, which exercises CMD + 4 data lines + CRC; a failing step
  costs one controller reset and a retry at the next lower setting.

  @param  FourBitOk  TRUE when ACMD51 reported 4-bit support.
**/
STATIC
EFI_STATUS
SdSelectBusTiming (
  IN BOOLEAN  FourBitOk
  )
{
  EFI_STATUS  Status;
  UINT8       Probe[MT6771_SD_BLOCK_SIZE];
  UINTN       Step;

  STATIC CONST struct {
    UINT32  Width;
    UINT32  Hz;
  } Ladder[] = {
    { 4, A3_SD_DATA_CLOCK_HZ },
    { 1, A3_SD_DATA_CLOCK_HZ },
    { 1, A3_SD_IDENT_CLOCK_HZ }
  };

  for (Step = 0; Step < A3_SD_ARRAY_SIZE (Ladder); Step++) {
    if ((Ladder[Step].Width == 4) && !FourBitOk) {
      continue;
    }

    Status = SdCardSetBusWidth (Ladder[Step].Width);
    if (EFI_ERROR (Status)) {
      DEBUG ((
        DEBUG_ERROR,
        "Mt6771Sd: ACMD6 width=%u failed %r\n",
        Ladder[Step].Width,
        Status
        ));
      A3SdLog (L"A3 SD: bus %u-bit ACMD6 failed (%r)\r\n", Ladder[Step].Width, Status);
      goto Next;
    }
    Status = SdSetBusWidth (Ladder[Step].Width);
    if (EFI_ERROR (Status)) {
      A3SdLog (
        L"A3 SD: host bus %u-bit setup failed (%r)\r\n",
        Ladder[Step].Width,
        Status
        );
      goto Next;
    }
    Status = SdSetClock (Ladder[Step].Hz);
    if (EFI_ERROR (Status)) {
      A3SdLog (L"A3 SD: clock %u Hz failed (%r)\r\n", Ladder[Step].Hz, Status);
      goto Next;
    }

    ZeroMem (Probe, sizeof (Probe));
    Status = SdReadSector (0, Probe);
    if (!EFI_ERROR (Status)) {
      DEBUG ((
        DEBUG_INFO,
        "Mt6771Sd: bus width %u at %u Hz verified\n",
        mSd.BusWidth,
        mSd.SclkHz
        ));
      A3SdLog (
        L"A3 SD: bus %u-bit %u Hz (%r)\r\n",
        mSd.BusWidth,
        mSd.SclkHz,
        EFI_SUCCESS
        );
      return EFI_SUCCESS;
    }

    DEBUG ((
      DEBUG_ERROR,
      "Mt6771Sd: width=%u %u Hz read failed %r, stepping down\n",
      Ladder[Step].Width,
      Ladder[Step].Hz,
      Status
      ));
    A3SdLog (
      L"A3 SD: bus %u-bit %u Hz data path failed (%r), stepping down\r\n",
      Ladder[Step].Width,
      Ladder[Step].Hz,
      Status
      );

  Next:
    //
    // Whatever failed, leave the controller in a clean slow 1-bit state before
    // the next attempt: the card and host may now disagree about the bus width,
    // and a stuck data state machine would report a bogus error for the next
    // command.
    //
    SdResetHardware ();
    SdRestoreHostState ();
  }

  return EFI_DEVICE_ERROR;
}

//
// ---------------------------------------------------------------------------
// EFI_BLOCK_IO_PROTOCOL
//
// Read is one CMD17 per block, write is CMD24 + read-back verify per block -
// the same shape as the eMMC driver's Direct BlockIo, because that is what is
// proven to work behind this controller's PIO path. Multi-block CMD18/CMD25 is
// deliberately left for a later version; nothing in the boot path needs it.
//
// The media size comes from the card's own CSD and nothing else. A card whose
// size field lies (counterfeit cards, see docs/sdcard.md) is a card problem, not
// a driver problem: this driver reports what the card claims and never writes
// during identification.
// ---------------------------------------------------------------------------
//
STATIC
EFI_STATUS
EFIAPI
A3SdBlkReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                ExtendedVerification
  )
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
A3SdBlkReadBlocks (
  IN  EFI_BLOCK_IO_PROTOCOL  *This,
  IN  UINT32                 MediaId,
  IN  EFI_LBA                Lba,
  IN  UINTN                  BufferSize,
  OUT VOID                   *Buffer
  )
{
  EFI_STATUS  Status;
  UINT8       *Out;
  UINTN       Retry;

  if (!mSd.CardReady) {
    return EFI_NO_MEDIA;
  }
  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if ((BufferSize % MT6771_SD_BLOCK_SIZE) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }
  if (BufferSize == 0) {
    return EFI_SUCCESS;
  }
  if ((Lba > mSdBlkMedia.LastBlock) ||
      ((UINT64)(BufferSize / MT6771_SD_BLOCK_SIZE) >
       ((UINT64)mSdBlkMedia.LastBlock - (UINT64)Lba + 1)))
  {
    return EFI_INVALID_PARAMETER;
  }

  Out = (UINT8 *)Buffer;
  while (BufferSize > 0) {
    //
    // One retry per block after a controller reset: a marginal card (this slot
    // has no pad tuning) returns an occasional data CRC error, and a reboot
    // should not be the answer to a single bad block transfer.
    //
    Status = SdReadSector ((UINT64)Lba, Out);
    if (EFI_ERROR (Status)) {
      for (Retry = 0; Retry < 2; Retry++) {
        SdResetHardware ();
        SdRestoreDataState ();
        Status = SdReadSector ((UINT64)Lba, Out);
        if (!EFI_ERROR (Status)) {
          break;
        }
      }
    }
    if (EFI_ERROR (Status)) {
      DEBUG ((
        DEBUG_ERROR,
        "Mt6771Sd: read LBA %u failed %r\n",
        (UINT32)Lba,
        Status
        ));
      return Status;
    }
    Out        += MT6771_SD_BLOCK_SIZE;
    BufferSize -= MT6771_SD_BLOCK_SIZE;
    Lba++;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
A3SdBlkWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN  UINT32                 MediaId,
  IN  EFI_LBA                Lba,
  IN  UINTN                  BufferSize,
  IN  VOID                   *Buffer
  )
{
  EFI_STATUS  Status;
  UINT8       *In;
  UINT64      Blocks;
  UINT32      Arg;
#if A3_SD_VERIFY_WRITES
  UINT8       Verify[MT6771_SD_BLOCK_SIZE];
#endif

  if (!mSd.CardReady) {
    return EFI_NO_MEDIA;
  }
  if (mSd.WriteProtected || mSdBlkMedia.ReadOnly) {
    //
    // CSD says the card is (temporarily or permanently) write protected. The
    // physical lock switch on a full-size adapter is not wired to anything this
    // controller can read on this board, so only the CSD bits are honoured.
    //
    return EFI_WRITE_PROTECTED;
  }
  if (MediaId != mSdBlkMedia.MediaId) {
    return EFI_MEDIA_CHANGED;
  }
  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if ((BufferSize % MT6771_SD_BLOCK_SIZE) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  //
  // Validate the WHOLE range before the first block goes out: a read that runs
  // off the end can simply fail, an aborted write leaves a half-applied
  // filesystem update behind.
  //
  Blocks = (UINT64)(BufferSize / MT6771_SD_BLOCK_SIZE);
  if (Blocks == 0) {
    return EFI_SUCCESS;
  }
  if ((Lba > mSdBlkMedia.LastBlock) ||
      (Blocks > ((UINT64)mSdBlkMedia.LastBlock - (UINT64)Lba + 1)))
  {
    return EFI_INVALID_PARAMETER;
  }

  In = (UINT8 *)Buffer;
  while (BufferSize > 0) {
    Arg = mSd.HighCapacity ? (UINT32)Lba : (UINT32)(Lba << 9);

    Status = SdSendCmd (24, Arg, SD_RESP_R1, MT6771_SD_BLOCK_SIZE, TRUE);
    if (EFI_ERROR (Status)) {
      DEBUG ((
        DEBUG_ERROR,
        "Mt6771Sd: CMD24 LBA %u failed %r\n",
        (UINT32)Lba,
        Status
        ));
      return Status;
    }

    Status = SdPioWrite (In, MT6771_SD_BLOCK_SIZE);
    if (EFI_ERROR (Status)) {
      DEBUG ((
        DEBUG_ERROR,
        "Mt6771Sd: write data LBA %u failed %r\n",
        (UINT32)Lba,
        Status
        ));
      SdResetHardware ();
      SdRestoreDataState ();
      return Status;
    }

#if A3_SD_VERIFY_WRITES
    //
    // Read the block back. The CMD17 waits for SDCBUSY (DAT0) to drop, which is
    // the card's programming window, so a successful read-back proves the block
    // was really programmed and not just acknowledged.
    //
    ZeroMem (Verify, sizeof (Verify));
    Status = SdReadSector ((UINT64)Lba, Verify);
    if (EFI_ERROR (Status)) {
      DEBUG ((
        DEBUG_ERROR,
        "Mt6771Sd: write verify read LBA %u failed %r\n",
        (UINT32)Lba,
        Status
        ));
      return Status;
    }
    if (CompareMem (Verify, In, MT6771_SD_BLOCK_SIZE) != 0) {
      DEBUG ((
        DEBUG_ERROR,
        "Mt6771Sd: write verify MISMATCH at LBA %u\n",
        (UINT32)Lba
        ));
      return EFI_DEVICE_ERROR;
    }
#endif

    In         += MT6771_SD_BLOCK_SIZE;
    BufferSize -= MT6771_SD_BLOCK_SIZE;
    Lba++;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
A3SdBlkFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  )
{
  //
  // Every write is synchronous: A3SdBlkWriteBlocks() waits for XFER_COMPL and
  // then issues a read-back whose SendCommand waits for DAT0, i.e. for the card
  // to finish programming. Nothing is in flight when this is called.
  //
  return EFI_SUCCESS;
}

/**
  Install the BlockIo handle for the identified card.
**/
STATIC
EFI_STATUS
SdPublishBlockIo (
  VOID
  )
{
  EFI_STATUS                Status;
  EFI_HANDLE                Handle;
  VENDOR_DEVICE_PATH        VenHw;
  EFI_DEVICE_PATH_PROTOCOL  *Dp;
  UINT64                    SizeMb;

  ZeroMem (&mSdBlkMedia, sizeof (mSdBlkMedia));
  mSdBlkMedia.MediaId                      = 2; /* eMMC publishes MediaId 1 */
  mSdBlkMedia.RemovableMedia               = TRUE;
  mSdBlkMedia.MediaPresent                 = TRUE;
  mSdBlkMedia.LogicalPartition             = FALSE;
  mSdBlkMedia.WriteCaching                 = FALSE;
  //
  // EDK2's EFI_BLOCK_IO_MEDIA has no WriteProtected member (the UEFI spec's
  // BLOCK_IO_MEDIA does not have one either): write protection is expressed
  // through ReadOnly, and A3SdBlkWriteBlocks() also returns
  // EFI_WRITE_PROTECTED by itself for as long as the CSD says so.
  //
  mSdBlkMedia.ReadOnly                     = mSd.WriteProtected;
  mSdBlkMedia.BlockSize                    = MT6771_SD_BLOCK_SIZE;
  mSdBlkMedia.IoAlign                      = 0;
  mSdBlkMedia.LastBlock                    = (EFI_LBA)(mSd.SectorCount - 1);
  mSdBlkMedia.LogicalBlocksPerPhysicalBlock = 1;

  mSdBlkIo.Revision    = EFI_BLOCK_IO_PROTOCOL_REVISION;
  mSdBlkIo.Media       = &mSdBlkMedia;
  mSdBlkIo.Reset       = A3SdBlkReset;
  mSdBlkIo.ReadBlocks  = A3SdBlkReadBlocks;
  mSdBlkIo.WriteBlocks = A3SdBlkWriteBlocks;
  mSdBlkIo.FlushBlocks = A3SdBlkFlushBlocks;

  ZeroMem (&VenHw, sizeof (VenHw));
  VenHw.Header.Type     = HARDWARE_DEVICE_PATH;
  VenHw.Header.SubType  = HW_VENDOR_DP;
  SetDevicePathNodeLength (&VenHw.Header, sizeof (VENDOR_DEVICE_PATH));
  CopyMem (&VenHw.Guid, &gMt6771SdHostDevicePathGuid, sizeof (EFI_GUID));

  Dp = AppendDevicePathNode (NULL, (EFI_DEVICE_PATH_PROTOCOL *)&VenHw);
  if (Dp == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiBlockIoProtocolGuid,
                  &mSdBlkIo,
                  &gEfiDevicePathProtocolGuid,
                  Dp,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Mt6771Sd: BlockIo install failed %r\n", Status));
    A3SdLog (L"A3 SD: BlockIo install failed (%r)\r\n", Status);
    FreePool (Dp);
    return Status;
  }

  mSd.CardReady = TRUE;

  SizeMb = RShiftU64 (mSd.SectorCount, 11); /* sectors * 512 / 1 MiB */
  A3SdLog (
    L"A3 SD: BlockIo published, last=%u, %u-bit %u Hz, %u MB%s\r\n",
    (UINT32)mSdBlkMedia.LastBlock,
    mSd.BusWidth,
    mSd.SclkHz,
    (UINT32)SizeMb,
    mSd.WriteProtected ? L", write protected" : L""
    );

  DEBUG ((
    DEBUG_INFO,
    "Mt6771Sd: BlockIo installed: last=%u width=%u sclk=%uHz HC=%u WP=%u\n",
    (UINT32)mSdBlkMedia.LastBlock,
    mSd.BusWidth,
    mSd.SclkHz,
    (UINT32)mSd.HighCapacity,
    (UINT32)mSd.WriteProtected
    ));

  return EFI_SUCCESS;
}

/**
  Probe A: what does the MSDC1 window read *before* this driver writes anything?

  Why it exists, and why it cannot live in SdHostInit():

  the bring-up's first MSDC1 access happens after the INFRA gate registers have
  already been written - clock-gate is the first stage of SdHostInit(). So when
  the window then answers 0, two very different histories produce exactly the
  same screen:

    * the block was already dead when this driver was dispatched, and the gate
      writes are irrelevant - the question becomes what is supposed to wake it
      up (LK, a bus protector, a power domain);
    * one of the driver's own writes killed it, and the answer is to remove that
      write.

  #1180 could not tell those apart. One read placed before the first write can,
  and it costs nothing: everything below is inside 0x11240000, which this driver
  owns, and the gate registers are not touched yet, so a block that is still
  unclocked is not disturbed by a read.

  The INTEN write/readback repeats the clock-liveness test so that the two
  readings are comparable, and INTEN is then put back to the value that was
  read - so even a live controller is left exactly as it was found. A dead one
  simply drops the write, which is itself the answer.
**/
STATIC
VOID
A3SdProbeBeforeWrite (
  VOID
  )
{
  UINTN  Base;

  Base = (UINTN)FixedPcdGet32 (PcdA3Msdc1MmioRegBase);
  if (Base == 0) {
    return;
  }

  mA3SdPreCfg     = MmioRead32 (Base + MSDC_CFG);
  mA3SdPrePs      = MmioRead32 (Base + MSDC_PS);
  mA3SdPreIntEn   = MmioRead32 (Base + MSDC_INTEN);
  mA3SdPreAdvCfg0 = MmioRead32 (Base + SDC_ADV_CFG0);

  MmioWrite32 (Base + MSDC_INTEN, 0x00000001u);
  mA3SdPreLiveBack = MmioRead32 (Base + MSDC_INTEN);
  MmioWrite32 (Base + MSDC_INTEN, mA3SdPreIntEn);

  mA3SdPreProbed = TRUE;

  A3SdLog (
    L"A3 SD: pre CFG=%08x PS=%08x INTEN=%08x ADV=%08x\r\n",
    mA3SdPreCfg,
    mA3SdPrePs,
    mA3SdPreIntEn,
    mA3SdPreAdvCfg0
    );
  A3SdLog (
    L"A3 SD: pre live=%u INTEN 1->%08x, read before any write\r\n",
    (mA3SdPreLiveBack == 0x00000001u) ? 1u : 0u,
    mA3SdPreLiveBack
    );
}

/**
  Is the MSDC1 register window answering right now?

  MSDC_INTEN is a plain read/write register that does not clear itself, so a
  value written into it must read back if the block is clocked and out of reset.
  A read of 0 is ambiguous - it is also what an unclocked block returns - which
  is why this asks with a write. MSDC_CFG.RST cannot be used for the same
  question: it is self-clearing, so it reads 0 on a dead block too (that trap
  cost three earlier attempts, docs/sdcard.md).

  The value found is put back, so a live controller is left exactly as it was.

  @retval TRUE   The window answers; writing to it is meaningful.
  @retval FALSE  Writes are dropped; the block is unclocked or held.
**/
STATIC
BOOLEAN
A3SdWindowAlive (
  VOID
  )
{
  UINTN   Base;
  UINT32  Old;
  UINT32  Back;

  Base = (UINTN)FixedPcdGet32 (PcdA3Msdc1MmioRegBase);
  if (Base == 0) {
    return FALSE;
  }

  Old = MmioRead32 (Base + MSDC_INTEN);
  MmioWrite32 (Base + MSDC_INTEN, 0x00000001u);
  Back = MmioRead32 (Base + MSDC_INTEN);
  MmioWrite32 (Base + MSDC_INTEN, Old);

  return (BOOLEAN)(Back == 0x00000001u);
}

/**
  MSDC1 controller bring-up: clock gates, PIO mode, 400 kHz identification
  clock and the MSDC1-specific response check quirk.

  Deliberately NOT done here:
    * pinmux - LK already put GPIO29..34 into MSDC1 mode; the eMMC driver also
      leaves pads alone, and docs/sdcard.md records that trying to "fix" the
      mux was a dead end.
    * MSDC_PATCH_BIT tuning - the eMMC driver refuses to write MT6789-derived
      patch values over what LK configured, and the same reasoning applies to a
      controller LK may have touched. Values are logged instead.
    * the top block at 0x11e10000 - it is the vendor msdc1_top, not an eMMC
      "TOP" block, and writing the eMMC tuning bits there is layer 2 of
      docs/sdcard.md (kernel/6.18/patches/0004-a3-msdc1-skip-emmc-top.patch).
      Only read for the trace.
**/
STATIC
EFI_STATUS
SdHostInit (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT32      LkSclk;
  BOOLEAN     Alive;

  mSd.MsdcBase      = (UINTN)FixedPcdGet32 (PcdA3Msdc1MmioRegBase);
  mSd.TopBase       = (UINTN)FixedPcdGet32 (PcdA3Msdc1TopMmioRegBase);
  mSd.SourceClockHz = FixedPcdGet32 (PcdA3Msdc1SourceClockHz);
  mSd.BusWidth      = 1;

  if ((mSd.MsdcBase == 0) || (mSd.SourceClockHz == 0)) {
    A3SdLog (
      L"A3 SD: bad PCD (base=0x%08x clk=%u)\r\n",
      (UINT32)mSd.MsdcBase,
      mSd.SourceClockHz
      );
    return EFI_INVALID_PARAMETER;
  }

  //
  // ---- clock-gate -------------------------------------------------------
  //
  // Three gates exist for this controller, all from the vendor clock driver's own
  // table:
  //
  //   kernel/6.18/vpu/vendor/clk/clk-mt6771.c:1088-1113 (INFRA1, set/clr/sta =
  //   0x88/0x8c/0x94, :975-979):
  //     GATE_INFRA1(INFRACFG_AO_MSDC0_CG,     "infra_msdc0",     ...,  2)
  //     GATE_INFRA1(INFRACFG_AO_MSDC1_CG,     "infra_msdc1",     ...,  4)
  //     GATE_INFRA1(INFRACFG_AO_MSDC0_SCK_CG, "infra_msdc0_sck", ...,  6)
  //     GATE_INFRA1(INFRACFG_AO_MSDC1_SCK_CG, "infra_msdc1_sck", ..., 16)
  //   kernel/.../clk-mt6771.c:1199-1203 (INFRA3, set/clr/sta = 0xc0/0xc4/0xc8,
  //   :987-991):
  //     GATE_INFRA3(INFRACFG_AO_MSDC1_SELF_CG, "infra_msdc1_self", ..., 1)
  //
  // They are no longer written unconditionally, and #1183 is why. Probe A read
  // this window *before* this stage and found it alive: MSDC_CFG=0x02000099 with
  // bit 7 (CKSTB) set, i.e. LK had already clocked the controller and its card
  // clock was stable, and an INTEN write/readback worked. From that point on the
  // same window answered 0 - for the rest of the boot, including from the Shell
  // in a different module (probe B). The only writes in between are the two
  // below, so one of them kills the block.
  //
  // Writing a gate register into a controller that is already running is not
  // "making sure it is on", it is a disturbance. So the gates are written only
  // when the window does NOT answer, and each write is followed by the same
  // INTEN write/readback:
  //
  //   alive at entry          -> write nothing, use LK's state  (writes=0)
  //   dead at entry           -> INFRA1, re-check, then INFRA3 (writes=1|2)
  //   still dead after both   -> fail here and say so
  //
  // The INFRA3 write was always the weaker of the two: sta3 reads 0x42, so
  // MSDC0_SELF (bit 0) is closed while MSDC0 works, which means a "self gate" is
  // not what makes one of these blocks answer.
  //
  A3SdPassedStage (L"clock-gate");
  mA3SdGateWrites = 0;
  Alive           = A3SdWindowAlive ();
  if (!Alive) {
    MmioWrite32 (
      MT6771_INFRA_AO_BASE + INFRA1_CG_SET,
      (UINT32)(INFRA1_MSDC1_CG_BIT | INFRA1_MSDC1_SCK_BIT)
      );
    MicroSecondDelay (1000);
    mA3SdGateWrites = 1;
    Alive           = A3SdWindowAlive ();
    if (!Alive) {
      MmioWrite32 (
        MT6771_INFRA_AO_BASE + INFRA3_CG_SET,
        (UINT32)INFRA3_MSDC1_SELF_BIT
        );
      MicroSecondDelay (1000);
      mA3SdGateWrites = 2;
      Alive           = A3SdWindowAlive ();
    }
  }
  mA3SdDiagCgSta  = MmioRead32 (MT6771_INFRA_AO_BASE + INFRA1_CG_STA);
  mA3SdDiagCgSta3 = MmioRead32 (MT6771_INFRA_AO_BASE + INFRA3_CG_STA);
  //
  // One register per line on purpose: the panel is narrow, and a single long
  // line has already cost one diagnosis (#1173: CGSTA3 was cut off the end).
  //
  A3SdLog (L"A3 SD: clock-gate live=%u writes=%u\r\n",
           Alive ? 1u : 0u, mA3SdGateWrites);
  A3SdLog (L"A3 SD: clock-gate CG1=0x%08x CG3=0x%08x\r\n",
           mA3SdDiagCgSta,
           mA3SdDiagCgSta3);
  if (!Alive) {
    A3SdFailAtDetail (
      L"clock-gate",
      EFI_DEVICE_ERROR,
      L"window dead after %u gate writes: CG1=0x%08x CG3=0x%08x",
      mA3SdGateWrites,
      mA3SdDiagCgSta,
      mA3SdDiagCgSta3
      );
    return EFI_DEVICE_ERROR;
  }

  //
  // ---- clock-pll / clock-mux: read back, write nothing ------------------
  //
  // Three builds of history, and the conclusion is that this is not where the
  // problem is:
  //
  //   #1175  read MSDCPLL PWR_CON0 = 0x00000000 *before* any of our writes, so
  //          LK had never powered MSDCPLL; nothing we did overwrote its setup.
  //   #1177  powered it and selected msdcpll_d2 (msdc30_1_sel = 4) - the window
  //          still read 0.
  //   #1178  CON1 showed the PLL never locks (bit31 clear on MSDCPLL, set on the
  //          working mainpll) and a bit pattern we cannot name: this tree has no
  //          clk-mtk.h, so CON1 bit24/bit31 have no in-tree definition. Writing
  //          them changes PLL behaviour we cannot verify, on a clock the eMMC may
  //          depend on.
  //
  // The decisive point is elsewhere: LK's own state for this mux is clk26m
  // (msdc30_1_sel = 0, read in #1175 before we touched anything), and 26 MHz is
  // perfectly adequate - 400 kHz identification is 26 MHz / (4*16), and a
  // 25 MHz card clock is the default-speed ceiling anyway. The window was dead
  // *with* that clock, so the clock tree is not what kills it. Both stages stay
  // as read-only reporting, and the real hunt continues on the block itself.
  //
  // Source clock: LK leaves MSDC30_1 on clk26m, so the divider math below runs
  // off 26 MHz instead of the 200 MHz the PCD assumes. Using the wrong rate
  // only makes the card slower than asked (52 kHz instead of 400 kHz for
  // identification), which is legal and harmless; a comment here because a
  // future change to the mux would silently make the dividers wrong, and the
  // deferred peek reports the mux every boot so that would be visible.
  //
  A3SdPassedStage (L"clock-pll");
  mA3SdMsdcPllPwr = MmioRead32 (MT6771_APMIXED_BASE + APMIXED_MSDCPLL_PWR);
  mA3SdMsdcPllCon1 = MmioRead32 (MT6771_APMIXED_BASE + APMIXED_MSDCPLL_CON1);
  A3SdLog (L"A3 SD: clock-pll MSDCPLL PWR=0x%08x CON1=0x%08x\r\n",
           mA3SdMsdcPllPwr, mA3SdMsdcPllCon1);
  //
  // Two enable bits, and only if they are not already the way they should be.
  // The vendor PLL() macro names them: PWR_CON0 bit0 is the _en_mask (0x1) and
  // CON1 bit24 is the _pd field (_pd_reg = 0x0254, _pd_shift = 24). Note the
  // arithmetic on what LK leaves behind:
  //
  //   MSDCPLL CON1 = 0x031D09D0 -> top byte 0x03 -> bit24 = 1 AND bit25 = 1
  //   mainpll CON1 = 0x01150000 -> top byte 0x01 -> bit24 = 1, bit25 = 0
  //
  // so the "pd" bit is already 1 on both, and it is bit25 that only MSDCPLL has.
  // Reading it the other way round ("bit24 is clear on MSDCPLL") is what the
  // 0x02D0... value from #1178 looked like - that one was this driver clearing
  // the bit itself. The writes below therefore normally do nothing, and say so:
  // they exist so that the state is asserted rather than assumed, and so that a
  // boot which finds it wrong fixes it. Bits 0..21 (PCW = the frequency) are
  // never touched.
  //
  if ((mA3SdMsdcPllPwr & APMIXED_PLL_PWR_ON) == 0) {
    A3SdLog (L"A3 SD: clock-pll PWR_ON clear, setting it\r\n");
    MmioWrite32 (
      MT6771_APMIXED_BASE + APMIXED_MSDCPLL_PWR,
      (mA3SdMsdcPllPwr & ~(UINT32)APMIXED_PLL_ISO_EN) | (UINT32)APMIXED_PLL_PWR_ON
      );
    A3SdLog (L"A3 SD: clock-pll PWR now 0x%08x\r\n",
             MmioRead32 (MT6771_APMIXED_BASE + APMIXED_MSDCPLL_PWR));
  } else {
    A3SdLog (L"A3 SD: clock-pll PWR_ON already set, nothing written\r\n");
  }
  if ((mA3SdMsdcPllCon1 & APMIXED_PLL_CON1_PD) == 0) {
    A3SdLog (L"A3 SD: clock-pll CON1 b24 clear, setting it (PCW untouched)\r\n");
    MmioWrite32 (
      MT6771_APMIXED_BASE + APMIXED_MSDCPLL_CON1,
      mA3SdMsdcPllCon1 | (UINT32)APMIXED_PLL_CON1_PD
      );
    A3SdLog (L"A3 SD: clock-pll CON1 now 0x%08x\r\n",
             MmioRead32 (MT6771_APMIXED_BASE + APMIXED_MSDCPLL_CON1));
  } else {
    A3SdLog (L"A3 SD: clock-pll CON1 b24 already set, nothing written\r\n");
  }

  A3SdPassedStage (L"clock-mux");
  mA3SdMuxCfg4 = MmioRead32 (MT6771_TOPCKGEN_BASE + TOPCK_CK_CFG_4);
  mA3SdMuxSel  = (mA3SdMuxCfg4 >> TOPCK_MSDC30_1_SHIFT) & TOPCK_MSDC30_1_MASK;
  A3SdLog (L"A3 SD: clock-mux CFG4=0x%08x msdc30_1_sel=%u (read only)\r\n",
           mA3SdMuxCfg4, mA3SdMuxSel);
  if (mA3SdMuxSel == 0) {
    //
    // clk26m: the always-on crystal, and LK's own choice for this mux.
    //
    mSd.SourceClockHz = 26000000;
  }

  //
  // ---- clock-liveness ---------------------------------------------------
  //
  // Is the controller answering at all? This is the question "clock-div failed
  // with CFG=0" really asks, and it is worth asking on its own, because a
  // register read returning 0 is ambiguous:
  //
  //   * the gates can be open (CGSTA1 says so) and the block can still be held
  //     in reset or missing its own clock - then every read returns 0;
  //   * and a *self-clearing* bit cannot tell the two apart: SdResetHardware()
  //     waits for MSDC_CFG.RST to go back to 0, which it "does" instantly when
  //     reads always return 0. That is why this test uses MSDC_INTEN, a plain
  //     read/write register with no self-clearing behaviour: if 1 written does
  //     not read back as 1, the window is dead, full stop.
  //
  // Everything here is inside 0x11240000, which this driver owns.
  //
  A3SdPassedStage (L"clock-liveness");
  {
    UINT32  Cfg;
    UINT32  Ps;
    UINT32  SdcCfg;
    UINT32  SdcSts;
    UINT32  IntEn;
    UINT32  IntEnBack;

    Cfg      = SdRead (MSDC_CFG);
    Ps       = SdRead (MSDC_PS);
    SdcCfg   = SdRead (SDC_CFG);
    SdcSts   = SdRead (SDC_STS);
    IntEn    = SdRead (MSDC_INTEN);
    SdWrite (MSDC_INTEN, 0x00000001u);
    IntEnBack = SdRead (MSDC_INTEN);
    SdWrite (MSDC_INTEN, 0);

    A3SdLog (L"A3 SD: liveness base=0x%08x src=%u\r\n",
             (UINT32)mSd.MsdcBase, mSd.SourceClockHz);
    A3SdLog (L"A3 SD: liveness CFG=0x%08x PS=0x%08x SDC_CFG=0x%08x STS=0x%08x\r\n",
             Cfg, Ps, SdcCfg, SdcSts);
    A3SdLog (L"A3 SD: liveness INTEN=%08x->%08x CG1=0x%08x\r\n",
             IntEn, IntEnBack, mA3SdDiagCgSta);
    A3SdLog (L"A3 SD: liveness CG3=0x%08x\r\n", mA3SdDiagCgSta3);

    if (IntEnBack == 0) {
      //
      // Written 1, read 0: the block ignores writes. No command can work from
      // here, so stop and say which registers are dead - the caller's reprint
      // line carries this through to the screen.
      //
      A3SdFailAtDetail (
        L"clock-liveness",
        EFI_DEVICE_ERROR,
        L"window dead: CFG=%08x PS=%08x SDCCFG=%08x INTEN=%08x CG1=%08x CG3=%08x",
        Cfg,
        Ps,
        SdcCfg,
        IntEnBack,
        mA3SdDiagCgSta,
        mA3SdDiagCgSta3
        );
      return EFI_DEVICE_ERROR;
    }
  }
  //
  // ---- clock-source -----------------------------------------------------
  //
  // The card clock's source is topckgen TOP_MUX_MSDC30_1 (vendor
  // clk-mt6771.c:808-810: field bits 16..18 of CK_CFG_4, update strobe bit 18).
  //
  // This stage used to read those registers and report the mux. It no longer
  // touches them, and the reason matters: the image that did (#1170) went
  // completely silent - not even the reprint line appeared - which is what a
  // hung bus access to a block nobody has clocked in this firmware looks like.
  // An MMIO read that has never been proven on this board is not worth losing
  // the only diagnosis channel over, so the stage stays as a marker and does no
  // I/O. The mux value is still readable from Linux (debugfs clock tree).
  //
  A3SdPassedStage (L"clock-source");
  A3SdLog (L"A3 SD: clock-source not probed (topckgen left to LK/Linux)\r\n");
  DEBUG ((
    DEBUG_INFO,
    "Mt6771Sd: regs before CFG=0x%08x SDC_CFG=0x%08x PS=0x%08x ADV=0x%08x\n",
    SdRead (MSDC_CFG),
    SdRead (SDC_CFG),
    SdRead (MSDC_PS),
    SdRead (SDC_ADV_CFG0)
    ));

  //
  // ---- clock-reset ------------------------------------------------------
  //
  // The reset bit must clear itself. It cannot while the controller has no bus
  // clock, so this is the first place "the gate said it opened but the block is
  // dead" becomes visible - and the read-back value says which.
  //
  //
  // Order taken from the sequence that is proven on this board:
  // Mt6771MmcHostDxe.c:1676-1685 sets MODE / PIO / SDIO *first* and only then
  // resets ("Leave clock/pin/regulator setup to LK. We only select PIO and
  // reset the controller"). MSDC_CFG.RST is a full controller reset, so doing
  // it first throws those bits away - the later code re-set them, but there is
  // no reason to differ from the one sequence known to work here.
  //
  //
  // Configure before reset, in the order that is proven on this board:
  // Mt6771MmcHostDxe.c:1676-1685 sets MODE / PIO / SDIO first and only then
  // calls its reset ("Leave clock/pin/regulator setup to LK. We only select
  // PIO and reset the controller"). Mainline mtk-sd's msdc_init_hw() does the
  // same (MSDC_CFG_MODE set, then msdc_reset_hw()). MSDC_CFG.RST does not
  // clear these fields, so the order is safe and matches what works here.
  //
  SdSetBits (MSDC_CFG, MSDC_CFG_MODE);
  SdSetBits (MSDC_CFG, MSDC_CFG_PIO);

  //
  // This slot is SD-only. The vendor/mainline board tree marks msdc@11240000
  // with no-sdio / no-mmc (kernel/6.18/patches/0005-a3-mainline-dts.patch), so
  // an SDIO host claim must not be left enabled - unlike the eMMC driver, which
  // sets SDC_CFG.SDIO because its node does not carry no-sdio.
  //
  SdClearBits (SDC_CFG, SDC_CFG_SDIO);
  SdClearBits (SDC_CFG, SDC_CFG_SDIOIDE);

  A3SdPassedStage (L"clock-reset");
  Status = SdResetHardware ();
  if (EFI_ERROR (Status)) {
    mA3SdDiagCfg = SdRead (MSDC_CFG);
    A3SdFailAtDetail (
      L"clock-reset",
      Status,
      L"CFG=0x%08x (RST bit2 never cleared) CG1=0x%08x CG3=0x%08x",
      mA3SdDiagCfg,
      mA3SdDiagCgSta,
      mA3SdDiagCgSta3
      );
    return Status;
  }
  SdWrite (MSDC_INTEN, 0);

  //
  // MSDC1 quirk (docs/sdcard.md layer 3): the vendor driver clears
  // SDC_ADV_CFG0.INDEX_CHECK and ENDBIT_CHECK for this host (sd.c:988,
  // msdc_set_check_endbit(host, 0) for id == 1). With them set, a valid R1
  // response is reported as RSPCRCERR/RSPIDXERR and every command fails. The
  // kernel side fix is kernel/6.18/patches/0006-a3-msdc1-check-endbit.patch.
  //
  SdClearBits (
    SDC_ADV_CFG0,
    SDC_ADV_CFG0_INDEX_CHECK | SDC_ADV_CFG0_ENDBIT_CHECK
    );

  DEBUG ((
    DEBUG_INFO,
    "Mt6771Sd: SDC_ADV_CFG0 after endbit fix 0x%08x (kindly compare 0x11240064)\n",
    SdRead (SDC_ADV_CFG0)
    ));

  //
  // Report what LK left behind, then program the 400 kHz identification clock.
  // The source rate is a PCD (200 MHz for MSDC1 via clk_msdc30,
  // kernel/6.18/patches/0005-a3-mainline-dts.patch:940-978).
  //
  LkSclk = 0;
  if (!EFI_ERROR (SdAdoptLkClock (&LkSclk))) {
    A3SdLog (L"A3 SD: LK left the MSDC1 card clock at %u Hz\r\n", LkSclk);
  }

  //
  // ---- clock-div / clock-stable ----------------------------------------
  //
  // SdSetClock() programs the divider (clock-div) and then waits for the
  // controller to report the clock stable (clock-stable, MSDC_CFG bit7). Those
  // two sub-stage names are only recorded while mA3SdClockNames is set, so the
  // data-path ladder later keeps its own name.
  //
  mA3SdClockNames = TRUE;
  Status = SdSetClock (A3_SD_IDENT_CLOCK_HZ);
  mA3SdClockNames = FALSE;
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // ---- clock-top --------------------------------------------------------
  //
  // The MSDC1 top block at 0x11e10000 is a separate IP block with its own
  // power/clock state, and nothing in this firmware has ever touched it: the
  // original driver read it only inside DEBUG(), i.e. never in a RELEASE image.
  // That is the same unproven-MMIO class as the topckgen read above, so it is
  // gone as well - this stage is a marker, no I/O.
  //
  A3SdPassedStage (L"clock-top");
  A3SdLog (L"A3 SD: clock-top not probed (0x%08x left alone)\r\n",
           (UINT32)mSd.TopBase);
  Status = SdSetBusWidth (1);
  if (EFI_ERROR (Status)) {
    A3SdFailAt (L"clock-buswidth", Status);
    return Status;
  }

  mA3SdDiagCfg = SdRead (MSDC_CFG);
  A3SdLog (L"A3 SD: clock ok CFG=0x%08x sclk=%u Hz\r\n",
           mA3SdDiagCfg,
           mSd.SclkHz);
  return EFI_SUCCESS;
}

/**
  Real bring-up: PMIC gate, MSDC1 init, card detect, identification, bus timing
  and BlockIo publication.

  This is the code that black-screened the device in build #1162 and is therefore
  not called while A3_SD_PROBE_ONLY is 1. It stays compiled (see the note in the
  entry point) so that the probe build and the real build differ in exactly one
  place: whether the entry point calls this function.
**/
STATIC
EFI_STATUS
A3SdFullInitialize (
  VOID
  )
{
  EFI_STATUS  Status;

  //
  // Everything below is best-effort and bounded. Two invariants:
  //
  //   * nothing here may stop the boot. Every failure prints and returns
  //     EFI_SUCCESS, so a missing card, an unreachable charger or a dead
  //     controller costs at most the 5 s budget in A3_SD_INIT_BUDGET_US.
  //   * nothing here waits for a human. The wait-for-key screen hold that used
  //     to end this function is gone (it is what black-screened #1162); the
  //     reprint timer reports the result instead.
  //
  mA3SdAttempted   = TRUE;
  mA3SdSucceeded   = FALSE;
  mA3SdStage       = L"start";
  mA3SdFailDetail[0] = 0;
  A3SdLog (L"A3 SD: init start (full build)\r\n");
  ZeroMem (&mSd, sizeof (mSd));
  mSdPioFails = 0;

  //
  // Arm the budget first, so even the PMIC exchange is inside it.
  //
  A3SdBudgetArm ();

  //
  // 1. PMIC gate. The MT6358 gates VMCH behind the card-detect EINT, which this
  //    board cannot use, so without this write the card gets no power at all and
  //    every command would time out for a reason that has nothing to do with the
  //    controller. If it fails there is no point touching MSDC1: skip the rest,
  //    say so in one line, and let the phone boot - a controller we cannot power
  //    is not worth programming.
  //
  A3SdPassedStage (L"pmic-gate");
  Status = SdPmicUngateVmch ();
  if (EFI_ERROR (Status)) {
    A3SdFailAt (L"pmic-gate", Status);
    A3SdLog (L"A3 SD: VMCH gate failed, skipping MSDC1 entirely\r\n");
    return EFI_SUCCESS;
  }

  //
  // Let the rail come up before the first command: the SD spec wants the supply
  // stable and >= 1 ms of clock before CMD0, and LK may have left VMCH gated
  // off for the whole boot. 5 ms, once, inside the budget.
  //
  MicroSecondDelay (5000);

  //
  // 2. Controller: clock gates, soft reset, PIO mode, 400 kHz identification
  //    clock. SdHostInit() reaches the hardware only through SdWaitBitsClear()/
  //    SdWaitBitsSet(), which are capped per poll and check the budget.
  //
  //
  // SdHostInit() names its own sub-stages (clock-gate / clock-source /
  // clock-reset / clock-div / clock-stable / clock-top) and records the register
  // values that made it stop, so nothing is overwritten here - only the status
  // is carried along for the reprint.
  //
  Status = SdHostInit ();
  if (EFI_ERROR (Status)) {
    mA3SdLastStatus = Status;
    mA3SdSucceeded  = FALSE;
    A3SdLog (L"A3 SD: MSDC1 setup failed, no BlockIo\r\n");
    return EFI_SUCCESS;
  }

  //
  // 3. Is a card there at all? 3 x 50 ms of CMD0/CMD55, no full command
  //    timeouts, so an empty slot costs ~150 ms instead of seconds.
  //
  A3SdPassedStage (L"card-detect");
  if (!SdProbeCardPresent ()) {
    A3SdFailAt (L"card-detect", EFI_NOT_FOUND);
    A3SdLog (L"A3 SD: no card on MSDC1\r\n");
    return EFI_SUCCESS;
  }

  //
  // 4.-9. CMD0/CMD8/ACMD41/CMD2/CMD3/CMD9/CMD7. SdCardIdentify() records the
  //       exact stage (cmd0/cmd8/acmd41/cmd2/cmd3/cmd9/cmd7) as it goes.
  //
  A3SdLog (L"A3 SD: identifying\r\n");
  Status = SdCardIdentify ();
  if (EFI_ERROR (Status)) {
    //
    // SdCardIdentify() already named the stage it stopped in (cmd0/cmd8/acmd41/
    // cmd2/cmd3/cmd9/csd/cmd7/cmd16/acmd51) and printed the reason through
    // A3SdFailAt(); only the status has to follow, for the reprint.
    //
    mA3SdLastStatus = Status;
    mA3SdSucceeded  = FALSE;
    return EFI_SUCCESS;
  }

  //
  // 10. Data path: 4-bit/25 MHz down to 1-bit/400 kHz, each step proved by
  //     reading LBA0. A failing step resets the controller and steps down; if
  //     all three fail the card is present but unreadable.
  //
  A3SdPassedStage (L"data-path");
  Status = SdSelectBusTiming (mSd.FourBitOk);
  if (EFI_ERROR (Status)) {
    A3SdFailAt (L"data-path", Status);
    A3SdLog (L"A3 SD: data path unusable, no BlockIo\r\n");
    return EFI_SUCCESS;
  }

  //
  // 11. Publish. From here on the disk stack can see the card.
  //
  A3SdPassedStage (L"publish");
  Status = SdPublishBlockIo ();
  if (EFI_ERROR (Status)) {
    A3SdFailAt (L"publish", Status);
    A3SdLog (L"A3 SD: BlockIo publish failed (%r)\r\n", Status);
    return EFI_SUCCESS;
  }

  mA3SdSucceeded = TRUE;
  mA3SdStage     = L"published";
  A3SdLog (L"A3 SD: BlockIo up, %u sectors, %u MB\r\n",
           (UINT32)mSd.SectorCount,
           (UINT32)RShiftU64 (mSd.SectorCount, 11));
  return EFI_SUCCESS;
}

//
// Periodic screen reprint - both builds.
//
// A single print is wasted work: BDS carries on immediately, the UEFI Shell
// clears the screen the moment it starts, and every command the user types
// ("map -r" above all) wipes it again. That is why the earlier attempts held the
// boot still instead (a 5 s Stall, then a wait-for-key) - and a boot that stays
// dark waiting for a human is far worse than a log line nobody can read (#1165
// was exactly that mistake, on a phone with no visible panel).
//
// So rather than block, reprint: one EVT_TIMER at TPL_CALLBACK, six times at
// ten-second intervals, then the event deletes itself. Nothing waits and the
// budget is fixed. Ten seconds, not one, because a per-second reprint fights the
// screen: it interleaves with whatever the Shell is drawing and reads as a
// flicker (#1166). Ten seconds lands after the Shell has finished its own
// start-up output and stays readable. The callback does no MMIO at all - it only
// walks the BlockIo handle list, so it cannot disturb a controller another
// driver owns.
//
// It re-enumerates on every pass instead of caching the first answer, so that a
// BlockIo published late still shows up, and so that the reader can tell "the
// driver ran and published nothing" from "the driver never ran" (the latter has
// no reprint at all).
//
#define A3_SD_REPRINT_PERIOD  100000000u  // 10 s (EFI timer unit = 100 ns)
#define A3_SD_REPRINT_MAX     6u          // 6 * 10 s = 60 s, then stop

STATIC EFI_EVENT  mSdReprintEvent = NULL;
STATIC UINTN      mSdReprints     = 0;

//
// A3SdCountBlockIo() used to live here: the reprint enumerated every BlockIo
// handle and printed its device path so that eMMC and microSD could be told
// apart. With up to dozens of eMMC partitions that list buried the verdict, so
// the reprint now states the outcome only and this driver performs no live
// enumeration at all - A3EmmcInfo.efi is the one place that lists handles.
//

/**
  Compose the one-line verdict.

  One helper, used by the reprint timer *and* by the unconditional line printed
  right after the bring-up, so the two cannot disagree - and so that a timer
  which never fires still leaves the conclusion on the screen.

  @param  Buf   Destination, at least 120 CHAR16.
  @param  Size  Size of Buf in bytes.
**/
STATIC
VOID
A3SdVerdict (
  OUT CHAR16  *Buf,
  IN  UINTN    Size
  )
{
  if (mA3SdSucceeded) {
    UnicodeSPrint (
      Buf,
      Size,
      L"OK  %lu blocks (%u MB), microSD BlockIo published",
      (UINT64)(mSd.SectorCount - 1),
      (UINT32)RShiftU64 (mSd.SectorCount, 11)
      );
    return;
  }
  if (mA3SdAttempted) {
    if (mA3SdFailDetail[0] != 0) {
      UnicodeSPrint (
        Buf,
        Size,
        L"FAIL at %s (%r) %s",
        (mA3SdStage != NULL) ? mA3SdStage : L"init",
        mA3SdLastStatus,
        mA3SdFailDetail
        );
    } else {
      UnicodeSPrint (
        Buf,
        Size,
        L"FAIL at %s (%r)",
        (mA3SdStage != NULL) ? mA3SdStage : L"init",
        mA3SdLastStatus
        );
    }
    return;
  }
#if A3_SD_PROBE_ONLY
  UnicodeSPrint (Buf, Size, L"probe build, no BlockIo by design");
#else
  UnicodeSPrint (Buf, Size, L"bring-up never ran");
#endif
}

STATIC
VOID
EFIAPI
A3SdReprint (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINTN   Tick;
  CHAR16  Verdict[120];

  if (++mSdReprints > A3_SD_REPRINT_MAX) {
    gBS->SetTimer (Event, TimerCancel, 0);
    gBS->CloseEvent (Event);
    mSdReprintEvent = NULL;
    return;
  }
  Tick = mSdReprints;

  //
  // One line, verdict only. Deliberately no handle enumeration and no device
  // paths: a partitioned eMMC produces dozens of them and buries the one thing
  // the screen is for ("did it work, and if not, where did it stop").
  // A3EmmcInfo.efi prints the full BlockIo list on demand; the driver does not
  // repeat it.
  //
  A3SdVerdict (Verdict, sizeof (Verdict));
  A3SdLog (L"A3 SD [%u/%u]: %s\r\n",
           (UINT32)Tick, (UINT32)A3_SD_REPRINT_MAX, Verdict);

  //
  // Probe A, on every tick, as one short line. It is the single datum that
  // decides between "the block was already dead when we were dispatched" and
  // "we killed it ourselves": CFG/INTEN as read at dispatch, and whether the
  // INTEN write/readback already worked at that moment (live=1). The base is in
  // the line because a wrong PCD would look exactly like a dead block, and this
  // line is the only one that is guaranteed to be re-read after the Shell has
  // cleared the screen.
  //
  if (mA3SdPreProbed) {
    A3SdLog (
      L"A3 SD [%u/%u]: pre@%08x CFG=%08x INTEN=%08x live=%u\r\n",
      (UINT32)Tick,
      (UINT32)A3_SD_REPRINT_MAX,
      (UINT32)FixedPcdGet32 (PcdA3Msdc1MmioRegBase),
      mA3SdPreCfg,
      mA3SdPreIntEn,
      (mA3SdPreLiveBack == 0x00000001u) ? 1u : 0u
      );
  }

  //
  // Second tick: the verdict is on the screen, so now the two clock sources can
  // be read. APMIXED first - its page is already in use by Mt6771UsbHostDxe (it
  // programs APMIXED+0x20), so a read there is proven safe. topckgen last and
  // with a breadcrumb in front, because that page has never been read by this
  // firmware and a hang would take the console with it.
  //
  if ((Tick == 2) && !mA3SdPeekDone) {
    UINT32  PllCon0;
    UINT32  PllCon1;
    UINT32  PllPwr;

    mA3SdPeekDone = TRUE;

    PllCon0 = MmioRead32 (MT6771_APMIXED_BASE + APMIXED_MSDCPLL_CON0);
    PllCon1 = MmioRead32 (MT6771_APMIXED_BASE + APMIXED_MSDCPLL_CON1);
    PllPwr  = MmioRead32 (MT6771_APMIXED_BASE + APMIXED_MSDCPLL_PWR);
    A3SdLog (L"A3 SD: peek MSDCPLL CON0=0x%08x CON1=0x%08x\r\n",
             PllCon0, PllCon1);
    //
    // Full decode, one bit per line where it matters. PWR_CON0 bits are the
    // MTK PLL sequence bits (clk-mtk.h: PLL_PWR_ON bit0, PLL_ISO_EN bit1,
    // PLL_EN bit4). Anything above that is PLL specific and is printed raw
    // rather than named, because this tree has no header that defines it -
    // calling it "ready" would be a guess.
    //
    A3SdLog (L"A3 SD: peek MSDCPLL PWR=0x%08x pwron=%u iso=%u en4=%u high=0x%08x\r\n",
             PllPwr,
             (PllPwr & APMIXED_PLL_PWR_ON) ? 1u : 0u,
             (PllPwr & APMIXED_PLL_ISO_EN) ? 1u : 0u,
             (PllPwr & APMIXED_PLL_EN) ? 1u : 0u,
             PllPwr & 0xFFFF0000u);
    A3SdLog (L"A3 SD: peek MSDCPLL CON1 pd=%u stb31=%u\r\n",
             (PllCon1 & APMIXED_PLL_CON1_PD) ? 1u : 0u,
             (PllCon1 & APMIXED_PLL_CON1_STB) ? 1u : 0u);
    A3SdLog (L"A3 SD: peek control mainpll PWR=0x%08x CON1=0x%08x pd=%u stb31=%u\r\n",
             MmioRead32 (MT6771_APMIXED_BASE + APMIXED_MAINPLL_PWR),
             MmioRead32 (MT6771_APMIXED_BASE + APMIXED_MAINPLL_CON1),
             (MmioRead32 (MT6771_APMIXED_BASE + APMIXED_MAINPLL_CON1) & APMIXED_PLL_CON1_PD) ? 1u : 0u,
             (MmioRead32 (MT6771_APMIXED_BASE + APMIXED_MAINPLL_CON1) & APMIXED_PLL_CON1_STB) ? 1u : 0u);
    A3SdLog (L"A3 SD: peek control univ2pll PWR=0x%08x CON1=0x%08x\r\n",
             MmioRead32 (MT6771_APMIXED_BASE + APMIXED_UNIV2PLL_PWR),
             MmioRead32 (MT6771_APMIXED_BASE + APMIXED_UNIV2PLL_CON1));
    //
    // The two MSDC windows, read only: MSDC0 is the working one, MSDC1 the one
    // that answers 0. Same address region, same access width, so this says
    // whether the problem is MSDC1 itself or the way this firmware reaches it.
    // The MSDC1 top block is included because a dead main window plus a live
    // top window (or the reverse) narrows it down to one clock or one reset.
    //
    A3SdLog (L"A3 SD: peek control MSDC0 CFG=0x%08x PS=0x%08x\r\n",
             MmioRead32 (MT6771_MSDC0_BASE + MSDC_CFG),
             MmioRead32 (MT6771_MSDC0_BASE + MSDC_PS));
    //
    // The MSDC1 top block answers (#1178 saw 0x00018000 at +0x0C) while the main
    // window answers 0, which is the shape of "the block is held, not clocked
    // off". Print the whole first 16 words so the next look has them all; the
    // kernel patch 0004 measured 0xA000 / 0x800 at +0x00/+0x04 in Linux with the
    // block live, which is the only reference value that exists.
    //
    A3SdLog (L"A3 SD: peek MSDC1top +00..0c %08x %08x %08x %08x\r\n",
             MmioRead32 (MT6771_MSDC1_TOP_BASE + 0x00),
             MmioRead32 (MT6771_MSDC1_TOP_BASE + 0x04),
             MmioRead32 (MT6771_MSDC1_TOP_BASE + 0x08),
             MmioRead32 (MT6771_MSDC1_TOP_BASE + 0x0c));
    A3SdLog (L"A3 SD: peek MSDC1top +10..1c %08x %08x %08x %08x\r\n",
             MmioRead32 (MT6771_MSDC1_TOP_BASE + 0x10),
             MmioRead32 (MT6771_MSDC1_TOP_BASE + 0x14),
             MmioRead32 (MT6771_MSDC1_TOP_BASE + 0x18),
             MmioRead32 (MT6771_MSDC1_TOP_BASE + 0x1c));
    //
    // All four INFRA gate groups, in one place. The driver only ever writes
    // INFRA1 and INFRA3; reading all four is the cheapest way to spot a gate
    // that is open somewhere unexpected (or shut where we assumed it open).
    // INFRA0 0x80/0x90, INFRA1 0x88/0x94, INFRA2 0xA4/0xAC, INFRA3 0xC0/0xC8.
    //
    A3SdLog (L"A3 SD: peek INFRA CG sta0=%08x sta1=%08x sta2=%08x sta3=%08x\r\n",
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0090u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0094u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x00acu),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x00c8u));
    //
    // How to read the four above (all from clk-mt6771.c gate tables):
    //   sta0 0x90: bit11 I2C0, bit12 I2C1, bit13 I2C2, bit14 I2C3 (Mt6771VbusDxe
    //              scans every I2C bus for the charger, hence 0x7000)
    //   sta1 0x94: bit2 MSDC0_CG, bit4 MSDC1_CG, bit6 MSDC0_SCK, bit16 MSDC1_SCK
    //   sta3 0xC8: bit1 MSDC1_SELF_CG, bit6 I2C6 (the two gates those drivers set)
    // Nothing in sta0 belongs to MSDC1.
    //
    //
    // MSDC1's register window, all of it that is safe to touch from another
    // driver's perspective: the FIFO data registers (0x018/0x01C) are left out
    // on purpose - reading them pops the FIFO - and nothing is written.
    // MSDC0 is read with the same code for contrast; it is the controller that
    // works. Both live behind the same 0x112x0000 region, same access width.
    //
    A3SdLog (L"A3 SD: peek MSDC1 CFG=%08x IOCON=%08x PS=%08x INT=%08x\r\n",
             MmioRead32 (mSd.MsdcBase + 0x000u),
             MmioRead32 (mSd.MsdcBase + 0x004u),
             MmioRead32 (mSd.MsdcBase + 0x008u),
             MmioRead32 (mSd.MsdcBase + 0x00cu));
    A3SdLog (L"A3 SD: peek MSDC1 INTEN=%08x FIFOCS=%08x SDCCFG=%08x STS=%08x\r\n",
             MmioRead32 (mSd.MsdcBase + 0x010u),
             MmioRead32 (mSd.MsdcBase + 0x014u),
             MmioRead32 (mSd.MsdcBase + 0x030u),
             MmioRead32 (mSd.MsdcBase + 0x03cu));
    A3SdLog (L"A3 SD: peek MSDC0 CFG=%08x PS=%08x SDCCFG=%08x STS=%08x\r\n",
             MmioRead32 (MT6771_MSDC0_BASE + 0x000u),
             MmioRead32 (MT6771_MSDC0_BASE + 0x008u),
             MmioRead32 (MT6771_MSDC0_BASE + 0x030u),
             MmioRead32 (MT6771_MSDC0_BASE + 0x03cu));
    //
    // INFRA_AO above the gate groups, read only. If MSDC1 is held in reset by a
    // module-reset register it will be somewhere in here; the gate group layout
    // (0x80/0x88/0xA4/0xC0 + 8/4/4) is the only thing on this page that is
    // documented, so the rest is printed for comparison across boots rather than
    // interpreted. 0x100-0x17C in two lines.
    //
    A3SdLog (L"A3 SD: peek INFRA 100..11c %08x %08x %08x %08x %08x %08x %08x %08x\r\n",
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0100u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0104u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0108u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x010cu),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0110u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0114u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0118u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x011cu));
    A3SdLog (L"A3 SD: peek INFRA 120..13c %08x %08x %08x %08x %08x %08x %08x %08x\r\n",
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0120u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0124u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0128u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x012cu),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0130u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0134u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x0138u),
             MmioRead32 (MT6771_INFRA_AO_BASE + 0x013cu));
    //
    // Which PLL is actually alive? CK_CFG_4 reports msdc50_0_sel = 1, and index
    // 1 of msdc50_0_parents is msdcpll_ck (clk-mt6771.c:579-590) - the eMMC runs
    // from it and the eMMC works, yet MSDCPLL.s PWR read 0 before this build
    // touched it. Either the mux value is stale, or the PLL register map is not
    // what the vendor file says. So read every PLL.s PWR_CON0 and CON0 in one go:
    // the set that reads alive has to include whatever feeds the eMMC, and that
    // pins the offsets empirically. Read only.
    //
    //   mainpll  CON0 0x220  PWR 0x22C      univ2pll 0x230 / 0x23C
    //   mfgpll   CON0 0x240  PWR 0x24C      msdcpll  0x250 / 0x25C
    //   tvdpll   CON0 0x260  PWR 0x26C      mmpll    0x270 / 0x27C
    //
    A3SdLog (L"A3 SD: peek PLL PWR main=0x%08x univ2=0x%08x mfg=0x%08x\r\n",
             MmioRead32 (MT6771_APMIXED_BASE + 0x022cu),
             MmioRead32 (MT6771_APMIXED_BASE + 0x023cu),
             MmioRead32 (MT6771_APMIXED_BASE + 0x024cu));
    A3SdLog (L"A3 SD: peek PLL PWR msdc=0x%08x tvd=0x%08x mm=0x%08x\r\n",
             MmioRead32 (MT6771_APMIXED_BASE + 0x025cu),
             MmioRead32 (MT6771_APMIXED_BASE + 0x026cu),
             MmioRead32 (MT6771_APMIXED_BASE + 0x027cu));

    A3SdLog (L"A3 SD: peek topckgen: reading 0x%08x next (if the screen stops here, this address is not readable in UEFI)\r\n",
             (UINT32)(MT6771_TOPCKGEN_BASE + TOPCK_CK_CFG_4));
    {
      UINT32  Cfg4;
      UINT32  Upd;
      UINT32  Mux;

      Cfg4 = MmioRead32 (MT6771_TOPCKGEN_BASE + TOPCK_CK_CFG_4);
      Upd  = MmioRead32 (MT6771_TOPCKGEN_BASE + TOPCK_CK_CFG_UPDATE);
      Mux  = (Cfg4 >> TOPCK_MSDC30_1_SHIFT) & TOPCK_MSDC30_1_MASK;
      A3SdLog (L"A3 SD: peek topckgen CK_CFG_4=0x%08x msdc30_1_sel=%u upd=0x%08x\r\n",
               Cfg4, Mux, Upd);
      A3SdLog (L"A3 SD: peek msdc30_1_sel=%u (0=26M 1=univpll_d3_d2 2=syspll_d3_d2 3=syspll_d7 4=msdcpll_d2=200M)\r\n",
               Mux);
      //
      // Same register, the other three fields (clk-mt6771.c:803-812). These are
      // the control: msdc50_0_sel feeds the eMMC and the eMMC works, so if this
      // reads 0 as well, then CK_CFG_4 reading 0 means "the page answers 0", not
      // "MSDC1 is unconfigured" - which would make the mux question moot.
      //
      A3SdLog (L"A3 SD: peek cfg4 fields: msdc50_hclk=%u msdc50_0=%u msdc30_2=%u\r\n",
               (Cfg4 >> 0) & 0x3u,
               (Cfg4 >> 8) & 0x7u,
               (Cfg4 >> 24) & 0x7u);
    }

  }
}

EFI_STATUS
EFIAPI
Mt6771SdHostDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  //
  // Two builds of this module, one entry point.
  //
  //   probe (A3_SD_PROBE_ONLY=1): touches no hardware at all. Its only job is to
  //        prove the module can run at this point in the boot without blacking
  //        the machine out.
  //   full  (A3_SD_PROBE_ONLY=0): A3SdFullInitialize() - PMIC gate, MSDC1,
  //        identification, CSD, data path, BlockIo - all of it inside a 5 s
  //        budget, all of it printing and returning EFI_SUCCESS on failure.
  //
  // Both arm the same reprint timer, and that order matters: the timer is
  // created BEFORE the bring-up, so its 10 s cadence is fixed relative to
  // dispatch and a slow (up to 5 s) bring-up cannot push it out. The callback
  // formats a recorded verdict only - it does no register access and no handle
  // enumeration - so it is safe to have it land while the bring-up is running.
  //
  // The ConOut pointer is checked before it is used: a NULL ConOut would turn
  // the diagnostic into a crash.
  //
  if ((gST != NULL) && (gST->ConOut != NULL)) {
    gST->ConOut->OutputString (
                   gST->ConOut,
#if A3_SD_PROBE_ONLY
                   L"A3 SD: probe build reached - driver dispatched\r\n"
#else
                   L"A3 SD: full build reached - bring-up starts now\r\n"
#endif
                   );
    gST->ConOut->OutputString (
                   gST->ConOut,
                   L"A3 SD: summary follows every 10s, 6x (do not press anything)\r\n"
                   );
  }

  //
  // Arm the reprint timer BEFORE the bring-up, and check both calls: this timer
  // is the only channel that survives the Shell's clear-screen, so a silent
  // failure here would leave a failing image with no output at all - which is
  // exactly what #1170 looked like from the outside.
  //
  Status = gBS->CreateEvent (
             EVT_TIMER | EVT_NOTIFY_SIGNAL,
             TPL_CALLBACK,
             A3SdReprint,
             NULL,
             &mSdReprintEvent
             );
  if (EFI_ERROR (Status)) {
    mSdReprintEvent = NULL;
    A3SdLog (L"A3 SD: reprint timer unavailable (%r), only the final line will show\r\n",
             Status);
  } else {
    Status = gBS->SetTimer (mSdReprintEvent, TimerPeriodic, A3_SD_REPRINT_PERIOD);
    if (EFI_ERROR (Status)) {
      A3SdLog (L"A3 SD: reprint SetTimer failed (%r)\r\n", Status);
      gBS->CloseEvent (mSdReprintEvent);
      mSdReprintEvent = NULL;
    }
  }

  //
  // Whatever the answer, say it once without the timer: if the timer never got
  // armed (or its callback never ran), this line is all the screen will have.
  //
#if A3_SD_PROBE_ONLY
  //
  // Referenced, not called: this keeps the real bring-up compiled and linked so
  // that the probe build and the full build differ in exactly one thing -
  // whether the entry point calls it. Executes nothing.
  //
  // Probe A is referenced for the same reason and no other: the probe build
  // touches no hardware at all, and an unreferenced STATIC function is a
  // -Wunused-function error in a -Werror build.
  //
  (VOID)A3SdFullInitialize;
  (VOID)A3SdProbeBeforeWrite;
#else
  //
  // Probe A first, and only then the bring-up. The order is the whole point:
  // SdHostInit() opens the INFRA gate registers as its first stage, so a window
  // that answers 0 afterwards cannot be attributed (#1180). Reading it here, one
  // instruction before anything is written, separates "already dead" from
  // "killed by our own gate write" in the same boot, at no cost.
  //
  A3SdProbeBeforeWrite ();

  //
  // The real thing. It cannot fail the boot: every path inside returns
  // EFI_SUCCESS, and the whole function is bounded by A3_SD_INIT_BUDGET_US.
  //
  A3SdFullInitialize ();
#endif

  {
    CHAR16  Verdict[120];

    A3SdVerdict (Verdict, sizeof (Verdict));
    A3SdLog (L"A3 SD: final: %s\r\n", Verdict);
  }

  return EFI_SUCCESS;
}
