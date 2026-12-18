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

/* Read a string property, dropping the NUL padding of a flattened DT blob. */
function strProp(node, name) {
  const p = node && node.props.find(([n]) => n === name);
  return p ? p[1].toString("latin1").replace(/\0+$/, "") : null;
}

function pmicNode(root) {
  return findPath(root, ["pwrap@1000d000", "mt6358-pmic"]);
}

function pmicIsMt6358(root) {
  const p = pmicNode(root);
  return !!p && strProp(p, "compatible") === "mediatek,mt6358";
}

/*
 * Bind the PMIC model the hardware actually is: MT6358, not MT6357.
 *
 * The vendor firmware blob says
 *
 *   /pwrap@1000d000/mt6358-pmic  compatible = "mediatek,mt6357"
 *
 * but everything else in that same node is MT6358: the node is called
 * mt6358-pmic, its children are mt6358_rtc / mt6358_misc / mt6358_gauge /
 * mt6358-auxadc, the regulator container is mt6358regulator, and the rails it
 * declares (buck_vproc11, buck_vproc12, buck_vgpu, buck_vs2, buck_vdram1,
 * buck_vdram2, ldo_vbif28) do not exist in MT6357 at all
 * (include/linux/regulator/mt6357-regulator.h has one VPROC, no VGPU/VS2).
 * MT6771 is 4x A73 + 4x A53 (8 cpus in this very DTB) and needs two VPROC
 * rails, which only MT6358/MT6359 provide; the vendor MT6771 kernel source
 * agrees - its SoC dtsi includes mediatek/mt6358.dtsi.
 *
 * The wrong compatible makes mfd/mt6397-core.c pick mt6357_devs -> the
 * "mt6357-regulator" cell -> mt6357-regulator.c, whose register map is a
 * different chip's (LDO_VMCH_CON0 0x1ac4 vs MT6358's 0x1cd8, VMCH_ANA_CON0
 * 0x1c38 vs 0x1e48). Every write therefore lands on an unrelated register:
 * regulator_enable() "succeeds" (regmap write returns 0) while the rail never
 * changes, and regulator_get_voltage_sel_regmap() reads a wrong register, which
 * is the reported "enable works, voltage is always 0 mV" signature.
 *
 * With "mediatek,mt6358" the MFD instead creates "mt6358-regulator" with
 * of_compatible "mediatek,mt6358-regulator", i.e. the vendor mt6358regulator
 * container, and mt6358-regulator.c matches its underscore child names. No
 * node cloning is needed (see wireConsys/wireMsdc1Sd).
 *
 * Escape hatch: A3_PMIC_MT6357=1 keeps the old mt6357 binding plus the
 * mt6357-named clones, so this is revertible at generation time.
 */
function fixPmicModel(root) {
  if (process.env.A3_PMIC_MT6357 === "1")
    return 'kept "mediatek,mt6357" (A3_PMIC_MT6357=1)';
  const p = pmicNode(root);
  if (!p) return "no mt6358-pmic node";
  const before = strProp(p, "compatible");
  setProp(p, "compatible", Buffer.from("mediatek,mt6358\0", "latin1"));

  /*
   * Belt and braces for the switch: with the correct driver the PMIC rails
   * finally register with real constraints, and regulator_late_cleanup()
   * (drivers/regulator/core.c:6518) disables any rail that is on, unused and
   * not regulator-always-on at the end of boot - the failure mode that already
   * bit this port once ("vcn28: disabling"). The kernel has a switch for it.
   */
  let bootargs = "";
  const chosen = findPath(root, ["chosen"]);
  const ba = chosen && strProp(chosen, "bootargs");
  /*
   * Do NOT set regulator_ignore_unused here: this board boots through GRUB and
   * the kernel command line comes from the ESP menu entry, not from
   * chosen.bootargs (/proc/cmdline carries BOOT_IMAGE, root=, console= from
   * GRUB). The flag lives in the GRUB command line in Tools/mkesp.sh.
   */
  if (false) {
  }
  return `"${before}" -> "mediatek,mt6358"${bootargs}`;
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
  /*
   * Point consys at the PMIC so WMT can reach its registers.
   *
   * mtk_wcn_get_regmap() looks up of_parse_phandle(dev->of_node, "pmic", 0) and stores that device's
   * regmap; without the property it prints "get pmic_node fail" and every PMIC register write in this
   * driver silently does nothing. That includes the VCN33 hardware-mode switch the vendor comment
   * describes ("switch WIFI PALDO control from SW mode to HW mode: 0x418[14] -> 1"), which is what lets
   * SPM drive the A-die rail - the difference between the CONN power ack asserting (it does) and the
   * TOP2/A-die ack asserting (it never does on this port).
   */
  const pmicForConsys = findPath(root, ["pwrap@1000d000", "mt6358-pmic"]);
  if (pmicForConsys) {
    const ph = phandleOf(pmicForConsys);
    if (ph !== null) {
      const b = Buffer.alloc(4);
      b.writeUInt32BE(ph, 0);
      setProp(consys, "pmic", b);
      console.log("consys pmic    : phandle 0x" + ph.toString(16));
    }
  }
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

  // [consumer property, vendor node name, mainline node name, mt6358 of_match]
  const want = [
    ["vcn18-supply", "ldo_vcn18", "ldo-vcn18", "ldo_vcn18"],
    ["vcn28-supply", "ldo_vcn28", "ldo-vcn28", "ldo_vcn28"],
    ["vcn33-supply", "ldo_vcn33_wifi", "ldo-vcn33-wifi", "ldo_vcn33"],
  ];

  /*
   * MT6358 model (see fixPmicModel()): nothing has to be cloned or renamed.
   *
   * Once the PMIC node says compatible = "mediatek,mt6358" the MFD creates a
   * "mt6358-regulator" cell whose of_compatible is "mediatek,mt6358-regulator",
   * so mfd_add_devices() hands the driver the node carrying that compatible -
   * the vendor "mt6358regulator" container. mt6358-regulator.c sets no
   * regulators_node at all, so regulator_of_get_init_node() falls back to
   * of_node_get(dev->of_node) and then compares each *child* name against
   * desc->of_match (of_regulator.c:502-518), and its of_match strings are the
   * vendor underscore names: "ldo_vcn18"/"ldo_vcn28"/"ldo_vcn33" etc.
   * (mt6358-regulator.c:526-558, 645-660).
   *
   * So the vendor container and its children are already in the shape the
   * driver wants - keep them in place (their phandles are referenced from
   * consys/sd/ufs) and only add the consumer properties. ldo_vcn33_wifi needs a
   * regulator-compatible override because the driver exposes one VCN33 rail
   * ("ldo_vcn33") covering both enable bits, and of_regulator.c:503 prefers
   * that property over the node name.
   */
  if (pmicIsMt6358(root)) {
    const done = [];
    for (const [prop, lkName, , mtName] of want) {
      const src = lkRegs && lkRegs.children.find((c) => c.name === lkName);
      if (!src) continue;
      if (mtName === "ldo_vcn33")
        setProp(src, "regulator-compatible", Buffer.from(mtName + "\0", "latin1"));
      const h = phandleOf(src);
      if (h === null) continue;
      const b = Buffer.alloc(4);
      b.writeUInt32BE(h, 0);
      setProp(consys, prop, b);
      done.push(prop + "=0x" + h.toString(16));
    }
    return "mt6358: " + (done.length ? done.join(" ") : "no vendor regulator nodes") +
           " (vendor mt6358regulator kept, no clone)";
  }

  /* mt6357 binding (A3_PMIC_MT6357=1): build the container it wants. */
  let regs = findPath(root, ["pwrap@1000d000", "mt6358-pmic", "regulators"]);
  if (!regs) {
    regs = { name: "regulators", props: [], children: [] };
    pmic.children.push(regs);
  }

  const done = [];
  for (const [prop, lkName, mlName, mtName] of want) {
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
      /*
       * Bind the clone to the PMIC regulator driver that actually runs here.
       *
       * regulator_of_get_init_node() compares with a plain strcmp and prefers the
       * "regulator-compatible" property over the node name:
       *
       *   name = of_get_property(child, "regulator-compatible", NULL);
       *   if (!name) name = child->name;
       *   if (!strcmp(desc->of_match, name)) return child;
       *
       * The clones are named for mt6357 (mt6357-regulator.c uses hyphens: ldo-vcn18, ldo-vcn33-wifi),
       * but this board PMIC is mt6358 and mt6358-regulator.c declares its of_match strings with
       * underscores (ldo_vcn18, ldo_vcn28, ldo_vcn33). Neither name matched, so every VCN rail came up
       * as a dummy regulator: regulator_enable() returned 0 and wrote nothing, regulator_is_enabled()
       * read 0, microvolts read 0 - exactly what the device reports:
       *
       *   vcn18      state=disabled uv=1800000
       *   vcn33_wifi state=disabled uv=0
       *   a3: vcn18 on=0   a3: vcn33_wifi on=0
       *
       * and the WLAN block stays identified but never ready (WCIR 0x00100788, WLAN_READY clear).
       */
      /*
       * Only the rail that is a real LDO in this PMIC gets bound here.
       *
       * Measured after binding all three:
       *   a3: vcn33_wifi on=1          <- correctly bound, enable really writes the PMIC
       *   a3: vcn18 not resolved       <- regression: the consumer phandle no longer resolves,
       *                                   and VCN18 is MT6358_REG_FIXED in mainline anyway
       *                                   (fixed rail, no software enable)
       * vcn28 is not declared by mt6358-regulator at all. So only ldo_vcn33 is rebound; the other two
       * keep their fixed-rail behaviour, which is what mainline assumes for them.
       */
      if (mtName === "ldo_vcn33")
        setProp(node, "regulator-compatible", Buffer.from(mtName + "\0", "latin1"));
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

function findExact(node, name) {
  // find()/findPath() match by basename, which is wrong for msdc@11230000 vs
  // msdc@11240000: both strip to "msdc", so the SD wiring kept hitting the eMMC
  // node that sorts first. Match the full node name here.
  return node.children.find((c) => c.name === name);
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
// What the vendor declares is the answer to the voltage question:
//
//   &msdc0 { cap-mmc-highspeed; mmc-ddr-1_8v; mmc-hs200-1_8v; mmc-hs400-1_8v; ...
//            vmmc-supply = <&mt_pmic_vemc_ldo_reg>; }
//
// with no vqmmc-supply at all. HS200 and HS400 are 1.8 V signalling modes, so the
// board must already power eMMC I/O at 1.8 V - that is why the vendor needs no
// switch. mtk-sd matches that: when vqmmc is absent, start_signal_voltage_switch
// finds nothing to drive and returns 0 (mtk-sd.c), so the core is free to move the
// card to HS200 timing without any regulator call.
//
// HS400 is deliberately NOT listed. Run 898 listed it and the machine did not boot: the
// card failed with I/O errors instead of falling back. HS200 works (200 MHz, 1.8 V,
// 90 MB/s measured), so HS400 needs the vendor's pad/sampling settings and a tuning
// path that mainline mtk-sd does not provide for mt6779_compat (hs400_tune = false)
// before it can be listed again. Do not re-add it without those.
const MMC_CAPS_STEP1 = ["cap-mmc-highspeed", "mmc-ddr-1_8v", "mmc-hs200-1_8v",
                          "mmc-hs400-1_8v"];

//
// HS400 tuning needs the MSDC0 top block: PAD_DS_TUNE lives at 0x11f50000 and carries
// the DLY1/DLY2/DLY3 delays. mtk-sd maps it with devm_platform_ioremap_resource(pdev,
// 1) - resource index 1, i.e. the SECOND 'reg' entry of the msdc node. The vendor tree
// keeps that block in a separate msdc0_top@11f50000 node, which the driver never looks
// at, so without this the run reports
//
//   mtk-msdc 11230000.msdc0: Failed to get DLY1 delay!
//   mmc1: mmc_select_hs400 failed, error -5
//
// and the card is lost instead of falling back to HS200.
//
function wireMsdcTopBase(root) {
  if (process.env.NO_MMC_TOP === "1") return "skipped (NO_MMC_TOP=1)";
  const n = findExact(root, "msdc@11230000");
  if (!n) return "no msdc@11230000 node";
  const prop = n.props.find(([name]) => name === "reg");
  if (!prop) return "no reg property";
  if (prop[1].length >= 32) return "already present";
  const extra = Buffer.alloc(16);
  extra.writeUInt32BE(0x0, 0);          // address, high cell
  extra.writeUInt32BE(0x11f50000, 4);   // address, low cell
  extra.writeUInt32BE(0x0, 8);          // size, high cell
  extra.writeUInt32BE(0x1000, 12);      // size, low cell
  setProp(n, "reg", Buffer.concat([prop[1], extra]));
  return "msdc0@11f50000 added as reg[1]";
}


// ---------------------------------------------------------------------------
// microSD (MSDC1) wiring: the controller is already bound by mainline mtk-sd
// (compatible "mediatek,msdc" -> mt6771_compat), but the node still carries the
// vendor shape that mainline cannot consume:
//
//   clocks = <&infracfg_ao 41> <&infracfg_ao 30>   clock-names "msdc1-clock","msdc1-hclock"
//     -> mtk-sd wants "source" + "hclk"; 41/30 are MT6771 gates no driver provides
//   reg = <0 0x11240000 0 0x10000>   -> needs reg[1] = 0x11e10000 (msdc1_top)
//   vmmc/vqmmc -> ldo_vmch/ldo_vmc in the vendor "mt6358regulator" container,
//     but the binding driver is mt6357-regulator ("regulators" + hyphen names)
//   cd-gpios -> mt6771-pinctrl, which has no mainline driver: -EPROBE_DEFER forever
//
// Fix all four here, same style as wireMsdcTopBase / wireConsys.
//   source = 200 MHz (MSDC30_CLKSRC_200MHZ): mtk-sd derives the divider from
//   clk_get_rate(), so marking it 400 MHz would overclock exactly like the old
//   eMMC mistake. hclk = clk26m, matching msdc0.
function maxPhandle(node, m) {
  if (node.props) for (const [n, b] of node.props)
    if ((n === "phandle" || n === "linux,phandle") && b.length >= 4)
      m = Math.max(m, b.readUInt32BE(0));
  for (const c of node.children || []) m = maxPhandle(c, m);
  return m;
}

function wireMsdc1Sd(root) {
  if (process.env.NO_SD_WIRING === "1") return "skipped (NO_SD_WIRING=1)";
  const sd = findExact(root, "msdc@11240000");
  if (!sd) return "no msdc@11240000 node";

  const note = [];

  // 1) reg[1] = msdc1_top@11e10000 (needs_top_base ioremaps reg index 1)
  const reg = sd.props.find(([n]) => n === "reg");
  if (reg && reg[1].length < 32) {
    const extra = Buffer.alloc(16);
    extra.writeUInt32BE(0x0, 0); extra.writeUInt32BE(0x11e10000, 4);
    extra.writeUInt32BE(0x0, 8); extra.writeUInt32BE(0x1000, 12);
    setProp(sd, "reg", Buffer.concat([reg[1], extra]));
    note.push("reg[1]=0x11e10000");
  }

  // 2) 200 MHz fixed source clock + "source"/"hclk" names
  const clkCont = findPath(root, ["clocks"]);
  if (clkCont) {
    let c30 = clkCont.children.find((c) => c.name === "clk_msdc30");
    if (!c30) {
      const ph = maxPhandle(root, 0) + 1;
      const u = (v) => { const b = Buffer.alloc(4); b.writeUInt32BE(v >>> 0, 0); return b; };
      c30 = { name: "clk_msdc30", props: [
        ["compatible", Buffer.from("fixed-clock\0", "latin1")],
        ["#clock-cells", u(0)],
        ["clock-frequency", u(200000000)],
        ["clock-output-names", Buffer.from("msdc30_fixed\0", "latin1")],
        ["phandle", u(ph)],
      ], children: [] };
      clkCont.children.push(c30);
    }
    const c26 = findPath(root, ["clocks", "clk26m"]);
    const ph30 = phandleOf(c30), ph26 = phandleOf(c26);
    if (ph30 !== null && ph26 !== null) {
      const clks = Buffer.alloc(8);
      clks.writeUInt32BE(ph30, 0); clks.writeUInt32BE(ph26, 4);
      setProp(sd, "clocks", clks);
      setProp(sd, "clock-names", Buffer.from("source\0hclk\0", "latin1"));
      note.push("clocks=clk_msdc30(200M)+clk26m");
    }
  }

  // 3) point vmmc/vqmmc at rails the bound regulator driver can actually drive.
  //
  //    With the MT6358 model fixed up (fixPmicModel()) there is nothing to do:
  //    mt6358-regulator.c binds the vendor "mt6358regulator" container and its
  //    of_match entries are the vendor underscore names "ldo_vmch"/"ldo_vmc"
  //    (mt6358-regulator.c:548, 558), so the nodes already referenced by
  //    vmmc-supply/vqmmc-supply (phandles 0x1c/0x1d) resolve as they are.
  //
  //    The clone path below only exists for the old, wrong binding (A3_PMIC_MT6357=1),
  //    where the running driver is mt6357-regulator.c with hyphenated of_match
  //    strings and regulators_node = "regulators" (mt6357-regulator.c:41-42, 374-376).
  const pmic = findPath(root, ["pwrap@1000d000", "mt6358-pmic"]);
  const lkRegs = findPath(root, ["pwrap@1000d000", "mt6358-pmic", "mt6358regulator"]);
  if (pmicIsMt6358(root)) {
    const have = ["ldo_vmch", "ldo_vmc"].filter(
      (n) => lkRegs && lkRegs.children.some((c) => c.name === n));
    note.push(have.length === 2
      ? "vmmc/vqmmc stay on vendor ldo_vmch/ldo_vmc (mt6358, no clone)"
      : "WARNING: vendor ldo_vmch/ldo_vmc missing");
    if (have.length !== 2) note.push("vmmc/vqmmc would be dummy regulators");
  } else if (pmic) {
    let regs = findPath(root, ["pwrap@1000d000", "mt6358-pmic", "regulators"]);
    if (!regs) { regs = { name: "regulators", props: [], children: [] }; pmic.children.push(regs); }
    for (const [lkName, mlName] of [["ldo_vmch", "ldo-vmch"], ["ldo_vmc", "ldo-vmc"]]) {
      let node = regs.children.find((c) => c.name === mlName);
      if (!node) {
        const src = lkRegs && lkRegs.children.find((c) => c.name === lkName);
        if (!src) continue;
        node = {
          name: mlName,
          props: src.props.filter(([n]) => n !== "compatible" && n !== "phandle" && n !== "linux,phandle"),
          children: [],
        };
        const sph = phandleOf(src);
        if (sph !== null) {
          const b = Buffer.alloc(4); b.writeUInt32BE(sph, 0);
          node.props.push(["phandle", b]);
        }
        regs.children.push(node);
        note.push(mlName);
      }
    }
    if (lkRegs)
      lkRegs.children = lkRegs.children.filter((c) => !["ldo_vmch", "ldo_vmc"].includes(c.name));
  }

  // 4) drop cd-gpios/cd_level: no mt6771 pinctrl driver exists, so mmc_gpiod_request_cd
  //    defers forever. Polled card detection is the minimal usable shape.
  sd.props = sd.props.filter(([k]) => k !== "cd-gpios" && k !== "cd_level");
  /*
   * Dropping cd-gpios is not enough on its own: with no card-detect property at
   * all the MMC core never polls, so the host registers as mmc1 and then waits
   * forever - the device showed exactly that (/sys/class/mmc_host/mmc1 exists,
   * no card ever appears). broken-cd tells the core to poll instead, which is
   * the shape we want until the MT6771 pinctrl driver exists and cd-gpios can
   * point at a real GPIO controller.
   */
  setProp(sd, "broken-cd", Buffer.alloc(0));
  note.push("cd-gpios dropped, broken-cd set (polled detect)");

  // 5) The slot is microSD only - the vendor's cust_mt6771_msdc.dtsi says
  //    no-mmc; no-sdio;. Without them mmc_rescan_try_freq() also walks the SDIO
  //    (CMD5) and MMC (CMD1) probe sequences; a pure SD card does not answer
  //    CMD5, which surfaces as "Card stuck being busy! __mmc_poll_for_busy"
  //    between every real SD attempt. They only drop dead probes: the SD path
  //    (CMD8, ACMD41) is unchanged.
  setProp(sd, "no-mmc", Buffer.alloc(0));
  setProp(sd, "no-sdio", Buffer.alloc(0));
  note.push("no-mmc,no-sdio");

  return note.join(" ");
}


// ---------------------------------------------------------------------------
// Restore the text console by keeping the LK framebuffer (simpledrm) as the only
// one that scans out.
//
// The board's display nodes carry mediatek,mt8183-* compatibles, so mainline
// mt8183 display drivers bind them and mediatek-drm completes a component match
// with dsi0. That grabs /dev/fb0 (mediatekdrmfb), pushes the LK framebuffer to
// fb1, and - with no userspace doing a modeset - turns the panel off mid-boot,
// which is the "black screen with backlight" symptom. Gating our scpsys power
// domains did not stop this, because those drivers do not depend on them.
//
// Disabling the DSI encoders breaks the component match, so the DRM device never
// registers and simpledrm keeps the panel lit. Set A3_KEEP_DRM=1 to opt back in
// to the real DRM stack when a KMS client is wanted.
function wireDisableDrm(root) {
  if (process.env.A3_KEEP_DRM === "1") return "kept (A3_KEEP_DRM=1)";
  const off = [];
  const walk = (node) => {
    for (const c of node.children || []) {
      const base = c.name.split("@")[0];
      if (base === "dsi0" || base === "dsi1") {
        setProp(c, "status", Buffer.from("disabled\0", "latin1"));
        off.push(c.name);
      }
      walk(c);
    }
  };
  walk(root);
  return off.length ? off.join(" ") : "no dsi nodes";
}


// ---------------------------------------------------------------------------
// Carry the LK "chosen" ATAGs over into the booted device tree.
//
// LK leaves a full set of atag,* properties in its own DTB - devinfo, mem, boot,
// masp, ptp, videolfb*, mdinfo and so on. The merge used to take only the
// reserved-memory children from that tree, so all of these were dropped and the
// booted kernel had a chosen node with nothing but bootargs.
//
// That is not cosmetic: the vendor codec userspace reads
// /proc/device-tree/chosen/atag,devinfo (the string is in libvcodecdrv.so) to
// identify the platform, and Vdec_Drv_H264_open() returns -1 without touching
// /dev/Vcodec at all when it is absent. Copy every atag,* property across.
//
// ccci,modem_info_v2 rides along because it is the same kind of hand-off and it
// is the *only* thing the modem needs from this node:
//
//   LK loads the md1img image into reserved memory and builds a tag list with
//   the memory layout (MD1 SMEM, phy capture buffer, cache offsets, ...). The
//   48-byte property in /chosen is a struct _ccci_lk_info_v2 - base address of
//   the tag list, its size, tag count, and the load flag/errno per MD
//   (ccci_util_lib_fo.c:75, parsed by lk_info_parsing_v2() at :1149).
//
// Without it ccci_util cannot map the tag list, get_md_smem_cachable_offset()
// and friends return 0, and ccci_mdinit bails out with "detect lk info fail,
// exit". The value is a fixed carve-out address (mblock-15-ccci_tag_mem, see
// the reserved-memory merge below) whose *contents* LK rewrites on every boot,
// which is why copying the pointer statically is correct here.
const CARRY_FROM_CHOSEN = ["ccci,modem_info_v2"];

// ---------------------------------------------------------------------------
// Point the modem node at the one clock it actually needs.
//
// /mdcldma@10014000 comes from the vendor DTS with eight clocks, all with vendor
// clock ids:
//
//   clock-names: scp-sys-md1-main, infra-cldma-bclk, infra-ccif-ap,
//                infra-ccif-md, infra-ccif1-ap, infra-ccif1-md, infra-ccif2-ap,
//                infra-ccif2-md
//   clocks:      <&scpsys 1>, <&infracfg_ao 55>, <&infracfg_ao 46>, ...
//
// Those numbers mean nothing to this kernel. infracfg_ao is bound by clk-mt6765
// with its own index space (wireWifiDmaClock() already has to translate one id),
// and of_clk_hw_onecell_get() returns a NULL hw for the CCIF/CLDMA gates that
// mainline does not model - which the clock core dereferences, so the lookup
// itself panics.
//
// Only the first one matters, and it is ours: "scp-sys-md1-main" is SCP_SYS_MD1,
// the MD1 MTCMOS power gate. The CCCI driver enables it in md_cd_power_on()
// through clk_table[0]; a3-scpsys now implements that gate as clock id 1. So the
// node is given exactly that pair and nothing else, and the driver's lookups for
// the other seven names fail with -ENOENT, which it handles.
//
// Getting this wrong is expensive in a way that is hard to read from the logs:
// with MD1 unpowered every modem register reads 0 and md1_pll_init() waits for a
// non-zero PLL version register in a loop with no timeout, so the FSM thread
// hangs in msleep forever - no oops, no hung task (msleep is S state), no HS1.
function wireModemClock(root) {
  const md = findExact(root, "mdcldma@10014000");
  if (!md) return "no mdcldma@10014000 node";
  const scpsys = findExact(root, "scpsys@10001000");
  if (!scpsys) return "no scpsys@10001000 node";
  const ph = scpsys.props.find(([n]) => n === "phandle");
  if (!ph) return "scpsys has no phandle";

  const buf = Buffer.alloc(8);
  buf.writeUInt32BE(ph[1].readUInt32BE(0), 0);
  buf.writeUInt32BE(1, 4); /* SCP_SYS_MD1, mt6771-clk.h:403 */
  setProp(md, "clocks", buf);
  setProp(md, "clock-names", Buffer.from("scp-sys-md1-main\0", "latin1"));

  return "clocks -> <&scpsys 1> (SCP_SYS_MD1), other 7 dropped";
}

function wireChosenAtags(root, lkRoot) {
  const ours = findPath(root, ["chosen"]);
  const theirs = findPath(lkRoot, ["chosen"]);
  if (!ours || !theirs) return "no chosen node";

  const copied = [];
  for (const [name, val] of theirs.props) {
    if (!name.startsWith("atag,") && !CARRY_FROM_CHOSEN.includes(name)) continue;
    setProp(ours, name, val);
    copied.push(name.startsWith("atag,") ? name.slice(5) : name);
  }
  return copied.length ? copied.join(" ") : "no atag,* properties";
}


function wireMmcTiming(root) {
  // Same guard style as wireConsys: the A/B reference tree must stay byte-exact
  // with what the 6.12 kernel boots.
  if (process.env.NO_MMC_TIMING === "1") return "skipped (NO_MMC_TIMING=1)";
  const n = findExact(root, "msdc@11230000");
  if (!n) return "no msdc@11230000 node";
  const added = [];
  for (const name of MMC_CAPS_STEP1) {
    if (n.props.some(([p]) => p === name)) continue;
    setProp(n, name, Buffer.alloc(0));   // boolean property: length 0
    added.push(name);
  }
  //
  // No hs400-ds-delay here on purpose.
  //
  // The Android kernel device tree for this very board (android/boot.img, dtb at 0xabd3ad)
  // has msdc@11230000 with
  //
  //   cap-mmc-highspeed; mmc-ddr-1_8v; mmc-hs200-1_8v; mmc-hs400-1_8v;
  //   pinctl / pinctl_hs200 / pinctl_hs400 -> msdc0@default (drive-strength 4 on
  //   cmd, dat, clk, rst and ds)
  //   register_setting -> cmd_edge 0, rdata_edge 0, wdata_edge 0
  //
  // and no hs400-ds-delay property at all - so the delay the vendor programs is zero, and
  // the working window is found at runtime by their autok code. Copying a delay from
  // another SoC would be guessing at a value this board does not use.
  //

  return added.length ? added.join(" ") : "already present";
}

// ---------------------------------------------------------------------------
// Wi-Fi DMA clock: the index belongs to the MT6765 clock map, not the MT6779 one.
//
// The bundle tree carries, on wifi@180f0000,
//
//   clocks = <&infracfg_ao 78>;  clock-names = "wifi-dma";
//
// and the kernel answers
//
//   of_clk_hw_onecell_get: invalid index 78
//   [wlan]HifDmaInit:(INIT ERROR) [CCF]Cannot get HIF DMA clock
//
// 78 is CLK_INFRA_CQ_DMA in dt-bindings/clock/mt6779-clk.h, but this board's
// infracfg_ao@10001000 is declared compatible "mediatek,mt6765-infracfg","syscon"
// (see the A3 board-ports patch), so clk-mt6765's provider is the one that binds and
// the index is looked up in its map, where the same gate is CLK_IFR_CQ_DMA = 49
// (dt-bindings/clock/mt6765-clk.h:213).
//
// The vendor agrees on the gate itself: mt6771.dts:1179 carries
//   clocks = <&infracfg_ao INFRACFG_AO_CQ_DMA_CG>;  clock-names = "wifi-dma";
//
// Without this clock the HIF DMA never gets enabled, the firmware never reaches
// CONSYS, and wlanAdapterStart ends in
//   Waiting for Ready bit timeout, Device to Host MailBox 0x80
//   FW Ver DEC[0.0] HEX[0.0]
// ---------------------------------------------------------------------------
// NVRAM path for the WLAN driver: the kernel reads the calibration blob itself
// (kalNvramLoadFromFile in the vendored platform.c) and takes the path from this
// property instead of hardcoding an Android mount point. a3-wifi.service mounts the
// nvdata partition there before loading the modules.
function wireWifiNvram(root) {
  if (process.env.NO_CONSYS_WIRING === "1") return "skipped (NO_CONSYS_WIRING=1)";
  const wifi = findPath(root, ["wifi@180f0000"]);
  if (!wifi) return "no wifi@180f0000 node";
  setProp(wifi, "mediatek,nvram-file", Buffer.from("/lib/firmware/WIFI_NVRAM\0", "latin1"));
  return "/lib/firmware/WIFI_NVRAM";
}

// The WLAN HIF node needs more than clocks to work: the AHB driver takes two interrupts from it
// (irq_of_parse_and_map indices 0 and 1), and the firmware load address comes from hardware-values.
// Cosmo, which runs WiFi on this same SoC, carries exactly this node in its board tree
// (kernel/delta/.../mt6771-cosmo-communicator.dts):
//
//   reg = <0 0x180f0000 0 0x1100>, <0 0x10212180 0 0x006c>,
//         <0 0x10001000 0 0x1000>, <0 0x180e0000 0 0x0070>;
//   interrupts = <GIC_SPI 290 IRQ_TYPE_LEVEL_LOW>, <GIC_SPI 118 IRQ_TYPE_LEVEL_LOW>;
//   hardware-values = <0x00000788>, <0x000a5800>, <0x000a5800>;
//
// Without the interrupts the driver cannot take the HIF or DMA IRQ, so the firmware D2H software
// interrupts (WHISR bits 9..12) are never serviced and nicpmSetDriverOwn() waits forever on WHLPCR
// bit 8 - which is exactly the failure seen on the device.
function wireWifiHif(root) {
  if (process.env.NO_CONSYS_WIRING === "1") return "skipped (NO_CONSYS_WIRING=1)";
  const wifi = findPath(root, ["wifi@180f0000"]);
  if (!wifi) return "no wifi@180f0000 node";

  // interrupts: GIC_SPI = 0, IRQ_TYPE_LEVEL_LOW = 8, three cells per entry.
  //
  // interrupt-parent is NOT invented here. Pointing it at whichever arm,gic-v3 node comes first made
  // the kernel map the line through a domain that cannot serve it, and request_irq answered -EINVAL
  // (IRQ_NOREQUEST) even though irq_of_parse_and_map returned a number. The consys node next door has
  // working interrupts, so its parent is copied when it has one; otherwise the property is left out and
  // the line inherits from the root, which is what consys relies on too.
  const ints = Buffer.alloc(24);
  ints.writeUInt32BE(0, 0); ints.writeUInt32BE(290, 4); ints.writeUInt32BE(8, 8);
  ints.writeUInt32BE(0, 12); ints.writeUInt32BE(118, 16); ints.writeUInt32BE(8, 20);
  setProp(wifi, "interrupts", ints);

  let note = "interrupts 290/118";
  wifi.props = wifi.props.filter(([k]) => k !== "interrupt-parent");
  const consys = findPath(root, ["consys@18070000"]);
  const consysPar = consys && consys.props.find(([k]) => k === "interrupt-parent");
  if (consysPar) {
    setProp(wifi, "interrupt-parent", Buffer.from(consysPar[1]));
    note += ", parent copied from consys";
  } else {
    note += ", parent inherited from root";
  }

  // hardware-values: HW code, FW load address, FW start address
  const hw = Buffer.alloc(12);
  hw.writeUInt32BE(0x00000788, 0);
  hw.writeUInt32BE(0x000a5800, 4);
  hw.writeUInt32BE(0x000a5800, 8);
  setProp(wifi, "hardware-values", hw);

  // reg: keep the vendor ranges if the base tree already has them, otherwise install cosmo phy set
  const reg = wifi.props.find(([k]) => k === "reg");
  const want = 4 * 4 * 4; // 4 ranges x 4 cells x 4 bytes
  if (!reg || reg[1].length < want) {
    const r = Buffer.alloc(want);
    const rows = [[0, 0x180f0000, 0, 0x1100], [0, 0x10212180, 0, 0x006c],
                  [0, 0x10001000, 0, 0x1000], [0, 0x180e0000, 0, 0x0070]];
    rows.forEach((row, i) => row.forEach((v, j) => r.writeUInt32BE(v, (i * 4 + j) * 4)));
    setProp(wifi, "reg", r);
    note += ", reg 4 ranges";
  }
  return note;
}

function wireWifiDmaClock(root) {
  if (process.env.NO_CONSYS_WIRING === "1") return "skipped (NO_CONSYS_WIRING=1)";

  const wifi = findPath(root, ["wifi@180f0000"]);
  if (!wifi) return "no wifi@180f0000 node";
  const infracfg = findPath(root, ["infracfg_ao@10001000"]);
  if (!infracfg) return "no infracfg_ao@10001000 node";

  const ph = infracfg.props.find(([n]) => n === "phandle");
  if (!ph) return "infracfg_ao has no phandle";

  const clk = wifi.props.find(([n]) => n === "clocks");
  const old = clk ? clk[1].readUInt32BE(4) : -1;

  const buf = Buffer.alloc(8);
  buf.writeUInt32BE(ph[1].readUInt32BE(0), 0);
  buf.writeUInt32BE(49, 4); /* CLK_IFR_CQ_DMA */
  setProp(wifi, "clocks", buf);
  setProp(wifi, "clock-names", Buffer.from("wifi-dma\0", "latin1"));

  return "wifi-dma index " + old + " -> 49 (CLK_IFR_CQ_DMA, mt6765 map)";
}

/*
 * Give the scpsys node power-domain cells and point the video devices at them.
 *
 * The vendored codec driver powers VDEC with dev_pm_domain_attach() plus
 * pm_runtime_get_sync() on its own device, so the device tree has to name a
 * domain: a3-scpsys registers DIS/VDE/VEN as domains 0/1/2 when the node has
 * #power-domain-cells. Without these properties the driver falls back to
 * nothing and the block never leaves reset.
 */
function wireScpsysPowerDomains(root) {
  /*
   * Off unless A3_WIRE_VCODEC_PD=1.
   *
   * Writing power-domains onto vdec_gcon makes the platform bus attach our VDE
   * domain before the codec driver probes (platform_probe calls
   * dev_pm_domain_attach with PD_FLAG_ATTACH_POWER_ON). VDE is a child of DIS, so
   * genpd then powers DIS up through a3_mtcmos_dis() - and DIS contains mmsys, the
   * display block. With the panel showing a lit but black screen and the boot log
   * reporting "a3-scpsys-dis on -> 0", that is the most likely culprit: our vendor
   * MTCMOS sequence touches the display's power domain at boot.
   *
   * Keeping the provider registered is harmless - it only acts when a consumer
   * attaches - so the default tree carries no consumers at all.
   */
  if (!process.env.A3_WIRE_VCODEC_PD) {
    console.log("   scpsys power-domain wiring: skipped (set A3_WIRE_VCODEC_PD=1 to enable)");
    return;
  }

  const sys = find(root, "scpsys");
  if (!sys) {
    console.log("   scpsys node not found, power domains not wired");
    return;
  }

  const cells = Buffer.alloc(4);
  cells.writeUInt32BE(1, 0);
  setProp(sys, "#power-domain-cells", cells);
  const ph = phandleOf(sys);
  if (!ph) {
    console.log("   scpsys has no phandle, power domains not wired");
    return;
  }

  /* 0 = DIS, 1 = VDE, 2 = VEN, matching a3-scpsys */
  const vdec = find(root, "vdec_gcon");
  if (vdec) {
    const b = Buffer.alloc(8);
    b.writeUInt32BE(ph, 0);
    b.writeUInt32BE(1, 4);
    setProp(vdec, "power-domains", b);
    console.log("   vdec_gcon -> power-domain 1 (VDE)");
  }

  const venc = find(root, "venc_gcon");
  if (venc) {
    const b = Buffer.alloc(8);
    b.writeUInt32BE(ph, 0);
    b.writeUInt32BE(2, 4);
    setProp(venc, "power-domains", b);
    console.log("   venc_gcon -> power-domain 2 (VEN)");
  }
}

/*
 * Give the codec nodes their interrupts.
 *
 * The vendored driver parses its IRQ from its own device node with
 * irq_of_parse_and_map(node, 0), then request_irq()s it and enable_irq()s it while
 * the hardware is locked. The vendor blob's vdec_gcon node carries the clock names
 * but no interrupts property, so VDEC_IRQ_ID comes back 0 and the decoder can never
 * raise an interrupt - which matches the T1100 project's finding on the same SoC
 * (IRQ registered, count zero). GIC SPI 250 for VDEC and 247 for VENC, level-low,
 * are the numbers from their stock device tree.
 */
function wireVdecInterrupts(root) {
  /*
   * Off unless A3_WIRE_VCODEC_IRQ=1. The driver requests this IRQ in probe and
   * masks it immediately afterwards, but a level-low line that is already asserted
   * can still run the vendor ISR in that window, and that ISR reads decoder
   * registers - which stalls the bus when the block has no clock. Enable it only
   * together with the power-domain wiring, when the block is known to be up.
   */
  if (!process.env.A3_WIRE_VCODEC_IRQ) {
    console.log("   vdec/venc interrupt wiring: skipped (set A3_WIRE_VCODEC_IRQ=1 to enable)");
    return;
  }

  const spec = [
    { name: "vdec_gcon", irq: 250 },
    { name: "venc_gcon", irq: 247 },
  ];

  for (const s of spec) {
    const node = find(root, s.name);
    if (!node) {
      console.log("   " + s.name + " not found, interrupt not set");
      continue;
    }
    if (s.name === "venc_gcon") {
      /* the board does not use the encoder yet; leave it alone if already set */
      if (node.props.some(([n]) => n === "interrupts")) {
        console.log("   venc_gcon already has interrupts");
        continue;
      }
    }
    const b = Buffer.alloc(12);
    b.writeUInt32BE(0, 0);        /* GIC_SPI */
    b.writeUInt32BE(s.irq, 4);    /* SPI number */
    b.writeUInt32BE(8, 8);        /* IRQ_TYPE_LEVEL_LOW */
    setProp(node, "interrupts", b);
    console.log("   " + s.name + " -> SPI " + s.irq);
  }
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

  const wifinvram = wireWifiNvram(ours.root);
  const wifidma = wireWifiDmaClock(ours.root);
  const wifihif = wireWifiHif(ours.root);
  /* must run before the regulator wiring: it picks which driver binds the PMIC */
  const pmicmodel = fixPmicModel(ours.root);
  const wired = wireConsys(ours.root);
  const mmc = wireMmcTiming(ours.root);
  const mmctop = wireMsdcTopBase(ours.root);
  const sd = wireMsdc1Sd(ours.root);
  const drm = wireDisableDrm(ours.root);
  const atags = wireChosenAtags(ours.root, lk.root);
  /* must be in place before the driver probes, see the comment on the function */
  const mdclocks = wireModemClock(ours.root);
  /* these must run before serialisation, or the properties never reach the DTB */
  wireScpsysPowerDomains(ours.root);
  wireVdecInterrupts(ours.root);

  fs.writeFileSync(outP, serialize(ours));
  const total = oursRM.children.length;
  console.log(`merged ${added} region(s), skipped ${skipped} duplicate(s); reserved-memory now has ${total} children`);
  console.log(`wifi nvram    : ${wifinvram}`);
  console.log(`wifi dma clk : ${wifidma}`);
  console.log(`modem clock  : ${mdclocks}`);
  console.log(`wifi hif      : ${wifihif}`);
  console.log(`pmic model    : ${pmicmodel}`);
  console.log(`consys wiring: ${wired}`);
  console.log(`emmc timing   : ${mmc}`);
  console.log(`emmc top base : ${mmctop}`);
  console.log(`sd msdc1      : ${sd}`);
  console.log(`drm disabled  : ${drm}`);
  console.log(`chosen atags  : ${atags}`);
  return 0;
}

process.exit(main());
