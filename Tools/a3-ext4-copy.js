#!/usr/bin/env node
// extract files out of a raw image using all-files.txt style manifest entries
// usage: node extract.js <image> <size> <offsetHex> <out>
const fs=require('fs');
const [img,size,off,out]=process.argv.slice(2);
const fd=fs.openSync(img,'r');
const n=parseInt(size,10), o=parseInt(off,16);
const b=Buffer.alloc(n);
fs.readSync(fd,b,0,n,o);
fs.writeFileSync(out,b);
fs.closeSync(fd);
console.log(`${out} ${n} bytes from ${img}+0x${o.toString(16)}`);
