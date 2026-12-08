#!/bin/sh
# SCPU life test matrix (register-only stub writing 2 to 0xb880006b):
# boot-ROM clock gate (SYS64 bit29) x SCPU clock select (SYS9c bits 10:8).
RST=0x18800220; F=0x1880006b; G1=0x18800064; CS=0x1880009c
r0=$(devmem $RST 32); f0=$(devmem $F 8); g0=$(devmem $G1 32); c0=$(devmem $CS 32)
v0=$(devmem 0x18800280 32); v1=$(devmem 0x18800284 32); v2=$(devmem 0x18800288 32); v3=$(devmem 0x1880028c 32)
echo "before: rst=$r0 flag=$f0 gate1=$g0 clksel=$c0"
finish() { devmem $RST 32 $(( r0 & ~2 )); devmem $G1 32 $g0; devmem $CS 32 $c0
	devmem 0x18800280 32 $v0; devmem 0x18800284 32 $v1; devmem 0x18800288 32 $v2; devmem 0x1880028c 32 $v3; devmem $F 8 $f0
	echo "after:  rst=$(devmem $RST 32) flag=$(devmem $F 8) gate1=$(devmem $G1 32) clksel=$(devmem $CS 32)"; }
trap finish EXIT
trap 'exit 1' INT TERM HUP PIPE
devmem $RST 32 $(( r0 & ~2 ))
devmem 0x18800280 32 0x3c08b880; devmem 0x18800284 32 0x34090002; devmem 0x18800288 32 0x1000ffff; devmem 0x1880028c 32 0xa109006b
for rom in gated open; do
	[ $rom = open ] && devmem $G1 32 $(( g0 & ~0x20000000 )) || devmem $G1 32 $(( g0 | 0x20000000 ))
	for sel in 0 1 2 3 7; do
		devmem $RST 32 $(( r0 & ~2 )); devmem $F 8 0x00
		devmem $CS 32 $(( (c0 & ~0x700) | (sel << 8) ))
		usleep 20000; devmem $RST 32 $(( r0 | 2 )); usleep 60000
		echo "bootrom=$rom clksel=$sel -> flag=$(devmem $F 8) gate1=$(devmem $G1 32) cs=$(devmem $CS 32)"
	done
done
