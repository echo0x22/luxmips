/* luxcube: what lc_spans.h needs, for a file without ClassiCube's headers (the second CPU's
 * kernels, lc_scpu_kern.c). The colour layouts are ClassiCube's for this build; lc_gfx.c checks
 * that they match. */
#ifndef LC_SPANS_TYPES_H
#define LC_SPANS_TYPES_H
#include <stdint.h>

typedef uint32_t BitmapCol;		/* A << 24 | R << 16 | G << 8 | B */
typedef uint32_t PackedCol;		/* A << 24 | B << 16 | G << 8 | R */
typedef uint8_t cc_bool;
#ifndef CC_INLINE
#define CC_INLINE inline
#endif
#define BitmapCol_R(c)		((uint8_t)((c) >> 16))
#define BitmapCol_G(c)		((uint8_t)((c) >> 8))
#define BitmapCol_B(c)		((uint8_t)(c))
#define BitmapCol_A(c)		((uint8_t)((c) >> 24))
#define BitmapCol_Make(r, g, b, a) ((uint32_t)(uint8_t)(r) << 16 | (uint32_t)(uint8_t)(g) << 8 | \
				    (uint32_t)(uint8_t)(b) | (uint32_t)(uint8_t)(a) << 24)
#define PackedCol_R(c)		((uint8_t)(c))
#define PackedCol_G(c)		((uint8_t)((c) >> 8))
#define PackedCol_B(c)		((uint8_t)((c) >> 16))
#define PackedCol_A(c)		((uint8_t)((c) >> 24))
#ifndef MAX_POLY
#define MAX_POLY 12
#endif
#endif
