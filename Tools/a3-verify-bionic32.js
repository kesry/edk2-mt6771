#!/usr/bin/env node
/*
 * a3-verify-bionic32.js - prove that the /opt/bionic tree is self-contained.
 *
 * The 32-bit vendor codec stack is unpacked into /opt/bionic and run through
 * /system/bin/linker inside a chroot. Anything the bionic linker cannot find at
 * load time is a failure, and a half-resolved graph shows up as a SIGSEGV inside
 * the linker rather than as a friendly message. This check answers the question
 * statically, with no device and no readelf:
 *
 *   1. every DT_NEEDED of every shipped library resolves inside the tree
 *      (or is provided by the powerhalwrap stub);
 *   2. every undefined, non-weak dynamic symbol of every shipped library is
 *      defined by some other shipped library (or by the stub);
 *   3. none of the HIDL / binder / OMX libraries that the stub replaced are
 *      present (if one sneaks back in, the tarball regressed);
 *   4. libvcodecdrv.so's own closure is reported explicitly, because that is the
 *      library the harness dlopens.
 *
 * Usage:
 *   node Tools/a3-verify-bionic32.js --dir /tmp/bionic32
 *   node Tools/a3-verify-bionic32.js --dir out --stub out-tools/libpowerhalwrap_vendor.so
 *
 * Options:
 *   --dir <d>        tree root (contains system/lib, system/bin, vendor/lib)
 *   --dir <d>:<d2>   extra library directories to consider (repeatable)
 *   --stub <f>       stub library (.so) or its source (.c). Default: the built
 *                    out-tools/libpowerhalwrap_vendor.so if it exists, else
 *                    Tools/a3-vcodec-32/powerhalwrap-stub.c (exports parsed
 *                    from the source - the CI runs this before the build too).
 *   --no-stub        do not model a stub at all: require the real
 *                    libpowerhalwrap_vendor.so to be in the tree
 *   --quiet          only print the summary line
 *   exit 0 = tree is closed, 1 = something is missing.
 */
"use strict";
const fs = require("fs");
const path = require("path");
const elf = require(path.join(__dirname, "a3-elf32-dyn.js"));

const HERE = __dirname;

/* Libraries that MUST NOT be in the tree: the HIDL/binder power chain that the
 * no-op libpowerhalwrap stub replaces, plus the OMX/gralloc stack that cannot
 * work without it and is not needed by the DRV-level harness. Names are matched
 * as basenames, with @ handled literally. */
const FORBIDDEN = [
	// replaced by our stub
	"libpowerhalwrap_vendor.so",
	// the power HIDL chain the stub removes
	"libhidlbase.so", "libhidltransport.so", "libhwbinder.so",
	"libbinderthreadstate.so", "libbinder.so",
	"android.hardware.power@1.0.so", "android.hardware.power@1.1.so",
	"android.hardware.power@1.2.so",
	"vendor.mediatek.hardware.power@2.0.so",
	"vendor.mediatek.hardware.power@2.1.so",
	"vendor.mediatek.hardware.mtkpower@1.0.so",
	// pulled in only by that chain
	"libprotobuf-cpp-lite.so", "libstagefright_omx.so", "libmedia_omx.so",
	// OMX / graphics stack: needs HIDL + a live gralloc, unusable in the chroot
	"libMtkOmxCore.so", "libMtkOmxVdecEx.so", "libdpframework.so",
	"libged.so", "libgralloc_extra.so", "libmhalImageCodec.so",
	"libui.so", "libhardware.so",
];

function usage() {
	console.error("usage: a3-verify-bionic32.js --dir <tree> [--stub <so|c>] [--no-stub] [--quiet]");
	process.exit(2);
}

function parseArgs(argv) {
	const o = { dirs: [], stub: null, noStub: false, quiet: false };
	for (let i = 0; i < argv.length; i++) {
		const a = argv[i];
		if (a === "--dir") o.dirs.push(...argv[++i].split(":"));
		else if (a === "--stub") o.stub = argv[++i];
		else if (a === "--no-stub") o.noStub = true;
		else if (a === "--quiet") o.quiet = true;
		else usage();
	}
	if (!o.dirs.length) usage();
	return o;
}

/* Stub symbol set: parse the built .so if we have one, otherwise trust the
 * source. Parsing the source is weaker, but it is what makes this check runnable
 * on a machine with no cross compiler. */
function stubSymbols(opt) {
	let file = opt.stub;
	if (!file) {
		const built = path.join(HERE, "..", "out-tools", "libpowerhalwrap_vendor.so");
		file = fs.existsSync(built) ? built : path.join(HERE, "a3-vcodec-32", "powerhalwrap-stub.c");
	}
	if (!fs.existsSync(file)) {
		return { names: [], source: null, error: "stub not found: " + file };
	}
	const buf = fs.readFileSync(file);
	if (buf[0] === 0x7f && buf[1] === 0x45) {
		const e = elf.readElf(file);
		const names = elf.dynsyms(e).list.filter((s) => !s.undef).map((s) => s.name);
		return { names, source: file, kind: "elf" };
	}
	const txt = buf.toString("utf8");
	const names = [];
	// Only the exported definitions: "A3_EXPORT <type...> Name(" lines. Matching
	// every "identifier(" would also pick up macro invocations and comments.
	const re = /^A3_EXPORT[^;()]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(/gm;
	let m;
	while ((m = re.exec(txt))) names.push(m[1]);
	return { names: [...new Set(names)], source: file, kind: "source" };
}

function main(argv) {
	const opt = parseArgs(argv);
	const stub = opt.noStub ? { names: [], source: null, kind: "none" } : stubSymbols(opt);
	if (stub.error) {
		console.error("verify: " + stub.error);
		return 2;
	}
	const stubDir = opt.noStub ? null : "vendor/lib";
	const stubName = "libpowerhalwrap_vendor.so";

	// collect libraries
	const libs = new Map(); // basename -> {path, elf}
	const all = [];
	for (const d of opt.dirs) {
		const abs = path.resolve(d);
		if (!fs.existsSync(abs)) { console.error("verify: no such directory: " + d); return 2; }
		all.push(path.join(abs, "system/lib"), path.join(abs, "vendor/lib"), abs);
	}
	for (const d of all) {
		if (!fs.existsSync(d) || !fs.statSync(d).isDirectory()) continue;
		for (const f of fs.readdirSync(d)) {
			const p = path.join(d, f);
			if (!f.endsWith(".so") || !fs.statSync(p).isFile()) continue;
			const base = f;
			if (libs.has(base)) continue;
			let e;
			try { e = elf.readElf(p); } catch (err) {
				console.log("  BAD ELF: " + p + " (" + err.message + ")");
				continue;
			}
			libs.set(base, { path: p, elf: e });
		}
	}
	if (!libs.size) { console.error("verify: no ELF32 libraries found under " + opt.dirs.join(":")); return 2; }

	// Executables in system/bin are not part of the library graph, but a stray
	// 32-bit binary with DT_NEEDED on a library this tree no longer carries is a
	// trap for whoever runs it next (that is how the vtservice_hidl canary ended
	// up unrunnable). 64-bit binaries are ignored.
	const bins = [];
	for (const d of all) {
		const p = path.join(d, "system/bin");
		if (!fs.existsSync(p)) continue;
		for (const f of fs.readdirSync(p)) {
			const fp = path.join(p, f);
			if (!fs.statSync(fp).isFile()) continue;
			let e;
			try { e = elf.readElf(fp); } catch (err) { continue; }
			bins.push({ name: "system/bin/" + f, elf: e });
		}
	}

	const problems = [];
	const stubProvided = new Set(stub.names);
	const stubDirSeen = new Set();

	// 1. forbidden libraries
	const forbidden = [...libs.keys()].filter((n) => FORBIDDEN.includes(n));
	if (forbidden.length) {
		for (const n of forbidden.sort()) {
			if (n === stubName) continue; // allowed only as our stub, checked below
			problems.push("forbidden library present: " + n);
		}
	}
	// 2. our stub, if present, must really be the stub
	if (libs.has(stubName)) {
		const e = libs.get(stubName).elf;
		const have = new Set(elf.dynsyms(e).list.filter((s) => !s.undef).map((s) => s.name));
		const missing = [...stubProvided].filter((n) => !have.has(n));
		const isStub = have.has("a3_powerhalwrap_stub_id");
		if (missing.length) problems.push("stub " + stubName + " is missing exports: " + missing.join(","));
		if (!isStub) {
			problems.push("vendor/lib/" + stubName + " looks like the REAL vendor library " +
			              "(no a3_powerhalwrap_stub_id marker); replace it with the no-op stub");
		}
	}

	// 3. DT_NEEDED closure over every shipped library
	const missingNeeded = [];
	for (const [name, { elf: e }] of [...libs].sort()) {
		for (const dep of elf.needed(e)) {
			if (libs.has(dep)) continue;
			if (dep === stubName && stubProvided.size) { stubDirSeen.add(dep); continue; }
			missingNeeded.push(name + " -> " + dep);
		}
	}
	for (const m of missingNeeded) problems.push("missing DT_NEEDED: " + m);

	// 4. check every library's own closure: for each of them the DT_NEEDED graph
	//    below it must provide every undefined, non-weak symbol. Doing this per
	//    library (not just for libvcodecdrv) catches a decoder that would only
	//    fail later, when the harness dlopen()s it by absolute path.
	const symsOf = new Map(); // basename -> {defined:Set, undef:[sym]}
	for (const [name, { elf: e }] of libs) {
		const defined = new Set(), undef = [];
		for (const s of elf.dynsyms(e).list) {
			if (s.undef) undef.push(s);
			else defined.add(s.name);
		}
		symsOf.set(name, { defined, undef });
	}
	const closureOf = (root) => {
		const c = { resolved: [], missing: [], unresolved: [] };
		const queue = [root], seen = new Set();
		while (queue.length) {
			const n = queue.shift();
			if (seen.has(n)) continue;
			seen.add(n);
			if (!libs.has(n)) {
				if (n === stubName && stubProvided.size) continue;
				c.missing.push(n);
				continue;
			}
			c.resolved.push(n);
			for (const d of elf.needed(libs.get(n).elf)) queue.push(d);
		}
		const provided = new Set();
		for (const n of c.resolved) for (const s of symsOf.get(n).defined) provided.add(s);
		for (const n of c.resolved) {
			for (const s of symsOf.get(n).undef) {
				if (s.bind === "WEAK") continue;
				if (provided.has(s.name) || stubProvided.has(s.name)) continue;
				c.unresolved.push(s.name + "  <- " + n);
			}
		}
		c.unresolved = [...new Set(c.unresolved)];
		return c;
	};
	const perLib = new Map();
	for (const name of [...libs.keys()].sort()) perLib.set(name, closureOf(name));
	for (const [name, c] of perLib) {
		for (const m of c.missing) problems.push("missing DT_NEEDED: " + name + " -> " + m);
		for (const u of c.unresolved) problems.push("unresolved symbol in closure of " + name + ": " + u);
	}
	for (const b of bins) {
		for (const dep of elf.needed(b.elf)) {
			if (libs.has(dep)) continue;
			if (dep === stubName && stubProvided.size) continue;
			problems.push("missing DT_NEEDED: " + b.name + " -> " + dep);
		}
	}

	// 5. which symbols the stub is carrying, and the closure the harness uses
	const resolvedByStub = new Set();
	{
		const providedInTree = new Set();
		for (const [, s] of symsOf) for (const d of s.defined) providedInTree.add(d);
		for (const [, s] of symsOf) {
			for (const u of s.undef) {
				if (u.bind === "WEAK" || providedInTree.has(u.name)) continue;
				if (stubProvided.has(u.name)) resolvedByStub.add(u.name);
			}
		}
	}
	const roots = ["libvcodecdrv.so"].filter((r) => libs.has(r));
	const closure = roots.length ? closureOf(roots[0]) : { resolved: [], missing: [] };

	if (!opt.quiet) {
		console.log("== tree: " + opt.dirs.join(":"));
		console.log("== libraries: " + libs.size +
		            "  (system/lib " + (fs.existsSync(path.join(path.resolve(opt.dirs[0]), "system/lib"))
		              ? fs.readdirSync(path.join(path.resolve(opt.dirs[0]), "system/lib")).filter((f) => f.endsWith(".so")).length : 0) +
		            ", vendor/lib " + (fs.existsSync(path.join(path.resolve(opt.dirs[0]), "vendor/lib"))
		              ? fs.readdirSync(path.join(path.resolve(opt.dirs[0]), "vendor/lib")).filter((f) => f.endsWith(".so")).length : 0) + ")");
		if (bins.length) console.log("== 32-bit executables: " + bins.map((b) => b.name).join(" "));
		console.log("== stub: " + (stub.source ? path.relative(process.cwd(), stub.source) + " (" + stub.kind + ", " +
		            stubProvided.size + " exports)" : "not modelled (--no-stub)"));
		if (stubProvided.size) console.log("   exports: " + [...stubProvided].sort().join(" "));
		if (resolvedByStub.size) console.log("== symbols satisfied by the stub (" + resolvedByStub.size + "): " + [...resolvedByStub].sort().join(" "));
		if (roots.length) {
			console.log("== closure(" + roots.join(",") + "): " + closure.resolved.length + " libraries");
			for (const r of [...closure.resolved].sort()) {
				const nd = elf.needed(libs.get(r).elf);
				console.log("   " + r.padEnd(34) + (nd.length ? "-> " + nd.join(" ") : ""));
			}
		}
		const uniqPrint = [...new Set(problems)];
		if (uniqPrint.length) {
			console.log("== PROBLEMS (" + uniqPrint.length + ")");
			for (const p of uniqPrint.sort()) console.log("   " + p);
		}
	}
	const uniq = [...new Set(problems)];
	console.log("== " + (uniq.length ? "NOT CLOSED" : "CLOSED") + ": " + libs.size + " libs, " +
	            uniq.length + " problem(s)");
	return uniq.length ? 1 : 0;
}

if (require.main === module) process.exit(main(process.argv.slice(2)) || 0);
module.exports = { FORBIDDEN };
