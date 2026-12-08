/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HC16XX_ENTRY_ASM_H
#define HC16XX_ENTRY_ASM_H

/* No stack or BSS yet. head.S saves a0..a3 after this macro returns. */
	.macro	hc16xx_boot_wait
	li	t3, 10000
1:	bnez	t3, 1b
	 addiu	t3, t3, -1
	.endm

	.macro	kernel_entry_setup
	.set	push
	.set	noreorder
	lui	t0, 0xb880		/* SYS in uncached KSEG1 */
	lw	t1, 0x220(t0)
	lui	t2, 0x0100		/* enable the DDR address window */
	or	t1, t1, t2
	sw	t1, 0x220(t0)

	lbu	t1, 0x6b(t0)
	li	t2, 2
	beq	t1, t2, 2f		/* running SCPU: keep loader arguments */
	 nop
	li	a0, -2			/* MIPS UHI flattened device tree */
	lw	a1, 4(t0)
	/* Reset vector loads the uncached entry 0xa0001000 into $8. */
	li	t1, 0x3c08a000
	sw	t1, 0x280(t0)
	li	t1, 0x35081000
	sw	t1, 0x284(t0)
	li	t1, 0x01000008		/* jr $8, delay slot nop */
	sw	t1, 0x288(t0)
	sw	zero, 0x28c(t0)
	lw	t1, 0x220(t0)
	ori	t1, t1, 2
	sw	t1, 0x220(t0)
	hc16xx_boot_wait
	lbu	t1, 0x6b(t0)
	beq	t1, t2, 2f
	 nop
	lw	t1, 0x220(t0)
	li	t3, -3
	and	t1, t1, t3
	sw	t1, 0x220(t0)
	hc16xx_boot_wait
	ori	t1, t1, 2
	sw	t1, 0x220(t0)
2:	.set	pop
	.endm

	.macro	smp_slave_setup
	.endm
#endif
