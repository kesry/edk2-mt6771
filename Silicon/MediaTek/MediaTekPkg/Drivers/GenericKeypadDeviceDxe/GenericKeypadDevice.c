#include <PiDxe.h>

#include <Library/DebugLib.h>
#include <Library/KeypadDeviceImplLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include <Protocol/KeypadDevice.h>
// Must follow
#include <Device/KeypadDevicePath.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

STATIC KEYPAD_DEVICE_PROTOCOL mInternalKeypadDevice = {
    KeypadDeviceImplReset,
    KeypadDeviceImplGetKeys,
};

//
// [port] Boot-time probe.
//
// The firmware is RELEASE, so nothing can be printed. Half a second after the keys start being
// sampled, and every half second after that, the last levels are written to a UEFI variable:
//
//   od -An -t x1 /sys/firmware/efi/efivars/A3KeypadRaw-2b7d5c11-9e42-4b83-a157-3c0e96245f8a
//
//   byte 0  GPIO 20 level   (1 idle, 0 pressed)
//   byte 1  GPIO 94 level
//   byte 2  bit0 power seen, bit1 GPIO 20 ever low, bit2 GPIO 94 ever low
//   byte 3  sample counter, low 8 bits - proves the driver is actually polling
//
// It is written from a DXE driver at TPL_CALLBACK rather than from the sampling callback, which
// is where the earlier attempt failed silently.
//
STATIC CONST EFI_GUID mA3ProbeVarGuid = {
  0x2b7d5c11, 0x9e42, 0x4b83, { 0xa1, 0x57, 0x3c, 0x0e, 0x96, 0x24, 0x5f, 0x8a }
};

STATIC VOID EFIAPI A3ProbeNotify (IN EFI_EVENT Event, IN VOID *Context)
{
  UINT8  Buffer[4];

  Buffer[0] = A3KeypadGetVolUp ();
  Buffer[1] = A3KeypadGetVolDown ();
  Buffer[2] = A3KeypadGetLatch ();
  Buffer[3] = (UINT8)(A3KeypadGetSamples () & 0xff);

  gRT->SetVariable (L"A3KeypadRaw", (EFI_GUID *)&mA3ProbeVarGuid,
                    EFI_VARIABLE_BOOTSERVICE_ACCESS |
                    EFI_VARIABLE_RUNTIME_ACCESS | EFI_VARIABLE_NON_VOLATILE,
                    sizeof (Buffer), Buffer);
}

STATIC
VOID
A3ProbeStart (
  VOID
  )
  {
  EFI_EVENT  Timer;
  EFI_STATUS Status;

  Status = gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, A3ProbeNotify, NULL, &Timer);
  if (EFI_ERROR (Status)) {
    return;
  }
  gBS->SetTimer (Timer, TimerPeriodic, 5000000);   // 0.5 s in 100 ns units
}

EFI_STATUS
EFIAPI
KeypadDeviceDxeInitialize(
    IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS Status;

  Status = gBS->InstallMultipleProtocolInterfaces(
      &ImageHandle, &gMediaTekKeypadDeviceProtocolGuid, &mInternalKeypadDevice,
      &gEfiDevicePathProtocolGuid, &mInternalKeypadDevicePath, NULL);

  A3ProbeStart ();
  ASSERT_EFI_ERROR(Status);

  return Status;
}
