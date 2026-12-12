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
# What to look for:
#   "A3EmmcInfo: N BlockIo handle(s)"
#   a "VenHw(4BB9B3E8-...)" node  -> the eMMC driver published a disk
#   a "VenHw(8F2B1C34-...)" node  -> the microSD driver published a disk
# and the closing line says it in words:
#   "no 8F2B1C34 node - the microSD driver published no BlockIo"
#
# The volume letter is not fixed: it depends on what the firmware mapped first,
# so try the usual few instead of guessing one. "exist" is quiet when the file
# is not there, and the file is absent on any ESP built without A3_TOOLS_DIR.
#
echo A3 UEFI ready. Diagnostics below were produced after the screen was cleared.
echo.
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
echo.
echo On-demand eMMC checks (type manually):
echo   map -r              remap devices
echo   A3EmmcInfo          print the BlockIo list again
echo   dh                  list all handles
echo   diskinfo            show block devices
echo   help dh             dh command syntax
