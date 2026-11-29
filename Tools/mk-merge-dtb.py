#!/usr/bin/env python3
"""Merge the vendor reserved-memory map into our device tree.

The vendor tree LK builds (and boot.img therefore carries) reserves 24 memory
regions for ATF, TEE, the modem (CCCI), SCP/SSPM, the VPU firmware, the display
framebuffer and so on. The tree we ship only declares three of them, so Linux
believes the rest is ordinary RAM and hands it out:

  * userspace gets SIGSEGV/SIGILL when hardware DMA overwrites its pages
  * the kernel itself oopses when a structure lands in a reserved area
  * reads fail with EIO when the block layer's data is clobbered
  * pstore never survives, because 0x54410000 is one of the regions we forgot

Reserved-memory declarations are pure data: merging them changes neither clock
bindings nor the msdc compatible, so this is safe for the driver side.

Usage: mk-merge-dtb.py <ours.dtb> <lk-vendor.dtb> <out.dtb>
"""
import re
import subprocess
import sys
import tempfile
import os


def to_dts(path: str) -> str:
    return subprocess.run(
        ["dtc", "-I", "dtb", "-O", "dts", "-o", "-", path],
        check=True, capture_output=True,
    ).stdout.decode()


def block(text: str, header_re: str) -> str:
    """Return the body between the braces of the first matching block."""
    m = re.search(header_re, text)
    if not m:
        raise SystemExit(f"block not found: {header_re}")
    start = text.index("{", m.start())
    depth = 0
    for i in range(start, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[start + 1:i]
    raise SystemExit("unbalanced braces")


def find_first_child(text: str, body_start: int, body_end: int) -> int:
    """Offset of the first subnode inside a block body.

    DTS requires properties to precede subnodes, so new children must be inserted
    before the first node, not straight after the opening brace.
    """
    i = body_start
    while i < body_end:
        eol = text.find("\n", i)
        if eol < 0 or eol > body_end:
            break
        line = text[i:eol].strip()
        if line.endswith("{") and not line.startswith("/*"):
            return i
        i = eol + 1
    return body_end


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__)
        return 1
    ours_p, lk_p, out_p = sys.argv[1:4]

    ours = to_dts(ours_p)
    lk = to_dts(lk_p)

    lk_body = block(lk, r"reserved-memory\s*\{")
    ours_body = block(ours, r"reserved-memory\s*\{")

    # copy every direct child of LK's reserved-memory, except its pstore block:
    # that one sits at 0x54410000 which this firmware overwrites, we add our own
    # ramoops region higher up instead.
    kept = []

    # node names our tree already declares: the vendor tree has the same three
    # (sspm_share, scp_share, consys) and duplicates make dtc refuse the file
    import re as _re
    our_names = set(_re.findall(r"^\s*([A-Za-z0-9_@.\-]+)\s*\{", ours_body, _re.M))
    depth = 0
    cur = []
    for line in lk_body.splitlines(keepends=True):
        stripped = line.strip()
        if depth == 0 and stripped.endswith("{"):
            cur = [line]
            depth = 1
            continue
        if depth:
            cur.append(line)
            depth += line.count("{") - line.count("}")
            if depth == 0:
                blob = "".join(cur)
                name = cur[0].strip().split("{")[0].strip()
                if name in our_names:
                    cur = []
                    continue
                if "mediatek,pstore" not in blob:
                    # Drop phandle/linux,phandle: the vendor tree numbers them and
                    # a collision with the ones our tree already uses makes dtc
                    # reject the merged file outright.
                    blob = "\n".join(
                        line for line in blob.splitlines()
                        if "phandle = " not in line
                    ) + "\n"
                    kept.append(blob)
                cur = []

    # Only the vendor children are inserted; our own body (properties and nodes)
    # stays exactly where it is, otherwise the properties would end up repeated
    # after subnodes and dtc would reject the file.
    merged = ("\n".join(kept)).rstrip() + "\n"
    m = re.search(r"reserved-memory\s*\{", ours)
    body_start = ours.index("{", m.start()) + 1
    body_end = body_start + len(block(ours, r"reserved-memory\s*\{"))
    idx = find_first_child(ours, body_start, body_end)
    ours = ours[:idx] + merged + ours[idx:]

    with tempfile.NamedTemporaryFile("w", suffix=".dts", delete=False) as f:
        f.write(ours)
        tmp = f.name
    try:
        r = subprocess.run(
            ["dtc", "-I", "dts", "-O", "dtb", "-o", out_p, tmp],
            capture_output=True,
        )
        if r.returncode != 0:
            err = r.stderr.decode(errors="replace").strip().splitlines()
            for line in err[:12]:
                print("dtc: " + line, file=sys.stderr)
            return 1
    finally:
        os.unlink(tmp)

    print(f"wrote {out_p} (+{len(kept)} reserved regions from the vendor tree)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
