#!/usr/bin/env python3
"""
Idempotently patch the pinned EDK2 submodule for MT6771 quirks.

The submodule is a pinned gitlink (e7aac7fc...), so we cannot commit changes to
it. build.sh runs this script before each build; each patch is guarded so it
applies exactly once.

Patch: XhciSched.c -- write the MTK periodic-endpoint scheduling hint
(endpoint context reserved[0] = EP_BPKTS(1)) for INT endpoints in both the
32-byte and 64-byte context paths. Linux's xhci-mtk-sch.c does this for MTK
SSUSB controllers; EDK2 leaves the field zero, so interrupt IN (HID keyboard)
never gets a periodic service window while EP0/enumeration still work.
"""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parent.parent
SCHED = ROOT / "Common/edk2/MdeModulePkg/Bus/Pci/XhciDxe/XhciSched.c"
MARK = "MTK_EP_BPKTS"

BLOCK = """        //
        // MT6771 (MediaTek SSUSB) xHCI needs periodic-endpoint scheduling
        // hints in the endpoint context reserved DW. Linux xhci-mtk-sch.c
        // writes ep_ctx->reserved[0] = EP_BPKTS(1) for a directly attached
        // FS/LS interrupt endpoint; EDK2 leaves RsvdZ5 zero. Without it the
        // controller has no periodic service window and HID interrupt IN
        // never returns data (control/EP0 and enumeration still work).
        //
        InputContext->EP[Dci-1].RsvdZ5 = 1;   // MTK_EP_BPKTS(1)

"""




GPT = ROOT / "Common/edk2/MdeModulePkg/Universal/Disk/PartitionDxe/Gpt.c"
GPT_MARK = "MTK_PART_ATTR"


def patch_gpt() -> int:
    """Keep GPT partitions visible even when attribute bit1 is set.

    UEFI spec: GPT attribute bit1 means "No Block IO Protocol" - firmware
    should hide the partition. Some vendor tooling (including the Android
    partition table on this phone) sets it on partitions we still need: the
    cache partition is where the ESP lives on OPPO A3, so hiding it means the
    firmware never sees \\EFI\\BOOT\\BOOTAA64.EFI and falls back to the Shell.

    Drop the OsSpecific term from the skip condition in
    PartitionInstallGptChildHandles(). Unused, out-of-range and overlapping
    entries are still rejected.
    """
    if not GPT.is_file():
        print("SKIP: Gpt.c not present (submodule not checked out?)", file=sys.stderr)
        return 0

    text = GPT.read_bytes().decode("utf-8")
    if GPT_MARK in text:
        print("GPT attribute patch already applied")
        return 0

    nl = "\r\n" if "\r\n" in text else "\n"
    old = ("        PEntryStatus[Index].Overlap ||" + nl +
           "        PEntryStatus[Index].OsSpecific" + nl)
    new = ("        PEntryStatus[Index].Overlap ||" + nl +
           "        // " + GPT_MARK + ": do not hide a partition just because" + nl +
           "        // GPT attribute bit1 (No Block IO Protocol) is set. Vendor tooling" + nl +
           "        // sets it on partitions we still need, e.g. the cache partition" + nl +
           "        // used as an ESP on OPPO A3; hiding it makes the firmware miss" + nl +
           "        // BOOTAA64.EFI and fall back to the Shell." + nl +
           "        0" + nl)

    if old not in text:
        print("ERROR: Gpt.c anchor not found; GPT patch NOT applied", file=sys.stderr)
        return 1

    GPT.write_bytes(text.replace(old, new, 1).encode("utf-8"))
    print("Applied GPT patch: partitions with attribute bit1 stay visible")
    return 0


def main() -> int:
    if not SCHED.is_file():
        print("SKIP: XhciSched.c not present (submodule not checked out?)", file=sys.stderr)
        return patch_gpt()

    raw = SCHED.read_bytes()
    text = raw.decode("utf-8")

    nl = "\r\n" if "\r\n" in text else "\n"
    block = BLOCK.replace("\n", nl)
    # Insert immediately BEFORE the `break;` that follows the INT-ring creation
    # block. Using the `case USB_ENDPOINT_CONTROL:` label makes the anchor unique
    # to the two endpoint-context initializers and keeps it clear of the DEBUG((
    # macro above, whose closing `));` has the same indentation.
    anchor = ("        break;" + nl + nl +
              "      case USB_ENDPOINT_CONTROL:" + nl)

    count = text.count(anchor)
    if count == 0 and MARK not in text:
        print("ERROR: XhciSched.c anchor not found; patch NOT applied", file=sys.stderr)
        return 1

    if MARK not in text:
        updated = text.replace(anchor, block + anchor)
        SCHED.write_bytes(updated.encode("utf-8"))
        print(f"Applied MTK periodic-schedule patch to {count} endpoint init site(s)")
    else:
        updated = text
        print("MTK periodic-schedule patch already applied")

    return patch_gpt()


if __name__ == "__main__":
    sys.exit(main())
