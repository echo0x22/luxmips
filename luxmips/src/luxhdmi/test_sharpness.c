/* SPDX-License-Identifier: GPL-2.0-only */
/* hdmi_sharpness.h and hdmi_sharpness_hw.h against a simulated enhancement port: grade parsing,
 * strobed writes, delayed latching, readback failures and restore. */
#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "hdmi_sharpness.h"

static uint32_t ctrl, index_sel;
static int values[16], ports, strobes, pending, delay_reads;
static int reject = -1;
static uint32_t read_reg(unsigned off)
{
	ports++;
	if (off == 0x190) return ctrl;
	assert(off == 0x14c);
	if (delay_reads && !--delay_reads) values[3] = pending;
	return index_sel | ((uint32_t)values[index_sel] << 16);
}
static void write_reg(unsigned off, uint32_t word)
{
	ports++;
	if (off == 0x190) {
		assert((word & ~1u) == (ctrl & ~1u));
		ctrl = word;
		return;
	}
	assert(off == 0x14c);
	index_sel = word & 15;
	if (word & 16) {
		assert(index_sel == 3 && (ctrl & 1));
		strobes++;
		pending = (word >> 16) & 1023;
		if (reject != pending) delay_reads = 3;
	}
}
#define VP_RD(off) read_reg(off)
#define VP_WR(off, val) write_reg(off, val)
#include "hdmi_sharpness_hw.h"

static int parse(const char *bytes, size_t count)
{
	FILE *f = fmemopen((void *)bytes, count, "r");
	assert(f);
	int value = hdmi_sharpness_grade(f);
	fclose(f);
	return value;
}
int main(void)
{
	const int raw[] = {13,12,11,10,9,0,1,2,3,4,5};
	assert(hdmi_sharpness_grade(NULL) == -1);
	assert(parse("10\r\n", 4) == 10 && parse("0",1) == 0);
	assert(parse("5\n",2) == 5 && parse("11",2) == -1);
	assert(parse("6\nx",3) == -1 && parse("6\0",2) == -1 && parse("6\r",2) == -1);
	assert(parse("65537",5) == -1 && parse("",0) == -1 && parse("06",2) == -1);
	for (int i=0; i<16; i++) values[i] = 77+i;
	ctrl = 0x20a20500;
	index_sel = 9;
	struct hdmi_sharpness sh = {-1,-1};
	hdmi_sharpness_apply(&sh);
	assert(!hdmi_sharpness_restore(&sh) && ports == 0);
	for (int i=0; i<11; i++) {
		values[3] = 0; sh.grade = i; strobes = 0;
		hdmi_sharpness_apply(&sh);
		assert(values[3] == raw[i] && index_sel == 9 && !(ctrl & 1));
		assert(hdmi_sharpness_restore(&sh) == 0);
		assert(values[3] == 0 && strobes == (i == 5 ? 0 : 2) && sh.saved == -1);
	}
	values[3]=9; sh.grade=6;
	hdmi_sharpness_apply(&sh); assert(values[3]==1 && sh.saved==9);
	sh.grade=8; hdmi_sharpness_apply(&sh); assert(values[3]==3 && sh.saved==9);
	sh.grade=3; hdmi_sharpness_apply(&sh); assert(values[3]==10 && sh.saved==9);
	reject=9; assert(hdmi_sharpness_restore(&sh)!=0 && sh.saved==9);
	reject=-1; assert(hdmi_sharpness_restore(&sh)==0 && values[3]==9);
	sh.grade=6; reject=1; hdmi_sharpness_apply(&sh); assert(values[3]==9 && sh.saved==-1);
	reject = -1; delay_reads = 0; values[3] = 64; strobes=0; hdmi_sharpness_apply(&sh);
	assert(!strobes && values[3] == 64 && sh.saved == -1);
	ctrl |= 1; values[3] = 0; hdmi_sharpness_apply(&sh);
	assert(!strobes && ctrl == 0x20a20501 && index_sel == 9);
	for (int i=0; i<16; i++) if (i != 3) assert(values[i] == 77+i);
	puts("HDMI sharpness: all grades, delayed latch, rollback, selector and other registers verified");
	return 0;
}
