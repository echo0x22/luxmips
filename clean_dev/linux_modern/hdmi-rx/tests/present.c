/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include "../hdmirx_present.h"
#include "../hdmirx_vin_retry.h"

static void check_vin_retry_budget(void)
{
	struct hrx_vin_retries r = {};
	assert(hrx_vin_retry_take(&r));
	assert(hrx_vin_retry_take(&r));
	assert(!hrx_vin_retry_take(&r));
	for (unsigned int i = 0; i < 119; i++) hrx_vin_retry_frame(&r, 1);
	assert(r.clean_frames == 119 && !hrx_vin_retry_take(&r));
	hrx_vin_retry_frame(&r, 0);
	assert(!r.clean_frames && r.burst_used == 2);
	for (unsigned int burst = 0; burst < 100; burst++) {
		for (unsigned int i = 0; i < 119; i++) hrx_vin_retry_frame(&r, 1);
		assert(r.burst_used == 2);
		hrx_vin_retry_frame(&r, 1);
		assert(r.clean_frames == 120 && !r.burst_used && r.refills == burst + 1);
		hrx_vin_retry_frame(&r, 1);
		assert(r.clean_frames == 120 && r.refills == burst + 1);
		assert(hrx_vin_retry_take(&r) && !r.clean_frames);
		assert(hrx_vin_retry_take(&r));
		assert(!hrx_vin_retry_take(&r));
	}
}

int main(void)
{
	const __u32 a = HRX_PRESENT_BASE, b = a + HRX_PRESENT_SLOT_BYTES;
	const __u32 c = b + HRX_PRESENT_SLOT_BYTES, d = c + HRX_PRESENT_SLOT_BYTES;
	const __u32 slots[] = { a, b, c, d };
	const __u32 planes[] = { 921600, 2088960 };
	_Static_assert(sizeof(struct hrx_present_frame) == 20, "frame ABI");
	_Static_assert(sizeof(struct hrx_present_done) == 12, "retirement ABI");
	_Static_assert(HRX_PRESENT_BASE + HRX_PRESENT_SLOTS * HRX_PRESENT_SLOT_BYTES <= 0x067fe000,
		       "full frames would overlap DE coefficients");
	assert(!hrx_present_page(a - 1));
	assert(!hrx_present_page(d + HRX_PRESENT_SLOT_BYTES));
	assert(hrx_present_page(b - 1) == 1 && hrx_present_page(b) == 2 &&
	       hrx_present_page(c) == 4 && hrx_present_page(d) == 8);
	assert(hrx_present_target(0, 0) == a);
	assert(hrx_present_target(0, a) == b && hrx_present_target(0, b) == c &&
	       hrx_present_target(0, c) == d && hrx_present_target(0, d) == a);
	for (unsigned int i = 0; i < 2; i++) {
		for (unsigned int j = 0; j < 2; j++) {
			for (unsigned int k = 0; k < 4; k++) {
				__u32 s0 = slots[k], s1 = slots[(k + 1) % 4];
				__u32 s2 = slots[(k + 2) % 4], s3 = slots[(k + 3) % 4];
				unsigned int p0 = hrx_present_page(s0) | hrx_present_page(s0 + planes[i]);
				unsigned int p1 = hrx_present_page(s1) | hrx_present_page(s1 + planes[j]);
				unsigned int p2 = hrx_present_page(s2) | hrx_present_page(s2 + planes[i]);
				unsigned int p3 = hrx_present_page(s3) | hrx_present_page(s3 + planes[j]);
				assert(!hrx_present_target(p0 | p1 | p2 | p3, s1));
				assert(hrx_present_target(p0 | p1 | p2, s1) == s3);
				assert(hrx_present_target(p0 | p1, s1) == s2);
				assert(hrx_present_target(p1 | p2 | p3, s1) == s0);
			}
		}
	}
	check_vin_retry_budget();
	puts("PASS bounded and replenishing VIN retry budget, HDMI slot ownership, chroma, mode changes and pending vblank");
	return 0;
}
