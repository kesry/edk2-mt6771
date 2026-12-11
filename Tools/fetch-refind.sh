#!/bin/sh
# Fetch the aarch64 rEFInd build (and optionally its aa64 filesystem drivers)
# used by the esp-refind.img variant, plus by default the icon set that is what
# puts rEFInd into *graphics* mode (icons + graphical menu) instead of text.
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
#   refind-bin-0.14.2/refind/icons/*                571,962 B  77 files <- used here
#   refind-bin-0.14.2/refind/icons/licenses/*.txt    68,116 B   4 files <- used here
#   refind-bin-0.14.2/banners/*                      37,717 B  not fetched (see below)
#   refind-bin-0.11.4/refind/refind_aa64.efi        202,624 B  older build
#   EFI/rEFInd/refind_x64.efi                       208,776 B  x64 ONLY
#   EFI/rEFInd/icons/*                              508,773 B  the x64 package's set
#
# i.e. the aarch64 build exists only under refind-bin-<ver>/refind/, not under
# EFI/rEFInd/.  Both binaries are PE32+ with machine type 0xaa64 (checked with
# od below); 0.14.2 is used because it is the newer of the two.
#
# The icons come from refind-bin-0.14.2/refind/icons/ - the *same package* as
# the binary that gets installed - and not from EFI/rEFInd/icons/, which belongs
# to the x64 package: a different set (that one has no vol_efi.png, os_uefi.png,
# os_endeavouros.png, os_manjaro.png, func_bootorder.png or func_install.png)
# with a different README.  rEFInd looks icons up by file name and simply draws
# its default tag for a name it does not find, so a mismatch would not break a
# boot, but matching the installed version costs nothing.
#
# Why the icons are fetched at all: rEFInd defaults to graphics mode, and an
# icons directory next to the binary is exactly what makes that happen -
# docs/refind/configfile.html, icons_dir: "if no icons directory is found
# (either icons or one specified by icons_dir), rEFInd switches to text-only
# mode, as if textonly had been specified."  So the icons are not decoration
# here, they are the switch.  Tools/mkesp.sh copies them to /EFI/BOOT/icons and
# /EFI/refind/icons; REFIND_TEXTONLY=1 over there puts the old text-only image
# back (textonly line, no icons).
#
# No banner is fetched: rEFInd's default banner (the rEFInd icon plus its name)
# is drawn by rEFInd itself, and a "banner" file only replaces it with an image.
# The package's banners/refind_banner.png is the same artwork, so shipping it
# would add a PNG decode to the untested ARM64 graphics path for no visible
# change.  "banner" / "banner_scale" are documented in the generated
# refind.conf for anyone who wants a custom one.
#
# Filesystem drivers in 0.14.2 (all aa64, all listed in the fork):
#   btrfs, ext2 (also handles ext3), ext4, hfs (HFS+), iso9660, reiserfs
# There is NO ntfs_aa64.efi in 0.14.2 - upstream dropped the NTFS driver.
# The 0.11.4 package still has one (27,488 B) if it is ever needed; mixing
# versions is documented in docs/boot-flow.md and is not done by default.
#
# Usage:
#   Tools/fetch-refind.sh                          # binary + icons (graphics mode)
#   REFIND_FETCH_DRIVERS=1 Tools/fetch-refind.sh   # + the six aa64 drivers
#   REFIND_FETCH_ICONS=0 Tools/fetch-refind.sh     # binary only (text-mode image)
#   REFIND_DIR=/some/dir Tools/fetch-refind.sh     # where to put them
#
# A missing icon is NOT a fatal error: rEFInd only needs the icons *directory*
# to exist to stay in graphics mode, and it draws its default tag for a name it
# cannot find.  Failed icons are reported at the end and can be retried by just
# re-running this script (everything already fetched is checksum-cached).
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
# Graphics mode is the default from here on: the binary's text-only fallback
# is what the image used to be, and mkesp.sh can still be told to use it.
REFIND_FETCH_ICONS=${REFIND_FETCH_ICONS:-1}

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
# Honours three globals so the icon loop can be quieter, faster and less
# chatty towards the API than the files a boot cannot do without:
#   FETCH_TRIES     attempts per URL pair (default 3)
#   FETCH_QUIET     1 = only report problems (default 0 = one line per file)
#   FETCH_RAW_ONLY  1 = skip the API endpoint and go straight to
#                   raw.githubusercontent.com (default 0 = API first)
#   FETCH_MAX_TIME  hard per-request time limit in seconds (default 180); the
#                   icon loop lowers it because no icon is bigger than 20 KiB,
#                   so a stalled connection should not burn three minutes.
fetch() {
  _path=$1
  _out=$2
  _want=$3
  _tries=${FETCH_TRIES:-3}
  if [ -f "$_out" ] && [ "$(sha256_of "$_out")" = "$_want" ]; then
    [ "${FETCH_QUIET:-0}" = "1" ] || echo "   cached   $_out"
    return 0
  fi
  _try=0
  while [ "$_try" -lt "$_tries" ]; do
    _try=$((_try + 1))
    # GitHub's API endpoint is tried first: raw.githubusercontent.com drops
    # connections often enough from CI that a single-source fetch flaps.
    #
    # It is only worth that for the handful of files whose absence breaks a
    # boot.  The icons need ~80 requests, and the anonymous API allows 60 per
    # hour per IP - at which point every remaining icon would spend its first
    # attempt on a 403 whose --retry-all-errors backoff costs seconds.  That
    # turned a 90-second icon fetch into an 11-minute one, so the icon loop
    # sets FETCH_RAW_ONLY=1 and uses the plain raw URL (which has no such
    # limit) with the second attempt as its retry.
    _u1="https://raw.githubusercontent.com/$REPO/$BRANCH/$_path"
    if [ "${FETCH_RAW_ONLY:-0}" = "1" ]; then
      _u2=""
    else
      _u1="https://api.github.com/repos/$REPO/contents/$_path?ref=$BRANCH"
      _u2="https://raw.githubusercontent.com/$REPO/$BRANCH/$_path"
    fi
    for _url in "$_u1" "$_u2"; do
      [ -n "$_url" ] || continue
      rm -f "$_out.part"
      # --connect-timeout and the low --speed-limit/--speed-time pair exist
      # because a stalled TLS connection otherwise sits there until --max-time:
      # on a 20 KiB icon that is three wasted minutes per file, and this script
      # fetches 82 of them.  2 KiB/s over 20 s is far below anything a working
      # link produces, so this only kills transfers that are already dead.
      if curl -fsSL --retry 2 --retry-all-errors --retry-delay 3 \
           --connect-timeout 15 --speed-limit 2048 --speed-time 20 \
           --max-time "${FETCH_MAX_TIME:-180}" \
           -H "Accept: application/vnd.github.raw" -o "$_out.part" "$_url" \
         && [ -s "$_out.part" ]; then
        _got=$(sha256_of "$_out.part")
        if [ "$_got" = "$_want" ]; then
          mv "$_out.part" "$_out"
          [ "${FETCH_QUIET:-0}" = "1" ] \
            || echo "   ok       $_path ($(wc -c <"$_out" | tr -d ' ') bytes)"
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
  echo "cannot fetch $_path after $_tries attempts on 2 URLs" >&2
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

# ---------------------------------------------------------------------------
# The icon set.  This is what selects rEFInd's graphics mode (see the top of
# this file), so it is fetched by default.  Each file is pinned by SHA-256 like
# the binary and the drivers are; the difference is the failure handling: a
# missing icon is recorded and the run continues, because rEFInd only needs the
# icons directory to exist and fills in its default tag for missing names.
#
# Tries are lowered to 2, the per-file chatter is turned off and the API
# endpoint is skipped here: a full set is 82 requests, and the anonymous API
# allows 60 per hour, so asking it first would fail most of them.  Files that
# did make it are cached, so a re-run only asks for the rest.
# ---------------------------------------------------------------------------
if [ "$REFIND_FETCH_ICONS" = "0" ]; then
  echo "   icons not requested (REFIND_FETCH_ICONS=0)"
  echo "   without an icons directory next to the binary rEFInd falls back to"
  echo "   text-only mode, i.e. the image stays as it was before - which is a"
  echo "   valid choice, just not the default one."
else
  echo "== fetching the icon set (this is what puts rEFInd in graphics mode) =="
  mkdir -p "$DEST/icons"
  FETCH_TRIES=2
  FETCH_QUIET=1
  FETCH_RAW_ONLY=1
  FETCH_MAX_TIME=45
  ICON_N=0
  ICON_OK=0
  ICON_BYTES=0
  ICON_FAILED=""
  # The heredoc (not a pipe) keeps this loop in the current shell, so the
  # counters and ICON_FAILED survive it.  Each line is
  #   <sha256>  <path below icons/>
  # i.e. plain file names at the top level plus licenses/<name> for the four
  # licence texts in the icons/licences subdirectory.
  while read -r _sha _rel; do
    case "$_sha" in ''|'#'*) continue ;; esac
    ICON_N=$((ICON_N + 1))
    _out="$DEST/icons/$_rel"
    _sub=$(dirname "$_rel")
    [ "$_sub" = "." ] || mkdir -p "$DEST/icons/$_sub"
    if fetch "$PKG/refind/icons/$_rel" "$_out" "$_sha"; then
      ICON_OK=$((ICON_OK + 1))
      ICON_BYTES=$((ICON_BYTES + $(wc -c <"$_out" | tr -d ' ')))
    else
      ICON_FAILED="$ICON_FAILED $_rel"
      rm -f "$_out"
    fi
  done <<'ICONLIST'
  3302ed75425e56c1dbaf254f8044f977e6783d803769633c8501c1698fe7c3a7  README
  9c6ab2fde739a3154f19e04df801158743dcf818c279ee91195e33c79c91ea7d  arrow_left.png
  66319c7e98dafda2c392f8b3824d3d4143237de16ff650aeb75cfeba82146234  arrow_right.png
  186dba1128df688b514df3187f1ac8d85255cd67ba42699b64f62a58e3276476  boot_linux.png
  24d0150ceafe14acd5db48e1dbec40c7a5e359b17ab7df0308eb5d85c1d054da  boot_win.png
  1bfb50a30f4cdf54cb9be207a19c7f88216b80164aebdab0ceb3fdff1438ac1c  func_about.png
  d7202c5c22eb0bcf368893f19b005504189b1bef3fbc002d57168e07c91b40b0  func_bootorder.png
  c8855c9dc97a5e9d272562aad192da3e65daf2a473d81e40748865a0f7999a0e  func_csr_rotate.png
  22489ab526797f51ec5129e20a809f239865f5bd168ff9cb461739a703875e0e  func_exit.png
  9f91e7e5ae2dca649049aa3ffa3182d7f4b0bc81de9bee4c9eaff80ef6f43d5e  func_firmware.png
  65f0fa974e77b9e4d59daff38a2a31722bcf23825bded24350e691bf2d2d7fda  func_hidden.png
  1dec59832b9b79eca6e6a469b9a59065f4668f8058b765697756bba22fb4f87f  func_install.png
  38b531aa2536b1458d993e8c3e9402d0cae20872408088ad876389bbab2d3647  func_reset.png
  2f6aa26224c155b0d3c87e1f5f2916573f9ffba337963e0bf18ff3be73a8c79e  func_shutdown.png
  3f941b3b89cf7b8370ceb83cc76d2120d471b58735d8ca60238a751a48d7f72f  licenses/cc-3.0.txt
  9348ddfd44da5a127c59141981954746a860ec8e03e0412cf3af7134af0f97e2  licenses/cc-by-sa-4.0.txt
  8177f97513213526df2cf6184d8ff986c675afb514d4e68a404010521b880643  licenses/gpl-2.0.txt
  da7eabb7bafdf7d3ae5e9f223aa5bdc1eece45ac569dc21b3b037520b4464768  licenses/lgpl-3.0.txt
  34a5a99cdac06b2969f3985eb789b7395d02b3df11c2d9863c2048f0936d1cbc  mouse.png
  d010977eab52e2430c72de096adc40571f65bf1fa09fc31048a69dc1d72021ae  os_arch.png
  8f40321eeecfc3b96ff06aa17959fc50d2a7b5f5109c6bf7e7a9a1defba3740a  os_artful.png
  9c5cd9f69437c99fbe5e5bc27812e1d06991d62ff694ab690a81464c3a96e4ee  os_bionic.png
  243751b1284ea0e34fc0afd90bf810519a2ab13ccf51974daf56de8ff7f8ef55  os_centos.png
  ea5ac9c1f0a76e17ae751416847677d3109f56298b2e4ddc6cab9fafff6ef225  os_chakra.png
  dafc9b749c1432c8f34f9873eb1224aae257dac8f8cca58c4e4bad20f2861d8c  os_chrome.png
  d3d6b366457efce32ba5b58314d4e6bba181798d9ff628d2efe4b48d3e324c79  os_clover.png
  6f4e9b6839d3a941e39aa59c50ee93af105333b23ce7b06cfc755b43aad2951a  os_crunchbang.png
  d6baa04a0cf0941eac81713c6a7192a0c90268e1c99c0a538ad6f6ac4001d632  os_debian.png
  49b950311bc86defedf3cef540f1a57557de80a4676c58540c9011b6d3aafa56  os_devuan.png
  1eeee2329fed4dcddec7f597f68037ae392d17c8c00dedb35ca83d44118648a2  os_elementary.png
  d3f818422e12b1b0c921b582f1d56b15a725921472a85b3c0c1f6764d5ff4ec3  os_endeavouros.png
  126218ba09c04d3680345288c20fbf75f2a1c76d606e92b903b3da90642fc421  os_fedora.png
  9e710796433bae10bfba6741831b675869decb269bf4542e22ed15e8e501897a  os_freebsd.png
  4b66c83fd3ed7f6043f046431cf312ed6698ae1b495d18e79837a510c99b0b26  os_frugalware.png
  4928812863318f809aff235c22100feea92aeb356a50a4620a4735c8cbf0ca9e  os_gentoo.png
  1545d17040fcd0beb49efbe9fa3b4729662fce4aa35085e9fed6a2e4cad5cd6b  os_gummiboot.png
  12a3204256beadfaf203df9ec18ef3b7e4c9c6e115d50c29c5c0d1d9da4995fe  os_haiku.png
  2f2835933659eaf786797b5c6119574b0f42fb68cbe6489dec2e9fb729c82954  os_hwtest.png
  80de1dee6e0c9904cfb15d184a40e03460804c9036d7a7a7a9c27890175728f5  os_kubuntu.png
  462ccd890a244a1fc45d4c915cf38b0b02bb1ff5ca414f4f8347cde17fc5091f  os_legacy.png
  0faa0dd0a472f68d2c68f4ad2d3c9d547e5f9feb91248b153ffa296d17849187  os_linux.png
  ac25c3a686962dd52c40fa45e51713740d8e46750001096a99c0c71287174328  os_linuxmint.png
  ef1f7f69718e9d29135177579e9e1810322af4f78d91474fed9f9ce28f16d76e  os_lubuntu.png
  c3164015871fe8e97daaec212966df07ff68c2d5694d25b88d948a040e277de9  os_mac.png
  fb48e9fb98e98c46c3450858b9059d40a6cfa8f89fa81bf2a6c2f5c80a9324ae  os_mageia.png
  136efe5782bdf58a15d5000486061154defd1e00d0c64d5701d2f17ca21f9b90  os_mandriva.png
  57d6bdb5081f0ff9440ffb661f608d0389325c81194355a96477d44fb80a1041  os_manjaro.png
  327520dcef753cdbd1a371ff5d16632091fc2afcc776dbfca1328ed42198d058  os_netbsd.png
  f8f13b74920547ba6f4af83c41732299080ff9fa7674e4fbc6e78cf58c5cc8c9  os_network.png
  11ef8c347271ebd1adbb18f29a404a43141c87c56ce9164723fa9668b822ec8c  os_opensuse.png
  5a599167a17e7389a28c5a2bc330740d370f8cb3e5662bb8dd5d209d78b3c2bc  os_redhat.png
  86dbc8acfa411969220d0af9f966e3723ef72ce54c3e4d8428164d42bd86c8dc  os_refind.png
  c2f824a412417879305ef4f501491120036a6164ed66b142826c5c01e6eb9a06  os_refit.png
  b4ac5b4a9f0f81ededac349374032c1046977a6ce80e45e8922dd255679db9b1  os_slackware.png
  11ef8c347271ebd1adbb18f29a404a43141c87c56ce9164723fa9668b822ec8c  os_suse.png
  1545d17040fcd0beb49efbe9fa3b4729662fce4aa35085e9fed6a2e4cad5cd6b  os_systemd.png
  9d945bd7afd6b98bd93f78ed604f7ee01c740c412be7ec0fc96a9870821f1b86  os_trusty.png
  71f2c74188117a963659aef4430f54623c87c4ad619e8975eaeedefb8eaf3893  os_ubuntu.png
  2fb56647c7227a64f00a014864ceb9ca977c4022d9239af1ce6349a1adc0138f  os_uefi.png
  4f1a8bf0479899f530da7e7a2a646c7042e3ce7e469d68ee54d271c4a74900bd  os_unknown.png
  9eb711c2390a9d815f90ea7f05903fd01ad691f698d612d64881372df8adfa80  os_void.png
  6d55ee07722041ca982afbdc97e75064f13aabd19176abcff081bf10c9eb7e57  os_win.png
  974b6917dad62306427c59a878c1064b94eb5c3dc9ad372ed1f79ca617b292be  os_win8.png
  ff22b0c2664ddf60ac4b26d6bac7c2ffab1e5482010ee455a6539cf10219d773  os_xenial.png
  7830900df08d5be88ab7f916a5224a862de68cf4539eb61c2d5c597ddf2cecd4  os_xubuntu.png
  ea1125c4967727614e3bd51e9b08970e2998146e2e1e11a8ba94bc756a99f452  os_zesty.png
  cbe2ece329700dbaea50243b851d96e5a50c7ccad5a717ec972821272d7aafb8  tool_apple_rescue.png
  d921f1a02a47bacb291a7bb45bfcef883171e84567baec7d4420998718d7dc37  tool_fwupdate.png
  682df0ef2c065aba14368b1adea3c473657569ffec66253b9ac8deff626df117  tool_memtest.png
  e4a1ca162fd6e815c3155a004348daf22ee05af89404da42f9b4db418cd069e3  tool_mok_tool.png
  c92ba2c3b7a2aedde4453fe3aa914214497b89f35b2326b7fbe29d52139f08d3  tool_netboot.png
  a253f2c0e44f8db3e379b88cbf8787fba4a07c55e95f8074b54ba47487c06249  tool_part.png
  548380c55160b41aee49d8db5b48fb1d17f7fa540d739ed98d12dbcff769ab8c  tool_rescue.png
  b19dcc972f2c4a9eb1e60a0fa7845f1d8396d5dd6780e8005f13211f1af98a12  tool_shell.png
  658fe45ca2d38a81c22e5d298ec42790bf9ad665a59196704c9254413c05e61e  tool_windows_rescue.png
  94ee423382deb990b0635ded3f315de1c4480d48057ecbd1933733b578f30aa7  transparent.png
  baade60b844112654b1e3ba1682689a12d5fd0623c17f8234d0181c17ac562f7  vol_efi.png
  72186e7be820f15284b6c7699ae7bcfcdd0b4d3208715129f95dfa5277fea8c4  vol_external.png
  43fa4ee0d5a527edac06f1a5ee5c7cce63d14ec67096954a34909e4a3a27e554  vol_internal.png
  adca1daf5c97ebbd2bef2dda0499c9371ba7edc7ef08ef23ed480c8a99794161  vol_net.png
  65b793a7cad9ba9c71db6c8c3bb6c4806fe604c01d2f810403d6df2bb3e78c30  vol_optical.png
ICONLIST
  FETCH_TRIES=3
  FETCH_QUIET=0
  FETCH_RAW_ONLY=0
  FETCH_MAX_TIME=180
  echo "   icons: $ICON_OK/$ICON_N files, $ICON_BYTES bytes ($((ICON_BYTES / 1024)) KiB)"
  if [ -n "$ICON_FAILED" ]; then
    echo "   WARNING: $((ICON_N - ICON_OK)) icon file(s) could not be fetched:" >&2
    echo "   WARNING:  $ICON_FAILED" >&2
    echo "   WARNING: rEFInd still starts in graphics mode and draws its default" >&2
    echo "   WARNING: tag where an icon is missing - only the icons DIRECTORY" >&2
    echo "   WARNING: has to exist. Re-run to retry just the failures." >&2
  fi
fi

echo "== rEFInd ready in $DEST =="
ls -l "$DEST"
if [ -d "$DEST/drivers_aa64" ]; then ls -l "$DEST/drivers_aa64"; fi
if [ -d "$DEST/icons" ]; then
  echo "   $DEST/icons: $(ls "$DEST/icons" | wc -l | tr -d ' ') entries"
fi
echo "Now build the image with: Tools/mkesp-refind.sh -g <grub.efi> ..."
echo "  graphics mode (icons + graphical menu) is the default there;"
echo "  REFIND_TEXTONLY=1 Tools/mkesp-refind.sh ... puts the text-only"
echo "  image back."
