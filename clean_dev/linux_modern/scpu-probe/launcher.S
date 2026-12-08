/* SPDX-License-Identifier: GPL-2.0-only */
/* vfrt-launch: SCPU start attempt from inside the bootloader.
 *
 * Packed as "avp.uImage" (standalone) it is called on the main CPU by the
 * loader exactly where the vendor AVP image would be. It performs the vendor
 * launcher steps from arch/mips/mips32r1/boot.S and returns. The SCPU gets no
 * RAM at all: its four boot-instruction registers hold
 *     lui t0,0xb880 ; ori t1,zero,2 ; b . ; sb t1,0x6b(t0)
 * so a living SCPU keeps writing the vendor "started" value 2 to 0xb880006b.
 * The loader then prints "avp(scpu) did not ack" or stays silent, and Linux can
 * re-test liveness later by overwriting that byte.
 */
	.set	noreorder
	.set	noat
	.text
	.globl	_start
_start:
	move	$15, $31		/* keep the loader's return address */
	/* No CPU-number branch: the SCPU never runs this code, only the
	 * register stub, so nothing here can strand the main CPU. */
	lui	$8, 0xb880
	lui	$9, 0x3c08
	ori	$9, $9, 0xb880
	sw	$9, 0x280($8)
	lui	$9, 0x3409
	ori	$9, $9, 0x0002
	sw	$9, 0x284($8)
	lui	$9, 0x1000
	ori	$9, $9, 0xffff
	sw	$9, 0x288($8)
	lui	$9, 0xa109
	ori	$9, $9, 0x006b
	sw	$9, 0x28c($8)
	lw	$9, 0x220($8)		/* vendor: set bit 1, wait, check */
	ori	$9, $9, 2
	sw	$9, 0x220($8)
	bal	8f
	nop
	lbu	$10, 0x6b($8)
	addiu	$11, $0, 2
	beq	$10, $11, 1f
	nop
	lw	$9, 0x220($8)		/* vendor retry: clear, wait, set */
	addiu	$11, $0, -3
	and	$9, $9, $11
	sw	$9, 0x220($8)
	bal	8f
	nop
	ori	$9, $9, 2
	sw	$9, 0x220($8)
	bal	8f
	nop
1:	move	$2, $0
	jr	$15			/* return to the loader */
	nop
8:	lui	$12, 0x0080		/* ~8M iterations: >= 10 ms on the main CPU */
7:	addiu	$12, $12, -1
	bnez	$12, 7b
	nop
	jr	$31
	nop
