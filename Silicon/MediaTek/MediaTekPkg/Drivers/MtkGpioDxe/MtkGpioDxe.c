#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MtkGpioImplLib.h>
#include <Library/DebugLib.h>

#include <Protocol/MtkGpio.h>

/* Offset for Set|Get values */
#define PIN_SG_OFFSET(P)   ((P / 32) * 0x10)
#define PIN_MODE_OFFSET(P) ((P / 8) * 0x10)
/*
  MODE packs 8 pins per 32-bit register, 4 bits each, so the shift is always
  (P % 8) * 4.  The previous expression special-cased P <= 8 as P * 4, which is
  only right for P < 8 and makes P == 8 shift by 32 (undefined on a 32-bit
  value).  Cross-checked against the vendor pin table generated for this SoC:
  mode_bit[8] = 0, mode_bit[20] = 16, mode_bit[94] = 24, mode_addr[i] =
  0x300 + (i / 8) * 0x10.
*/
#define PIN_MODE_BIT(P)    (((P) % 8) * 4)

VOID
GpioWrite (
  IN UINT32    Reg,
  IN UINT32    Value
  )
{
  MmioWrite32(PlatformInfo.BaseAddr + Reg, Value);
}

VOID
GpioRead (
  IN  UINT32    Reg,
  OUT UINT32   *Value
  )
{
  *Value = MmioRead32(PlatformInfo.BaseAddr + Reg);
}

VOID
GpioSetMode (
  UINT32        Pin,
  MTK_GPIO_MODE Mode
  )
{
  UINT32 Offset = PlatformInfo.ModeOffset + PIN_MODE_OFFSET (Pin);
  UINT32 Bit = PIN_MODE_BIT (Pin);
  UINT32 ModeNum = (UINT32) Mode;
  UINT32 DataSet, DataReset;

  GpioRead (Offset + PlatformInfo.SetOffset, &DataSet);
  GpioRead (Offset + PlatformInfo.ResetOffset, &DataReset);

  for (UINT8 i = 0; i < 3; i++) {
    if (ModeNum & (1 << i)) {
      DataSet |= (1U << (Bit + i));
    } else {
      DataReset |= (1U << (Bit + i));
    }
  }

  GpioWrite (Offset + PlatformInfo.SetOffset, DataSet);
  GpioWrite (Offset + PlatformInfo.ResetOffset, DataReset);
}

VOID
GpioSetDir (
  UINT32        Pin,
  BOOLEAN       Direction
  )
{
  UINT32 Offset, GpioReg;

  Offset = PlatformInfo.DirOffset + PIN_SG_OFFSET (Pin);

  /*
    TRUE means input, and input CLEARS the direction bit. The hardware convention is
    the one pinctrl-mtk-common.c uses:

      if (input)
              reg_addr = CLR_ADDR (reg_addr, pctl);
      else
              reg_addr = SET_ADDR (reg_addr, pctl);

    i.e. DIR = 1 is an output. This used to set the bit for TRUE, which turned every
    caller asking for an input into an output - the volume keys were driven, so no key
    level could ever be read.
  */
  if (Direction) {
    Offset += PlatformInfo.ResetOffset;
  } else {
    Offset += PlatformInfo.SetOffset;
  }

  GpioRead (Offset, &GpioReg);
  GpioWrite (Offset, GpioReg | (1 << (Pin % 32)));
}

/*
  Read the direction bit, not the pin level.

  This used to read DataInOffset and invert the result, so it reported "input"
  whenever the line happened to be low and "output" whenever it was high.  That
  broke GpioGet() below for every caller: for a pin configured as input and
  sitting high (key released, external pull-up) it took the output branch and
  returned the DOUT bit, which is 0 for a pin that is not driven.

  DirOffset + (Pin / 32) * 0x10, bit Pin % 32 is the vendor layout (pin 20 ->
  0x000 bit 20, pin 41 -> 0x010 bit 9, pin 94 -> 0x020 bit 30).
*/
VOID
GpioGetDir (
  UINT32   Pin,
  BOOLEAN *Direction
  )
{
  UINT32 Offset, GpioReg;

  Offset = PlatformInfo.DirOffset + PIN_SG_OFFSET (Pin);

  GpioRead (Offset, &GpioReg);
  /* DIR = 1 is an output, so invert to keep TRUE == input. */
  *Direction = (GpioReg & (1 << (Pin % 32))) ? 0 : 1;
}

VOID
GpioGetOut (
  UINT32 Pin,
  BOOLEAN *Status
  )
{
  UINT32 Offset, GpioReg;

  Offset = PlatformInfo.DataOutOffset + PIN_SG_OFFSET (Pin);

  GpioRead (Offset, &GpioReg);
  *Status = GpioReg & (1 << (Pin % 32));
}

VOID
GpioGetIn (
  UINT32   Pin,
  BOOLEAN *Status
  )
{
  UINT32 Offset, GpioReg;

  Offset = PlatformInfo.DataInOffset + PIN_SG_OFFSET (Pin);

  GpioRead (Offset, &GpioReg);
  *Status = GpioReg & (1 << (Pin % 32));
}

VOID
GpioSet (
  UINT32     Pin,
  BOOLEAN    Status
  )
{
  UINT32 Offset, GpioReg;

  Offset = PlatformInfo.DataOutOffset + PIN_SG_OFFSET (Pin);

  if (Status) {
    Offset += PlatformInfo.SetOffset;
  } else {
    Offset += PlatformInfo.ResetOffset;
  }

  GpioRead (Offset, &GpioReg);

  GpioWrite (Offset, GpioReg | (1 << (Pin % 32)));
}

VOID GpioGet (
  UINT32    Pin,
  BOOLEAN  *Status
  )
{
  BOOLEAN Direction;

  GpioGetDir (Pin, &Direction);

  if (Direction) {
    GpioGetIn (Pin, Status);
  } else {
    GpioGetOut (Pin, Status);
  }
}

VOID
GpioSetDrv (
  UINT32 Pin,
  UINT32 Drv
  )
{
  struct MTK_GPIO_DRV_TABLE PinInfo;
  UINT32 Reg;

  for (UINT32 i = 0; i <= PlatformInfo.MaxPin; i++) {
    if (DrvTable[i].Pin == Pin) {
      PinInfo = DrvTable[i];
      break;
    }
  }

  Reg = MmioRead32 (PinInfo.Base);
  Reg &= ~(PinInfo.Mask << PinInfo.Shift);
  Reg |= (Drv << PinInfo.Shift);
  MmioWrite32 (PinInfo.Base, Reg);
}

VOID
GpioSetR0 (
  UINT32 Pin
  )
{
  struct MTK_GPIO_R_TABLE PinInfo;
  UINT32 Reg;

  for (UINT32 i = 0; i <= PlatformInfo.MaxPin; i++) {
    if (RTable[i].Pin == Pin) {
      PinInfo = RTable[i];
      break;
    }
  }
  // SET R0
  Reg = MmioRead32 (PinInfo.R0Base);
  Reg |= (1 << PinInfo.R0Shift);
  MmioWrite32 (PinInfo.R0Base, Reg);
  // CLR R1
  Reg = MmioRead32 (PinInfo.R1Base);
  Reg &= ~(1 << PinInfo.R1Shift);
  MmioWrite32 (PinInfo.R1Base, Reg);
}

VOID
GpioSetR1 (
  UINT32 Pin
  )
{
  struct MTK_GPIO_R_TABLE PinInfo;
  UINT32 Reg;

  for (UINT32 i = 0; i <= PlatformInfo.MaxPin; i++) {
    if (RTable[i].Pin == Pin) {
      PinInfo = RTable[i];
      break;
    }
  }
  // CLR R0
  Reg = MmioRead32 (PinInfo.R0Base);
  Reg &= ~(1 << PinInfo.R0Shift);
  MmioWrite32 (PinInfo.R0Base, Reg);
  // SET R1
  Reg = MmioRead32 (PinInfo.R1Base);
  Reg |= (1 << PinInfo.R1Shift);
  MmioWrite32 (PinInfo.R1Base, Reg);
}

VOID
GpioSetPupd (
  UINT32  Pin,
  BOOLEAN IsPullDown
  )
{
  struct MTK_GPIO_PUPD_TABLE PinInfo;
  UINT32 Reg;
  BOOLEAN Found;

  /*
    This SoC's pin table has no PUPD entries at all (MtkGpioImplLib.c:19,
    PupdTable[] is empty), so the search never matches.  PinInfo is then
    uninitialised and the code below would read and write MmioRead32/MmioWrite32
    at a stack garbage address.  A3KeysDxe called this on every pin re-assert,
    once a second, so bail out instead of poking a random register.
  */
  Found = FALSE;
  for (UINT32 i = 0; i <= PlatformInfo.MaxPin; i++) {
    if (PupdTable[i].Pin == Pin) {
      PinInfo = PupdTable[i];
      Found = TRUE;
      break;
    }
  }
  if (!Found) {
    return;
  }

  Reg = MmioRead32 (PinInfo.Base);
  if (IsPullDown)
    Reg |= (1 << PinInfo.Shift);
  else
    Reg &= ~(1 << PinInfo.Shift);
  MmioWrite32 (PinInfo.Base, Reg);
}

MTK_GPIO MtkGpio = {
  GpioGet,
  GpioSet,
  GpioGetDir,
  GpioSetDir,
  GpioSetMode,
  GpioSetDrv,
  GpioSetR0,
  GpioSetR1,
  GpioSetPupd
};

EFI_STATUS
EFIAPI
MtkGpioInitialize(
  IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS Status;

  Status = gBS->InstallMultipleProtocolInterfaces(
    &ImageHandle,
    &gMtkGpioProtocolGuid,
    &MtkGpio,
    NULL);

  return Status;
}
