#!/usr/bin/env python3
"""Add a pstore/ramoops reserved-memory node to the board DTB.

The running system kept losing crash logs: ramoops was configured through the
kernel command line at 0x54410000, which the firmware itself uses, so every boot
wiped the previous dump before Linux could read it.

Putting the region in /reserved-memory instead makes the kernel carve it out at
DT scan time and it is placed high in RAM (0x13f000000, just under the 5 GiB
mark), well away from anything the firmware touches.

Usage: mk-ramoops-dtb.py <in.dtb> <out.dtb> [address_hex] [size_hex]
"""
import subprocess
import sys
import tempfile
import os

ADDR = "0x13f000000"
SIZE = "0x100000"


def split_cells(value: str):
    v = int(value, 16)
    return (v >> 32) & 0xFFFFFFFF, v & 0xFFFFFFFF


def main() -> int:
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    src, dst = sys.argv[1], sys.argv[2]
    addr = sys.argv[3] if len(sys.argv) > 3 else ADDR
    size = sys.argv[4] if len(sys.argv) > 4 else SIZE
    a_hi, a_lo = split_cells(addr)
    s_hi, s_lo = split_cells(size)

    dts = subprocess.run(
        ["dtc", "-I", "dtb", "-O", "dts", "-o", "-", src],
        check=True, capture_output=True,
    ).stdout.decode()

    node = (
        f"\t\tramoops@{addr[2:]} {{\n"
        "\t\t\tcompatible = \"ramoops\";\n"
        f"\t\t\treg = <0x{a_hi:x} 0x{a_lo:x} 0x{s_hi:x} 0x{s_lo:x}>;\n"
        "\t\t\trecord-size = <0x20000>;\n"
        "\t\t\tconsole-size = <0x80000>;\n"
        "\t\t\tftrace-size = <0x0>;\n"
        "\t\t\tpmsg-size = <0x0>;\n"
        "\t\t};\n"
    )

    marker = "reserved-memory {"
    i = dts.find(marker)
    if i < 0:
        print("ERROR: no reserved-memory node; layout changed", file=sys.stderr)
        return 1

    # Insert before the first subnode: DTS requires properties to precede
    # subnodes, so putting the node straight after the opening brace makes dtc
    # reject the file when #address-cells/ranges follow.
    j = dts.index("\n", i) + 1
    depth = 0
    k = dts.index("{", i)
    pos = k + 1
    while pos < len(dts):
        eol = dts.find("\n", pos)
        if eol < 0:
            break
        line = dts[pos:eol].strip()
        if line.endswith("{"):
            j = pos
            break
        pos = eol + 1
    dts = dts[:j] + node + dts[j:]

    with tempfile.NamedTemporaryFile("w", suffix=".dts", delete=False) as f:
        f.write(dts)
        tmp = f.name
    try:
        r = subprocess.run(["dtc", "-I", "dts", "-O", "dtb", "-o", dst, tmp], capture_output=True)
        if r.returncode != 0:
            for line in r.stderr.decode(errors="replace").strip().splitlines()[:10]:
                print("dtc: " + line, file=sys.stderr)
            return 1
    finally:
        os.unlink(tmp)

    print(f"wrote {dst} (ramoops at {addr}, size {size})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
