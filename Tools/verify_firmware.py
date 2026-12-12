#!/usr/bin/env python3
"""Build-time verification for the OPPO A3 (MT6771) UEFI port.

Run from CI (or locally) after the EDK2 build:

    python3 Tools/verify_firmware.py Build/boot-uefi.img Build/A3/FV/A3_UEFI.fd

It checks the things that are easy to break silently and expensive to discover
on hardware:

  1. boot.img layout            (32 MiB, ANDROID! v2, page 2048, AVB present)
  2. the fake arm64 Image header (branch code0, stock text_offset/image_size)
  3. the MTK appended-DTB header (magic + sizes)
  4. platform PCD values against the documented hardware facts
  5. that every driver this port needs is present in the firmware volume

Exit code 0 = all checks passed.  Non-zero = at least one failed; the failing
check is printed with the expected and actual value.

Nothing here needs hardware, but a pass only means "the image is well formed",
not "it boots".
"""

import argparse
import re
import struct
import sys
import zlib
from pathlib import Path

FAILS = []
CHECKS = 0


def check(condition, label, detail=""):
    global CHECKS
    CHECKS += 1
    if condition:
        print(f"  OK   {label}")
    else:
        print(f"  FAIL {label}{(' :: ' + detail) if detail else ''}")
        FAILS.append(label)


def check_eq(actual, expected, label):
    check(actual == expected, label, f"expected {expected!r}, got {actual!r}")


# --------------------------------------------------------------------------
# boot.img
# --------------------------------------------------------------------------
PAGE_SIZE = 2048
IMAGE_SIZE = 32 * 1024 * 1024
MTK_DTB_MAGIC = 0xD7B7AB1E
ARM64_MAGIC = b"ARMd"

# Values measured from the stock Android 10 boot.img (see docs/porting.md).
STOCK_TEXT_OFFSET = 0x80000
STOCK_IMAGE_SIZE = 0x257F000


def verify_boot_image(path):
    print(f"[boot.img] {path}")
    data = path.read_bytes()

    check_eq(len(data), IMAGE_SIZE, "image size is 32 MiB (matches boot partition)")
    check_eq(data[:8], b"ANDROID!", "boot header magic")

    page = struct.unpack_from("<I", data, 0x24)[0]
    header_version = struct.unpack_from("<I", data, 0x28)[0]
    kernel_size = struct.unpack_from("<I", data, 0x08)[0]
    kernel_addr = struct.unpack_from("<I", data, 0x0C)[0]
    ramdisk_size = struct.unpack_from("<I", data, 0x10)[0]
    ramdisk_addr = struct.unpack_from("<I", data, 0x14)[0]
    tags_addr = struct.unpack_from("<I", data, 0x20)[0]
    dtb_blob_size = struct.unpack_from("<I", data, 0x670)[0]

    check_eq(page, PAGE_SIZE, "page size")
    check_eq(header_version, 2, "header version")
    check_eq(kernel_addr, 0x40080000, "kernel address")
    check_eq(ramdisk_addr, 0x55000000, "ramdisk address")
    check_eq(tags_addr, 0x54000000, "tags address")

    def align(n):
        return (n + page - 1) // page * page

    kernel_off = page
    kernel = data[kernel_off:kernel_off + kernel_size]
    check(kernel[:2] == b"\x1f\x8b", "kernel segment is gzip",
          f"got {kernel[:2].hex()}")

    # MTK header is appended to the kernel region in this port.
    dtb_blob = kernel[-dtb_blob_size:] if dtb_blob_size else b""
    check(len(dtb_blob) == dtb_blob_size, "appended DTB blob present")

    # standalone DTB behind the ramdisk
    ramdisk_off = kernel_off + align(kernel_size)
    dtb_off = ramdisk_off + align(ramdisk_size)
    mtk_hdr = data[dtb_off:dtb_off + 64]
    magic = struct.unpack_from(">I", mtk_hdr, 0)[0] if len(mtk_hdr) >= 4 else 0
    check_eq(hex(magic), hex(MTK_DTB_MAGIC), "standalone MTK DTB header magic")

    dtb_len_field = struct.unpack_from(">I", mtk_hdr, 0x20)[0] if len(mtk_hdr) >= 0x24 else 0
    check(dtb_len_field > 0, "standalone MTK DTB header declares a DTB length",
          f"got {dtb_len_field}")
    fdt_magic = struct.unpack_from(">I", data, dtb_off + 64)[0] if len(data) > dtb_off + 68 else 0
    check_eq(hex(fdt_magic), hex(0xD00DFEED), "standalone DTB is an FDT")

    check(b"AVB0" in data, "AVB vbmeta block present")
    check(b"AVBf" in data, "AVB footer present")

    # ---- decompress the kernel segment and inspect the fake Image header ----
    raw = None
    payload = kernel[:len(kernel) - dtb_blob_size] if dtb_blob_size else kernel
    # strip a possibly named gzip header, then inflate
    if payload[:2] == b"\x1f\x8b":
        flg = payload[3]
        p = 10
        if flg & 0x04:
            p += 2 + struct.unpack_from("<H", payload, p)[0]
        if flg & 0x08:
            p = payload.index(0, p) + 1
        if flg & 0x10:
            p = payload.index(0, p) + 1
        if flg & 0x02:
            p += 2
        try:
            d = zlib.decompressobj(-15)
            raw = d.decompress(payload[p:])
        except zlib.error as exc:
            raw = None
            print(f"       (gzip inflate error: {exc})")

    check(raw is not None, "kernel segment inflates")
    if raw is None:
        return

    code0 = struct.unpack_from("<I", raw, 0x00)[0]
    text_offset = struct.unpack_from("<Q", raw, 0x08)[0]
    image_size = struct.unpack_from("<Q", raw, 0x10)[0]

    check((code0 & 0xFC000000) == 0x14000000,
          "code0 is a branch instruction (OPPO A3 LK requirement)",
          f"code0=0x{code0:08x}")
    check_eq(raw[0x38:0x3C], ARM64_MAGIC, "arm64 magic at offset 0x38")
    check_eq(hex(text_offset), hex(STOCK_TEXT_OFFSET), "text_offset matches stock")
    check_eq(hex(image_size), hex(STOCK_IMAGE_SIZE), "image_size matches stock")
    check(image_size >= len(raw), "declared image_size covers the payload",
          f"image_size=0x{image_size:x} payload=0x{len(raw):x}")


# --------------------------------------------------------------------------
# platform configuration
# --------------------------------------------------------------------------
# Values that must match the hardware facts recorded in docs/porting.md.
EXPECTED_PCDS = {
    "PcdMipiFrameBufferAddress": "0x77440000",
    "PcdMipiFrameBufferWidth": "1088",
    "PcdMipiFrameBufferHeight": "2280",
    "PcdMsdcMmioRegBase": "0x11230000",
    "PcdMsdcTopMmioRegBase": "0x11f50000",
}


PLATFORM_FILES = [
    "Platform/OPPO/A3Pkg/a3.dsc",
    "Platform/OPPO/A3Pkg/a3-acm.dsc",
    "Platform/OPPO/A3Pkg/a3.fdf",
    "Platform/OPPO/A3Pkg/a3-acm.fdf",
    "Silicon/MediaTek/MediaTekPkg/MediaTekPkg.dec",
    "Silicon/MediaTek/MediaTekPkg/MediaTekCommonDsc.inc",
    "Silicon/MediaTek/MT8183Pkg/MT8183.dsc",
]


def verify_platform(root, usb_mode=None):
    print("[platform] a3.dsc / a3.fdf / MediaTekPkg.dec")

    # PCDs may be declared in the DEC (with a default) and only overridden in
    # the DSC, so search the DSC first and fall back to the DEC.
    dsc_text = (root / "Platform/OPPO/A3Pkg/a3.dsc").read_text(errors="replace")
    acm_dsc = (root / "Platform/OPPO/A3Pkg/a3-acm.dsc")
    dsc_all_text = dsc_text + (acm_dsc.read_text(errors="replace") if acm_dsc.is_file() else "")
    dec_text = (root / "Silicon/MediaTek/MediaTekPkg/MediaTekPkg.dec").read_text(errors="replace")

    def lookup_pcd(name):
        for text in (dsc_all_text, dec_text):
            m = re.search(rf"{re.escape(name)}\|([^\s|]+)", text)
            if m:
                return m.group(1)
        return None

    for name, expected in EXPECTED_PCDS.items():
        actual = lookup_pcd(name)
        if actual is None:
            check(False, f"{name} is declared", "not found in a3.dsc or MediaTekPkg.dec")
            continue
        try:
            same = int(actual, 0) == int(expected, 0)
        except ValueError:
            same = actual == expected
        check(same, f"{name} == {expected}", f"got {actual}")

    use_top = lookup_pcd("PcdMsdcUseTop")
    check(use_top is not None and use_top.upper() == "TRUE",
          "PcdMsdcUseTop is TRUE (msdc0 top block exists)", f"got {use_top}")

    # Everything the platform needs must be reachable from the DSC (including
    # the shared includes) and actually placed in the FV.
    dsc_all = "\n".join(
        (root / f).read_text(errors="replace")
        for f in PLATFORM_FILES[::2] + PLATFORM_FILES[1::2]
    )
    fdf_name = "a3-acm.fdf" if usb_mode == "ACM" else "a3.fdf"
    fdf = (root / "Platform/OPPO/A3Pkg" / fdf_name).read_text(errors="replace")
    common = ["Mt6771MmcHostDxe", "Mt6771VbusDxe", "Mt6771MmcDiagDxe"]
    if usb_mode == "ACM":
        # device mode: the host stack must not be present
        usb_specific = ["Mt6771UsbAcmDxe"]
    else:
        usb_specific = ["Mt6771UsbHostDxe", "XhciDxe",
                        "NonDiscoverablePciDeviceDxe", "UsbKbDxe"]

    for driver in common + usb_specific:
        check(driver in dsc_all, f"{driver} listed in the platform DSC set")
        check(driver in fdf, f"{driver} placed in a3.fdf")

    # startup.nsh must be embedded or the board cannot run diagnostics
    check("startup.nsh" in fdf, "startup.nsh embedded in the firmware volume (" + fdf_name + ")")
    check((root / "Platform/OPPO/A3Pkg/startup.nsh").is_file(),
          "Platform/OPPO/A3Pkg/startup.nsh exists")


def verify_last_commit_helper(root):
    """The platfom build stamps git describe; make sure the stamp code exists."""
    print("[repo] build inputs")
    py = root / "Platform/OPPO/A3Pkg/PlatformBuild.py"
    text = py.read_text(errors="replace")
    check("boot-uefi-" in text, "build produces Build/boot-uefi-<mode>.img")
    check("mkbootimg-a3.py" in text, "boot image uses Tools/mkbootimg-a3.py")
    check((root / "Tools/mkbootimg-a3.py").is_file(), "Tools/mkbootimg-a3.py exists")


# --------------------------------------------------------------------------
# porting invariants: values that must come from the vendor/upstream sources
# --------------------------------------------------------------------------
# (name, value, why) -- each must still be defined with that value so a future
# edit cannot silently replace a sourced value with a guess.
USB_HOST_INVARIANTS = [
    ("MT6771_IPPC_BASE", "0x11203E00", "IPPC base from the stock DTB usb3 reg-names"),
    ("U3D_SSUSB_U3_CTRL_0P", "0x0030", "U3 port0 control offset (vendor ippc header)"),
    ("U3D_SSUSB_U2_CTRL_0P", "0x0050", "U2 port0 control offset (vendor ippc header)"),
    ("U3D_SSUSB_IP_PW_STS1", "0x0010", "IP clock status 1 offset (vendor ippc header)"),
    ("U3D_SSUSB_IP_PW_STS2", "0x0014", "IP clock status 2 offset (vendor ippc header)"),
    ("SSUSB_U2_PORT_OTG_SEL", "BIT7", "vendor OTG_SEL is bit7 (upstream differs)"),
    ("SSUSB_U2_PORT_HOST_SEL", "BIT2", "vendor U2 HOST_SEL is bit2 (upstream uses VBUSVALID|HOST)"),
    ("SSUSB_SYS125_RST_B_STS", "BIT10", "vendor sys125 clock status bit"),
    ("SSUSB_U3_MAC_RST_B_STS", "BIT16", "vendor U3 MAC clock status bit"),
    ("SSUSB_U2_MAC_SYS_RST_B_STS", "BIT0", "vendor U2 MAC clock status bit"),
    ("PHY_FORCE_IDDIG", "BIT9", "vendor forces IDDIG in PHY DTM1 bit9"),
    ("PHY_RG_IDDIG", "BIT1", "vendor RG_IDDIG in PHY DTM1 bit1"),
    ("MT6771_UPHY_DTM1", "0x036C", "PHY DTM1 offset (usb0phy + 0x300 + 0x6C)"),
]




def verify_live_diagnostics(root):
    print("[invariants] OTG runtime diagnostics")
    src = root / "Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771UsbHostDxe/Mt6771UsbHostDxe.c"
    if not src.is_file():
        check(False, "USB host driver source exists", str(src))
        return
    text = src.read_text(errors="replace")
    check("MFINDEX %04x" in text,
          "periodic schedule clock probe (MFINDEX) present")
    check("ERSTSZ=%u" in text,
          "event ring configuration probe (ERSTSZ) present")
    check("PHY DMON1=%08x" in text,
          "analog PHY connect-status probe (DMON1) present")
    check("TimerCancel" in text,
          "diagnostic timer cancels itself (no repeated controller writes)")
    #
    # PORTSC.PP must be written only after XhciDxe has bound: its HCRST returns
    # PORTSC to its reset value, i.e. PP=0, so a write that happens before the
    # bind is silently thrown away and the port then stays unpowered for the
    # whole boot. #1163's microSD probe image proved it: a 5 s Stall in a driver
    # dispatched after this one pushed BDS past the old fixed 3 s deadline, and
    # only that image lost USB OTG. See docs/otg.md 3.3.
    #
    check("LocateProtocol (&gEfiUsb2HcProtocolGuid" in text,
          "port power waits for XhciDxe to bind (Usb2Hc) before touching PORTSC")
    check("TimerRelative, 30000000u" not in text,
          "port power is not armed on a fixed 3 s deadline (that guess broke "
          "USB OTG in the #1163 microSD probe image)")


def verify_sd_host_bounded(root):
    """The microSD driver's hard safety rules, checked mechanically.

    Two builds of the module exist, selected by A3_SD_HOST_FULL in a3.dsc: a
    probe (prints and returns, proven not to disturb the boot) and the full
    bring-up. The full one touches MSDC1, and this phone's only output is the
    panel, so the rules that keep a stuck controller from owning the boot are:

      * no blocking construct at all - no gBS->Stall, no WaitForEvent, no
        "for (;;)" - the driver must never wait for a human or for a bit;
      * every poll has a limit and the whole bring-up shares one 5 s budget;
      * an unadorned build is a probe (the safe direction), so losing the
        A3_SD_HOST_FULL plumbing can only make the image quieter, never braver.
    """
    print("[invariants] microSD driver safety")
    src = (root / "Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771SdHostDxe"
                  "/Mt6771SdHostDxe.c")
    hdr = src.with_suffix(".h")
    if not src.is_file():
        check(False, "Mt6771SdHostDxe.c exists", str(src))
        return
    text = src.read_text(errors="replace")

    # Strip comments so that prose about the rules cannot trip the checks.
    code = re.sub(r"/\*[\s\S]*?\*/", " ", text)
    code = re.sub(r"//[^\n]*", " ", code)
    for banned, why in (
        ("gBS->Stall", "no fixed delay: a boot that waits on a log line is a black screen"),
        ("WaitForEvent", "no waiting for input: the driver must never wait for a human"),
        ("for (;;)", "no unbounded loop: every poll has a limit"),
    ):
        check(banned not in code, f"Mt6771SdHostDxe contains no {banned} ({why})")

    check("A3_SD_INIT_BUDGET_US   5000000u" in text,
          "the whole bring-up shares a 5 s budget (A3_SD_INIT_BUDGET_US)")
    check("A3_SD_MAX_POLL_US      2000000u" in text,
          "no single poll exceeds 2 s (A3_SD_MAX_POLL_US)")
    check("A3SdPollAllowed" in text and "A3SdBudgetExpired" in text,
          "the poll helpers consult the budget, not just their own limit")
    check("A3SdFailAt" in text,
          "failures record a stage name for the screen summary")
    # Unproven MMIO is how #1170 lost its entire console: the image that first
    # read topckgen and the MSDC1 top block went silent, which is what a hung bus
    # access looks like. The MSDC1 top block (0x11e10000) stays out entirely.
    # topckgen has still never been read successfully in UEFI (#1170 went silent
    # on it), so the only permitted access is the deferred peek: it must live
    # inside A3SdReprint(), i.e. after the verdict has been printed, and it must
    # announce itself first so a hang is attributable. A read from the bring-up
    # path is what cost a whole console, so it stays forbidden.
    check("peek topckgen: reading" in text,
          "the topckgen peek announces itself before touching the address")
    check("mA3SdPeekDone" in text,
          "the topckgen peek runs once, from the reprint timer")
    # History: #1170 read topckgen from the bring-up and lost its console; #1175
    # read it again from the reprint timer and it was fine. So the page may be
    # touched, but only deferred and announced.
    # #1177/#1178 proved the clock tree is not the blocker: powering MSDCPLL
    # and selecting it as the MSDC1 source did not wake the register window, and
    # LK's own choice (clk26m) is already a valid identification clock. Those
    # registers are read-only again - from a bring-up path there must be no write
    # into either clock page, because a wrong bit there affects every block that
    # shares the PLL.
    # And now zero APMIXED writes, not two: MSDCPLL is not the card slot's clock.
    # msdc50_0_sel selects msdcpll_ck for the eMMC (clk-mt6771.c:570-577) and the
    # MSDC0_SELF gates hang off the same mux, so writing it can perturb the boot
    # device's clock tree. The two writes that used to live here (PWR_ON and
    # CON1 bit24) never fired in #1180 or #1183 either - they were pure risk.
    check("MmioWrite32 (\n      MT6771_APMIXED_BASE" not in code,
          "no APMIXED writes: MSDCPLL also clocks the eMMC, so it is read only")
    check("0x3FFFFF" not in code,
          "the CON1 PCW field (bits 0..21) is never written, only reported")
    check("MmioWrite32 (\n      MT6771_TOPCKGEN_BASE" not in code and
          "TOPCK_CK_CFG_4_SET" not in code,
          "no writes into topckgen (mux left as LK programmed it)")
    check("clock-pll MSDCPLL PWR=" in text and "clock-mux CFG4=" in text,
          "the clock tree is reported every boot, read only")
    check("APMIXED_MSDCPLL_PWR" in text,
          "the peek also reports MSDCPLL power state (apmixed 0x25c)")
    _top = code.find("MT6771_MSDC1_TOP_BASE")
    # "mSd.TopBase)" alone was too broad: the clock-top stage prints the address
    # as a breadcrumb ("clock-top not probed (0x... left alone)") without doing
    # any I/O, and that log line is the reason the stage exists. What must not
    # happen is an *access*, so the check looks for the accessors.
    check("MmioRead32 (mSd.TopBase" not in code and
          "MmioWrite32 (mSd.TopBase" not in code and
          "TopRead (" not in code and "TopWrite (" not in code,
          "the MSDC1 top block is only reached through the deferred peek")
    check(_top < 0 or _top > code.find("A3SdReprint ("),
          "MSDC1 top block reads stay inside the deferred peek")
    # The verdict must survive a timer that never fires.
    check("A3SdVerdict" in text,
          "the verdict is composed once and reused (timer and final line)")
    check("final: %s" in text,
          "an unconditional final line is printed after the bring-up")
    check("SetTimer failed" in text,
          "the reprint timer checks and reports SetTimer failures")
    # A register read of 0 is ambiguous, and the soft-reset wait cannot tell
    # "reset finished" from "reads always return 0" because MSDC_CFG.RST is
    # self-clearing. The liveness probe writes a non-self-clearing register
    # (MSDC_INTEN) and requires it to read back, which is what #1172 needed.
    check("MSDC_INTEN, 0x00000001u" in text,
          "clock-liveness probes the window with a write-readback on MSDC_INTEN")
    # The screen is one line, so the stage name is the whole diagnosis. These are
    # the names docs/sdcard.md tells the reader to look for; if one is renamed or
    # dropped, the documentation and the firmware stop agreeing.
    for stage in ("pmic-gate", "clock-gate", "clock-pll", "clock-mux",
                  "clock-liveness", "clock-source",
                  "clock-reset",
                  "clock-div", "clock-stable", "clock-top", "card-detect",
                  "cmd0", "cmd8", "acmd41", "cmd2", "cmd3", "cmd9", "csd",
                  "cmd7", "cmd16", "acmd51", "data-path", "publish"):
        check(L' + stage + ' in text,
              "stage name  + stage +  is reported on screen")
    # One line, verdict only: no handle list in the driver (A3EmmcInfo does that).
    check("A3SdCountBlockIo" not in code,
          "the reprint does not enumerate BlockIo handles "
          "(A3EmmcInfo.efi prints the list)")

    # Probe A: the window has to be read before the first write, otherwise
    # "the block was already dead" and "our own gate write killed it" are
    # indistinguishable on screen (#1180). The ordering is the entire value of
    # the probe, so it is checked mechanically.
    check("A3SdProbeBeforeWrite" in text,
          "the MSDC1 window is read before the first write (probe A)")
    _pre = code.find("A3SdProbeBeforeWrite ();")
    _run = code.find("A3SdFullInitialize ();")
    check(_pre > 0 and _run > _pre,
          "probe A runs before A3SdFullInitialize(), i.e. before the gate writes")
    check("A3SdPreProbed" in text,
          "probe A's result reaches the reprint (it must survive the cls)")

    # #1183 answered probe A: the window answers before the bring-up writes
    # anything (CFG=0x02000099, CKSTB set, INTEN round-trip works) and reads 0
    # from then on. The two INFRA gate writes are the only writes in between, so
    # a gate must never be written into a window that is already alive.
    check("A3SdWindowAlive" in text,
          "the gate writes are conditional on the window NOT answering (#1183)")
    check("mA3SdGateWrites" in text,
          "how many gate writes were needed is on screen every boot")
    check("if (!Alive)" in code,
          "the INFRA gate registers are only reached through the alive test")

    # The second, independent reader: the Shell application. If the two
    # disagree, the block is fine and the driver's access path is not.
    app = (root / "Silicon/MediaTek/MediaTekPkg/Applications/A3EmmcInfo"
                  "/A3EmmcInfo.c")
    if not app.is_file():
        check(False, "A3EmmcInfo.c exists", str(app))
    else:
        atext = app.read_text(errors="replace")
        check("PeekMsdc1" in atext and "PeekMsdc1 ();" in atext,
              "A3EmmcInfo reads the MSDC1 window on its own (probe B)")
        check("PcdA3Msdc1MmioRegBase" in atext,
              "probe B reads the same address as the driver, not a second copy")

    # One build, and it is the real one: the probe/full split is gone (#1183-
    # #1185 proved the bring-up on hardware). What must NOT come back is a
    # preprocessor switch that can silently turn the shipped driver into a
    # hardware-free stub, or an image that is built without it at all.
    check("A3_SD_PROBE_ONLY" not in text,
          "the driver has no probe/full switch left (one build, always real)")
    check("A3SdHoldScreen" not in code,
          "the wait-for-key screen hold is gone (it black-screened #1162)")

    # Screen trace: off unless a diagnostic image asks for it, so the shipped
    # image boots to the boot manager with an empty panel.
    check(re.search(r"#define\s+A3_SD_SCREEN_TRACE\s+0", text) is not None,
          "A3_SD_SCREEN_TRACE defaults to 0 (the shipped image prints nothing)")

    dsc = (root / "Platform/OPPO/A3Pkg/a3.dsc").read_text(errors="replace")
    fdf = (root / "Platform/OPPO/A3Pkg/a3.fdf").read_text(errors="replace")
    check(re.search(r"^\s*A3_ENABLE_SD_HOST\s*=", dsc, re.M) is None and
          re.search(r"^\s*A3_SD_HOST_FULL\s*=", dsc, re.M) is None,
          "a3.dsc no longer defines A3_ENABLE_SD_HOST / A3_SD_HOST_FULL")
    check("INF MediaTekPkg/Drivers/Mt6771SdHostDxe/Mt6771SdHostDxe.inf" in fdf and
          "!ifdef $(A3_ENABLE_SD_HOST)" not in fdf,
          "a3.fdf packs the microSD driver unconditionally")
    # FALSE is the shipped state (silent boot). TRUE is the temporary diagnostic
    # state while the microSD read path is being chased - a release build compiles
    # DEBUG() out, so the driver's own verdict is the only way to see which LBA
    # and which wait failed.
    check(re.search(r"^\s*A3_SD_SCREEN_TRACE\s*=\s*(FALSE|TRUE)", dsc, re.M) is not None,
          "a3.dsc sets A3_SD_SCREEN_TRACE (FALSE ships silent, TRUE is the "
          "temporary diagnostic state)")

    if hdr.is_file():
        h = hdr.read_text(errors="replace")
        for name in ("MT6771_CMD_WAIT_TIMEOUT_US", "MT6771_DAT_WAIT_TIMEOUT_US",
                     "MT6771_BUSY_WAIT_TIMEOUT_US"):
            m = re.search(name + r"\s+(\d+)u", h)
            check(m is not None and int(m.group(1)) <= 2000000,
                  f"{name} <= 2 s",
                  "missing or above 2 s")


def verify_edk2_patches(root):
    print("[invariants] EDK2 build-time patches")
    patch = root / "Patches/apply_edk2_mtk_patches.py"
    check(patch.is_file(), "MTK EDK2 patch script exists", str(patch))
    if patch.is_file():
        text = patch.read_text(errors="replace")
        check("RsvdZ5 = 1" in text,
              "patch writes MTK EP_BPKTS(1) to RsvdZ5")
        check("USB_ENDPOINT_CONTROL" in text,
              "patch anchor targets the endpoint-context initializers")
        check(text.count("count(anchor)") >= 1,
              "patch checks anchor count before applying")
        check("updated = text.replace(anchor, block + anchor)" in text,
              "patch replaces ALL anchor matches (both 32- and 64-byte paths)")
    build = root / "build.sh"
    check(build.is_file() and "apply_edk2_mtk_patches.py" in build.read_text(),
          "build.sh runs the EDK2 patch script")


def verify_porting_invariants(root):
    print("[invariants] OTG / USB source values")
    src = (root / "Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771UsbHostDxe"
                  "/Mt6771UsbHostDxe.c")
    if not src.is_file():
        check(False, "Mt6771UsbHostDxe.c exists", str(src))
        return
    text = src.read_text(errors="replace")
    for name, value, why in USB_HOST_INVARIANTS:
        pattern = r"#define\s+" + re.escape(name) + r"\s+.*" + re.escape(value)
        check(re.search(pattern, text) is not None,
              name + " uses " + value + " (" + why + ")",
              "definition missing or value changed")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("boot_image", nargs="?")
    ap.add_argument("fd", nargs="?")
    ap.add_argument("--root", default=None,
                    help="repository root (default: parent of Tools/)")
    ap.add_argument("--usb-mode", default=None, choices=["OTG", "ACM"],
                    help="which USB driver the image is expected to contain")
    args = ap.parse_args()

    root = Path(args.root) if args.root else Path(__file__).resolve().parent.parent

    verify_platform(root, args.usb_mode)
    verify_porting_invariants(root)
    verify_sd_host_bounded(root)
    verify_edk2_patches(root)
    verify_live_diagnostics(root)
    verify_last_commit_helper(root)

    if args.boot_image:
        p = Path(args.boot_image)
        if not p.is_file():
            check(False, "boot image exists", str(p))
        else:
            verify_boot_image(p)
    else:
        print("[boot.img] skipped (no path given)")

    if args.fd:
        fd = Path(args.fd)
        if not fd.is_file():
            check(False, "firmware volume exists", str(fd))
        else:
            print(f"[firmware] {fd}")
            data = fd.read_bytes()
            check(len(data) > 0, "firmware volume is non-empty")
            # FFS files are GUID-keyed; the UI names are UTF-16 and only exist
            # for files that declare one, so just assert sensible size.
            check(len(data) <= 8 * 1024 * 1024,
                  "firmware volume fits the 8 MiB FD region limit",
                  f"size={len(data)}")

    print()
    if FAILS:
        print(f"{len(FAILS)} of {CHECKS} checks FAILED:")
        for f in FAILS:
            print(f"  - {f}")
        return 1

    print(f"all {CHECKS} checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
