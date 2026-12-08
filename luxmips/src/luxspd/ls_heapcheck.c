/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxspd-host-gcstress only (LUXSPD_GCVERIFY=2, called by ls_frames.c heap_verify): every reference
 * an object holds into the heap must point at the start of a live object, not into the middle of
 * one, into a free chunk or into the allocator's unused bump space. Compiled like TeaVM's generated
 * code (runtime.h included) for its class and object layouts; follows the collector's own walk
 * (GC.markObject / markFields / markArray). A dangling reference is reported with the object that
 * holds it, so a missing GC root shows up as soon as the collection that freed or moved its target
 * is over, and the holder's class (gdb: info symbol) says which code kept the stale pointer. */
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>

/* the allocator's unformatted bump space, set by the caller (ls_frames.c heap_verify_x): empty
 * inside a collection, where GC.currentChunk still names the chunk of before it */
const uint8_t *ls_heap_bump_lo, *ls_heap_bump_hi;

static int ref_ok(const uint8_t *q, const uint8_t *heap, const uint8_t *end, const uint8_t *bound)
{
	if (!q || q < heap || q >= end)
		return 1;		/* null, or outside the heap (static strings, class objects) */
	if (q >= ls_heap_bump_lo && q < ls_heap_bump_hi)
		return 0;		/* into memory not allocated yet */
	if (((size_t)(q - heap) & 3) || !bound[(q - heap) / 4])
		return 0;		/* into the middle of an object */
	return (((const TeaVM_Object *)q)->header & 0x3FFFFFFF) != 0;	/* a free chunk has class 0 */
}

/* 1 = every reference of the object at p is sound; else 0 and `why` says which */
int ls_heap_refs_ok(const uint8_t *p, const uint8_t *heap, const uint8_t *end, const uint8_t *bound, char *why, size_t n)
{
	const TeaVM_Object *o = (const TeaVM_Object *)p;
	int32_t c = o->header & 0x3FFFFFFF;
	TeaVM_Class *cls, *k;
	int i;

	if (!c)
		return 1;		/* a free chunk */
	cls = TEAVM_UNPACK_CLASS(c);
	if (cls->itemType) {		/* an array: of references unless its items are primitive */
		const TeaVM_Array *a = (const TeaVM_Array *)p;
		void *const *e;

		if ((cls->itemType->flags >> 4) & 15)
			return 1;
		e = (void *const *)TEAVM_ALIGN((void *)(p + sizeof(TeaVM_Array)), sizeof(void *));
		for (i = 0; i < a->size; i++)
			if (!ref_ok(e[i], heap, end, bound)) {
				snprintf(why, n, "array %p (class %p, %d items): item %d = %p", (void *)p, (void *)cls, a->size, i, e[i]);
				return 0;
			}
		return 1;
	}
	for (k = cls; k; k = k->superclass) {
		const int16_t *lay = k->layout;
		int type = (k->flags >> 1) & 7, f, nf;

		if (type == 1 || type == 2 || !lay)	/* weak references and queues: the collector's own rules */
			continue;
		nf = lay[0];
		for (f = 1; f <= nf; f++) {
			void *r = *(void *const *)(p + lay[f]);

			if (!ref_ok(r, heap, end, bound)) {
				snprintf(why, n, "object %p (class %p, field of class %p at +%d) = %p", (void *)p, (void *)cls, (void *)k, lay[f], r);
				return 0;
			}
		}
	}
	return 1;
}
