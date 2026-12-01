/** @file
  OPPO A3 (MT6771) hardware keys as a UEFI keyboard.

  GRUB gets its input from the UEFI console. On this phone the only physical
  keys are volume up, volume down and power, so this driver turns them into
  Up / Down / Enter. It is firmware-only: Linux never sees it.

  Register offsets and bit positions below are taken verbatim from the vendor
  pin tables in the OPPO Android 8 kernel source (kernel-4.4,
  drivers/pinctrl/mediatek/pinctrl-mtk-mt6771.h, mtk_pin_info_*). The layout was
  cross-checked against GPIO 41, whose data-in location (offset 0x210, bit 9) is
  already proven by the working USB ID driver.

  Volume keys (vendor board DTS, quoted by the mainline a3-gpiokeys-dts.py):
      keypad,volume-up   = <&pio 20 0x00>;
      keypad,volume-down = <&pio 94 0x00>;
  and the vendor keypad driver reports them as

      input_report_key(..., KEY_VOLUMEUP, !gpio_get_value(gpio));

  so a line reading 0 means pressed.

  The power key is not a GPIO: it comes from the MT6357 PMIC, which this
  firmware already exposes through gMediaTekMT6357PmicProtocolGuid.

  Copyright (c) 2026, the edk2-mt6771 contributors.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>

#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiLib.h>

#include <Guid/ConsoleInDevice.h>
#include <Guid/GlobalVariable.h>
#include <Protocol/MtkGpio.h>

#include <Protocol/DevicePath.h>
#include <Protocol/MT6357Pmic.h>
#include <Protocol/MT6358Pmic.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>

#define A3_GPIO_BASE  0x10005000u

//
// The input-enable (IES) bit is NOT in the GPIO bank. It lives in the per-bank
// syscfg, selected by the ip_num field of the vendor pin tables:
//
//   A3-8.1-kernel-source drivers/pinctrl/mediatek/pinctrl-mtk-mt6771.h
//     mtk_pin_info_ies[]  pin 20 -> offset 0x000, bit 3, ip 2
//                         pin 94 -> offset 0x000, bit 2, ip 6
//   arch/arm64/boot/dts/mediatek/mt6771.dts
//     mediatek,pctl-regmap = <&syscfg_pctl_a>, <&syscfg_pctl_0>,
//                            <&syscfg_pctl_1>, ... <&syscfg_pctl_7>
//   so ip 2 = syscfg_pctl_1 = 0x11E80000 and ip 6 = syscfg_pctl_5 = 0x11D20000
//
// Writing both bits into 0x10005000 + 0x000 (the DIR register) enabled nothing,
// which is why the DIN reads never saw a key.
//
#define A3_IOCFG_IP2_BASE  0x11E80000u   /* syscfg_pctl_1, pin 20's bank */
#define A3_IOCFG_IP6_BASE  0x11D20000u   /* syscfg_pctl_5, pin 94's bank */
#define A3_IES_OFFSET      0x000u

//
// Pull-up. The vendor DT enables it explicitly for both keys:
//
//   volume_up_gpio_eint {
//           pins = <PINMUX_GPIO20__FUNC_GPIO20>;
//           slew-rate = <0>;        /* 0 = input */
//           bias-pull-up = <00>;
//           input-enable;
//   };
//
// and the per-pin tables say which scheme each pin uses
// (A3-8.1-kernel-source drivers/pinctrl/mediatek/pinctrl-mtk-mt6771.h):
//
//   pin 20 -> pin_pullen    { offset 0x060, bit 13, ip 2 }
//             pin_pullsel   { offset 0x080, bit 13, ip 2 }
//   pin 94 -> pin_pupd_r1r0 { offset 0x0C0, bit 12, width 3, ip 6 }
//
// pinctrl-mt6771.c: "HW value 0 for PU, HW value 1 for PD", so an R1R0 pull-up is
// the value 0. Leaving the lines to float was the other reason the keys never
// registered: a floating pad reads whatever the last charge on it was.
//
#define A3_PULLEN_OFFSET   0x060u
#define A3_PULLSEL_OFFSET  0x080u
#define A3_PUPD_R1R0_OFFSET 0x0C0u
#define VOL_UP_PULL_BIT    13u
#define VOL_DN_PUPD_SHIFT  12u
#define VOL_DN_PUPD_WIDTH  3u

// Pin numbers, from the vendor board DTS:
//   keypad,volume-up   = <&pio 20 0x00>;
//   keypad,volume-down = <&pio 94 0x00>;
#define VOL_UP_PIN    20u
#define VOL_DN_PIN    94u

//
// GPIO 20 (volume up): mode 0x320 bit 16 width 3, dir 0x000 bit 20,
// ies 0x000 bit 3, data-in 0x200 bit 20.
//
#define VOL_UP_MODE_REG   0x320u
#define VOL_UP_MODE_BIT   16u
#define VOL_UP_DIR_REG    0x000u
#define VOL_UP_DIR_BIT    20u
#define VOL_UP_IES_BIT    3u
#define VOL_UP_DIN_REG    0x200u
#define VOL_UP_DIN_BIT    20u

//
// GPIO 94 (volume down): mode 0x3b0 bit 24 width 3, dir 0x020 bit 30,
// ies 0x000 bit 2, data-in 0x220 bit 30.
//
#define VOL_DN_MODE_REG   0x3b0u
#define VOL_DN_MODE_BIT   24u
#define VOL_DN_DIR_REG    0x020u
#define VOL_DN_DIR_BIT    30u
#define VOL_DN_IES_BIT    2u
#define VOL_DN_DIN_REG    0x220u
#define VOL_DN_DIN_BIT    30u

#define A3_POLL_US        (20 * 1000)   // 20 ms
#define A3_DEBOUNCE_COUNT 2             // samples that must agree
#define A3_REPEAT_DELAY   25            // samples before the first repeat (500 ms)
#define A3_REPEAT_RATE    10            // samples between repeats (200 ms)

#define A3_KEY_NONE   0
#define A3_KEY_VOLUP  1
#define A3_KEY_VOLDN  2
#define A3_KEY_POWER  3

#define A3_QUEUE_LEN  16

//
// GRUB 2.12 does not read the console through SimpleTextInput. Its EFI terminal
// opens EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL on the console-in handle
// (grub-core/term/efi/console.c, grub_efi_console_input_init) and only falls
// back to ConIn->ReadKeyStroke when that open fails. ConSplitterDxe keeps two
// separate lists: a device that exposes only SimpleTextInput goes into
// TextInList, and ConSplitterTextInExReadKeyStrokeEx walks TextInExList only
// (MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitter.c,
// ConSplitterConInDriverBindingStart / ConSplitterTextInExReadKeyStrokeEx).
// So a SimpleTextInput-only instance is invisible to GRUB. Install both.
//
#define A3_MAX_KEY_NOTIFY  8

typedef struct {
  BOOLEAN                   Used;
  EFI_KEY_DATA              KeyData;
  EFI_KEY_NOTIFY_FUNCTION   Function;
} A3_KEY_NOTIFY;

//
// The pins are driven through the platform GPIO protocol rather than raw MMIO.
// The offsets here are only DIR/DOUT/DIN/MODE; the input-enable and pull
// registers are not described anywhere in this tree, and the previous raw access
// wrote an input-enable bit into the DIR register at bit 3/2, so the input buffer
// was never turned on for pin 20 or 94. Direction and mode come from the
// protocol's platform tables; pull is left exactly as the bootloader left it,
// because this SoC's pull table is empty (see A3KeysInitPins).
//
STATIC MTK_GPIO                         *mGpio;
STATIC EFI_EVENT                        mTimer;
STATIC EFI_EVENT                        mWaitForKey;
STATIC EFI_EVENT                        mWaitForKeyEx;
STATIC EFI_SIMPLE_TEXT_INPUT_PROTOCOL   mTextIn;
STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL mTextInEx;
STATIC A3_KEY_NOTIFY                    mKeyNotify[A3_MAX_KEY_NOTIFY];
typedef
VOID
(EFIAPI *A3_POWER_DEBOUNCE)(
  OUT BOOLEAN *IsPressed
  );

STATIC A3_POWER_DEBOUNCE  mPowerDebounce;

/**
  Resolve the PMIC key protocol.

  MT6358PmicDxe is a DXE driver like this one, so its protocol may not exist yet
  when we initialise. Look it up lazily instead of giving up at start-up.
**/
STATIC
VOID
A3KeysResolvePmic (
  VOID
  )
{
  EFI_STATUS   Status;
  MT6358_PMIC  *Pmic6358 = NULL;
  MT6357_PMIC  *Pmic6357 = NULL;

  if (mPowerDebounce != NULL) {
    return;
  }

  Status = gBS->LocateProtocol (&gMediaTekMT6358PmicProtocolGuid, NULL, (VOID **)&Pmic6358);
  if (!EFI_ERROR (Status) && (Pmic6358 != NULL) && (Pmic6358->PowerButtonDebounce != NULL)) {
    mPowerDebounce = Pmic6358->PowerButtonDebounce;
    DEBUG ((DEBUG_INFO, "A3Keys: power key via MT6358\n"));
    return;
  }

  Status = gBS->LocateProtocol (&gMediaTekMT6357PmicProtocolGuid, NULL, (VOID **)&Pmic6357);
  if (!EFI_ERROR (Status) && (Pmic6357 != NULL) && (Pmic6357->PowerButtonDebounce != NULL)) {
    mPowerDebounce = Pmic6357->PowerButtonDebounce;
    DEBUG ((DEBUG_INFO, "A3Keys: power key via MT6357\n"));
  }
}
STATIC UINT8                            mQueue[A3_QUEUE_LEN];
STATIC UINTN                            mQueueHead;
STATIC UINTN                            mQueueTail;

STATIC UINTN  mRawState    = A3_KEY_NONE;
STATIC UINTN  mStableCount;
STATIC UINTN  mStableKey   = A3_KEY_NONE;
STATIC UINTN  mHoldSamples;
STATIC BOOLEAN mRepeatArmed;
STATIC UINTN   mPinReassertCount;

STATIC
VOID
A3KeysInitPins (
  VOID
  );

STATIC
VOID
A3KeysReportLevels (
  VOID
  );

//
// A device path is required so ConSplitter picks the instance up.
//
STATIC EFI_GUID  mA3KeysGuid = { 0x8f3c2b91, 0x4e57, 0x4a11, { 0x9e, 0x21, 0x6b, 0x9d, 0x11, 0x2a, 0x33, 0x77 } };

typedef struct {
  VENDOR_DEVICE_PATH        Vendor;
  EFI_DEVICE_PATH_PROTOCOL  End;
} A3_KEYS_DEVICE_PATH;

STATIC A3_KEYS_DEVICE_PATH  mDevicePath = {
  { { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH), 0 } },
    { 0x8f3c2b91, 0x4e57, 0x4a11, { 0x9e, 0x21, 0x6b, 0x9d, 0x11, 0x2a, 0x33, 0x77 } } },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};



STATIC
UINTN
SampleKeys (
  VOID
  )
{
  BOOLEAN  Power = FALSE;

  //
  // Volume keys first: they are direct GPIOs.
  //
  if (mGpio != NULL) {
    BOOLEAN  Level;

    Level = TRUE;
    mGpio->Get (VOL_UP_PIN, &Level);
    if (!Level) {
      return A3_KEY_VOLUP;
    }

    Level = TRUE;
    mGpio->Get (VOL_DN_PIN, &Level);
    if (!Level) {
      return A3_KEY_VOLDN;
    }
  }

  if (mPowerDebounce == NULL) {
    A3KeysResolvePmic ();
  }
  if (mPowerDebounce != NULL) {
    mPowerDebounce (&Power);
    if (Power) {
      return A3_KEY_POWER;
    }
  }
  return A3_KEY_NONE;
}

STATIC
VOID
A3KeyToInputKey (
  IN  UINT8          Key,
  OUT EFI_INPUT_KEY  *InputKey
  )
{
  InputKey->UnicodeChar = CHAR_NULL;
  InputKey->ScanCode    = SCAN_NULL;

  switch (Key) {
    case A3_KEY_VOLUP:
      InputKey->ScanCode = SCAN_UP;
      break;
    case A3_KEY_VOLDN:
      InputKey->ScanCode = SCAN_DOWN;
      break;
    case A3_KEY_POWER:
      //
      // Enter: GRUB accepts either the scan code or the carriage return.
      //
      InputKey->ScanCode    = SCAN_NULL;
      InputKey->UnicodeChar = CHAR_CARRIAGE_RETURN;
      break;
    default:
      break;
  }
}

STATIC
VOID
A3KeysDispatchNotify (
  IN UINT8  Key
  )
{
  EFI_KEY_DATA  Data;
  UINTN         Index;

  ZeroMem (&Data, sizeof (Data));
  A3KeyToInputKey (Key, &Data.Key);

  for (Index = 0; Index < A3_MAX_KEY_NOTIFY; Index++) {
    if (!mKeyNotify[Index].Used) {
      continue;
    }
    //
    // A zero ScanCode or UnicodeChar in the registration means "any", which is
    // how the UEFI spec defines a wildcard registration.
    //
    if ((mKeyNotify[Index].KeyData.Key.ScanCode != SCAN_NULL) &&
        (mKeyNotify[Index].KeyData.Key.ScanCode != Data.Key.ScanCode))
    {
      continue;
    }
    if ((mKeyNotify[Index].KeyData.Key.UnicodeChar != CHAR_NULL) &&
        (mKeyNotify[Index].KeyData.Key.UnicodeChar != Data.Key.UnicodeChar))
    {
      continue;
    }
    mKeyNotify[Index].Function (&Data);
  }
}

STATIC
VOID
Enqueue (
  IN UINT8  Key
  )
{
  UINTN  Next = (mQueueHead + 1) % A3_QUEUE_LEN;

  if (Next == mQueueTail) {
    return;  // full: drop, the console is not reading fast enough
  }
  mQueue[mQueueHead] = Key;
  mQueueHead         = Next;
  if (mWaitForKey != NULL) {
    gBS->SignalEvent (mWaitForKey);
  }
  if (mWaitForKeyEx != NULL) {
    gBS->SignalEvent (mWaitForKeyEx);
  }
  A3KeysDispatchNotify (Key);
}

STATIC
VOID
EFIAPI
A3KeysPoll (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINTN  Raw;

  //
  // Another driver may reconfigure these pins; re-assert GPIO-input mode about
  // once a second so the keys cannot silently stop working.
  //
  if (++mPinReassertCount >= 50) {
    mPinReassertCount = 0;
    A3KeysInitPins ();
  }

  Raw = SampleKeys ();

  if (Raw == mRawState) {
    if (mStableCount < A3_DEBOUNCE_COUNT) {
      mStableCount++;
    }
  } else {
    mRawState    = Raw;
    mStableCount = 0;
    mHoldSamples = 0;
    mRepeatArmed = FALSE;
    return;
  }

  if (mStableCount < A3_DEBOUNCE_COUNT) {
    return;
  }

  if (Raw != A3_KEY_NONE) {
    if (Raw != mStableKey) {
      //
      // fresh press: deliver immediately, then auto-repeat while held
      //
      mStableKey   = Raw;
      mHoldSamples = 0;
      mRepeatArmed = TRUE;
      Enqueue ((UINT8)Raw);
      return;
    }

    if (mRepeatArmed) {
      mHoldSamples++;
      if (mHoldSamples == A3_REPEAT_DELAY) {
        mHoldSamples = 0;
        Enqueue ((UINT8)Raw);
      } else if (mHoldSamples > A3_REPEAT_DELAY && (mHoldSamples % A3_REPEAT_RATE) == 0) {
        Enqueue ((UINT8)Raw);
      }
    }
    return;
  }

  mStableKey   = A3_KEY_NONE;
  mRepeatArmed = FALSE;
  mHoldSamples = 0;
}

STATIC
VOID
A3KeysResetQueue (
  VOID
  )
{
  mQueueHead   = 0;
  mQueueTail   = 0;
  mStableKey   = A3_KEY_NONE;
  mRepeatArmed = FALSE;
  mHoldSamples = 0;
}

STATIC
EFI_STATUS
EFIAPI
A3KeysReset (
  IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  IN BOOLEAN                         ExtendedVerification
  )
{
  A3KeysResetQueue ();
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
A3KeysReadKeyStroke (
  IN  EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  OUT EFI_INPUT_KEY                   *Key
  )
{
  UINT8  K;

  if (mQueueTail == mQueueHead) {
    //
    // CheckEvent() also resets the event to the non-signalled state, which keeps
    // the console from spinning on a stale WaitForKey.
    //
    if (mWaitForKey != NULL) {
      gBS->CheckEvent (mWaitForKey);
    }
    return EFI_NOT_READY;
  }
  K          = mQueue[mQueueTail];
  mQueueTail = (mQueueTail + 1) % A3_QUEUE_LEN;
  /*
    Report here, not from the polling timer. EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL is a
    boot-services console interface and may only be used at TPL_APPLICATION; the timer
    runs at TPL_CALLBACK, and writing ConOut from there hung the firmware. This path is
    called by the console consumer, so it is at TPL_APPLICATION.
  */
  A3KeysReportLevels ();

  A3KeyToInputKey (K, Key);
  if ((Key->ScanCode == SCAN_NULL) && (Key->UnicodeChar == CHAR_NULL)) {
    return EFI_NOT_READY;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
A3KeysResetEx (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN BOOLEAN                            ExtendedVerification
  )
{
  A3KeysResetQueue ();
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
A3KeysReadKeyStrokeEx (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  OUT EFI_KEY_DATA                       *KeyData
  )
{
  UINT8  K;

  if (KeyData == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (mQueueTail == mQueueHead) {
    if (mWaitForKeyEx != NULL) {
      gBS->CheckEvent (mWaitForKeyEx);
    }
    ZeroMem (KeyData, sizeof (*KeyData));
    return EFI_NOT_READY;
  }

  K          = mQueue[mQueueTail];
  mQueueTail = (mQueueTail + 1) % A3_QUEUE_LEN;
  /*
    Report here, not from the polling timer. EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL is a
    boot-services console interface and may only be used at TPL_APPLICATION; the timer
    runs at TPL_CALLBACK, and writing ConOut from there hung the firmware. This path is
    called by the console consumer, so it is at TPL_APPLICATION.
  */
  A3KeysReportLevels ();

  ZeroMem (KeyData, sizeof (*KeyData));
  A3KeyToInputKey (K, &KeyData->Key);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
A3KeysSetState (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN EFI_KEY_TOGGLE_STATE               *KeyToggleState
  )
{
  if (KeyToggleState == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  //
  // There are no LEDs or toggle keys to drive. Report success rather than
  // EFI_UNSUPPORTED: ConSplitterTextInSetState returns the first child error it
  // sees, so failing here would make the whole console report a failure.
  //
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
A3KeysRegisterKeyNotify (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN  EFI_KEY_DATA                       *KeyData,
  IN  EFI_KEY_NOTIFY_FUNCTION            KeyNotificationFunction,
  OUT VOID                               **NotifyHandle
  )
{
  UINTN  Index;

  if ((KeyData == NULL) || (KeyNotificationFunction == NULL) || (NotifyHandle == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  for (Index = 0; Index < A3_MAX_KEY_NOTIFY; Index++) {
    if (!mKeyNotify[Index].Used) {
      mKeyNotify[Index].Used     = TRUE;
      mKeyNotify[Index].Function = KeyNotificationFunction;
      CopyMem (&mKeyNotify[Index].KeyData, KeyData, sizeof (*KeyData));
      *NotifyHandle = &mKeyNotify[Index];
      return EFI_SUCCESS;
    }
  }

  //
  // ConSplitterTextInExAddDevice re-registers every aggregate notification on a
  // newly arrived device and drops the device if one of them fails, so running
  // out of slots here would silently hide the keys. Eight is well above the
  // number of hotkeys this firmware registers.
  //
  return EFI_OUT_OF_RESOURCES;
}

STATIC
EFI_STATUS
EFIAPI
A3KeysUnregisterKeyNotify (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN VOID                               *NotificationHandle
  )
{
  UINTN  Index;

  if (NotificationHandle == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  for (Index = 0; Index < A3_MAX_KEY_NOTIFY; Index++) {
    if (mKeyNotify[Index].Used && (&mKeyNotify[Index] == NotificationHandle)) {
      mKeyNotify[Index].Used     = FALSE;
      mKeyNotify[Index].Function = NULL;
      return EFI_SUCCESS;
    }
  }

  return EFI_INVALID_PARAMETER;
}

/**
  Put the three keys into GPIO-input mode with the input buffer enabled.

  MODE = 0 selects function 0 (GPIO) for the pin, DIR = 1 selects input, IES
  enables the input buffer. Pull configuration is left untouched: the board has
  external pull-ups and the vendor driver reads the line as-is.
**/
STATIC
VOID
A3KeysInitPins (
  VOID
  )
{
  UINT32  Pins[2];
  UINTN   i;

  if (mGpio == NULL) {
    return;
  }

  Pins[0] = VOL_UP_PIN;
  Pins[1] = VOL_DN_PIN;

  for (i = 0; i < 2; i++) {
    mGpio->SetMode (Pins[i], GPIO_MODE_MAIN_FUNCTION);
    mGpio->SetDir  (Pins[i], TRUE);          // TRUE = input
    //
    // No SetPupd here: this SoC's MTK_GPIO_PUPD_TABLE is empty
    // (MtkGpioImplLib.c:19) and the board pulls these lines up externally, so
    // the vendor keypad driver reads the level as-is and reports a press on 0.
    //
  }

  //
  // Enable the input buffer for both pins. Without IES the pad never samples the
  // line and DIN reads as a constant.
  //
  MmioOr32 (A3_IOCFG_IP2_BASE + A3_IES_OFFSET, (UINT32)(1u << VOL_UP_IES_BIT));
  MmioOr32 (A3_IOCFG_IP6_BASE + A3_IES_OFFSET, (UINT32)(1u << VOL_DN_IES_BIT));

  //
  // Pull both lines up, as the vendor DT does. Pin 20 uses the pull-enable plus
  // pull-select pair (select = 1 means up); pin 94 uses the R1R0 field, where 0 is
  // the pull-up encoding.
  //
  MmioOr32 (A3_IOCFG_IP2_BASE + A3_PULLEN_OFFSET,  (UINT32)(1u << VOL_UP_PULL_BIT));
  MmioOr32 (A3_IOCFG_IP2_BASE + A3_PULLSEL_OFFSET, (UINT32)(1u << VOL_UP_PULL_BIT));
  MmioAnd32 (
    A3_IOCFG_IP6_BASE + A3_PUPD_R1R0_OFFSET,
    ~(UINT32)(((1u << VOL_DN_PUPD_WIDTH) - 1) << VOL_DN_PUPD_SHIFT)
    );
}

STATIC
VOID
EFIAPI
A3KeysWaitNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  //
  // Nothing to do: the event is signalled when a key is queued, and
  // CheckEvent() in ReadKeyStroke clears it again once the queue is drained.
  //
}

/**
  Print the level of both volume lines once, at start-up.

  This build is RELEASE, so every DEBUG() in this file is compiled out. Without
  a line on the console there is no way to tell "the pad never got configured"
  (both lines read 0 all the time) from "the keys work but the console does not
  aggregate them" (lines toggle, nothing happens in the menu).
**/
STATIC
VOID
A3KeysReportLevels (
  VOID
  )
{
  BOOLEAN  Up;
  BOOLEAN  Down;
  CHAR16   Buf[96];

  if ((gST == NULL) || (gST->ConOut == NULL) || (mGpio == NULL)) {
    return;
  }

  Up   = TRUE;
  Down = TRUE;
  mGpio->Get (VOL_UP_PIN, &Up);
  mGpio->Get (VOL_DN_PIN, &Down);

  UnicodeSPrint (Buf, sizeof (Buf), L"A3Keys: volup=%d voldn=%d (1 = released)\r\n", (UINTN)Up, (UINTN)Down);
  gST->ConOut->OutputString (gST->ConOut, Buf);
}

/**
  Report whether this device's path really ended up in the ConIn variable.

  ConPlatformDxe only installs gEfiConsoleInDeviceGuid when the device path is
  already listed in ConIn, and ConSplitterDxe only aggregates handles carrying that
  GUID. Printing the answer here turns "the keys do not work" into either "ConIn was
  not updated" or "ConIn is fine, look further up", without needing a serial console.
**/
STATIC
VOID
A3KeysReportConIn (
  VOID
  )
{
  EFI_STATUS  Status;
  UINTN       Size;
  UINTN       Offset;
  UINT8       *Buffer;
  UINT8       *Dp;
  UINTN       DpSize;
  BOOLEAN     Found;
  CHAR16      Buf[96];

  if ((gST == NULL) || (gST->ConOut == NULL)) {
    return;
  }

  Dp     = (UINT8 *)&mDevicePath;
  DpSize = GetDevicePathSize ((EFI_DEVICE_PATH_PROTOCOL *)&mDevicePath);
  Found  = FALSE;

  Size   = 0;
  Status = gRT->GetVariable (L"ConIn", &gEfiGlobalVariableGuid, NULL, &Size, NULL);
  if (Status == EFI_BUFFER_TOO_SMALL) {
    Buffer = AllocatePool (Size);
    if (Buffer != NULL) {
      Status = gRT->GetVariable (L"ConIn", &gEfiGlobalVariableGuid, NULL, &Size, Buffer);
      if (!EFI_ERROR (Status)) {
        for (Offset = 0; Offset + DpSize <= Size; Offset++) {
          if (CompareMem (Buffer + Offset, Dp, DpSize) == 0) {
            Found = TRUE;
            break;
          }
        }
      }
      FreePool (Buffer);
    }
  }

  UnicodeSPrint (Buf, sizeof (Buf), L"A3Keys: ConIn %s\r\n",
                 Found ? L"ok" : L"MISSING");
  gST->ConOut->OutputString (gST->ConOut, Buf);
}

EFI_STATUS
EFIAPI
A3KeysInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  Handle;

  Status = gBS->LocateProtocol (&gMtkGpioProtocolGuid, NULL, (VOID **)&mGpio);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "A3Keys: MTK GPIO protocol not available: %r\n", Status));
    return Status;
  }

  A3KeysInitPins ();

  mPowerDebounce = NULL;
  A3KeysResolvePmic ();

  mTextIn.Reset         = A3KeysReset;
  mTextIn.ReadKeyStroke = A3KeysReadKeyStroke;

  Status = gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, A3KeysWaitNotify, NULL, &mWaitForKey);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  mTextIn.WaitForKey = mWaitForKey;

  //
  // The Ex instance is what GRUB actually reads. It shares the same queue and
  // its own wait event; ConSplitter checks that event when it adds the device
  // (ConSplitterTextInExAddDevice -> gBS->CheckEvent (TextInEx->WaitForKeyEx)).
  //
  mTextInEx.Reset               = A3KeysResetEx;
  mTextInEx.ReadKeyStrokeEx     = A3KeysReadKeyStrokeEx;
  mTextInEx.SetState            = A3KeysSetState;
  mTextInEx.RegisterKeyNotify   = A3KeysRegisterKeyNotify;
  mTextInEx.UnregisterKeyNotify = A3KeysUnregisterKeyNotify;

  Status = gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, A3KeysWaitNotify, NULL, &mWaitForKeyEx);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  mTextInEx.WaitForKeyEx = mWaitForKeyEx;

  //
  // List this device in the ConIn variable before the text protocols appear.
  //
  // ConPlatformDxe (a3.fdf:113) only installs gEfiConsoleInDeviceGuid on a handle
  // whose device path is already present in ConIn, and ConSplitterDxe (:114) only
  // aggregates handles carrying that GUID:
  //
  //   ConPlatformTextInDriverBindingStart():
  //     Status = ConSplitterUpdateDeviceVariable (L"ConIn", DevicePath, Check);
  //     if (!EFI_ERROR (Status)) {
  //       gBS->InstallMultipleProtocolInterfaces (&ControllerHandle,
  //              &gEfiConsoleInDeviceGuid, NULL, NULL);
  //     } else {
  //       gBS->CloseProtocol (...);   // not in ConIn: never aggregated
  //     }
  //
  // A console device nobody lists in ConIn is therefore invisible to the console
  // stack. That is why GRUB, which reads the aggregated SimpleTextInputEx, saw no
  // keys even though this driver was running and its pins read correctly.
  //
  // edk2-msm8998 does the same thing from PlatformBootManagerLib with
  // EfiBootManagerUpdateConsoleVariable (ConIn, ...).
  //
  EfiBootManagerUpdateConsoleVariable (
    ConIn,
    (EFI_DEVICE_PATH_PROTOCOL *)&mDevicePath,
    NULL
    );
  A3KeysReportConIn ();

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiDevicePathProtocolGuid,
                  &mDevicePath,
                  &gEfiSimpleTextInProtocolGuid,
                  &mTextIn,
                  &gEfiSimpleTextInputExProtocolGuid,
                  &mTextInEx,
                  //
                  // Mark the handle as a console-in device ourselves.
                  //
                  // ConSplitterDxe's ConSplitterStart() opens this GUID BY_DRIVER on the
                  // controller and returns early when the handle does not carry it, so
                  // without it the device never joins TextInList/TextInExList and the
                  // aggregated console GRUB reads contains no keys. ConPlatformDxe is
                  // what normally installs the GUID, but only for device paths already
                  // listed in ConIn - one more thing to depend on that we do not need.
                  //
                  &gEfiConsoleInDeviceGuid,
                  NULL,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  A3KeysReportLevels ();

  Status = gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, A3KeysPoll, NULL, &mTimer);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  gBS->SetTimer (mTimer, TimerPeriodic, A3_POLL_US);

  DEBUG ((DEBUG_INFO, "A3Keys: volume up/down = Up/Down, power = Enter\n"));
  return EFI_SUCCESS;
}
