/* Static checker for the rEFInd variant of Tools/mkesp.sh.
 *
 * The rEFInd image is the one image whose failure mode is "the phone shows a
 * menu and nothing else", and it is not exercised by a normal build, so the
 * invariants that make it bootable are checked here instead:
 *
 *   1. the refind.conf heredoc exists and has the global tokens we rely on
 *      (timeout, default_selection, use_nvram false, scanfor,
 *       scan_all_linux_kernels false, dont_scan_files ... grubaa64.efi)
 *   1b. the display mode is the one we mean: graphics by default, with
 *      "textonly" only when REFIND_TEXTONLY=1, and the icons/ directory -
 *      which is what actually selects graphics mode - installed next to the
 *      binary.  The graphics knobs that are deliberately left at their
 *      upstream defaults (banner, resolution, icons_dir) must stay unset.
 *   2. every menuentry in it has a loader and a unique title
 *   2b. the five entries are the five we mean: rootfs kernel, ESP rollback
 *      kernel, microSD template, and the two power applications (reboot /
 *      shutdown).  The last two are EFI applications, not rEFInd's second-row
 *      tools, because the volume keys only send Left/Right and the tool row can
 *      only be reached with Up/Down - so if they ever move back to the tools the
 *      menu silently loses the only way to reboot or power off from it.
 *   3. the kernel command lines are verbatim copies of the GRUB ones in the
 *      same script (they must not drift: A and A1 already share this rule)
 *   4. dtb= paths are consistent with the volume the kernel is loaded from
 *      (the EFI stub resolves dtb= on the kernel's own filesystem, not on the
 *       ESP - "dtb=/a3.dtb" for a rootfs kernel would never find the DTB)
 *   5. GRUB lands at EFI/grub/grubaa64.efi and rEFInd at EFI/BOOT/BOOTAA64.EFI
 *   6. both refind.conf copies, both drivers_aa64 directories and both icons
 *      directories are written
 *   7. none of that happens unless -r/REFIND_EFI was given: every rEFInd
 *      statement is inside "if [ -n "$REFIND" ]"
 */
const fs = require("fs");

const path = process.argv[2] || "Tools/mkesp.sh";
const sh = fs.readFileSync(path, "utf8");

let fail = 0;
const ck = (what, ok, detail) => {
  if (!ok) fail++;
  console.log((ok ? "  OK   " : "  FAIL ") + what + (detail ? "   " + detail : ""));
};

// ---------------------------------------------------------------- extraction
function heredoc(name) {
  const esc = name.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
  const m = new RegExp(`cat > "\\$WORK/${esc}(?:\\.in)?" <<'(\\w+)'`).exec(sh);
  if (!m) return null;
  const bodyStart = sh.indexOf("\n", m.index) + 1;
  const end = sh.indexOf("\n" + m[1] + "\n", bodyStart);
  if (end < 0) return null;
  return sh.slice(bodyStart, end + 1);
}

const grubCfg = heredoc("grub.cfg");
const refind = heredoc("refind.conf");

ck("grub.cfg heredoc found (unchanged menu)", grubCfg !== null);
ck("refind.conf heredoc found", refind !== null);

if (grubCfg === null || refind === null) {
  console.log("\n" + fail + " PROBLEM(S)");
  process.exit(1);
}

// ------------------------------------------------------- 1. global tokens
const need = [
  ["timeout @REFIND_TIMEOUT@", /^timeout @REFIND_TIMEOUT@$/m],
  ["default_selection @REFIND_DEFAULT@", /^default_selection "@REFIND_DEFAULT@"$/m],
  ["use_nvram false", /^use_nvram false$/m],
  ["scanfor manual,...", /^scanfor\b[^\n]*\bmanual\b/m],
  ["scan_all_linux_kernels false", /^scan_all_linux_kernels false$/m],
  ["dont_scan_files ... grubaa64.efi", /^dont_scan_files\b[^\n]*grubaa64\.efi/m],
];
for (const [what, re] of need) ck(what, re.test(refind));

ck(
  "sed substitutes both placeholders",
  /s\/@REFIND_TIMEOUT@\/\$REFIND_TIMEOUT\//.test(sh) &&
    /s\|@REFIND_DEFAULT@\|\$REFIND_DEFAULT\|/.test(sh)
);
ck(
  "no leftover @...@ placeholder reaches the ESP",
  !/mcopy[^\n]*refind\.conf\.in/.test(sh)
);

// ------------------------------------------------------- 1b. graphics mode
// The image boots into rEFInd's graphics mode (icons + graphical menu) unless
// REFIND_TEXTONLY=1 is set, and the thing that actually switches it on is the
// icons directory next to the binary - configfile.html, icons_dir: "if no icons
// directory is found (either icons or one specified by icons_dir), rEFInd
// switches to text-only mode, as if textonly had been specified".  So both
// halves are checked here: the conditional textonly line, and the icons.
ck("no unconditional 'textonly' line in the heredoc", !/^textonly$/m.test(refind));
ck(
  "the mode is a placeholder line, not a decision",
  /^@REFIND_TEXTONLY@$/m.test(refind),
  (refind.match(/^@REFIND_TEXTONLY@$/m) || ["not found"])[0]
);
ck("REFIND_TEXTONLY defaults to 0 (graphics)", /REFIND_TEXTONLY=\$\{REFIND_TEXTONLY:-0\}/.test(sh));

// The switch itself: the placeholder must become a real "textonly" line only
// when REFIND_TEXTONLY=1, and be deleted otherwise.
const toSed = sh.match(
  /if \[ "\$REFIND_TEXTONLY" = 1 \]; then\s*\n\s*TEXTONLY_SED='([^']*)'\s*\n\s*else\s*\n\s*TEXTONLY_SED='([^']*)'/
);
ck("REFIND_TEXTONLY=1 turns the placeholder into 'textonly'",
  !!toSed && toSed[1] === "s/^@REFIND_TEXTONLY@$/textonly/",
  toSed ? toSed[1] : "TEXTONLY_SED block not found");
ck("the default deletes the placeholder line",
  !!toSed && toSed[2] === "/^@REFIND_TEXTONLY@$/d",
  toSed ? toSed[2] : "");
ck("that sed expression is applied to refind.conf.in", /-e "\$TEXTONLY_SED"/.test(sh));

// Icons: installed into both places, taken from beside the binary by default,
// and skipped in text mode.
ck("icons installed into ::/EFI/BOOT/icons", /::\/EFI\/BOOT\/icons\//.test(sh));
ck("icons installed into ::/EFI/refind/icons", /::\/EFI\/refind\/icons\//.test(sh));
ck("the default icon source is the directory beside the rEFInd binary",
  /_refind_dir=\$\(dirname "\$REFIND"\)/.test(sh) && /-d "\$_refind_dir\/icons"/.test(sh));
ck("REFIND_ICONS can be overridden from the environment",
  /REFIND_ICONS=\$\{REFIND_ICONS:-\}/.test(sh));
ck("both icon directories are created before copying",
  /mmd -i "\$OUT" ::\/EFI\/BOOT\/icons ::\/EFI\/refind\/icons/.test(sh));
ck("the icon copy only runs in graphics mode",
  /if \[ "\$REFIND_TEXTONLY" = 0 \] && \[ "\$REFIND_NICON" -gt 0 \]; then/.test(sh));
ck("only *.png and licenses/ are installed, not the icons README",
  /\*\.png\) : ;;/.test(sh) && /"\$REFIND_ICONS"\/licenses\/\*/.test(sh));
ck("an icon set over 5 MiB is reported", /5242880/.test(sh));

// Graphics knobs we deliberately do NOT set (each would be a file that is not
// shipped, or a mode the panel may not support):
ck("no banner is set (rEFInd's built-in one is used)", !/^banner\s+\S/m.test(refind));
ck("no banner_scale is set", !/^banner_scale\s+\S/m.test(refind));
ck("no resolution is forced (the firmware's GOP mode is kept)", !/^resolution\s+\S/m.test(refind));
ck("no icons_dir override (the default 'icons' is what is installed)", !/^icons_dir\s+\S/m.test(refind));
ck("no theme is set (no themes/ are shipped)", !/^theme\s+\S/m.test(refind));
// use_graphics_for is left commented out, but the knob and its trade-off are
// documented in the file so nobody has to rediscover it.
ck("use_graphics_for is documented and left commented out",
  /^#use_graphics_for \+linux$/m.test(refind));
ck("timeout is a global option in both modes (unchanged)", /^timeout @REFIND_TIMEOUT@$/m.test(refind));

// ------------------------------------------------------- 2. entries parse
const entries = [];
let cur = null;
let brace = 0;
refind.split("\n").forEach((line, n) => {
  const t = line.trim();
  const m = t.match(/^(?:sub)?menuentry\s+"([^"]*)"\s*\{\s*$/);
  if (m && !cur) {
    cur = { title: m[1], line: n + 1, body: "", brace: 1 };
    return;
  }
  if (cur) {
    for (const c of line) {
      if (c === "{") cur.brace++;
      else if (c === "}") cur.brace--;
    }
    if (cur.brace === 0) {
      entries.push(cur);
      cur = null;
    } else cur.body += line + "\n";
  }
});
ck("every menuentry closes", cur === null, cur ? `'${cur.title}' line ${cur.line}` : "");
// The rEFInd menu is one main entry with submenu entries: this board has no
// Left/Right keys and the stock menu is a horizontal row you move along with
// them. The boot choices therefore live in the submenu, so count both.
// The microSD stanza counts too: mkesp.sh splices it in from @REFIND_TF_ENTRY@,
// so the heredoc only carries a placeholder for it.
const subChoices = (refind.match(/^submenuentry\s+"/gm) || []).length;
const tfEntry = refind.includes("@REFIND_TF_ENTRY@") ? 1 : 0;
ck("five menu choices: rootfs / rollback / microSD / reboot / shutdown",
   entries.length + subChoices + tfEntry === 5,
   `${entries.length} menuentry + ${subChoices} submenuentry + microSD`);
const titles = new Set(entries.map((e) => e.title));
ck("menuentry titles unique", titles.size === entries.length);
for (const e of entries) ck(`loader in '${e.title.slice(0, 34)}'`, /^\s*loader\s+\S+/m.test(e.body));

// ------------------------------------------------------- 2b. power entries
// rEFInd's reboot/shutdown are *tools* (second row, reached with Up/Down); this
// board's volume keys only send Left/Right, so a tool is unreachable.  The two
// operations are therefore ordinary entries whose loader is a tiny EFI
// application built from this tree.  Checked by title, by loader path and by
// icon, because a rename in one place and not the other is exactly how the menu
// loses them without anyone noticing.
const powerEntries = [
  ["5) Reboot", "A3Reboot.efi", "func_reset.png"],
  ["6) Shut down", "A3Shutdown.efi", "func_shutdown.png"],
];
for (const [title, efi, icon] of powerEntries) {
  const e = entries.find((x) => x.title === title);
  ck(`entry '${title}' exists`, !!e);
  if (!e) continue;
  ck(`  it loads \\EFI\\tools\\${efi}`,
    new RegExp(`^\\s*loader\\s+\\\\EFI\\\\tools\\\\${efi.replace(/\./g, "\\.")}\\s*$`, "m").test(e.body),
    (e.body.match(/^\s*loader\s+\S+/m) || ["no loader"])[0].trim());
  ck(`  it names /EFI/BOOT/icons/${icon}`, e.body.includes(`/EFI/BOOT/icons/${icon}`));
  // No "options" line: these are not kernels, so an options line would be a
  // leftover copy-paste that rEFInd passes to the application as argv.
  ck("  it has no options line", !/^\s*options\s+\S/m.test(e.body));
}
// The tools row stays off: with it on, rEFInd adds a second row that cannot be
// reached and whose icons compete for the same screen width.
ck("showtools with no options (the tool row stays off)", /^showtools[ \t]*$/m.test(refind));
// ...and it must be the bare token.  Everything after "showtools" is parsed as a
// tool name (rEFInd config.c, showtools branch: each unrecognised word prints
// " unknown showtools flag: '<word>'" on the console), so an uncommented sentence
// on that line is a boot-time log storm.  The template genuinely had one.
ck("nothing is written after the showtools token",
  !/^showtools[ \t]+\S/m.test(refind),
  (refind.match(/^showtools[ \t]+\S.*$/m) || [""])[0].slice(0, 60));

// The two icons must be in the set Tools/fetch-refind.sh actually downloads,
// otherwise the entry silently falls back to rEFInd's generic "func" tag.
const shDir = path.includes("/") ? path.slice(0, path.lastIndexOf("/")) : ".";
const fetchScript = `${shDir}/fetch-refind.sh`;
if (fs.existsSync(fetchScript)) {
  const icons = fs.readFileSync(fetchScript, "utf8");
  for (const [, , icon] of powerEntries) {
    ck(`${icon} is in the pinned icon manifest`, new RegExp(`\\b${icon.replace(".", "\\.")}$`, "m").test(icons));
  }
  // rEFInd 0.14.2 ships no func_reboot.png; "reset" is its reboot icon.
  ck("func_reboot.png is not expected to exist (rEFInd has no such icon)",
    !/func_reboot\.png/.test(icons));
} else {
  console.log(`  SKIP  ${fetchScript} not found, cannot cross-check the icons`);
}

// GRUB must be reachable from the rEFInd menu: that is the whole safety net.
const grubEntry = entries.find((e) => /\\EFI\\grub\\grubaa64\.efi|\/EFI\/grub\/grubaa64\.efi/i.test(e.body));
// GRUB's menu is vertical and the volume keys send Left/Right, so reaching it from
// rEFInd left it unresponsive and its timeout booted whatever was highlighted. It
// must not be an entry; it stays on the ESP for the firmware boot manager.
ck("no GRUB entry in the rEFInd menu", !/^\s*loader\s+.*grubaa64/i.test(refind), "a loader line still points at GRUB");

// default_selection must match exactly one entry title, or rEFInd ignores it.
// The heredoc still carries the placeholder; compare with the script default.
const defMatch = sh.match(/REFIND_DEFAULT=\$\{REFIND_DEFAULT:-([^}]*)\}/);
const dselDefault = defMatch ? defMatch[1] : "";
const dselInConf = (refind.match(/^default_selection "([^"]+)"/m) || [])[1] || "";
ck("default_selection uses the @REFIND_DEFAULT@ placeholder",
  dselInConf === "@REFIND_DEFAULT@", `got '${dselInConf}'`);
const matches = entries.filter((e) => e.title.toLowerCase().includes(dselDefault.toLowerCase()));
ck(
  `default '${dselDefault}' matches exactly one entry`,
  matches.length === 1,
  matches.map((e) => e.title).join(" | ") || "no match"
);
// The safety variant must stay possible without editing the file.
ck("REFIND_DEFAULT can be overridden from the environment", defMatch !== null);

// ------------------------------------------------------- 3. command lines
// Pull each "linux ..." line out of grub.cfg: the part after the kernel path is
// the kernel command line the rEFInd entries have to reproduce.  The only
// difference allowed is dtb=, which GRUB passes with the 'devicetree' command
// and rEFInd has to pass on the command line instead.
const normPath = (p) =>
  p
    .replace(/^\([^)]*\)/, "")   // strip (hd0,gpt43) / ($a3esp) / (loop)
    .replace(/\\/g, "/")         // EFI backslashes -> / for comparing
    .replace(/^\/(\w):/, "/$1")  // leave drive letters alone
    .toLowerCase();

const grubCmds = new Map();
for (const raw of grubCfg.split("\n")) {
  const l = raw.trim();
  const m = l.match(/^linux\s+(\S+)\s+(.*)$/);
  if (!m) continue;
  const key = normPath(m[1]);
  if (!grubCmds.has(key)) grubCmds.set(key, m[2].trim());
}
ck("grub.cfg parsed for kernel command lines", grubCmds.size >= 2,
  [...grubCmds.keys()].join(", "));

const refindOpts = entries
  .map((e) => {
    const o = e.body.match(/^\s*options\s+"([^"]*)"/m);
    const l = e.body.match(/^\s*loader\s+(\S+)/m);
    return o && l ? { loader: l[1], opts: o[1], entry: e } : null;
  })
  .filter(Boolean);

for (const o of refindOpts) {
  const key = normPath(o.loader);
  const want = grubCmds.get(key);
  const label = `'${o.entry.title.slice(0, 30)}'`;
  ck(`${label} command line matches grub.cfg (${key})`, !!want,
    want ? "" : "no matching 'linux' line in grub.cfg");
  if (!want) continue;
  const words = (s) => s.split(/\s+/).filter(Boolean).sort().join(" ");
  const refWords = words(o.opts.replace(/(^|\s)dtb=\S+/g, " "));
  const grubWords = words(want);
  ck(`${label} params == grub.cfg`, refWords === grubWords,
    refWords === grubWords ? "" : `drift:\n         grub: ${grubWords}\n         refind: ${refWords}`);
}

// ------------------------------------------------------- 4. dtb= sanity
for (const o of refindOpts) {
  const dtb = (o.opts.match(/(?:^|\s)dtb=(\S+)/) || [])[1];
  ck(`'${o.entry.title.slice(0, 34)}' passes dtb=`, !!dtb);
  if (!dtb) continue;
  const hasVolume = /^\s*volume\s+\S+/m.test(o.entry.body);
  if (hasVolume) {
    // kernel lives on the rootfs -> dtb= is resolved on the rootfs
    ck(`  dtb=${dtb} is rootfs-relative (kernel from a volume)`, dtb === "boot/a3.dtb",
      dtb === "boot/a3.dtb" ? "" : "must be boot/a3.dtb - dtb= is resolved on the kernel's own filesystem");
  } else {
    // kernel lives on the ESP -> dtb= is resolved on the ESP
    ck(`  dtb=${dtb} is ESP-relative (kernel from the ESP)`, !/^\/?boot\//.test(dtb) && /^\/?a3\.dtb$/.test(dtb),
      /^\/?a3\.dtb$/.test(dtb) ? "" : "must be a3.dtb (the ESP's /a3.dtb)");
  }
}
ck("no dtb= with an absolute ESP-style path", !/dtb=\/(a3\.dtb|boot\/)/.test(refind));

// ------------------------------------------------------- 5./6. layout lines
const layout = [
  ["GRUB is installed at ::/EFI/grub/grubaa64.efi", /mcopy[^\n]*"\$WORK\/BOOTAA64\.EFI"[^\n]*::\/EFI\/grub\/grubaa64\.efi/],
  ["rEFInd replaces ::/EFI/BOOT/BOOTAA64.EFI", /mcopy[^\n]*"\$REFIND"[^\n]*::\/EFI\/BOOT\/BOOTAA64\.EFI/],
  ["refind.conf written to EFI/BOOT", /mcopy[^\n]*refind\.conf"[^\n]*::\/EFI\/BOOT\/refind\.conf/],
  ["refind.conf written to EFI/refind", /mcopy[^\n]*refind\.conf"[^\n]*::\/EFI\/refind\/refind\.conf/],
  ["drivers copied to EFI/BOOT/drivers_aa64", /::\/EFI\/BOOT\/drivers_aa64\//],
  ["drivers copied to EFI/refind/drivers_aa64", /::\/EFI\/refind\/drivers_aa64\//],
  ["icons copied to EFI/BOOT/icons", /::\/EFI\/BOOT\/icons\//],
  ["icons copied to EFI/refind/icons", /::\/EFI\/refind\/icons\//],
  ["the power applications are copied to ::/EFI/tools", /::\/EFI\/tools\/\$_a\.efi/],
  ["::/EFI/tools is created before they are copied", /mmd -i "\$OUT" ::\/EFI\/tools/],
];
for (const [what, re] of layout) ck(what, re.test(sh));

// A3_TOOLS_DIR: the two .efi files are build products and are NOT in the
// firmware volume, so mkesp.sh has to refuse to build an image whose two new
// entries would point at files that do not exist.  Checked as "the validation
// exists, names both applications, and runs before the copy".
ck("A3_TOOLS_DIR is an input of the script", /^A3_TOOLS_DIR=\$\{A3_TOOLS_DIR:-\}$/m.test(sh));
ck("both power applications are required up front",
  /_missing_tools=""/.test(sh) && /for _a in A3Reboot A3Shutdown; do\s*\n\s*\[ -f "\$A3_TOOLS_DIR\/\$_a\.efi" \]/.test(sh));
ck("a missing power application is a hard error, not a warning",
  /ERROR: rEFInd menu entries 5\/6 need/.test(sh) && /exit 1/.test(sh));

// grub.cfg must still be written to its three places (the GRUB menu is not touched)
const cfgCopies = (sh.match(/mcopy -i "\$OUT" "\$WORK\/grub\.cfg"\s+::\S+/g) || []).length;
ck("grub.cfg still copied to 3 places", cfgCopies === 3, `${cfgCopies} copies`);

// ------------------------------------------------------- 7. guarded by -r
const guardIdx = sh.indexOf('if [ -n "$REFIND" ]; then');
ck("an 'if [ -n \"$REFIND\" ]' guard exists", guardIdx >= 0);
const firstRefindUse = sh.indexOf("::/EFI/grub");
ck(
  "no rEFInd statement before the guard",
  guardIdx >= 0 && (firstRefindUse < 0 || firstRefindUse > guardIdx),
  firstRefindUse < 0 ? "" : "EFI/grub referenced above the guard"
);
// Everything between the end of the GRUB build and the guard must not mention
// rEFInd, and the driver loop must sit inside the guard.
const guardEnd = sh.indexOf('\necho "== done: $OUT =="', guardIdx);
ck("the guard closes before '== done =='", guardIdx >= 0 && guardEnd > guardIdx);
if (guardIdx >= 0 && guardEnd > guardIdx) {
  const block = sh.slice(guardIdx, guardEnd);
  ck("drivers_aa64 handling is inside the guard", block.includes("drivers_aa64"));
  ck("icons handling is inside the guard", block.includes("::/EFI/BOOT/icons/"));
  ck("refind.conf heredoc is inside the guard", block.includes("REFINDCONF"));
}

// ------------------------------------------------------- binary sanity
const refindBin = process.argv[3] || "Tools/prebuilt/refind/refind_aa64.efi";
if (fs.existsSync(refindBin)) {
  const b = fs.readFileSync(refindBin);
  const pe = b.readUInt32LE(0x3c);
  const machine = b.readUInt16LE(pe + 4);
  ck(`${refindBin} is aarch64 PE32+`, machine === 0xaa64 && b.readUInt16LE(pe + 24) === 0x20b,
    `machine=0x${machine.toString(16)} size=${b.length}`);
} else {
  console.log(`  SKIP  ${refindBin} not fetched (Tools/fetch-refind.sh)`);
}

console.log(fail === 0 ? "\nrEFInd ESP CONFIG OK" : "\n" + fail + " PROBLEM(S)");
process.exit(fail ? 1 : 0);
