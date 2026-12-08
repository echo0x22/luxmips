/* SPDX-License-Identifier: GPL-2.0-only */
// jsonbench: heap of Luanti's parse_json step (bundled jsoncpp) for a ContentDB list, MIPS build.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <json/json.h>

extern "C" {
void *__real_malloc(size_t);
void __real_free(void *);
static size_t cur, peak;
void *__wrap_malloc(size_t n)
{
	size_t *p = (size_t *)__real_malloc(n + 8);
	if (!p) return nullptr;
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
}

int main(int argc, char **argv)
{
	FILE *f = fopen(argv[1], "rb");
	std::string s;
	char b[65536];
	size_t k;
	while ((k = fread(b, 1, sizeof(b), f)) > 0)
		s.append(b, k);
	fclose(f);
	size_t base = cur;
	peak = cur;
	{
		Json::Value root;
		Json::CharReaderBuilder builder;
		builder.settings_["stackLimit"] = 16;
		builder.settings_["collectComments"] = false;
		std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
		std::string err;
		bool ok = reader->parse(s.data(), s.data() + s.size(), &root, &err);
		printf("%s: json %zu bytes, ok %d, %u items; tree %zu bytes now, parse peak %zu over the string\n", argv[1],
		       s.size(), ok, root.size(), cur - base, peak - base);
	}
	return 0;
}
