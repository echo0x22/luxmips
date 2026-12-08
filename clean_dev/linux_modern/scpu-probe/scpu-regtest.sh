#!/bin/sh
# Smallest possible SCPU life test, no RAM involved: the four boot-instruction
# registers hold  lui t0,0xb880 / ori t1,zero,2 / b . / sb t1,0x6b(t0)  so a
# running SCPU keeps writing 2 to the vendor handshake byte 0xb880006b.
RST=0x18800220; F=0x1880006b
r0=$(devmem $RST 32); f0=$(devmem $F 8)
v0=$(devmem 0x18800280 32); v1=$(devmem 0x18800284 32); v2=$(devmem 0x18800288 32); v3=$(devmem 0x1880028c 32)
echo "before: rst=$r0 flag=$f0 vec=$v0 $v1 $v2 $v3 scpu-sys0=$(devmem 0x18866000 32 2>&1)"
finish() { devmem $RST 32 $(( r0 & ~2 )); devmem 0x18800280 32 $v0; devmem 0x18800284 32 $v1; devmem 0x18800288 32 $v2; devmem 0x1880028c 32 $v3; devmem $F 8 $f0
	echo "after:  rst=$(devmem $RST 32) flag=$(devmem $F 8)"; }
trap finish EXIT
devmem $RST 32 $(( r0 & ~2 ))
devmem 0x18800280 32 0x3c08b880; devmem 0x18800284 32 0x34090002; devmem 0x18800288 32 0x1000ffff; devmem 0x1880028c 32 0xa109006b
devmem $F 8 0x00
echo "armed:  rst=$(devmem $RST 32) flag=$(devmem $F 8)"
for mode in set toggle; do
	[ $mode = toggle ] && { devmem $RST 32 $(( r0 & ~2 )); usleep 20000; }
	devmem $RST 32 $(( r0 | 2 )); usleep 50000
	echo "release($mode): rst=$(devmem $RST 32) flag=$(devmem $F 8)"
	devmem $F 8 0x00; usleep 20000; echo "  rewrite 0 -> flag=$(devmem $F 8) (2 again = SCPU is looping)"
done
