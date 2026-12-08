/* SPDX-License-Identifier: GPL-2.0-only */
/* vfrt-probe: first own code on the D3100's second CPU (SCPU).
 *
 * Loaded by Linux into RAM that the kernel does not own (above mem=),
 * started through the SoC's SCPU boot-instruction registers (0xb8800280..)
 * and reset bit (0xb8800220 bit 1) exactly like the vendor AVP launcher in
 * arch/mips/mips32r1/boot.S. Entered through KSEG0 (uncached instruction fetch
 * from DDR hangs this core), uses no stack, takes no exceptions; it only reports through a small table next to its own code:
 *
 *   +0x400 magic 'VCPU'   +0x404 PRId    +0x408 EBase (CPUNum)  +0x40c Config
 *   +0x410 Config1        +0x414 Status  +0x418 Cause
 *   +0x420 heartbeat counter (free running)
 *   +0x424 command: write non-zero to park the CPU   +0x428 park acknowledge
 */
	.set	noreorder
	.set	noat
	.text
	.globl	_start
_start:
	bal	1f			/* ra = address of the next-but-one insn */
	nop
1:	lui	$9, 0xffff
	and	$8, $31, $9		/* 64 KiB-aligned load base (KSEG0: code must be
					 * fetched through the cached segment on this SoC) */
	lui	$9, 0x2000
	or	$8, $8, $9		/* t0 = KSEG1 alias: report uncached so Linux sees it */
	lui	$9, 0x5643
	ori	$9, $9, 0x5055
	sw	$9, 0x400($8)
	mfc0	$9, $15, 0
	sw	$9, 0x404($8)
	mfc0	$9, $15, 1
	sw	$9, 0x408($8)
	mfc0	$9, $16, 0
	sw	$9, 0x40c($8)
	mfc0	$9, $16, 1
	sw	$9, 0x410($8)
	mfc0	$9, $12, 0
	sw	$9, 0x414($8)
	mfc0	$9, $13, 0
	sw	$9, 0x418($8)
	move	$10, $0
2:	addiu	$10, $10, 1
	sw	$10, 0x420($8)
	lw	$11, 0x424($8)
	beqz	$11, 2b
	nop
3:	sw	$11, 0x428($8)
	.set	push
	.set	mips32
	wait
	.set	pop
	b	3b
	nop
