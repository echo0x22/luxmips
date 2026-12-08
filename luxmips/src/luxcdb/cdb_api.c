/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: ContentDB requests, the catalogue merge and the cache files (DESIGN-content.md 7, 9). */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "cdb_api.h"
#include "cdb_fix.h"
#include "cdb_json.h"
#include "cdb_world.h"
#include "cdb_zip.h"
#include "luxcdb_proto.h"

/* ---------------------------------------------------------------- catalogue */
long cdb_tenths(const char *s)
{
	long v = 0, frac = 0;
	int neg = 0, seen = 0;

	while (*s == ' ')
		s++;
	if (*s == '+' || *s == '-')
		neg = *s++ == '-';
	for (; *s >= '0' && *s <= '9'; s++, seen = 1)
		if (v < 100000000)
			v = v * 10 + (*s - '0');
	if (*s == '.' && s[1] >= '0' && s[1] <= '9')
		frac = s[1] - '0', seen = 1;
	if (!seen)
		return -1;
	v = v * 10 + frac;
	return neg ? -v : v;
}

int cdb_catalog_load(struct cat *c)
{
	char path[300], line[1024];
	FILE *f;

	memset(c, 0, sizeof(*c));
	snprintf(path, sizeof(path), "%s/catalog.tsv", P.share);
	if (!(f = fopen(path, "re")))
		return -1;
	while (fgets(line, sizeof(line), f) && c->n < 4096) {
		char *fl[12];
		int k;
		struct cat_row *r;

		if (line[0] == '#' || line[0] == '\n')
			continue;
		k = cdb_split_tabs(line, fl, 12);
		if (k < 11 || !cdb_valid_key(fl[0]))
			continue;
		if (!(c->n & 63)) {
			struct cat_row *nr = realloc(c->r, (size_t)(c->n + 64) * sizeof(*nr));

			if (!nr)
				break;
			c->r = nr;
		}
		r = &c->r[c->n++];
		memset(r, 0, sizeof(*r));
#define CP(dst, i) cdb_sanitize(fl[i], strlen(fl[i]), dst, sizeof(dst) - 1)
		CP(r->key, 0); CP(r->type, 1); CP(r->cls, 2);
		r->release = atol(fl[3]);
		CP(r->delta, 4); CP(r->zip, 5); CP(r->unpacked, 6); CP(r->mapgen, 7); CP(r->fixes, 8); CP(r->flags, 9);
		CP(r->note, 10);
#undef CP
		if (!strcmp(r->delta, "-")) r->delta[0] = 0;	/* "-": not measured, none */
		if (!strcmp(r->mapgen, "-")) r->mapgen[0] = 0;
		if (!strcmp(r->fixes, "-")) r->fixes[0] = 0;
		if (!strcmp(r->flags, "-")) r->flags[0] = 0;
		if (!strcmp(r->note, "-")) r->note[0] = 0;
		if (!strcmp(r->unpacked, "-")) r->unpacked[0] = 0;
		if (!strcmp(r->zip, "-")) r->zip[0] = 0;
	}
	fclose(f);
	return 0;
}

void cdb_catalog_free(struct cat *c)
{
	free(c->r);
	c->r = NULL;
	c->n = 0;
}

const struct cat_row *cdb_catalog_find(const struct cat *c, const char *key)
{
	for (int i = 0; i < c->n; i++)
		if (!strcmp(c->r[i].key, key))
			return &c->r[i];
	return NULL;
}

/* ---------------------------------------------------------------- helpers */
static int cache_dir(const char *sub)
{
	char rel[64];

	snprintf(rel, sizeof(rel), "%s%s%s", LUXCDB_CACHE, sub[0] ? "/" : "", sub);
	return cdb_user_dir(rel);
}

static int get_json(struct cdb_net *n, const char *url, struct cdb_fetch *f, struct cj *j, struct cdb_error *e,
		    cdb_stop_fn stop, void *sctx)
{
	memset(f, 0, sizeof(*f));
	f->url = url;
	f->kind = NB_JSON;
	if (cdb_get_retry(n, f, e, stop, sctx))
		return -1;
	if (!f->body)
		return cdb_fail(e, "json", "empty answer");
	if (cj_parse(j, f->body, f->len, e)) {
		free(f->body);
		f->body = NULL;
		return -1;
	}
	return 0;
}

static int split_key(const char *key, char *author, size_t acap, char *name, size_t ncap)
{
	const char *s = strchr(key, '/');

	if (!s || !cdb_valid_key(key))
		return -1;
	snprintf(author, acap, "%.*s", (int)(s - key), key);
	cdb_strlcpy(name, s + 1, ncap);
	return 0;
}

/* write a cache file atomically from a memory stream */
static int commit(int dirfd, const char *name, char *buf, size_t len)
{
	int r = cdb_write_at(dirfd, name, buf, len, 0);

	free(buf);
	return r;
}

/* ---------------------------------------------------------------- the games list */
int cdb_list_games(struct cdb_net *n, struct cdb_error *e, cdb_stop_fn stop, void *sctx)
{
	char url[400], *gbuf = NULL, *lbuf = NULL;
	size_t glen = 0, llen = 0;
	struct cdb_fetch f;
	struct cj j;
	struct cat cat;
	struct cdb_installed inst;
	FILE *go, *lo;
	int dfd, tfd, i, k, rows = 0;

	snprintf(url, sizeof(url), "%s/api/packages/?type=game&%s", cdb_api_base(), CDB_Q);
	if (get_json(n, url, &f, &j, e, stop, sctx))
		return -1;
	if (cj_type(&j, 0) != 'a') {
		cj_free(&j);
		free(f.body);
		return cdb_fail(e, "json", "the list is not an array");
	}
	cdb_catalog_load(&cat);
	cdb_installed_scan(&inst);
	dfd = cache_dir("");
	tfd = cache_dir("thumb");
	go = open_memstream(&gbuf, &glen);
	lo = open_memstream(&lbuf, &llen);
	if (dfd < 0 || !go || !lo) {
		if (go) fclose(go);
		if (lo) fclose(lo);
		free(gbuf); free(lbuf);
		cj_free(&j);
		free(f.body);
		cdb_catalog_free(&cat);
		cdb_installed_free(&inst);
		if (dfd >= 0) close(dfd);
		if (tfd >= 0) close(tfd);
		return cdb_fail(e, "io", "cache folder");
	}
	fprintf(go, "%s %s\n", LUXCDB_TSV_MAGIC, GT_HEADER);
	fprintf(lo, "%s key\tthumbnail\taliases\ttype\n", LUXCDB_TSV_MAGIC);
	for (k = 0, i = 1; k < cj_size(&j, 0); k++, i = cj_skip(&j, i)) {
		char author[80], name[80], key[160], title[200], desc[600], thumb[400], aliases[400] = "", type[16], kf[180],
			buf[64], gid[80];
		long long rel;
		const struct cat_row *cr;
		const struct cdb_inst_item *it;
		const char *cls;
		int al;

		if (cj_type(&j, i) != 'o')
			continue;
		if (cj_get_str(&j, i, "author", author, sizeof(author)) || cj_get_str(&j, i, "name", name, sizeof(name)))
			continue;
		snprintf(key, sizeof(key), "%s/%s", author, name);
		if (!cdb_valid_key(key))
			continue;
		cj_get_str(&j, i, "title", title, sizeof(title));
		cj_get_str(&j, i, "short_description", desc, sizeof(desc));
		cj_get_str(&j, i, "thumbnail", thumb, sizeof(thumb));
		cj_get_str(&j, i, "type", type, sizeof(type));
		rel = cj_get_i64(&j, i, "release", 0);
		if ((al = cj_get(&j, i, "aliases")) >= 0 && cj_type(&j, al) == 'a') {
			int q = al + 1;

			for (int m = 0; m < cj_size(&j, al); m++, q = cj_skip(&j, q)) {
				char a[160];

				if (cj_str(&j, q, a, sizeof(a)) < 0 || !cdb_valid_key(a) || strlen(aliases) + strlen(a) + 2 >= sizeof(aliases))
					continue;
				if (aliases[0])
					strcat(aliases, ",");
				strcat(aliases, a);
			}
		}
		cr = cdb_catalog_find(&cat, key);
		cdb_normalize_game_id(name, gid, sizeof(gid));
		it = cdb_installed_find(&inst, key, name);
		cls = cr ? cr->cls : "?";
		if (cdb_installed_builtin(&inst, gid))
			cls = "I";	/* a built-in game wins over a download with the same id */
		cdb_tsv_put(go, key, 150, 0);
		cdb_tsv_put(go, title[0] ? title : name, 96, 0);
		cdb_tsv_put(go, author, 64, 0);
		cdb_tsv_put(go, desc, 200, 0);
		snprintf(buf, sizeof(buf), "%lld", rel);
		cdb_tsv_put(go, buf, 20, 0);
		snprintf(buf, sizeof(buf), "%ld", cr ? cr->release : 0L);
		cdb_tsv_put(go, cr && cr->release ? buf : "", 20, 0);
		cdb_tsv_put(go, cls, 4, 0);
		cdb_tsv_put(go, cr ? cr->delta : "", 12, 0);
		cdb_tsv_put(go, cr ? cr->zip : "", 12, 0);
		cdb_tsv_put(go, cr ? cr->mapgen : "", 16, 0);
		cdb_tsv_put(go, cr ? cr->fixes : "", 48, 0);
		cdb_tsv_put(go, cr ? cr->flags : "", 48, 0);
		cdb_tsv_put(go, cr ? cdb_note(cr->note) : (!strcmp(cls, "I") ? cdb_tr("note.built_in", "Built in") : ""), 160, 0);
		snprintf(buf, sizeof(buf), "%ld", it ? it->release : 0L);
		cdb_tsv_put(go, it ? buf : "", 20, 0);
		cdb_key_file(key, kf, sizeof(kf));
		strcat(kf, ".argb");
		cdb_tsv_put(go, tfd >= 0 && cdb_exists_at(tfd, kf) == 1 ? "1" : "0", 2, 1);
		cdb_tsv_put(lo, key, 150, 0);
		cdb_tsv_put(lo, thumb, 390, 0);
		cdb_tsv_put(lo, aliases, 390, 0);
		cdb_tsv_put(lo, type, 12, 1);
		rows++;
	}
	fclose(go);
	fclose(lo);
	cj_free(&j);
	free(f.body);
	cdb_catalog_free(&cat);
	cdb_installed_free(&inst);
	if (commit(dfd, "list.tsv", lbuf, llen) | commit(dfd, "games.tsv", gbuf, glen)) {
		close(dfd);
		if (tfd >= 0) close(tfd);
		return cdb_fail(e, errno == ENOSPC ? "space" : "io", "cannot write the list");
	}
	close(dfd);
	if (tfd >= 0)
		close(tfd);
	cdb_log("games list: %d packages", rows);
	return 0;
}

/* the list's row: title and live release from games.tsv, aliases from list.tsv */
static int tsv_find(const char *file, const char *key, char **f, int nf, char *line, size_t cap)
{
	int dfd = cache_dir("");
	FILE *in;
	int fd, found = -1;

	if (dfd < 0)
		return -1;
	fd = openat(dfd, file, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	close(dfd);
	if (fd < 0 || !(in = fdopen(fd, "r"))) {
		if (fd >= 0)
			close(fd);
		return -1;
	}
	while (fgets(line, (int)cap, in)) {
		if (line[0] == '#')
			continue;
		if (cdb_split_tabs(line, f, nf) >= 2 && !strcmp(f[0], key)) {
			found = 0;
			break;
		}
	}
	fclose(in);
	return found;
}

int cdb_list_lookup(const char *key, char *title, size_t tcap, long *live, char *aliases, size_t acap)
{
	char line[2048], *f[GT_NCOL + 1];

	if (title && tcap) title[0] = 0;
	if (aliases && acap) aliases[0] = 0;
	if (live) *live = 0;
	if (tsv_find("games.tsv", key, f, GT_NCOL, line, sizeof(line)))
		return -1;
	if (title) cdb_strlcpy(title, f[GT_TITLE], tcap);
	if (live) *live = atol(f[GT_LIVE]);
	if (aliases && !tsv_find("list.tsv", key, f, 4, line, sizeof(line)))
		cdb_strlcpy(aliases, f[2], acap);
	return 0;
}

/* ---------------------------------------------------------------- details */
size_t cdb_markdown_text(const char *in, char *out, size_t cap)
{
	size_t o = 0;
	int blank = 0, fence = 0;
	const char *p = in;

	if (!cap)
		return 0;
#define PUT(c) do { if (o + 1 < cap) out[o++] = (char)(c); } while (0)
	while (*p) {
		const char *e = strchr(p, '\n'), *s = p, *end;
		size_t ll = e ? (size_t)(e - p) : strlen(p);

		end = p + ll;
		while (end > s && (end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t'))
			end--;
		p += ll + (e != NULL);
		while (s < end && (*s == ' ' || *s == '\t'))
			s++;
		if (end - s >= 3 && !strncmp(s, "```", 3)) {
			fence = !fence;
			continue;
		}
		if (s == end) {
			if (!blank && o)
				PUT('\n');
			blank = 1;
			continue;
		}
		blank = 0;
		if (!fence) {
			while (s < end && *s == '#')
				s++;
			while (s < end && *s == '>')
				s++;
			while (s < end && *s == ' ')
				s++;
			if (end - s >= 2 && (*s == '*' || *s == '-' || *s == '+') && s[1] == ' ') {
				PUT(0xE2); PUT(0x80); PUT(0xA2); PUT(' ');	/* "• " */
				s += 2;
			}
		}
		while (s < end) {
			if (!fence && (*s == '*' || *s == '`' || (*s == '_' && s[1] == '_'))) {
				s += (*s == '_') ? 2 : 1;
				continue;
			}
			if (!fence && (*s == '[' || (*s == '!' && s[1] == '['))) {	/* [text](url) -> text */
				const char *t = s + (*s == '!') + 1, *rb = memchr(t, ']', (size_t)(end - t));

				if (rb && rb + 1 < end && rb[1] == '(') {
					const char *rp = memchr(rb, ')', (size_t)(end - rb));

					if (rp) {
						if (*s != '!')
							for (const char *q = t; q < rb; q++)
								if (*q != '*' && *q != '`')
									PUT(*q);
						s = rp + 1;
						continue;
					}
				}
			}
			if (!fence && *s == '<') {	/* HTML tags */
				const char *gt = memchr(s, '>', (size_t)(end - s));

				if (gt && gt - s < 200) {
					s = gt + 1;
					continue;
				}
			}
			if (*s == '&') {
				static const struct { const char *ent; char c; } ents[] = {
					{ "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&#39;", '\'' } };
				size_t m;

				for (m = 0; m < sizeof(ents) / sizeof(ents[0]); m++) {
					size_t el = strlen(ents[m].ent);

					if ((size_t)(end - s) >= el && !strncmp(s, ents[m].ent, el)) {
						PUT(ents[m].c);
						s += el;
						break;
					}
				}
				if (m < sizeof(ents) / sizeof(ents[0]))
					continue;
			}
			PUT(*s);
			s++;
		}
		PUT('\n');
	}
	while (o && out[o - 1] == '\n')
		o--;
	out[o] = 0;
#undef PUT
	return o;
}

static void join_array(const struct cj *j, int obj, const char *key, char *out, size_t cap)
{
	int a = cj_get(j, obj, key), q;

	out[0] = 0;
	if (a < 0 || cj_type(j, a) != 'a')
		return;
	q = a + 1;
	for (int m = 0; m < cj_size(j, a); m++, q = cj_skip(j, q)) {
		char s[96];

		if (cj_str(j, q, s, sizeof(s)) < 0 || strlen(out) + strlen(s) + 3 >= cap)
			continue;
		if (out[0])
			strcat(out, ", ");
		strcat(out, s);
	}
}

int cdb_package_info(struct cdb_net *n, const char *key, struct cdb_error *e, cdb_stop_fn stop, void *sctx)
{
	char url[400], author[80], name[80], kf[180], s[400], *obuf = NULL, *desc = NULL, *txt = NULL;
	size_t olen = 0;
	struct cdb_fetch f;
	struct cj j;
	FILE *o;
	int ifd, dfd, d, r = -1;
	static const char *const keys[] = { "title", "author", "license", "media_license", "dev_state", "short_description",
					    "type", "repo", "forum_url" };

	if (split_key(key, author, sizeof(author), name, sizeof(name)))
		return cdb_fail(e, "internal", "bad key");
	snprintf(url, sizeof(url), "%s/api/packages/%s/%s/", cdb_api_base(), author, name);
	if (get_json(n, url, &f, &j, e, stop, sctx))
		return -1;
	ifd = cache_dir("info");
	dfd = cache_dir("desc");
	o = open_memstream(&obuf, &olen);
	if (cj_type(&j, 0) != 'o' || ifd < 0 || dfd < 0 || !o) {
		cdb_fail(e, cj_type(&j, 0) != 'o' ? "json" : "io", "package details");
		goto out;
	}
	fprintf(o, "%s name\tvalue\n", LUXCDB_TSV_MAGIC);
	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		cj_get_str(&j, 0, keys[i], s, sizeof(s));
		fprintf(o, "%s\t", keys[i]);
		cdb_tsv_put(o, s, 300, 1);
	}
	join_array(&j, 0, "content_warnings", s, sizeof(s));
	fputs("warnings\t", o);
	cdb_tsv_put(o, s, 300, 1);
	join_array(&j, 0, "tags", s, sizeof(s));
	fputs("tags\t", o);
	cdb_tsv_put(o, s, 300, 1);
	fprintf(o, "release\t%lld\n", cj_get_i64(&j, 0, "release", 0));
	fclose(o);
	o = NULL;
	d = cj_get(&j, 0, "long_description");
	if (d >= 0 && cj_type(&j, d) == 's') {
		desc = malloc(65536);
		txt = malloc(16384);
		if (desc && txt && cj_str(&j, d, desc, 65536) >= 0) {
			size_t tl = cdb_markdown_text(desc, txt, 16384);
			char *clean = malloc(tl * 3 + 4);

			if (clean) {	/* keep newlines, drop other control characters */
				size_t cl = 0, a = 0;

				while (a < tl) {
					size_t b = a;
					char line[2048];

					while (b < tl && txt[b] != '\n' && b - a < sizeof(line) - 1)
						b++;
					cdb_sanitize(txt + a, b - a, clean + cl, (b - a) * 3);
					cl += strlen(clean + cl);
					if (b < tl && txt[b] == '\n')
						clean[cl++] = '\n', b++;
					a = b;
				}
				cdb_key_file(key, kf, sizeof(kf));
				strcat(kf, ".txt");
				cdb_write_at(dfd, kf, clean, cl, 0);
				free(clean);
			}
		}
	}
	cdb_key_file(key, kf, sizeof(kf));
	strcat(kf, ".tsv");
	if (cdb_write_at(ifd, kf, obuf, olen, 0)) {
		cdb_fail(e, "io", "cannot write the details");
		goto out;
	}
	r = 0;
out:
	if (o)
		fclose(o);
	free(obuf);
	free(desc);
	free(txt);
	cj_free(&j);
	free(f.body);
	if (ifd >= 0) close(ifd);
	if (dfd >= 0) close(dfd);
	return r;
}

/* ---------------------------------------------------------------- release record */
int cdb_release_record(struct cdb_net *n, const char *key, long release, struct cdb_release *r,
		       struct cdb_error *e, cdb_stop_fn stop, void *sctx)
{
	char url[400], author[80], name[80];
	struct cdb_fetch f;
	struct cj j;
	int sh, ok = -1;
	long long size;

	memset(r, 0, sizeof(*r));
	if (split_key(key, author, sizeof(author), name, sizeof(name)) || release <= 0)
		return cdb_fail(e, "internal", "bad key or release");
	snprintf(url, sizeof(url), "%s/api/packages/%s/%s/releases/%ld/", cdb_api_base(), author, name, release);
	if (get_json(n, url, &f, &j, e, stop, sctx))
		return -1;
	if (cj_type(&j, 0) != 'o') {
		cdb_fail(e, "json", "release record");
		goto out;
	}
	r->id = (long)cj_get_i64(&j, 0, "id", 0);
	size = cj_get_i64(&j, 0, "size", -1);
	cj_get_str(&j, 0, "url", r->url, sizeof(r->url));
	cj_get_str(&j, 0, "title", r->title, sizeof(r->title));
	cj_get_str(&j, 0, "release_date", r->date, sizeof(r->date));
	sh = cj_get(&j, 0, "sha256");
	if (r->id != release) {
		cdb_fail(e, "json", "release record for another release");
		goto out;
	}
	if (sh < 0 || cj_type(&j, sh) != 's' || cj_str(&j, sh, r->sha256, sizeof(r->sha256)) != 64) {
		cdb_fail(e, "nohash", "ContentDB has not checked this version yet");
		goto out;
	}
	for (int i = 0; i < 64; i++) {
		r->sha256[i] = (char)tolower((unsigned char)r->sha256[i]);
		if (!isxdigit((unsigned char)r->sha256[i])) {
			cdb_fail(e, "nohash", "bad checksum in the release record");
			goto out;
		}
	}
	if (size <= 0 || size > (2LL << 30)) {
		cdb_fail(e, "json", "bad size in the release record");
		goto out;
	}
	r->size = (unsigned long long)size;
	if (!cdb_url_allowed(r->url)) {
		cdb_fail(e, "net", "download address not allowed");
		goto out;
	}
	ok = 0;
out:
	cj_free(&j);
	free(f.body);
	return ok;
}

/* ---------------------------------------------------------------- thumbnails */
int cdb_thumbnail(struct cdb_net *n, const char *key, struct cdb_error *e, cdb_stop_fn stop, void *sctx)
{
	char line[2048], *fl[4], url[400], kf[180], prefix[300];
	struct cdb_fetch f;
	uint32_t *px = NULL;
	int w, h, tfd, r = -1;
	char *p;

	if (tsv_find("list.tsv", key, fl, 4, line, sizeof(line)) || !fl[1][0])
		return cdb_fail(e, "404", "no thumbnail");
	snprintf(prefix, sizeof(prefix), "%s/thumbnails/1/", cdb_api_base());
	if (strncmp(fl[1], prefix, strlen(prefix)) || strlen(fl[1]) >= sizeof(url))
		return cdb_fail(e, "net", "thumbnail address not allowed");
	cdb_strlcpy(url, fl[1], sizeof(url));
	p = url + strlen(prefix) - 2;	/* /1/ -> /2/: 270x180, as upstream's screenshots.lua */
	*p = '2';
	memset(&f, 0, sizeof(f));
	f.url = url;
	f.kind = NB_THUMB;
	if (cdb_get_retry(n, &f, e, stop, sctx))
		goto out;
	if (cdb_png_argb(f.body, f.len, 360, 240, &px, &w, &h)) {
		cdb_fail(e, "png", "thumbnail is not a PNG we can read");
		goto out;
	}
	if ((tfd = cache_dir("thumb")) < 0) {
		cdb_fail(e, "io", "thumbnail folder");
		goto out;
	}
	{
		size_t bytes = 16 + (size_t)w * (size_t)h * 4;
		unsigned char *buf = malloc(bytes);

		if (buf) {
			memcpy(buf, LUXCDB_ARGB_MAGIC, 4);
			for (int i = 0; i < 4; i++) {
				buf[4 + i] = (unsigned char)((unsigned)w >> (8 * i));
				buf[8 + i] = (unsigned char)((unsigned)h >> (8 * i));
				buf[12 + i] = 0;
			}
			for (size_t i = 0; i < (size_t)w * (size_t)h; i++)
				for (int b = 0; b < 4; b++)
					buf[16 + i * 4 + (size_t)b] = (unsigned char)(px[i] >> (8 * b));
			cdb_key_file(key, kf, sizeof(kf));
			strcat(kf, ".argb");
			r = cdb_write_at(tfd, kf, buf, bytes, 0);
			if (r)
				cdb_fail(e, "io", "cannot write the thumbnail");
			free(buf);
		} else {
			cdb_fail(e, "memory", "thumbnail");
		}
	}
	close(tfd);
out:
	free(px);
	free(f.body);
	return r;
}

/* ---------------------------------------------------------------- preflight */
int cdb_preflight(struct cdb_net *n, const char *key, long release, struct cdb_error *e, cdb_stop_fn stop, void *sctx)
{
	struct cdb_release rec;
	struct cdb_fetch f;
	struct zsrc src;
	struct zip z;
	struct zstats st;
	char kf[180], out[600];
	const char *hint;
	int pfd, r = -1;

	if (cdb_release_record(n, key, release, &rec, e, stop, sctx))
		return -1;
	memset(&f, 0, sizeof(f));
	f.url = rec.url;
	f.kind = NB_PREFLIGHT;
	f.suffix = ZIP_TAIL;
	if (cdb_get_retry(n, &f, e, stop, sctx))
		return -1;
	if (f.status != 206 || f.cr_total != rec.size) {
		free(f.body);
		return cdb_fail(e, "http", "the server does not answer range requests");
	}
	src = (struct zsrc){ .fd = -1, .mem = (unsigned char *)f.body, .mem_off = f.cr_start, .mem_len = f.len,
			     .size = rec.size };
	if (zip_open(&z, &src, e))
		goto out;
	if (z.cd_off < f.cr_start) {	/* the central directory starts before the tail: fetch it */
		uint64_t from = z.cd_off, to = z.eocd_off + 21;

		if (to - from + 1 > (2u << 20)) {
			cdb_fail(e, "toolarge", "central directory too large");
			goto out;
		}
		free(f.body);
		memset(&f, 0, sizeof(f));
		f.url = rec.url;
		f.kind = NB_PREFLIGHT;
		f.range_from = from;
		f.range_to = to;
		if (cdb_get_retry(n, &f, e, stop, sctx))
			goto out;
		if (f.status != 206 || f.cr_start != from || f.len != to - from + 1) {
			cdb_fail(e, "http", "bad range answer");
			goto out;
		}
		z.src.mem = (unsigned char *)f.body;
		z.src.mem_off = from;
		z.src.mem_len = f.len;
	}
	if (zip_scan(&z, &st, 1ULL << 30, e))
		goto out;
	hint = st.lua_bytes <= 330 * 1024 ? "probably fits" : st.lua_bytes < 730 * 1024 ? "may not fit" : "probably too big";
	snprintf(out, sizeof(out),
		 "%s name\tvalue\nlua_kb\t%llu\npng_count\t%u\npng_kb\t%llu\nogg_kb\t%llu\nmodels\t%u\nentries\t%u\n"
		 "unpacked_kb\t%llu\nzip_kb\t%llu\nhint\t%s\nrelease\t%ld\n",
		 LUXCDB_TSV_MAGIC, (unsigned long long)(st.lua_bytes >> 10), st.png_count,
		 (unsigned long long)(st.png_bytes >> 10), (unsigned long long)(st.ogg_bytes >> 10), st.model_count,
		 st.entries, (unsigned long long)(st.unpacked >> 10), (unsigned long long)(rec.size >> 10), hint, release);
	if ((pfd = cache_dir("pre")) < 0) {
		cdb_fail(e, "io", "preflight folder");
		goto out;
	}
	cdb_key_file(key, kf, sizeof(kf));
	strcat(kf, ".tsv");
	r = cdb_write_at(pfd, kf, out, strlen(out), 0);
	close(pfd);
	if (r)
		cdb_fail(e, "io", "cannot write the preflight");
out:
	free(f.body);
	return r;
}
