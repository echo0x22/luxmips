/* SPDX-License-Identifier: GPL-2.0-only */
/* UPnP MediaRenderer: pupnp owns SSDP, SOAP, HTTP and GENA. The main thread
 * drives lxrx. A controller gets screen permission once per foreground session. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <strings.h>
#include <unistd.h>
#include <libavutil/md5.h>
#include <upnp.h>
#include <upnptools.h>
#include "lxmedia.h"
#include "lxrx.h"
#include "lxui.h"
#include "lxscreen.h"
#define LUXI18N_IMPLEMENTATION
#include "../luxi18n.h"
#ifndef LXRX_SIM
#include "../luxvol/luxvol.h"
#else
/* The diagnostic process has no access to the real mixer or its saved level. */
#define LUXVOL_MAX 30
static int sim_level = 16, sim_muted;
static void luxvol_load(int *l, int *m) { *l = sim_level; *m = sim_muted; }
static int luxvol_set(int l, int m) { sim_level = l; sim_muted = m; return 0; }
#endif

#define TYPE(s) "urn:schemas-upnp-org:service:" s ":1"
#define ID(s) "urn:upnp-org:serviceId:" s
#define RENDERER "urn:schemas-upnp-org:device:MediaRenderer:1"
#define ENTRY(s, id) "<service><serviceType>" TYPE(s) "</serviceType><serviceId>" ID(id) "</serviceId>" \
	"<SCPDURL>/" s ".xml</SCPDURL><controlURL>/control/" s "</controlURL><eventSubURL>/events/" s "</eventSubURL></service>"
#define SINK "http-get:*:video/mp4:*,http-get:*:video/mp2t:*," \
             "http-get:*:application/vnd.apple.mpegurl:*,http-get:*:multipart/x-mixed-replace:*"
static const char description[] =
	"<root xmlns=\"urn:schemas-upnp-org:device-1-0\"><specVersion><major>1</major><minor>0</minor></specVersion><device>"
	"<deviceType>" RENDERER "</deviceType><friendlyName>%s</friendlyName><manufacturer>LuxMIPS</manufacturer>"
	"<modelName>VF320</modelName><UDN>%s</UDN><serviceList>"
	ENTRY("AVTransport", "AVTransport") ENTRY("ConnectionManager", "ConnectionManager") ENTRY("RenderingControl", "RenderingControl")
	"</serviceList></device></root>";

/* ASK waits up to 30 s for OK on the projector; STARTING plays for an allowed controller.
 * Controllers see both as TRANSITIONING. */
enum transport { EMPTY, READY, ASK, STARTING, PLAYING };
static const char *const states[] = {"NO_MEDIA_PRESENT", "STOPPED", "TRANSITIONING", "TRANSITIONING", "PLAYING"};
/* Shared by pupnp's threads and the main thread, under lock. trusted is the controller allowed
 * with OK in this foreground session; generation counts changes for the GENA events. */
static struct {
	pthread_mutex_t lock;
	enum transport state;
	int failed;
	int64_t first_pts, pos_us, ask_until;
	unsigned int generation;
	char duration[40], uri[1536], metadata[4096], peer[INET6_ADDRSTRLEN], trusted[INET6_ADDRSTRLEN];
} player = {.lock = PTHREAD_MUTEX_INITIALIZER, .duration = "0:00:00"};
static char udn[48];
static UpnpDevice_Handle handle;
static int wake_fd = -1;
static volatile sig_atomic_t leaving, sig_accept, sig_deny;
static atomic_uint generation;
static int host_test, headless;
static const char *test_peer;

static void write_dlna_state(enum transport st, const char *peer, int failed)
{
	static const char *const names[] = {"ready", "ready", "ask", "starting", "playing"};
	FILE *f = fopen("/run/luxdlna.state.tmp", "w");
	if (!f) return;
	fprintf(f, "state=%s\npeer=%s\nfailed=%d\n", names[st], peer ? peer : "", failed ? 1 : 0);
	fclose(f);
	rename("/run/luxdlna.state.tmp", "/run/luxdlna.state");
}

static void wake(void);
static void on_usr1(int sig) { (void)sig; sig_accept = 1; wake(); }
static void on_usr2(int sig) { (void)sig; sig_deny = 1; wake(); }

static void wake(void)
{
	uint64_t one = 1;
	if (wake_fd >= 0) {
		int saved = errno;
		if (write(wake_fd, &one, sizeof(one)) < 0) { /* already awake on EAGAIN */ }
		errno = saved;
	}
}

static void quit(int sig)
{
	(void)sig;
	leaving = 1;
	wake();
}

static void changed(void)
{
	atomic_store(&generation, ++player.generation);
	wake();
}

static void key(void *arg, const struct lxrx_event *ev)
{
	(void)arg;
	if (ev->type != LXRX_EV_KEY)
		return;
	if (ev->key == KEY_BACK || ev->key == KEY_EXIT || ev->key == KEY_ESC || ev->key == KEY_STOP || ev->key == BTN_EAST) {
		quit(0);
	} else if (ev->key == KEY_OK || ev->key == KEY_ENTER || ev->key == KEY_SELECT || ev->key == BTN_SOUTH) {
		pthread_mutex_lock(&player.lock);
		if (player.state == ASK) {
			strcpy(player.trusted, player.peer);
			player.state = STARTING;
			changed();
		}
		pthread_mutex_unlock(&player.lock);
	}
}

/* Only direct child element arguments of this SOAP action are relevant. */
static const char *argtext(const UpnpActionRequest *a, const char *name)
{
	IXML_Node *n = ixmlNode_getFirstChild((IXML_Node *)UpnpActionRequest_get_ActionRequest(a));
	for (n = n ? ixmlNode_getFirstChild(n) : NULL; n; n = ixmlNode_getNextSibling(n)) {
		const char *local = ixmlNode_getLocalName(n);
		if (!local)
			local = ixmlNode_getNodeName(n);
		if (local && !strcmp(local, name)) {
			IXML_Node *v = ixmlNode_getFirstChild(n);
			return v && ixmlNode_getNodeValue(v) ? ixmlNode_getNodeValue(v) : "";
		}
	}
	return NULL;
}

static int eqarg(const UpnpActionRequest *a, const char *name, const char *val)
{
	const char *p = argtext(a, name);
	return p && !strcmp(p, val);
}

static int valid_uri(const char *uri)
{
	if (!uri || strncmp(uri, "http://", 7) || strlen(uri) >= sizeof(player.uri))
		return 0;
	const char *host = uri + 7;
	size_t len = strcspn(host, "/?#");
	if (!len || memchr(host, '@', len))
		return 0;
	return strcspn(uri, "\r\n\t \\") == strlen(uri);
}

static const char *transport_actions(void)
{
	return player.state == EMPTY ? "" : player.state == READY ? "Play" : "Stop";
}

/* LastChange is XML inside a GENA text node. The DOM serializer escapes the
 * attribute values and the outer property separately, including DIDL-Lite. */
static IXML_Document *transport_properties(void)
{
	IXML_Document *event = ixmlParseBuffer("<Event xmlns=\"urn:schemas-upnp-org:metadata-1-0/AVT/\"><InstanceID val=\"0\"/></Event>");
	if (!event) return NULL;
	IXML_Node *root = ixmlNode_getFirstChild((IXML_Node *)event);
	IXML_Node *instance = ixmlNode_getFirstChild(root);
	pthread_mutex_lock(&player.lock);
	const struct { const char *name, *value; } fields[] = {
		{"TransportState", states[player.state]}, {"TransportStatus", player.failed ? "ERROR_OCCURRED" : "OK"},
		{"CurrentTransportActions", transport_actions()},
		{"NumberOfTracks", player.uri[0] ? "1" : "0"}, {"CurrentTrack", player.uri[0] ? "1" : "0"},
		{"AVTransportURI", player.uri}, {"AVTransportURIMetaData", player.metadata},
		{"CurrentTrackURI", player.uri}, {"CurrentTrackMetaData", player.metadata},
		{"CurrentTrackDuration", player.duration}, {"CurrentMediaDuration", player.duration},
	};
	int ok = 1;
	for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
		IXML_Element *el = ixmlDocument_createElement(event, fields[i].name);
		if (!el || ixmlNode_appendChild(instance, (IXML_Node *)el) != IXML_SUCCESS) {
			if (el) ixmlElement_free(el);
			ok = 0;
			break;
		}
		if (ixmlElement_setAttribute(el, "val", fields[i].value) != IXML_SUCCESS) {
			ok = 0;
			break;
		}
	}
	pthread_mutex_unlock(&player.lock);
	DOMString change = ok ? ixmlNodetoString(root) : NULL;
	IXML_Document *properties = NULL;
	if (change) {
		if (UpnpAddToPropertySet(&properties, "LastChange", change) != UPNP_E_SUCCESS) {
			ixmlDocument_free(properties);
			properties = NULL;
		}
		ixmlFreeDOMString(change);
	}
	ixmlDocument_free(event);
	return properties;
}

static int volume_fd = -1;
static int notified_level = -1, notified_mute = -1;

static void volume_xml(char *buf, size_t size, int level, int muted)
{
	snprintf(buf, size, "&lt;Event xmlns=\"urn:schemas-upnp-org:metadata-1-0/RCS/\"&gt;&lt;InstanceID val=\"0\"&gt;"
	         "&lt;Volume channel=\"Master\" val=\"%d\"/&gt;&lt;Mute channel=\"Master\" val=\"%d\"/&gt;"
	         "&lt;/InstanceID&gt;&lt;/Event&gt;", level, muted);
}

/* Only the presenter thread sends changes. A remote write wakes it, and
 * inotify picks up atomic replacements by luxvol or the phone remote. */
static void notify_volume(void)
{
	char buf[400], events[4096];
	int level, muted;
	const char *name = "LastChange", *value = buf;
	if (volume_fd >= 0)
		while (read(volume_fd, events, sizeof(events)) > 0) { }
	pthread_mutex_lock(&player.lock);
	luxvol_load(&level, &muted);
	pthread_mutex_unlock(&player.lock);
	if (level == notified_level && muted == notified_mute) return;
	notified_level = level;
	notified_mute = muted;
	volume_xml(buf, sizeof(buf), level, muted);
	UpnpNotify(handle, udn, ID("RenderingControl"), &name, &value, 1);
}

static void event_state(void)
{
	IXML_Document *properties = transport_properties();
	if (properties) {
		UpnpNotifyExt(handle, udn, ID("AVTransport"), properties);
		ixmlDocument_free(properties);
	}
}

static void subscription(const UpnpSubscriptionRequest *s)
{
	const char *sid = UpnpSubscriptionRequest_get_ServiceId_cstr(s);
	const char *sub = UpnpSubscriptionRequest_get_SID_cstr(s);
	const char *names[] = {"SourceProtocolInfo", "SinkProtocolInfo", "CurrentConnectionIDs"};
	const char *values[] = {"", SINK, "0"};
	if (!strcmp(sid, ID("ConnectionManager"))) {
		UpnpAcceptSubscription(handle, udn, sid, names, values, 3, sub);
	} else if (!strcmp(sid, ID("AVTransport"))) {
		IXML_Document *properties = transport_properties();
		if (properties) {
			UpnpAcceptSubscriptionExt(handle, udn, sid, properties, sub);
			ixmlDocument_free(properties);
		}
	} else {
		char volume[400];
		int level, muted;
		pthread_mutex_lock(&player.lock);
		luxvol_load(&level, &muted);
		volume_xml(volume, sizeof(volume), level, muted);
		pthread_mutex_unlock(&player.lock);
		names[0] = "LastChange";
		values[0] = volume;
		UpnpAcceptSubscription(handle, udn, sid, names, values, 1, sub);
	}
}

struct response {
	IXML_Document *doc;
	const char *service, *name;
};

static void result(struct response *r, const char *name, const char *val)
{
	UpnpAddToActionResponse(&r->doc, r->name, r->service, name, val);
}

static int transport_action(struct response *r, const UpnpActionRequest *a, const char *peer)
{
	const char *name = r->name;
	if (!eqarg(a, "InstanceID", "0"))
		return 718;
	if (!strcmp(name, "SetAVTransportURI")) {
		const char *uri = argtext(a, "CurrentURI"), *meta = argtext(a, "CurrentURIMetaData");
		if (!uri || (*uri && !valid_uri(uri)) || (meta && strlen(meta) >= sizeof(player.metadata)))
			return 714;
		if (player.state >= ASK && strcmp(peer, player.peer))
			return 701;
		strcpy(player.uri, uri);
		strcpy(player.duration, "0:00:00");
		snprintf(player.metadata, sizeof(player.metadata), "%s", *uri && meta ? meta : "");
		strcpy(player.peer, peer);
		player.failed = 0;
		player.pos_us = 0;
		player.state = *uri ? READY : EMPTY;
		changed();
	} else if (!strcmp(name, "Play")) {
		if (!eqarg(a, "Speed", "1")) return 717;
		if (player.state == EMPTY || strcmp(player.peer, peer)) return 701;
		if (player.state == READY) {
			player.state = !strcmp(peer, player.trusted) ? STARTING : ASK;
			player.ask_until = lxrx_now_us() + 30000000;
			player.failed = 0;
			player.first_pts = -1;
			player.pos_us = 0;
			changed();
		}
	} else if (!strcmp(name, "Stop")) {
		if (player.state != EMPTY && strcmp(player.peer, peer)) return 701;
		if (player.state >= ASK) {
			player.state = READY;
			changed();
		}
	} else if (!strcmp(name, "GetTransportInfo")) {
		result(r, "CurrentTransportState", states[player.state]);
		result(r, "CurrentTransportStatus", player.failed ? "ERROR_OCCURRED" : "OK");
		result(r, "CurrentSpeed", "1");
	} else if (!strcmp(name, "GetPositionInfo")) {
		char timebuf[40];
		int64_t t = player.pos_us / 1000000;
		snprintf(timebuf, sizeof(timebuf), "%lld:%02d:%02d", (long long)(t / 3600), (int)(t / 60 % 60), (int)(t % 60));
		result(r, "Track", player.uri[0] ? "1" : "0");
		result(r, "TrackDuration", player.duration);
		result(r, "TrackMetaData", player.metadata); result(r, "TrackURI", player.uri);
		result(r, "RelTime", timebuf); result(r, "AbsTime", timebuf);
		result(r, "RelCount", "2147483647"); result(r, "AbsCount", "2147483647");
	} else if (!strcmp(name, "GetMediaInfo")) {
		result(r, "NrTracks", player.uri[0] ? "1" : "0");
		result(r, "MediaDuration", player.duration);
		result(r, "CurrentURI", player.uri); result(r, "CurrentURIMetaData", player.metadata);
		result(r, "NextURI", ""); result(r, "NextURIMetaData", "");
		result(r, "PlayMedium", player.uri[0] ? "NETWORK" : "NONE");
		result(r, "RecordMedium", "NOT_IMPLEMENTED"); result(r, "WriteStatus", "NOT_IMPLEMENTED");
	} else if (!strcmp(name, "GetDeviceCapabilities")) {
		result(r, "PlayMedia", "NETWORK"); result(r, "RecMedia", "NOT_IMPLEMENTED");
		result(r, "RecQualityModes", "NOT_IMPLEMENTED");
	} else if (!strcmp(name, "GetTransportSettings")) {
		result(r, "PlayMode", "NORMAL"); result(r, "RecQualityMode", "NOT_IMPLEMENTED");
	} else if (!strcmp(name, "GetCurrentTransportActions")) {
		result(r, "Actions", transport_actions());
	} else {
		return 401;
	}
	return 0;
}

static int connection_action(struct response *r, const UpnpActionRequest *a)
{
	if (!strcmp(r->name, "GetProtocolInfo")) {
		result(r, "Source", ""); result(r, "Sink", SINK);
	} else if (!strcmp(r->name, "GetCurrentConnectionIDs")) {
		result(r, "ConnectionIDs", "0");
	} else if (!strcmp(r->name, "GetCurrentConnectionInfo")) {
		if (!eqarg(a, "ConnectionID", "0")) return 706;
		result(r, "RcsID", "0"); result(r, "AVTransportID", "0");
		result(r, "ProtocolInfo", ""); result(r, "PeerConnectionManager", "");
		result(r, "PeerConnectionID", "-1"); result(r, "Direction", "Input"); result(r, "Status", "OK");
	} else {
		return 401;
	}
	return 0;
}

static int rendering_action(struct response *r, const UpnpActionRequest *a, const char *peer)
{
	if (!eqarg(a, "InstanceID", "0")) return 702;
	if (!strcmp(r->name, "ListPresets")) {
		result(r, "CurrentPresetNameList", "FactoryDefaults");
		return 0;
	}
	if (!strcmp(r->name, "SelectPreset"))
		return eqarg(a, "PresetName", "FactoryDefaults") ? 0 : 701;
	if (!eqarg(a, "Channel", "Master")) return 402;
	int level, muted;
	luxvol_load(&level, &muted);
	if (!strcmp(r->name, "GetMute")) {
		result(r, "CurrentMute", muted ? "1" : "0");
	} else if (!strcmp(r->name, "GetVolume")) {
		char value[16];
		snprintf(value, sizeof(value), "%d", level);
		result(r, "CurrentVolume", value);
	} else {
		if (!peer[0] || strcmp(player.trusted, peer)) return 606;
		const int old_level = level, old_muted = muted;
		if (!strcmp(r->name, "SetVolume")) {
			const char *v = argtext(a, "DesiredVolume");
			if (!v || !*v || strspn(v, "0123456789") != strlen(v)) return 402;
			long n = strtol(v, NULL, 10);
			if (n > LUXVOL_MAX) return 601;
			level = (int)n;
		} else if (!strcmp(r->name, "SetMute")) {
			const char *v = argtext(a, "DesiredMute");
			if (!v) return 402;
			if (!strcmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "yes")) muted = 1;
			else if (!strcmp(v, "0") || !strcasecmp(v, "false") || !strcasecmp(v, "no")) muted = 0;
			else return 402;
		} else return 401;
		if (level == old_level && muted == old_muted) return 0;
		int rc = luxvol_set(level, muted);
		wake();
		if (rc) return 501;
	}
	return 0;
}

static int upnp_event(Upnp_EventType type, const void *event, void *cookie)
{
	(void)cookie;
	if (type == UPNP_EVENT_SUBSCRIPTION_REQUEST) {
		subscription(event);
	} else if (type == UPNP_CONTROL_ACTION_REQUEST) {
		UpnpActionRequest *a = (UpnpActionRequest *)event;
		const char *sid = UpnpActionRequest_get_ServiceID_cstr(a);
		struct response r = {.name = UpnpActionRequest_get_ActionName_cstr(a)};
		int err = 401;
		pthread_mutex_lock(&player.lock);
		const struct sockaddr_storage *ss = UpnpActionRequest_get_CtrlPtIPAddr(a);
		char peer[INET6_ADDRSTRLEN] = "";
		if (ss && ss->ss_family == AF_INET)
			inet_ntop(AF_INET, &((const struct sockaddr_in *)ss)->sin_addr, peer, sizeof(peer));
		else if (ss && ss->ss_family == AF_INET6)
			inet_ntop(AF_INET6, &((const struct sockaddr_in6 *)ss)->sin6_addr, peer, sizeof(peer));
		if (!strcmp(sid, ID("AVTransport"))) {
			r.service = TYPE("AVTransport");
			if (!peer[0] || (host_test && strcmp(peer, test_peer ? test_peer : UpnpGetServerIpAddress())))
				err = 606;
			else
				err = transport_action(&r, a, peer);
		} else if (!strcmp(sid, ID("ConnectionManager"))) {
			r.service = TYPE("ConnectionManager");
			err = connection_action(&r, a);
		} else if (!strcmp(sid, ID("RenderingControl"))) {
			r.service = TYPE("RenderingControl");
			err = rendering_action(&r, a, peer);
		}
		pthread_mutex_unlock(&player.lock);
		if (!err && !r.doc)
			r.doc = UpnpMakeActionResponse(r.name, r.service, 0, NULL);
		if (err || !r.doc) {
			UpnpActionRequest_set_ErrCode(a, err ? err : 501);
			UpnpActionRequest_strcpy_ErrStr(a, err == 714 ? "Illegal MIME-type or URI" :
				err == 717 ? "Play speed not supported" : err == 701 ? "Transition not available" :
				err == 401 ? "Invalid Action" : err == 606 ? "Action not authorized" :
				err == 601 ? "Argument value out of range" : "Invalid arguments or instance");
			ixmlDocument_free(r.doc);
		} else {
			UpnpActionRequest_set_ErrCode(a, UPNP_E_SUCCESS);
			UpnpActionRequest_set_ActionResult(a, r.doc);
		}
	}
	return 0;
}

struct session { struct lxrx *rx; unsigned int gen; };

static int stopped(void *arg)
{
	struct session *s = arg;
	return leaving || atomic_load(&generation) != s->gen;
}

static void media_duration(void *arg, int64_t us)
{
	struct session *s = arg;
	char time[sizeof(player.duration)];
	int64_t seconds = us / 1000000;
	int ms = (int)(us / 1000 % 1000);
	int n = snprintf(time, sizeof(time), "%lld:%02d:%02d", (long long)(seconds / 3600),
	                 (int)(seconds / 60 % 60), (int)(seconds % 60));
	if (ms)
		snprintf(time + n, sizeof(time) - n, ".%03d", ms);

	pthread_mutex_lock(&player.lock);
	int updated = s->gen == player.generation && strcmp(player.duration, time);
	if (updated)
		strcpy(player.duration, time);
	pthread_mutex_unlock(&player.lock);
	if (updated)
		event_state();
}

static void report(void *arg)
{
	struct session *s = arg;
	struct lxrx_stats st;
	lxrx_stats(s->rx, &st);
	notify_volume();
	if (!host_test && st.v_shown) {
		char text[128];
		if (st.a_in)
			snprintf(text, sizeof(text), "Volume %d/%d%s  |  audio packets %u%s", notified_level, LUXVOL_MAX,
			         notified_mute ? " (muted)" : "", st.a_in, st.audio_scpu ? "  |  second CPU" : "");
		else
			snprintf(text, sizeof(text), "No audio track received");
		lxrx_hud(s->rx, text);
	}
	if (!st.v_shown) return;
	pthread_mutex_lock(&player.lock);
	int first = s->gen == player.generation && player.state == STARTING;
	if (s->gen == player.generation) {
		player.state = PLAYING;
		if (player.first_pts < 0) player.first_pts = st.last_shown_pts;
		player.pos_us = st.last_shown_pts - player.first_pts;
	}
	pthread_mutex_unlock(&player.lock);
	if (first) {
		fprintf(stderr, "luxdlna: playing %dx%d, shown=%u errors=%u\n", st.width, st.height, st.v_shown, st.v_errors);
		event_state();
	}
}

/* LuxMenu's foreground record: is an application in front, and is it this one? */
static void menu_front(int *app, int *ours)
{
	FILE *f = fopen("/run/luxmenu.front", "r");
	char line[192];
	*app = *ours = 0;
	if (!f) return;
	while (fgets(line, sizeof(line), f)) {
		if (!strcmp(line, "state=app\n")) *app = 1;
		if (!strcmp(line, "id=dlna\n")) *ours = 1;
	}
	fclose(f);
}

static int other_foreground_app(void)
{
	int app, ours;
	menu_front(&app, &ours);
	return app && !ours;
}

/* Headless (Cast screen): the menu hands the screen to this app after STARTING. Allow it 2 s. */
static void wait_for_screen(void)
{
	for (int w = 0; w < 40 && !leaving; w++) {
		int app, ours;
		menu_front(&app, &ours);
		if (app && ours) break;
		usleep(50000);
	}
}

static struct lxrx *open_receiver(void)
{
	struct lxrx_opts opts;
	lxrx_opts_default(&opts);
	opts.label = LX("dlna.label");
	opts.event = key;
	opts.no_screen = host_test;
	if (!host_test && other_foreground_app()) {
		snprintf(lxrx_error, sizeof(lxrx_error), "another LuxMenu application owns the screen");
		return NULL;
	}
	struct lxrx *rx = lxrx_open(&opts);
	if (rx && !host_test && lxs_take()) {
		fprintf(stderr, "luxdlna: %s\n", lxs_err);
		lxrx_close(rx);
		return NULL;
	}
	return rx;
}

static void loop(struct lxrx *rx)
{
	unsigned displayed = ~0u;
	while (!leaving) {
		char uri[sizeof(player.uri)], peer[sizeof(player.peer)];
		int timeout = -1, draw;
		notify_volume();
		pthread_mutex_lock(&player.lock);
		if (player.state == ASK) {
			int64_t left = player.ask_until - lxrx_now_us();
			if (left <= 0) {
				player.state = READY;
				changed();
			} else timeout = (int)(left / 1000) + 1;
		}
		enum transport state = player.state;
		struct session s = {rx, player.generation};
		strcpy(uri, player.uri); strcpy(peer, player.peer);
		draw = displayed != s.gen;
		displayed = s.gen;
		int failed = player.failed;
		pthread_mutex_unlock(&player.lock);
		if (sig_accept) {
			sig_accept = 0;
			const struct lxrx_event accept = {.type = LXRX_EV_KEY, .key = KEY_OK};
			key(NULL, &accept);
			continue;
		}
		if (sig_deny) {
			sig_deny = 0;
			pthread_mutex_lock(&player.lock);
			if (player.state == ASK) {
				player.state = READY;
				changed();
			}
			pthread_mutex_unlock(&player.lock);
			continue;
		}
		if (draw) {
			event_state();
			if (headless)
				write_dlna_state(state, peer, failed);
			if (!host_test && !headless && state != STARTING) {
				char choose[160];

				snprintf(choose, sizeof(choose), LX("dlna.ready.line1"), "LuxMIPS video");
				struct lxui_prompt p = {.caps = LX("dlna.caps"), .title = state == ASK ? LX("dlna.ask.title") : "LuxMIPS video",
					.who = state == ASK ? peer : failed ? LX("dlna.failed") : LX("dlna.ready"),
					.line1 = state == ASK ? LX("dlna.ask.line1") : choose,
					.line2 = LX("dlna.line2")};
				lxui_prompt(&p);
			}
		}
		if (state == STARTING) {
			if (headless) {
				write_dlna_state(STARTING, peer, 0);
				wait_for_screen();
				rx = open_receiver();
				if (!rx) {
					pthread_mutex_lock(&player.lock);
					player.state = READY; player.failed = 1; changed();
					pthread_mutex_unlock(&player.lock);
					continue;
				}
			}
			char error[160];
			int rc = lxmedia_pull(rx, uri, 1, stopped, report, media_duration, &s, error, sizeof(error));
			struct lxrx_stats st;
			lxrx_stats(rx, &st);
			fprintf(stderr, "luxdlna: ended shown=%u errors=%u audio_packets=%u late=%u xruns=%u scpu=%d %s\n",
			        st.v_shown, st.v_errors, st.a_in, st.a_late, st.a_underruns, st.audio_scpu, error);
			pthread_mutex_lock(&player.lock);
			if (s.gen == player.generation) {
				player.state = READY;
				player.failed = rc < 0 || !st.v_shown;
				changed();
			}
			pthread_mutex_unlock(&player.lock);
			lxrx_close(rx);
			rx = NULL;
			if (headless) {
				write_dlna_state(READY, "", rc < 0 || !st.v_shown);
				continue;
			}
			if (!leaving && !(rx = open_receiver())) break;
			continue;
		}
		struct pollfd p[] = {{wake_fd, POLLIN, 0}, {volume_fd, POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
		const int manual = host_test && state == ASK;
		int ready = poll(p, manual ? 3 : 2, timeout);
		if (ready < 0 && errno != EINTR) break;
		if (ready > 0 && manual && (p[2].revents & (POLLIN | POLLHUP))) {
			char answer[32];
			ssize_t count = read(STDIN_FILENO, answer, sizeof(answer));
			if (count == 3 && !memcmp(answer, "OK\n", 3)) {
				const struct lxrx_event accept = {.type = LXRX_EV_KEY, .key = KEY_OK};
				key(NULL, &accept);
			} else {
				pthread_mutex_lock(&player.lock);
				if (player.generation == s.gen) {
					player.state = READY;
					changed();
				}
				pthread_mutex_unlock(&player.lock);
			}
		}
		if (ready > 0 && (p[0].revents & POLLIN)) {
			uint64_t count;
			if (read(wake_fd, &count, sizeof(count)) < 0 && errno != EAGAIN) break;
		}
	}
	lxrx_close(rx);
}

static int make_udn(const char *iface)
{
	char path[100], identity[64], mac[20];
	uint8_t h[16];
	if (!if_nametoindex(iface)) return -1;
	snprintf(path, sizeof(path), "/sys/class/net/%s/address", iface);
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	int ok = fgets(mac, sizeof(mac), f) != NULL;
	fclose(f);
	if (!ok) return -1;
	mac[strcspn(mac, "\r\n")] = 0;
	int n = snprintf(identity, sizeof(identity), "luxmips/upnp/%s/%s", host_test ? "network-test" : "media-renderer", mac);
	av_md5_sum(h, (const uint8_t *)identity, n);
	h[6] = (h[6] & 15) | 0x30; h[8] = (h[8] & 63) | 0x80;
	snprintf(udn, sizeof(udn), "uuid:%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
	         h[0],h[1],h[2],h[3],h[4],h[5],h[6],h[7],h[8],h[9],h[10],h[11],h[12],h[13],h[14],h[15]);
	return 0;
}

int main(int argc, char **argv)
{
	const char *iface = "wlan0";
	const char *assets = "/usr/share/luxmips/dlna";
	int pos = 0;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--headless")) { headless = 1; continue; }
		if (pos == 0) iface = argv[i];
		else if (pos == 1) assets = argv[i];
		pos++;
	}
	if (getenv("LUXDLNA_HEADLESS") && atoi(getenv("LUXDLNA_HEADLESS")))
		headless = 1;
	lx_i18n_open("luxdlna");	/* the screen texts, in the system language (a restart applies a new one) */
#ifdef LXRX_SIM
	host_test = 1;
	test_peer = getenv("LUXDLNA_TEST_PEER");
	struct in_addr peer_addr;
	if (test_peer && inet_pton(AF_INET, test_peer, &peer_addr) != 1) {
		fprintf(stderr, "LUXDLNA_TEST_PEER must be an IPv4 address\n");
		return 2;
	}
#endif
	if (pos > 2 || make_udn(iface)) {
		fprintf(stderr, "usage: luxdlna [--headless] [network-interface [service-description-directory]]\n");
		return 2;
	}
	char data[3072];
	snprintf(data, sizeof(data), description, host_test ? "LuxMIPS DLNA network test" : "LuxMIPS video", udn);
	char path[1024];
	const char *files[] = {"AVTransport", "ConnectionManager", "RenderingControl"};
	for (unsigned i = 0; i < 3; ++i) {
		if (snprintf(path, sizeof(path), "%s/%s.xml", assets, files[i]) >= (int)sizeof(path) || access(path, R_OK)) {
			fprintf(stderr, "luxdlna: missing service description %s\n", files[i]);
			return 1;
		}
	}
#ifndef LXRX_SIM
	volume_fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
	if (volume_fd >= 0 && inotify_add_watch(volume_fd, "/var/lib/luxmips", IN_MOVED_TO | IN_CLOSE_WRITE) < 0) {
		close(volume_fd);
		volume_fd = -1;
	}
#endif
	wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (wake_fd < 0) return 1;
	signal(SIGTERM, quit); signal(SIGINT, quit); signal(SIGPIPE, SIG_IGN);
	signal(SIGUSR1, on_usr1); signal(SIGUSR2, on_usr2);
	if (!headless) lxs_fatal_handlers();
	struct lxrx *rx = headless ? NULL : open_receiver();
	if (!headless && !rx) { fprintf(stderr, "luxdlna: %s\n", lxrx_error); return 1; }
	if (headless) write_dlna_state(READY, "", 0);
	int rc = UpnpInit2(iface, 0);
	if (rc) { lxrx_close(rx); fprintf(stderr, "luxdlna: %s\n", UpnpGetErrorMessage(rc)); return 1; }
	UpnpSetMaxContentLength(32 * 1024);
	rc = UpnpSetWebServerRootDir(assets);
	if (!rc) rc = UpnpRegisterRootDevice2(UPNPREG_BUF_DESC, data, strlen(data), 1, upnp_event, NULL, &handle);
	if (!rc) {
		rc = UpnpSendAdvertisement(handle, 1800);
		if (!rc) {
			fprintf(stderr, "luxdlna: %s http://%s:%u/\n", udn, UpnpGetServerIpAddress(), UpnpGetServerPort());
			loop(rx);
			rx = NULL;
		}
		UpnpUnRegisterRootDevice(handle);
	}
	if (rc) fprintf(stderr, "luxdlna: %s\n", UpnpGetErrorMessage(rc));
	if (rx) lxrx_close(rx);
	if (headless) unlink("/run/luxdlna.state");
	UpnpFinish();
	if (volume_fd >= 0) close(volume_fd);
	close(wake_fd);
	return !!rc;
}
