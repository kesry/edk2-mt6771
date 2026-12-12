@echo -off
#
# OPPO A3 UEFI Shell startup.
#
# Everything the firmware prints during BDS is gone by the time this prompt
# appears: the Shell clears the screen when it starts, and every command typed
# here ("map -r" above all) clears it again. So the one report worth reading is
# produced HERE, after the clear, by A3EmmcInfo.efi (shipped on the ESP by
# Tools/mkesp.sh - it is a firmware module as well, but a module is not a file
# the Shell can execute).
#
# A3EmmcInfo prints exactly one line by default, so that this boot's screen ends
# up as:
#
#   A3 SD [n/6]: OK  636702 blocks (310 MB), microSD BlockIo published
#   A3EmmcInfo: eMMC handles=48, microSD handles=1 (636703 blocks, 310 MB)
#
# microSD handles=0 means the microSD driver published no BlockIo. For the full
# per-handle list (device path, BlockIo geometry, GPT/MBR), run it by hand:
#
#   A3EmmcInfo -v
#
# The volume letter is not fixed: it depends on what the firmware mapped first,
# so try the usual few instead of guessing one. "exist" is quiet when the file
# is not there, and the file is absent on any ESP built without A3_TOOLS_DIR.
#
# Quoted on purpose: the Shell echo parses "-r" and "-v" as its own flags and
# prints "echo: Unknown flag - '-'" instead of the text.
echo "A3 UEFI ready. On-demand: map -r / A3EmmcInfo -v / dh / diskinfo"
if exist fs0:\A3EmmcInfo.efi then
  fs0:\A3EmmcInfo.efi
endif
if exist fs1:\A3EmmcInfo.efi then
  fs1:\A3EmmcInfo.efi
endif
if exist fs2:\A3EmmcInfo.efi then
  fs2:\A3EmmcInfo.efi
endif
if exist fs3:\A3EmmcInfo.efi then
  fs3:\A3EmmcInfo.efi
endif
