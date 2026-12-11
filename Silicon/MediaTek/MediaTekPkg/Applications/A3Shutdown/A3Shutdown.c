/** @file
  A3Shutdown - power the machine off, as a standalone EFI application.

  Same reasoning as A3Reboot (read that file's header for the menu-row part):
  rEFInd's "shutdown" is a second-row *tool*, the volume keys send Left/Right,
  and Left/Right never leave the first row - so the only reachable form of
  "power off" is a normal menu entry, i.e. an EFI application named by a
  rEFInd "loader" line.  See docs/refind.md and Tools/mkesp.sh.

  What it does: one ResetSystem (EfiResetShutdown) through the runtime services
  table.  On this platform ResetSystemLib is ArmSmcPsciResetSystemLib
  (Silicon/MediaTek/MediaTekPkg/MediaTekCommonDsc.inc), i.e. PSCI SYSTEM_OFF,
  the same call GRUB's "halt" (entry G) makes.

  Honest limitation, unchanged by this application: whether SYSTEM_OFF really
  removes power depends on the platform's PSCI implementation (the vendor's
  LK/TF-A half).  If the board only stops, the screen goes dark and a long
  power-button press finishes the job - still a useful entry, just not a
  guarantee.  GRUB entry G already behaves this way, so this is not a new risk,
  it is the same mechanism with a reachable menu entry in front of it.

  Built from a3.dsc [Components], deliberately NOT in the firmware volume
  (a3.fdf): it ships on the ESP as \EFI\tools\A3Shutdown.efi.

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
  // See A3Reboot.c: the NULL check is about failing with a message instead of a
  // hang, not about a missing driver.
  //
  if (gRT->ResetSystem == NULL) {
    Print (L"A3Shutdown: gRT->ResetSystem is NULL, cannot power off.\n");
    gBS->Stall (3 * 1000 * 1000);
    return EFI_UNSUPPORTED;
  }

  Status = gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);

  //
  // Reaching this line means the firmware refused to power off.  The most likely
  // reason on this board is a PSCI SYSTEM_OFF that the vendor's firmware turns
  // into a halt, so the message says what the user can do about it.
  //
  Print (L"A3Shutdown: ResetSystem(EfiResetShutdown) returned %r - power off did not happen.\n", Status);
  Print (L"A3Shutdown: if the screen stays on, hold the power button.\n");
  gBS->Stall (3 * 1000 * 1000);

  return Status;
}
