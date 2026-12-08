/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf ad blocker: the compiled filter index (written by compile.py, read by adb.c).
 * Everything is little-endian and 4-byte aligned; the file is mmapped read-only.
 *
 *   header (128 bytes, struct adb_header)
 *   records   variable length: struct adb_rec + pattern bytes, padded to 4; a record is
 *             referenced by (byte offset / 4) into this section
 *   pool      strings (selectors), domain lists, chains, selector lists
 *   hash tables (hosts, tokens, domains, docurl, generic, site, site_exc), each:
 *             u32 bits, u32 n, u32 start[2^bits + 1], then n x { u32 lo; u32 value; }
 *             bucket = fnv64(key) >> (64 - bits), lo = low 32 bits of fnv64(key)
 *
 * A chain value with bit 31 set is a single record reference; otherwise it is a pool offset of
 * { u32 n; u32 ref[n]; }. A domain list (pool) is { u32 n; u32 h[n]; } with
 * h = fnv32(domain) & ~3 | 2 (entity "name.*") | 1 (negated). A selector list (pool) is
 * { u32 n; u32 string_offset[n]; }. */
#ifndef LUXSURF_ADB_FORMAT_H
#define LUXSURF_ADB_FORMAT_H

#include <stdint.h>

#define ADB_MAGIC	"LXADB\0\0\1"
#define ADB_VERSION	1

/* request types; a filter's mask 0 means: everything but documents and popups (for @@
 * exceptions and pure ||host^ filters: everything, documents included, as uBO's strict blocking) */
enum {
	ADB_T_OTHER = 1, ADB_T_SCRIPT = 2, ADB_T_IMAGE = 4, ADB_T_STYLESHEET = 8, ADB_T_OBJECT = 16,
	ADB_T_SUBDOCUMENT = 32, ADB_T_DOCUMENT = 64, ADB_T_XHR = 128, ADB_T_FONT = 256, ADB_T_MEDIA = 512,
	ADB_T_WEBSOCKET = 1024, ADB_T_PING = 2048, ADB_T_POPUP = 4096,
	ADB_T_GENERICHIDE = 0x2000, ADB_T_ELEMHIDE = 0x4000, ADB_T_SPECIFICHIDE = 0x8000,
	ADB_T_NOHIGHLY = 0x10000,	/* adb_cosmetic(): leave out the generic selectors without class/id */
	ADB_T_ALL = 0x0fff,
	ADB_T_DEFAULT = ADB_T_ALL & ~(ADB_T_DOCUMENT | ADB_T_POPUP),
};

/* filter flags */
enum {
	ADB_F_EXCEPT = 1, ADB_F_IMPORTANT = 2, ADB_F_ANCHOR_HOST = 4, ADB_F_ANCHOR_LEFT = 8,
	ADB_F_ANCHOR_RIGHT = 16, ADB_F_MATCHCASE = 32, ADB_F_PUREHOST = 64,
};
enum { ADB_P_ANY = 0, ADB_P_1P = 1, ADB_P_3P = 2 };

struct adb_header {
	char magic[8];
	uint32_t version, total, checksum, nrecords;
	uint32_t off_recs, len_recs, off_pool, len_pool;
	uint32_t off_hosts, off_tokens, off_domains, notok;	/* notok: pool offset of a chain */
	uint32_t off_docurl, off_generic, off_site, off_siteexc;
	uint32_t highly;					/* pool offset of a selector list */
	uint32_t built;						/* unix time */
	uint8_t lists_sha[16];					/* sha256 of the input lists, first 16 bytes */
};

struct adb_rec {
	uint8_t flags, party;
	uint16_t types, pat_len;
	uint16_t tok_off;	/* where the bucket's token starts in pat; 0xffff: not fixed (a * before it) */
	uint32_t doms, to;	/* pool offsets of domain lists, 0 = none */
	char pat[];
};

#endif
