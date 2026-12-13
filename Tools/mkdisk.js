#!/usr/bin/env node
//
// Assemble a disk image from the rootfs image this project builds.
//
//   node Tools/mkdisk.js --rootfs a3-rootfs-alpine.img --name a3-alpine --out a3-disk-alpine.img
//   node Tools/mkdisk.js --rootfs a3-rootfs-uefi.img   --name a3-fnos  --data-mb 512 --out a3-disk-fnnas.img
//
// Layout (GPT, 1 MiB aligned):
//
//   p1  ext4  <name>       the root filesystem (a3-alpine / a3-debian / a3-fnos)
//   p2  ext4  data         only when --data-mb > 0: a data partition immediately
//                          after the rootfs, so the rootfs can be replaced
//                          without touching user data
//
// --esp <esp.img> prepends an EFI System Partition with rEFInd on it, which makes
// the result self-contained (it boots a PC as well as the phone). The card images
// this project ships do not use it: the phone's own ESP boots rEFInd and the card
// only carries the root filesystem.
//
// Why a disk image at all: a3-rootfs-*.img is a *filesystem* image - mkfs was run
// on a plain file, so it has no partition table - and writing that to a card
// leaves a partitionless "superfloppy" that a firmware expecting partitions will
// not boot. GPT (rather than MBR) because the partitions carry names, which is how
// they are told apart afterwards.
//
// No loop device and no root: the table is written by hand and the filesystem
// images are copied in with a seek.
//
'use strict';

const fs = require('fs');

const SECTOR = 512;
const ALIGN = 2048;                       // 1 MiB
const ENTRY_COUNT = 128;
const ENTRY_SIZE = 128;
const ENTRY_SECTORS = (ENTRY_COUNT * ENTRY_SIZE) / SECTOR;   // 32
const FIRST_USABLE = 2 + ENTRY_SECTORS;                       // 34

const GUID_LINUX = '0FC63DAF-8483-4772-8E79-3D69D8477DE4';
const GUID_ESP   = 'C12A7328-F81F-11D2-BA4B-00A0C93EC93B';

function usage(msg) {
  if (msg) console.error(msg);
  console.error('usage: mkdisk.js --rootfs <img> --name <partition-name> --out <disk.img> ' +
                '[--data-mb N] [--data-name data] [--esp esp.img] [--slack-mb N]');
  process.exit(1);
}

const args = {};
for (let i = 2; i < process.argv.length; i += 2) {
  const k = process.argv[i].replace(/^--/, '');
  if (process.argv[i + 1] === undefined) usage('missing value for ' + process.argv[i]);
  args[k] = process.argv[i + 1];
}
if (!args.rootfs || !args.out) usage();
if (!fs.existsSync(args.rootfs)) usage('not found: ' + args.rootfs);
if (args.esp && !fs.existsSync(args.esp)) usage('not found: ' + args.esp);

const rootName = args.name || 'a3-rootfs';
const dataMb = Number(args['data-mb'] || 0);
const dataName = args['data-name'] || 'data';
const slackMb = Number(args['slack-mb'] || 8);

// ---------------------------------------------------------------- GUID / CRC
function guidBytes(text) {
  const h = text.replace(/-/g, '');
  const b = Buffer.alloc(16);
  b.writeUInt32LE(parseInt(h.slice(0, 8), 16), 0);
  b.writeUInt16LE(parseInt(h.slice(8, 12), 16), 4);
  b.writeUInt16LE(parseInt(h.slice(12, 16), 16), 6);
  for (let i = 0; i < 8; i++) b[8 + i] = parseInt(h.slice(16 + i * 2, 18 + i * 2), 16);
  return b;
}
function randomGuid() {
  const b = require('crypto').randomBytes(16);
  b[6] = (b[6] & 0x0f) | 0x40;                 // version 4
  b[8] = (b[8] & 0x3f) | 0x80;                 // variant
  const h = b.toString('hex');
  return `${h.slice(0, 8)}-${h.slice(8, 12)}-${h.slice(12, 16)}-${h.slice(16, 20)}-${h.slice(20)}`.toUpperCase();
}
const CRC_TABLE = (() => {
  const t = new Int32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    t[n] = c;
  }
  return t;
})();
function crc32(buf) {
  let c = -1;
  for (let i = 0; i < buf.length; i++) c = CRC_TABLE[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
  return (c ^ -1) >>> 0;
}

// ---------------------------------------------------------------- layout
const sectors = (bytes) => Math.ceil(bytes / SECTOR);
const align = (n) => Math.ceil(n / ALIGN) * ALIGN;

const parts = [];
let cursor = ALIGN;
function addPart(file, sizeBytes, name, typeGuid, label) {
  const n = align(sectors(sizeBytes));
  parts.push({ file, start: cursor, sectors: n, name, typeGuid, label });
  cursor += n;
}
if (args.esp) addPart(args.esp, fs.statSync(args.esp).size, 'EFI System Partition', GUID_ESP, 'esp');
addPart(args.rootfs, fs.statSync(args.rootfs).size, rootName, GUID_LINUX, 'rootfs');
if (dataMb > 0) addPart(null, dataMb * 1024 * 1024, dataName, GUID_LINUX, 'data');

if (parts.length > ENTRY_COUNT) usage('too many partitions');
const totalSectors = cursor + Math.max(ALIGN, slackMb * 2048);
const totalBytes = totalSectors * SECTOR;
const lastUsable = totalSectors - FIRST_USABLE;

// ---------------------------------------------------------------- write table
const diskGuid = randomGuid();
const entries = Buffer.alloc(ENTRY_COUNT * ENTRY_SIZE);
parts.forEach((p, i) => {
  const o = i * ENTRY_SIZE;
  guidBytes(p.typeGuid).copy(entries, o);
  guidBytes(randomGuid()).copy(entries, o + 16);
  entries.writeBigUInt64LE(BigInt(p.start), o + 32);
  entries.writeBigUInt64LE(BigInt(p.start + p.sectors - 1), o + 40);
  entries.writeBigUInt64LE(0n, o + 48);
  const nm = Buffer.from(p.name, 'utf16le');
  nm.copy(entries, o + 56, 0, Math.min(nm.length, 72));
});
const entriesCrc = crc32(entries);

function header(current, backup, entriesLba) {
  const h = Buffer.alloc(SECTOR);
  h.write('EFI PART', 0, 'latin1');
  h.writeUInt32LE(0x00010000, 8);
  h.writeUInt32LE(92, 12);
  h.writeUInt32LE(0, 16);                        // CRC placeholder
  h.writeBigUInt64LE(BigInt(current), 24);
  h.writeBigUInt64LE(BigInt(backup), 32);
  h.writeBigUInt64LE(BigInt(FIRST_USABLE), 40);
  h.writeBigUInt64LE(BigInt(lastUsable), 48);
  guidBytes(diskGuid).copy(h, 56);
  h.writeBigUInt64LE(BigInt(entriesLba), 72);
  h.writeUInt32LE(ENTRY_COUNT, 80);
  h.writeUInt32LE(ENTRY_SIZE, 84);
  h.writeUInt32LE(entriesCrc, 88);
  h.writeUInt32LE(crc32(h.slice(0, 92)), 16);
  return h;
}

const pmbr = Buffer.alloc(SECTOR);
pmbr[446 + 4] = 0xee;                            // protective, type 0xEE
pmbr.writeUInt32LE(1, 446 + 8);
pmbr.writeUInt32LE(Math.min(totalSectors - 1, 0xffffffff), 446 + 12);
pmbr[510] = 0x55;
pmbr[511] = 0xaa;

const fd = fs.openSync(args.out, 'w');
fs.ftruncateSync(fd, totalBytes);
fs.writeSync(fd, pmbr, 0, SECTOR, 0);
fs.writeSync(fd, header(1, totalSectors - 1, 2), 0, SECTOR, SECTOR);
fs.writeSync(fd, entries, 0, entries.length, 2 * SECTOR);
const backupEntriesLba = totalSectors - 1 - ENTRY_SECTORS;
fs.writeSync(fd, entries, 0, entries.length, backupEntriesLba * SECTOR);
fs.writeSync(fd, header(totalSectors - 1, 1, backupEntriesLba), 0, SECTOR, (totalSectors - 1) * SECTOR);

function copyInto(file, sector) {
  const inFd = fs.openSync(file, 'r');
  const size = fs.statSync(file).size;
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

for (const p of parts) {
  if (p.file) { copyInto(p.file, p.start); continue; }
  // data partition: an empty ext4, built in a temporary file and copied in
  const tmp = args.out + '.' + p.label + '.tmp';
  const t = fs.openSync(tmp, 'w');
  fs.ftruncateSync(t, p.sectors * SECTOR);
  fs.closeSync(t);
  require('child_process').execFileSync('mke2fs',
    ['-q', '-t', 'ext4', '-F', '-L', p.name, tmp], { stdio: ['ignore', 'ignore', 'inherit'] });
  copyInto(tmp, p.start);
  try { fs.unlinkSync(tmp); } catch (e) { /* nothing to clean */ }
}
fs.closeSync(fd);

// ---------------------------------------------------------------- verify
function at(offset, len) {
  const b = Buffer.alloc(len);
  const f = fs.openSync(args.out, 'r');
  fs.readSync(f, b, 0, len, offset);
  fs.closeSync(f);
  return b;
}
const checks = [];
const h1 = at(SECTOR, 92);
const h1zero = Buffer.from(h1);
h1zero.writeUInt32LE(0, 16);
checks.push(['GPT header signature', h1.slice(0, 8).toString('latin1') === 'EFI PART']);
checks.push(['GPT header CRC valid', crc32(h1zero) === h1.readUInt32LE(16)]);
const ent = at(2 * SECTOR, ENTRY_COUNT * ENTRY_SIZE);
checks.push(['GPT entry array CRC valid', crc32(ent) === h1.readUInt32LE(88)]);
const h2 = at((totalSectors - 1) * SECTOR, 92);
const h2zero = Buffer.from(h2);
h2zero.writeUInt32LE(0, 16);
checks.push(['backup GPT header present', h2.slice(0, 8).toString('latin1') === 'EFI PART' &&
                                          crc32(h2zero) === h2.readUInt32LE(16)]);
const names = [];
for (let i = 0; i < parts.length; i++) {
  const o = i * ENTRY_SIZE;
  const raw = ent.slice(o + 56, o + 56 + 72);
  let s = '';
  for (let k = 0; k + 1 < raw.length; k += 2) {
    const c = raw.readUInt16LE(k);
    if (c === 0) break;
    s += String.fromCharCode(c);
  }
  names.push(s);
  const start = Number(ent.readBigUInt64LE(o + 32));
  checks.push([`p${i + 1} name is "${s}" and matches the layout`, s === parts[i].name && start === parts[i].start]);
}
checks.push(['p1 holds an ext4 filesystem',
             at(parts[0].start * SECTOR + 0x438, 2).readUInt16LE(0) === 0xef53]);
if (parts.length > 1) {
  checks.push(['p2 starts exactly where p1 ends', parts[1].start === parts[0].start + parts[0].sectors]);
  checks.push(['p2 holds an ext4 filesystem',
               at(parts[1].start * SECTOR + 0x438, 2).readUInt16LE(0) === 0xef53]);
}

let ok = true;
for (const [name, pass] of checks) {
  console.log((pass ? '  OK   ' : '  FAIL ') + name);
  if (!pass) ok = false;
}
console.log('');
console.log('disk image : ' + args.out);
console.log('size       : ' + (totalBytes / 1048576).toFixed(0) + ' MiB (' + totalSectors + ' sectors), GPT');
parts.forEach((p, i) => {
  console.log(`p${i + 1} ${p.label.padEnd(7)}: start sector ${p.start}, ` +
              `${(p.sectors * SECTOR / 1048576).toFixed(0)} MiB, name "${p.name}"` +
              (p.file ? ` <- ${p.file}` : ' (empty ext4)'));
});
process.exit(ok ? 0 : 1);
