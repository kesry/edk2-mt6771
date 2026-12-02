#!/usr/bin/env node
/*
 * Merge the vendor reserved-memory map into our device tree, at the FDT level.
 *
 * The text (dtc) route kept failing for structural reasons - properties must
 * precede subnodes, node names collide, phandles collide - and none of it could
 * be checked without dtc on the build host. Working on the binary tree removes
 * every one of those failure modes and makes the result testable locally.
 *
 * Usage: fdt_merge.js <ours.dtb> <lk-vendor.dtb> <out.dtb>
 */
"use strict";
const fs = require("fs");

function parse(file) {
  const b = fs.readFileSync(file);
  const be32 = (o) => b.readUInt32BE(o);
  if (be32(0) !== 0xd00dfeed) throw new Error(`${file}: not an FDT`);
  const offStruct = be32(8), offStrings = be32(12), offRsv = be32(16);
  const str = (off) => {
    let e = offStrings + off, x = e;
    while (b[x] !== 0) x++;
    return b.slice(e, x).toString();
  };
  // memory reserve map: keep the raw bytes (16 byte entries, zero terminated)
  const rsv = [];
  for (let o = offRsv; ; o += 16) {
    const a = b.readBigUInt64BE(o), s = b.readBigUInt64BE(o + 8);
    if (a === 0n && s === 0n) break;
    rsv.push([a, s]);
  }

  const root = { name: "", props: [], children: [] };
  const stack = [root];
  let o = offStruct;
  for (;;) {
    const tok = be32(o); o += 4;
    if (tok === 1) {
      let e = o; while (b[e] !== 0) e++;
      const name = b.slice(o, e).toString();
      o = (e + 1 + 3) & ~3;
      const node = { name, props: [], children: [] };
      stack[stack.length - 1].children.push(node);
      stack.push(node);
    } else if (tok === 2) {
      stack.pop();
    } else if (tok === 3) {
      const len = be32(o), no = be32(o + 4); o += 8;
      const val = Buffer.from(b.slice(o, o + len));
      o = (o + len + 3) & ~3;
      stack[stack.length - 1].props.push([str(no), val]);
    } else if (tok === 4) {
      /* NOP */
    } else if (tok === 9) {
      break;
    } else {
      throw new Error(`${file}: bad token 0x${tok.toString(16)}`);
    }
  }
  // The FDT root is itself a BEGIN_NODE with an empty name, so unwrap it.
  const realRoot =
    root.children.length === 1 && root.children[0].name === "" ? root.children[0] : root;
  return { root: realRoot, rsv };
}

function serialize({ root, rsv }) {
  const strings = [];
  const stringOff = new Map();
  const strOff = (s) => {
    if (stringOff.has(s)) return stringOff.get(s);
    let off = strings.reduce((n, x) => n + x.length + 1, 0);
    strings.push(s);
    stringOff.set(s, off);
    return off;
  };

  const chunks = [];
  const push = (buf) => chunks.push(buf);
  const u32 = (v) => { const b = Buffer.alloc(4); b.writeUInt32BE(v >>> 0); return b; };
  const pad = () => { const n = (4 - ((chunks.reduce((a, c) => a + c.length, 0)) % 4)) % 4; if (n) push(Buffer.alloc(n)); };

  const emit = (node) => {
    push(u32(1));
    push(Buffer.from(node.name + "\0", "latin1"));
    pad();
    for (const [name, val] of node.props) {
      push(u32(3));
      push(u32(val.length));
      push(u32(strOff(name)));
      push(val);
      pad();
    }
    for (const child of node.children) emit(child);
    push(u32(2));
  };
  emit(root);
  push(u32(9));

  const structBlock = Buffer.concat(chunks);
  const stringsBlock = Buffer.from(strings.map((s) => s + "\0").join(""), "latin1");
  const rsvEntries = Buffer.alloc((rsv.length + 1) * 16);
  rsv.forEach(([a, s], i) => {
    rsvEntries.writeBigUInt64BE(a, i * 16);
    rsvEntries.writeBigUInt64BE(s, i * 16 + 8);
  });

  const offRsv = 0x28 + 0; // fixed below
  const headerSize = 0x28;
  const offStruct = headerSize + rsvEntries.length;
  const offStrings = offStruct + structBlock.length;
  const total = offStrings + stringsBlock.length;

  const hdr = Buffer.alloc(headerSize);
  hdr.writeUInt32BE(0xd00dfeed, 0);
  hdr.writeUInt32BE(total, 4);
  hdr.writeUInt32BE(offStruct, 8);
  hdr.writeUInt32BE(offStrings, 12);
  hdr.writeUInt32BE(headerSize, 16);
  hdr.writeUInt32BE(17, 20); // version
  hdr.writeUInt32BE(16, 24); // last_comp_version
  hdr.writeUInt32BE(0, 28);  // boot_cpuid_phys
  hdr.writeUInt32BE(stringsBlock.length, 32);
  hdr.writeUInt32BE(structBlock.length, 36);

  return Buffer.concat([hdr, rsvEntries, structBlock, stringsBlock]);
}


/*
 * Wire the CONSYS node for the vendored connectivity stack.
 *
 * The known-good board tree (the vendor blob the 6.12 kernel boots with) has
 * consys@18070000 with reg/interrupts/memory-region, but no supply properties:
 * the vendor driver poked the PMIC directly. The cosmo stack asks for named
 * regulators, so point it at the mt6358 LDO children that are already in the
 * tree. Idempotent, and a no-op when the node or the regulators are absent.
 */
function findPath(root, segs) {
  let n = root;
  for (const seg of segs) {
    n = n.children.find((c) => c.name.split("@")[0] === seg.split("@")[0]);
    if (!n) return null;
  }
  return n;
}
function phandleOf(node) {
  const p = node && node.props.find(([n]) => n === "phandle" || n === "linux,phandle");
  return p ? p[1].readUInt32BE(0) : null;
}
function setProp(node, name, buf) {
  node.props = node.props.filter(([n]) => n !== name);
  node.props.push([name, buf]);
}
function wireConsys(root) {
  // A/B reference trees are staged with NO_CONSYS_WIRING=1 so they stay a
  // byte-for-byte copy of what the 6.12 kernel boots with.
  if (process.env.NO_CONSYS_WIRING === "1") return "skipped (NO_CONSYS_WIRING=1)";
  const consys = findPath(root, ["consys@18070000"]);
  if (!consys) return "no consys node";

  // The LK tree carries the PMIC regulators the way the vendor driver wanted
  // them: a "mt6358regulator" container whose children are ldo_vcn18 /
  // ldo_vcn28 / ldo_vcn33_wifi. Mainline's mt6357-regulator never looks there:
  //
  //   drivers/regulator/of_regulator.c:478-518  regulator_of_get_init_node()
  //     search = of_get_child_by_name(dev->of_node, desc->regulators_node)
  //     name   = child->name                    (no regulator-compatible prop)
  //     if (!strcmp(desc->of_match, name)) return child;
  //
  // mt6357-regulator.c declares regulators_node = "regulators" and uses hyphens
  // in every of_match string: "ldo-vcn18", "ldo-vcn28", "ldo-vcn33-wifi"
  // (mt6357-regulator.c:360-362, 397-398).
  //
  // Neither the container name nor the child names match, so
  // devm_regulator_get() returns -ENODEV, reg_VCN18/28/33 all stay NULL, and
  // every regulator_enable() in consys_hw_vcn18_ctrl() / consys_hw_vcn28_ctrl()
  // is skipped by its own "if (reg_X)" guard. CONSYS then runs with its 1.8 V,
  // 2.8 V and 3.3 V rails never enabled - exactly what the bring-up log showed:
  //
  //   [E]consys_pmic_get_from_dts(396):Regulator_get VCN_1V8 fail
  //   [E]consys_pmic_get_from_dts(401):Regulator_get VCN_2V8 fail
  //   [E]consys_pmic_get_from_dts(406):Regulator_get VCN33 fail
  //
  // Build the container mainline wants and give it correctly named children,
  // cloning each LK node so its phandle - already referenced elsewhere in the
  // tree - keeps pointing at a node that still exists.
  const pmic = findPath(root, ["pwrap@1000d000", "mt6358-pmic"]);
  if (!pmic) return "no mt6358-pmic node";
  const lkRegs = findPath(root, ["pwrap@1000d000", "mt6358-pmic", "mt6358regulator"]);

  let regs = findPath(root, ["pwrap@1000d000", "mt6358-pmic", "regulators"]);
  if (!regs) {
    regs = { name: "regulators", props: [], children: [] };
    pmic.children.push(regs);
  }

  const want = [
    ["vcn18-supply", "ldo_vcn18", "ldo-vcn18"],
    ["vcn28-supply", "ldo_vcn28", "ldo-vcn28"],
    ["vcn33-supply", "ldo_vcn33_wifi", "ldo-vcn33-wifi"],
  ];
  const done = [];
  for (const [prop, lkName, mlName] of want) {
    let node = regs.children.find((c) => c.name === mlName);
    if (!node) {
      const src = lkRegs && lkRegs.children.find((c) => c.name === lkName);
      if (!src) continue;
      // Drop the vendor "regulator-fixed" compatible: it would make the fixed
      // regulator driver claim the node as a GPIO-switched rail instead of
      // letting mt6357-regulator bind it as an LDO. Keep phandle/voltages.
      node = {
        name: mlName,
        props: src.props.filter(([n]) => n !== "compatible"),
        children: [],
      };
      // Keep these rails on. The vendor tree marks ldo_vcn18 and ldo_vcn28
      // compatible = "regulator-fixed" (mt6357.dtsi:102-115): fixed rails with no
      // enable control, so on stock their regulator_disable() never wrote to the
      // PMIC. Cloning them as real MT6357 LDOs changed that, and
      // regulator_late_cleanup() (drivers/regulator/core.c:6514) then disabled
      // them at the end of boot - which is exactly where the reboot stopped, at
      // "vcn28: disabling". always_on makes that cleanup return early
      // (core.c:6521) and turns a consumer disable into a no-op (core.c:3057),
      // without going back to the fake regulator-fixed compatible.
      if (!node.props.some(([n]) => n === "regulator-always-on"))
        node.props.push(["regulator-always-on", Buffer.alloc(0)]);
      regs.children.push(node);
    }
    const h = phandleOf(node);
    if (h === null) continue;
    const b = Buffer.alloc(4);
    b.writeUInt32BE(h, 0);
    setProp(consys, prop, b);
    done.push(prop + "=0x" + h.toString(16));
  }
  // Drop only the three LK nodes that were cloned above, not the whole vendor
  // container: 39 other children (ldo_vemc, ldo_vmch, ldo_vmc, the bucks, ...)
  // have no mainline-named counterpart here and are still referenced by phandle
  // from elsewhere in the tree -
  //
  //   msdc@11240000   vmmc-supply  -> ldo_vmch
  //   msdc@11240000   vqmmc-supply -> ldo_vmc
  //   ufshci@11270000 vcc-supply   -> ldo_vemc
  //
  // Removing the whole container would leave those dangling. The clones reuse
  // their source phandles, so the originals of exactly those three must go or
  // of_find_node_by_phandle() may return the vendor-named node instead.
  if (lkRegs) {
    const cloned = new Set(["ldo_vcn18", "ldo_vcn28", "ldo_vcn33_wifi"]);
    lkRegs.children = lkRegs.children.filter((c) => !cloned.has(c.name));
  }


  return done.length ? done.join(" ") : "no regulators found";
}

function find(node, name) {
  return node.children.find((c) => c.name.split("@")[0] === name);
}

// ---------------------------------------------------------------------------
// eMMC timing caps.
//
// The vendor board DTS declares these for the eMMC controller:
//
//   oppo-source/A3-8.1-kernel-source
//   arch/arm64/boot/dts/mediatek/cust_mt6771_msdc.dtsi:17  &msdc0 { ... }
//     cap-mmc-highspeed; mmc-ddr-1_8v; mmc-hs200-1_8v; mmc-hs400-1_8v;
//
// The booted DTB has none of them, and the mainline driver never invents them -
// mtk-sd sets only MMC_CAP_CMD23 itself, everything else comes from DT through
// mmc_of_parse() (drivers/mmc/core/host.c:358-396). Without them
// mmc_set_clock() clamps to card->csd.max_dtr (drivers/mmc/core/mmc.c:1006-1014),
// i.e. 26 MHz default speed on an 8-bit bus.
//
// Only cap-mmc-highspeed is added here: it is 52 MHz SDR at 3.3 V and needs no
// voltage switch. mmc-ddr-1_8v / mmc-hs200-1_8v / mmc-hs400-1_8v all require VCCQ
// at 1.8 V, and this board cannot do that yet - the only eMMC regulator is the
// MT6357 ldo_vemc (2.9-3.3 V, mt6357.dtsi:201-207), and the node carries no
// vqmmc-supply for mtk-sd's start_signal_voltage_switch to drive (mtk-sd.c:1650,
// which silently returns 0 when vqmmc is absent). Adding them before that is
// solved would ask the card for a timing its I/O voltage cannot support.
const MMC_CAPS_STEP1 = ["cap-mmc-highspeed"];

function wireMmcTiming(root) {
  // Same guard style as wireConsys: the A/B reference tree must stay byte-exact
  // with what the 6.12 kernel boots.
  if (process.env.NO_MMC_TIMING === "1") return "skipped (NO_MMC_TIMING=1)";
  const n = findPath(root, ["msdc@11230000"]);
  if (!n) return "no msdc@11230000 node";
  const added = [];
  for (const name of MMC_CAPS_STEP1) {
    if (n.props.some(([p]) => p === name)) continue;
    setProp(n, name, Buffer.alloc(0));   // boolean property: length 0
    added.push(name);
  }
  return added.length ? added.join(" ") : "already present";
}

// ---------------------------------------------------------------------------
// PMIC: mediatek,mt6357 in the tree, MT6358 in the silicon.
//
// The merged tree carries
//
//   pwrap@1000d000/mt6358-pmic   compatible = "mediatek,mt6357"
//
// and the node name has been right all along. Measured on the device through the
// pwrap regmap:
//
//   A3 PMIC[vcn28 on] SWCID=0x5820 (id 0x58)
//
// 0x58 is MT6358_CHIP_ID (include/linux/mfd/mt6397/core.h:19). Getting that wrong
// costs three things at once:
//
//   mt6397-core    builds mt6357_devs cells instead of mt6358_devs
//   mt6357-regulator  uses the MT6357 register map, which sits exactly 0x200 below
//                     the MT6358 one (VCN18_CON0 0x1a58 vs 0x1c58, VCN33_CON0_1
//                     0x1b2a vs 0x1d2a, VCN28_CON0 0x1b88 vs 0x1d88), so every
//                     regulator write lands on an unrelated register and the
//                     VCN18/VCN28/VCN33 rails never come up
//   mtk-pmic-wrap  picks pmic_mt6357 (caps = 0) instead of pmic_mt6358
//                     (PWRAP_SLV_CAP_SPI | PWRAP_SLV_CAP_DUALIO) and the wrong
//                     dew_regs
//
// Evidence that the MT6358 map is the real one: writing 0x1d1e (the MT6358
// VCN33_OP_EN) changed that register from 0x1 to 0x3, while the MT6357 address
// 0x1b1e never moved.
//
// This is what kept RF calibration from answering: the connectivity core rail
// (VCN18) read 0x0 because it was being read, and written, 0x200 low.
function wirePmicMfd(root) {
  if (process.env.NO_CONSYS_WIRING === "1") return "skipped (NO_CONSYS_WIRING=1)";
  const pmic = findPath(root, ["pwrap@1000d000", "mt6358-pmic"]);
  if (!pmic) return "no mt6358-pmic node";
  const cur = pmic.props.find(([n]) => n === "compatible");
  const now = cur ? cur[1].toString("latin1").replace(/\0/g, "") : "(none)";
  if (now === "mediatek,mt6358") return "already mediatek,mt6358";
  setProp(pmic, "compatible", Buffer.from("mediatek,mt6358\0", "latin1"));
  return now + " -> mediatek,mt6358";
}

function main() {
  const [oursP, lkP, outP] = process.argv.slice(2);
  if (!oursP || !lkP || !outP) {
    console.error("usage: fdt_merge.js <ours.dtb> <lk-vendor.dtb> <out.dtb>");
    return 2;
  }
  const ours = parse(oursP);
  const lk = parse(lkP);

  const oursRM = find(ours.root, "reserved-memory");
  if (!oursRM) throw new Error("our tree has no reserved-memory node");
  const lkRM = find(lk.root, "reserved-memory");
  if (!lkRM) throw new Error("vendor tree has no reserved-memory node");

  // Drop duplicates left behind by an earlier merge over an already patched
  // bundle (the kernel build is cached, so the input tarball can already carry
  // a previous run's result). Keep the first of each name.
  const seenNames = new Set();
  oursRM.children = oursRM.children.filter((c) => {
    if (seenNames.has(c.name)) return false;
    seenNames.add(c.name);
    return true;
  });

  const have = new Set(oursRM.children.map((c) => c.name));
  let added = 0, skipped = 0;
  for (const child of lkRM.children) {
    const base = child.name.split("@")[0];
    if (have.has(child.name) || have.has(base)) { skipped++; continue; }
    // drop phandles: they are the vendor tree's numbering and collide with ours
    child.props = child.props.filter(([n]) => n !== "phandle" && n !== "linux,phandle");
    oursRM.children.push(child);
    have.add(child.name);
    added++;
  }

  // pstore region of our own, high in RAM: the vendor one at 0x54410000 is
  // overwritten by the firmware every boot. Keyed on the full node name so
  // re-running the merge over an already patched bundle (which happens whenever
  // the kernel build is a cache hit) does not stack a second copy.
  if (!have.has("ramoops@13f000000")) {
    const u32buf = (...vals) => {
      const b = Buffer.alloc(vals.length * 4);
      vals.forEach((v, i) => b.writeUInt32BE(v >>> 0, i * 4));
      return b;
    };
    oursRM.children.push({
      name: "ramoops@13f000000",
      props: [
        ["compatible", Buffer.from("ramoops\0", "latin1")],
        ["reg", u32buf(0x1, 0x3f000000, 0x0, 0x100000)],
        ["record-size", u32buf(0x20000)],
        ["console-size", u32buf(0x80000)],
        ["ftrace-size", u32buf(0)],
        ["pmsg-size", u32buf(0)],
      ],
      children: [],
    });
    added++;
  }

  const pmic = wirePmicMfd(ours.root);
  const wired = wireConsys(ours.root);
  const mmc = wireMmcTiming(ours.root);
  fs.writeFileSync(outP, serialize(ours));
  const total = oursRM.children.length;
  console.log(`merged ${added} region(s), skipped ${skipped} duplicate(s); reserved-memory now has ${total} children`);
  console.log(`pmic mfd     : ${pmic}`);
  console.log(`consys wiring: ${wired}`);
  console.log(`emmc timing   : ${mmc}`);
  return 0;
}

process.exit(main());
