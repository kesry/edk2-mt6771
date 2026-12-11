#!/usr/bin/env python3
import datetime
import logging
import os
import uuid
import subprocess
import gzip
import shutil
import struct
import zlib
import logging

from io import StringIO
from pathlib import Path

from edk2toolext import edk2_logging
from edk2toolext.environment import shell_environment
from edk2toolext.environment.uefi_build import UefiBuilder
from edk2toolext.invocables.edk2_platform_build import BuildSettingsManager
from edk2toolext.invocables.edk2_pr_eval import PrEvalSettingsManager
from edk2toolext.invocables.edk2_setup import (RequiredSubmodule, SetupSettingsManager)
from edk2toolext.invocables.edk2_update import UpdateSettingsManager
from edk2toolext.invocables.edk2_parse import ParseSettingsManager
from edk2toollib.utility_functions import RunCmd

# ####################################################################################### #
#                                Common Configuration                                     #
# ####################################################################################### #
class CommonPlatform ():
    PackagesSupported = ("A3Pkg",)
    ArchSupported = ("AARCH64")
    TargetsSupported = ("DEBUG", "RELEASE")
    Scopes = ('a3', 'gcc_aarch64_linux', 'edk2-build')
    WorkspaceRoot = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
    PackagesPath = (
        "Platform/OPPO",
        "Common/edk2",
        "Common/edk2-platforms",
        "Silicon/MediaTek"
    )

# ####################################################################################### #
#                         Configuration for Update & Setup                                #
# ####################################################################################### #
class SettingsManager (UpdateSettingsManager, SetupSettingsManager, PrEvalSettingsManager, ParseSettingsManager):

    def GetPackagesSupported (self):
        return CommonPlatform.PackagesSupported

    def GetArchitecturesSupported (self):
        return CommonPlatform.ArchSupported

    def GetTargetsSupported (self):
        return CommonPlatform.TargetsSupported

    def GetRequiredSubmodules (self):
        return [
            RequiredSubmodule ("Common/edk2", True),
        ]

    def SetArchitectures (self, list_of_requested_architectures):
        unsupported = set(list_of_requested_architectures) - set(self.GetArchitecturesSupported())

        if (len(unsupported) > 0):
            errorString = ("Unsupported Architecture Requested: " + " ".join(unsupported))
            logging.critical (errorString)
            raise Exception (errorString)

        self.ActualArchitectures = list_of_requested_architectures

    def GetWorkspaceRoot (self):
        return CommonPlatform.WorkspaceRoot

    def GetActiveScopes (self):
        return CommonPlatform.Scopes

    def FilterPackagesToTest (self, changedFilesList: list, potentialPackagesList: list) -> list:
        build_these_packages = []
        possible_packages = potentialPackagesList.copy ()

        for f in changedFilesList:
            if "BaseTools" in f:
                if os.path.splitext(f) not in [".txt", ".md"]:
                    build_these_packages = possible_packages
                    break

            if "platform-build-run-steps.yml" in f:
                build_these_packages = possible_packages
                break

        return build_these_packages

    def GetPlatformDscAndConfig (self) -> tuple:
        # USB_MODE selects which USB driver the FDF carries, so it also selects
        # the platform description.
        if os.environ.get("USB_MODE", "OTG").upper() == "ACM":
            return ("A3Pkg/a3-acm.dsc", {})
        return ("A3Pkg/a3.dsc", {})

    def GetName (self):
        return "a3"

    def GetPackagesPath (self):
        return CommonPlatform.PackagesPath

# ####################################################################################### #
#                         Actual Configuration for Platform Build                         #
# ####################################################################################### #
class PlatformBuilder (UefiBuilder, BuildSettingsManager):
    def __init__ (self):
        UefiBuilder.__init__ (self)

    def AddCommandLineOptions (self, parserObj):
        parserObj.add_argument('-a', "--arch", dest="build_arch", type=str, default="AARCH64", help="Optional - CSV of architecture to build. AARCH64 is used for PEI and DXE and is the only valid option for this platform.")
        # Build defines, e.g. --define A3_ENABLE_ACPI=TRUE. stuart has no -D, so
        # they are translated to BLD_*_<name> in SetPlatformEnv, which is how the
        # EDK2 build receives -D <name>=<value>.
        parserObj.add_argument('--define', dest="build_define", action="append", metavar="KEY=VALUE", default=[], help="Build define, repeatable. Becomes -D KEY=VALUE for the EDK2 build.")

    def RetrieveCommandLineOptions (self, args):
        if args.build_arch.upper() != "AARCH64":
            raise Exception("Invalid Arch Specified.  Please see comments in PlatformBuild.py::PlatformBuilder::AddCommandLineOptions")
        self._defines = []
        for item in (args.build_define or []):
            if "=" not in item:
                raise Exception("--define expects KEY=VALUE, got '%s'" % item)
            k, v = item.split("=", 1)
            if not k:
                raise Exception("--define expects a name before '=', got '%s'" % item)
            self._defines.append((k, v))

    def GetWorkspaceRoot (self):
        return CommonPlatform.WorkspaceRoot

    def GetPackagesPath (self):
        result = [ shell_environment.GetBuildVars().GetValue("FEATURE_CONFIG_PATH", "") ]

        for a in CommonPlatform.PackagesPath:
            result.append(a)

        return result

    def GetActiveScopes (self):
        return CommonPlatform.Scopes

    def GetName (self):
        return "a3"

    def GetLoggingLevel (self, loggerType):
        return logging.INFO
        return super().GetLoggingLevel(loggerType)

    def GetLatestCommit (self):
        try:
            result = subprocess.run (
                ['git', 'describe', '--tags', '--always'],
                check=True,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True
            )
            return result.stdout.strip()
        except:
            return "Unknown"

    def SetPlatformEnv (self):
        logging.debug ("PlatformBuilder SetPlatformEnv")

        git_commit = self.GetLatestCommit ()

        if os.environ.get("USB_MODE", "OTG").upper() == "ACM":
            self.env.SetValue ("PRODUCT_NAME", "a3acm", "Platform Hardcoded")
            self.env.SetValue ("ACTIVE_PLATFORM", "A3Pkg/a3-acm.dsc", "Platform Hardcoded")
        else:
            self.env.SetValue ("PRODUCT_NAME", "a3", "Platform Hardcoded")
            self.env.SetValue ("ACTIVE_PLATFORM", "A3Pkg/a3.dsc", "Platform Hardcoded")
        self.env.SetValue ("TARGET_ARCH", "AARCH64", "Platform Hardcoded")
        self.env.SetValue ("TOOL_CHAIN_TAG", "CLANG38", "set default to clang38")
        self.env.SetValue ("EMPTY_DRIVE", "FALSE", "Default to false")
        self.env.SetValue ("RUN_TESTS", "FALSE", "Default to false")
        self.env.SetValue ("SHUTDOWN_AFTER_RUN", "FALSE", "Default to false")
        for _k, _v in getattr (self, "_defines", []):
            self.env.SetValue ("BLD_*_" + _k, _v, "from --define")
        self.env.SetValue ("BLD_*_BUILDID_STRING", "Unknown", "Default")
        self.env.SetValue ("BUILDREPORTING", "TRUE", "Enabling build report")
        self.env.SetValue ("BUILDREPORT_TYPES", "PCD DEPEX FLASH BUILD_FLAGS LIBRARY FIXED_ADDRESS HASH", "Setting build report types")
        self.env.SetValue ("BLD_*_FD_BASE", "0x50000000", "Default")
        self.env.SetValue ("BLD_*_FD_SIZE", "0x00700000", "Default")
        self.env.SetValue ("BLD_*_FIRMWARE_VER", git_commit, "Latest commit")

        return 0

    def PlatformPreBuild (self):
        return 0

    def PlatformGetOutDir (self):
        target = self.env.GetValue("TARGET")
        toolchain = self.env.GetValue("TOOL_CHAIN_TAG")
        output_dir = self.env.GetValue("OUTPUT_DIRECTORY")
        return os.path.join(output_dir, f"{target}_{toolchain}")

    def PlatformBuildBootShim (self):
        edk2_logging.log_progress("Building BootShim")

        fd_base = self.env.GetValue("BLD_*_FD_BASE")
        fd_size = self.env.GetValue("BLD_*_FD_SIZE")

        try:
            subprocess.run(
                ["make", "-C", "BootShim", f"UEFI_BASE={fd_base}", f"UEFI_SIZE={fd_size}"],
                check=True
            )
        except subprocess.CalledProcessError:
            logging.critical(f"BootShim build failed!")
            return 1

        return 0

    def PlatformPostBuildBootShim (self):
        edk2_logging.log_progress("BootShim PostBuild")

        output_dir = self.PlatformGetOutDir()
        platform = self.env.GetValue("PRODUCT_NAME")
        fd_path = os.path.join(output_dir, "FV", f"{platform.upper()}_UEFI.fd")
        shimmed_output = fd_path + ".shimmed"

        try:
            with open("BootShim/BootShim.bin", 'rb') as shim, \
                open(fd_path, 'rb') as fd, \
                open(shimmed_output, 'wb') as out_file:
                out_file.write(shim.read())
                out_file.write(fd.read())
        except Exception as e:
            logging.critical(f"Failed to create shimmed FD: {e}")
            return 1
        
        return 0
    
    def PlatformAppendDtb (self):
        platform = self.env.GetValue("PRODUCT_NAME")
        platform_dir = os.path.dirname(os.path.abspath(__file__))
        fd_path = os.path.join(self.PlatformGetOutDir(), "FV", f"{platform.upper()}_UEFI.fd.shimmed.gz")
        blob_dir = os.path.join(platform_dir, "Blob")
        dtb = os.path.join(blob_dir, "a3-v186-tgpio.dtb")
        appended_output = fd_path + ".dtb"

        try:
            with open(dtb, 'rb') as dt, \
                open(fd_path, 'rb') as fd, \
                open(appended_output, 'wb') as out_file:
                out_file.write(fd.read())
                out_file.write(dt.read())
        except Exception as e:
            logging.critical(f"Failed to append dtb: {e}")
            return 1
        
        return 0

    def PlatformCompressFd (self):
        edk2_logging.log_progress("Compressing FD")

        platform = self.env.GetValue("PRODUCT_NAME")
        output_dir = self.PlatformGetOutDir()
        fd_path = os.path.join(output_dir, "FV", f"{platform.upper()}_UEFI.fd.shimmed")
        fd_gz_path = fd_path + ".gz"

        try:
            # Match mainline-linux-mt6771/script/a3-prep-kernel.py exactly:
            # gzip header 1f 8b 08 00 00 00 00 00 02 03 (no FNAME field).
            # LK on OPPO A3 is strict about the boot image layout; python's
            # gzip.open(path,'wb') stores the source filename in the gzip
            # header (FLG=0x08), which the stock image does not have.
            with open(fd_path, 'rb') as f_in:
                raw = f_in.read()
            co = zlib.compressobj(1, zlib.DEFLATED, -15, 1)
            body = co.compress(raw) + co.flush()
            hdr = b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x03"
            trl = struct.pack("<II", zlib.crc32(raw) & 0xffffffff, len(raw) & 0xffffffff)
            with open(fd_gz_path, 'wb') as f_out:
                f_out.write(hdr + body + trl)
        except Exception as e:
            logging.critical(f"Gzip compression failed: {e}")
            return 1

        return 0

    def PlatformBuildBootImage (self):
        edk2_logging.log_progress("Building MT6771 boot.img")

        platform = self.env.GetValue("PRODUCT_NAME")

        # USB mode selects which USB driver the FDF places in the firmware and
        # therefore which image we emit:
        #   OTG -> Build/boot-uefi-otg.img   (xHCI host stack + VBUS attempt)
        #   ACM -> Build/boot-uefi-acm.img   (CDC-ACM device / serial console)
        usb_mode = os.environ.get("USB_MODE", "OTG").upper()
        if usb_mode not in ("OTG", "ACM"):
            logging.critical(f"Unsupported USB_MODE '{usb_mode}' (expected OTG or ACM)")
            return 1
        bootimg_out = os.path.join("Build", f"boot-uefi-{usb_mode.lower()}.img")

        # BootShim + compressed UEFI FD, with the validated A3 DTB appended to
        # the kernel region. Mainline-linux-mt6771 proved LK needs the DTB in
        # two places and behind the 64-byte MTK DTB header; Tools/mkbootimg-a3.py
        # reproduces that layout from the original stock boot.img.
        fd_path = os.path.join(self.PlatformGetOutDir(), "FV", f"{platform.upper()}_UEFI.fd.shimmed.gz")
        platform_dir = os.path.dirname(os.path.abspath(__file__))
        blob_dir = os.path.join(platform_dir, "Blob")
        dtb = os.path.join(blob_dir, "a3-v186-tgpio.dtb")
        ramdisk = os.path.join(blob_dir, "ramdisk")
        vbmeta = os.path.join(blob_dir, "stock-vbmeta.bin")
        packager = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))), "Tools", "mkbootimg-a3.py")

        try:
            subprocess.run(
                ["python3", packager,
                 "--kernel", fd_path,
                 "--ramdisk", ramdisk,
                 "--dtb", dtb,
                 "--stock-vbmeta", vbmeta,
                 "--output", bootimg_out],
                check=True
            )
        except subprocess.CalledProcessError:
            logging.critical("boot.img build failed!")
            return 1

        logging.info("=========== SUCCESS! ===========")
        logging.info("Output boot.img written to: " + bootimg_out)
        logging.info("================================")

        return 0

    def PlatformPostBuild (self):
        steps = [
            self.PlatformBuildBootShim,
            self.PlatformPostBuildBootShim,
            self.PlatformCompressFd,
            self.PlatformAppendDtb,
            self.PlatformBuildBootImage
        ]

        for step in steps:
            status = step()
            if status:
                return status

        return 0

    def FlashRomImage (self):
        return 0

if __name__ == "__main__":
    import argparse
    import sys

    from edk2toolext.invocables.edk2_platform_build import Edk2PlatformBuild
    from edk2toolext.invocables.edk2_setup import Edk2PlatformSetup
    from edk2toolext.invocables.edk2_update import Edk2Update

    SCRIPT_PATH = os.path.relpath (__file__)

    parser = argparse.ArgumentParser (add_help=False)

    parse_group = parser.add_mutually_exclusive_group()

    parse_group.add_argument ("--update", "--UPDATE", action='store_true', help="Invokes stuart_update")
    parse_group.add_argument ("--setup",  "--SETUP",  action='store_true', help="Invokes stuart_setup")

    args, remaining = parser.parse_known_args()

    new_args = ["stuart", "-c", SCRIPT_PATH]
    new_args = new_args + remaining

    sys.argv = new_args

    if args.setup:
        Edk2PlatformSetup().Invoke()
    elif args.update:
        Edk2Update().Invoke()
    else:
        Edk2PlatformBuild().Invoke()
