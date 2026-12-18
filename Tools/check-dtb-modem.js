#!/usr/bin/env node
/*
 * Assert that a boot device tree carries what the modem needs.
 *
 *   node Tools/check-dtb-modem.js <dtb>
 *
 * The modem itself is loaded by LK, which then publishes the memory layout as a
 * tag list and puts its address in /chosen/ccci,modem_info_v2. If the DTB the
 * kernel is booted with does not have that property, ccci_util cannot map the
 * tag list and ccci_mdinit stops at "detect lk info fail, exit" - with no other
 * symptom, because nothing else in the boot path looks at it.
 *
 * The property is a struct _ccci_lk_info_v2, 48 bytes, written by LK in native
 * (little endian) order:
 *
 *   0  u64  tag list physical address   == mblock-15-ccci_tag_mem's reg base
 *   8  u32  tag list size
 *   12 s32  error number                (0 = ok)
 *   16 s32  version                     (>= 2 means the 64-byte tag format)
 *   20 s32  tag count
 *   24 u32  load flag                   (bit 0 set = MD1 image loaded)
 *   28 s32  load errno per MD [4]
 *
 * Exit status: 0 when everything the modem needs is present.
 */
"use strict";

const fs = require("fs");

function parse(file) {
  const b = fs.readFileSync(file);
  const be32 = (o) => b.readUInt32BE(o);
  if (be32(0) !== 0xd00dfeed) throw new Error(`${file}: not an FDT`);
  const offStruct = be32(8);
  const offStrings = be32(12);
  const str = (off) => {
    let e = offStrings + off;
    let x = e;
    while (b[x] !== 0) x++;
    return b.slice(e, x).toString();
  };
  /*
   * The FDT root is itself a BEGIN_NODE with an empty name, so the stack starts
   * empty and the first node pushes "". Joining with "/" then gives "/chosen",
   * not "//chosen" - concatenating a running path string instead produces the
   * double slash and every lookup silently misses.
   */
  const nodes = {};
  const stack = [];
  /* "/" + the non-empty components: the root node is "" and must not add a
   * second slash, or every lookup below silently misses. */
  const pathOf = (parts) => "/" + parts.filter(Boolean).join("/");
  let o = offStruct;
  for (;;) {
    const tok = be32(o);
    o += 4;
    if (tok === 1) {
      let e = o;
      while (b[e] !== 0) e++;
      const name = b.slice(o, e).toString();
      o = (e + 1 + 3) & ~3;
      stack.push(name);
      nodes[pathOf(stack)] = {};
    } else if (tok === 2) {
      stack.pop();
      if (stack.length === 0) break;
    } else if (tok === 3) {
      const len = be32(o);
      const no = be32(o + 4);
      o += 8;
      const val = Buffer.from(b.slice(o, o + len));
      o = (o + len + 3) & ~3;
      nodes[pathOf(stack)][str(no)] = val;
    } else if (tok === 4) {
      /* NOP */
    } else if (tok === 9) {
      break;
    } else {
      throw new Error(`${file}: bad token 0x${tok.toString(16)}`);
    }
  }
  return nodes;
}

const file = process.argv[2];
if (!file) {
  console.error("usage: check-dtb-modem.js <dtb>");
  process.exit(2);
}

const nodes = parse(file);
let bad = 0;
const ok = (m) => console.log("  OK   " + m);
const fail = (m) => { console.log("  FAIL " + m); bad++; };

/* ---- /chosen/ccci,modem_info_v2 ---------------------------------------- */
const chosen = nodes["/chosen"] || {};
const info = chosen["ccci,modem_info_v2"];

if (!info) {
  fail("/chosen/ccci,modem_info_v2 missing - LK's modem tag list is unreachable");
} else if (info.length < 48) {
  fail(`/chosen/ccci,modem_info_v2 is ${info.length} bytes, expected 48`);
} else {
  const base = info.readBigUInt64LE(0);
  const size = info.readUInt32LE(8);
  const errno_ = info.readInt32LE(12);
  const version = info.readInt32LE(16);
  const tags = info.readInt32LE(20);
  const ldflag = info.readUInt32LE(24);

  ok(`/chosen/ccci,modem_info_v2: base=0x${base.toString(16)} size=0x${size.toString(16)} ` +
     `version=${version} tags=${tags} ld_flag=0x${ldflag.toString(16)}`);

  if (base === 0n) fail("tag list address is 0 - LK reported no image loaded");
  if (version < 2) fail(`tag version ${version} < 2, the driver expects the 64-byte tag format`);
  if (tags <= 0) fail("tag count is 0");
  if ((ldflag & 1) === 0) fail("load flag bit 0 clear - MD1 image not loaded by LK");
  if (errno_ !== 0) fail(`LK reported error ${errno_}`);

  /* The address must match the carve-out LK reserved for it. */
  const tagMem = nodes["/reserved-memory/mblock-15-ccci_tag_mem"];
  const reg = tagMem && tagMem.reg;
  if (!reg || reg.length < 16) {
    fail("/reserved-memory/mblock-15-ccci_tag_mem missing");
  } else {
    const rbase = reg.readBigUInt64BE(0);
    const rsize = reg.readBigUInt64BE(8);
    if (rbase !== base) {
      fail(`tag list address 0x${base.toString(16)} is not mblock-15's base ` +
           `0x${rbase.toString(16)} - the DTB and LK disagree`);
    } else {
      ok(`tag list sits inside mblock-15-ccci_tag_mem (0x${rbase.toString(16)}, ` +
         `${rsize} bytes)`);
    }
  }
}

/* ---- the memory carve-outs -------------------------------------------- */
for (const name of ["mblock-16-ccci", "mblock-17-md_smem_ncache", "mblock-18-ccci"]) {
  const n = nodes["/reserved-memory/" + name];
  if (!n || !n.reg) {
    fail(`/reserved-memory/${name} missing`);
    continue;
  }
  const b0 = n.reg.readBigUInt64BE(0);
  const s0 = n.reg.readBigUInt64BE(8);
  ok(`/reserved-memory/${name}: 0x${b0.toString(16)} (${Number(s0) / 1048576} MB)`);
}

/* ---- the driver's platform node --------------------------------------- */
const md = nodes["/mdcldma@10014000"];
if (!md) {
  fail("/mdcldma@10014000 missing - the CCCI driver has nothing to bind to");
} else {
  for (const p of ["reg", "interrupts",
                   "mediatek,md_id", "mediatek,cldma_capability"]) {
    if (md[p]) ok(`/mdcldma@10014000 has ${p}`);
    else fail(`/mdcldma@10014000 is missing ${p}`);
  }
  /*
   * Exactly one clock, and it must be ours: <&scpsys 1> = SCP_SYS_MD1, the MD1
   * MTCMOS power gate that a3-scpsys implements. The vendor ids (38, 39, 46, 49,
   * 55, 93, 94 on infracfg_ao) must be gone - mainline's clk-mt6765 numbers its
   * clocks differently and does not model the CCIF/CLDMA gates, so
   * devm_clk_get() lands on a NULL hw slot and the clock core dereferences it.
   */
  const scpsys = nodes["/scpsys@10001000"];
  const sph = scpsys && scpsys.phandle ? scpsys.phandle.readUInt32BE(0) : null;
  if (!md.clocks) {
    fail("/mdcldma@10014000 has no clocks - MD1 would never be powered");
  } else if (md.clocks.length !== 8) {
    fail(`/mdcldma@10014000 clocks is ${md.clocks.length} bytes, expected one entry (8)`);
  } else {
    const ph = md.clocks.readUInt32BE(0);
    const id = md.clocks.readUInt32BE(4);
    if (sph !== null && ph === sph && id === 1)
      ok("/mdcldma@10014000 clocks = <&scpsys 1> (SCP_SYS_MD1)");
    else
      fail(`/mdcldma@10014000 clocks = <phandle 0x${ph.toString(16)} ${id}>, expected <&scpsys 1>`);
  }
  const cn = md["clock-names"];
  if (cn && cn.toString("latin1").replace(/\0/g, "") === "scp-sys-md1-main")
    ok("/mdcldma@10014000 clock-names = scp-sys-md1-main");
  else
    fail("/mdcldma@10014000 clock-names must be exactly scp-sys-md1-main");
}

for (const p of ["/md_ccif0@1020a000", "/mdcldmamisc@1021c800"]) {
  if (nodes[p]) ok(`${p} present`);
  else fail(`${p} missing`);
}

console.log("");
if (bad === 0) {
  console.log(`${file}: modem device tree complete`);
  process.exit(0);
}
console.log(`${file}: ${bad} problem(s)`);
process.exit(1);
