/* SPDX-License-Identifier: GPL-2.0 */
/*
 * rtw_compat.h - compatibility shims for building this out-of-tree driver
 * against modern (>= 7.x) mainline kernels. Force-included from the Makefile
 * (EXTRA_CFLAGS += -include ...) so it is processed before any driver header.
 */
#ifndef __RTW_COMPAT_H__
#define __RTW_COMPAT_H__

#include <linux/version.h>
#include <linux/string.h>

/*
 * strncpy() (and strlcpy()) were removed from the kernel. The driver relies on
 * the classic strncpy() semantics in a handful of places (copy up to n bytes,
 * NUL-pad the remainder, no guaranteed termination when src is >= n). Provide a
 * faithful reimplementation so behaviour is unchanged.
 */
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 8, 0))
static inline char *rtw_compat_strncpy(char *dest, const char *src, size_t n)
{
	size_t i;

	for (i = 0; i < n && src[i] != '\0'; i++)
		dest[i] = src[i];
	for (; i < n; i++)
		dest[i] = '\0';

	return dest;
}
#undef strncpy
#define strncpy(d, s, n) rtw_compat_strncpy((d), (s), (n))

/*
 * strlcpy() was removed (superseded by strscpy()). The driver expects the
 * classic strlcpy() contract: NUL-terminate dest, return strlen(src). Provide
 * a faithful reimplementation.
 */
static inline size_t rtw_compat_strlcpy(char *dest, const char *src, size_t size)
{
	size_t srclen = 0;

	while (src[srclen] != '\0')
		srclen++;

	if (size) {
		size_t copy = (srclen >= size) ? size - 1 : srclen;

		for (size_t i = 0; i < copy; i++)
			dest[i] = src[i];
		dest[copy] = '\0';
	}

	return srclen;
}
#undef strlcpy
#define strlcpy(d, s, n) rtw_compat_strlcpy((d), (s), (n))
#endif

/*
 * prandom_u32() was removed; get_random_u32() is the drop-in replacement.
 * (declared in <linux/random.h>, which the driver pulls in where it is used).
 */
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 2, 0))
#undef prandom_u32
#define prandom_u32() get_random_u32()
#endif

/*
 * complete_and_exit() was renamed kthread_complete_and_exit().
 */
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(5, 17, 0))
#undef complete_and_exit
#define complete_and_exit(c, code) kthread_complete_and_exit((c), (code))
#endif

#endif /* __RTW_COMPAT_H__ */
