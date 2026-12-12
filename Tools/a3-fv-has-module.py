#!/usr/bin/env python3
"""Report whether a module's FFS file is inside a FV image, by FILE_GUID.

Usage:
    python3 Tools/a3-fv-has-module.py Build/a3/RELEASE_CLANG38/FV/FVMAIN.Fv \\
        2C6B57A1-91D4-4F3E-8C21-7A5B0D9E4F62

Exit status: 0 = the FFS is in the FV, 1 = it is not, 2 = usage/IO error.

Why this exists: a module can be built, can appear under Build/.../FV/Ffs/, and
still not be in the firmware that ships, because a3.fdf decides what gets packed.
The GenFds intermediate FVMAIN.Fv is the authoritative, uncompressed list of what
went into FvMain - checking it answers "is the experimental driver really in the
image?" before anyone flashes a phone with it.

The GUID is the FFS header's file name, stored as an EFI_GUID: the first three
fields are little-endian, so the search bytes are the three shortest fields
reversed followed by the 8-byte tail in order.

This checks the FVMAIN.Fv intermediate. The final A3_UEFI*.fd embeds FvMain
LZMA-compressed inside FVMAIN_COMPACT, so grepping the .fd for the same bytes
finds nothing even when the module is present.
"""

import sys


def guid_to_ffs_bytes(text):
    parts = text.strip().replace("{", "").replace("}", "").split("-")
    if len(parts) != 5:
        raise ValueError("expected a GUID like 2C6B57A1-91D4-4F3E-8C21-7A5B0D9E4F62")
    d1, d2, d3, d4, d5 = parts
    if (len(d1), len(d2), len(d3), len(d4), len(d5)) != (8, 4, 4, 4, 12):
        raise ValueError("malformed GUID: " + text)
    return (
        bytes.fromhex(d1)[::-1]
        + bytes.fromhex(d2)[::-1]
        + bytes.fromhex(d3)[::-1]
        + bytes.fromhex(d4)
        + bytes.fromhex(d5)
    )


def main(argv):
    if len(argv) != 3:
        sys.stderr.write(__doc__)
        return 2
    path, guid = argv[1], argv[2]
    try:
        needle = guid_to_ffs_bytes(guid)
        with open(path, "rb") as handle:
            blob = handle.read()
    except (OSError, ValueError) as error:
        sys.stderr.write("error: %s\n" % error)
        return 2

    count = blob.count(needle)
    if count:
        print("%s: %s is present (%d FFS header%s)" % (
            path, guid.upper(), count, "" if count == 1 else "s"))
        return 0

    print("%s: %s is NOT present" % (path, guid.upper()))
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
