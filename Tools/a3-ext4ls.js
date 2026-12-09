#!/usr/bin/env node
/*
 * Minimal read-only ext4 walker — no root, no mount, no debugfs.
 *
 * Implements just enough of ext4 to list files by name and report where their
 * data lives in the image:
 *   - superblock (offset 1024) -> block size, inode size, inodes/group,
 *     blocks/group, first_data_block, feature flags
 *   - group descriptors (32 or 64 bytes) -> inode table block per group
 *   - inode -> mode/size/i_block[]
 *   - extent tree (magic 0xF30A), both leaf and index nodes, incl. uninit
 *   - linear directory entries (inode, rec_len, name_len, file_type, name)
 *
 * Usage:
 *   node ext4ls.js <image> [--grep REGEX] [--dir /path] [--verbose]
 *
 * Prints: mode uid gid size block0 path
 * where block0 is the first physical data block (block0 * blocksize = byte
 * offset of the first data block inside the image).
 */
'use strict';
const fs = require('fs');

const EXT4_SUPER_MAGIC = 0xef53;
const EXT4_EXT_MAGIC = 0xf30a;

function main() {
  const argv = process.argv.slice(2);
  const imgPath = argv[0];
  if (!imgPath) { console.error('usage: ext4ls.js <image> [--grep RE] [--dir /path] [--verbose]'); process.exit(2); }
  let grepRe = null, startDir = '/', verbose = false;
  for (let i = 1; i < argv.length; i++) {
    if (argv[i] === '--grep') grepRe = new RegExp(argv[++i], 'i');
    else if (argv[i] === '--dir') startDir = argv[++i];
    else if (argv[i] === '--verbose') verbose = true;
  }

  const fd = fs.openSync(imgPath, 'r');
  const fileSize = fs.fstatSync(fd).size;

  const rd = (off, len) => {
    if (off + len > fileSize) len = fileSize - off;
    const b = Buffer.allocUnsafe(Math.max(len, 0));
    if (len > 0) fs.readSync(fd, b, 0, len, off);
    return b;
  };

  // ---- superblock ------------------------------------------------------
  const sb = rd(1024, 1024);
  if (sb.readUInt16LE(56) !== EXT4_SUPER_MAGIC) throw new Error('not an ext2/3/4 filesystem');
  const s_log_block_size = sb.readUInt32LE(0x18);
  const BLOCK_SIZE = 1024 << s_log_block_size;
  const s_blocks_per_group = sb.readUInt32LE(0x20);
  const s_inodes_per_group = sb.readUInt32LE(0x28);
  const s_magic_off = 0x38;
  const s_inode_size = sb.readUInt16LE(0x58) || 128;
  const s_feature_incompat = sb.readUInt32LE(0x60);
  const s_first_data_block = sb.readUInt32LE(0x14);
  const s_inodes_count = sb.readUInt32LE(0x00);
  const s_desc_size = (s_feature_incompat & 0x80) ? (sb.readUInt16LE(0xfe) || 64) : 32; // 64BIT
  const s_rev_level = sb.readUInt32LE(0x4c);
  const ngroups = Math.ceil(s_inodes_count / s_inodes_per_group);

  if (verbose) {
    console.error(`block_size=${BLOCK_SIZE} inode_size=${s_inode_size} desc_size=${s_desc_size}`);
    console.error(`inodes=${s_inodes_count} inodes/group=${s_inodes_per_group} groups=${ngroups}`);
    console.error(`first_data_block=${s_first_data_block} incompat=0x${s_feature_incompat.toString(16)} rev=${s_rev_level}`);
  }

  // ---- group descriptors ----------------------------------------------
  // gdt starts in the block after the superblock; with 1k blocks the
  // superblock occupies block 1, otherwise it lives inside block 0.
  const gdtBlock = s_first_data_block + 1;
  const gdtOff = gdtBlock * BLOCK_SIZE;
  const gdt = rd(gdtOff, ngroups * s_desc_size + 64);

  const inodeTableBlock = (g) => {
    const o = g * s_desc_size;
    // bg_inode_table_lo at 0x08, bg_inode_table_hi at 0x28 (64-bit descriptors)
    const lo = gdt.readUInt32LE(o + 0x08);
    const hi = s_desc_size >= 64 ? gdt.readUInt16LE(o + 0x28) : 0;
    return lo | (hi << 32);
  };

  // ---- inode -----------------------------------------------------------
  const inodeOffset = (ino) => {
    const g = Math.floor((ino - 1) / s_inodes_per_group);
    const idx = (ino - 1) % s_inodes_per_group;
    return inodeTableBlock(g) * BLOCK_SIZE + idx * s_inode_size;
  };

  const readInode = (ino) => {
    const b = rd(inodeOffset(ino), s_inode_size);
    return {
      ino,
      mode: b.readUInt16LE(0x00),
      uid: b.readUInt16LE(0x02),
      gid: b.readUInt16LE(0x18),
      size: b.readUInt32LE(0x04) + (b.readUInt32LE(0x6c) * 2 ** 32), // i_size_high
      flags: b.readUInt32LE(0x20),
      block: b.subarray(0x28, 0x28 + 60), // i_block[15]
    };
  };

  const isDir = (i) => (i.mode & 0xf000) === 0x4000;
  const isReg = (i) => (i.mode & 0xf000) === 0x8000;
  const isSymlink = (i) => (i.mode & 0xf000) === 0xa000;

  // ---- extent tree -----------------------------------------------------
  // Returns [{logical, phys, len, uninit}] in file-block units.
  const extents = (node, out) => {
    if (node.length < 12) return out;
    if (node.readUInt16LE(0) !== EXT4_EXT_MAGIC) return out; // not an extent node
    const entries = node.readUInt16LE(2);
    const depth = node.readUInt16LE(6);
    for (let i = 0; i < entries; i++) {
      const o = 12 + i * 12;
      if (o + 12 > node.length) break;
      const ee_block = node.readUInt32LE(o);
      if (depth === 0) {
        const ee_len_raw = node.readUInt16LE(o + 4);
        const uninit = ee_len_raw > 32768;
        const len = uninit ? ee_len_raw - 32768 : ee_len_raw;
        const phys_hi = node.readUInt16LE(o + 6);
        const phys_lo = node.readUInt32LE(o + 8);
        out.push({ logical: ee_block, phys: phys_lo + phys_hi * 2 ** 32, len, uninit });
      } else {
        const leaf_lo = node.readUInt32LE(o + 4);
        const leaf_hi = node.readUInt16LE(o + 8);
        const child = rd((leaf_lo + leaf_hi * 2 ** 32) * BLOCK_SIZE, BLOCK_SIZE);
        extents(child, out);
      }
    }
    return out;
  };

  const fileExtents = (inode) => {
    const out = [];
    if (!(s_feature_incompat & 0x40)) return out; // no EXTENTS flag: unsupported here
    extents(inode.block, out);
    out.sort((a, b) => a.logical - b.logical);
    return out;
  };

  // ---- directory entries ----------------------------------------------
  const dirEntries = (inode) => {
    const res = [];
    const exts = fileExtents(inode);
    for (const e of exts) {
      if (e.uninit) continue;
      const data = rd(e.phys * BLOCK_SIZE, e.len * BLOCK_SIZE);
      let p = 0;
      while (p + 8 <= data.length) {
        const ino = data.readUInt32LE(p);
        const rec_len = data.readUInt16LE(p + 4);
        const name_len = data.readUInt8(p + 6);
        if (rec_len < 8 || p + rec_len > data.length) break;
        if (ino !== 0 && name_len > 0 && name_len <= rec_len - 8) {
          res.push({ ino, name: data.subarray(p + 8, p + 8 + name_len).toString('utf8') });
        }
        p += rec_len;
      }
    }
    return res;
  };

  // ---- symlink target --------------------------------------------------
  const readSymlink = (inode) => {
    if (inode.size < 60 && !(s_feature_incompat & 0x40)) {
      return inode.block.subarray(0, inode.size).toString('utf8');
    }
    const exts = fileExtents(inode);
    if (!exts.length) return inode.block.subarray(0, Math.min(inode.size, 60)).toString('utf8');
    const e = exts[0];
    return rd(e.phys * BLOCK_SIZE, Math.min(inode.size, 4096)).toString('utf8');
  };

  // ---- walk ------------------------------------------------------------
  let files = 0, dirs = 0, printed = 0;
  const stack = [{ ino: 2, path: '' }];
  const seen = new Set();
  const outLines = [];

  while (stack.length) {
    const { ino, path } = stack.pop();
    if (seen.has(ino)) continue;
    seen.add(ino);
    const inode = readInode(ino);
    let entries;
    try { entries = dirEntries(inode); } catch (e) { continue; }
    for (const ent of entries) {
      if (ent.name === '.' || ent.name === '..') continue;
      const full = path + '/' + ent.name;
      let child;
      try { child = readInode(ent.ino); } catch (e) { continue; }
      if (isDir(child)) {
        dirs++;
        stack.push({ ino: ent.ino, path: full });
      } else {
        files++;
        let kind = 'file';
        if (isSymlink(child)) kind = 'link';
        let where = '';
        if (isReg(child)) {
          const exts = fileExtents(child);
          if (exts.length) where = exts[0].phys * BLOCK_SIZE;
          else where = inodeOffset(ent.ino); // inline / empty
        }
        const rec = {
          path: full, kind, size: child.size, mode: child.mode,
          ino: ent.ino, offset: where, extents: isReg(child) ? fileExtents(child).length : 0,
        };
        if (isSymlink(child)) rec.target = readSymlink(child);
        if (!grepRe || grepRe.test(full)) {
          printed++;
          const modeStr = (child.mode & 0xfff).toString(8).padStart(4, '0');
          outLines.push(
            `${rec.kind.padEnd(4)} ${modeStr} ${String(child.size).padStart(10)} ` +
            `off=0x${(typeof where === 'number' ? where : 0).toString(16).padStart(9, '0')} ` +
            `ext=${rec.extents} ${full}${rec.target ? ' -> ' + rec.target : ''}`);
        }
      }
    }
  }

  outLines.sort();
  console.log(outLines.join('\n'));
  console.error(`\n# ${files} files, ${dirs} dirs scanned; ${printed} printed`);
  fs.closeSync(fd);
}

main();
