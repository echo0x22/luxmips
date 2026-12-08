/* SPDX-License-Identifier: GPL-2.0-only */
/* zipbench: Luanti's fs::extractZipFile loop (libzip: open, stat, fopen_index, 4 KiB freads) with the
 * output discarded; heap of libzip (malloc wrapped) and instructions (qm0 open, qm1 opened, qm7 end). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zip.h>

#define MARK(n) __attribute__((noinline)) void qm##n(void) { __asm__ volatile("" ::: "memory"); }
MARK(0) MARK(1) MARK(7)

void *__real_malloc(size_t);
void __real_free(void *);
static size_t cur, peak;
void *__wrap_malloc(size_t n)
{
	size_t *p = __real_malloc(n + 8);
	if (!p) return NULL;
	*p = n; cur += n; if (cur > peak) peak = cur;
	return (char *)p + 8;
}
void __wrap_free(void *q)
{
	if (!q) return;
	size_t *p = (size_t *)((char *)q - 8);
	cur -= *p; __real_free(p);
}
void *__wrap_calloc(size_t n, size_t s)
{
	void *p = __wrap_malloc(n * s);
	if (p) memset(p, 0, n * s);
	return p;
}
void *__wrap_realloc(void *q, size_t n)
{
	if (!q) return __wrap_malloc(n);
	size_t old = *(size_t *)((char *)q - 8);
	void *p = __wrap_malloc(n);
	if (p) { memcpy(p, q, old < n ? old : n); __wrap_free(q); }
	return p;
}

int main(int argc, char **argv)
{
	char buffer[4096];
	int err = 0;
	unsigned long long total = 0;
	zip_t *z;
	zip_int64_t n, i, k;

	qm0();
	z = zip_open(argv[1], ZIP_RDONLY, &err);
	if (!z)
		return printf("open failed %d\n", err), 1;
	n = zip_get_num_entries(z, 0);
	qm1();
	printf("%s: %lld entries, heap after open %zu (peak %zu)\n", argv[1], (long long)n, cur, peak);
	for (i = 0; i < n; i++) {
		zip_stat_t st;
		zip_file_t *f;

		zip_stat_init(&st);
		if (zip_stat_index(z, i, 0, &st) < 0)
			return 2;
		if (st.name[strlen(st.name) - 1] == '/')
			continue;
		f = zip_fopen_index(z, i, 0);
		if (!f)
			return 3;
		while ((k = zip_fread(f, buffer, sizeof(buffer))) > 0)
			total += k;
		zip_fclose(f);
	}
	qm7();
	printf("unpacked %llu bytes, heap now %zu peak %zu\n", total, cur, peak);
	zip_discard(z);
	printf("after discard %zu\n", cur);
	return 0;
}
