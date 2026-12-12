#!/bin/sh
# Verify the layout of an rEFInd-variant ESP image (esp-refind.img).
#
# This is the check that would have caught every mistake that makes the phone
# show nothing: rEFInd not at /EFI/BOOT/BOOTAA64.EFI, a missing refind.conf, a
# config that would let rEFInd scan on its own, no ext4 driver, or a GRUB file
# left behind by an older image.
#
# It reads the image with mtools and needs no privileges and no loop device,
# so it runs on the CI runner right after Tools/fetch-debian-dvd-esp.sh.
#
# Usage: Tools/check-refind-esp.sh esp-refind.img [refind_aa64.efi]
set -eu

IMG=${1:?usage: $0 <esp-refind.img> [refind_aa64.efi]}
shift
SELF=$(cd "$(dirname "$0")" && pwd)
REFIND_EFI=${1:-${REFIND_EFI:-$SELF/prebuilt/refind/refind_aa64.efi}}

[ -f "$IMG" ] || { echo "image not found: $IMG" >&2; exit 1; }
command -v mdir >/dev/null 2>&1 || { echo "mtools missing (apt install mtools)" >&2; exit 1; }

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

# Graphics mode is what the image does by default, and REFIND_TEXTONLY=1 is the
# documented way back to text mode.  The build has to be checked against what
# was asked for, otherwise this script would bless an image whose behaviour is
# not the one the builder wanted - and on a phone with no serial console that
# difference is "a menu" versus "a menu with icons".
case "${REFIND_TEXTONLY:-0}" in
  1|[Yy][Ee][Ss]|[Tt][Rr][Uu][Ee]|[Oo][Nn]) TEXTONLY=1 ;;
  *)                                        TEXTONLY=0 ;;
esac

fail=0
ok()   { echo "  OK   $*"; }
bad()  { fail=$((fail + 1)); echo "  FAIL $*"; }
size_of() { wc -c < "$1" | tr -d ' '; }
# get <esp-path> <local-file>: pull one file out of the FAT image. Everything
# below reads the image this way, so it has to exist before the first caller -
# the first version of this script forgot to define it, every "if get ..." then
# evaluated false and the run reported ten bogus "missing" failures instead of
# the real layout.
get() {
  mcopy -o -i "$IMG" "::${1}" "$2" 2>/dev/null
}
# PE machine type at pe+4, printed as a 16-bit word in host byte order: on the
# x86_64 runners an aarch64 image reads back as "aa64".
machine_of() {
  pe=$(od -An -tu4 -j 60 -N4 "$1" | tr -d ' \n')
  [ -n "$pe" ] || return 1
  od -An -tx2 -j $((pe + 4)) -N2 "$1" | tr -d ' \n'
}

echo "== checking $IMG =="
echo "   $(ls -l "$IMG" | awk '{print $5}') bytes"

# 1. the two loaders -------------------------------------------------------
if get /EFI/BOOT/BOOTAA64.EFI "$WORK/bootaa64.efi"; then
  ok "\\EFI\\BOOT\\BOOTAA64.EFI exists ($(size_of "$WORK/bootaa64.efi") bytes)"
  m=$(machine_of "$WORK/bootaa64.efi" || true)
  [ "$m" = "aa64" ] && ok "  it is an aarch64 PE image" || bad "  machine type '$m', expected aa64"
  if [ -f "$REFIND_EFI" ]; then
    if [ "$(sha256sum "$WORK/bootaa64.efi" | cut -d' ' -f1)" = \
         "$(sha256sum "$REFIND_EFI" | cut -d' ' -f1)" ]; then
      ok "  it is byte-identical to $REFIND_EFI (rEFInd)"
    else
      bad "  it does not match $REFIND_EFI - is rEFInd really installed here?"
    fi
  else
    echo "  SKIP  no $REFIND_EFI to compare against"
  fi
else
  bad "\\EFI\\BOOT\\BOOTAA64.EFI missing (the firmware looks for exactly this path)"
fi

if get /EFI/grub/grubaa64.efi "$WORK/grubaa64.efi"; then
  gsize=$(size_of "$WORK/grubaa64.efi")
  ok "\\EFI\\grub\\grubaa64.efi exists ($gsize bytes)"
  m=$(machine_of "$WORK/grubaa64.efi" || true)
  [ "$m" = "aa64" ] && ok "  it is an aarch64 PE image" || bad "  machine type '$m', expected aa64"
  # GRUB arm64 standalone with our modules is well over 100 KiB; anything
  # smaller means the wrong file was copied (or a truncated one).
  [ "$gsize" -gt 100000 ] && ok "  size looks like GRUB ($gsize > 100000)" \
    || bad "  only $gsize bytes - that is not a GRUB arm64 standalone"
  if [ -f "$WORK/bootaa64.efi" ] && [ "$gsize" = "$(size_of "$WORK/bootaa64.efi")" ]; then
    bad "  EFI/grub/grubaa64.efi has the same size as rEFInd - GRUB was not moved"
  fi
  # The embedded GRUB config must still carry our menu, i.e. the binary that
  # was moved is the one built with -g/grub-mkstandalone in this run, and the
  # files on the ESP are the three copies of the same menu.
  # The grubaa64.efi here is the stock Debian GRUB, so the menu title lives in
  # grub.cfg on the ESP, not inside the binary - an earlier version grepped the
  # binary for "A) A3 kernel ..." and failed a perfectly good image. What matters
  # about the binary is that it is an aarch64 PE and that it is the same file
  # refind.conf points at.
  m=$(machine_of "$WORK/grubaa64.efi" || true)
  [ "$m" = "aa64" ] && ok "  \\EFI\\grub\\grubaa64.efi is an aarch64 PE image" \
                    || bad "  \\EFI\\grub\\grubaa64.efi machine type '$m', expected aa64"
else
  ok "no \\EFI\\grub on the ESP (GRUB removed on purpose: rEFInd is the only boot manager)"
fi

# 2. both config files -----------------------------------------------------
for p in /EFI/BOOT/refind.conf /EFI/refind/refind.conf; do
  if get "$p" "$WORK/$(echo "$p" | tr '/' '_')"; then
    f=$WORK/$(echo "$p" | tr '/' '_')
    ok "$p exists ($(size_of "$f") bytes)"
    # internal must stay: a manual-only menu can end up empty (the microSD entry
    # cannot resolve its volume on MBR), and rEFInd then returns to the firmware,
    # which drops the user into the UEFI Shell. Seen on hardware with #1186.
    grep -q '^scanfor .*internal' "$f" \
      && ok "  scanfor keeps internal (the menu can never end up empty)" \
      || bad "  scanfor without 'internal': an empty menu makes rEFInd exit to the Shell"
    # Discovery has to be on: it is the only way to reach a kernel on the card.
    grep -q '^scan_all_linux_kernels true' "$f" \
      && ok "  scan_all_linux_kernels true (the card's kernel is discovered)" \
      || bad "  scan_all_linux_kernels is not true: no kernel on the card can be reached"
    # ... and the eMMC rootfs stays out of that scan, or its kernel appears twice.
    grep -q '^dont_scan_volumes .*6FCE83A6-5273-4748-1145-C205EBB4B8AD' "$f" \
      && ok "  dont_scan_volumes excludes the eMMC rootfs" \
      || bad "  dont_scan_volumes does not exclude the eMMC rootfs: duplicate entry"
    # No fixed microSD stanza any more: the card is discovered, not named.
    grep -q 'volume TFBOOT\|volume TF_SYSTEM\|volume 47D37725' "$f" \
      && bad "  a fixed microSD volume entry is back; the card is discovered, not named" \
      || ok "  no fixed microSD entry (the card is discovered)"
    # log_level cannot work on a fresh ESP (RotateLogFile fails, StartLogging
    # then skips opening the file), so its presence is a mistake, not a feature.
    # /A3EmmcInfo.efi sits in the ESP root, so "internal" scanning would turn it
    # into a boot entry of its own; it has to be excluded by name.
    grep -q '^dont_scan_files .*A3EmmcInfo.efi' "$f" \
      && ok "  dont_scan_files excludes /A3EmmcInfo.efi" \
      || bad "  A3EmmcInfo.efi is not excluded: it appears as a boot entry"
    grep -q '^log_level' "$f" \
      && bad "  log_level present: it cannot create refind.log on a fresh ESP" \
      || ok "  no log_level (dead option on this firmware)"
    grep -q 'menuentry ' "$f" \
      && ok "  hand-written menuentries present" || bad "  no menuentry at all - the menu would be empty"
    grep -q 'dtb=boot/a3.dtb' "$f" \
      && ok "  rootfs entry passes dtb=boot/a3.dtb" || bad "  rootfs entry has no dtb= (would boot without a device tree)"
    # The two power entries.  On this board they are the ONLY way to reboot or
    # power off from the menu: rEFInd's own reboot/shutdown are second-row tools
    # and the volume keys only send Left/Right, so the tool row is unreachable
    # (that is why Tools/mkesp.sh writes a bare "showtools").  Losing these two
    # lines costs the user "hold the power button" as the only shutdown, and
    # looks like nothing at all on screen - hence a hard check.
    for a in A3Reboot A3Shutdown; do
      grep -q "\\\\EFI\\\\tools\\\\$a.efi" "$f" \
        && ok "  it loads \\EFI\\tools\\$a.efi" \
        || bad "  no menuentry with loader \\EFI\\tools\\$a.efi (reboot/shutdown becomes unreachable)"
    done
    # 1) rootfs + 2) rollback + 5) reboot + 6) shut down, plus 4) the microSD
    # stanza when the image was built with REFIND_TF_VOLUME set (the CI sets it).
    mentries=$(grep -c '^menuentry' "$f" || true)
    if [ "${mentries:-0}" -ge 4 ]; then
      ok "  $mentries menu entries"
    else
      bad "  only ${mentries:-0} menu entries, expected at least 4 (rootfs, rollback, reboot, shut down)"
    fi
    grep -q '^timeout [0-9]' "$f" \
      && ok "  it has a timeout" || bad "  no timeout - an unattended boot would sit in the menu"
    grep -q '^default_selection' "$f" \
      && ok "  it has a default_selection" || bad "  no default_selection"
    if grep -q '@REFIND_' "$f"; then bad "  unsubstituted @REFIND_...@ placeholder left in it"; fi
    # Display mode: graphics means NO "textonly" line, text mode means it is
    # there.  "textonly 0" would also be graphics, but nothing here writes that.
    if [ "$TEXTONLY" = "1" ]; then
      grep -q '^textonly' "$f" \
        && ok "  textonly is set (built with REFIND_TEXTONLY=1)" \
        || bad "  REFIND_TEXTONLY=1 was requested but $p has no textonly line"
    else
      if grep -q '^textonly' "$f"; then
        bad "  $p forces text mode (textonly), but graphics mode was requested"
      else
        ok "  no textonly line, so the mode is graphics"
      fi
    fi
  else
    bad "$p missing"
  fi
done

# 3. no GRUB anywhere on the ESP ------------------------------------------
for p in /boot/grub/grub.cfg /EFI/debian/grub.cfg /grub.cfg /EFI/grub/grubaa64.efi; do
  if get "$p" "$WORK/nogrub"; then
    bad "$p is still on the ESP - GRUB was supposed to be removed completely"
  else
    ok "$p absent, as intended"
  fi
done

# 4. ESP payload the rEFInd entries refer to ------------------------------
get /a3.dtb "$WORK/a3.dtb" && ok "/a3.dtb present ($(size_of "$WORK/a3.dtb") bytes)" \
  || bad "/a3.dtb missing (the ESP-kernel entry and GRUB both use it)"
if get /a3-Image "$WORK/a3-Image"; then
  ok "/a3-Image present ($(size_of "$WORK/a3-Image") bytes)"
else
  echo "  WARN no /a3-Image: refind.conf entry 2 (ESP rollback kernel) will fail"
  echo "       build with ESP_EMBED_KERNEL=1 to get it"
fi

# 4b. the two power applications ------------------------------------------
# They are ordinary menu entries (not rEFInd tools) because the volume keys only
# move Left/Right and the tool row needs Up/Down - see docs/refind.md 3.2.  They
# are built from Silicon/MediaTek/MediaTekPkg/Applications (a3.dsc), kept out of
# the firmware volume (a3.fdf) and installed here by Tools/mkesp.sh.  "Exists" is
# not enough: rEFInd loads whatever is at that path, so the file has to be a real
# aarch64 PE image - a truncated or wrong-arch copy is a blank screen at the
# moment the user asked to reboot.
for a in A3Reboot A3Shutdown; do
  if get "/EFI/tools/$a.efi" "$WORK/$a.efi"; then
    asz=$(size_of "$WORK/$a.efi")
    ok "\\EFI\\tools\\$a.efi exists ($asz bytes)"
    m=$(machine_of "$WORK/$a.efi" || true)
    [ "$m" = "aa64" ] && ok "  it is an aarch64 PE image" \
                      || bad "  machine type '$m', expected aa64"
    # A ResetSystem application is a few KiB; the linker's PE headers alone are
    # already ~1 KiB.  Anything under a kilobyte is a stub or a truncation, and
    # anything over 200 KiB is not the application we wrote.
    if [ "$asz" -gt 1024 ] && [ "$asz" -lt 204800 ]; then
      ok "  size is plausible for a small UEFI application"
    else
      bad "  $asz bytes is not a plausible size for $a.efi"
    fi
  else
    bad "\\EFI\\tools\\$a.efi missing - menu entries 5/6 would fail with 'Invalid loader file'"
  fi
done

# 4c. the Shell-side diagnostic -------------------------------------------
# startup.nsh (embedded in the firmware volume) runs /A3EmmcInfo.efi as soon as
# the Shell prompt comes up, because the BDS-time output is gone by then and
# every Shell command clears the screen again.  If the file is missing, the
# report the user is looking for simply does not appear - and "the firmware has
# no microSD BlockIo" then looks exactly like "the file was never shipped", which
# is the one distinction this whole exercise depends on.  So check it here, with
# the same PE-image sanity test as above.
if get "/A3EmmcInfo.efi" "$WORK/A3EmmcInfo.efi"; then
  asz=$(size_of "$WORK/A3EmmcInfo.efi")
  ok "/A3EmmcInfo.efi exists ($asz bytes, executed by startup.nsh)"
  m=$(machine_of "$WORK/A3EmmcInfo.efi" || true)
  [ "$m" = "aa64" ] && ok "  it is an aarch64 PE image" \
                    || bad "  machine type '$m', expected aa64"
  if [ "$asz" -gt 1024 ] && [ "$asz" -lt 204800 ]; then
    ok "  size is plausible for a small UEFI application"
  else
    bad "  $asz bytes is not a plausible size for A3EmmcInfo.efi"
  fi
else
  bad "/A3EmmcInfo.efi missing - startup.nsh will report nothing on the Shell screen"
fi

# 5. drivers --------------------------------------------------------------
ndrv=0
for f in ext2 ext4 btrfs iso9660 hfs reiserfs; do
  if get "/EFI/BOOT/drivers_aa64/${f}_aa64.efi" "$WORK/${f}.efi"; then
    m=$(machine_of "$WORK/${f}.efi" || true)
    if [ "$m" = "aa64" ]; then ndrv=$((ndrv + 1)); else bad "drivers_aa64/${f}_aa64.efi is not aarch64 ('$m')"; fi
  fi
done
if [ "$ndrv" -ge 1 ]; then
  ok "filesystem drivers on the ESP: $ndrv"
  get /EFI/BOOT/drivers_aa64/ext4_aa64.efi "$WORK/e4" >/dev/null 2>&1 \
    && ok "  ext4_aa64.efi present (the default entry needs it)" \
    || bad "  no ext4_aa64.efi: refind.conf entry 1 (rootfs /boot/Image) cannot read ext4 and the default boot fails"
else
  bad "no filesystem drivers in \\EFI\\BOOT\\drivers_aa64 (only FAT is readable)"
fi

# 6. icons: what actually selects graphics mode ---------------------------
# Not decoration.  configfile.html (icons_dir): "if no icons directory is found
# (either icons or one specified by icons_dir), rEFInd switches to text-only
# mode, as if textonly had been specified."  So a missing or empty icons/ makes
# this image silently behave like the old text-only one, which is exactly the
# regression this section exists to catch.
if [ "$TEXTONLY" = "1" ]; then
  echo "  SKIP  icons: REFIND_TEXTONLY=1, a text-only image ships none on purpose"
else
  for d in /EFI/BOOT/icons /EFI/refind/icons; do
    if mdir -i "$IMG" "::$d" >"$WORK/icons.lst" 2>/dev/null; then
      n=$(grep -c '\.png' "$WORK/icons.lst" || true)
      n=${n:-0}
      # Informational only: the byte total is parsed out of mdir's listing, whose
      # column layout depends on the mtools version, so a surprise there must not
      # fail the build.
      tot=$(awk '/\.png/ {s += $2} END {printf "%d", s + 0}' "$WORK/icons.lst" 2>/dev/null || true)
      if [ "$n" -ge 10 ]; then
        ok "$d has $n icons (~${tot:-?} bytes)"
      else
        bad "$d has only $n icon(s) - rEFInd will fall back to text mode"
      fi
    else
      bad "$d missing - without an icons directory rEFInd runs in text mode"
    fi
  done
  # One PNG in full: the FAT copy must still be a real PNG, not a truncated
  # file or a 0-byte entry (mcopy into a nearly full image is the way that
  # would happen, and it is the payload that grew last).
  if get /EFI/BOOT/icons/os_linux.png "$WORK/icons_linux.png"; then
    sig=$(od -An -tx1 -N8 "$WORK/icons_linux.png" | tr -d ' \n')
    [ "$sig" = "89504e470d0a1a0a" ] \
      && ok "  os_linux.png is a PNG ($(size_of "$WORK/icons_linux.png") bytes)" \
      || bad "  os_linux.png is not a PNG (first bytes: '$sig')"
  else
    bad "/EFI/BOOT/icons/os_linux.png missing (Linux entries would show the default tag)"
  fi
  for i in os_unknown.png vol_internal.png func_shutdown.png func_reset.png; do
    if get "/EFI/BOOT/icons/$i" "$WORK/icons_$i"; then
      ok "  $i present ($(size_of "$WORK/icons_$i") bytes)"
    else
      bad "  $i missing from /EFI/BOOT/icons"
    fi
  done
fi

echo
if [ "$fail" -eq 0 ]; then
  echo "rEFInd ESP IMAGE OK"
else
  echo "$fail PROBLEM(S) in $IMG"
fi
exit "$([ "$fail" -eq 0 ] && echo 0 || echo 1)"
