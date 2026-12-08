/* SPDX-License-Identifier: GPL-2.0-only */
/* luxremote: the phone remote of LuxMIPS. Shared declarations. */
#ifndef LR_H
#define LR_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define LR_PORT		8320
#define LR_TOKEN_FILE	"/var/lib/luxmips/remote.token"
#define LR_URL_FILE	"/run/luxremote.url"
#define LR_PID_FILE	"/run/luxremote.pid"
#define LR_MEDIA	"/root/media"
#define LR_APPS		"/usr/share/luxmips/apps"
#define LR_TOKEN_LEN	22		/* 16 random bytes, base64url */
#define SW 1280
#define SH 720

extern const char *p_apps, *p_media, *p_token, *p_url, *p_pid;	/* paths (options, for tests) */
uint32_t now_ms(void);
extern int opt_verbose;
void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* floor(sqrt(v)), integer only (the 74Kc has no FPU): the laser dot and the code screen */
static inline int lr_isqrt(uint32_t v)
{
	uint32_t r = 0, b = 1u << 30;

	while (b > v)
		b >>= 2;
	for (; b; b >>= 2)
		if (v >= r + b) {
			v -= r + b;
			r = (r >> 1) + b;
		} else {
			r >>= 1;
		}
	return (int)r;
}

/* crypto.c */
struct sha256 { uint32_t h[8]; uint64_t len; uint8_t buf[64]; size_t n; };
void sha1(const void *data, size_t n, uint8_t out[20]);
void sha256_init(struct sha256 *c);
void sha256_update(struct sha256 *c, const void *data, size_t n);
void sha256_final(struct sha256 *c, uint8_t out[32]);
void hmac256(const void *key, size_t kn, const void *a, size_t an, const void *b, size_t bn,
	     const void *d, size_t dn, uint8_t out[32]);
void b64(const uint8_t *in, size_t n, char *out, int url);
void hexs(const uint8_t *in, size_t n, char *out);
int unhex(const char *s, size_t len, uint8_t *out, size_t n);
int ct_eq(const void *a, const void *b, size_t n);
void rnd(void *p, size_t n);

/* uin.c: three uinput devices, so every program that reads evdev works unchanged */
enum { D_REMOTE, D_KBD, D_MOUSE, D_N };
int uin_open(void);
void uin_close(void);
int uin_allowed(int dev, int code);
int uin_key(int dev, int code, int value);		/* -1: code not on that device */
void uin_rel(int dx, int dy, int wheel, int hwheel);
int uin_type_char(uint32_t cp);				/* 0 typed, -1 not on the US layout */
void uin_tap(int dev, int code);
extern void (*uin_hook)(int dev, int code, int value);	/* every key we emit (now playing) */
extern const char *uin_err;

/* screen.c: the screen (a VT of our own), the photo view, apps and videos we start */
enum { S_NONE, S_PHOTO, S_APP, S_VIDEO };
int scr_state(void);
const char *scr_what(void);
int scr_photo_begin(char *err, size_t cap);
void scr_photo_rows(const uint8_t *rgb, int y0, int rows);
void scr_photo_end(int ok);
void scr_photo_ttl(uint32_t ms);
void scr_dot(int on, int x, int y);			/* the laser dot over our photo; x, y 0..10000 */
int scr_idle(void);
pid_t scr_menu_app(char *comm, size_t cap);
int scr_active_vt(void);
int scr_menu_owns(pid_t pid);
void scr_close(void);					/* photo off / stop what we started */
int scr_launch(const char *exec, const char *name, int video, char *err, size_t cap);
int scr_console(void);
void scr_signal(int sig);
void scr_child_exit(pid_t pid, int status);
void scr_tick(void);
int scr_child_fd(void);
void scr_child_read(void);
void scr_key_seen(int code, int value);
int scr_watch_fds(int *fds, int max);
void scr_watch_read(int fd);
void scr_shutdown(void);
extern void (*scr_changed)(void);

/* now playing (screen.c) */
struct np { int on, ours, paused, dur_s; pid_t pid; char file[200]; int32_t pos_ms; };
void np_get(struct np *out);
void np_poll(void);

/* apps.c */
struct lapp { char file[64], name[64], name_ru[64], comment[160], comment_ru[160], exec[200], cat[32], icon[24]; int ok, remote, builtin; };
int apps_list(struct lapp *out, int max);
/* every translation of an app's name (comment: of its comment), in the order of its file: fn(ctx,
 * language code, text); the plain Name=/Comment= line is "en" */
void apps_texts(const struct lapp *a, int comment, void (*fn)(void *ctx, const char *code, const char *text), void *ctx);
void lr_field(char *out, size_t cap, const char *v);	/* copy; too long: cut between characters */
#endif
