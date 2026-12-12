#!/bin/sh
# Build the FAT32 ESP image this firmware boots from. rEFInd only: the image
# carries no GRUB and no installer, because every entry in it is written by hand
# in refind.conf (see "scanfor manual" below).
#
# Layout produced:
#   /EFI/BOOT/BOOTAA64.EFI       rEFInd (aarch64)  <- the firmware launches this
#   /EFI/BOOT/refind.conf        the config rEFInd actually reads (its own dir)
#   /EFI/refind/refind.conf      identical copy, for people who expect it there
#   /EFI/BOOT/refind.log         written by rEFInd every boot (log_level 3)
#   /EFI/{BOOT,refind}/drivers_aa64/*.efi   filesystem drivers (ext4 & friends)
#   /EFI/{BOOT,refind}/icons/*              the icon set (graphics mode)
#   /EFI/tools/A3Reboot.efi                 reboot, as an ordinary menu entry
#   /EFI/tools/A3Shutdown.efi               power off, as an ordinary menu entry
#                                          (both built from this tree, see
#                                           A3_TOOLS_DIR below and docs/refind.md)
#   /a3.dtb                      our board device tree (merged vendor blob + LK map)
#   /a3-Image                    released kernel for the rollback entry (-A)
#   /A3EmmcInfo.efi              Shell diagnostic, run by startup.nsh
#
# Why no GRUB: GRUB's menu is a vertical list driven by Up/Down, and this board
# maps the volume keys to Left/Right (MediaTekPkg/Library/KeypadDeviceImplLib),
# so a GRUB menu could not be navigated at all. rEFInd draws a horizontal row,
# which those keys do drive. The Debian installer path went with GRUB - it was
# a GRUB loopback entry, and there is no replacement.
#
# Graphics mode: rEFInd defaults to it, and what switches it on is the *icons
# directory next to its binary* - docs/refind/configfile.html, icons_dir: "if no
# icons directory is found (either icons or one specified by icons_dir), rEFInd
# switches to text-only mode, as if textonly had been specified".  So the icons
# fetched by Tools/fetch-refind.sh are installed here and refind.conf carries no
# "textonly" line.  REFIND_TEXTONLY=1 restores the old text-only image (the
# textonly line is written and the icons are skipped) - that is the fallback for
# a garbled or black screen, see docs/refind.md.
#
# The mainline-ized tree (a3-padt00.dtb) is NOT copied here: it is installed by
# the kernel bundle's install.sh into the root filesystem /boot.
#
# Usage: Tools/mkesp.sh -r refind_aa64.efi [-R drivers_aa64_dir] [-o esp.img]
#                      [-d a3.dtb] [-A a3-Image] [-B a3.dtb] [-s sizeMB]
#        (normally through Tools/mkesp-refind.sh, which fills in -r/-R)
set -eu

OUT=esp.img
A3KERNEL=""
A3DTB=""
DTB=""
SIZE_MB=400
REFIND=""
REFIND_DRIVERS=""
REFIND_TIMEOUT=${REFIND_TIMEOUT:-10}
REFIND_TIMEOUT=${REFIND_TIMEOUT:-10}
REFIND_DEFAULT=${REFIND_DEFAULT:-1) fnOS}
# 1 = old behaviour: write a "textonly" line into refind.conf and install no
# icons.  Anything else (the default) leaves rEFInd in graphics mode, which is
# what upstream defaults to.  Escape hatch only - see the header.
REFIND_TEXTONLY=${REFIND_TEXTONLY:-0}
# Icon directory to install as /EFI/{BOOT,refind}/icons.  Empty = use the
# "icons" directory next to the rEFInd binary, which is exactly where
# Tools/fetch-refind.sh puts it; override it to use a different set.
REFIND_ICONS=${REFIND_ICONS:-}
# Optional: the root= value for the microSD entry, i.e. which partition the
# kernel should mount. Empty means the entry is emitted only as a commented
# template. /dev/mmcblk1p1 is stable here (the eMMC controller always
# enumerates first as mmcblk0, the microSD one as mmcblk1); a PARTUUID would be
# more durable but this card is partitioned msdos, so it has none worth using.
REFIND_TF_VOLUME=${REFIND_TF_VOLUME:-}
# Directory holding build products this script puts on the ESP, all named
# exactly as the firmware's application names:
#   A3Reboot.efi, A3Shutdown.efi   the two power applications (rEFInd variant
#                                  only, menu entries 5 and 6)
#   A3EmmcInfo.efi                 the Shell-side BlockIo report, run by
#                                  startup.nsh in both variants
# They are ordinary applications built from this tree (a3.dsc [Components]) and
# are NOT files in the firmware volume, so this script is their only route onto
# anything. Build them, then point this at a directory containing all three:
#   ./build.sh -t RELEASE OPPO/A3Pkg
#   # they land in the build tree, one per application:
#   #   Build/a3/RELEASE_CLANG38/AARCH64/MediaTekPkg/Applications/A3Reboot/
#   #     A3Reboot/DEBUG/A3Reboot.efi          (same shape for A3Shutdown,
#   #                                           A3EmmcInfo)
#   # and the CI takes them from there, see .github/workflows/build.yml.
#   #   A3_TOOLS_DIR=/tmp/a3-power Tools/mkesp-refind.sh ...
# With it unset, the image is still built but none of the three is
# installed; the rEFInd variant refuses to build without the two power apps.
A3_TOOLS_DIR=${A3_TOOLS_DIR:-}

usage() { echo "usage: $0 -r refind_aa64.efi [-R drivers_aa64_dir] [-o esp.img] [-d a3.dtb] [-A a3-Image] [-B a3.dtb] [-s sizeMB]" >&2; exit 1; }
while getopts "o:d:A:B:s:r:R:" opt; do
  case "$opt" in
    o) OUT="$OPTARG" ;;
    d) DTB="$OPTARG" ;;
    A) A3KERNEL="$OPTARG" ;;
    B) A3DTB="$OPTARG" ;;
    s) SIZE_MB="$OPTARG" ;;
    r) REFIND="$OPTARG" ;;
    R) REFIND_DRIVERS="$OPTARG" ;;
    *) usage ;;
  esac
done

[ -n "$REFIND" ] || { echo "this script builds the rEFInd ESP only: pass -r <refind_aa64.efi> (Tools/mkesp-refind.sh does it for you)" >&2; exit 1; }
command -v mcopy >/dev/null 2>&1            || { echo "mtools missing (apt install mtools)" >&2; exit 1; }
command -v mkfs.vfat >/dev/null 2>&1        || { echo "dosfstools missing" >&2; exit 1; }

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

# ---- rEFInd variant: validate the inputs up front -------------------------
# Everything here validates the inputs; there is no other mode any more.
if [ -n "$REFIND" ]; then
  [ -f "$REFIND" ] || { echo "refind efi not found: $REFIND (run Tools/fetch-refind.sh)" >&2; exit 1; }
  case "$REFIND_TIMEOUT" in
    ''|*[!0-9]*) echo "REFIND_TIMEOUT must be a number of seconds, got '$REFIND_TIMEOUT'" >&2; exit 1 ;;
  esac
  # The value goes into refind.conf between quotes, so a stray quote or
  # backslash would silently produce a config rEFInd cannot parse.
  case "$REFIND_DEFAULT" in
    *[\"\\]*) echo "REFIND_DEFAULT must not contain quotes or backslashes: '$REFIND_DEFAULT'" >&2; exit 1 ;;
  esac
  # root= goes into refind.conf inside quotes, so it must not contain any of its
  # own or the line would end early.
  if [ -n "$REFIND_TF_VOLUME" ]; then
    case "$REFIND_TF_VOLUME" in
      *[\"\\]*|*" "*) echo "REFIND_TF_VOLUME must be one token without quotes, backslashes or spaces: '$REFIND_TF_VOLUME'" >&2; exit 1 ;;
    esac
  fi
  if [ -n "$REFIND_DRIVERS" ]; then
    [ -d "$REFIND_DRIVERS" ] || { echo "refind driver dir not found: $REFIND_DRIVERS" >&2; exit 1; }
  fi

  # Graphics vs text.  Graphics is the upstream default and what this image does
  # unless asked otherwise; REFIND_TEXTONLY=1 is the escape hatch.  The usual
  # spellings are normalised so that "REFIND_TEXTONLY=yes" does not silently
  # mean "graphics" (a non-empty string must never mean the opposite of what it
  # says when the failure mode is an unreadable screen).
  case "$REFIND_TEXTONLY" in
    1|[Yy][Ee][Ss]|[Tt][Rr][Uu][Ee]|[Oo][Nn])        REFIND_TEXTONLY=1 ;;
    0|[Nn][Oo]|[Ff][Aa][Ll][Ss][Ee]|[Oo][Ff][Ff]|"") REFIND_TEXTONLY=0 ;;
    *) echo "REFIND_TEXTONLY must be 1 (text mode) or 0 (graphics mode), got '$REFIND_TEXTONLY'" >&2
       exit 1 ;;
  esac

  # Icons.  rEFInd finds them relative to its own directory, so the default is
  # the "icons" directory next to the binary - exactly where
  # Tools/fetch-refind.sh leaves them.  REFIND_ICONS points somewhere else.
  if [ -z "$REFIND_ICONS" ]; then
    _refind_dir=$(dirname "$REFIND")
    if [ -d "$_refind_dir/icons" ]; then REFIND_ICONS=$_refind_dir/icons; fi
  fi
  if [ -n "$REFIND_ICONS" ] && [ ! -d "$REFIND_ICONS" ]; then
    echo "REFIND_ICONS is not a directory: $REFIND_ICONS" >&2
    exit 1
  fi
  # Count and size what will be installed, one level of subdirectories included
  # (icons/licenses/ carries the icon licences and goes on the ESP as well).
  REFIND_NICON=0
  REFIND_ICON_BYTES=0
  if [ -n "$REFIND_ICONS" ]; then
    for _f in "$REFIND_ICONS"/* "$REFIND_ICONS"/*/*; do
      [ -f "$_f" ] || continue
      _sz=$(wc -c <"$_f" | tr -d ' ')
      REFIND_NICON=$((REFIND_NICON + 1))
      REFIND_ICON_BYTES=$((REFIND_ICON_BYTES + _sz))
    done
  fi
  if [ "$REFIND_TEXTONLY" = 1 ] && [ "$REFIND_NICON" -gt 0 ]; then
    echo "   REFIND_TEXTONLY=1: text mode requested, icons will not be installed"
  fi
  if [ "$REFIND_TEXTONLY" = 0 ]; then
    if [ "$REFIND_NICON" -eq 0 ]; then
      case "$REFIND_ICONS" in
        "") echo "   warning: no icons directory (Tools/fetch-refind.sh puts one next to the binary)" >&2 ;;
        *)  echo "   warning: icons directory $REFIND_ICONS is empty" >&2 ;;
      esac
      # Fail, do not warn. A graphics image without icons boots into text with a
      # "directory doesn't exist; setting textonly" message on screen, which looks
      # like a broken build and is indistinguishable from one for whoever flashed
      # it. If graphics is wanted, icons are not optional.
      case "$REFIND_ICONS" in
        "") echo "ERROR: graphics mode requested but no icons directory; run Tools/fetch-refind.sh first, or build with REFIND_TEXTONLY=1" >&2 ;;
        *)  echo "ERROR: graphics mode requested but $REFIND_ICONS is empty; run Tools/fetch-refind.sh first, or build with REFIND_TEXTONLY=1" >&2 ;;
      esac
      exit 1
    elif [ "$REFIND_ICON_BYTES" -gt 5242880 ]; then
      echo "   note: icons total $REFIND_ICON_BYTES bytes, more than the 5 MiB this" >&2
      echo "   note: image budgeted for; both copies (EFI/BOOT/icons +" >&2
      echo "   note: EFI/refind/icons) cost twice that on the ESP" >&2
    fi
  fi

  # The two power applications.  Checked here, before a single byte is written,
  # for the same reason the icons are: a menu entry whose loader does not exist
  # is worse than a build failure.  rEFInd prints "Invalid loader file" for it
  # and, on a phone whose only way out is a power cycle, the user then cannot even
  # reboot from the menu - which is exactly what these two entries are for.
  #
  # They cannot be defaulted or found automatically: they are UEFI_APPLICATIONs
  # built from this tree (a3.dsc [Components]) and deliberately kept OUT of the
  # firmware volume (a3.fdf), so the only copies live in the build tree.  The
  # error message therefore spells out where they come from instead of guessing.
  _missing_tools=""
  for _a in A3Reboot A3Shutdown; do
    [ -f "$A3_TOOLS_DIR/$_a.efi" ] || _missing_tools="$_missing_tools $_a.efi"
  done
  if [ -n "$_missing_tools" ]; then
    echo "ERROR: rEFInd menu entries 5/6 need$_missing_tools, not found in" >&2
    echo "       '${A3_TOOLS_DIR:-<A3_TOOLS_DIR is unset>}'" >&2
    echo "       Build them first - a3.dsc [Components] builds both, a3.fdf keeps" >&2
    echo "       them out of the firmware volume:" >&2
    echo "         ./build.sh -t RELEASE OPPO/A3Pkg" >&2
    echo "       then set A3_TOOLS_DIR to a directory holding A3Reboot.efi and" >&2
    echo "       A3Shutdown.efi (normally copied out of" >&2
    echo "         Build/a3/RELEASE_CLANG38/AARCH64/MediaTekPkg/Applications/)" >&2
    exit 1
  fi
fi

[ -n "$DTB" ] || DTB=Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb
[ -f "$DTB" ] || { echo "dtb not found: $DTB" >&2; exit 1; }



echo "== creating ${SIZE_MB}MB FAT32 image: $OUT =="
rm -f "$OUT"
dd if=/dev/zero of="$OUT" bs=1M count="$SIZE_MB" status=none
mkfs.vfat -F32 -n A3ESP "$OUT" >/dev/null

mmd -i "$OUT" ::/EFI ::/EFI/BOOT
mcopy -i "$OUT" "$DTB"               ::/a3.dtb
# -o overwrites: mcopy refuses to replace an existing file in a
# non-interactive shell and dies with no message, which is how the ESP job kept
# failing right after the kernel was copied.
if [ -n "$A3KERNEL" ] && [ -f "$A3KERNEL" ]; then
  mcopy -o -i "$OUT" "$A3KERNEL" ::/a3-Image || { echo "mcopy a3-Image failed" >&2; exit 1; }
  echo "   ESP carries the A3 kernel: $(basename "$A3KERNEL")"
fi
if [ -n "$A3DTB" ] && [ -f "$A3DTB" ]; then
  mcopy -o -i "$OUT" "$A3DTB" ::/a3.dtb || { echo "mcopy a3.dtb failed" >&2; exit 1; }
  echo "   ESP carries the A3 device tree: $(basename "$A3DTB")"
fi

# ---------------------------------------------------------------------------
# /A3EmmcInfo.efi -- the Shell-side diagnostic, run automatically by
# startup.nsh (Platform/OPPO/A3Pkg/startup.nsh, embedded in the firmware volume
# and executed by the Shell) the moment the Shell prompt comes up.
#
# Why it has to live on the ESP: everything the firmware prints during BDS is
# wiped when the Shell clears the screen, and again on every command the user
# types, so the report has to be produced *after* that. A3EmmcInfo is a firmware
# *module* (a3.dsc [Components] + a3.fdf), and a module in the FV is not a file
# the Shell can execute - only this ESP copy is.
#
# Written for BOTH image variants (unlike /EFI/tools/A3Reboot.efi, which only
# the rEFInd menu refers to), because the Shell runs startup.nsh either way.
#
# Required whenever A3_TOOLS_DIR is given, and loudly so: a silently missing
# copy would look exactly like "the microSD driver published no disk", which is
# the question this file exists to answer. With A3_TOOLS_DIR unset - a plain
# local "mkesp.sh" run - it is skipped, and startup.nsh's "if exist" guards make
# that harmless.
# ---------------------------------------------------------------------------
if [ -n "$A3_TOOLS_DIR" ]; then
  if [ ! -f "$A3_TOOLS_DIR/A3EmmcInfo.efi" ]; then
    echo "ERROR: '$A3_TOOLS_DIR/A3EmmcInfo.efi' not found." >&2
    echo "       startup.nsh runs A3EmmcInfo.efi from the ESP root; without it the" >&2
    echo "       Shell report is empty and 'no microSD BlockIo' cannot be told apart" >&2
    echo "       from 'the file was never shipped'. Build it (a3.dsc [Components]" >&2
    echo "       already does) and copy the .efi next to A3Reboot.efi/A3Shutdown.efi:" >&2
    echo "         Build/a3/<TARGET>_CLANG38/AARCH64/MediaTekPkg/Applications/A3EmmcInfo/" >&2
    exit 1
  fi
  mcopy -o -i "$OUT" "$A3_TOOLS_DIR/A3EmmcInfo.efi" ::/A3EmmcInfo.efi \
    || { echo "mcopy A3EmmcInfo.efi failed" >&2; exit 1; }
  echo "   /A3EmmcInfo.efi ($(wc -c <"$A3_TOOLS_DIR/A3EmmcInfo.efi" | tr -d ' ') bytes, run by startup.nsh)"
else
  echo "   note: A3_TOOLS_DIR unset, not installing /A3EmmcInfo.efi" >&2
fi

# ===========================================================================
# rEFInd: the firmware looks for exactly one path, \EFI\BOOT\BOOTAA64.EFI
# (PlatformBm.c: PlatformTryEspLoader), so that is where rEFInd goes.  There is
# no second boot manager on this ESP any more.
#
# rEFInd's own directory is the one holding its binary, i.e. EFI/BOOT here.
# Documentation (rEFInd's configfile.html, drivers.html) says the config file
# and the drivers/drivers_arch subdirectories are looked up in the directory
# rEFInd was launched from; the same config is also written to EFI/refind
# because that is where people expect it.  Keep the two copies identical.
# ===========================================================================
if [ -n "$REFIND" ]; then
  echo "== rEFInd variant =="
  case "$(basename "$REFIND")" in
    *aa64*.efi|*aarch64*.efi) : ;;
    *) echo "   warning: '$REFIND' does not look like an aarch64 binary" >&2 ;;
  esac

  mmd -i "$OUT" ::/EFI/refind
  mcopy -o -i "$OUT" "$REFIND" ::/EFI/BOOT/BOOTAA64.EFI \
    || { echo "mcopy refind BOOTAA64.EFI failed" >&2; exit 1; }
  echo "   /EFI/BOOT/BOOTAA64.EFI = rEFInd ($(wc -c <"$REFIND" | tr -d ' ') bytes)"

  # The restart / shut down applications, as loaders for menu entries 5 and 6.
  #
  # A directory of their own (EFI/tools) on purpose: "scanfor" has "internal", so
  # rEFInd scans the ESP for bootable .efi files and would otherwise turn these
  # two into *additional*, duplicate menu entries with generic names.  EFI/tools
  # is exempt from that scan in rEFInd itself - refind/scan.c:1136, the loop over
  # the EFI directory: "if (MyStriCmp(EfiDirEntry->FileName, L"tools") ||
  # EfiDirEntry->FileName[0] == '.') continue; // skip this, doesn't contain boot
  # loaders or is scanned later".  "Scanned later" means FindTool(), which looks
  # there only for the tools that refind.conf asks for with "showtools" - and
  # this file says a bare "showtools", i.e. no tools at all.  Net effect: exactly
  # two entries, the two written at the end of refind.conf, and nothing else.
  #
  # -o because the FAT image is built once and every one of these mcopy calls is
  # a second write into an existing file if the script is re-run against the same
  # image; without it mcopy dies with no message (same trap as the kernel copy).
  mmd -i "$OUT" ::/EFI/tools
  for _a in A3Reboot A3Shutdown; do
    mcopy -o -i "$OUT" "$A3_TOOLS_DIR/$_a.efi" "::/EFI/tools/$_a.efi" \
      || { echo "mcopy $_a.efi failed" >&2; exit 1; }
    echo "   /EFI/tools/$_a.efi ($(wc -c <"$A3_TOOLS_DIR/$_a.efi" | tr -d ' ') bytes)"
  done

  # -------------------------------------------------------------------------
  # refind.conf.
  #
  # The entries below boot our kernel directly.  The device tree is
  # not passed by rEFInd (0.14.2 has no dtb token at all - neither refind.conf
  # nor the documentation mention one); it is read by the *kernel's own EFI
  # stub* from the "dtb=" command line option, which this kernel enables via
  # CONFIG_EFI_ARMSTUB_DTB_LOADER=y (kernel/6.18/config.fragment).
  #
  # "dtb=" is resolved by drivers/firmware/efi/libstub/file.c: leading slashes
  # are stripped and the path is opened on THE VOLUME THE KERNEL CAME FROM
  # (efi_open_volume(image)), with a device-path attempt first.  Hence:
  #   - rootfs kernel  -> "dtb=boot/a3.dtb"  = /boot/a3.dtb on the rootfs
  #   - ESP kernel     -> "dtb=a3.dtb"       = /a3.dtb on the ESP
  # Writing "dtb=/a3.dtb" for the rootfs kernel would look for /a3.dtb *on the
  # rootfs* and fail: the ESP path cannot be reached from there.  The kernel
  # also ignores "dtb=" entirely when UEFI Secure Boot is on (fdt.c:249) - it
  # is off on this board (no SecureBoot variables in the firmware at all).
  #
  # The kernel command lines below are the only copy of them: there is no
  # grub.cfg to keep in sync any more.
  # -------------------------------------------------------------------------
  cat > "$WORK/refind.conf.in" <<'REFINDCONF'
#
# rEFInd configuration for the OPPO A3 (MT6771) -- generated by
# Tools/mkesp.sh -r, do not edit on the ESP: rebuild esp-refind.img instead.
#
# This is the only boot configuration on the ESP: there is no GRUB on it and no
# second menu behind this one.  Every entry is written here by hand, and
# "scanfor manual" below makes sure nothing else is added automatically.
#

# No second row: rEFInd draws its tools - shell, about, reboot, shutdown and
# friends - in a row under the operating systems (refind.conf-sample calls it
# "the function icons in the second row"). Three reasons to turn it off, in
# order of weight:
#   1. it cannot be reached on this board at all - moving between rows is
#      Up/Down, and the volume keys send Left/Right (entry 5/6 below);
#   2. on a screen this narrow it competes for the same horizontal space,
#      pushing the OS entries onto a second line of their own;
#   3. an uncommented sentence after "showtools" is NOT a comment: rEFInd parses
#      every word after the token as a tool name (config.c, the showtools
#      branch) and prints " unknown showtools flag: 'line'" and one such line per
#      word on the console at every boot. That is what this used to do - keep
#      the prose on '#'-lines and the directive bare.
showtools

# The little drive-shaped badge rEFInd stamps on the corner of each big icon
# says which volume that entry lives on, which is noise here: every entry is on
# this machine's own eMMC or its card. "badges" is one of the hideui tokens.
hideui badges

# Seconds before the default entry is booted.  Set 0 to stop and wait forever,
# or a small number to make unattended boots reach the default faster.
timeout @REFIND_TIMEOUT@

# Which entry is preselected/hit on timeout: any unique substring of its title.
# Change to a substring of another entry's title to make that one the default -
# it has to match exactly ONE entry (another system, or "Reboot"/"Shut down",
# which are ordinary entries here).
default_selection "@REFIND_DEFAULT@"

# No log_level here on purpose.  rEFInd 0.14.2 cannot create the file from
# scratch: StartLogging() calls RotateLogFile() first, which returns
# EFI_NOT_FOUND when refind.log does not exist yet, and the code only opens the
# file when that call SUCCEEDS (log.c, StartLogging).  On a fresh ESP that means
# no log is ever written, so the option would be dead weight.  Diagnostics are
# done with "textonly" (see the graphics note below) instead.

# Never write rEFInd's own variables (PreviousBoot, HiddenTags, ...) to NVRAM.
# This board has a plain variable store and nothing to gain from the writes;
# rEFInd treats a failed NVRAM write as an error worth reporting.
use_nvram false

# ---------------------------------------------------------------------------
# Graphics mode is ON: rEFInd draws its normal icon row and graphical menu.
#
# What turns it on is not a setting here, it is the icons/ directory next to
# the binary (this image installs it as EFI/BOOT/icons, the default location;
# configfile.html, icons_dir: "if no icons directory is found (either icons or
# one specified by icons_dir), rEFInd switches to text-only mode, as if
# textonly had been specified").
#
# Risk, stated plainly: upstream says the ARM64 graphics path is untested on
# real hardware - NEWS.txt, ARM64 port: "I couldn't get QEMU to create a video
# card, so I used a serial terminal, which means that the graphics features are
# untested -- I ran rEFInd with 'textonly' uncommented in refind.conf."  On this
# board the graphics path uses the same GOP that GraphicsConsoleDxe already
# drives for GRUB, which is an argument, not a test.
#
# Escape hatch: rebuild with REFIND_TEXTONLY=1 (writes the "textonly" line below
# and installs no icons), or edit this file on the ESP and add "textonly".
# Nothing else in this configuration depends on the mode.
#
# Knobs left at their upstream defaults on purpose:
#   banner <file>            replaces rEFInd's built-in banner with an image.
#                            The built-in banner is the rEFInd artwork drawn by
#                            rEFInd itself, so no image file is shipped for it.
#   banner_scale noscale     the other value, fillscreen, stretches the banner
#                            over the whole panel; noscale is the default.
#   resolution <w> <h>       unset = keep the GOP mode the firmware set up.  A
#                            mode that is valid for the GPU but not for this
#                            panel blanks the screen ("your monitor will go
#                            blank until you've booted an OS that resets the
#                            video mode", configfile.html) - do not put "max"
#                            here on a phone panel.
#   icons_dir <dir>          default "icons", relative to the rEFInd binary, so
#                            \EFI\BOOT\icons is found without this line.  Set it
#                            only to use a different directory.
#   use_graphics_for +linux  keeps the screen in graphics mode while the Linux
#                            EFI stub loads, which also hides the kernel's boot
#                            messages.  Its documented need is exactly one
#                            firmware (some Gigabyte boards hang without it);
#                            ours is not known to need it, and the boot messages
#                            are the main debugging aid on a phone with no
#                            serial console, so it stays commented out.
#   timeout                  is a global option and works in both modes; the
#                            countdown is simply drawn instead of echoed.
#use_graphics_for +linux
@REFIND_TEXTONLY@

# Which classes of volumes to scan.  NOT "manual" alone:
#
#   A manual-only scan leaves the menu holding nothing but the stanzas below,
#   and when those entries cannot be resolved (the microSD one cannot - see the
#   volume note further down) rEFInd ends up with an empty menu and simply
#   returns to the firmware, which then falls back to its built-in UEFI Shell.
#   That is exactly what a "scanfor manual" build did on hardware: no rEFInd at
#   all, straight to the Shell.  internal/external keep the menu non-empty.
#
#   What keeps the *automatic* entries out is the line below, not this one:
#   with scan_all_linux_kernels false rEFInd only ever treats *.efi files as
#   loaders, so no kernel is discovered on any volume - our kernels are "Image"
#   with no extension.  The remaining .efi files on this ESP are rEFInd itself
#   (skipped) and \EFI\tools\* (skipped by rEFInd's own EFI\tools exemption),
#   so the menu is exactly the hand-written entries plus, without the
#   dont_scan_files line below, /A3EmmcInfo.efi.
#
# manual = the stanzas below, internal = EFI programs on this ESP, external =
# USB sticks, optical = CD/DVD.  No "firmware": the Boot#### list is not useful
# here and duplicates entries.
scanfor manual,internal,external,optical

# Only *.efi files count as loaders (see above).  Do not turn this on: every
# extension-less kernel rEFInd found would arrive without our command line -
# no dtb=, no console= - and boot to a panic.
scan_all_linux_kernels false

# The one file rEFInd would still turn into a boot entry of its own:
# /A3EmmcInfo.efi sits in the ESP root, and with "internal" in scanfor rEFInd
# scans every volume's root directory for EFI executables (scan.c:1129,
# ScanLoaderDir(Volume, L"\\", MatchPatterns)) - so it showed up as
# "Boot a3emmcinfo.efi from A3ESP".  It is a Shell diagnostic that startup.nsh
# runs by path; it must not be a menu entry.
#
# \EFI\tools\* needs no line here: rEFInd skips that directory by name
# (scan.c:1136), which is exactly why the reboot/shutdown applications live
# there.  The rEFInd binary itself is skipped as the running image.
dont_scan_files + A3EmmcInfo.efi

# ---------------------------------------------------------------------------
# 1) Default: the kernel installed in the root filesystem /boot.  Needs a filesystem driver for the rootfs
#    (ext4_aa64.efi), otherwise rEFInd cannot open the volume and this entry
#    reports an error - pick entry 2 or 3 in that case.
#
#    volume = the GPT partition GUID of p44 (rootfs), the same value the
#    kernel command line uses as root=PARTUUID=.  It is stable across rootfs
#    rebuilds because the partition table is fixed by docs/porting.md.
# ---------------------------------------------------------------------------
menuentry "1) fnOS: kernel from the eMMC rootfs /boot" {
    icon /EFI/BOOT/icons/os_fnos.png
    volume 6FCE83A6-5273-4748-1145-C205EBB4B8AD
    loader \boot\Image
    options "a3_kernel=prod dtb=boot/a3.dtb root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
}

# ---------------------------------------------------------------------------
# 2) Rollback: the released kernel that the ESP itself carries (/a3-Image +
#    /a3.dtb, present when the image was built with ESP_EMBED_KERNEL=1).
#    Same pair, same command line as the rootfs entry.
#    Reads only the ESP, so it works even if no filesystem driver loads.
#    Note: /lib/modules inside the rootfs belongs to the rootfs kernel, so
#    this entry is for getting a broken rootfs kernel out of the way.
# ---------------------------------------------------------------------------
menuentry "2) fnOS rollback: the released kernel on the ESP (/a3-Image)" {
    icon /EFI/BOOT/icons/os_fnos_backup.png
    loader \a3-Image
    options "a3_kernel=rollback dtb=a3.dtb root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
}

# ---------------------------------------------------------------------------
@REFIND_TF_ENTRY@

# ---------------------------------------------------------------------------
# 5) Restart and 6) shut down, as ORDINARY menu entries.
#
# Why they are EFI applications and not rEFInd's own "reboot"/"shutdown":
# those two are *tools*, and rEFInd draws tools in the second row of the menu
# (refind.conf-sample: "the function icons in the second row").  Moving between
# rows needs Up/Down.  This board has three buttons - volume up, volume down and
# power - and the firmware maps the volume keys to Left/Right
# (MediaTekPkg/Library/KeypadDeviceImplLib, through GenericKeypadDeviceDxe and
# KeypadDxe), which move within one row only.  The tool row is therefore
# unreachable, and so were reboot and shutdown.  "showtools" above turns the row
# off entirely rather than showing icons nobody can reach.
#
# A rEFInd "loader" can point at any EFI application, not just at a kernel, and
# such an entry is a normal first-row entry.  So the two operations became two
# tiny UEFI applications built from this tree
# (Silicon/MediaTek/MediaTekPkg/Applications/A3Reboot and .../A3Shutdown, listed
# in a3.dsc [Components]) and installed here as \EFI\tools\*.efi.  Menu entries
# 5 and 6 are then reachable by walking Left/Right, exactly like the systems.
# They are deliberately NOT in the firmware volume (a3.fdf): the firmware never
# launches them.
#
# What they do is one runtime-services call each - ResetSystem(EfiResetCold) /
# ResetSystem(EfiResetShutdown) - which this platform implements as PSCI
# SYSTEM_RESET / SYSTEM_OFF (ResetSystemLib in MediaTekCommonDsc.inc is
# ArmSmcPsciResetSystemLib), including the caveat: if the vendor firmware turns SYSTEM_OFF into a halt,
# the screen only goes dark and a long power-button press finishes the job.
#
# Icons: rEFInd 0.14.2 has no func_reboot.png.  The full function-icon set in
# Tools/fetch-refind.sh is func_about / bootorder / csr_rotate / exit / firmware /
# hidden / install / reset / shutdown - so "reset" is the reboot icon.  Naming an
# icon here does not make it small: those two sizes are 128x128 for OS entries
# and 48x48 for the second-row tools (configfile.html, big_icon_size /
# small_icon_size), and these are first-row entries, so func_reset.png and
# func_shutdown.png are drawn at the big size like every other menu icon.
# ---------------------------------------------------------------------------
menuentry "5) Reboot" {
    icon /EFI/BOOT/icons/func_reset.png
    loader \EFI\tools\A3Reboot.efi
}

menuentry "6) Shut down" {
    icon /EFI/BOOT/icons/func_shutdown.png
    loader \EFI\tools\A3Shutdown.efi
}
REFINDCONF

  # The two values are validated above; substitute them without touching the
  # backslashes and quotes of the stanzas.
  # The microSD entry is only real when REFIND_TF_VOLUME was supplied; otherwise
  # @REFIND_TF_ENTRY@ expands to a commented template the user can fill in on the
  # ESP without rebuilding. Written to a file and spliced with sed's r/d because
  # the entry is several lines and a s||| replacement would have to escape them.
  if [ -n "$REFIND_TF_VOLUME" ]; then
    cat > "$WORK/tf_entry.txt" <<TFENTRY
# 3) Self-contained: kernel, device tree and root filesystem all on the card.
#
#    Why the card carries a GPT: "volume <name>" has to resolve while refind.conf
#    is parsed, and at that moment the only drivers loaded are the firmware's own
#    (FAT). The three identities rEFInd can match are the GPT partition GUID, the
#    GPT partition name and a filesystem label (lib.c:1891). A GPT partition name
#    is read by rEFInd out of the partition table itself - the HD() device path
#    gives the partition GUID, the table entry gives the name (lib.c:1048-1051) -
#    so it needs no filesystem driver and is available at parse time. An msdos
#    table has no name field at all (16-byte entries: boot flag, CHS, type, LBA,
#    size), and the kernel's synthesised PARTUUID is not something rEFInd knows.
#
#    The card is a counterfeit 62.9 GB part with ~310 MB of real storage, so the
#    backup GPT header sits past the real capacity and stays invalid forever.
#    That is fine: rEFInd never reads it - gpt.c:112, "does NOT resort to using
#    the backup data if the primary data structures are damaged".
#
#    No setup step on the card: the value baked in below is the partition GUID
#    the table already carries, which is also what the kernel reports as
#    PARTUUID (blkid -o value -s PARTUUID /dev/mmcblk1p1). Re-creating the
#    partition table changes it, and this value has to be updated with it.
#
#    The card must carry \boot\Image with \boot\a3.dtb beside it ("dtb=" is
#    resolved by the kernel's own EFI stub, on the volume the kernel came from).
#

# Same root filesystem, different kernel: the released image the ESP carries.
# The pair that needs nothing from the card except the root filesystem - use it
# when the kernel on the card is the thing being debugged, or when the card is
# reflashed and \boot\Image is missing.
menuentry "3) Alpine: kernel and root filesystem on the microSD card" {
    icon /EFI/BOOT/icons/os_alpine.png
    volume $REFIND_TF_VOLUME
    loader \boot\Image
    options "a3_kernel=prod dtb=boot/a3.dtb root=/dev/mmcblk1p1 rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
}

menuentry "4) Alpine: kernel from the ESP, root filesystem on the microSD card" {
    icon /EFI/BOOT/icons/os_alpine.png
    loader \a3-Image
    options "a3_kernel=rollback dtb=a3.dtb root=/dev/mmcblk1p1 rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
}
TFENTRY
    echo "   microSD entry: enabled, root=$REFIND_TF_VOLUME"
  else
    cat > "$WORK/tf_entry.txt" <<'TFENTRY'
# Template only, disabled: boot the kernel and root filesystem on the microSD
# card. rEFInd identifies a volume by GPT partition GUID, GPT partition name or a
# filesystem label, and the card is prepared by the user, so the name cannot be
# baked in here. Give the partition a name and rebuild with
#   REFIND_TF_VOLUME=/dev/mmcblk1p1 Tools/mkesp-refind.sh
# or edit refind.conf on the ESP: get the label with
#   blkid -s LABEL -o value /dev/mmcblk1p1
# put it on a volume line and delete the leading "#".
# rEFInd matches a volume by partition label, partition name, partition GUID
# or filesystem UUID. This card used to be partitioned msdos, so it had no GPT
# name or GUID, and rEFInd's ext4 driver does not report the filesystem's label,
# so the label never resolved and rEFInd fell back to the default volume, found
# no /boot/Image there and said "Invalid loader file". Converting the card to
# GPT (sgdisk --mbrtogpt, partition start unchanged, filesystem untouched) gives
# it a partition GUID, which is what REFIND_TF_VOLUME now carries.
# Note that with a volume line, "dtb=" resolves on THAT volume, so
# dtb=boot/a3.dtb assumes the card's rootfs carries /boot/a3.dtb too.
#
# menuentry "Alpine (microSD, root on TF)" {
#     volume a3-alpine
#     loader /boot/Image
#     options "dtb=boot/a3.dtb root=/dev/mmcblk1p1 rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
# }
TFENTRY
    echo "   microSD entry: template only (set REFIND_TF_VOLUME to enable)"
  fi

  # The @REFIND_TEXTONLY@ line is the only trace of the mode in the file: with
  # REFIND_TEXTONLY=1 it becomes rEFInd's "textonly" option, otherwise the line
  # disappears (a leftover "@REFIND_...@" would make rEFInd report an unknown
  # token on every boot, and check-refind-esp.sh greps for one).
  if [ "$REFIND_TEXTONLY" = 1 ]; then
    TEXTONLY_SED='s/^@REFIND_TEXTONLY@$/textonly/'
  else
    TEXTONLY_SED='/^@REFIND_TEXTONLY@$/d'
  fi

  sed -e "/@REFIND_TF_ENTRY@/r $WORK/tf_entry.txt" \
      -e "/@REFIND_TF_ENTRY@/d" \
      -e "$TEXTONLY_SED" \
      -e "s/@REFIND_TIMEOUT@/$REFIND_TIMEOUT/" \
      -e "s|@REFIND_DEFAULT@|$REFIND_DEFAULT|" \
      "$WORK/refind.conf.in" > "$WORK/refind.conf"

  mcopy -o -i "$OUT" "$WORK/refind.conf" ::/EFI/BOOT/refind.conf \
    || { echo "mcopy refind.conf failed" >&2; exit 1; }
  mcopy -o -i "$OUT" "$WORK/refind.conf" ::/EFI/refind/refind.conf \
    || { echo "mcopy refind.conf (EFI/refind) failed" >&2; exit 1; }

  if [ -n "$REFIND_DRIVERS" ]; then
    mmd -i "$OUT" ::/EFI/BOOT/drivers_aa64 ::/EFI/refind/drivers_aa64
    REFIND_NDRV=0
    for d in "$REFIND_DRIVERS"/*.efi ; do
      [ -f "$d" ] || continue
      mcopy -o -i "$OUT" "$d" "::/EFI/BOOT/drivers_aa64/$(basename "$d")" \
        || { echo "mcopy $(basename "$d") failed" >&2; exit 1; }
      mcopy -o -i "$OUT" "$d" "::/EFI/refind/drivers_aa64/$(basename "$d")" \
        || { echo "mcopy $(basename "$d") failed" >&2; exit 1; }
      REFIND_NDRV=$((REFIND_NDRV + 1))
    done
    echo "   filesystem drivers: $REFIND_NDRV file(s) from $REFIND_DRIVERS"
    if [ "$REFIND_NDRV" = 0 ]; then
      echo "   warning: no *.efi in $REFIND_DRIVERS - rEFInd will only read FAT" >&2
      echo "   warning: entry 1 (rootfs /boot/Image) will fail without ext4_aa64.efi" >&2
    fi
  else
    echo "   warning: no -R drivers dir, rEFInd will only read the ESP (FAT)" >&2
    echo "   warning: entry 1 (rootfs /boot/Image) needs ext4_aa64.efi" >&2
  fi

  # Icons.  These are what keeps rEFInd in graphics mode: it looks for an
  # icons/ directory next to its own binary, and without one it silently drops
  # to text mode (configfile.html, icons_dir).  Both copies are written for the
  # same reason the drivers are: EFI/BOOT is where the binary is, EFI/refind is
  # where people look for it, and ~0.6 MiB twice is nothing against a 400 MiB
  # ESP.  Only the flat *.png files and the licenses/ texts are installed - the
  # icons README (and a .DS_Store, should one ever appear upstream) is not menu
  # material.
  REFIND_NINST=0
  if [ "$REFIND_TEXTONLY" = 0 ] && [ "$REFIND_NICON" -gt 0 ]; then
    mmd -i "$OUT" ::/EFI/BOOT/icons ::/EFI/refind/icons
    for _f in "$REFIND_ICONS"/*; do
      [ -f "$_f" ] || continue
      case "$(basename "$_f")" in
        *.png) : ;;
        *) continue ;;
      esac
      _b=$(basename "$_f")
      mcopy -o -i "$OUT" "$_f" "::/EFI/BOOT/icons/$_b" \
        || { echo "mcopy icons/$_b failed" >&2; exit 1; }
      mcopy -o -i "$OUT" "$_f" "::/EFI/refind/icons/$_b" \
        || { echo "mcopy icons/$_b failed" >&2; exit 1; }
      REFIND_NINST=$((REFIND_NINST + 1))
    done
    # Our own branding for the two systems on this board. rEFInd has no Alpine
    # icon and nothing resembling fnOS, so these are generated from each project's
    # logo (fnOS: the horn mark with the Chinese wordmark cropped off; Alpine: the
    # hexagon with the wordmark cropped off), 256x256 with a transparent
    # background so they stay sharp at any icon size rEFInd picks.
    for _f in "$(dirname "$0")/assets/refind"/*.png; do
      [ -f "$_f" ] || continue
      _b=$(basename "$_f")
      mcopy -o -i "$OUT" "$_f" "::/EFI/BOOT/icons/$_b" \
        || { echo "mcopy brand icon $_b failed" >&2; exit 1; }
      mcopy -o -i "$OUT" "$_f" "::/EFI/refind/icons/$_b" \
        || { echo "mcopy brand icon $_b failed" >&2; exit 1; }
      REFIND_NINST=$((REFIND_NINST + 1))
    done
    if [ -d "$REFIND_ICONS/licenses" ]; then
      mmd -i "$OUT" ::/EFI/BOOT/icons/licenses ::/EFI/refind/icons/licenses
      for _f in "$REFIND_ICONS"/licenses/*; do
        [ -f "$_f" ] || continue
        _b=$(basename "$_f")
        mcopy -o -i "$OUT" "$_f" "::/EFI/BOOT/icons/licenses/$_b" \
          || { echo "mcopy icons/licenses/$_b failed" >&2; exit 1; }
        mcopy -o -i "$OUT" "$_f" "::/EFI/refind/icons/licenses/$_b" \
          || { echo "mcopy icons/licenses/$_b failed" >&2; exit 1; }
      done
    fi
    echo "   icons: $REFIND_NINST png(s) from $REFIND_ICONS"
    echo "          -> /EFI/BOOT/icons and /EFI/refind/icons (graphics mode)"
  elif [ "$REFIND_TEXTONLY" = 0 ]; then
    echo "   warning: graphics mode is on but there are no icons to install -" >&2
    echo "   warning: rEFInd will fall back to text mode by itself" >&2
  else
    echo "   icons: skipped, text mode requested (REFIND_TEXTONLY=1)"
  fi

  # What the payload left free.  The icons are the newest thing on this ESP and
  # "does it still fit" is the question every added file raises.  mdir's byte
  # counts carry thousand separators whose character depends on the locale, so
  # the digits are glued back together instead of trusting one column.
  _free=$(mdir -i "$OUT" ::/ 2>/dev/null | awk '/bytes free/ {
    s = "";
    for (i = 1; i < NF - 1; i++) s = s $i;
    gsub(/[,. ]/, "", s);
    print s;
  }') || _free=""
  case "${_free:-}" in
    ''|*[!0-9]*) _free="" ;;
  esac
  if [ -n "$_free" ]; then
    echo "   ESP free space: $_free bytes (image is ${SIZE_MB} MiB)"
  fi

  echo "   default_selection: \"$REFIND_DEFAULT\", timeout ${REFIND_TIMEOUT}s"
fi

echo "== done: $OUT =="
if [ -n "$REFIND" ]; then
  mdir -i "$OUT" ::/ ::/EFI/BOOT ::/EFI/refind
else
  mdir -i "$OUT" ::/ ::/EFI/BOOT
fi
