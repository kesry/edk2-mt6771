#!/bin/sh
# Apply the vendor H264_HAL_ResetHW sequence with busybox devmem.
#
# Why a shell script: the same sequence in the C tool ended with a write of
# 0xdeadbeef to MISC+0x000 as an "is it accessible" probe. After the sequence that
# register is live (0xde801ee0 / 0x00800000 depending on the prior state), so the
# write wedged the decoder and the watchdog reset the board, twice. This does the
# sequence and then only READS BACK what the sequence itself wrote - no unknown
# control register is ever written with a test value.
#
# Recovered from libvcodecdrv.so in vendor.img: H264_HAL_ResetHW at 0x3d99c,
# called by H264_HAL_InitVDecHW at 0x3d948 which adds MISC+0x160 = 0x0065ff10.
#
# Verified on the device: before, MISC read 0x00000000 for every word; after,
# MISC+0x004 reads back 0x00000010, the value step 15 wrote.
set -eu

D=busybox
rd() { $D devmem "$1" 32; }
wr() { $D devmem "$1" 32 "$2" >/dev/null; }

echo "== before"
echo "   MISC+0x000 = $(rd 0x16020000)"
echo "   MISC+0x004 = $(rd 0x16020004)"

# 1: SYS level hold
wr 0x16000000 0x1

# 2: poll VLD+0xf4 bit15 (vendor tries 50000 times)
i=0
while [ $i -lt 50000 ]; do
	v=$(rd 0x160210f4)
	case "$v" in
	0x*8*|0x*9*|0x*a*|0x*b*|0x*c*|0x*d*|0x*e*|0x*f*) break ;;
	esac
	i=$((i + 1))
done
echo "== poll VLD+0xf4 after $i tries: $v"

# 3
wr 0x16021108 0x101
# 4
wr 0x16020084 0x2
# 5: read-modify-write
cur=$(( $(rd 0x16020000) ))
new=$(( (cur & 0xff401ff0) | 0x00800000 ))
wr 0x16020000 "$(printf '0x%x' $new)"
# 6-10
wr 0x160200c8 0x1f7
wr 0x160200cc 0x13e3180
wr 0x16020178 0xffffffe1
wr 0x160200f4 0x0
wr 0x16020084 0x2
# 11-13
wr 0x16021108 0x0
wr 0x16000018 0x1
wr 0x160200ec 0x1
# 14: H264_HAL_InitVDecHW extra step
wr 0x16020160 0x65ff10
# 15
wr 0x16020004 0x10

echo "== after (read back what the sequence wrote)"
echo "   MISC+0x000 = $(rd 0x16020000)   (step 5 rebuilt this)"
echo "   MISC+0x004 = $(rd 0x16020004)   (step 15 wrote 0x10)"
echo "   MISC+0x0ec = $(rd 0x160200ec)   (step 14 wrote 0x1)"
echo "   SYS+0x018  = $(rd 0x16000018)   (step 13 wrote 0x1)"

case "$(rd 0x16020004)" in
0x00000010) echo "== verdict: BUS ALIVE - the block kept the writes" ;;
*)          echo "== verdict: write did not survive" ;;
esac
