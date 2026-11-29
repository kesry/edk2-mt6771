#!/usr/bin/env python3
"""Build a device tree with the eMMC capped at high-speed (52 MHz).

If reads from the eMMC come back inconsistent (same file hashing differently
across drop_caches, or userspace randomly segfaulting) the msdc timing is the
prime suspect: HS400/HS200 tuning can be marginal on this board. Removing the
speed-mode properties from the mmc node forces the driver down to HS, which is
far less sensitive to delay-line tuning.

Usage: mk-slow-mmc-dtb.py <in.dtb> <out.dtb>
"""
import subprocess
import sys
import tempfile
import os

DROP = (
    "mmc-hs400-1_8v",
    "mmc-hs400-enhanced-strobe",
    "mmc-hs200-1_8v",
    "mmc-hs200-1_2v",
    "mmc-ddr-1_8v",
    "mmc-ddr-1_2v",
)


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 1
    src, dst = sys.argv[1], sys.argv[2]

    dts = subprocess.run(
        ["dtc", "-I", "dtb", "-O", "dts", "-o", "-", src],
        check=True, capture_output=True,
    ).stdout.decode()

    removed = []
    out_lines = []
    for line in dts.splitlines(keepends=True):
        stripped = line.strip()
        hit = next((p for p in DROP if stripped.startswith(p + ";") or stripped.startswith(p + " ")), None)
        if hit:
            removed.append(hit)
            continue
        out_lines.append(line)

    if not removed:
        print("ERROR: no speed-mode properties found; layout changed?", file=sys.stderr)
        return 1

    with tempfile.NamedTemporaryFile("w", suffix=".dts", delete=False) as f:
        f.write("".join(out_lines))
        tmp = f.name
    try:
        subprocess.run(["dtc", "-I", "dts", "-O", "dtb", "-o", dst, tmp], check=True)
    finally:
        os.unlink(tmp)

    print(f"wrote {dst} (removed: {', '.join(sorted(set(removed)))})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
