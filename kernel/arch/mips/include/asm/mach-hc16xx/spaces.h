/*
 * This file is subject to the terms and conditions of the GNU General Public
 * License.  See the file "COPYING" in the main directory of this archive
 * for more details.
 *
 * Copyright (C) 1994 - 1999, 2000, 03, 04 Ralf Baechle
 * Copyright (C) 2000, 2002  Maciej W. Rozycki
 * Copyright (C) 1990, 1999, 2000 Silicon Graphics, Inc.
 */
#ifndef _ASM_HICHIP_SPACES_H
#define _ASM_HICHIP_SPACES_H

/*
 * VF320/D3100 memory map: Linux DRAM starts at physical 0 (the reliable window
 * is 0..76MB via mem=76M); the AVP coprocessor RTOS + MMZ media zones live at
 * the TOP of RAM and are carved out via the DTS reserved-memory node. So the
 * generic PHYS_OFFSET = 0 / PAGE_OFFSET = 0x80000000 are correct.
 *
 * The vendor 4.4 tree had "#define PHYS_OFFSET auto" — a buildroot sed
 * placeholder patched at build time. On mainline 7.x that is fatal: 7.x's
 * <linux/compiler_types.h> does "#define auto __auto_type" (C23 'auto'
 * preparation), so PHYS_OFFSET expanded to __auto_type and broke EVERY
 * translation unit (even core asm-offsets). Rely on mach-generic instead.
 */
#include <asm/mach-generic/spaces.h>

#endif /* _ASM_HICHIP_SPACES_H */
