#!/bin/sh
# Build the rEFInd *variant* ESP image: esp-refind.img.
#
# This is a thin wrapper around Tools/mkesp.sh: every argument is passed
# through untouched, and all it adds is
#   -r <refind_aa64.efi>   (default: Tools/prebuilt/refind/refind_aa64.efi,
#                           fetched by Tools/fetch-refind.sh)
#   -R <drivers_aa64 dir>  (default: Tools/prebuilt/refind/drivers_aa64 when it
#                           exists, so the rootfs-kernel entry can read ext4)
#   -o esp-refind.img      (only when the caller did not pass -o)
#
# The plain esp-dvd.img is produced by Tools/fetch-debian-dvd-esp.sh without
# this wrapper and is not affected by anything in this file: mkesp.sh only
# touches the image differently when -r is given.
#
# Examples
#   Tools/fetch-refind.sh                                  # once, needs network
#   Tools/mkesp-refind.sh -g /tmp/grubaa64.efi -k /tmp/vmlinuz -i /tmp/initrd.gz \
#                         -A kernel-bundle/boot/Image -B kernel-bundle/boot/a3.dtb
#
#   # original GRUB menu as the default instead of the direct kernel entry:
#   REFIND_DEFAULT=GRUB REFIND_TIMEOUT=3 Tools/mkesp-refind.sh -g ...
set -eu

SELF=$(cd "$(dirname "$0")" && pwd)

REFIND_EFI=${REFIND_EFI:-$SELF/prebuilt/refind/refind_aa64.efi}
if [ ! -f "$REFIND_EFI" ]; then
  echo "refind binary not found: $REFIND_EFI" >&2
  echo "run Tools/fetch-refind.sh first (REFIND_FETCH_DRIVERS=1 to get the drivers)" >&2
  exit 1
fi

# Drivers are optional, but without ext4_aa64.efi rEFInd cannot read the
# rootfs and its default entry (the /boot/Image one) will fail.  Ship them
# whenever fetch-refind.sh put them next to the binary.
if [ -z "${REFIND_DRIVERS:-}" ] && [ -d "$SELF/prebuilt/refind/drivers_aa64" ]; then
  REFIND_DRIVERS=$SELF/prebuilt/refind/drivers_aa64
fi

# Default the output name only when -o was not given.
have_o=0
for a in "$@"; do
  [ "$a" = "-o" ] && have_o=1
done
if [ "$have_o" = 0 ]; then
  set -- -o esp-refind.img "$@"
fi

echo "== rEFInd variant: $REFIND_EFI =="
if [ -n "${REFIND_DRIVERS:-}" ]; then echo "   drivers: $REFIND_DRIVERS"; fi

if [ -n "${REFIND_DRIVERS:-}" ]; then
  exec sh "$SELF/mkesp.sh" -r "$REFIND_EFI" -R "$REFIND_DRIVERS" "$@"
else
  exec sh "$SELF/mkesp.sh" -r "$REFIND_EFI" "$@"
fi
