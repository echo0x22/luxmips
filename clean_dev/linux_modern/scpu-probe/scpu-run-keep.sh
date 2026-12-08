#!/bin/sh
# Start the probe on the SCPU from Linux. usage: scpu-run.sh WORD...   (probe.words)
# Touches: RAM at BASE (not owned by the kernel), SYS 0x220 bit1 (SCPU reset),
# SYS 0x280..0x28c (SCPU boot instructions). Ends with the SCPU held in reset and
# the boot-instruction registers restored.
BASE=$(( ${SCPU_BASE:-0x04f40000} )); RST=0x18800220; VEC=$((0x18800280))
rd() { devmem $(printf 0x%08x $1) 32; }
wr() { devmem $(printf 0x%08x $1) 32 $2; }
r0=$(devmem $RST 32); v0=$(rd $VEC); v1=$(rd $((VEC+4))); v2=$(rd $((VEC+8))); v3=$(rd $((VEC+12)))
echo "before: rst=$r0 vec=$v0 $v1 $v2 $v3 flag6b=$(devmem 0x1880006b 8) id=$(devmem 0x18800000 32)"
# RAM sanity: the target page must hold what we write
i=0; for w in "$@"; do wr $((BASE+i)) $w; i=$((i+4)); done
i=0; bad=0; for w in "$@"; do [ $(( $(rd $((BASE+i))) )) -eq $((w)) ] || bad=$((bad+1)); i=$((i+4)); done
echo "code words: $# written, mismatches: $bad"
[ $bad -eq 0 ] || { echo "REFUSE: RAM at base does not hold data"; exit 3; }
o=$((0x400)); while [ $o -le $((0x42c)) ]; do wr $((BASE+o)) 0; o=$((o+4)); done
sync
finish() {
	wr $((0x18800220)) $(( r0 & ~2 ))                # SCPU back into reset
	wr $VEC $v0; wr $((VEC+4)) $v1; wr $((VEC+8)) $v2; wr $((VEC+12)) $v3
	echo "after:  rst=$(devmem $RST 32) vec=$(rd $VEC) $(rd $((VEC+4))) $(rd $((VEC+8))) $(rd $((VEC+12)))"
}
trap 'echo "left running/parked: rst=$(devmem $RST 32)"' EXIT
trap 'exit 1' INT TERM HUP PIPE
wr $((0x18800220)) $(( r0 & ~2 ))                    # assert reset
wr $VEC $(( 0x3c080000 | 0x8000 | (BASE >> 16) ))                      # lui t0, hi(KSEG0|BASE)
wr $((VEC+4)) $(( 0x35080000 | (BASE & 0xffff) ))    # ori t0, t0, lo
wr $((VEC+8)) 0x01000008                             # jr t0
wr $((VEC+12)) 0                                     # nop (delay slot)
echo "vector: $(rd $VEC) $(rd $((VEC+4))) $(rd $((VEC+8))) $(rd $((VEC+12)))"
wr $((0x18800220)) $(( r0 | 2 ))                     # release
usleep 200000 2>/dev/null || sleep 1
echo "magic=$(rd $((BASE+0x400))) prid=$(rd $((BASE+0x404))) ebase=$(rd $((BASE+0x408))) config=$(rd $((BASE+0x40c))) config1=$(rd $((BASE+0x410))) status=$(rd $((BASE+0x414))) cause=$(rd $((BASE+0x418)))"
t0=$(cut -d' ' -f1 /proc/uptime); c0=$(rd $((BASE+0x420))); sleep 2; t1=$(cut -d' ' -f1 /proc/uptime); c1=$(rd $((BASE+0x420)))
echo "heartbeat: $c0 @ $t0  ->  $c1 @ $t1"
wr $((BASE+0x424)) 1; usleep 100000 2>/dev/null || sleep 1
c2=$(rd $((BASE+0x420))); usleep 300000 2>/dev/null || sleep 1; c3=$(rd $((BASE+0x420)))
echo "park: ack=$(rd $((BASE+0x428))) counter $c2 -> $c3 (must stop)"
