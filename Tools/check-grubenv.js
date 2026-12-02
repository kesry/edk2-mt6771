/* Validate the grubenv that Tools/mkesp.sh writes and the one a3-try.sh rewrites.
 * GRUB's save_env requires:
 *   - the file to start with the "# GRUB Environment Block\n" signature
 *     (grub-core/lib/envblk.c: grub_envblk_open)
 *   - the file to occupy exactly its own size on disk
 *     (grub-core/commands/loadenv.c: check_blocklists, total_length == file size)
 */
const fs=require("fs");
const SIG="# GRUB Environment Block\n";

// reproduce what mkesp.sh does
let buf = SIG + "a3trial=0\n";
while (buf.length < 4096) buf += "#";
fs.writeFileSync("/tmp/grubenv.mkesp", buf);

// reproduce what a3-try.sh does, starting from the mkesp seed, setting a3trial=1
const lines = buf.split("\n").filter(l => l && !l.startsWith("#") && l.trim() !== "" && !l.startsWith("a3trial="));
let out = SIG + lines.map(l => l + "\n").join("") + "a3trial=1\n";
while (out.length < buf.length) out += "#";
fs.writeFileSync("/tmp/grubenv.armed", out);

let fail = 0;
const ck = (w, ok, d) => { if (!ok) fail++; console.log((ok ? "  OK   " : "  FAIL ") + w + (d ? "   " + d : "")); };

for (const f of ["/tmp/grubenv.mkesp", "/tmp/grubenv.armed"]) {
  const b = fs.readFileSync(f);
  const t = b.toString("latin1");
  console.log("== " + f + "  " + b.length + " bytes");
  ck("starts with the envblk signature", t.startsWith(SIG));
  ck("size is exactly one 4096-byte cluster", b.length === 4096, b.length + " != 4096");
  ck("no stray NUL bytes", b.indexOf(0) < 0);
  const m = t.match(/a3trial=(\d+)/);
  ck("carries a3trial", !!m, m ? m[1] : "absent");
  const tail = t.slice(SIG.length);
  ck("body is entries then '#' padding",
     /^([^\n#][^\n]*\n)*#*$/.test(tail), JSON.stringify(tail.slice(0, 40)));
}

console.log(fail === 0 ? "\nGRUBENV OK" : "\n" + fail + " PROBLEM(S)");
process.exit(fail ? 1 : 0);
