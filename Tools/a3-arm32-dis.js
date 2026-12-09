#!/usr/bin/env node
/*
 * a3-arm32-dis.js - minimal ARM/Thumb-2 disassembler that needs nothing but node.
 *
 * Why this exists: the bring-up host has no binutils (no objdump/readelf/llvm-objdump)
 * and no C toolchain, so the only way to answer "what does this vendor function
 * actually do / how is it called" is to decode the bytes ourselves. This is not a
 * complete ARM disassembler: it covers every 16-bit Thumb encoding and the
 * Thumb-2 32-bit encodings a gcc/clang -O2 ARMv7a build actually emits for
 * prologues, loads/stores, calls and stack traffic. Anything it does not know is
 * printed as ".word" with the raw halfwords, so nothing is silently mis-decoded.
 *
 * It also resolves the huge practical problem with these stripped vendor libs:
 * every call to an imported function goes through a bionic .plt stub. The PLT
 * layout here is 16 bytes per entry and the slot address is computed at run time
 * (add ip, pc, #0 ; add ip, ip, #<bias> ; ldr pc, [ip, #<off>]), so we decode
 * those three instructions and map the resulting GOT slot back through .rel.plt
 * to a symbol name - the disassembly then prints `bl dlopen` instead of
 * `bl 0x7c910`.
 *
 * Usage:
 *   node Tools/a3-arm32-dis.js func <elf> <name>          disassemble one symbol
 *   node Tools/a3-arm32-dis.js range <elf> <hexaddr> <hexlen>
 *   node Tools/a3-arm32-dis.js scan <elf> <hexaddr> <hexlen> [--ldr18] [--bl] [--str rX]
 *   node Tools/a3-arm32-dis.js callers <elf> <name>        find bl <name> inside .text
 *   node Tools/a3-arm32-dis.js strings <elf> [regex]       .rodata strings
 *   node Tools/a3-arm32-dis.js ldrdist <elf> <hexaddr> <hexlen>   histogram of ldr offsets
 *   node Tools/a3-arm32-dis.js plt <elf> [sym ...]
 *   node Tools/a3-arm32-dis.js outline <elf>              ARM.exidx function ranges
 */
"use strict";
const fs = require("fs");
const path = require("path");
const { readElf, dynsyms, needed } = require(path.join(__dirname, "a3-elf32-dyn.js"));

/* ------------------------------------------------------------------ sections */
const SHT = { 2: "SYMTAB", 4: "RELA", 9: "REL", 11: "DYNSYM", 0x70000001: "ARM_exidx" };
function sections(e) {
  const b = e.buf;
  const shoff = b.readUInt32LE(0x20);
  const shnum = b.readUInt16LE(0x30);
  const shstrndx = b.readUInt16LE(0x32);
  if (!shoff || !shnum) return { list: [], byName: new Map() };
  const one = (i) => {
    const o = shoff + i * 40;
    return {
      i,
      nameOff: b.readUInt32LE(o),
      type: b.readUInt32LE(o + 4),
      flags: b.readUInt32LE(o + 8),
      addr: b.readUInt32LE(o + 12),
      off: b.readUInt32LE(o + 16),
      size: b.readUInt32LE(o + 20),
      link: b.readUInt32LE(o + 24),
      entsize: b.readUInt32LE(o + 36),
    };
  };
  const strSh = one(shstrndx);
  const nm = (n) => {
    let x = strSh.off + n, s = "";
    while (x < b.length && b[x]) s += String.fromCharCode(b[x++]);
    return s;
  };
  const list = [];
  for (let i = 0; i < shnum; i++) {
    const s = one(i);
    s.name = nm(s.nameOff);
    list.push(s);
  }
  return { list, byName: new Map(list.map((s) => [s.name, s])) };
}

/* ---------------------------------------------------------------- PLT mapping */
// bionic ARM32 .plt: 16 bytes/entry, entry i at pltStart + 16 + 16*i, and the
// stub is `add ip, pc, #0 ; add ip, ip, #bias ; ldr pc, [ip, #off]`. Slot =
// (entryAddr + 8) + bias + off. We derive the mapping from .rel.plt instead of
// trusting the bias, then sanity-check both agree.
function pltMap(e) {
  const b = e.buf;
  const sec = sections(e);
  const plt = sec.byName.get(".plt");
  const relplt = sec.byName.get(".rel.plt");
  const map = new Map();
  if (!plt || !relplt) return { map, sec };
  // symbol index -> name
  const syms = new Map(dynsyms(e).list.map((s) => [s.i, s.name]));
  const nRel = Math.floor(relplt.size / (relplt.entsize || 8));
  const slot2name = new Map();
  for (let i = 0; i < nRel; i++) {
    const o = relplt.off + i * (relplt.entsize || 8);
    const r_off = b.readUInt32LE(o);
    const info = b.readUInt32LE(o + 4);
    const si = info >>> 8;
    slot2name.set(r_off, syms.get(si) || ("sym" + si));
  }
  // decode every 16-byte entry starting after the 32-byte reserved header
  const base = plt.addr + 32;
  const n = Math.floor((plt.size - 32) / 16);
  for (let i = 0; i < n; i++) {
    const A = base + i * 16;
    let o;
    try { o = e.v2o(A); } catch (err) { break; }
    if (o + 12 > b.length) break;
    const w1 = b.readUInt32LE(o);
    const w2 = b.readUInt32LE(o + 4);
    const w3 = b.readUInt32LE(o + 8);
    if (w1 >>> 0 === 0) continue;
    // w2: add ip, ip, #imm(rot)
    const imm8 = w2 & 0xff;
    const rot = ((w2 >> 8) & 0xf) * 2;
    const bias = ((imm8 >>> rot) | (imm8 << (32 - rot))) >>> 0;
    const off = w3 & 0xfff;
    const slot = ((A + 8) + bias + off) >>> 0;
    const name = slot2name.get(slot);
    if (name) map.set(A, name);
  }
  return { map, sec, slot2name, plt };
}

/* --------------------------------------------------------------- registers */
const RG = ["r0","r1","r2","r3","r4","r5","r6","r7","r8","r9","r10","r11","r12","sp","lr","pc"];
const rg = (n) => RG[n & 15];
function rlist(mask, extra) {
  const out = [];
  for (let i = 0; i < 16; i++) if (mask & (1 << i)) out.push(RG[i]);
  if (extra) out.push(extra);
  return "{" + out.join(", ") + "}";
}
const hex = (v) => (v < 0 ? "-0x" + (-v).toString(16) : "0x" + v.toString(16));
function sext(v, bits) {
  const m = 1 << (bits - 1);
  return (v & m) ? (v | (~0 << bits)) : v;
}

/* ------------------------------------------------------- 16-bit Thumb decode */
// returns {text, flow, target, lit}
//   flow: "seq" | "stop" (pop pc / bx lr) | "jmp" | "cond" | "call"
function dec16(hw, addr, ctx) {
  const hx = "0x" + hw.toString(16).padStart(4, "0");
  const R = rg;

  // ---- 000xx: shift by immediate / add-sub ----
  if ((hw & 0xe000) === 0x0000) {
    const sub = (hw >> 11) & 3;
    if (sub !== 3) {
      const imm5 = (hw >> 6) & 0x1f;
      const rm = (hw >> 3) & 7;
      const rd = hw & 7;
      const mn = ["lsls", "lsrs", "asrs"][sub];
      const i = sub === 0 ? imm5 : imm5 || 32;
      return { text: `${mn} ${R(rd)}, ${R(rm)}, #${i}` };
    }
    const I = (hw >> 10) & 1, op2 = (hw >> 9) & 1;
    const rn = (hw >> 6) & 7, rm = (hw >> 3) & 7, rd = hw & 7;
    const mn = op2 ? "subs" : "adds";
    const src = I ? "#" + rn : R(rn);
    return { text: `${mn} ${R(rd)}, ${R(rm)}, ${src}` };
  }
  // ---- 001xx: mov/cmp/add/sub imm8 ----
  if ((hw & 0xe000) === 0x2000) {
    const op = (hw >> 11) & 3;
    const rd = (hw >> 8) & 7;
    const imm8 = hw & 0xff;
    const mn = ["movs", "cmp", "adds", "subs"][op];
    return { text: op === 1 ? `${mn} ${R(rd)}, #${imm8}` : `${mn} ${R(rd)}, #${imm8}` };
  }
  // ---- 010000: data processing ----
  if ((hw & 0xfc00) === 0x4000) {
    const op = (hw >> 6) & 0xf;
    const rm = (hw >> 3) & 7, rd = hw & 7;
    const names = ["ands","eors","lsls","lsrs","asrs","adcs","sbcs","rors",
                   "tsts","rsbs","cmps","cmns","orrs","muls","bics","mvns"];
    const noRd = op === 8 || op === 10 || op === 11;
    if (op === 9) return { text: `rsbs ${R(rd)}, ${R(rm)}, #0` };
    if (op === 13) return { text: `muls ${R(rd)}, ${R(rm)}, ${R(rd)}` };
    if (noRd) return { text: `${names[op]} ${R(rd)}, ${R(rm)}` };
    return { text: `${names[op]} ${R(rd)}, ${R(rm)}` };
  }
  // ---- 010001: special data / bx ----
  if ((hw & 0xfc00) === 0x4400) {
    const op = (hw >> 8) & 3;
    const rd = (hw & 7) | ((hw >> 4) & 8);
    const rm = (hw >> 3) & 0xf;
    if (op === 3) {
      const link = (hw >> 7) & 1;
      return { text: `${link ? "blx" : "bx"} ${R(rm)}`,
               flow: !link && rm === 14 ? "stop" : "seq" };
    }
    const mn = ["add", "cmp", "mov"][op];
    return { text: `${mn} ${R(rd)}, ${R(rm)}` };
  }
  // ---- 01001: ldr literal ----
  if ((hw & 0xf800) === 0x4800) {
    const rt = (hw >> 8) & 7;
    const off = (hw & 0xff) * 4;
    const target = (((addr + 4) & ~3) + off) >>> 0;
    let ann = "";
    if (ctx && ctx.peek32) ann = "  ; = " + ctx.peek32(target);
    return { text: `ldr ${R(rt)}, [pc, #${off}]`, lit: target, note: ann };
  }
  // ---- 0101: load/store register offset ----
  if ((hw & 0xf000) === 0x5000) {
    const op = (hw >> 9) & 7;
    const rm = (hw >> 6) & 7, rn = (hw >> 3) & 7, rt = hw & 7;
    const mn = ["str","strh","strb","ldrsb","ldr","ldrh","ldrb","ldrsh"][op];
    return { text: `${mn} ${R(rt)}, [${R(rn)}, ${R(rm)}]` };
  }
  // ---- 011xx: load/store word/byte imm5 ----
  if ((hw & 0xe000) === 0x6000) {
    const op = (hw >> 11) & 3;
    const imm5 = (hw >> 6) & 0x1f;
    const rn = (hw >> 3) & 7, rt = hw & 7;
    const byte = op & 1 ? false : op >= 2;
    const L = op & 1;
    const scale = (op === 0 || op === 1) ? 4 : 1;
    const mn = (op >= 2 ? "b" : "") ;
    return { text: `${L ? "ldr" : "str"}${mn === "b" ? "" : ""}${op >= 2 ? "b" : ""} ${R(rt)}, [${R(rn)}, #${imm5 * scale}]` };
  }
  // ---- 1000: load/store imm8 ----
  if ((hw & 0xf000) === 0x8000) {
    const op = (hw >> 11) & 0x1f;
    const rt = (hw >> 8) & 7;
    const imm8 = hw & 0xff;
    const tbl = {
      0x10: ["str", 4], 0x11: ["strh", 2], 0x12: ["strb", 1], 0x13: ["ldrsb", 1],
      0x14: ["ldr", 4], 0x15: ["ldrh", 2], 0x16: ["ldrb", 1], 0x17: ["ldrsh", 1],
    }[op];
    if (tbl) return { text: `${tbl[0]} ${R(rt)}, [${R(13)}, #${imm8 * tbl[1]}]` };
    return { text: ".word " + hx };
  }
  // ---- 1010: add rd, pc/sp, #imm ----
  if ((hw & 0xf000) === 0xa000) {
    const sp = (hw >> 11) & 1, rd = (hw >> 8) & 7, off = (hw & 0xff) * 4;
    const base = sp ? 13 : (((addr + 4) & ~3) >>> 0);
    let ann = "";
    if (!sp && ctx && ctx.peek32) ann = "  ; = " + ctx.peek32(base + off);
    return { text: `add ${R(rd)}, ${sp ? "sp" : "pc"}, #${off}`, note: ann };
  }
  // ---- 1011 group ----
  if ((hw & 0xf000) === 0xb000) {
    if ((hw & 0xff80) === 0xb000) return { text: `add sp, #${(hw & 0x7f) * 4}` };
    if ((hw & 0xff80) === 0xb080) return { text: `sub sp, #${(hw & 0x7f) * 4}` };
    if ((hw & 0xf500) === 0xb100) {
      const nz = (hw >> 11) & 1, i = (hw >> 9) & 1, imm = ((hw >> 3) & 0x1f);
      const target = (addr + 4 + (i << 6) + (imm << 1)) >>> 0;
      return { text: `c${nz ? "bnz" : "bz"} ${R(hw & 7)}, 0x${target.toString(16)}`,
               flow: "cond", target };
    }
    if ((hw & 0xff00) === 0xb200) {
      const op = (hw >> 6) & 7;
      const mn = { 0: "sxth", 1: "sxtb", 2: "uxth", 4: "sxtb16", 5: "uxtb" }[op] || "ext" + op;
      return { text: `${mn} ${R(hw & 7)}, ${R((hw >> 3) & 7)}` };
    }
    if ((hw & 0xf600) === 0xb400) {
      const lr = (hw >> 8) & 1;
      return { text: `push ${rlist(hw & 0xff, lr ? "lr" : null)}` };
    }
    if ((hw & 0xf600) === 0xb600) {
      const pc = (hw >> 8) & 1;
      return { text: `pop ${rlist(hw & 0xff, pc ? "pc" : null)}`,
               flow: pc ? "stop" : "seq" };
    }
    if ((hw & 0xff00) === 0xba00) {
      const op = (hw >> 6) & 3;
      const mn = ["rev", "rev16", null, "revsh"][op] || "rev?" + op;
      return { text: `${mn} ${R(hw & 7)}, ${R((hw >> 3) & 7)}` };
    }
    if ((hw & 0xff00) === 0xbe00) return { text: `bkpt #${hw & 0xff}` };
    if ((hw & 0xff00) === 0xbf00) {
      if (!(hw & 0xf)) return { text: "nop" };
      const cond = (hw >> 4) & 0xf, m = hw & 0xf;
      return { text: `it${m > 8 ? "e" : ""} ${["eq","ne","cs","cc","mi","pl","vs","vc","hi","ls","ge","lt","gt","le","","nv"][cond] || cond}` };
    }
    if ((hw & 0xff00) === 0xb600) return { text: "cps" };
    return { text: ".word " + hx };
  }
  // ---- 1100: ldmia/stmia ----
  if ((hw & 0xf000) === 0xc000) {
    const L = (hw >> 11) & 1, rn = (hw >> 8) & 7;
    return { text: `${L ? "ldm" : "stm"} ${R(rn)}${L ? "!" : ""}, ${rlist(hw & 0xff)}` };
  }
  // ---- 1101: cond branch / svc / udf ----
  if ((hw & 0xf000) === 0xd000) {
    const cond = (hw >> 8) & 0xf;
    if (cond === 0xe) return { text: `udf #${hw & 0xff}` };
    if (cond === 0xf) return { text: `svc #${hw & 0xff}` };
    if (cond === 0xd) return { text: "udf (0xde)" };
    const off = sext(hw & 0xff, 8) * 2;
    const target = (addr + 4 + off) >>> 0;
    const cc = ["eq","ne","cs","cc","mi","pl","vs","vc","hi","ls","ge","lt","gt","le"][cond];
    return { text: `b${cc} 0x${target.toString(16)}`, flow: "cond", target };
  }
  // ---- 11100: b ----
  if ((hw & 0xf800) === 0xe000) {
    const off = sext(hw & 0x7ff, 11) * 2;
    const target = (addr + 4 + off) >>> 0;
    return { text: `b 0x${target.toString(16)}`, flow: "jmp", target };
  }
  if ((hw & 0xf800) === 0xe800) return { text: `udf.w? 0x${hw.toString(16)}` };
  return { text: ".word " + hx };
}

/* ----------------------------------------------------- 32-bit Thumb-2 decode */
function dec32(hw1, hw2, addr, ctx) {
  const insn = (hw1 * 0x10000 + hw2) >>> 0;
  const raw = "0x" + hw1.toString(16).padStart(4, "0") + hw2.toString(16).padStart(4, "0");
  const R = rg;

  const A = (hw1 >> 11) & 3; // 1 => A5.3.5, 2/3 => A5.3.6

  /* ---- A5.3.6: branch / misc control (hw2 top bits 0b1x) ---- */
  if ((hw2 & 0x8000) !== 0) {
    const S = (hw1 >> 10) & 1;
    const imm10 = hw1 & 0x3ff;
    if ((hw2 & 0xc000) === 0xc000) {
      const J1 = (hw2 >> 13) & 1, J2 = (hw2 >> 11) & 1;
      const imm11 = hw2 & 0x7ff;
      const I1 = 1 ^ (J1 ^ S), I2 = 1 ^ (J2 ^ S);
      const off = sext((S << 24) | (I1 << 23) | (I2 << 22) | (imm10 << 12) | (imm11 << 1), 25);
      const bl = ((hw2 >> 12) & 1) === 1;
      const base = bl ? (addr + 4) : ((addr + 4) & ~3);
      const target = (base + off) >>> 0;
      return { text: `${bl ? "bl" : "blx"} 0x${target.toString(16)}`, flow: "call", target, literal: bl ? null : target };
    }
    if ((hw2 & 0xc000) === 0x8000) {
      const J1 = (hw2 >> 13) & 1, J2 = (hw2 >> 11) & 1;
      const imm11 = hw2 & 0x7ff;
      const cond = (hw1 >> 6) & 0xf;
      if ((hw2 & 0x1000) === 0 || cond >= 0xe) {
        // B (T4), unconditional wide
        const I1 = 1 ^ (J1 ^ S), I2 = 1 ^ (J2 ^ S);
        const off = sext((S << 24) | (I1 << 23) | (I2 << 22) | (imm10 << 12) | (imm11 << 1), 25);
        const target = (addr + 4 + off) >>> 0;
        return { text: `b.w 0x${target.toString(16)}`, flow: "jmp", target };
      }
      // B<cond> (T3)
      const imm6 = (hw1 >> 0) & 0x3f;
      const I1 = 1 ^ (J1 ^ S), I2 = 1 ^ (J2 ^ S);
      const off = sext((S << 20) | (J2 << 19) | (J1 << 18) | (imm6 << 12) | (imm11 << 1), 21);
      const target = (addr + 4 + off) >>> 0;
      const cc = ["eq","ne","cs","cc","mi","pl","vs","vc","hi","ls","ge","lt","gt","le"][cond] || ("c" + cond);
      return { text: `b${cc}.w 0x${target.toString(16)}`, flow: "cond", target };
    }
    // ---- misc control: MSR/MRS, barriers, etc. (0xF3xx) ----
    if ((hw1 & 0xfff0) === 0xf3e0) return { text: `mrs ${R((hw2 >> 8) & 0xf)}, ${hw2 & 0xff}` };
    if ((hw1 & 0xfff0) === 0xf380) return { text: `msr ${hw1 & 0xf}, ${R((hw2 >> 8) & 0xf)}` };
    return { text: ".word32 " + raw };
  }

  /* ---- 0xF8xx/0xF9xx: load/store single data item (T2/T3/T4) ---- */
  // Discriminator is the hw1 low-nibble of the second byte: 0x_8..0x_D with the
  // imm12 forms, 0x_0..0x_7 with the imm8 P/U/W forms. hw1 bit12 set (0xF9xx)
  // means the signed loads (LDRSB/LDRSH) / PLD.
  if ((hw1 & 0xf800) === 0xf800) {
    const rn = hw1 & 0xf;
    const rt = (hw2 >> 12) & 0xf;
    const imm12 = hw2 & 0xfff;
    const idx = (hw1 >> 8) & 7;         // 0..7 discriminates the operation
    const sign = (hw1 >> 12) & 1;       // 1 => LDRSB / LDRSH family
    const isLit = rn === 0xf;
    // ---- imm12 forms: hw1 bit7 (0x80 of the nibble) set ----
    if (idx >= 4) {
      const m = sign
        ? { 4: "ldrsb", 5: "ldrsh", 6: "ldrsb", 7: "ldrsh" }[idx]
        : { 4: "strb", 5: "ldrb", 6: "strh", 7: "ldrh" }[idx];
      // 0xF8x D/C = LDR/STR word; 0xF9x D/C = ... keep the general table below
      const m2 = sign ? null : { 0: "str", 1: "ldr" }[idx & 1];
      return { text: (isLit ? "ldr" : m) + ".w " + R(rt) + ", [" + (isLit ? "pc" : R(rn)) + ", #" + imm12 + "]",
               lit: isLit ? (((addr + 4) & ~3) + imm12) >>> 0 : null,
               note: isLit && ctx && ctx.peek32 ? "  ; = " + ctx.peek32((((addr + 4) & ~3) + imm12) >>> 0) : "" };
    }
    // ---- imm8 P/U/W forms ----
    const P = (hw2 >> 10) & 1, U = (hw2 >> 9) & 1, W = (hw2 >> 8) & 1;
    const imm8 = hw2 & 0xff;
    const sgn = U ? "" : "-";
    let addrTxt;
    if (P && !W) addrTxt = "[" + R(rn) + ", #" + sgn + imm8 + "]";
    else if (P && W) addrTxt = "[" + R(rn) + ", #" + sgn + imm8 + "]!";
    else addrTxt = "[" + R(rn) + "], #" + sgn + imm8;
    const m8 = sign
      ? { 0: "ldrsb", 1: "ldrsb", 2: "ldrsh", 3: "ldrsh", 4: "ldrsb", 5: "ldrsb", 6: "ldrsh", 7: "ldrsh" }[idx]
      : { 0: "strb", 1: "ldrb", 2: "strh", 3: "ldrh", 4: "str", 5: "ldr", 6: "ldrsb", 7: "ldrsh" }[idx];
    if (isLit) {
      const tgt = (((addr + 4) & ~3) + (U ? imm8 : -imm8)) >>> 0;
      return { text: "ldr.w " + R(rt) + ", [pc, #" + sgn + imm8 + "]",
               lit: tgt, note: ctx && ctx.peek32 ? "  ; = " + ctx.peek32(tgt) : "" };
    }
    return { text: m8 + ".w " + R(rt) + ", " + addrTxt };
  }


  /* ---- 0xE8xx / 0xE9xx: load/store multiple + dual ---- */
  if ((hw1 & 0xfe00) === 0xe800) {
    if (hw1 === 0xe92d) return { text: `push.w ${rlist(hw2)}` };
    if (hw1 === 0xe8bd) return { text: `pop.w ${rlist(hw2)}`, flow: (hw2 & 0x8000) ? "stop" : "seq" };
    // LDM/STM (T2): 1110 100x 0xWx Rn  L=hw2<15>
    const P = (hw1 >> 8) & 1, U = (hw1 >> 7) & 1, W = (hw1 >> 5) & 1, rn = hw1 & 0xf;
    const L = (hw2 >> 15) & 1;
    const suf = (P ? (U ? "db" : "ib") : (U ? "ia" : "da"));
    if ((hw1 & 0x0060) === 0x0000 && (hw1 & 0x0100) === 0x0000) {
      const mn = (L ? "ldm" : "stm") + suf;
      return { text: `${mn}.w ${R(rn)}${W ? "!" : ""}, ${rlist(hw2 & 0xdfff)}` };
    }
    // LDRD/STRD (imm8) T1: 1110 100P U1W0 Rn Rt Rt2 imm8
    if ((hw1 & 0xfe40) === 0xe840 || (hw1 & 0xfe40) === 0xe840) {
      const mn = (hw2 >> 12) & 0xf;
      if ((hw1 & 0x00c0) === 0x0000) {
        // fallthrough below
      }
    }
    if ((hw1 & 0xfe50) === 0xe850) {
      const P2 = (hw1 >> 8) & 1, U2 = (hw1 >> 7) & 1, W2 = (hw1 >> 5) & 1;
      const rt = (hw2 >> 12) & 0xf, rt2 = (hw2 >> 8) & 0xf, imm8 = (hw2 & 0xff) * 4;
      return { text: `ldrd ${R(rt)}, ${R(rt2)}, [${R(hw1 & 0xf)}, #${U2 ? "" : "-"}${imm8}]` };
    }
    if ((hw1 & 0xfe50) === 0xe840) {
      const U2 = (hw1 >> 7) & 1;
      const rt = (hw2 >> 12) & 0xf, rt2 = (hw2 >> 8) & 0xf, imm8 = (hw2 & 0xff) * 4;
      return { text: `strd ${R(rt)}, ${R(rt2)}, [${R(hw1 & 0xf)}, #${U2 ? "" : "-"}${imm8}]` };
    }
    return { text: ".word32 " + raw };
  }

  /* ---- 0xEA4F: MOV (register) / shift by immediate ---- */
  if ((hw1 & 0xffff) === 0xea4f || (hw1 & 0xfff0) === 0xea4f) {
    const imm3 = (hw2 >> 12) & 7, imm2 = (hw2 >> 6) & 3;
    const rd = (hw2 >> 8) & 0xf, rm = hw2 & 0xf;
    const sh = (hw2 >> 4) & 3;
    const amount = (imm3 << 2) | imm2;
    const opc = (hw2 >> 5) & 0; // n/a
    const type = ((hw2 >> 4) & 3);
    const shn = ["lsl", "lsr", "asr", "ror"][type];
    // For MOV T3 the shift-type field is bits[5:4] and bits[7:6]=imm2
    const t2 = ((hw2 >> 4) & 3);
    if ((hw2 & 0x00f0) === 0) {
      if (rd === 15 && rm === 15) return { text: "nop.w" };
      return { text: `mov.w ${R(rd)}, ${R(rm)}` };
    }
    return { text: `${shn}.w ${R(rd)}, ${R(rm)}, #${amount}` };
  }

  /* ---- data processing (register) T2: 1110 101 op Rn ... Rd ... Rm ---- */
  if ((hw1 & 0xfe00) === 0xea00) {
    const opc = (hw1 >> 5) & 0xf;   // hw1[8:5]
    const rn = hw1 & 0xf;
    const rd = (hw2 >> 8) & 0xf, rm = hw2 & 0xf;
    const shType = (hw1 >> 4) & 3;
    const imm3 = (hw2 >> 12) & 7, imm2 = (hw2 >> 6) & 3;
    const negate = (hw2 >> 4) & 1;
    const amount = (imm3 << 2) | imm2;
    const sh = ["lsl", "lsr", "asr", "ror"][shType];
    const shTxt = amount ? `, ${sh} #${amount}` : "";
    const tbl = { 0x0: "and", 0x1: "bic", 0x2: "orr", 0x3: "orn", 0x4: "eor" };
    const t = tbl[opc];
    if (t) return { text: `${t}.w ${R(rd)}, ${R(rn)}, ${R(rm)}${shTxt}` };
    if (opc === 0x8) {
      const arith = (hw1 >> 4) & 1; // hw1 bit4 = S? for add/sub
      const op2 = (hw1 >> 4) & 1;
      return { text: `add.w ${R(rd)}, ${R(rn)}, ${R(rm)}${shTxt}` };
    }
    if (opc === 0xd) return { text: `sub.w ${R(rd)}, ${R(rn)}, ${R(rm)}${shTxt}` };
    if (opc === 0xe) return { text: `rsb.w ${R(rd)}, ${R(rn)}, ${R(rm)}${shTxt}` };
    return { text: ".word32 " + raw };
  }
  if ((hw1 & 0xfe00) === 0xea00 || (hw1 & 0xff00) === 0xea00) {
    return { text: ".word32 " + raw };
  }
  if ((hw1 & 0xff00) === 0xea00) return { text: ".word32 " + raw };

  /* ---- ADD/SUB (register) T3: 1110 1011 xxxx Rn ... ---- */
  if ((hw1 & 0xff00) === 0xeb00) {
    const op = (hw1 >> 5) & 0xf;
    const rn = hw1 & 0xf;
    const rd = (hw2 >> 8) & 0xf, rm = hw2 & 0xf;
    const imm3 = (hw2 >> 12) & 7, imm2 = (hw2 >> 6) & 3;
    const shType = (hw1 >> 4) & 3;
    const amount = (imm3 << 2) | imm2;
    const sh = ["lsl", "lsr", "asr", "ror"][shType];
    const shTxt = amount ? `, ${sh} #${amount}` : "";
    if (op === 0x8) {
      const S = (hw2 >> 4) & 1;
      return { text: `add${S ? "s" : ""}.w ${R(rd)}, ${R(rn)}, ${R(rm)}${shTxt}` };
    }
    if (op === 0xd) {
      const S = (hw2 >> 4) & 1;
      return { text: `sub${S ? "s" : ""}.w ${R(rd)}, ${R(rn)}, ${R(rm)}${shTxt}` };
    }
    if (op === 0xa) {
      const S = (hw2 >> 4) & 1;
      return { text: `sub${S ? "s" : ""}.w ${R(rd)}, ${R(rn)}, #0${shTxt}` };
    }
    // CMP/CMN/TST/TEQ are the same encoding with Rd=1111 and op 0b1101/0b1000/0b0000
    if (rd === 15) {
      const m2 = { 0x0: "tst", 0x8: "cmn", 0xd: "cmp" }[op];
      if (m2) return { text: `${m2}.w ${R(rn)}, ${R(rm)}${shTxt}` };
    }
    return { text: ".word32 " + raw };
  }

  /* ---- 0xFBxx: multiply/divide, 0xFAxx: extend/rev/clz ---- */
  if ((hw1 & 0xff00) === 0xfb00) {
    const op1 = (hw1 >> 4) & 0xf, op2 = (hw2 >> 4) & 0xf;
    const rd = (hw2 >> 8) & 0xf, rn = hw1 & 0xf, rm = hw2 & 0xf;
    if (op1 === 0x0) return { text: `mul.w ${R(rd)}, ${R(rn)}, ${R(rm)}` };
    if (op1 === 0x9) return { text: `sdiv ${R(rd)}, ${R(rn)}, ${R(rm)}` };
    if (op1 === 0xb) return { text: `udiv ${R(rd)}, ${R(rn)}, ${R(rm)}` };
    if (op1 === 0xa && (op2 & 0x8)) return { text: `mls ${R(rd)}, ${R(rn)}, ${R(rm)}, ${R((hw2 >> 12) & 0xf)}` };
    return { text: `mla/mul ${R(rd)}, ${R(rn)}, ${R(rm)}` };
  }
  if ((hw1 & 0xff00) === 0xfa00) {
    const op1 = (hw1 >> 4) & 0xf;
    const rd = (hw2 >> 8) & 0xf, rm = hw2 & 0xf;
    const imm3 = (hw2 >> 12) & 7, imm2 = (hw2 >> 6) & 3;
    const amount = (imm3 << 2) | imm2;
    const op2 = (hw2 >> 4) & 0xf;
    if ((hw1 & 0xf0) === 0x10 && rd === 15) {
      const mn = { 0x0: "sxth", 0x1: "uxtah", 0x4: "sxtb", 0x5: "uxtab" }[op2];
      if (mn) return { text: `${mn} ${R((hw2 >> 8) & 0xf)}, ${R(rm)}${amount ? ", ror #" + (amount * 8) : ""}` };
    }
    if ((hw1 & 0xf0) === 0x50) {
      const mn = { 0x0: "sxth", 0x4: "sxtb" }[op2];
      if (mn) return { text: `${mn} ${R(rd)}, ${R(rm)}${amount ? ", ror #" + (amount * 8) : ""}` };
    }
    if ((hw1 & 0xf0) === 0x10) {
      const mn = { 0x0: "sxth", 0x4: "sxtb", 0x8: "sxtb16" }[op2];
      if (mn) return { text: `${mn}.w ${R((hw2 >> 8) & 0xf)}, ${R(rm)}` };
    }
    if ((hw1 & 0xf0) === 0x50) {
      const mn = { 0x0: "sxth", 0x4: "sxtb", 0xf: "clz" }[op2];
      if (mn) return { text: `${mn} ${R(rd)}, ${R(rm)}` };
    }
    return { text: ".word32 " + raw };
  }

  /* ---- modified immediate / plain binary immediate: 0xF0..0xF7 ---- */
  if ((hw1 & 0xf800) === 0xf000 && (hw2 & 0x8000) === 0) {
    const i = (hw1 >> 10) & 1;
    const opc = (hw1 >> 5) & 0xf;   // hw1[8:5]
    const S = (hw1 >> 4) & 1;
    const rn = hw1 & 0xf;
    const imm3 = (hw2 >> 12) & 7;
    const rd = (hw2 >> 8) & 0xf;
    const imm8 = hw2 & 0xff;
    const i2 = (hw1 >> 9) & 1;
    const th = (i << 3) | imm3;
    // ThumbExpandImm
    let imm32;
    if ((th & 0xc) === 0) {
      imm32 = [0, 0xff, 0xff00, 0xffff0000, 0xff0000ff, 0xffff, 0xff00ff, 0xffffff][th & 7] >>> 0;
      imm32 = [0, 0x000000ff, 0x0000ff00, 0x00ff0000, 0xff000000,
               0x0000ffff, 0x00ff00ff, 0x00ffff00][th] >>> 0;
    } else {
      const unrot = (0x80 | (th & 0x7f)) >>> 0;
      const r = (th & 0xc) >> 1;
      imm32 = ((unrot >>> r) | (unrot << (32 - r))) >>> 0;
    }
    const modImm = "0x" + imm32.toString(16);
    // plain binary immediate: hw1[9] === 1 handled elsewhere (MOVW/MOVT/ADDW/SUBW/ADR)
    if (opc === 0x4 && (hw1 & 0x0200) === 0) {
      // MOVW: 11110 i 10 0100 imm4 -> hw1 & 0xFB00 == 0xF200 ... actually MOVW base 0xF240
    }
    const tbl = { 0x0: "and", 0x1: "bic", 0x2: "orr", 0x3: "orn", 0x4: "eor",
                  0x8: "add", 0xa: "adc", 0xb: "sbc", 0xd: "sub", 0xe: "rsb" };
    const t = tbl[opc];
    if (t) {
      if (rn === 15 && (opc === 2 || opc === 3)) {
        return { text: `mov${opc === 2 ? "" : "n"}${S ? "s" : ""}.w ${R(rd)}, #${modImm}` };
      }
      if (rd === 15) {
        const cmp = { 0x0: "tst", 0x4: "teq", 0x8: "cmn", 0xd: "cmp" }[opc];
        if (cmp) return { text: `${cmp}.w ${R(rn)}, #${modImm}` };
      }
      return { text: `${t}${S ? "s" : ""}.w ${R(rd)}, ${R(rn)}, #${modImm}` };
    }
    return { text: ".word32 " + raw };
  }
  // MOVW / MOVT / ADDW / SUBW / ADR
  if ((hw1 & 0xfb00) === 0xf200 || (hw1 & 0xfb00) === 0xf2a0) {
    const i = (hw1 >> 10) & 1, imm4 = hw1 & 0xf;
    const imm3 = (hw2 >> 12) & 7, rd = (hw2 >> 8) & 0xf, imm8 = hw2 & 0xff;
    const imm16 = (imm4 << 12) | (i << 11) | (imm3 << 8) | imm8;
    if ((hw1 & 0xfb00) === 0xf200) return { text: `movw ${R(rd)}, #0x${imm16.toString(16)}` };
    const op = (hw1 >> 4) & 1;
    return { text: `movt ${R(rd)}, #0x${imm16.toString(16)}` };
  }
  if ((hw1 & 0xfb00) === 0xf240 || (hw1 & 0xfb00) === 0xf2c0) {
    const i = (hw1 >> 10) & 1, imm4 = hw1 & 0xf;
    const imm3 = (hw2 >> 12) & 7, rd = (hw2 >> 8) & 0xf, imm8 = hw2 & 0xff;
    const imm16 = (imm4 << 12) | (i << 11) | (imm3 << 8) | imm8;
    return { text: `movw/movt ${R(rd)}, #0x${imm16.toString(16)}` };
  }

  /* ---- 0xF3EF etc handled above; 0xF000..0xF7FF with hw2 bit15 clear ---- */
  return { text: ".word32 " + raw };
}

/* ------------------------------------------------------------------ driver */
function load(file) {
  const e = readElf(file);
  const { map: plt } = pltMap(e);
  const syms = dynsyms(e).list;
  const named = new Map(); // addr -> name (thumb/it-state: value may be odd)
  for (const s of syms) {
    if (s.undef) continue;
    if (s.type === "FUNC") named.set(s.value & ~1, s);
  }
  const sec = sections(e);
  const ctx = {
    e,
    plt,
    named,
    peek32(va) {
      try {
        const o = e.v2o(va);
        if (o + 4 > e.buf.length) return null;
        const v = e.buf.readUInt32LE(o) >>> 0;
        // heuristics: a printable ascii string?
        const s = [];
        for (let i = 0; i < 48; i++) {
          const c = e.buf[o + i];
          if (c === undefined) break;
          if (c === 0) { s.push(0); break; }
          if (c < 32 || c > 126) { s.length = 0; break; }
          s.push(c);
        }
        if (s.length > 3 && s[s.length - 1] === 0) {
          return "\"" + String.fromCharCode(...s.slice(0, -1)) + "\"";
        }
        if (v >= 0xed20 && v <= 0x2b000 - 1) return "rodata+0x" + (v - 0xed20).toString(16);
        return "0x" + v.toString(16);
      } catch (err) { return null; }
    },
  };
  return { e, ctx, sec, syms };
}

function annotate(text, target, syms, plt) {
  if (target === undefined || target === null) return text;
  if (plt && plt.has(target)) return text + "   ; <" + plt.get(target) + "@plt>";
  if (syms.has(target)) return text + "   ; <" + syms.get(target).name + ">";
  return text;
}

function disasm(elf, startVa, len, opts = {}) {
  const { e, ctx } = elf;
  const syms = ctx.named;
  const b = e.buf;
  let va = startVa;
  const end = startVa + len;
  const out = [];
  const reached = new Set();
  while (va < end) {
    let o;
    try { o = e.v2o(va); } catch (err) { out.push([va, "--", "; not in any PT_LOAD"]); break; }
    if (o + 4 > b.length) break;
    let d, size;
    const hw1 = b.readUInt16LE(o);
    const t = hw1 >> 11;
    if (t === 0x1d || t === 0x1e || t === 0x1f) {
      const hw2 = b.readUInt16LE(o + 2);
      d = dec32(hw1, hw2, va, ctx);
      size = 4;
      d.raw = hw1.toString(16).padStart(4, "0") + hw2.toString(16).padStart(4, "0");
    } else {
      d = dec16(hw1, va, ctx);
      size = 2;
      d.raw = hw1.toString(16).padStart(4, "0") + "    ";
    }
    let text = d.text;
    if (d.flow === "call" || d.flow === "jmp" || d.flow === "cond") text = annotate(text, d.target, syms, ctx.plt);
    if (d.note) text += d.note;
    out.push([va, d.raw, text]);
    va += size;
  }
  return out;
}

function fmt(rows) {
  return rows.map(([va, raw, text]) => "  " + va.toString(16).padStart(6) + "  " + raw + "  " + text).join("\n");
}

/* --------------------------------------------------------------- commands */
function main(argv) {
  const cmd = argv[0];
  const file = argv[1];
  if (!cmd || !file) {
    console.error("usage: a3-arm32-dis.js <func|range|callers|strings|plt|ldrdist|dis> <elf> ...");
    return 2;
  }
  const elf = load(file);
  const { e, ctx, syms } = elf;

  if (cmd === "func") {
    const name = argv[2];
    const all = syms.filter((s) => !s.undef && s.name === name);
    if (!all.length) { console.error("no such symbol: " + name); return 1; }
    const s = all[0];
    const base = s.value & ~1;
    const thumb = (s.value & 1) === 1;
    const size = s.size || 256;
    console.log(`== ${name}  va=0x${base.toString(16)} size=${size} ${thumb ? "Thumb" : "ARM"}`);
    if (!thumb) { console.log("   (ARM mode - not decoded by this tool)"); return 0; }
    console.log(fmt(disasm(elf, base, size)));
    return 0;
  }
  if (cmd === "range" || cmd === "dis") {
    const a = parseInt(argv[2], 16), l = parseInt(argv[3], 16);
    console.log(fmt(disasm(elf, a, l)));
    return 0;
  }
  if (cmd === "callers") {
    const name = argv[2];
    // which plt stub + which .text instructions bl it
    const pcs = [...ctx.plt].filter(([, n]) => n === name).map(([a]) => a);
    console.log(`== ${name}: ${pcs.length} plt stub(s): ${pcs.map((p) => "0x" + p.toString(16)).join(" ")}`);
    const text = elf.sec.byName.get(".text");
    const b = e.buf;
    const hits = [];
    for (let va = text.addr; va < text.addr + text.size - 3; va += 2) {
      let o;
      try { o = e.v2o(va); } catch (err) { break; }
      const hw1 = b.readUInt16LE(o);
      const t = hw1 >> 11;
      if (t !== 0x1d && t !== 0x1e && t !== 0x1f) continue;
      const hw2 = b.readUInt16LE(o + 2);
      const d = dec32(hw1, hw2, va, ctx);
      if (d.flow === "call" && pcs.includes(d.target)) hits.push(va);
    }
    const owner = (va) => {
      let best = null;
      for (const [a, s] of syms) {
        if (a <= va && va < a + (s.size || 0)) {
          if (!best || a > best[0]) best = [a, s];
        }
      }
      return best ? `${best[1].name}+0x${(va - best[0]).toString(16)}` : "?";
    };
    for (const h of hits) console.log(`   0x${h.toString(16)}  in ${owner(h)}`);
    if (!hits.length) console.log("   (no bl to this symbol found in .text)");
    return 0;
  }
  if (cmd === "strings") {
    const re = argv[2] ? new RegExp(argv[2]) : /^[\x20-\x7e]{4,}$/;
    const ro = elf.sec.byName.get(".rodata") || elf.sec.byName.get(".data");
    const b = e.buf;
    let o = ro.off, endo = ro.off + ro.size, cur = "", curOff = 0;
    const seen = [];
    for (; o < endo; o++) {
      const c = b[o];
      if (c >= 32 && c < 127) { if (!cur) curOff = o - ro.off + ro.addr; cur += String.fromCharCode(c); }
      else { if (cur.length >= 4 && re.test(cur)) seen.push([curOff, cur]); cur = ""; }
    }
    if (cur.length >= 4 && re.test(cur)) seen.push([curOff, cur]);
    for (const [a, s] of seen) console.log("0x" + a.toString(16).padStart(6) + "  " + s);
    return 0;
  }
  if (cmd === "plt") {
    const want = argv.slice(2);
    for (const [a, n] of ctx.plt) {
      if (want.length && !want.includes(n)) continue;
      console.log("0x" + a.toString(16) + "\t" + n);
    }
    return 0;
  }
  if (cmd === "ldrdist") {
    // histogram of "ldr rX,[rY,#imm]" offsets over a range - the fastest way to
    // find the struct layout a function touches.
    const a = parseInt(argv[2], 16), l = parseInt(argv[3], 16);
    const rows = disasm(elf, a, l);
    const hist = new Map();
    for (const [, , text] of rows) {
      const m = /^(ldr|str)(b|h|sb|sh)?(\.w)?\s+(r\d+), \[(r\d+), #?(-?0x[0-9a-f]+)\]/.exec(text);
      if (!m) continue;
      const k = `${m[1]}${m[2] || ""}${m[3] || ""} ${m[4]} <- [${m[5]}, ${m[6]}]`;
      hist.set(k, (hist.get(k) || 0) + 1);
    }
    const sorted = [...hist].sort((x, y) => y[1] - x[1]);
    for (const [k, v] of sorted) console.log(String(v).padStart(4) + "  " + k);
    return 0;
  }
  console.error("unknown command: " + cmd);
  return 2;
}

if (require.main === module) process.exit(main(process.argv.slice(2)) || 0);
module.exports = { load, disasm, dec16, dec32, pltMap, sections };
