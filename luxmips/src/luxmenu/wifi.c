/* SPDX-License-Identifier: GPL-2.0-only */
/* Asynchronous wpa_supplicant worker for Settings -> Wi-Fi. Credentials stay in memory and off argv. */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "lm.h"
#include "i18n.h"
#include "wifi.h"

struct wifi_list wifi_list;
enum wifi_job wifi_busy;
char wifi_message[256];
int wifi_message_warn;
char wifi_target_name[64];
uint32_t wifi_last_scan_ms;

static pthread_t thread;
static atomic_int done, cancel;
static int cleanup_registered;
static struct {
	enum wifi_job job;
	char socket[108], lease[128];
	const char *notice;	/* a catalog key (wifi.n.*, wifi.err.*), translated by wifi_collect() */
	struct wifi_network target;
	struct wifi_list list;
	struct vf_wifi_profile profile;
	int joined, saved_id, removed_id, disconnected, replace_saved, scan_ok;
} work;

static void wipe(void *data, size_t length)
{
	volatile unsigned char *p = data;
	while (length--) *p++ = 0;
}

static int64_t monotonic_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int security(const char *flags)
{
	if (strstr(flags, "-PSK") || strstr(flags, "+PSK")) return VF_WIFI_PSK;
	if (strstr(flags, "-SAE") || strstr(flags, "+SAE")) return VF_WIFI_SAE;
	/* An unknown protection mode must not create an open profile. */
	const char *p = flags;
	while (*p) {
		if (!strncmp(p, "[ESS]", 5) || !strncmp(p, "[WPS]", 5)) p += 5;
		else return WIFI_OTHER;
	}
	return strstr(flags, "[ESS]") ? VF_WIFI_OPEN : WIFI_OTHER;
}

struct known {
	int id, enabled, current, length;
	unsigned char ssid[32];
};

/* Keep the enabled flags for all saved networks. SELECT_NETWORK disables its siblings. */
static int saved_networks(struct vf_wpa *c, struct known **out)
{
	char *buf = malloc(VF_WPA_REPLY_MAX + 1), *p, *next;
	int count = 0;
	const char header[] = "network id / ssid / bssid / flags\n";
	*out = NULL;
	if (!buf || vf_wpa_request(c, "LIST_NETWORKS", buf, VF_WPA_REPLY_MAX + 1) < 0 ||
	    strncmp(buf, header, sizeof(header) - 1)) goto fail;
	for (p = buf + sizeof(header) - 1; *p; p = next) {
		char *ssid = strchr(p, '\t'), *bssid, *flags, *end;
		char status[256];
		struct vf_wifi_status st;
		if (!ssid) goto fail;
		*ssid++ = 0;
		long id = strtol(p, &end, 10);
		if (!*p || *end || id < 0 || id > INT_MAX) goto fail;
		bssid = strchr(ssid, '\t');
		if (!bssid) goto fail;
		*bssid++ = 0;
		flags = strchr(bssid, '\t');
		if (!flags) goto fail;
		flags++;
		next = strchr(flags, '\n');
		if (next) *next++ = 0; else next = flags + strlen(flags);
		int n = snprintf(status, sizeof(status), "wpa_state=DISCONNECTED\nssid=%s\n", ssid);
		vf_wifi_status_init(&st);
		if (n < 0 || (size_t)n >= sizeof(status) || vf_wifi_parse_status(&st, status, (size_t)n)) goto fail;
		struct known *list = realloc(*out, (count + 1) * sizeof(**out));
		if (!list) goto fail;
		*out = list;
		list[count].id = (int)id;
		list[count].current = strstr(flags, "[CURRENT]") != NULL;
		list[count].enabled = !strstr(flags, "[DISABLED]") && !strstr(flags, "[P2P-PERSISTENT]");
		list[count].length = (int)st.ssid_length;
		memcpy(list[count++].ssid, st.ssid, st.ssid_length);
	}
	free(buf);
	return count;
fail:
	free(buf); free(*out); *out = NULL;
	return -1;
}

static int saved_matches(struct vf_wpa *c, int id, int mode)
{
	char cmd[64], reply[128];
	snprintf(cmd, sizeof(cmd), "GET_NETWORK %d key_mgmt", id);
	if (vf_wpa_request(c, cmd, reply, sizeof(reply)) < 0) return 0;
	reply[strcspn(reply, "\r\n")] = 0;
	if (mode == VF_WIFI_OPEN) return !strcmp(reply, "NONE");
	return mode == VF_WIFI_PSK ? strstr(reply, "WPA-PSK") != NULL :
	       mode == VF_WIFI_SAE && strstr(reply, "SAE") != NULL;
}

static int network_order(const void *left, const void *right)
{
	const struct wifi_network *a = left, *b = right;
	if (a->connected != b->connected) return b->connected - a->connected;
	int sa = a->saved_id >= 0, sb = b->saved_id >= 0;
	if (sa != sb) return sb - sa;
	return a->signal != b->signal ? b->signal - a->signal : strcmp(a->name, b->name);
}

static void store_scan(const struct vf_wifi_scan *scan, struct vf_wpa *c, const struct known *saved, int n)
{
	const struct vf_wifi_status *st = vf_wpa_state(c);
	int cur_id = st->state == VF_WIFI_CONNECTED ? st->network_id : -1;
	struct wifi_list *list = &work.list;
	list->n = 0;
	for (size_t i = 0; i < scan->count; i++) {
		const struct vf_wifi_ap *ap = &scan->ap[i];
		int sec = security(ap->flags), j;
		if (!ap->ssid_length) continue;
		for (j = 0; j < list->n; j++)
			if (list->ap[j].length == (int)ap->ssid_length && list->ap[j].security == sec &&
			    !memcmp(list->ap[j].ssid, ap->ssid, ap->ssid_length)) break;
		struct wifi_network *dst = &list->ap[j];
		if (j < list->n) {
			if (ap->signal > dst->signal) dst->signal = ap->signal;
			continue;
		}
		if (list->n >= VF_WIFI_SCAN_MAX) continue;
		list->n++;
		dst->length = (int)ap->ssid_length;
		memcpy(dst->ssid, ap->ssid, ap->ssid_length);
		char *s = dst->name;
		for (size_t k = 0; k < ap->ssid_length; k++) {
			unsigned ch = ap->ssid[k];
			if (ch < 32 || ch == 127) s += sprintf(s, "\\x%02x", ch);
			else *s++ = (char)ch;
		}
		*s = 0;
		dst->security = sec;
		dst->signal = ap->signal;
		dst->saved_id = -1;
		dst->connected = 0;
		for (int k = 0; k < n; k++)
			if (saved[k].length == dst->length && !memcmp(saved[k].ssid, dst->ssid, dst->length) &&
			    saved_matches(c, saved[k].id, sec)) {
				dst->saved_id = saved[k].id;
				if (saved[k].id == cur_id || (cur_id >= 0 && saved[k].current))
					dst->connected = 1;
				break;
			}
	}
	qsort(list->ap, list->n, sizeof(list->ap[0]), network_order);
}

static void scan_networks(struct vf_wpa *c, struct known *saved, int n)
{
	int64_t deadline = monotonic_ms() + 12000;
	if (vf_wpa_scan(c)) goto failed;
	while (vf_wpa_state(c)->scan_pending && monotonic_ms() < deadline && !atomic_load(&cancel))
		if (vf_wpa_poll(c, 100) < 0) goto failed;
	if (atomic_load(&cancel)) {
		work.notice = "wifi.n.scan_cancelled";
		return;
	}
	if (vf_wpa_state(c)->scan_pending || vf_wpa_state(c)->scan_failed) goto failed;
	struct vf_wifi_scan *scan = malloc(sizeof(*scan));
	if (!scan) goto failed;
	int rc = vf_wpa_scan_results(c, scan);
	if (rc == 0) {
		store_scan(scan, c, saved, n);
		work.scan_ok = 1;
	}
	free(scan);
	if (rc) goto failed;
	work.notice = work.list.n == 1 ? "wifi.n.found_one" : "wifi.n.found_fmt";
	return;
failed:
	work.notice = "wifi.err.scan";
}

static int enable_previous(struct vf_wpa *c, struct known *list, int n, int selected, int skip_id)
{
	char cmd[64], reply[32];
	int ok = 1;
	for (int i = 0; i < n; i++) {
		if (!list[i].enabled || list[i].id == selected || list[i].id == skip_id) continue;
		snprintf(cmd, sizeof(cmd), "ENABLE_NETWORK %d no-connect", list[i].id);
		if (vf_wpa_request(c, cmd, reply, sizeof(reply)) < 0 || strcmp(reply, "OK\n")) ok = 0;
	}
	return ok;
}

static int associated(struct vf_wpa *c, int id)
{
	const struct vf_wifi_status *s = vf_wpa_state(c);
	int64_t deadline = monotonic_ms() + 18000, refresh = 0;
	while (monotonic_ms() < deadline && !atomic_load(&cancel)) {
		if (vf_wpa_poll(c, 100) < 0) break;
		if (s->network_id == id && s->state == VF_WIFI_FAILED) break;
		if (monotonic_ms() < refresh && s->state != VF_WIFI_CONNECTED) continue;
		if (vf_wpa_status(c)) break;
		if (s->state == VF_WIFI_CONNECTED && s->network_id == id) return 1;
		refresh = monotonic_ms() + 500;
	}
	return 0;
}

static int renew_dhcp(const char *pid_file)
{
#ifndef LUXMENU_SIM
	int pid = 0;
	FILE *f = fopen(pid_file, "r");
	if (f) { if (fscanf(f, "%d", &pid) != 1) pid = 0; fclose(f); }
	if (pid > 1) {
		char path[64], comm[32] = "";
		snprintf(path, sizeof(path), "/proc/%d/comm", pid);
		f = fopen(path, "r");
		if (f) { if (!fgets(comm, sizeof(comm), f)) comm[0] = 0; fclose(f); }
		if (!strcmp(comm, "udhcpc\n")) return kill(pid, SIGUSR1) == 0;
	}
#else
	(void)pid_file;
#endif
	return 0;
}

static void join_network(struct vf_wpa *c, struct known *list, int n)
{
	const struct vf_wifi_status *st = vf_wpa_state(c);
	int old = st->network_id, id = -1, replace_id = work.replace_saved ? work.target.saved_id : -1;
	int created = work.target.saved_id < 0 || work.replace_saved, changed = 0;
	if (!created) {
		for (int k = 0; k < n; k++)
			if (list[k].id == work.target.saved_id && list[k].length == work.target.length &&
			    !memcmp(list[k].ssid, work.target.ssid, work.target.length) &&
			    saved_matches(c, list[k].id, work.target.security)) id = list[k].id;
		if (id < 0) { work.notice = "wifi.n.changed"; return; }
		if (old == id && st->state == VF_WIFI_CONNECTED) {
			work.joined = 1; work.saved_id = id;
			work.notice = "wifi.n.already";
			return;
		}
		changed = vf_wpa_select(c, id) == 0;
	} else {
		changed = vf_wpa_connect(c, &work.profile, &id) == 0;
	}
	if (!changed || !associated(c, id)) {
		int ok = 1, cancelled = atomic_load(&cancel);
		if (changed && created) ok = vf_wpa_remove(c, id) == 0;
		if (changed && old >= 0 && old != id && vf_wpa_select(c, old)) ok = 0;
		if (changed && !created && old != id) {
			for (int i = 0; i < n; i++) if (list[i].id == id && !list[i].enabled) {
				char cmd[48], reply[16];
				snprintf(cmd, sizeof(cmd), "DISABLE_NETWORK %d", id);
				if (vf_wpa_request(c, cmd, reply, sizeof(reply)) < 0 || strcmp(reply, "OK\n")) ok = 0;
			}
		}
		if (!enable_previous(c, list, n, old, -1)) ok = 0;
		if (cancelled)
			work.notice = "wifi.n.join_cancelled";
		else
			work.notice = ok ? "wifi.err.join" : "wifi.err.join_recovery";
		return;
	}
	work.joined = 1;
	int removed_old = 1;
	if (replace_id >= 0 && replace_id != id) {
		if (vf_wpa_remove(c, replace_id) == 0) work.removed_id = replace_id;
		else removed_old = 0;
	}
	int restored = enable_previous(c, list, n, id, work.removed_id);
	int renewed = renew_dhcp(work.lease);
	work.saved_id = id;
	if (!removed_old || !restored) work.notice = "wifi.err.profiles";
	else if (vf_wpa_save(c)) work.notice = "wifi.err.session_join";
	else work.notice = renewed ? "wifi.n.saved_renew" : "wifi.n.saved";
}

static void forget_network(struct vf_wpa *c, struct known *list, int n)
{
	const struct vf_wifi_status *st = vf_wpa_state(c);
	int id = -1;
	for (int k = 0; k < n; k++)
		if (list[k].id == work.target.saved_id && list[k].length == work.target.length &&
		    !memcmp(list[k].ssid, work.target.ssid, work.target.length)) {
			id = list[k].id;
			break;
		}
	if (id < 0) {
		work.notice = "wifi.n.not_saved";
		return;
	}
	if (st->state == VF_WIFI_CONNECTED && st->network_id == id)
		(void)vf_wpa_disconnect(c);
	if (vf_wpa_remove(c, id)) {
		work.notice = "wifi.err.forget";
		return;
	}
	work.removed_id = id;
	work.joined = 1;
	if (vf_wpa_save(c))
		work.notice = "wifi.err.session_forget";
	else
		work.notice = "wifi.n.forgotten";
}

static void disconnect_network(struct vf_wpa *c)
{
	if (vf_wpa_disconnect(c)) {
		work.notice = "wifi.err.disconnect";
		return;
	}
	work.disconnected = 1;
	work.joined = 1;
	work.notice = "wifi.n.disconnected";
}

static void *network_worker(void *ignored)
{
	struct known *list = NULL;
	char error[160];
	struct vf_wpa *c = vf_wpa_open(work.socket, 1200, error, sizeof(error));
	int n;
	(void)ignored;
	if (!c || vf_wpa_status(c)) work.notice = "wifi.err.control";
	else if (work.job == WIFI_DISCONNECT) disconnect_network(c);
	else if ((n = saved_networks(c, &list)) < 0) work.notice = "wifi.err.read";
	else if (work.job == WIFI_SCAN) scan_networks(c, list, n);
	else if (work.job == WIFI_FORGET) forget_network(c, list, n);
	else join_network(c, list, n);
	vf_wpa_close(c);
	free(list);
	wipe(&work.profile, sizeof(work.profile));
	atomic_store(&done, 1);
	return NULL;
}

static void finish_worker(void)
{
	if (!wifi_busy) return;
	atomic_store(&cancel, 1);
	pthread_join(thread, NULL);
	wifi_busy = WIFI_IDLE;
}

static int launch(enum wifi_job job, const char *status_text)
{
	const char *iface = !strncmp(SI.ifname, "wlan", 4) ? SI.ifname : "wlan0";
	char path[64];
	snprintf(path, sizeof(path), "/run/wpa_supplicant/%s", iface);
	snprintf(work.socket, sizeof(work.socket), "%s", sys_path(path));
	snprintf(work.lease, sizeof(work.lease), "/run/udhcpc.%s.pid", iface);
	work.job = job;
	work.joined = 0;
	work.saved_id = -1;
	work.removed_id = -1;
	work.disconnected = 0;
	work.scan_ok = 0;
	work.notice = NULL;
	atomic_store(&cancel, 0);
	atomic_store(&done, 0);
	if (pthread_create(&thread, NULL, network_worker, NULL)) {
		wipe(&work.profile, sizeof(work.profile));
		snprintf(wifi_message, sizeof(wifi_message), "%s", I("wifi.err.start"));
		wifi_message_warn = 1;
		return 0;
	}
	wifi_busy = job;
	snprintf(wifi_message, sizeof(wifi_message), "%s", status_text);
	wifi_message_warn = 0;
	if (!cleanup_registered) { atexit(finish_worker); cleanup_registered = 1; }
	return 1;
}

int wifi_scan_start(void)
{
	if (wifi_busy) return 0;
	work.list.n = 0;
	wifi_target_name[0] = 0;
	return launch(WIFI_SCAN, I("wifi.busy.scan"));
}

int wifi_join_start(int index, const char *password, int replace_saved)
{
	if (wifi_busy || index < 0 || index >= wifi_list.n) return 0;
	work.target = wifi_list.ap[index];
	work.replace_saved = replace_saved && work.target.saved_id >= 0;
	struct wifi_network *a = &work.target;
	size_t len = strlen(password);
	int need_secret = a->saved_id < 0 || work.replace_saved;
	if (a->security == WIFI_OTHER || len > 64) return 0;
	if (need_secret && ((a->security == VF_WIFI_PSK && (len < 8 || (len == 64 && strspn(password, "0123456789abcdefABCDEF") != 64))) ||
	    (a->security == VF_WIFI_SAE && (len == 0 || len > 63)))) {
		snprintf(wifi_message, sizeof(wifi_message), "%s",
		         a->security == VF_WIFI_SAE ? I("wifi.pass.sae") : I("wifi.pass.psk"));
		wifi_message_warn = 0;
		return 0;
	}
	memcpy(work.profile.ssid, a->ssid, a->length);
	work.profile.ssid_length = a->length;
	work.profile.security = a->security;
	memcpy(work.profile.secret, password, len + 1);
	snprintf(wifi_target_name, sizeof(wifi_target_name), "%s", a->name);
	char msg[256];
	snprintf(msg, sizeof(msg), I("wifi.busy.join_fmt"), wifi_target_name);
	return launch(WIFI_JOIN, msg);
}

int wifi_forget_start(int index)
{
	if (wifi_busy || index < 0 || index >= wifi_list.n || wifi_list.ap[index].saved_id < 0) return 0;
	work.target = wifi_list.ap[index];
	work.replace_saved = 0;
	snprintf(wifi_target_name, sizeof(wifi_target_name), "%s", work.target.name);
	char msg[256];
	snprintf(msg, sizeof(msg), I("wifi.busy.forget_fmt"), wifi_target_name);
	return launch(WIFI_FORGET, msg);
}

int wifi_disconnect_start(void)
{
	if (wifi_busy) return 0;
	wifi_target_name[0] = 0;
	return launch(WIFI_DISCONNECT, I("wifi.busy.disconnect"));
}

void wifi_cancel(void)
{
	if (wifi_busy)
		atomic_store(&cancel, 1);
}

int wifi_collect(void)
{
	if (!wifi_busy || !atomic_load(&done)) return 0;
	enum wifi_job job = wifi_busy;
	pthread_join(thread, NULL);
	if (job == WIFI_SCAN && work.scan_ok) {
		wifi_list = work.list;
		wifi_last_scan_ms = now_ms() ? now_ms() : 1;
	} else if (job == WIFI_JOIN && work.joined) {
		for (int i = 0; i < wifi_list.n; i++) {
			struct wifi_network *ap = &wifi_list.ap[i];
			int match = ap->security == work.target.security && ap->length == work.target.length &&
			            !memcmp(ap->ssid, work.target.ssid, ap->length);
			ap->connected = match;
			if (match && work.saved_id >= 0) ap->saved_id = work.saved_id;
		}
		qsort(wifi_list.ap, wifi_list.n, sizeof(wifi_list.ap[0]), network_order);
	} else if (job == WIFI_FORGET && work.removed_id >= 0) {
		for (int i = 0; i < wifi_list.n; i++) {
			struct wifi_network *ap = &wifi_list.ap[i];
			if (ap->saved_id == work.removed_id) {
				ap->saved_id = -1;
				ap->connected = 0;
			}
		}
		qsort(wifi_list.ap, wifi_list.n, sizeof(wifi_list.ap[0]), network_order);
	} else if (job == WIFI_DISCONNECT && work.disconnected) {
		for (int i = 0; i < wifi_list.n; i++)
			wifi_list.ap[i].connected = 0;
		qsort(wifi_list.ap, wifi_list.n, sizeof(wifi_list.ap[0]), network_order);
	}
	/* (translated here, in the menu's thread: the worker only names the key) */
	if (work.notice)
		snprintf(wifi_message, sizeof(wifi_message), I(work.notice), work.list.n);
	else
		wifi_message[0] = 0;
	wifi_message_warn = work.notice && !strncmp(work.notice, "wifi.err.", 9);
	wifi_busy = WIFI_IDLE;
	return work.joined ? 2 : 1;
}
