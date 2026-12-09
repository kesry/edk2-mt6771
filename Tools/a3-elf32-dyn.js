#!/usr/bin/env node
/*
 * a3-elf32-dyn.js - read ELF32 dynamic symbol tables and dependency graphs,
 *                   using nothing but node (no readelf / no binutils needed).
 *
 * Why this exists: the Android 10 vendor libs on this device are ELF32 ARM
 * stripped of DT_HASH (tag 4) and carry only DT_GNU_HASH (0x6ffffef5), so a
 * naive "nchain = DT_HASH[1]" parser sees 0 symbols. This tool derives the
 * dynamic symbol count from DT_GNU_HASH (nbuckets/symoffset/bloom/buckets/
 * chains) and falls back to DT_HASH, then to a bounded DT_SYMTAB walk.
 *
 * Usage:
 *   node Tools/a3-elf32-dyn.js needed  <elf> ...
 *       one DT_NEEDED name per line
 *   node Tools/a3-elf32-dyn.js symbols [--undefined|--defined|--weak-only] <elf>
 *       "bind type addr  name" per line (bind = GLOBAL/WEAK/..., type = FUNC/OBJECT/...)
 *   node Tools/a3-elf32-dyn.js syms <elf>            alias for symbols
 *   node Tools/a3-elf32-dyn.js provided-by <user> <provider>
 *       undefined symbols of <user> that <provider> defines ("name<TAB>type")
 *   node Tools/a3-elf32-dyn.js closure [--dir d1:d2 ...] [--ignore a.so:b.so]
 *                                     [--quiet] <lib|basename> ...
 *       walk DT_NEEDED transitively, report resolved + missing libraries and any
 *       undefined non-weak symbols no library in the closure defines.
 *       exit 0 = graph closed, 1 = missing something.
 *
 * Paths in --dir may be directories; a DT_NEEDED basename resolves against them
 * in order (mirrors bionic's /system/lib:/vendor/lib search order).
 */
"use strict";
const fs = require("fs");
const path = require("path");

const SHN_UNDEF = 0;
const STB = { 0: "LOCAL", 1: "GLOBAL", 2: "WEAK", 10: "LOOS", 13: "LOPROC" };
const STT = {
  0: "NOTYPE", 1: "OBJECT", 2: "FUNC", 3: "SECTION", 4: "FILE",
  5: "COMMON", 6: "TLS", 10: "GNU_IFUNC",
};

function readElf(file) {
  const b = fs.readFileSync(file);
  if (b.length < 52 || b[0] !== 0x7f || b[1] !== 0x45 || b[2] !== 0x4c || b[3] !== 0x46) {
    throw new Error(file + ": not an ELF file");
  }
  if (b[4] !== 1) throw new Error(file + ": not ELF32 (ei_class=" + b[4] + ")");
  if (b[5] !== 1) throw new Error(file + ": not little-endian");
  const e = {
    file,
    buf: b,
    // ELF32 header
    e_type: b.readUInt16LE(0x10),
    e_machine: b.readUInt16LE(0x12),
    e_phoff: b.readUInt32LE(0x1c),
    e_phentsize: b.readUInt16LE(0x2a),
    e_phnum: b.readUInt16LE(0x2c),
  };
  e.phdrs = [];
  for (let i = 0; i < e.e_phnum; i++) {
    const o = e.e_phoff + i * e.e_phentsize;
    e.phdrs.push({
      p_type: b.readUInt32LE(o),
      p_offset: b.readUInt32LE(o + 4),
      p_vaddr: b.readUInt32LE(o + 8),
      p_filesz: b.readUInt32LE(o + 16),
      p_memsz: b.readUInt32LE(o + 20),
    });
  }
  // vaddr -> file offset through PT_LOAD
  e.v2o = (va) => {
    for (const p of e.phdrs) {
      if (p.p_type !== 1) continue;
      if (va >= p.p_vaddr && va < p.p_vaddr + p.p_filesz) return va - p.p_vaddr + p.p_offset;
    }
    throw new Error(file + ": vaddr 0x" + va.toString(16) + " not in any PT_LOAD");
  };
  const dynp = e.phdrs.find((p) => p.p_type === 2); // PT_DYNAMIC
  e.dyn = [];
  if (dynp) {
    for (let o = dynp.p_offset; o + 8 <= dynp.p_offset + (dynp.p_filesz || 8 * 4096); o += 8) {
      const tag = b.readUInt32LE(o), val = b.readUInt32LE(o + 4);
      if (tag === 0) break;
      e.dyn.push([tag, val]);
    }
  }
  e.tag = (t) => {
    for (const [k, v] of e.dyn) if (k === t) return v;
    return undefined;
  };
  e.hasDyn = !!dynp;
  return e;
}

function cstr(buf, off) {
  let x = off;
  while (x < buf.length && buf[x] !== 0) x++;
  return buf.slice(off, x).toString("latin1");
}

// Number of entries in .dynsym. Preference: DT_HASH nchain (exact) > DT_GNU_HASH
// derived max index > bounded DT_SYMTAB walk.
function symCount(e) {
  const b = e.buf;
  const strtab = e.tag(5), symtab = e.tag(6);
  if (strtab === undefined || symtab === undefined) return 0;
  const symOff = e.v2o(symtab);
  const hashOff = e.tag(4); // DT_HASH
  if (hashOff !== undefined) {
    const o = e.v2o(hashOff);
    const nchain = b.readUInt32LE(o + 4);
    if (nchain > 0) return { n: nchain, how: "DT_HASH nchain" };
  }
  const gnu = e.tag(0x6ffffef5); // DT_GNU_HASH
  if (gnu !== undefined) {
    const o = e.v2o(gnu);
    const nbuckets = b.readUInt32LE(o);
    const symoffset = b.readUInt32LE(o + 4);
    const bloomSize = b.readUInt32LE(o + 8);
    // ELF32: bloom words are 4 bytes
    const bucketsOff = o + 16 + bloomSize * 4;
    const chainsOff = bucketsOff + nbuckets * 4;
    let maxBucket = 0;
    for (let i = 0; i < nbuckets; i++) {
      const v = b.readUInt32LE(bucketsOff + i * 4);
      if (v > maxBucket) maxBucket = v;
    }
    if (maxBucket < symoffset) return { n: symoffset, how: "DT_GNU_HASH (all buckets empty)" };
    // walk the chain of the last bucket until the terminator bit shows up
    let idx = maxBucket;
    while (idx - symoffset < 0x1000000) {
      const v = b.readUInt32LE(chainsOff + (idx - symoffset) * 4);
      if (v & 1) break;
      idx++;
      if (chainsOff + (idx - symoffset) * 4 + 4 > b.length) break;
    }
    if (idx - symoffset < 0x1000000) return { n: idx + 1, how: "DT_GNU_HASH chain walk" };
  }
  // Fallback: DT_SYMTAB is the first thing in .dynsym and the string table starts
  // right after, so a bounded walk over st_name slots is safe - stop when the slot
  // is no longer inside the file / names stop being printable.
  const syment = e.tag(11) || 16;
  const limit = 65536;
  for (let i = 1; i < limit; i++) {
    const o = symOff + i * syment;
    if (o + 4 > b.length) return { n: i, how: "DT_SYMTAB walk (EOF)" };
    const name = b.readUInt32LE(o);
    if (name === 0) return { n: i, how: "DT_SYMTAB walk (empty name)" };
    if (name >= b.length) return { n: i, how: "DT_SYMTAB walk (bad name offset)" };
  }
  return { n: 0, how: "failed" };
}

function dynsyms(e) {
  const b = e.buf;
  const strtab = e.tag(5), symtab = e.tag(6), syment = e.tag(11) || 16;
  if (strtab === undefined || symtab === undefined) return { list: [], how: "no DT_SYMTAB/DT_STRTAB" };
  const strOff = e.v2o(strtab);
  const symOff = e.v2o(symtab);
  const counted = symCount(e);
  const n = typeof counted === "number" ? counted : counted.n;
  const how = typeof counted === "number" ? "?" : counted.how;
  const list = [];
  for (let i = 1; i < n; i++) {
    const o = symOff + i * syment;
    if (o + 16 > b.length) break;
    const st_name = b.readUInt32LE(o + 0);
    const st_value = b.readUInt32LE(o + 4);
    const st_size = b.readUInt32LE(o + 8);
    const st_info = b[o + 12];
    const st_shndx = b.readUInt16LE(o + 14);
    if (st_name === 0) continue;
    if (strOff + st_name >= b.length) continue;
    const name = cstr(b, strOff + st_name);
    if (!name) continue;
    const bind = STB[st_info >> 4] || ("BIND" + (st_info >> 4));
    const type = STT[st_info & 0x0f] || ("TYPE" + (st_info & 0x0f));
    list.push({ i, name, bind, type, value: st_value, size: st_size, shndx: st_shndx, undef: st_shndx === SHN_UNDEF });
  }
  return { list, how };
}

function needed(e) {
  const strtab = e.tag(5);
  if (strtab === undefined) return [];
  const strOff = e.v2o(strtab);
  return e.dyn.filter(([t]) => t === 1).map(([, v]) => cstr(e.buf, strOff + v));
}

function soname(e) {
  const strtab = e.tag(5), so = e.tag(14); // DT_SONAME
  if (strtab === undefined || so === undefined) return null;
  return cstr(e.buf, e.v2o(strtab) + so);
}

// ---- dependency closure -------------------------------------------------
function findLib(name, dirs) {
  // absolute-ish DT_NEEDED? bionic allows paths; try verbatim first
  for (const d of dirs) {
    const p = path.join(d, name);
    if (fs.existsSync(p) && fs.statSync(p).isFile()) return p;
  }
  return null;
}

function closure(roots, dirs, ignore) {
  const resolved = [], missing = [], queue = [...roots], seen = new Set();
  const undefinedNames = new Map(); // name -> [user]
  while (queue.length) {
    const name = queue.shift();
    if (seen.has(name) || ignore.has(name)) continue;
    seen.add(name);
    const p = path.isAbsolute(name) ? name : findLib(name, dirs);
    if (!p) { missing.push(name); continue; }
    let e;
    try { e = readElf(p); } catch (err) { missing.push(name + " (" + err.message + ")"); continue; }
    resolved.push({ name: path.basename(p), path: p, elf: e });
    for (const d of needed(e)) if (!seen.has(d) && !ignore.has(d)) queue.push(d);
    for (const s of dynsyms(e).list) {
      if (!s.undef) continue;
      if (!undefinedNames.has(s.name)) undefinedNames.set(s.name, []);
      undefinedNames.get(s.name).push(path.basename(p));
    }
  }
  // which undefined names are provided inside the closure?
  const provided = new Map(); // name -> provider
  for (const r of resolved) {
    for (const s of dynsyms(r.elf).list) {
      if (s.undef) continue;
      if (!provided.has(s.name)) provided.set(s.name, r.name);
    }
  }
  const unresolved = [];
  for (const [n, users] of undefinedNames) {
    if (provided.has(n)) continue;
    // allow the executable/lib to leave weak imports dangling? we cannot see bind
    // here, so report and let --quiet callers decide.
    unresolved.push({ name: n, users });
  }
  return { resolved, missing, unresolved, provided };
}

// ---- CLI ---------------------------------------------------------------
function usage() {
  console.error(fs.readFileSync(__filename, "utf8").split("*/")[0].replace(/^[\s\S]*?\/\*/, "").trim());
  process.exit(2);
}

function main(argv) {
  const cmd = argv[0];
  if (!cmd) usage();
  if (cmd === "needed") {
    for (const f of argv.slice(1)) for (const n of needed(readElf(f))) console.log(n);
    return 0;
  }
  if (cmd === "syms" || cmd === "symbols") {
    let mode = "all", files = [];
    for (const a of argv.slice(1)) {
      if (a === "--undefined") mode = "undef";
      else if (a === "--defined") mode = "def";
      else if (a === "--weak-only") mode = "weak";
      else files.push(a);
    }
    for (const f of files) {
      const e = readElf(f);
      const { list, how } = dynsyms(e);
      if (files.length > 1) console.log("== " + f + "  (" + list.length + " syms, " + how + ")");
      for (const s of list) {
        if (mode === "undef" && !s.undef) continue;
        if (mode === "def" && s.undef) continue;
        if (mode === "weak" && s.bind !== "WEAK") continue;
        console.log(s.bind + " " + s.type + " " + (s.undef ? "UND" : "0x" + s.value.toString(16)) + " " + s.name);
      }
    }
    return 0;
  }
  if (cmd === "provided-by") {
    const [userF, provF] = argv.slice(1);
    const user = dynsyms(readElf(userF)).list.filter((s) => s.undef);
    const prov = dynsyms(readElf(provF)).list.filter((s) => !s.undef);
    const pm = new Map(prov.map((s) => [s.name, s]));
    let hit = 0;
    for (const s of user) {
      const p = pm.get(s.name);
      if (!p) continue;
      hit++;
      console.log(s.name + "\t" + s.bind + "\t" + s.type + "\t" + p.type);
    }
    console.log("# " + hit + " of " + user.length + " undefined symbols of " +
                path.basename(userF) + " are defined by " + path.basename(provF));
    return hit ? 0 : 1;
  }
  if (cmd === "closure") {
    const dirs = [];
    const ignore = new Set();
    const roots = [];
    let quiet = false;
    const a = argv.slice(1);
    for (let i = 0; i < a.length; i++) {
      if (a[i] === "--dir") dirs.push(...a[++i].split(":"));
      else if (a[i] === "--ignore") a[++i].split(":").forEach((x) => ignore.add(x));
      else if (a[i] === "--quiet") quiet = true;
      else roots.push(a[i]);
    }
    if (!dirs.length) dirs.push(".");
    const r = closure(roots, dirs, ignore);
    if (!quiet) {
      console.log("== resolved (" + r.resolved.length + ")");
      for (const x of r.resolved.sort((p, q) => p.name.localeCompare(q.name))) {
        const nd = needed(x.elf);
        console.log("  " + x.name + (nd.length ? "  -> " + nd.join(" ") : ""));
      }
    }
    if (r.missing.length) {
      console.log("== MISSING DT_NEEDED (" + r.missing.length + ")");
      for (const m of r.missing.sort()) console.log("  " + m);
    }
    // weak imports are allowed to dangle
    let unresolved = r.unresolved;
    const weakNames = new Set();
    for (const x of r.resolved) for (const s of dynsyms(x.elf).list) if (s.undef && s.bind === "WEAK") weakNames.add(s.name);
    unresolved = unresolved.filter((u) => !weakNames.has(u.name));
    if (unresolved.length) {
      console.log("== MISSING SYMBOLS (" + unresolved.length + ")");
      for (const u of unresolved.sort((x, y) => x.name.localeCompare(y.name))) {
        console.log("  " + u.name + "   <- " + [...new Set(u.users)].join(","));
      }
    }
    console.log("== " + (r.missing.length || unresolved.length ? "NOT CLOSED" : "CLOSED") +
                ": " + r.resolved.length + " libs, " + r.missing.length + " missing libs, " +
                unresolved.length + " missing symbols");
    return r.missing.length || unresolved.length ? 1 : 0;
  }
  usage();
}

if (require.main === module) process.exit(main(process.argv.slice(2)) || 0);
module.exports = { readElf, dynsyms, needed, closure, soname, symCount };
