/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti: no libzip on the projector. Luanti only uses it to unpack downloaded content
 * (fs::extractZipFile, main menu content browser - offline here); this stub makes the archive
 * fail to open, which Luanti reports as a warning. */
#pragma once
#include <stdint.h>
#include <stddef.h>

typedef uint64_t zip_uint64_t;
typedef int64_t zip_int64_t;
typedef struct zip zip_t;
typedef struct zip_file zip_file_t;
typedef struct { int code; } zip_error_t;
typedef struct { const char *name; zip_uint64_t size; zip_uint64_t valid; } zip_stat_t;
#define ZIP_RDONLY 16
#define ZIP_STAT_NAME 1
#define ZIP_STAT_SIZE 4

static inline zip_t *zip_open(const char *p, int f, int *e) { (void)p; (void)f; if (e) *e = 1; return NULL; }
static inline void zip_discard(zip_t *z) { (void)z; }
static inline void zip_error_init_with_code(zip_error_t *e, int c) { e->code = c; }
static inline const char *zip_error_strerror(zip_error_t *e) { (void)e; return "no zip support in this build"; }
static inline void zip_error_fini(zip_error_t *e) { (void)e; }
static inline zip_int64_t zip_get_num_entries(zip_t *z, int f) { (void)z; (void)f; return -1; }
static inline void zip_stat_init(zip_stat_t *s) { s->name = NULL; s->size = 0; s->valid = 0; }
static inline int zip_stat_index(zip_t *z, zip_uint64_t i, int f, zip_stat_t *s) { (void)z; (void)i; (void)f; (void)s; return -1; }
static inline zip_file_t *zip_fopen_index(zip_t *z, zip_uint64_t i, int f) { (void)z; (void)i; (void)f; return NULL; }
static inline int zip_fclose(zip_file_t *f) { (void)f; return 0; }
static inline zip_error_t *zip_get_error(zip_t *z) { (void)z; static zip_error_t e; return &e; }
static inline zip_int64_t zip_fread(zip_file_t *f, void *b, zip_uint64_t n) { (void)f; (void)b; (void)n; return -1; }
