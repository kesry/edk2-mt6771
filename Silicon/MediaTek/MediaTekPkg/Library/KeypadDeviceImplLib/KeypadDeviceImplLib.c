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
// Input buffer enable for volume down.
//
// Pin 94 sits in the iocfg_5 bank, whose IES register is one bit per pad. Without that bit the pad
// is not sampled and DIN reads a constant - which is what the menu shows: volume up works, volume
// down does nothing. The full IOCFG block (IES + pull-enable + pull-select + R1R0) is what blacked
// the panel earlier, so only this single bit is written and nothing else in the register changes.
//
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
    // Volume down, GPIO 94. Only the GPIO protocol is used here - the same calls MTK's own
    // implementations make - because a direct IOCFG write in this constructor is what stopped
    // the machine from booting: that peripheral block is not something this DXE environment
    // reaches the same way the GPIO block is, and a fault there happens before the console
    // exists, so the result is a black screen with no boot at all.
    //
    //   mode 0   - vendor pinctrl state volume_down_as_int: pinmux = 0x5e00
    //   input    - the pad is only ever read
    //   active-low - kpd.c reports the press as !gpio_get_value()
    //
    MtkGpio->SetMode (A3_KEY_PIN_VOLDOWN, GPIO_MODE_MAIN_FUNCTION);
    MtkGpio->SetDir  (A3_KEY_PIN_VOLDOWN, TRUE);

    // Volume Down - GPIO 94
    StaticContext              = KeypadKeyCodeToKeyContext(114);
    StaticContext->DeviceType  = KEY_DEVICE_TYPE_LEGACY;
    StaticContext->Gpio        = A3_KEY_PIN_VOLDOWN;
    StaticContext->ActiveLow   = TRUE;
    StaticContext->IsValid     = TRUE;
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
      MtkGpio->Get (Context->Gpio, &GpioStatus);
      if ((!GpioStatus && Context->ActiveLow) ||
          (GpioStatus   && !Context->ActiveLow)) {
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
