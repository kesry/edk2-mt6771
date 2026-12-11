#!/bin/sh
# Fetch the aarch64 rEFInd build (and optionally its aa64 filesystem drivers)
# used by the esp-refind.img variant.
#
# Upstream: https://github.com/techysy/rEFInd (branch master).  Only the
# prebuilt package directories are used; nothing is compiled here, because a
# rEFInd build needs a full GNU-EFI/EDK2 ARM64 setup and the prebuilt binary is
# the same one upstream ships.
#
# What the fork actually contains (verified against the repository tree):
#
#   refind-bin-0.14.2/refind/refind_aa64.efi        258,280 B  <- used here
#   refind-bin-0.14.2/refind/drivers_aa64/*.efi     173,904 B  six drivers
#   refind-bin-0.11.4/refind/refind_aa64.efi        202,624 B  older build
#   EFI/rEFInd/refind_x64.efi                       208,776 B  x64 ONLY
#
# i.e. the aarch64 build exists only under refind-bin-<ver>/refind/, not under
# EFI/rEFInd/.  Both binaries are PE32+ with machine type 0xaa64 (checked with
# od below); 0.14.2 is used because it is the newer of the two.
#
# Filesystem drivers in 0.14.2 (all aa64, all listed in the fork):
#   btrfs, ext2 (also handles ext3), ext4, hfs (HFS+), iso9660, reiserfs
# There is NO ntfs_aa64.efi in 0.14.2 - upstream dropped the NTFS driver.
# The 0.11.4 package still has one (27,488 B) if it is ever needed; mixing
# versions is documented in docs/boot-flow.md and is not done by default.
#
# Usage:
#   Tools/fetch-refind.sh                          # just refind_aa64.efi
#   REFIND_FETCH_DRIVERS=1 Tools/fetch-refind.sh   # + the six aa64 drivers
#   REFIND_DIR=/some/dir Tools/fetch-refind.sh     # where to put them
#
# Output goes to Tools/prebuilt/refind/ by default (git-ignored), which is
# where Tools/mkesp-refind.sh looks for it.
set -eu

VERSION=${REFIND_VERSION:-0.14.2}
REPO=techysy/rEFInd
BRANCH=${REFIND_BRANCH:-master}
SELF=$(cd "$(dirname "$0")" && pwd)
DEST=${REFIND_DIR:-$SELF/prebuilt/refind}
PKG="refind-bin-$VERSION"

[ "$VERSION" = "0.14.2" ] || { echo "only 0.14.2 has pinned checksums; set REFIND_VERSION=0.14.2" >&2; exit 1; }

# sha256 of every file we install.  Pinning them means a changed/compromised
# upstream (or a broken mirror) fails the build instead of silently producing
# an unbootable ESP.
SHA_REFIND=e4857d95bb92ff9779cba024c98855c877dd9888c3dd473ed1aa5072744bae36
SHA_btrfs=511fb0eb6d47336b8010f806777360bdffb14abcdea8d4c783788407d2a218b7
SHA_ext2=b55318b83988745228782e4ffcfa9ac617fee0a78e540f4b19d3e1030be40944
SHA_ext4=f50b2227d845dfb5e228bde4d01b9c8c0b689e7cce95b91af375b5f9f2d61e44
SHA_hfs=9a3131b29a81568ada463ffe46edb801652b25883870ae866f73cdc6afce0a9e
SHA_iso9660=82e40865eb1a01d6a6d64fb042ef032fe61cfb8a001826f5c8de3ce2bfec6c84
SHA_reiserfs=0edd8f9448a317029b4b7050a2d5a06022359bf14a52c8cde04e52733bd14e44

sha256_of() { sha256sum "$1" | cut -d' ' -f1; }

# aarch64 = PE machine type 0xaa64 at pe+4.  od prints a 16-bit word in host
# byte order; on the x86_64 build hosts/CI runners this reads back as "aa64".
# A wrong endianness would make this print 64aa, which fails just as well.
check_aa64() {
  pe=$(od -An -tu4 -j 60 -N4 "$1" | tr -d ' \n')
  [ -n "$pe" ] || return 1
  mach=$(od -An -tx2 -j $((pe + 4)) -N2 "$1" | tr -d ' \n')
  [ "$mach" = "aa64" ]
}

# fetch <path-in-repo> <output> <expected sha256>
fetch() {
  _path=$1
  _out=$2
  _want=$3
  if [ -f "$_out" ] && [ "$(sha256_of "$_out")" = "$_want" ]; then
    echo "   cached   $_out"
    return 0
  fi
  _try=0
  while [ "$_try" -lt 3 ]; do
    _try=$((_try + 1))
    # GitHub's API endpoint is tried first: raw.githubusercontent.com drops
    # connections often enough from CI that a single-source fetch flaps.
    for _url in \
      "https://api.github.com/repos/$REPO/contents/$_path?ref=$BRANCH" \
      "https://raw.githubusercontent.com/$REPO/$BRANCH/$_path"
    do
      rm -f "$_out.part"
      if curl -fsSL --retry 2 --retry-all-errors --retry-delay 3 --max-time 180 \
           -H "Accept: application/vnd.github.raw" -o "$_out.part" "$_url" \
         && [ -s "$_out.part" ]; then
        _got=$(sha256_of "$_out.part")
        if [ "$_got" = "$_want" ]; then
          mv "$_out.part" "$_out"
          echo "   ok       $_path ($(wc -c <"$_out" | tr -d ' ') bytes)"
          return 0
        fi
        echo "   sha256 mismatch from $_url" >&2
        echo "     want $_want" >&2
        echo "     got  $_got" >&2
        rm -f "$_out.part"
      else
        echo "   fetch failed (attempt $_try): $_url" >&2
        rm -f "$_out.part"
      fi
    done
    sleep 3
  done
  echo "cannot fetch $_path after 3 attempts on 2 URLs" >&2
  return 1
}

mkdir -p "$DEST"
echo "== fetching rEFInd $VERSION aarch64 from $REPO =="

fetch "$PKG/refind/refind_aa64.efi" "$DEST/refind_aa64.efi" "$SHA_REFIND"
check_aa64 "$DEST/refind_aa64.efi" || { echo "$DEST/refind_aa64.efi is not an aarch64 PE image" >&2; exit 1; }

if [ "${REFIND_FETCH_DRIVERS:-0}" = "1" ]; then
  echo "== fetching the aa64 filesystem drivers =="
  mkdir -p "$DEST/drivers_aa64"
  for d in btrfs ext2 ext4 hfs iso9660 reiserfs; do
    eval "_want=\$SHA_$d"
    fetch "$PKG/refind/drivers_aa64/${d}_aa64.efi" "$DEST/drivers_aa64/${d}_aa64.efi" "$_want"
    check_aa64 "$DEST/drivers_aa64/${d}_aa64.efi" \
      || { echo "$d driver is not an aarch64 PE image" >&2; exit 1; }
  done
else
  echo "   drivers not requested (REFIND_FETCH_DRIVERS=1 to get them)"
  echo "   without them rEFInd can only read the ESP (FAT) and the"
  echo "   'rootfs /boot/Image' entry in refind.conf cannot work"
fi

echo "== rEFInd ready in $DEST =="
ls -l "$DEST"
if [ -d "$DEST/drivers_aa64" ]; then ls -l "$DEST/drivers_aa64"; fi
echo "Now build the image with: Tools/mkesp-refind.sh -g <grub.efi> ..."
