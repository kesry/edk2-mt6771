#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
//
// This EDK2 tree has no BaseBitmapLib; the three operations used here are one-liners on a
// UINT64 array, which is what the library's macros expand to anyway.
//
#define A3_BITMAP_NUM_WORDS(x)  (((x) + 63) / 64)
#define A3_BitmapSet(b, v)      ((b)[(v) / 64] |= (1ULL << ((v) % 64)))
#define A3_BitmapClear(b, v)    ((b)[(v) / 64] &= ~(1ULL << ((v) % 64)))
#define A3_BitmapTest(b, v)     ((((b)[(v) / 64]) >> ((v) % 64)) & 1ULL)
#include <Library/KeypadDeviceImplLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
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
      A3_BitmapSet (gBitmapScanCodes, ScanCode);
    else
      A3_BitmapClear (gBitmapScanCodes, ScanCode);
  }

  if (UnicodeChar && UnicodeChar < 0x7f) {
    if (Value)
      A3_BitmapSet (gBitmapUnicodeChars, ScanCode);
    else
      A3_BitmapClear (gBitmapUnicodeChars, ScanCode);
  }
}

STATIC inline BOOLEAN KeyGetState(UINT16 ScanCode, CHAR16 UnicodeChar)
{
  if (ScanCode && ScanCode < 0x18) {
    if (!A3_BitmapTest (gBitmapScanCodes, ScanCode))
      return FALSE;
  }

  if (UnicodeChar && UnicodeChar < 0x7f) {
    if (!A3_BitmapTest (gBitmapUnicodeChars, ScanCode))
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
  // [port] Volume down is GPIO 94 and its pad needs its input buffer enabled before a level can be
  // read at all - without it the DIN bit reads 0 permanently, which the menu shows as a key that is
  // held down (the first attempt at this ended with "volume down keeps triggering").
  //
  // The enable lives in the iocfg_5 block, and the field position comes from the vendor
  // specification, drivers/pinctrl/mediatek/pinctrl-mt6771.c (android10):
  //
  //   mt6771_pin_ies_range: PINS_FIELD_BASE(91, 94, 6, 0x000, 0x10, 2, 1)
  //   bit = 2 + (94 - 91) * 1 = 5,   i_base 6 = iocfg_5 = 0x11d20000
  //
  // It is written once, from the first poll rather than from the constructor: the constructor runs
  // while the console is still being brought up, and a fault there is a black screen with no boot.
  //
#define A3_GPIO_BASE        0x10005000u   /* gpio@10005000, the block MtkGpioDxe drives */
#define A3_KEY_PIN_VOLDOWN  94u           /* keypad,volume-down = <&pio 94 0> */
#define A3_IOCFG_IP6_BASE   0x11D20000u
#define A3_IES_OFFSET       0x000u
#define A3_KEY_VOLDN_IES    5u

//
// Pull-up for pin 94. This pad has no pullen/pullsel field in the specification; its bias is the
// PUPD/R1R0 trio instead:
//
//   mt6771_pin_pupd_range: PIN_FIELD_BASE(94, 94, 6, 0x0c0, 0x10, 14, 1)
//   mt6771_pin_r0_range:   PIN_FIELD_BASE(94, 94, 6, 0x0c0, 0x10, 12, 1)
//   mt6771_pin_r1_range:   PIN_FIELD_BASE(94, 94, 6, 0x0c0, 0x10, 13, 1)
//
// bias-pull-up means PUPD = 1 with R1R0 = 0. Without it the pad floats when the key is released,
// which reads the same as a key that is held down.
//
#define A3_PUPD_OFFSET      0x0C0u
#define A3_KEY_VOLDN_PUPD   14u
#define A3_KEY_VOLDN_R0     12u
#define A3_KEY_VOLDN_R1     13u

//
// MODE for pin 94.
//
// Measured on this board from Linux (this tree's debugfs "pins"): pin 94 reads back as mode 1, not
// mode 0. A pad that is muxed to something else does not drive the DIN bit, which is why switching
// the input buffer and the pull-up on changed nothing - the level never moves. The field is
//
//   mt6771_pin_mode_range: PIN_FIELD(0, 192, 0x300, 0x10, 0, 4)
//   addr = 0x300 + (94 / 8) * 0x10 = 0x3b0,  bit = (94 % 8) * 4 = 24,  width 4
//
// and the register pair follows the vendor layout: +0x4 sets, +0x8 clears.
//
#define A3_GPIO_MODE_OFFSET 0x300u
#define A3_GPIO_CLR_OFFSET  0x008u
#define A3_GPIO_DIR_OFFSET  0x000u
#define A3_GPIO_DIN_OFFSET  0x200u

//
// The pad is configured and read by hand, because the GPIO protocol's Get() decides between DIN
// and DOUT from the direction bit: if that bit says output it returns DOUT, which is 0 for a pad
// nobody drives, and a key that reads 0 forever looks exactly like a key held down.
//
// Everything below follows the vendor layout, which is also what the protocol driver uses:
//
//   DIR   0x000 + (pin / 32) * 0x10, bit pin % 32, clear through +0x8
//   DIN   0x200 + (pin / 32) * 0x10, bit pin % 32
//
#define A3_KEY_VOLDN_MODE_REG (A3_GPIO_MODE_OFFSET + (A3_KEY_PIN_VOLDOWN / 8) * 0x10)
#define A3_KEY_VOLDN_MODE_BIT ((A3_KEY_PIN_VOLDOWN % 8) * 4)

  // GPIO Keys
  if (!GpioFail) {
    // Volume Down
    //
    // [port] Two changes from the MT8183 implementation this was ported from, both from the
    // vendor source (android10):
    //
    //   pin 94 instead of 93   keypad node: keypad,volume-down = <&pio 94 0>
    //   active-low             kpd.c: input_report_key (..., !vol_key_info.vol_down_val)
    //
    // Volume up stays on the PMIC home key and power on the PMIC power key, exactly as below:
    // on this board kpd_sw_rstkey is KEY_VOLUMEUP, which is the homekey_as_vol_up arrangement
    // and means the vendor does not configure a GPIO for volume up at all.
    //
    StaticContext              = KeypadKeyCodeToKeyContext(114);
    StaticContext->DeviceType  = KEY_DEVICE_TYPE_LEGACY;
    StaticContext->Gpio        = 94;
    StaticContext->ActiveLow   = TRUE;
    StaticContext->IsValid     = TRUE;
  }

  // PMIC Keys
  if (!PmicFail) {
    // Volume up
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

EFI_STATUS EFIAPI KeypadDeviceImplReset(KEYPAD_DEVICE_PROTOCOL *This)
{
  //
  // Right and Left, not Down and Up. rEFInd draws its operating systems as a
  // horizontal row and only moves along it with Left/Right; Down/Up walk the tool
  // row underneath, so with them nothing past the first OS was reachable. The
  // volume keys are the only keys this board has.
  // This lives here and not in A3KeysDxe because that driver is not in the
  // firmware volume any more (a3.fdf:151) - KeypadDxe with this library is what
  // publishes the console input, so this is the only mapping that has any effect.
  //
  LibKeyInitializeKeyContext(&KeyContextVolumeDown.EfiKeyContext);
  KeyContextVolumeDown.EfiKeyContext.KeyData.Key.ScanCode = SCAN_RIGHT;

  LibKeyInitializeKeyContext(&KeyContextVolumeUp.EfiKeyContext);
  KeyContextVolumeUp.EfiKeyContext.KeyData.Key.ScanCode = SCAN_LEFT;

  LibKeyInitializeKeyContext(&KeyContextPower.EfiKeyContext);
  KeyContextPower.EfiKeyContext.KeyData.Key.UnicodeChar = CHAR_CARRIAGE_RETURN;

  return EFI_SUCCESS;
}

EFI_STATUS KeypadDeviceImplGetKeys(
    KEYPAD_DEVICE_PROTOCOL *This, KEYPAD_RETURN_API *KeypadReturnApi,
    UINT64 Delta)
{
  static BOOLEAN IesDone = FALSE;

  if (!IesDone) {
    IesDone = TRUE;

    //
    // Set the pad up the way the vendor pinctrl state ("volume_down_as_int") and the vendor
    // specification describe it, in one place and by hand: function GPIO, direction input, input
    // buffer on, pull-up. UEFI has no pinctrl framework to do this for us, which is why this key
    // behaves differently from volume up - that one is a PMIC button and needs none of it.
    //
    //
    // Select the GPIO function for the pad (mode 0). Only this pin's four bits are cleared; the
    // clear register is write-1-to-clear, so everything else in the group is untouched.
    //
    MmioWrite32 (A3_GPIO_BASE + A3_KEY_VOLDN_MODE_REG + A3_GPIO_CLR_OFFSET,
                 (UINT32)(0xFu << A3_KEY_VOLDN_MODE_BIT));

    //
    // Direction: input. The bit is cleared through the vendor's write-1-to-clear register.
    //
    MmioWrite32 (A3_GPIO_BASE + A3_GPIO_DIR_OFFSET + (A3_KEY_PIN_VOLDOWN / 32) * 0x10 +
                 A3_GPIO_CLR_OFFSET,
                 (UINT32)(1u << (A3_KEY_PIN_VOLDOWN % 32)));

    MmioOr32 (A3_IOCFG_IP6_BASE + A3_IES_OFFSET, (UINT32)(1u << A3_KEY_VOLDN_IES));

    // PUPD = 1 (pull-up), R1R0 = 00. The register is written as read-modify-write so nothing else
    // on the same group changes.
    {
      UINT32 Value;

      Value  = MmioRead32 (A3_IOCFG_IP6_BASE + A3_PUPD_OFFSET);
      Value |= (UINT32)(1u << A3_KEY_VOLDN_PUPD);
      Value &= ~(UINT32)(1u << A3_KEY_VOLDN_R0);
      Value &= ~(UINT32)(1u << A3_KEY_VOLDN_R1);
      MmioWrite32 (A3_IOCFG_IP6_BASE + A3_PUPD_OFFSET, Value);
    }
  }
    BOOLEAN GpioStatus;
    BOOLEAN IsPressed;
    UINTN Index;
    //
    // A GPIO key may only report a press once it has been seen released at least once.
    //
    // Two things made that necessary. The loop below used to share one IsPressed across keys, so a
    // key judged pressed left the following keys looking pressed in the same pass. And a pad whose
    // level reads 0 for reasons that have nothing to do with the user - no bias, input buffer off,
    // a mux that is not GPIO yet - reports a press forever, which in a boot menu means the
    // selection walks down on its own. Requiring one released sample makes that case harmless and
    // costs nothing in normal use: the level is high whenever nobody is touching the pad.
    //
    static BOOLEAN A3KeyArmed = FALSE;

    for (Index = 0; Index < (sizeof(KeyList) / sizeof(KeyList[0])); Index++) {
        KEY_CONTEXT_PRIVATE *Context = KeyList[Index];

        // check if this is a valid key
        if (Context->IsValid == FALSE)
            continue;

        IsPressed = FALSE;

        // get status
        if (Context->DeviceType == KEY_DEVICE_TYPE_LEGACY) {
            //
            // Read the level straight from the DIN register for this pin; the direction bit is not
            // consulted, so an output setting can no longer masquerade as a held-down key.
            //
            GpioStatus = (BOOLEAN)((MmioRead32 (A3_GPIO_BASE + A3_GPIO_DIN_OFFSET +
                                   (Context->Gpio / 32) * 0x10) >>
                                   (Context->Gpio % 32)) & 1u);
            //
            // For an active-low pad the released level is 1; seeing it once arms the key.
            //
            if (GpioStatus) {
                A3KeyArmed = TRUE;
            }
            if (A3KeyArmed &&
                ((!GpioStatus && Context->ActiveLow) ||
                 (GpioStatus   && !Context->ActiveLow))) {
              IsPressed = TRUE;
            }
        } else if (Context->DeviceType == KEY_DEVICE_TYPE_PMIC) {
          if (Context->Button == 0) {
            MtkPmic->HomeButtonDebounce (&IsPressed);
          } else if (Context->Button == 1) {
            MtkPmic->PowerButtonDebounce (&IsPressed);
          } else {
            continue;
          }
        } else {
          continue;
        }

        LibKeyUpdateKeyStatus(
            &Context->EfiKeyContext, KeypadReturnApi, IsPressed, Delta);
    }

    return EFI_SUCCESS;
}
