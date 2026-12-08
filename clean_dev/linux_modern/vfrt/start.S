/* SPDX-License-Identifier: GPL-2.0-only */
/* vfrt image head: exception vectors at EBase, then the C runtime entry. */
	.set	noreorder
	.set	noat
	.set	mips32
	.section .vectors, "ax"
	.globl	_vectors
_vectors:				/* +0x000 TLB refill (never, fixed mapping) */
	j	vfrt_exception
	nop
	.org	0x180			/* +0x180 general exception */
	j	vfrt_exception
	nop
	.org	0x200			/* +0x200 interrupt (Cause.IV = 1) */
	j	vfrt_exception
	nop
	.org	0x400
	.globl	_start
_start:
	mfc0	$8, $16, 0		/* Config: KSEG0 write-back cacheable, as the vendor boot.S */
	lui	$9, 0xf1ff
	ori	$9, $9, 0x7ff8
	and	$8, $8, $9
	lui	$9, 0x0623
	ori	$9, $9, 0x0003
	or	$8, $8, $9
	mtc0	$8, $16, 0
	ehb
	la	$29, _stack_top
	la	$8, _bss_start
	la	$9, _bss_end
1:	beq	$8, $9, 2f
	nop
	sw	$0, 0($8)
	b	1b
	addiu	$8, $8, 4
2:	jal	vfrt_main
	nop
3:	b	3b
	nop

/* Every exception and interrupt: save the caller-saved state on the current
 * stack, call C, restore, eret. Nested exceptions are not expected (EXL stays set). */
	.text
	.globl	vfrt_exception
	.ent	vfrt_exception
vfrt_exception:
	addiu	$29, $29, -96
	sw	$1, 0($29)
	sw	$2, 4($29)
	sw	$3, 8($29)
	sw	$4, 12($29)
	sw	$5, 16($29)
	sw	$6, 20($29)
	sw	$7, 24($29)
	sw	$8, 28($29)
	sw	$9, 32($29)
	sw	$10, 36($29)
	sw	$11, 40($29)
	sw	$12, 44($29)
	sw	$13, 48($29)
	sw	$14, 52($29)
	sw	$15, 56($29)
	sw	$24, 60($29)
	sw	$25, 64($29)
	sw	$31, 68($29)
	mfhi	$8
	mflo	$9
	sw	$8, 72($29)
	sw	$9, 76($29)
	mfc0	$4, $13, 0		/* a0 = Cause */
	mfc0	$5, $14, 0		/* a1 = EPC */
	jal	vfrt_trap
	addiu	$29, $29, -16		/* o32 argument area */
	addiu	$29, $29, 16
	mtc0	$2, $14, 0		/* v0 = EPC to return to */
	lw	$8, 72($29)
	lw	$9, 76($29)
	mthi	$8
	mtlo	$9
	lw	$1, 0($29)
	lw	$2, 4($29)
	lw	$3, 8($29)
	lw	$4, 12($29)
	lw	$5, 16($29)
	lw	$6, 20($29)
	lw	$7, 24($29)
	lw	$8, 28($29)
	lw	$9, 32($29)
	lw	$10, 36($29)
	lw	$11, 40($29)
	lw	$12, 44($29)
	lw	$13, 48($29)
	lw	$14, 52($29)
	lw	$15, 56($29)
	lw	$24, 60($29)
	lw	$25, 64($29)
	lw	$31, 68($29)
	addiu	$29, $29, 96
	eret
	.end	vfrt_exception
