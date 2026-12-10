/** @file
  Differentiated System Description Table (DSDT) for the OPPO A3 (PADT00, MT6771).

  ==========================================================================
  PROVENANCE
  ==========================================================================
  Every address and interrupt below was read out of this repository, not from a
  template:

  - work/linux-6.18.58/arch/arm64/boot/dts/mediatek/mt6771-oppo-a3.dts
    ("DTS" below; the decompiled vendor DTB that LK boots this board with).
  - work/linux-6.18.58/arch/arm64/boot/dts/mediatek/mt6771.dtsi (mainline SoC
    description, for the nodes the vendor DTB lacks).
  - docs/emmc-timing.md, docs/pmic-mt6358.md, docs/keys.md, docs/wifi.md for the
    board-specific facts (VCCQ, PMIC model, GPIO numbers).

  Interrupt encoding: the DTS uses `interrupts = <0 N 8>` = GIC SPI N, level,
  active high, and ACPI GSIV = 32 + N.  `interrupts = <1 N 8>` is PPI N and
  GSIV = 16 + N.  Each device below repeats the raw cell it came from.

  ==========================================================================
  _HID STRATEGY (docs/uefi-acpi.md 3.1)
  ==========================================================================
  - Scheme B (PRP0001 + _DSD "compatible") for everything MediaTek: it reuses
    the existing OF match tables, so a driver only needs an acpi_match_table /
    device_property_read_* conversion, not a new HID.
  - Scheme A (a standard HID) only where Linux already has an ACPI binding:
    xHCI (PNP0D10, drivers/usb/host/xhci-plat.c:622-627).
  - The _DSD property UUID is the Device Properties UUID
    daffd814-6eba-4d8c-8a91-bc9bbf4aa301 (arm-acpi.rst: "Linux should only use
    the _DSD Device Properties UUID").

  ==========================================================================
  PHASES (docs/uefi-acpi.md 7)
  ==========================================================================
  PHASE 1  UART0/1/2                  - only needs SPCR for earlycon today; the
                                        namespace nodes are for the real console
  PHASE 2  PMIC/MT6358, GPIO, MMC0/1, I2C0..I2CB   - storage + power + buses
  PHASE 3  SPI0..5, XHCI, USB3, USBP, SCPSYS       - peripherals + power domains

  NOT here on purpose (see docs/uefi-acpi.md for why):
    - GIC and the generic timer: they live in MADT/GTDT, not in the namespace.
    - PCIe / MCFG: this SoC has no PCIe host (2.10).
    - GIC ITS / IORT: this GICv3 has no ITS (2.9).
    - MMSYS/DSI (DRM, of_graph-only binding), VPU, CONSYS/WiFi, M4U: Phase 4;
      they need driver work before a namespace node would mean anything.

  ==========================================================================
  KNOWN GAPS - every device here still needs driver-side work in the ACPI path
  ==========================================================================
  ACPI has no clock, regulator, pinctrl or power-domain providers (arm-acpi.rst:
  "In ACPI, the assumption is that UEFI will leave the device in a reasonable
  default state").  So for every device below the firmware must have left the
  clocks running, the rails up and the pads muxed.  That is *not* done by this
  change (nothing is even enabled by default) - it is the Phase 2 firmware work.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

//
// Compliance revision 6 (ACPI 6.0): this namespace uses constructs that do not
// exist in ACPI 2.0, notably GpioInt resources (ACPI 5.0) and _DSD device
// properties (ACPI 5.1), and iasl refuses to emit them for a table that claims
// an older revision.
//
DefinitionBlock ("Dsdt.aml", "DSDT", 6, "A3PADT", "A3PADT00", 1)
{
    Scope (\_SB)
    {
        // ==================================================================
        // PHASE 2 - PMIC: MT6779 pwrap bridge + MT6358 PMIC
        //
        // DTS mt6771-oppo-a3.dts:954-970
        //   pwrap@1000d000 {
        //     compatible = "mediatek,mt6779-pwrap";
        //     reg = <0x00 0x1000d000 0x00 0x1000>;
        //     interrupts = <0x00 0xb9 0x04>;      // SPI 185, level high
        //     mt6358-pmic {
        //       compatible = "mediatek,mt6357";   // vendor DTB is WRONG
        //       interrupt-parent = <&pio>;
        //       interrupts = <0xb6 0x04 0xb6 0x00>;  // EINT gpio 182
        //       mediatek,num-pmic-irqs = <0x91>;     // 145
        //     };
        //   };
        //
        // GSIV 217 = SPI 185 + 32.
        //
        // The MT6358 model is one thing ACPI gets right for free: the vendor
        // DTB says "mediatek,mt6357" and the kernel then drives an MT6358 with
        // MT6357 register offsets (docs/pmic-mt6358.md:8-9).  Here the string
        // is simply correct, and no runtime fixPmicModel() patch is needed.
        //
        // TODO(PHASE 2): the MT6358 sub-devices (regulators, rtc, gauge,
        // auxadc, accdet, keys) need either _ADR / mfd_cell_acpi_match pnpid
        // entries (Documentation/firmware-guide/acpi/enumeration.rst:460-492)
        // or driver changes; only the MFD itself is described here.
        // ==================================================================
        Device (PMIC)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 1)
            Name (_DDN, "MT6779 pwrap (PMIC bridge)")

            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x1000D000, 0x00001000)   // pwrap
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 217 }   // SPI 185
            })

            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () {
                    Package () { "compatible", "mediatek,mt6779-pwrap" }
                }
            })

            //
            // The PMIC itself.  Its interrupt line is EINT gpio 182 on the pin
            // controller, not a GIC SPI, hence GpioInt referencing \_SB.GPIO.
            // Type 4 in the DT cell means IRQ_TYPE_LEVEL_HIGH.
            //
            Device (MTKP)
            {
                Name (_HID, "PRP0001")
                Name (_UID, 2)
                Name (_DDN, "MediaTek MT6358 PMIC")
                Name (_DEP, Package () { \_SB.GPIO })

                Name (_CRS, ResourceTemplate () {
                    GpioInt (Level, ActiveHigh, Exclusive, PullDefault, 0,
                             "\\_SB.GPIO", 0, ResourceConsumer, , ) { 182 }
                })

                Name (_DSD, Package () {
                    ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                    Package () {
                        Package () { "compatible", "mediatek,mt6358" },
                        Package () { "mediatek,num-pmic-irqs", 145 }
                    }
                })
            }
        }

        // ==================================================================
        // PHASE 2 - Pin controller / GPIO / EINT
        //
        // DTS mt6771-oppo-a3.dts:709-721
        //   1000b000.pinctrl {
        //     compatible = "mediatek,mt6771-pinctrl";
        //     reg_bases = <9 iocfg blocks>; reg_base_eint = <&apirq>;
        //     interrupts = <0x00 0xb1 0x04>;        // SPI 177, level high
        //   };
        // DTS mt6771-oppo-a3.dts:655-659
        //   gpio@10005000 { compatible = "mediatek,gpio\0syscon";
        //                   reg = <0x00 0x10005000 0x00 0x1000>; };
        // DTS mt6771-oppo-a3.dts:935-940
        //   apirq@1000b000 { reg = <0x00 0x1000b000 0x00 0x1000>;
        //                    interrupts = <0x00 0xb1 0x04>; };
        //
        // GSIV 209 = SPI 177 + 32.
        //
        // The pin controller is the GPIO provider in this tree: the in-tree
        // driver drivers/pinctrl/mediatek/pinctrl-a3.c:228 matches
        // "mediatek,mt6771-pinctrl" and maps the GPIO block at 0x10005000
        // (A3_GPIO_BASE, pinctrl-a3.c:31).  Both windows and the EINT
        // interrupt are therefore in one _CRS.
        //
        // This is the hardest device to make work under ACPI
        // (docs/uefi-acpi.md 3.3.8): MTK's pinmux is a private per-pin 4-bit
        // function field plus the iocfg blocks, ACPI can describe that with
        // PinFunction/PinConfig resources but Linux has no consumer for them.
        // The plan is that the firmware muxes the pads and leaves them alone;
        // the namespace node only provides the gpiochip and the EINT interrupt
        // so that GpioInt resources elsewhere (card detect, PMIC IRQ) resolve.
        //
        // TODO(PHASE 2): the nine iocfg blocks
        // (0x11f20000, 0x11e80000, 0x11e70000, 0x11e90000, 0x11d30000,
        //  0x11d20000, 0x11c50000, 0x11f30000) are not in _CRS yet; they are
        // only needed once the driver does pinmux, which it should not.
        // ==================================================================
        Device (GPIO)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 3)
            Name (_DDN, "MT6771 pin controller / GPIO / EINT")

            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x10005000, 0x00001000)   // GPIO block
                Memory32Fixed (ReadWrite, 0x1000B000, 0x00001000)   // EINT block
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 209 }   // SPI 177
            })

            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () {
                    Package () { "compatible", "mediatek,mt6771-pinctrl" }
                }
            })
        }

        // ==================================================================
        // PHASE 1 - UART0/1/2 (MediaTek 8250 work-alike)
        //
        // DTS mt6771-oppo-a3.dts:2171-2202
        //   serial@11002000 { reg = <0x00 0x11002000 0x00 0x1000>;
        //                     interrupts = <0x00 0x5b 0x08>;   // SPI 91 -> GSIV 123
        //                     compatible = "mediatek,mt6577-uart"; };
        //   serial@11003000 { ... 0x11003000 ... SPI 92 -> GSIV 124 };
        //   serial@11004000 { ... 0x11004000 ... SPI 93 -> GSIV 125 };
        //
        // Only UART0 is wired on this board (and even that one has no test
        // points - docs/porting.md 2.2); UART1/2 are described for
        // completeness because the DT describes them.
        //
        // _HID: PRP0001 + "mediatek,mt6577-uart", NOT PNP0501.  PNP0501 is the
        // ISA-PNP path (drivers/tty/serial/8250/8250_pnp.c:205) which does not
        // exist on arm64, so it would bind nothing.
        // The console that works *today* is the one SPCR provides (earlycon);
        // 8250_mtk.c is OF-only (mtk8250_of_match at :646, devm_clk_get_enabled
        // ("baud"/"bus") at :480-495), so the namespace nodes only become useful
        // after the driver gets an acpi_match_table and optional clocks.
        // ==================================================================
        Device (UART0)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 4)
            Name (_DDN, "MT6577 UART0 (debug console)")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11002000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 123 }   // SPI 91
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () {
                    Package () { "compatible", "mediatek,mt6577-uart" }
                }
            })
        }

        Device (UART1)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 5)
            Name (_DDN, "MT6577 UART1")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11003000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 124 }   // SPI 92
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () {
                    Package () { "compatible", "mediatek,mt6577-uart" }
                }
            })
        }

        Device (UART2)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 6)
            Name (_DDN, "MT6577 UART2")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11004000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 125 }   // SPI 93
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () {
                    Package () { "compatible", "mediatek,mt6577-uart" }
                }
            })
        }

        // ==================================================================
        // PHASE 2 - MMC0 (eMMC, MSDC0) - the core of Phase 2
        //
        // DTS mt6771-oppo-a3.dts:297-309
        //   msdc@11230000 { compatible = "mediatek,mt6771-mmc";
        //                   reg = <0x00 0x11230000 0x00 0x10000>;
        //                   interrupts = <0x00 0x4d 0x08>;   // SPI 77 -> GSIV 109
        //                   bus-width = <0x08>; max-frequency = <0xbebc200>; // 200 MHz
        //                   non-removable; bootable; };
        // DTS mt6771-oppo-a3.dts:446-449
        //   msdc0_top@11f50000 { reg = <0x00 0x11f50000 0x00 0x1000>; };
        //
        // The second memory window (the "top" registers) is what HS400 tuning
        // needs and what docs/emmc-timing.md:507-528 measured: the driver takes
        // it with devm_platform_ioremap_resource(pdev, 1), i.e. as the *second*
        // memory resource.  In the DT path that window had to be injected by
        // Tools/fdt_merge.js; here it is simply a second Memory32Fixed, which is
        // the one place where ACPI is cleaner than DT (docs/uefi-acpi.md 5.2).
        //
        // Capability bits: only "cap-mmc-highspeed" is claimed, because on this
        // board HS200/HS400 are blocked on VCCQ 1.8V - the only eMMC rail is
        // ldo_vemc at 2.9-3.3 V and there is no vqmmc-supply, so the kernel
        // would switch the card to HS200 while the signal stays at 3.3 V
        // (docs/emmc-timing.md:143-152).  High speed SDR at 52 MHz is the mode
        // that was measured working on hardware (43.2 MB/s).
        // TODO(PHASE 2): add "mmc-hs200-1_8v" / "mmc-hs400-1_8v" here once a
        // 1.8 V VCCQ path exists.
        //
        // _DEP: the card is powered from the PMIC and its pads come from the
        // pin controller, so those two devices should probe first.  ACPI _DEP
        // is only an ordering hint (docs/uefi-acpi.md 3.4); it does not power
        // anything.
        // ==================================================================
        Device (MMC0)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 7)
            Name (_DDN, "MT6771 MSDC0 (eMMC)")
            Name (_DEP, Package () { \_SB.PMIC, \_SB.GPIO })

            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11230000, 0x00010000)   // MSDC0
                Memory32Fixed (ReadWrite, 0x11F50000, 0x00001000)   // MSDC0 top (HS400 pad tune)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 109 }   // SPI 77
            })

            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () {
                    Package () { "compatible", "mediatek,mt6771-mmc" },
                    Package () { "non-removable", 1 },
                    Package () { "bus-width", 8 },
                    Package () { "max-frequency", 200000000 },
                    Package () { "cap-mmc-highspeed", 1 }
                }
            })
        }

        // ==================================================================
        // PHASE 2 - MMC1 (microSD, MSDC1)
        //
        // DTS mt6771-oppo-a3.dts:343-367
        //   msdc@11240000 { compatible = "mediatek,msdc";
        //                   reg = <0x00 0x11240000 0x00 0x10000>;
        //                   interrupts = <0x00 0x4e 0x08>;   // SPI 78 -> GSIV 110
        //                   bus-width = <0x04>; max-frequency = <0xbebc200>;
        //                   cap-sd-highspeed; sd-uhs-sdr12/25/50/104; sd-uhs-ddr50;
        //                   cd-gpios = <0x1b 0x03 0x00>;     // pio gpio 3, active high
        //                   cd_level = [01]; };
        // DTS mt6771-oppo-a3.dts:451-454
        //   msdc1_top@11e10000 { reg = <0x00 0x11e10000 0x00 0x1000>; };
        //
        // Card detect: the DT cd-gpios has no ACPI equivalent property; the
        // ACPI way is a GpioInt resource in _CRS referencing the GPIO
        // controller (Documentation/firmware-guide/acpi/enumeration.rst:363-434),
        // which is exactly what the GpioInt below is.  Linux then finds it with
        // devm_gpiod_get(dev, "cd"), no _DSD needed.
        //
        // TODO(PHASE 2): the UHS modes are copied from the vendor DT as-is;
        // they need 1.8 V signalling, the same VCCQ caveat as MMC0, and the
        // microSD slot is still being debugged (README "kernel" table).
        // ==================================================================
        Device (MMC1)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 8)
            Name (_DDN, "MT6771 MSDC1 (microSD)")
            Name (_DEP, Package () { \_SB.PMIC, \_SB.GPIO })

            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11240000, 0x00010000)   // MSDC1
                Memory32Fixed (ReadWrite, 0x11E10000, 0x00001000)   // MSDC1 top
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 110 }   // SPI 78
                GpioInt (Edge, ActiveBoth, Exclusive, PullUp, 0,
                         "\\_SB.GPIO", 0, ResourceConsumer, , ) { 3 }                 // cd-gpios
            })

            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () {
                    Package () { "compatible", "mediatek,msdc" },
                    Package () { "bus-width", 4 },
                    Package () { "max-frequency", 200000000 },
                    Package () { "cap-sd-highspeed", 1 },
                    Package () { "sd-uhs-sdr12", 1 },
                    Package () { "sd-uhs-sdr25", 1 },
                    Package () { "sd-uhs-sdr50", 1 },
                    Package () { "sd-uhs-sdr104", 1 },
                    Package () { "sd-uhs-ddr50", 1 }
                }
            })
        }

        // ==================================================================
        // PHASE 2 - I2C0..I2CB (12 controllers, MediaTek i2c-mt65xx)
        //
        // DTS mt6771-oppo-a3.dts:736-884, one node per controller.  Each has
        // two memory windows (controller + DMA) and one SPI:
        //
        //   node                id  main window   DMA window     SPI -> GSIV
        //   i2c@11007000   :736  0  0x11007000    0x11000080     81 -> 113
        //   i2c@11011000   :749  1  0x11011000    0x11000480     85 -> 117
        //   i2c@11009000   :762  2  0x11009000    0x11000280     83 -> 115
        //   i2c@1100f000   :776  3  0x1100f000    0x11000400     84 -> 116
        //   i2c@11008000   :788  4  0x11008000    0x11000100     82 -> 114
        //   i2c@11017000   :802  5  0x11017000    0x11000580    133 -> 165
        //   i2c@11005000   :814  6  0x11005000    0x11000600     87 -> 119
        //   i2c@1101a000   :826  7  0x1101a000    0x11000680     88 -> 120
        //   i2c@1101b000   :838  8  0x1101b000    0x11000700     89 -> 121
        //   i2c@11014000   :850  9  0x11014000    0x11000180    131 -> 163
        //   i2c@11015000   :862 10  0x11015000    0x11000300    132 -> 164
        //   i2c@11016000   :874 11  0x11016000    0x11000500     86 -> 118
        //
        // All twelve use compatible = "mediatek,mt8183-i2c" in the DTS, and all
        // interrupts are <0x00 N 0x08> = level, active high.
        //
        // Both memory windows are described because i2c-mt65xx takes the DMA
        // window as the second memory resource
        // (devm_platform_ioremap_resource(pdev, 1)).
        //
        // The on-board I2C slaves (touch panel at 0x62, charger at 0x6b) hang
        // off an i2c-gpio bus in the vendor DT, so they are not placed under any
        // of these controllers yet - see docs/uefi-acpi.md 3.3.10 and the
        // TODO below.
        //
        // TODO(PHASE 2): i2c-mt65xx.c is OF-only (:1397 of_device_get_match_data,
        // :1398 adap.dev.of_node, :1414 mtk_i2c_parse_dt); it needs an ACPI
        // branch before any of these nodes binds.
        // TODO(PHASE 2): once the right controller is identified, add
        // I2cSerialBus child devices for the touch panel (nova-nt36672, 0x62)
        // and the charger (ti,bq24190, 0x6b) with PRP0001 + _DSD compatible.
        // ==================================================================
        Device (I2C0)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 9)
            Name (_DDN, "MT8183 I2C0")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11007000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11000080, 0x00000080)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 113 }   // SPI 81
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt8183-i2c" } }
            })
        }

        Device (I2C1)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 10)
            Name (_DDN, "MT8183 I2C1")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11011000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11000480, 0x00000080)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 117 }   // SPI 85
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt8183-i2c" } }
            })
        }

        Device (I2C2)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 11)
            Name (_DDN, "MT8183 I2C2")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11009000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11000280, 0x00000080)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 115 }   // SPI 83
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt8183-i2c" } }
            })
        }

        Device (I2C3)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 12)
            Name (_DDN, "MT8183 I2C3")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x1100F000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11000400, 0x00000080)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 116 }   // SPI 84
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt8183-i2c" } }
            })
        }

        Device (I2C4)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 13)
            Name (_DDN, "MT8183 I2C4")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11008000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11000100, 0x00000080)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 114 }   // SPI 82
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt8183-i2c" } }
            })
        }

        Device (I2C5)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 14)
            Name (_DDN, "MT8183 I2C5")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11017000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11000580, 0x00000080)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 165 }   // SPI 133
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt8183-i2c" } }
            })
        }

        Device (I2C6)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 15)
            Name (_DDN, "MT8183 I2C6")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11005000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11000600, 0x00000080)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 119 }   // SPI 87
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt8183-i2c" } }
            })
        }

        Device (I2C7)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 16)
            Name (_DDN, "MT8183 I2C7")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x1101A000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11000680, 0x00000080)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 120 }   // SPI 88
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt8183-i2c" } }
            })
        }

        Device (I2C8)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 17)
            Name (_DDN, "MT8183 I2C8")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x1101B000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11000700, 0x00000080)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 121 }   // SPI 89
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt8183-i2c" } }
            })
        }

        Device (I2C9)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 18)
            Name (_DDN, "MT8183 I2C9")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11014000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11000180, 0x00000080)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 163 }   // SPI 131
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt8183-i2c" } }
            })
        }

        Device (I2CA)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 19)
            Name (_DDN, "MT8183 I2C10")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11015000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11000300, 0x00000080)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 164 }   // SPI 132
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt8183-i2c" } }
            })
        }

        Device (I2CB)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 20)
            Name (_DDN, "MT8183 I2C11")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11016000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11000500, 0x00000080)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 118 }   // SPI 86
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt8183-i2c" } }
            })
        }

        // ==================================================================
        // PHASE 3 - SPI0..SPI5 (MediaTek spi-mt65xx)
        //
        // DTS mt6771-oppo-a3.dts:2218-2277
        //   spi0@1100a000  SPI 120 -> GSIV 152
        //   spi1@11010000  SPI 124 -> GSIV 156
        //   spi2@11012000  SPI 129 -> GSIV 161
        //   spi3@11013000  SPI 130 -> GSIV 162
        //   spi4@11018000  SPI 134 -> GSIV 166
        //   spi5@11019000  SPI 135 -> GSIV 167
        //   (all compatible = "mediatek,mt6765-spi", interrupts <0 N 0x08>)
        //
        // No SPI slave is used on this board today, so these nodes exist only to
        // make the controllers enumerable.  spi-mt65xx.c has the same OF-only
        // problem as the rest of the MTK drivers (Phase 3 driver work).
        // ==================================================================
        Device (SPI0)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 21)
            Name (_DDN, "MT6765 SPI0")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x1100A000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 152 }   // SPI 120
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt6765-spi" } }
            })
        }

        Device (SPI1)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 22)
            Name (_DDN, "MT6765 SPI1")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11010000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 156 }   // SPI 124
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt6765-spi" } }
            })
        }

        Device (SPI2)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 23)
            Name (_DDN, "MT6765 SPI2")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11012000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 161 }   // SPI 129
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt6765-spi" } }
            })
        }

        Device (SPI3)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 24)
            Name (_DDN, "MT6765 SPI3")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11013000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 162 }   // SPI 130
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt6765-spi" } }
            })
        }

        Device (SPI4)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 25)
            Name (_DDN, "MT6765 SPI4")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11018000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 166 }   // SPI 134
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt6765-spi" } }
            })
        }

        Device (SPI5)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 26)
            Name (_DDN, "MT6765 SPI5")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11019000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 167 }   // SPI 135
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "mediatek,mt6765-spi" } }
            })
        }

        // ==================================================================
        // PHASE 3 - USB: xHCI (host) + mtu3 (device/DRD) + tphy
        //
        // DTS mt6771-oppo-a3.dts:2419-2458
        //   usb3@11200000 { compatible = "mediatek,mtu3";           // DRD
        //                   reg = <0x00 0x11201000 0x00 0x2e00      // mac
        //                          0x00 0x11203e00 0x00 0x100>;    // ippc
        //                   interrupts = <0x00 0x48 0x08>; }        // SPI 72 -> GSIV 104
        //   usb3_xhci@11200000 { compatible = "mediatek,mt67xx-xhci";
        //                   reg = <0x00 0x11200000 0x00 0x1000>;
        //                   interrupts = <0x00 0x49 0x08>; }        // SPI 73 -> GSIV 105
        //   usb0phy@11f40000 { compatible = "mediatek,generic-tphy-v2";
        //                   reg = <0x00 0x11f40000 0x00 0x10000>; };
        //
        // xHCI is the one device in this DSDT that needs no driver work at all:
        // PNP0D10 is already in drivers/usb/host/xhci-plat.c:622-627.  The MTK
        // glue (xhci-mtk.c) is OF-only, and dr_mode/phys/extcon have no ACPI
        // equivalent, so the glue still needs a patch - see docs/uefi-acpi.md
        // 3.3.7 and docs/usb-role.md.
        //
        // The PHY is described so the registers are not left out of the
        // namespace, but ACPI cannot express the phy<->controller link (no
        // phandle), so USBP is inert until the glue is taught about it.
        // ==================================================================
        Device (XHCI)
        {
            Name (_HID, "PNP0D10")                       // standard xHCI HID (scheme A)
            Name (_UID, 0)
            Name (_DDN, "MT6771 xHCI host controller")

            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11200000, 0x00001000)   // xHCI MAC
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 105 }   // SPI 73
            })

            // The MTK glue needs to know which SoC it is on; PNP0D10 alone
            // would bind the generic xhci-plat driver.
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () {
                    Package () { "compatible", "mediatek,mt67xx-xhci" }
                }
            })
        }

        //
        // The PHY comes first so that USB3's _DEP only names objects that are
        // already in the namespace (iasl resolves names in order for objects
        // used inside Packages).
        //
        Device (USBP)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 28)
            Name (_DDN, "MT6771 USB T-PHY")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11F40000, 0x00010000)   // tphy (usb-phy@0 at +0x700)
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () {
                    Package () { "compatible", "mediatek,generic-tphy-v2" }
                }
            })
        }

        Device (USB3)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 27)
            Name (_DDN, "MT6771 mtu3 DRD (device/host)")
            Name (_DEP, Package () { \_SB.XHCI, \_SB.USBP })

            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x11201000, 0x00002E00)   // mtu3 mac
                Memory32Fixed (ReadWrite, 0x11203E00, 0x00000100)   // mtu3 ippc
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 104 }   // SPI 72
            })

            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () {
                    Package () { "compatible", "mediatek,mtu3" }
                }
            })
        }

        // ==================================================================
        // PHASE 3 - SCPSYS (power domains)
        //
        // DTS mt6771-oppo-a3.dts:638-643
        //   scpsys@10001000 { compatible = "mediatek,scpsys";
        //     reg = <0x00 0x10001000 0x00 0x1000   0x00 0x10006000 0x00 0x1000
        //            0x00 0x1020e000 0x00 0x1000   0x00 0x10000000 0x00 0x1000
        //            0x00 0x1a001000 0x00 0x1000   0x00 0x14019000 0x00 0x1000>; };
        //
        // ACPI has no power-domain concept and no phandle to express
        // "power-domains = <&scpsys ...>" (docs/uefi-acpi.md 3.3.11).  Two ways
        // out: the firmware leaves every needed domain on (cheapest, what the
        // DT path effectively does with clk_ignore_unused/pd_ignore_unused on
        // the kernel command line), or _PS0/_PS3 methods are added later that
        // write these registers directly.  This node only publishes the
        // register windows so option two is possible without another table.
        // ==================================================================
        Device (SCPS)
        {
            Name (_HID, "PRP0001")
            Name (_UID, 29)
            Name (_DDN, "MT6771 SCPSYS power domains")
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x10001000, 0x00001000)   // infracfg_ao
                Memory32Fixed (ReadWrite, 0x10006000, 0x00001000)   // spm/sleep
                Memory32Fixed (ReadWrite, 0x1020E000, 0x00001000)   // infracfg
                Memory32Fixed (ReadWrite, 0x10000000, 0x00001000)   // topckgen
                Memory32Fixed (ReadWrite, 0x1A001000, 0x00001000)   // mfg? (DT order kept)
                Memory32Fixed (ReadWrite, 0x14019000, 0x00001000)   // mmsys-related
            })
            Name (_DSD, Package () {
                ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () {
                    Package () { "compatible", "mediatek,scpsys" }
                }
            })
        }
    }
}
