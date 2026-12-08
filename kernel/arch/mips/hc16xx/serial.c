/************************************************************
* This program is free software; you can redistribute it and/or
* modify it under the terms of the GNU General Public License
* as published by the Free Software Foundation; either version
* 2 of the License, or (at your option) any later version.
*
*************************************************************/
#include <linux/console.h>
#include <linux/init.h>
#include <linux/serial_reg.h>
#include <linux/io.h>
#include <asm/setup.h>

#define EARLY_UART_BASE 0xb8818300

#define UART_REG_TX 0x00
#define UART_REG_LSR 0x05
#define UART_LSR_MASK 0x40

static __iomem void *uart_membase = (__iomem void *)KSEG1ADDR(EARLY_UART_BASE);

/* Byte-wide registers one byte apart (DT: reg-shift = <0>, reg-io-width = <1>).
 * A 32-bit access at +5 is unaligned, and one at +0 also writes IER, FCR and LCR. */
static inline void uart_w8(u8 val, unsigned int reg)
{
	__raw_writeb(val, uart_membase + reg);
}

static inline u8 uart_r8(unsigned int reg)
{
	return __raw_readb(uart_membase + reg);
}

void prom_putchar(char ch)
{
	/* Fixed: the vendor put the TX write INSIDE the wait loop, so it emitted
	 * nothing when the line was idle (LSR TEMT already set). Wait for the
	 * transmitter to be empty, THEN write the char once. */
	while ((uart_r8(UART_REG_LSR) & UART_LSR_MASK) == 0)
		;
	uart_w8(ch, UART_REG_TX);
}
