/** @file
  UEFI Shell application: query eMMC/BlockIo devices on demand.

  Usage from the Shell:  A3EmmcInfo        one summary line (what startup.nsh runs)
                         A3EmmcInfo -v     the same plus every handle, its device
                                          path, its BlockIo geometry and its
                                          GPT/MBR partition table

  It runs automatically once, from startup.nsh, right after the Shell has
  cleared the screen - the firmware's own BDS-time output is gone by then, and
  the Shell wipes the screen again on every command the user types, so this is
  the only place where a result can be read while somebody is looking at the
  panel. Running it again by hand is always allowed and prints the same thing.

  It does not arm timers and never blocks: one pass, print, exit.
**/
#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/PrintLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DiskIo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/DevicePath.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>

//
// The MSDC1 (microSD) register window, same PCD the driver uses. The offsets are
// the four the SD driver's own probe reads; nothing here is written except the
// one INTEN round-trip described in PeekMsdc1().
//
#define A3_MSDC_CFG       0x000u
#define A3_MSDC_PS        0x008u
#define A3_MSDC_INT       0x00cu
#define A3_MSDC_INTEN     0x010u
#define A3_SDC_ADV_CFG0   0x064u

//
// The two host drivers publish a vendor device path node, which is what makes
// the media tellable apart in "map" output and in rEFInd/GRUB volume lists. The
// same GUIDs are the cheapest answer to the question this command exists for -
// "did the SD driver publish a disk?":
//
//   4BB9B3E8-5F66-49C9-9A51-67A2A2038E5C  Mt6771MmcHostDxe  (eMMC,   MSDC0)
//   8F2B1C34-5D7A-4C19-9E22-74B10C3D5518  Mt6771SdHostDxe   (microSD, MSDC1)
//
// A partitioned disk yields one handle per partition and every one of them
// carries the same node, so the counts below are handles, not disks, and are
// printed as such.
//
STATIC EFI_GUID  gA3EmmcDpGuid = {
  0x4bb9b3e8, 0x5f66, 0x49c9, { 0x9a, 0x51, 0x67, 0xa2, 0x03, 0x8e, 0x5c, 0x21 }
};
STATIC EFI_GUID  gA3SdDpGuid = {
  0x8f2b1c34, 0x5d7a, 0x4c19, { 0x9e, 0x22, 0x74, 0xb1, 0x0c, 0x3d, 0x55, 0x18 }
};

typedef enum {
  A3_HOST_NONE = 0,
  A3_HOST_EMMC,
  A3_HOST_SD
} A3_HOST_KIND;

/**
  Which host driver's vendor node this device path carries, if any.

  @param  Dp    Device path of a BlockIo handle (may be NULL).
  @param  Name  Optional; set to a display name when a known node is found.
  @return       A3_HOST_EMMC, A3_HOST_SD, or A3_HOST_NONE.
**/
STATIC
A3_HOST_KIND
WhichHost (
  IN  CONST EFI_DEVICE_PATH_PROTOCOL  *Dp    OPTIONAL,
  OUT CONST CHAR16                    **Name  OPTIONAL
  )
{
  CONST EFI_DEVICE_PATH_PROTOCOL  *Node;

  if (Name != NULL) {
    *Name = NULL;
  }
  if (Dp == NULL) {
    return A3_HOST_NONE;
  }
  for (Node = Dp; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
    CONST VENDOR_DEVICE_PATH  *Ven;

    if ((DevicePathType (Node) != HARDWARE_DEVICE_PATH) ||
        (DevicePathSubType (Node) != HW_VENDOR_DP))
    {
      continue;
    }
    Ven = (CONST VENDOR_DEVICE_PATH *)Node;
    if (CompareGuid (&Ven->Guid, &gA3EmmcDpGuid)) {
      if (Name != NULL) *Name = L"eMMC (MSDC0)";
      return A3_HOST_EMMC;
    }
    if (CompareGuid (&Ven->Guid, &gA3SdDpGuid)) {
      if (Name != NULL) *Name = L"microSD (MSDC1)";
      return A3_HOST_SD;
    }
  }
  return A3_HOST_NONE;
}

//
// The two protocols a filesystem driver insists on before it will bind.
//
// rEFInd's own drivers check DiskIo as well as BlockIo before they attach
// (filesystems/fsw_efi.c, fsw_efi_DriverBinding_Supported: "we check for both
// DiskIO and BlockIO protocols"), and FatPkg does the same. So "BlockIo is
// there, DiskIo is not" is the one shape that would explain a volume the
// firmware can partition and enumerate - map -r lists it - but that no
// filesystem driver can ever read.
//
// The read test below is the other half: it is the only place in this
// application that reads volume data, and it answers "can the firmware read
// this volume at all", which no register peek can.
//
STATIC
VOID
ProbeFsStack (
  IN EFI_HANDLE             Handle,
  IN EFI_BLOCK_IO_PROTOCOL  *Blk,
  IN BOOLEAN                IsSdHost
  )
{
  EFI_DISK_IO_PROTOCOL             *DiskIo;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Sfs;
  EFI_STATUS                       Status;
  UINT8                            Buf[512];
  UINT16                           Magic;

  //
  // microSD only, on purpose.
  //
  // The eMMC path is the system's own disk and this application must never be
  // the thing that reads it: the whole point of Mt6771SdHostDxe being a separate
  // module is that nothing here can disturb MSDC0. The probe is only needed for
  // the card anyway - that is the volume rEFInd cannot read.
  //
  if (!IsSdHost) {
    Print (L"  probe: skipped (not the microSD controller)\n");
    return;
  }

  Status = gBS->HandleProtocol (Handle, &gEfiDiskIoProtocolGuid, (VOID **)&DiskIo);
  Print (L"  DiskIo: %s", EFI_ERROR (Status) ? L"NO" : L"yes");
  Status = gBS->HandleProtocol (Handle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Sfs);
  Print (L", SimpleFileSystem: %s\n", EFI_ERROR (Status) ? L"no" : L"YES");

  if ((Blk->Media == NULL) || (Blk->Media->BlockSize != 512)) {
    Print (
      L"  read test: skipped (BlockSize=%u)\n",
      (Blk->Media != NULL) ? Blk->Media->BlockSize : 0
      );
    return;
  }

  ZeroMem (Buf, sizeof (Buf));
  Status = Blk->ReadBlocks (Blk, Blk->Media->MediaId, 2, sizeof (Buf), Buf);
  if (EFI_ERROR (Status)) {
    Print (L"  read test: LBA 2 FAILED (%r)\n", Status);
    return;
  }

  //
  // An ext4 superblock starts at byte 1024 and its magic (0xEF53) sits at
  // 0x38 into it, i.e. byte 56 of LBA 2 on a volume with 512-byte blocks.
  //
  CopyMem (&Magic, Buf + 56, sizeof (Magic));
  Print (
    L"  read test: LBA 2 OK, magic @0x438 = 0x%04x %s\n",
    Magic,
    (Magic == 0xEF53) ? L"(ext4 superblock)" : L"(no ext4 superblock here)"
    );
}

STATIC
VOID
DumpBlockIo (
  IN EFI_HANDLE        Handle,
  IN EFI_BLOCK_IO_PROTOCOL  *Blk
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Dp;
  CONST CHAR16              *Host;
  UINT64                    Size;
  UINTN                     HostKind;

  Dp       = DevicePathFromHandle (Handle);
  Host     = NULL;
  HostKind = WhichHost (Dp, &Host);
  if (HostKind != A3_HOST_NONE) {
    Print (L"  host: %s\n", Host);
  }

  if (Blk->Media == NULL) {
    Print (L"  BlockIo: NO MEDIA\n");
    return;
  }
  Size = Blk->Media->LastBlock > 0
           ? MultU64x32 (Blk->Media->LastBlock + 1, Blk->Media->BlockSize)
           : 0;
  Print (L"  BlockIo: BlockSize=%u LastBlock=%llu Size=%lluMB RO=%a\n",
         Blk->Media->BlockSize,
         (UINT64)Blk->Media->LastBlock,
         DivU64x32 (Size, 1024 * 1024),
         Blk->Media->ReadOnly ? "YES" : "NO");

  ProbeFsStack (Handle, Blk, (BOOLEAN)(HostKind == A3_HOST_SD));
}

STATIC
EFI_STATUS
TryGpt (
  IN EFI_BLOCK_IO_PROTOCOL  *Blk
  )
{
  UINT8     *Buf;
  EFI_STATUS Status;
  UINTN     BlockSize;
  UINTN     i;
  CHAR16    Name[9];

  if ((Blk == NULL) || (Blk->Media == NULL)) return EFI_INVALID_PARAMETER;
  BlockSize = Blk->Media->BlockSize;
  if ((BlockSize < 512) || (BlockSize > 4096)) return EFI_UNSUPPORTED;

  Buf = AllocatePool (BlockSize);
  if (Buf == NULL) return EFI_OUT_OF_RESOURCES;

  // GPT header is LBA 1. Check signature "EFI PART".
  Status = Blk->ReadBlocks (Blk, Blk->Media->MediaId, 1, BlockSize, Buf);
  if (EFI_ERROR (Status)) {
    FreePool (Buf);
    return Status;
  }
  if (CompareMem (Buf, "EFI PART", 8) != 0) {
    Print (L"  GPT: no 'EFI PART' signature at LBA1\n");
    FreePool (Buf);
    return EFI_NOT_FOUND;
  }

  // Partition entries start at LBA 2, 128 bytes each; print first 8 names.
  Status = Blk->ReadBlocks (Blk, Blk->Media->MediaId, 2, BlockSize, Buf);
  if (!EFI_ERROR (Status)) {
    Print (L"  GPT: header OK, first partition entries:\n");
    for (i = 0; i + 128 <= BlockSize && i < 8 * 128; i += 128) {
      UINTN k;
      BOOLEAN Any = FALSE;
      for (k = 0; k < 72; k++) {
        if (Buf[i + 56 + k] != 0) { Any = TRUE; break; }
      }
      if (!Any) continue;
      for (k = 0; k < 8; k++) Name[k] = (CHAR16)Buf[i + 56 + k * 2];
      Name[8] = 0;
      Print (L"    %s\n", Name);
    }
  }
  FreePool (Buf);
  return EFI_SUCCESS;
}

/**
  Dump the MBR (or protective MBR) of a whole-disk block device.

  Added for the microSD bring-up: the card is MBR-partitioned with an ext4
  partition, so the firmware's FAT driver will never mount anything on it and
  the GPT dump above stays silent. Printing type/start/size of the four primary
  entries proves that the controller really reads the card's partition table,
  which is the difference between "a BlockIo appeared" and "the card's data is
  reachable". See docs/sdcard.md (UEFI section).
**/
STATIC
EFI_STATUS
TryMbr (
  IN EFI_BLOCK_IO_PROTOCOL  *Blk
  )
{
  UINT8       *Buf;
  EFI_STATUS   Status;
  UINTN        BlockSize;
  UINTN        i;
  UINT32       DiskSignature;
  UINT8        Type;
  UINT32       StartLba;
  UINT32       Sectors;

  if ((Blk == NULL) || (Blk->Media == NULL)) return EFI_INVALID_PARAMETER;
  if (Blk->Media->LogicalPartition) return EFI_UNSUPPORTED; // partitions have no MBR
  BlockSize = Blk->Media->BlockSize;
  if ((BlockSize < 512) || (BlockSize > 4096)) return EFI_UNSUPPORTED;

  Buf = AllocatePool (BlockSize);
  if (Buf == NULL) return EFI_OUT_OF_RESOURCES;

  Status = Blk->ReadBlocks (Blk, Blk->Media->MediaId, 0, BlockSize, Buf);
  if (EFI_ERROR (Status)) {
    Print (L"  MBR: read LBA0 failed %r\n", Status);
    FreePool (Buf);
    return Status;
  }
  if ((Buf[510] != 0x55) || (Buf[511] != 0xAA)) {
    Print (L"  MBR: no 55AA signature at LBA0\n");
    FreePool (Buf);
    return EFI_NOT_FOUND;
  }

  DiskSignature = (UINT32)Buf[440] | ((UINT32)Buf[441] << 8) |
                  ((UINT32)Buf[442] << 16) | ((UINT32)Buf[443] << 24);
  Print (L"  MBR: disk signature %08x, primary entries:\n", DiskSignature);

  for (i = 0; i < 4; i++) {
    UINT8 *E = Buf + 446 + i * 16;
    Type = E[4];
    StartLba = (UINT32)E[8] | ((UINT32)E[9] << 8) |
               ((UINT32)E[10] << 16) | ((UINT32)E[11] << 24);
    Sectors  = (UINT32)E[12] | ((UINT32)E[13] << 8) |
               ((UINT32)E[14] << 16) | ((UINT32)E[15] << 24);
    if ((Type == 0) || (Sectors == 0)) continue;
    Print (L"    [%u] type=%02x start=%u sectors=%u\n",
           i + 1, Type, StartLba, Sectors);
  }

  FreePool (Buf);
  return EFI_SUCCESS;
}

/**
  Did this copy get a -v / /v / V on its command line?

  Read from the loaded-image protocol rather than from the Shell's parameter
  protocol: that keeps this application free of a ShellPkg dependency and it
  works no matter who launched it. A leading '-' or '/' is required, so a stray
  "v" in a path cannot turn the verbose dump on by accident.
**/
STATIC
BOOLEAN
WantsVerbose (
  IN EFI_HANDLE  ImageHandle
  )
{
  EFI_LOADED_IMAGE_PROTOCOL  *LoadedImage;
  CONST CHAR16               *Options;

  LoadedImage = NULL;
  if (EFI_ERROR (gBS->HandleProtocol (
                       ImageHandle,
                       &gEfiLoadedImageProtocolGuid,
                       (VOID **)&LoadedImage
                       )))
  {
    return FALSE;
  }
  if ((LoadedImage == NULL) || (LoadedImage->LoadOptions == NULL) ||
      (LoadedImage->LoadOptionsSize < 2 * sizeof (CHAR16)))
  {
    return FALSE;
  }

  Options = (CONST CHAR16 *)LoadedImage->LoadOptions;
  while ((*Options == L' ') || (*Options == L'\t')) {
    Options++;
  }
  if ((*Options != L'-') && (*Options != L'/')) {
    return FALSE;
  }
  Options++;
  while (*Options != 0) {
    if ((*Options == L'v') || (*Options == L'V')) {
      return TRUE;
    }
    Options++;
  }
  return FALSE;
}

/**
  Read the MSDC1 register window and say whether it answers at all.

  This is the second pair of eyes the microSD bring-up needs. Mt6771SdHostDxe
  reads the same words from DXE dispatch; this application reads them from the
  Shell, after BDS, from a different module and at a different time. The two
  answers together are what separates the two remaining explanations for
  "UEFI cannot see the TF card":

    * driver live=0 and this live=0  -> the block really is not answering, and
      the question is what is supposed to wake it up (LK, a bus protector, a
      power domain). docs/sdcard-uefi-handoff.md section 4;
    * driver live=0 and this live=1  -> the block is fine and the driver's
      access path is not, which is a completely different bug.

  It also runs in images that contain no SD driver at all, where it answers a
  third question nobody has measured yet: does the window read 0 in a boot where
  nothing in UEFI ever touched MSDC1?

  Read-mostly on purpose. MSDC_INTEN is the one non-self-clearing register that
  proves writes land, so it is written with 1, read back, then restored to the
  value found, and MSDC_INT is cleared afterwards - a controller another driver
  owns is left exactly as it was found. On a dead block the writes are dropped,
  which is itself the answer.

  On the hang risk that cost #1170 its console: that was an *undecoded* address
  (topckgen, and the MSDC1 top block). This window is decoded - #1172 through
  #1180 read it in every full build and got 0 back rather than a hang - so the
  same access from here is the same class of access, just from another module.
**/
STATIC
VOID
PeekMsdc1 (
  VOID
  )
{
  UINTN   Base;
  UINT32  Cfg;
  UINT32  Ps;
  UINT32  IntEn;
  UINT32  Adv;
  UINT32  Back;

  Base = (UINTN)FixedPcdGet32 (PcdA3Msdc1MmioRegBase);
  if (Base == 0) {
    return;
  }

  Cfg   = MmioRead32 (Base + A3_MSDC_CFG);
  Ps    = MmioRead32 (Base + A3_MSDC_PS);
  IntEn = MmioRead32 (Base + A3_MSDC_INTEN);
  Adv   = MmioRead32 (Base + A3_SDC_ADV_CFG0);

  MmioWrite32 (Base + A3_MSDC_INTEN, 0x00000001u);
  Back = MmioRead32 (Base + A3_MSDC_INTEN);
  MmioWrite32 (Base + A3_MSDC_INTEN, IntEn);
  MmioWrite32 (Base + A3_MSDC_INT, 0xFFFFFFFFu);   // write 1 to clear

  Print (
    L"A3EmmcInfo: msdc1@%08x CFG=%08x PS=%08x INTEN=%08x\n",
    (UINT32)Base,
    Cfg,
    Ps,
    IntEn
    );
  Print (
    L"A3EmmcInfo: msdc1 ADV=%08x live=%u (INTEN 1->%08x)\n",
    Adv,
    (Back == 0x00000001u) ? 1u : 0u,
    Back
    );
}

EFI_STATUS
EFIAPI
A3EmmcInfoMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_HANDLE  *Handles = NULL;
  UINTN        Count = 0;
  UINTN        i;
  UINTN        EmmcCount = 0;
  UINTN        SdCount = 0;
  UINT64       SdBlocks = 0;
  UINTN        SdBlockSize = 0;
  BOOLEAN      Verbose;
  EFI_STATUS   Status;

  //
  // One line by default. startup.nsh runs this on every boot, so the normal
  // output has to be the verdict and nothing else - the per-handle dump is
  // ~4 lines each and a partitioned eMMC produces dozens of them, which buries
  // the one number the reader is looking for (microSD handles).
  //
  // "A3EmmcInfo -v" prints everything, for the rare case where the details are
  // what is being asked for.
  //
  //
  // Always, in both modes, and before anything else: two short lines that say
  // whether the microSD controller answers at all. The summary line stays last,
  // so "eMMC handles=..., microSD handles=..." is still the one the caller
  // reads. See PeekMsdc1() for what the two answers mean.
  //
  PeekMsdc1 ();

  Verbose = WantsVerbose (ImageHandle);
  if (Verbose) {
    Print (L"A3EmmcInfo: enumerate BlockIo devices (verbose)\n");
  }

  Status = gBS->LocateHandleBuffer (
                  ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || Count == 0) {
    if (Verbose) {
      Print (L"A3EmmcInfo: no BlockIo devices (%r)\n", Status);
    }
    Print (L"A3EmmcInfo: eMMC handles=0, microSD handles=0\n");
    return EFI_SUCCESS;
  }

  for (i = 0; i < Count; i++) {
    EFI_BLOCK_IO_PROTOCOL    *Blk = NULL;
    EFI_DEVICE_PATH_PROTOCOL *Dp;
    CONST CHAR16             *Host;
    A3_HOST_KIND              Kind;

    Status = gBS->HandleProtocol (
                    Handles[i], &gEfiBlockIoProtocolGuid, (VOID **)&Blk);
    if (EFI_ERROR (Status) || Blk == NULL) continue;

    Dp   = DevicePathFromHandle (Handles[i]);
    Kind = WhichHost (Dp, &Host);
    if (Kind == A3_HOST_EMMC) {
      EmmcCount++;
    } else if (Kind == A3_HOST_SD) {
      SdCount++;
      //
      // Geometry of the first microSD handle: the number the reader compares
      // against the card's nominal size. From EFI_BLOCK_IO_MEDIA, no I/O.
      //
      if ((SdBlocks == 0) && (Blk->Media != NULL)) {
        SdBlocks    = (UINT64)Blk->Media->LastBlock + 1;
        SdBlockSize = Blk->Media->BlockSize;
      }
    }

    if (!Verbose) {
      continue;
    }

    {
      CHAR16  *Text = (Dp != NULL) ? ConvertDevicePathToText (Dp, TRUE, TRUE) : NULL;

      Print (L"\n[%u] %s%s%s\n",
             i,
             Text != NULL ? Text : L"<no device path>",
             (Kind != A3_HOST_NONE) ? L"  <- " : L"",
             (Kind != A3_HOST_NONE) ? Host : L"");
      if (Text != NULL) {
        FreePool (Text);
      }
    }
    DumpBlockIo (Handles[i], Blk);
    TryGpt (Blk);
    TryMbr (Blk);
  }

  //
  // The verdict, in the one line the caller reads. The block count and size are
  // appended for the microSD handle, because "310 MB" is the difference between
  // "a BlockIo object exists" and "this card answered".
  //
  if (SdCount == 0) {
    Print (L"A3EmmcInfo: eMMC handles=%u, microSD handles=0\n", EmmcCount);
  } else {
    UINT64  Bytes;

    Bytes = (SdBlockSize != 0) ? MultU64x32 (SdBlocks, (UINT32)SdBlockSize) : 0;
    Print (
      L"A3EmmcInfo: eMMC handles=%u, microSD handles=%u (%lu blocks, %u MB)\n",
      EmmcCount,
      SdCount,
      SdBlocks,
      (UINT32)DivU64x32 (Bytes, 1024 * 1024)
      );
  }

  if (Handles != NULL) FreePool (Handles);
  return EFI_SUCCESS;
}
