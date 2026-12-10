/** @file
  Shared header for the OPPO A3 (PADT00, MediaTek MT6771) ACPI tables.

  This package is OFF BY DEFAULT.  Nothing here is compiled, and nothing is
  placed in the firmware volume, unless the platform is built with
  A3_ENABLE_ACPI=TRUE (see a3.dsc / a3.fdf / a3-acm.fdf).

  Design rules for every table in this directory:

  1. Values are HARD-CODED, not read from PCDs.  Every number carries the
     file:line in this repository that it came from, so a reader can check it
     without a build.  The authoritative sources are
       - work/linux-6.18.58/arch/arm64/boot/dts/mediatek/mt6771-oppo-a3.dts
         (the vendor DTB that LK actually boots this board with, decompiled;
          "DTS" below),
       - work/linux-6.18.58/arch/arm64/boot/dts/mediatek/mt6771.dtsi
         (the mainline description of the same SoC),
       - Silicon/MediaTek/MT8183Pkg/MT8183.dsc (the EDK2-side PCDs, which
         happen to agree with the DTS for GIC/timer; cited as cross-check).
     Nothing is copied from a template or from another SoC.

  2. Tables are written as EDK2 ".aslc" files: plain C data structures that
     the build compiles with the C compiler (BaseTools build rule
     "Acpi-Table-Code-File", *.aslc -> *.acpi) and then links as a blob.
     The DSDT is the one exception and is ".asl" (real AML, compiled by iasl
     through the "Acpi-Source-Language-File" rule) - see Dsdt.asl.

  3. The checksum byte is left 0.  AcpiTableDxe recomputes it when the table
     is installed (MdeModulePkg/Universal/Acpi/AcpiTableDxe/AcpiTableProtocol.c,
     "Calculate the checksum if the table is not FACS"), so a wrong checksum
     here cannot ship.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef A3_ACPI_TABLES_H_
#define A3_ACPI_TABLES_H_

#include <IndustryStandard/Acpi.h>

//
// OEM identification, identical in every table this package emits.
//
// OEM ID is 6 bytes, OEM Table ID is 8 bytes ("A3PADT00"): the project name
// plus the board code, so that `acpiview`, `acpidump` and
// /sys/firmware/acpi/tables/* are self-describing instead of showing the
// upstream MediaTek leftovers.
//
// NOTE: these are *this package's* values only.  The RSDP and XSDT OEM fields
// are filled by AcpiTableDxe from PcdAcpiDefaultOemId / PcdAcpiDefaultOemTableId
// (Silicon/MediaTek/MediaTekPkg/MediaTekCommonDsc.inc:59-62, which still say
// "MTK  " / "QCOMEDK2"), except that AcpiTableDxe overwrites the RSDP and XSDT
// OEM fields with the FADT's ones once the FADT is installed
// (AcpiTableProtocol.c, "RSDP OEM information is updated to match the FADT OEM
// information").  So in practice these values win for the whole table set.
// TODO: change the two PCDs as well if a fully consistent identity is wanted
// (it does not affect behaviour).
//
#define A3_ACPI_OEM_ID            'A','3','P','A','D','T'                          // OEMID, 6 bytes
#define A3_ACPI_OEM_TABLE_ID      SIGNATURE_64 ('A','3','P','A','D','T','0','0')   // OEM Table ID, 8 bytes
#define A3_ACPI_OEM_REVISION      0x00000001
#define A3_ACPI_CREATOR_ID        SIGNATURE_32 ('O','P','P','O')
#define A3_ACPI_CREATOR_REVISION  0x00000001

//
// Common ACPI table header, as defined by EFI_ACPI_DESCRIPTION_HEADER.
// Same shape as ArmPkg/SgiPkg's ARM_ACPI_HEADER macro, but self-contained so
// that this package depends on nothing outside MdePkg.
//
#define A3_ACPI_HEADER(Signature, Type, Revision) {              \
    Signature,                        /* UINT32 Signature */     \
    sizeof (Type),                    /* UINT32 Length */        \
    Revision,                         /* UINT8  Revision */      \
    0,                                /* UINT8  Checksum (AcpiTableDxe fixes it) */ \
    { A3_ACPI_OEM_ID },               /* UINT8  OemId[6] */      \
    A3_ACPI_OEM_TABLE_ID,             /* UINT64 OemTableId */    \
    A3_ACPI_OEM_REVISION,             /* UINT32 OemRevision */   \
    A3_ACPI_CREATOR_ID,               /* UINT32 CreatorId */     \
    A3_ACPI_CREATOR_REVISION          /* UINT32 CreatorRevision */ \
  }

//
// DT interrupt encoding -> ACPI GSIV.  Two conversions are used everywhere in
// this package and they are the ones that go wrong most often:
//
//   DTS  interrupts = <0 N 8>   (GIC SPI N, level, active high)
//        ACPI GSIV = 32 + N
//   DTS  interrupts = <1 N 8>   (GIC PPI N, level, active high)
//        ACPI GSIV = 16 + N
//
// Both are spelled out again next to every value below, with the raw cell.
//
#define A3_ACPI_GIC_SPI_TO_GSIV(Spi)  (32 + (Spi))
#define A3_ACPI_GIC_PPI_TO_GSIV(Ppi)  (16 + (Ppi))

#endif // A3_ACPI_TABLES_H_
