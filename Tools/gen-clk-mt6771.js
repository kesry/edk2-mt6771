#!/usr/bin/env node
/*
 * Turn the vendor clk-mt6771.c tables into mainline-style initialisers.
 *
 * The vendor file (kernel/6.18/vpu/vendor/clk/clk-mt6771.c) uses macros from
 * its own clk-mtk-v1.h, and the argument orders do not match mainline's
 * clk-mtk.h - PLL() in particular puts pcwbits/pcw_reg in different positions,
 * which is how a hand-copied table ends up programming the wrong registers
 * silently. This script reads the vendor entries and prints C initialisers with
 * named fields, so the port is mechanical and reviewable instead of retyped.
 *
 * Usage:
 *   node Tools/gen-clk-mt6771.js mux     > /tmp/mt6771-mux.inc
 *   node Tools/gen-clk-mt6771.js factor  > /tmp/mt6771-factor.inc
 *   node Tools/gen-clk-mt6771.js pll     > /tmp/mt6771-pll.inc
 */
"use strict";
const fs = require("fs");
const path = require("path");

const SRC = path.join(__dirname, "..", "kernel/6.18/vpu/vendor/clk/clk-mt6771.c");
const src = fs.readFileSync(SRC, "utf8");

/* Join continuation lines so one entry is one string. */
function entries(macro) {
  const out = [];
  const lines = src.split("\n");
  for (let i = 0; i < lines.length; i++) {
    if (!lines[i].includes(macro + "(")) continue;
    let text = lines[i];
    let j = i;
    while (text.split("(").length !== text.split(")").length && j + 1 < lines.length) {
      j++;
      text += " " + lines[j].trim();
    }
    out.push({ line: i + 1, text: text.trim() });
  }
  return out;
}

/* Split the argument list of MACRO(a, b, c) respecting nested parens. */
function args(text) {
  text = text.replace(/\\/g, " ");
  const start = text.indexOf("(") + 1;
  let depth = 1, cur = "", out = [];
  for (let i = start; i < text.length; i++) {
    const c = text[i];
    if (c === "(") depth++;
    if (c === ")") { depth--; if (!depth) break; }
    if (c === "," && depth === 1) { out.push(cur.trim()); cur = ""; continue; }
    cur += c;
  }
  if (cur.trim()) out.push(cur.trim());
  return out;
}

const mode = process.argv[2];

if (mode === "mux") {
  console.log("/* generated from vendor clk-mt6771.c - MUX_CLR_SET_UPD entries */");
  for (const e of entries("MUX_CLR_SET_UPD")) {
    const a = args(e.text);
    /* id, name, parents[], reg, set, clr, shift, width, upd_shift, upd_reg, upd_bit */
    if (a.length < 11) continue;
    console.log(`\t{ /* vendor:${e.line} */`);
    console.log(`\t\t.id = ${a[0]}, .name = ${a[1]}, .parents = ${a[2]},`);
    console.log(`\t\t.reg = ${a[3]}, .set_ofs = ${a[4]}, .clr_ofs = ${a[5]},`);
    console.log(`\t\t.shift = ${a[6]}, .width = ${a[7]},`);
    console.log(`\t\t.upd_shift = ${a[8]}, .upd_ofs = ${a[9]}, .upd_bit = ${a[10]},`);
    console.log(`\t\t.ops = &mtk_mux_clr_set_upd_ops },`);
  }
}

if (mode === "factor") {
  console.log("/* generated from vendor clk-mt6771.c - FACTOR entries */");
  for (const e of entries("FACTOR")) {
    const a = args(e.text);
    if (a.length < 5) continue;
    console.log(`\t{ /* vendor:${e.line} */ .id = ${a[0]}, .name = ${a[1]},`);
    console.log(`\t  .parent_name = ${a[2]}, .mult = ${a[3]}, .div = ${a[4]} },`);
  }
}

if (mode === "pll") {
  console.log("/* generated from vendor clk-mt6771.c - PLL entries (designated, never positional) */");
  for (const e of entries("PLL")) {
    const a = args(e.text);
    /* id, name, con0, pwr_con0, en_mask, flags, rst_bar_mask, pcwbits, pcw_reg, pcw_shift,
     * tuner_reg, tuner_en_reg, tuner_en_bit */
    if (a.length < 13 || a[0].startsWith("_")) continue;
    console.log(`\t{ /* vendor:${e.line} */`);
    console.log(`\t\t.id = ${a[0]}, .name = ${a[1]},`);
    console.log(`\t\t.reg = ${a[2]}, .pwr_reg = ${a[3]}, .en_mask = ${a[4]},`);
    console.log(`\t\t.flags = ${a[5]}, .rst_bar_mask = ${a[6]},`);
    console.log(`\t\t.pcwbits = ${a[7]}, .pcw_reg = ${a[8]}, .pd_reg = ${a[8]},`);
    console.log(`\t\t.pcw_shift = 0, .pd_shift = ${a[9]},`);
    console.log(`\t\t.tuner_reg = ${a[10]}, .tuner_en_reg = ${a[11]}, .tuner_en_bit = ${a[12]} },`);
  }
}

if (!mode) {
  console.error("usage: gen-clk-mt6771.js mux|factor|pll");
  process.exit(1);
}
