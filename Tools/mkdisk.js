#!/usr/bin/env node
//
// Assemble a complete disk image from the two halves this project builds:
//
//   node Tools/mkdisk.js --esp esp.img --rootfs a3-rootfs-alpine.img --out a3-disk-alpine.img
//
// Layout (MBR, 1 MiB aligned):
//
//   p1  FAT32  type 0x0c  the ESP: rEFInd, its drivers and icons, the kernel,
//                         the device tree and refind_linux.conf
//   p2  ext4   type 0x83  the root filesystem
//   p3  ext4   type 0x83  a data partition, immediately after the rootfs, so the
//                         root filesystem can stay small and be replaced without
//                         touching user data
//
// Why this exists: esp.img and a3-rootfs-*.img are *filesystem* images - mkfs
// was run on a plain file, so neither carries a partition table. Writing one of
// those to a card with Rufus/dd leaves a partitionless "superfloppy", which the
// phone's firmware does not bind (PlatformTryEspLoader walks SimpleFileSystem
// handles, and those come from partitions). A disk image with a real table boots
// everywhere: the phone, a PC, and Rufus in DD mode.
//
// No loop mount and no root: the partition table is written by hand and the two
// filesystem images are copied into place with a seek.
//
'use strict';

const fs = require('fs');

function usage(msg) {
  if (msg) console.error(msg);
  console.error('usage: mkdisk.js --esp <esp.img> --rootfs <rootfs.img> --out <disk.img> [--data-mb N] [--slack-mb N] [--label NAME]');
  process.exit(1);
}

const args = {};
for (let i = 2; i < process.argv.length; i += 2) {
  const k = process.argv[i].replace(/^--/, '');
  if (!process.argv[i + 1]) usage('missing value for ' + process.argv[i]);
  args[k] = process.argv[i + 1];
}
if (!args.esp || !args.rootfs || !args.out) usage();
for (const f of [args.esp, args.rootfs]) {
  if (!fs.existsSync(f)) usage('not found: ' + f);
}

const SECTOR = 512;
const ALIGN = 2048;                       // 1 MiB
const slackMb = Number(args.slackMb || args['slack-mb'] || 8);
const label = (args.label || 'A3DISK').slice(0, 11);

const espSize = fs.statSync(args.esp).size;
const rootSize = fs.statSync(args.rootfs).size;
const sectors = (bytes) => Math.ceil(bytes / SECTOR);
const align = (n) => Math.ceil(n / ALIGN) * ALIGN;

const p1Start = ALIGN;
const p1Sectors = align(sectors(espSize));
const p2Start = p1Start + p1Sectors;
const p2Sectors = align(sectors(rootSize));
const dataMb = Number(args['data-mb'] || args.dataMb || 0);   // 0 = no data partition
const p3Start = p2Start + p2Sectors;
const p3Sectors = dataMb > 0 ? align(dataMb * 2048) : 0;
const totalSectors = p3Start + p3Sectors + Math.max(ALIGN, slackMb * 2048);
const totalBytes = totalSectors * SECTOR;

// CHS for the partition entries. Everything modern uses the LBA fields, but a
// few tools still read CHS, so compute something sane (255 heads, 63 sectors).
function chs(lba) {
  const c = Math.floor(lba / (255 * 63));
  const h = Math.floor(lba / 63) % 255;
  const s = (lba % 63) + 1;
  if (c > 1023) return Buffer.from([0xfe, 0xff, 0xff]);
  return Buffer.from([h & 0xff, ((s & 0x3f) | ((c >> 2) & 0xc0)) & 0xff, c & 0xff]);
}

function entry({ boot, type, start, sectors: n, id }) {
  const e = Buffer.alloc(16);
  e[0] = boot ? 0x80 : 0x00;
  chs(start).copy(e, 1);
  e[4] = type;
  chs(start + n - 1).copy(e, 5);
  e.writeUInt32LE(start, 8);
  e.writeUInt32LE(n, 12);
  return e;
}

const mbr = Buffer.alloc(SECTOR);
entry({ boot: true, type: 0x0c, start: p1Start, sectors: p1Sectors }).copy(mbr, 446);
entry({ boot: false, type: 0x83, start: p2Start, sectors: p2Sectors }).copy(mbr, 462);
if (p3Sectors > 0) {
  entry({ boot: false, type: 0x83, start: p3Start, sectors: p3Sectors }).copy(mbr, 478);
}
mbr[510] = 0x55;
mbr[511] = 0xaa;

// Sparse output: the image is mostly holes and the CI artifact is gzipped anyway.
const fd = fs.openSync(args.out, 'w');
fs.ftruncateSync(fd, totalBytes);
fs.writeSync(fd, mbr, 0, SECTOR, 0);

function copyInto(src, sector) {
  const inFd = fs.openSync(src, 'r');
  const size = fs.statSync(src).size;
  const buf = Buffer.allocUnsafe(4 * 1024 * 1024);
  let off = 0;
  let pos = sector * SECTOR;
  while (off < size) {
    const n = fs.readSync(inFd, buf, 0, Math.min(buf.length, size - off), off);
    if (n <= 0) break;
    fs.writeSync(fd, buf, 0, n, pos);
    off += n;
    pos += n;
  }
  fs.closeSync(inFd);
}
copyInto(args.esp, p1Start);
copyInto(args.rootfs, p2Start);

// p3 is an empty ext4: build it in a temporary file and copy it into place, which
// avoids depending on mke2fs -E offset support and keeps the write path identical
// to the other two partitions. Skipped entirely when --data-mb is 0.
const dataImg = args.out + '.data.tmp';
fs.closeSync(fd);
if (p3Sectors > 0) try {
  const dfd = fs.openSync(dataImg, 'w');
  fs.ftruncateSync(dfd, p3Sectors * SECTOR);
  fs.closeSync(dfd);
  const { execFileSync } = require('child_process');
  execFileSync('mke2fs', ['-q', '-t', 'ext4', '-F', '-L', 'a3-data', dataImg],
               { stdio: ['ignore', 'ignore', 'inherit'] });
  const wfd = fs.openSync(args.out, 'r+');
  const rfd = fs.openSync(dataImg, 'r');
  const buf = Buffer.allocUnsafe(4 * 1024 * 1024);
  let off = 0;
  const size = fs.statSync(dataImg).size;
  let pos = p3Start * SECTOR;
  while (off < size) {
    const n = fs.readSync(rfd, buf, 0, Math.min(buf.length, size - off), off);
    if (n <= 0) break;
    fs.writeSync(wfd, buf, 0, n, pos);
    off += n;
    pos += n;
  }
  fs.closeSync(rfd);
  fs.closeSync(wfd);
} finally {
  try { fs.unlinkSync(dataImg); } catch (e) { /* nothing to clean */ }
}
const fd2 = fs.openSync(args.out, 'r');
fs.closeSync(fd2);

// Verify what was just written by reading it back out of the image.
function at(offset, len) {
  const b = Buffer.alloc(len);
  const f = fs.openSync(args.out, 'r');
  fs.readSync(f, b, 0, len, offset);
  fs.closeSync(f);
  return b;
}
const checks = [];
const mbrBack = at(0, SECTOR);
checks.push(['MBR signature 55AA', mbrBack[510] === 0x55 && mbrBack[511] === 0xaa]);
checks.push(['p1 type 0x0c (FAT32 LBA)', mbrBack[446 + 4] === 0x0c]);
checks.push(['p2 type 0x83 (Linux)', mbrBack[462 + 4] === 0x83]);

const fat = at(p1Start * SECTOR, 512);
// The BPB carries a printable filesystem type: "FAT32   " at 0x52, or
// "FAT16   " / "FAT     " at 0x36. mkfs.fat always writes one of them.
checks.push(['p1 holds a FAT filesystem',
             fat.slice(0x52, 0x57).toString('latin1') === 'FAT32' ||
             fat.slice(0x36, 0x3b).toString('latin1') === 'FAT16' ||
             fat.slice(0x36, 0x39).toString('latin1') === 'FAT']);

const ext = at(p2Start * SECTOR + 0x438, 2);
checks.push(['p2 holds an ext4 filesystem', ext.readUInt16LE(0) === 0xef53]);
if (p3Sectors > 0) {
  const ext3 = at(p3Start * SECTOR + 0x438, 2);
  checks.push(['p3 holds an ext4 filesystem', ext3.readUInt16LE(0) === 0xef53]);
  checks.push(['p3 starts right after p2', p3Start === p2Start + p2Sectors]);
}

let ok = true;
for (const [name, pass] of checks) {
  console.log((pass ? '  OK   ' : '  FAIL ') + name);
  if (!pass) ok = false;
}

console.log('');
console.log('disk image : ' + args.out);
console.log('size       : ' + (totalBytes / 1048576).toFixed(0) + ' MiB (' + totalSectors + ' sectors)');
console.log('p1  FAT32  : start sector ' + p1Start + ', ' + (p1Sectors * SECTOR / 1048576).toFixed(0) +
            ' MiB <- ' + args.esp + ' (' + (espSize / 1048576).toFixed(0) + ' MiB)');
console.log('p2  ext4   : start sector ' + p2Start + ', ' + (p2Sectors * SECTOR / 1048576).toFixed(0) +
            ' MiB <- ' + args.rootfs + ' (' + (rootSize / 1048576).toFixed(0) + ' MiB)');
if (p3Sectors > 0) {
  console.log('p3  ext4   : start sector ' + p3Start + ', ' + (p3Sectors * SECTOR / 1048576).toFixed(0) +
              ' MiB (data, label a3-data)');
}
console.log('spare      : ' + (Math.max(ALIGN, slackMb * 2048) * SECTOR / 1048576).toFixed(0) + ' MiB unpartitioned at the end');
process.exit(ok ? 0 : 1);
