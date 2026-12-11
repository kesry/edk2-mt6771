/** @file
  A3Reboot - cold-reset the machine, as a standalone EFI application.

  Why this exists at all (it is three lines of code on purpose):

  rEFInd's own "reboot" is a *tool*.  Tools are drawn in the second row of the
  menu ("the function icons in the second row", refind.conf-sample) and the only
  way to move between rows is Up/Down.  This board has exactly three buttons -
  volume up, volume down and power - and the firmware's keypad driver maps the
  volume keys to Left/Right (Silicon/MediaTek/MediaTekPkg/Library/
  KeypadDeviceImplLib, via GenericKeypadDeviceDxe + KeypadDxe).  Left/Right move
  within the first row, so the tool row cannot be reached at all; rEFInd is
  configured with a bare "showtools" (no options) for that reason.

  An EFI application referenced by a rEFInd "menuentry"/"loader" line is an
  ordinary entry in the first row instead, so a single Left/Right walk reaches
  every choice - the bootable systems and this.  That is the whole reason the
  two-line application below exists as a separate .efi instead of a tool icon.

  What it does: one ResetSystem (EfiResetCold) through the runtime services
  table.  On this platform ResetSystemLib is ArmSmcPsciResetSystemLib
  (Silicon/MediaTek/MediaTekPkg/MediaTekCommonDsc.inc, ResetSystemLib), i.e.
  PSCI SYSTEM_RESET - the same call GRUB's "reboot" (entry F) makes, and the
  same one PlatformBootManagerLib uses for its own reset paths.

  The application is built from a3.dsc [Components] but deliberately NOT packed
  into the firmware volume (a3.fdf): it lives on the ESP as
  \EFI\tools\A3Reboot.efi, installed by Tools/mkesp.sh.  See docs/refind.md.

  Copyright (c) 2026, kesry. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  //
  // Belt and braces.  ResetSystem is mandatory in the runtime services table and
  // ResetSystemRuntimeDxe is in the firmware volume (a3.fdf), but calling a NULL
  // function pointer on a phone with no serial console is a poor way to find out
  // that a table entry went missing - and the user would see a hang instead of a
  // message.  Print, then leave the menu usable at the end of the wait below.
  //
  if (gRT->ResetSystem == NULL) {
    Print (L"A3Reboot: gRT->ResetSystem is NULL, cannot reset.\n");
    gBS->Stall (3 * 1000 * 1000);
    return EFI_UNSUPPORTED;
  }

  Status = gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);

  //
  // UEFI 2.x: ResetSystem does not return when the reset is performed.  Getting
  // here means the firmware refused, so say so and give the user time to read it:
  // rEFInd redraws its menu as soon as this process exits, and on this board the
  // only alternative to "it rebooted" is a long power-button press.
  //
  Print (L"A3Reboot: ResetSystem(EfiResetCold) returned %r - reboot did not happen.\n", Status);
  gBS->Stall (3 * 1000 * 1000);

  return Status;
}
