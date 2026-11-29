#!/usr/bin/env python3
"""Turn the board DTB into an OTG-enabled variant.

The kernel already ships what plug-and-play needs:

  * drivers/extcon/extcon-a3-usb-id.c reports EXTCON_USB_HOST from the ID pin
    (GPIO 41, DI register 0x210 bit 9), compatible "oppo,a3-usb-id"
  * mtu3 supports dual role and consumes an "extcon" phandle

but the board device tree neither instantiates the extcon node nor points the
usb3 node at it, and it pins dr_mode = "peripheral". As a result the port can
never switch roles at runtime.

This script rewrites the compiled DTB:

  1. dr_mode "peripheral" -> "otg"
  2. adds "extcon = <&a3_usb_id>" to the usb3 node
  3. instantiates the "oppo,a3-usb-id" extcon node

Usage: mk-otg-dtb.py <in.dtb> <out.dtb>
"""
import subprocess
import sys
import tempfile
import os


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 1
    src, dst = sys.argv[1], sys.argv[2]

    dts = subprocess.run(
        ["dtc", "-I", "dtb", "-O", "dts", "-o", "-", src],
        check=True, capture_output=True,
    ).stdout.decode()

    if '"peripheral"' not in dts:
        print("ERROR: dr_mode = peripheral not found; layout changed", file=sys.stderr)
        return 1

    # 1 + 2: switch the usb3 node to OTG and teach it about the ID extcon
    dts = dts.replace(
        'dr_mode = "peripheral";',
        'dr_mode = "otg";\n\t\t\textcon = <&a3_usb_id>;',
        1,
    )

    # 3: instantiate the extcon provider at the end of the root node
    idx = dts.rstrip().rfind("};")
    if idx < 0:
        print("ERROR: cannot find the root node end", file=sys.stderr)
        return 1
    node = (
        '\n\ta3_usb_id: a3-usb-id {\n'
        '\t\tcompatible = "oppo,a3-usb-id";\n'
        '\t};\n'
    )
    dts = dts[:idx] + node + dts[idx:]

    with tempfile.NamedTemporaryFile("w", suffix=".dts", delete=False) as f:
        f.write(dts)
        tmp = f.name
    try:
        subprocess.run(["dtc", "-I", "dts", "-O", "dtb", "-o", dst, tmp], check=True)
    finally:
        os.unlink(tmp)

    print(f"wrote {dst} (dr_mode=otg + extcon)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
