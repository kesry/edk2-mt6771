[Defines]
  PLATFORM_NAME                  = a3acm
  PLATFORM_GUID                  = 6F5C4E7B-3E9A-4A2B-8A3E-4B8B05D1A3F7
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010019
  OUTPUT_DIRECTORY               = Build/$(PLATFORM_NAME)
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = DEBUG|RELEASE
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = A3Pkg/a3-acm.fdf
  DEVICE_DXE_FV_COMPONENTS       = A3Pkg/a3.fdf.inc
  #
  # ACPI tables (Platform/OPPO/A3Pkg/AcpiTables).  OFF by default; "off" means
  # no table is compiled, no FFS file is added to the firmware volume and
  # PcdAcpiTableStorageFile stays undefined, so AcpiPlatformDxe keeps aborting
  # on the missing storage file exactly as it does today.
  # Turn on with -D A3_ENABLE_ACPI=TRUE, or flip this value for a one-off
  # build.  See the longer comment in a3.dsc.
  #
  A3_ENABLE_ACPI                 = FALSE

[PcdsFixedAtBuild.common]
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x40000000
  gArmTokenSpaceGuid.PcdSystemMemorySize|0x100000000 # 4GB
  gArmTokenSpaceGuid.PcdCpuVectorBaseAddress|0x40C40000
  gEmbeddedTokenSpaceGuid.PcdPrePiStackBase|0x40C00000
  gEmbeddedTokenSpaceGuid.PcdPrePiStackSize|0x00040000
  gMediaTekTokenSpaceGuid.PcdUefiMemPoolBase|0x40C50000
  gMediaTekTokenSpaceGuid.PcdUefiMemPoolSize|0x075b0000

  # LK-injected simple-framebuffer (decoded from vendor/a3-v186-tgpio.dtb):
  #   base 0x77440000, 16 MiB, 1080x2280, stride 0x1100 (4352 B = 1088 px),
  #   format a8r8g8b8.
  # SimpleFbDxe computes pitch as Width * 4, so Width must be 1088 to match
  # LK's stride; 1080 would skew every row by 32 bytes.
  gMediaTekTokenSpaceGuid.PcdMipiFrameBufferWidth|1088
  gMediaTekTokenSpaceGuid.PcdMipiFrameBufferHeight|2280
  gMediaTekTokenSpaceGuid.PcdMipiFrameBufferAddress|0x77440000

!if $(A3_ENABLE_ACPI) == TRUE
  #
  # AcpiPlatformDxe's table source.  Must stay inside the guard: this is the
  # PCD that turns "ACPI drivers present but idle" into "tables published".
  # GUID = AcpiTables.inf's FILE_GUID = the PCD's own default (MdeModulePkg.dec:1172).
  #
  gEfiMdeModulePkgTokenSpaceGuid.PcdAcpiTableStorageFile|{ 0x25, 0x4e, 0x37, 0x7e, 0x01, 0x8e, 0xee, 0x4f, 0x87, 0xf2, 0x39, 0xc, 0x23, 0xc6, 0x6, 0xcd }
!endif

[LibraryClasses]
  PlatformMemoryMapLib|A3Pkg/Library/PlatformMemoryMapLib/PlatformMemoryMapLib.inf
  NonDiscoverableDeviceRegistrationLib|MdeModulePkg/Library/NonDiscoverableDeviceRegistrationLib/NonDiscoverableDeviceRegistrationLib.inf

[Components.common]
  MediaTekPkg/Drivers/Mt6771UsbAcmDxe/Mt6771UsbAcmDxe.inf
  MediaTekPkg/Drivers/Mt6771VbusDxe/Mt6771VbusDxe.inf
  MediaTekPkg/Drivers/Mt6771UsbHostDxe/Mt6771UsbHostDxe.inf
  MdeModulePkg/Bus/Pci/NonDiscoverablePciDeviceDxe/NonDiscoverablePciDeviceDxe.inf
  MdeModulePkg/Bus/Pci/XhciDxe/XhciDxe.inf
  MediaTekPkg/Drivers/Mt6771MmcHostDxe/Mt6771MmcHostDxe.inf
  MediaTekPkg/Drivers/Mt6771MmcDiagDxe/Mt6771MmcDiagDxe.inf
  # Volume up/down and power as a UEFI keyboard. GRUB reads its input from the
  # UEFI console and this board has no other keys, so without this module the
  # menu cannot be operated at all. It was missing from this DSC while a3.dsc
  # already had it, which is why the volume keys did nothing in GRUB.
  MediaTekPkg/Drivers/A3KeysDxe/A3KeysDxe.inf
  EmbeddedPkg/Universal/MmcDxe/MmcDxe.inf

!if $(A3_ENABLE_ACPI) == TRUE
  #
  # ACPI table sources (USER_DEFINED module, no code).  AcpiTableDxe /
  # AcpiPlatformDxe are already unconditionally in the FV and stay there.
  #
  A3Pkg/AcpiTables/AcpiTables.inf
!endif

!include Silicon/MediaTek/MT8183Pkg/MT8183.dsc
