#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
//
// [port] This tree's EDK2 does not carry BaseBitmapLib, so the three operations this file needs
// are done locally. They are one-liners on a UINT64 array, which is exactly what the
// library's BITMAP_NUM_WORDS/BitmapSet/BitmapClear/BitmapTest expand to.
//
#define A3_BITMAP_NUM_WORDS(x)  (((x) + 63) / 64)
#define A3_BitmapSet(b, v)      ((b)[(v) / 64] |= (1ULL << ((v) % 64)))
#define A3_BitmapClear(b, v)    ((b)[(v) / 64] &= ~(1ULL << ((v) % 64)))
#define A3_BitmapTest(b, v)     ((((b)[(v) / 64]) >> ((v) % 64)) & 1ULL)
#include <Library/KeypadDeviceImplLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/DebugLib.h>
#include <Protocol/MtkGpio.h>
#include <Protocol/MT6358Pmic.h>
#include <Protocol/KeypadDevice.h>

typedef enum {
  KEY_DEVICE_TYPE_UNKNOWN,
  KEY_DEVICE_TYPE_LEGACY,
  KEY_DEVICE_TYPE_PMIC
} KEY_DEVICE_TYPE;

typedef struct {
  KEY_CONTEXT     EfiKeyContext;
  BOOLEAN         IsValid;
  KEY_DEVICE_TYPE DeviceType;
  UINT32   Gpio;
  UINT32   Button;
  BOOLEAN ActiveLow;
} KEY_CONTEXT_PRIVATE;

MTK_GPIO *MtkGpio;
MT6358_PMIC *MtkPmic;

UINT64 gBitmapScanCodes[A3_BITMAP_NUM_WORDS(0x18)]    = {0};
UINT64 gBitmapUnicodeChars[A3_BITMAP_NUM_WORDS(0x7f)] = {0};


EFI_KEY_DATA gKeyDataPowerDown = {.Key = {
                                      .UnicodeChar = (CHAR16)'s',
                                  }};

EFI_KEY_DATA gKeyDataPowerUp = {.Key = {
                                    .UnicodeChar = (CHAR16)'e',
                                }};

EFI_KEY_DATA gKeyDataPowerLongpress = {.Key = {
                                           .UnicodeChar = (CHAR16)' ',
                                       }};


#define MS2NS(ms) (((UINT64)(ms)) * 1000000ULL)

STATIC inline VOID
KeySetState(UINT16 ScanCode, CHAR16 UnicodeChar, BOOLEAN Value)
{
  if (ScanCode && ScanCode < 0x18) {
    if (Value)
      A3_BitmapSet(gBitmapScanCodes, ScanCode);
    else
      A3_BitmapClear(gBitmapScanCodes, ScanCode);
  }

  if (UnicodeChar && UnicodeChar < 0x7f) {
    if (Value)
      A3_BitmapSet(gBitmapUnicodeChars, ScanCode);
    else
      A3_BitmapClear(gBitmapUnicodeChars, ScanCode);
  }
}

STATIC inline BOOLEAN KeyGetState(UINT16 ScanCode, CHAR16 UnicodeChar)
{
  if (ScanCode && ScanCode < 0x18) {
    if (!A3_BitmapTest(gBitmapScanCodes, ScanCode))
      return FALSE;
  }

  if (UnicodeChar && UnicodeChar < 0x7f) {
    if (!A3_BitmapTest(gBitmapUnicodeChars, ScanCode))
      return FALSE;
  }

  return TRUE;
}

STATIC inline VOID LibKeyInitializeKeyContext(KEY_CONTEXT *Context)
{
  SetMem(&Context->KeyData, sizeof(Context->KeyData), 0);
  Context->Time      = 0;
  Context->State     = KEYSTATE_RELEASED;
  Context->Repeat    = FALSE;
  Context->Longpress = FALSE;
}

STATIC inline VOID LibKeyUpdateKeyStatus(
    KEY_CONTEXT *Context, KEYPAD_RETURN_API *KeypadReturnApi, BOOLEAN IsPressed,
    UINT64 Delta)
{
  // keep track of the actual state
  KeySetState(
      Context->KeyData.Key.ScanCode, Context->KeyData.Key.UnicodeChar,
      IsPressed);

  // update key time
  Context->Time += Delta;

  switch (Context->State) {
  case KEYSTATE_RELEASED:
    if (IsPressed) {
      // change to pressed
      Context->Time  = 0;
      Context->State = KEYSTATE_PRESSED;
    }
    break;

  case KEYSTATE_PRESSED:
    if (IsPressed) {
      // keyrepeat
      if (Context->Repeat && Context->Time >= MS2NS(200)) {
        KeypadReturnApi->PushEfikeyBufTail(KeypadReturnApi, &Context->KeyData);
        Context->Time   = 0;
        Context->Repeat = TRUE;
      }

      else if (!Context->Longpress && Context->Time >= MS2NS(500)) {
        // POWER, handle key combos
        if (Context->KeyData.Key.UnicodeChar == CHAR_CARRIAGE_RETURN) {
          if (KeyGetState(SCAN_DOWN, 0)) {
            // report 's'
            KeypadReturnApi->PushEfikeyBufTail(
                KeypadReturnApi, &gKeyDataPowerDown);
          }
          else if (KeyGetState(SCAN_UP, 0)) {
            // report 'e'
            KeypadReturnApi->PushEfikeyBufTail(
                KeypadReturnApi, &gKeyDataPowerUp);
          }
          else {
            // report spacebar
            KeypadReturnApi->PushEfikeyBufTail(
                KeypadReturnApi, &gKeyDataPowerLongpress);
          }
        }

        // post first keyrepeat event
        else {
          // only start keyrepeat if we're not doing a combo
          if (!KeyGetState(0, CHAR_CARRIAGE_RETURN)) {
            KeypadReturnApi->PushEfikeyBufTail(
                KeypadReturnApi, &Context->KeyData);
            Context->Time   = 0;
            Context->Repeat = TRUE;
          }
        }

        Context->Longpress = TRUE;
      }
    }

    else {
      if (!Context->Longpress) {
        // we supressed down, so report it now
        KeypadReturnApi->PushEfikeyBufTail(KeypadReturnApi, &Context->KeyData);
        Context->State = KEYSTATE_LONGPRESS_RELEASE;
      }

      else if (Context->Time >= MS2NS(10)) {
        // we reported another key already
        Context->Time      = 0;
        Context->Repeat    = FALSE;
        Context->Longpress = FALSE;
        Context->State     = KEYSTATE_RELEASED;
      }
    }
    break;

  case KEYSTATE_LONGPRESS_RELEASE:
    // change to released
    Context->Time      = 0;
    Context->Repeat    = FALSE;
    Context->Longpress = FALSE;
    Context->State     = KEYSTATE_RELEASED;
    break;

  default:
    ASSERT(FALSE);
    break;
  }
}

STATIC KEY_CONTEXT_PRIVATE KeyContextVolumeDown;
STATIC KEY_CONTEXT_PRIVATE KeyContextVolumeUp;
STATIC KEY_CONTEXT_PRIVATE KeyContextPower;

STATIC KEY_CONTEXT_PRIVATE *KeyList[] = { &KeyContextVolumeDown, &KeyContextVolumeUp, &KeyContextPower };

STATIC
VOID KeypadInitializeKeyContextPrivate(KEY_CONTEXT_PRIVATE *Context)
{
  Context->IsValid     = FALSE;
  Context->Gpio        = 0;
  Context->DeviceType  = KEY_DEVICE_TYPE_UNKNOWN;
  Context->ActiveLow   = FALSE;
}

STATIC
KEY_CONTEXT_PRIVATE *KeypadKeyCodeToKeyContext(UINT32 KeyCode)
{
  if (KeyCode == 114)
    return &KeyContextVolumeDown;
  else if (KeyCode == 115)
    return &KeyContextVolumeUp;
  else if (KeyCode == 116)
    return &KeyContextPower;
  else
    return NULL;
}

//
// [port] Pads for the two volume keys, from the vendor LK device tree.
// A3KeysDxe used to configure them; that driver is out of the image now, so this library is the only
// thing left that touches the pads. The mode/direction pair is repeated (measured display-safe); the
// IOCFG pull and input-enable writes are not, since those are the black-screen suspect.
//
//
// [port] Raw sampling trace, so the pads can be checked without a serial console.
//
// The firmware is RELEASE: DEBUG() does not exist, and the only way to tell whether a key is
// being seen - and with which polarity - is to record what was read and leave it where Linux can
// read it back. Three bytes, rewritten about once a second while the driver polls:
//
//   od -An -t x1 /sys/firmware/efi/efivars/A3KeypadRaw-<guid>
//
//   byte 0  last raw level seen on GPIO 20 (volume up)
//   byte 1  last raw level seen on GPIO 94 (volume down)
//   byte 2  bit0: power button ever seen pressed, bit1: GPIO read failed
//
STATIC CONST EFI_GUID mA3KeypadVarGuid = {
  0x2b7d5c11, 0x9e42, 0x4b83, { 0xa1, 0x57, 0x3c, 0x0e, 0x96, 0x24, 0x5f, 0x8a }
};

STATIC UINT8  mA3RawVolUp;
STATIC UINT8  mA3RawVolDown;
STATIC UINT8  mA3RawPower;
STATIC UINT32 mA3PollCount;
// Latch bits: which pads have ever been seen low, so a press is not lost between samples.
//   bit1 = GPIO 20 ever low, bit2 = GPIO 94 ever low
STATIC UINT8  mA3Seen;
// Set whenever the sampled state changes, so a press is written out at once instead of
// waiting for the throttle. Also counts calls, which is how we tell "never called" from
// "called but the write failed".
STATIC BOOLEAN mA3RawDirty = TRUE;

STATIC
VOID
A3RecordRawState (
  IN UINT8  VolUp,
  IN UINT8  VolDown
  )
{
  UINT8  Buffer[3];

  if ((mA3RawVolUp != VolUp) || (mA3RawVolDown != VolDown)) {
    mA3RawDirty = TRUE;
  }
  mA3RawVolUp   = VolUp;
  mA3RawVolDown = VolDown;

  mA3PollCount++;
  if (!mA3RawDirty && ((mA3PollCount % 20) != 0)) {
    return;
  }
  mA3RawDirty = FALSE;

  Buffer[0] = mA3RawVolUp;
  Buffer[1] = mA3RawVolDown;
  Buffer[2] = (UINT8)(mA3RawPower | mA3Seen);
  gRT->SetVariable (L"A3KeypadRaw", (EFI_GUID *)&mA3KeypadVarGuid,
                    EFI_VARIABLE_BOOTSERVICE_ACCESS |
                    EFI_VARIABLE_RUNTIME_ACCESS | EFI_VARIABLE_NON_VOLATILE,
                    sizeof (Buffer), Buffer);
}

//
// Input buffer enable for volume down.
//
// Pin 94 sits in the iocfg_5 bank, whose IES register is one bit per pad. Without that bit the pad
// is not sampled and DIN reads a constant - which is what the menu shows: volume up works, volume
// down does nothing. The full IOCFG block (IES + pull-enable + pull-select + R1R0) is what blacked
// the panel earlier, so only this single bit is written and nothing else in the register changes.
//
//
// Direct level read, plus the input-enable bits for both pads.
//
// Measured on the device from Linux (debugfs "pins": pin mode dir ien ie io):
//
//   pin 20   mode 0   ie 0   io 0 always        <- input buffer off, reads a constant
//   pin 94   mode 1   ie 1   io 1 -> 0 on press <- works
//
// So volume down is GPIO 94 and it is sampled in mode 1, not mode 0; volume up is GPIO 20 and its
// input buffer has to be switched on before it can be read at all. The level is taken straight from
// the DIN register instead of going through the GPIO protocol's Get(), which decides between DIN and
// DOUT from the direction bit - one wrong direction bit is enough to read a constant and look like a
// key that is never pressed.
//
#define A3_GPIO_BASE        0x10005000u   /* 1000b000.pinctrl in the vendor tree is the EINT block */
#define A3_GPIO_DIN_OFFSET  0x200u
#define A3_IOCFG_IP2_BASE   0x11E80000u   /* iocfg_1, pin 20's bank */

STATIC
BOOLEAN
A3ReadDin (
  IN UINT32  Pin
  )
{
  UINT32  Value;

  Value = MmioRead32 (A3_GPIO_BASE + A3_GPIO_DIN_OFFSET + (Pin / 32) * 0x10);
  return (BOOLEAN)((Value >> (Pin % 32)) & 1u);
}

//
// IOCFG banks, from the vendor LK device tree: bank index -> address
//
//   0 gpio@10005000   1 iocfg_0@11f20000   2 iocfg_1@11e80000   3 iocfg_2@11e70000
//   4 iocfg_3@11e90000   5 iocfg_4@11d30000   6 iocfg_5@11d20000   7 iocfg_6@11c50000
//   8 iocfg_7@11f30000
//
// The per-pin fields below are read straight out of the vendor specification,
// drivers/pinctrl/mediatek/pinctrl-mt6771.c (android10), where a field is expressed as
// PIN_FIELD_BASE(s_pin, e_pin, i_base, s_addr, x_addrs, s_bit, x_bits) and a pin's bit is
//
//   s_bit + (pin - s_pin) * x_bits
//
// which is the part that had gone wrong: the numbers used here were the first pin of each group,
// not the pin itself, so the input buffer was switched on for somebody else's pad and volume down
// was never sampled.
//
//   pin 20  ies   i_base 2  0x000  s_bit 3 x_bits 1  ->  bit 6
//   pin 20  pullen/pullsel  i_base 2  0x060/0x080, s_bit 6 -> bit 13
//   pin 94  ies   i_base 6  0x000  s_bit 2 x_bits 1  ->  bit 5
//   pin 94  pull is PUPD/R1R0 style: popd 0x0c0 bit 14, r0 bit 12, r1 bit 13 (no pullen/pullsel)
//
#define A3_IOCFG_IP2_BASE   0x11E80000u   /* bank 2, pin 20 */
#define A3_IOCFG_IP6_BASE   0x11D20000u   /* bank 6, pin 94 */
#define A3_IES_OFFSET       0x000u
#define A3_KEY_VOLUP_IES    6u
#define A3_KEY_VOLDN_IES    5u

#define A3_KEY_PIN_VOLUP    20
#define A3_KEY_PIN_VOLDOWN  94

RETURN_STATUS
EFIAPI
KeypadDeviceImplConstructor(VOID)
{
  UINTN                Index;
  KEY_CONTEXT_PRIVATE *StaticContext;
  EFI_STATUS           Status;
  BOOLEAN PmicFail = FALSE;
  BOOLEAN GpioFail = FALSE;

  Status = gBS->LocateProtocol (&gMtkGpioProtocolGuid, NULL, (VOID **)&MtkGpio);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "KeypadDeviceImplLib: Failed to locate gpio protocol, Status = %r\n", Status));
    GpioFail = TRUE;
  }
  Status = gBS->LocateProtocol (&gMediaTekMT6358PmicProtocolGuid, NULL, (VOID **)&MtkPmic);
  if (EFI_ERROR(Status)) {
    DEBUG ((DEBUG_ERROR, "KeypadDeviceImplLib: Failed to locate pmic protocol, Status = %r\n", Status));
    PmicFail = TRUE;
  }

  // Reset all keys
  for (Index = 0; Index < (sizeof(KeyList) / sizeof(KeyList[0])); Index++) {
    KeypadInitializeKeyContextPrivate(KeyList[Index]);
  }

  //
  // [port] MT6771 / OPPO A3 pin assignment, taken from the vendor LK device tree:
  //
  //   odm/kpd_volume_up    compatible "mediatek, VOLUME_UP-eint"    interrupts <0x14 ...>  -> GPIO 20
  //   odm/kpd_volume_down  compatible "mediatek, VOLUME_DOWN-eint"  interrupts <0x5e ...>  -> GPIO 94
  //
  // Both volume keys are GPIO lines; only the power key goes through the PMIC. MT6765 read volume up
  // from the PMIC and volume down from GPIO 93, which is why this block differs.
  //
  if (!GpioFail) {
    //
    // Both volume pads as inputs, before the first read.
    //
    // GPIO 20 is not a key on this board: volume up arrives through the PMIC home button.
    //
    // Function 0 for both, which is what the vendor pinctrl states say:
    //   volume_up@0/pins_cmd_dat   pinmux = 0x1400  -> pin 20, func 0
    //   volume_down@0/pins_cmd_dat pinmux = 0x5e00  -> pin 94, func 0
    //
    MtkGpio->SetMode (A3_KEY_PIN_VOLDOWN, GPIO_MODE_MAIN_FUNCTION);
    MtkGpio->SetDir  (A3_KEY_PIN_VOLDOWN, TRUE);

    // Input buffers on for both pads; the IES bit is per pad and per bank.
    MmioOr32 (A3_IOCFG_IP6_BASE + A3_IES_OFFSET, (UINT32)(1u << A3_KEY_VOLDN_IES));
    // Volume Down - GPIO 94
    StaticContext              = KeypadKeyCodeToKeyContext(114);
    StaticContext->DeviceType  = KEY_DEVICE_TYPE_LEGACY;
    //
    // [port] ActiveLow, matching the vendor driver (android10
    // drivers/input/keyboard/mediatek/kpd.c):
    //
    //   vol_key_info.vol_up_val = gpio_get_value (vol_key_info.vol_up_gpio);
    //   input_report_key (kpd_input_dev, KEY_VOLUMEUP, !vol_key_info.vol_up_val);
    //
    // Both pads idle high through their pull-ups and a press pulls them low. With ActiveLow =
    // FALSE the idle level counted as pressed, so the menu received SCAN_UP continuously and could
    // not move - the "first line flashes" that was seen - while a pad reading low was never seen
    // as pressed at all.
    StaticContext->Gpio        = 94;
    StaticContext->ActiveLow   = TRUE;
    StaticContext->IsValid     = TRUE;

    // (volume up is a PMIC key on this board - see the PMIC block below)
  }

  // PMIC Keys
  //
  // [port] Volume up is the PMIC home button here, not a GPIO. That is the homekey_as_vol_up
  // arrangement the vendor driver has, and it is also why the MT8183 instance - the one the build
  // was actually using until now - answered volume up and nothing else: it reads Button 0 for
  // volume up, Button 1 for power, and GPIO 93 for volume down.
  //
  if (!PmicFail) {
    // Volume Up
    StaticContext              = KeypadKeyCodeToKeyContext(115);
    StaticContext->DeviceType  = KEY_DEVICE_TYPE_PMIC;
    StaticContext->Button      = 0;
    StaticContext->IsValid     = TRUE;

    // Power
    StaticContext              = KeypadKeyCodeToKeyContext(116);
    StaticContext->DeviceType  = KEY_DEVICE_TYPE_PMIC;
    StaticContext->Button      = 1;
    StaticContext->IsValid     = TRUE;
  }

  return RETURN_SUCCESS;
}

UINT8 A3KeypadGetVolUp (VOID) { return mA3RawVolUp; }
UINT8 A3KeypadGetVolDown (VOID) { return mA3RawVolDown; }
UINT8 A3KeypadGetLatch (VOID) { return (UINT8)(mA3RawPower | mA3Seen); }
UINT32 A3KeypadGetSamples (VOID) { return mA3PollCount; }

EFI_STATUS EFIAPI KeypadDeviceImplReset(KEYPAD_DEVICE_PROTOCOL *This)
{
  LibKeyInitializeKeyContext(&KeyContextVolumeDown.EfiKeyContext);
  KeyContextVolumeDown.EfiKeyContext.KeyData.Key.ScanCode = SCAN_DOWN;

  LibKeyInitializeKeyContext(&KeyContextVolumeUp.EfiKeyContext);
  KeyContextVolumeUp.EfiKeyContext.KeyData.Key.ScanCode = SCAN_UP;

  LibKeyInitializeKeyContext(&KeyContextPower.EfiKeyContext);
  KeyContextPower.EfiKeyContext.KeyData.Key.UnicodeChar = CHAR_CARRIAGE_RETURN;

  return EFI_SUCCESS;
}

EFI_STATUS KeypadDeviceImplGetKeys(
    KEYPAD_DEVICE_PROTOCOL *This, KEYPAD_RETURN_API *KeypadReturnApi,
    UINT64 Delta)
{
  BOOLEAN GpioStatus;
  BOOLEAN IsPressed = FALSE;
  UINTN Index;

  for (Index = 0; Index < (sizeof(KeyList) / sizeof(KeyList[0])); Index++) {
    KEY_CONTEXT_PRIVATE *Context = KeyList[Index];

    // check if this is a valid key
    if (Context->IsValid == FALSE)
      continue;

    // get status
    if (Context->DeviceType == KEY_DEVICE_TYPE_LEGACY) {
      GpioStatus = A3ReadDin (Context->Gpio);
      //
      // Keep the raw level, not just the debounced verdict: the status variable then shows
      // whether the pad is sampled at all and which way it idles.
      //
      if (Context->Gpio == A3_KEY_PIN_VOLUP) {
        mA3RawVolUp = GpioStatus ? 1 : 0;
        if (!GpioStatus) {
          mA3Seen |= 0x02;
        }
      } else if (Context->Gpio == A3_KEY_PIN_VOLDOWN) {
        mA3RawVolDown = GpioStatus ? 1 : 0;
        if (!GpioStatus) {
          mA3Seen |= 0x04;
        }
      }
      if ((!GpioStatus && Context->ActiveLow) ||
          (GpioStatus   && !Context->ActiveLow)) {
        IsPressed = TRUE;
      }
    } else if (Context->DeviceType == KEY_DEVICE_TYPE_PMIC) {
      if (Context->Button == 0) {
        MtkPmic->HomeButtonDebounce (&IsPressed);
      } else if (Context->Button == 1) {
        MtkPmic->PowerButtonDebounce (&IsPressed);
        if (IsPressed) {
          mA3RawPower |= 0x01;
        }
      } else {
        continue;
      }
    } else {
      continue;
    }

    LibKeyUpdateKeyStatus(
        &Context->EfiKeyContext, KeypadReturnApi, IsPressed, Delta);
  }

  A3RecordRawState (mA3RawVolUp, mA3RawVolDown);

  return EFI_SUCCESS;
}
