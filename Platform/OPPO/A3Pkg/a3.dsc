[Defines]
  PLATFORM_NAME                  = a3
  PLATFORM_GUID                  = 6F5C4E7B-3E9A-4A2B-8A3E-4B8B05D1A3F7
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010019
  OUTPUT_DIRECTORY               = Build/$(PLATFORM_NAME)
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = DEBUG|RELEASE
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = A3Pkg/a3.fdf
  DEVICE_DXE_FV_COMPONENTS       = A3Pkg/a3.fdf.inc
  #
  # ACPI tables (Platform/OPPO/A3Pkg/AcpiTables).  OFF by default, and "off"
  # means: the tables are not compiled, no FFS file is added to the firmware
  # volume, PcdAcpiTableStorageFile is not defined, and AcpiPlatformDxe keeps
  # aborting on the missing storage file exactly as it does today.  The default
  # build therefore produces a byte-for-byte identical firmware.
  #
  # Turn it on with -D A3_ENABLE_ACPI=TRUE on the build command line (a
  # command-line -D beats this default in both the DSC and the FDF parsers), or
  # by flipping the value here for a one-off build.
  #
  # The three places that must agree, all guarded by this macro:
  #   a3.dsc   : this define, the AcpiTables.inf component, PcdAcpiTableStorageFile
  #   a3.fdf   : the ACPITABLE FFS file
  #   a3-acm.dsc / a3-acm.fdf : same two, for the ACM build
  # Same mechanism as USE_PHYSICAL_TIMER / HAS_BROKEN_TIMER in
  # Silicon/MediaTek/MT8183Pkg/MT8183.dsc:20-21, which
  # MediaTekCommonDsc.inc:106/147 test with "!if $(...) == TRUE".
  #
  A3_ENABLE_ACPI                 = FALSE

  #
  # Experimental microSD (MSDC1) driver. OFF BY DEFAULT, and that is a safety
  # rule, not a preference: when it IS built, the module is in FvMain and the BDS
  # dispatches it during ordinary boot, which is a code path the shipping
  # firmware does not have and cannot be allowed to depend on. Build #1162 put it
  # in the default image and black-screened a remotely-operated device, which
  # could only be recovered over fastboot.
  #
  # FALSE (default): the component is not built, the FFS is not in FvMain, and
  #                  the firmware is behaviourally identical to the one that boots.
  # TRUE           : built and packed, for a dedicated test image only. The CI
  #                  publishes it as its own artifact (see .github/workflows/
  #                  build.yml, "Build OTG image with the microSD host probe").
  #
  # Enable with -D A3_ENABLE_SD_HOST=TRUE on the build command line, the same way
  # A3_ENABLE_ACPI works; a command-line -D beats this default in both parsers.
  # The two places that must agree: this define + the [Components] entry below,
  # and the INF line in a3.fdf.
  #
  A3_ENABLE_SD_HOST              = FALSE

  #
  # Which build of that module, orthogonal to whether it is built at all:
  #
  #   A3_ENABLE_SD_HOST=FALSE                      -> module not built (daily image)
  #   A3_ENABLE_SD_HOST=TRUE, A3_SD_HOST_FULL=FALSE -> probe: prints, arms the
  #                                                   reprint timer, touches no
  #                                                   hardware (the proven-safe one)
  #   A3_ENABLE_SD_HOST=TRUE, A3_SD_HOST_FULL=TRUE  -> full bring-up: PMIC gate,
  #                                                   MSDC1, identification, CSD,
  #                                                   data path, BlockIo
  #
  # It reaches the C preprocessor as -DA3_SD_PROBE_ONLY=1|0 through the
  # component's <BuildOptions> block below (the DSC is where per-module compiler
  # flags live; there is no -D of that kind for C in the FDF). The module's own
  # #ifndef keeps an unadorned build a probe - the safe direction - so if this
  # plumbing ever breaks, the full image silently becomes a probe image, which
  # the entry point's first line ("full build reached") makes visible instead of
  # dangerous.
  #
  A3_SD_HOST_FULL                = FALSE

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
  # Points AcpiPlatformDxe at the FFS file that carries the tables.  This is
  # the PCD that makes the difference between "ACPI drivers present but idle"
  # (today) and "tables published": without it AcpiPlatformDxe returns
  # EFI_ABORTED before installing anything
  # (MdeModulePkg/Universal/Acpi/AcpiPlatformDxe/AcpiPlatform.c:88-95, :184-187).
  #
  # The GUID is AcpiTables.inf's FILE_GUID, which is also the PCD's own default
  # (MdeModulePkg.dec:1172); it is spelled out here so that the whole switch is
  # visible in this file.
  #
  # THIS LINE MUST STAY INSIDE THE !if.  Outside it, a default build would
  # point AcpiPlatformDxe at a file that is not in the FV - harmless in itself,
  # but it would also make the intent of the switch impossible to audit.
  #
  gEfiMdeModulePkgTokenSpaceGuid.PcdAcpiTableStorageFile|{ 0x25, 0x4e, 0x37, 0x7e, 0x01, 0x8e, 0xee, 0x4f, 0x87, 0xf2, 0x39, 0xc, 0x23, 0xc6, 0x6, 0xcd }
!endif

[LibraryClasses]
  PlatformMemoryMapLib|A3Pkg/Library/PlatformMemoryMapLib/PlatformMemoryMapLib.inf
  NonDiscoverableDeviceRegistrationLib|MdeModulePkg/Library/NonDiscoverableDeviceRegistrationLib/NonDiscoverableDeviceRegistrationLib.inf
  #
  # [port] Volume up/down and power keys, through the vendor two-stage framework:
  #   GenericKeypadDeviceDxe produces KEYPAD_DEVICE_PROTOCOL (+ its device path),
  #   KeypadDxe consumes it and installs SimpleTextIn/SimpleTextInputEx,
  #   this library is the part that actually samples the pads and the PMIC.
  #
  # Doing the console registration in a driver of our own is what blanked the panel three
  # times over: any handle we add or repoint leaves the firmware console without an output
  # device. Letting the vendor modules do it keeps their assumptions intact.
  #
  KeypadDeviceImplLib|MediaTekPkg/Library/KeypadDeviceImplLib/KeypadDeviceImplLib.inf

[Components.common]
  MediaTekPkg/Drivers/GenericKeypadDeviceDxe/GenericKeypadDeviceDxe.inf
  MediaTekPkg/Drivers/KeypadDxe/KeypadDxe.inf
  MediaTekPkg/Drivers/Mt6771UsbAcmDxe/Mt6771UsbAcmDxe.inf
  MediaTekPkg/Drivers/Mt6771VbusDxe/Mt6771VbusDxe.inf
  MediaTekPkg/Drivers/Mt6771UsbHostDxe/Mt6771UsbHostDxe.inf
  MdeModulePkg/Bus/Pci/NonDiscoverablePciDeviceDxe/NonDiscoverablePciDeviceDxe.inf
  MdeModulePkg/Bus/Pci/XhciDxe/XhciDxe.inf
  MediaTekPkg/Drivers/Mt6771MmcHostDxe/Mt6771MmcHostDxe.inf
!if $(A3_ENABLE_SD_HOST) == TRUE
  #
  # Experimental MSDC1/microSD host. Guarded because it is exactly the module
  # that black-screened the device in build #1162; the default image must not
  # carry it. See the A3_ENABLE_SD_HOST comment in [Defines].
  #
  # A3_SD_HOST_FULL picks the build of the module: FALSE = probe (prints and
  # returns, proven not to disturb the boot), TRUE = full bring-up. Both live in
  # the same source; only the preprocessor define differs.
  #
  MediaTekPkg/Drivers/Mt6771SdHostDxe/Mt6771SdHostDxe.inf {
    <BuildOptions>
!if $(A3_SD_HOST_FULL) == TRUE
      *_*_*_CC_FLAGS = -DA3_SD_PROBE_ONLY=0
!else
      *_*_*_CC_FLAGS = -DA3_SD_PROBE_ONLY=1
!endif
  }
!endif
  MediaTekPkg/Drivers/Mt6771MmcDiagDxe/Mt6771MmcDiagDxe.inf
  MediaTekPkg/Drivers/A3UsbProbeDxe/A3UsbProbeDxe.inf
  MediaTekPkg/Drivers/A3UsbKbDxe/A3UsbKbDxe.inf
  MediaTekPkg/Drivers/A3KeysDxe/A3KeysDxe.inf
  MediaTekPkg/Applications/A3EmmcInfo/A3EmmcInfo.inf
  #
  # Restart / power off as standalone EFI applications.
  #
  # They exist because rEFInd's own reboot/shutdown are *tools*, drawn in the
  # second row of its menu, and this board cannot reach that row: it has three
  # buttons and the volume keys send Left/Right, which stay in the first row
  # (docs/refind.md 3.2).  As ordinary rEFInd "menuentry"/"loader" targets they
  # become normal entries in the first row, reachable by walking Left/Right.
  #
  # Listed here so that they are BUILT - and deliberately not listed in a3.fdf,
  # because they are not firmware: they ship on the ESP as
  # \EFI\tools\A3Reboot.efi and \EFI\tools\A3Shutdown.efi (Tools/mkesp.sh) and
  # nothing in the firmware volume launches them.  Putting them in the FV would
  # only spend flash on two binaries the firmware never touches, and it would
  # make the firmware image differ for a reason that has nothing to do with the
  # firmware.
  #
  # Consequence for the build: because they are not in the FV, the .efi files
  # exist only in the build tree
  # (Build/a3/<TARGET>_CLANG38/AARCH64/MediaTekPkg/Applications/<App>/...),
  # and that is where .github/workflows/build.yml picks them up from.
  #
  MediaTekPkg/Applications/A3Reboot/A3Reboot.inf
  MediaTekPkg/Applications/A3Shutdown/A3Shutdown.inf
  EmbeddedPkg/Universal/MmcDxe/MmcDxe.inf

!if $(A3_ENABLE_ACPI) == TRUE
  #
  # ACPI table sources.  USER_DEFINED module: no code, just the tables that the
  # FDF packs into one FFS file.  AcpiTableDxe / AcpiPlatformDxe themselves are
  # already unconditionally in the FV (a3.fdf:198-201 and
  # MediaTekCommonDsc.inc:457-461) and must stay there: removing them would
  # change today's firmware image.
  #
  A3Pkg/AcpiTables/AcpiTables.inf
!endif

!include Silicon/MediaTek/MT8183Pkg/MT8183.dsc
