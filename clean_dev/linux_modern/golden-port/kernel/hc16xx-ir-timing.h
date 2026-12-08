/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef HC16XX_IR_TIMING_H
#define HC16XX_IR_TIMING_H

#define HC_IR_SAMPLE_US 8u
#define HC_IR_TIMEOUT_STEP_US (HC_IR_SAMPLE_US * 128u)
#define HC_IR_TIMEOUT_MAX_US (HC_IR_TIMEOUT_STEP_US * 256u)

/* Round upward so the programmed idle threshold is never shorter than the
 * requested one. Reject sub-quantum/oversized requests before subtraction. */
static inline int hc_ir_encode_timeout(unsigned int requested,
				       unsigned char *threshold,
				       unsigned int *actual)
{
	unsigned int periods;

	if (requested < HC_IR_TIMEOUT_STEP_US || requested > HC_IR_TIMEOUT_MAX_US)
		return -1;
	periods = (requested + HC_IR_TIMEOUT_STEP_US - 1) / HC_IR_TIMEOUT_STEP_US;
	*threshold = (unsigned char)(periods - 1);
	*actual = periods * HC_IR_TIMEOUT_STEP_US;
	return 0;
}

static inline unsigned int hc_ir_symbol_duration(unsigned char sample)
{
	return ((sample & 0x7f) + 1u) * HC_IR_SAMPLE_US;
}

static inline int hc_ir_symbol_pulse(unsigned char sample)
{
	return !(sample & 0x80);
}
#endif
