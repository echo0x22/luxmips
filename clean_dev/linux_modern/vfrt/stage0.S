/* SPDX-License-Identifier: GPL-2.0-only */
/* vfrt stage 0 (v2) — resident at a fixed address (VFRT_STAGE0_PHYS, KSEG0 0x84f70000).
 *
 * Entry A (+0x00): invalidate both 16 KiB caches, jump to the firmware entry Linux left in
 *   SYS 0xb8800004. Reached from the boot loop (first start per boot, see vfrt-load) or from B.
 * Entry B (+0x40): copy a new firmware image from the staging area over the running one (word
 *   copy through KSEG1, so no cache is involved), then A. Reached from the running firmware's
 *   EXEC command: a reload without ever resetting the core.
 *
 * The I-cache of this core survives reset, so this code must never change at this address (a
 * changed stage 0 goes to a new address). It must be entered through KSEG0: an uncached
 * instruction fetch from DDR hangs this core until the SoC reboots.
 */
	.set	noreorder
	.set	noat
	.set	mips32
	.text
	.globl	_start
_start:					/* entry A */
	mtc0	$0, $28, 0		/* ITagLo */
	mtc0	$0, $28, 2		/* DTagLo */
	lui	$8, 0x8000
	ori	$9, $8, 0x4000		/* 16 KiB: 2 ways x 512 sets x 16 bytes */
1:	cache	0x08, 0($8)		/* Index_Store_Tag_I */
	cache	0x09, 0($8)		/* Index_Store_Tag_D */
	addiu	$8, $8, 16
	bne	$8, $9, 1b
	nop
	lui	$10, 0xb880
	lw	$11, 4($10)		/* firmware entry (KSEG0) from SYS 0x04 */
	jr	$11
	nop

	.org	0x40			/* entry B */
	lui	$12, 0xa510		/* boot block: KSEG1 0xa5100800 */
	lw	$8, 0x800($12)		/* src (phys) */
	lw	$9, 0x804($12)		/* dst (phys) */
	lw	$10, 0x808($12)		/* len (bytes) */
	lui	$11, 0xa000
	or	$8, $8, $11		/* KSEG1 views */
	or	$9, $9, $11
	beqz	$10, 3f
	addu	$10, $8, $10		/* end of src */
2:	lw	$11, 0($8)
	addiu	$8, $8, 4
	sw	$11, 0($9)
	bne	$8, $10, 2b
	addiu	$9, $9, 4
3:	sync
	b	_start
	nop
