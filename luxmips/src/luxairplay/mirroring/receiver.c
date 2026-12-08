/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unified CAST owns the waiting UI. Upstream UxPlay owns the network protocol. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <openssl/sha.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "raop.h"

static volatile sig_atomic_t stop, screen_released, stop_signal;
enum local_end { LOCAL_NONE, RENDERER_PIPE, SCREEN_TIMEOUT, RENDERER_FEEDBACK };
static _Atomic enum local_end local_end;
static void local_stop(enum local_end why)
{
    enum local_end expected = LOCAL_NONE;
    atomic_compare_exchange_strong(&local_end, &expected, why);
    stop = 1;
}
static int media = -1, feedback = -1;
static pid_t renderer;
static pthread_mutex_t state_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t media_mu = PTHREAD_MUTEX_INITIALIZER;
enum phase {WAITING, ASKING, STARTING, PLAYING, DRAINING};
static enum phase phase = WAITING;
static char state_path[PATH_MAX], temp_path[PATH_MAX], clients_path[PATH_MAX];
static char pin[5], session_pin[5], peer[96];
static char diag_path[PATH_MAX], diag_tmp[PATH_MAX], clients_tmp[PATH_MAX];
static const void *pin_owner;
static unsigned counters[PIN_EVENTS];
static const char *last_event = "start";
static unsigned audio_accepted, audio_rejected;
static const char *const event_name[PIN_EVENTS] = {
    [PIN_START]="pin_start", [PIN_CHALLENGE]="pin_challenge", [PIN_PROOF_OK]="pin_proof_ok",
    [PIN_ENROLLED]="pin_setup_ok", [PIN_REJECTED]="pin_failed", [PIN_VERIFY_KNOWN]="trust_hit",
    [PIN_VERIFY_UNKNOWN]="trust_miss", [PIN_VERIFY_FAILED]="verify_failed", [PIN_VERIFIED]="verify_ok",
    [PIN_SETUP_REQUEST]="setup_request", [PIN_SETUP_DENIED]="setup_denied", [PIN_SETUP_REPLY]="setup_reply",
    [PIN_TIMING_SETUP]="timing_setup", [PIN_MIRROR_LISTENING]="mirror_listening", [PIN_RECORD]="record",
    [PIN_CLOSED]="closed", [PIN_BUSY]="busy", [PIN_OTHER_TRANSPORT]="other_pair_transport"
};
/* A close or teardown only supplies a cause to a callback on the same thread.
 * A FIN at the next mirror header resumes accept() and is just an observation. */
static _Thread_local enum media_event origin;
static const char *const media_names[MEDIA_EVENT_COUNT] = {
    [MEDIA_NONE]="none", [CTRL_FIN]="control_peer_fin", [CTRL_RESET]="control_peer_reset",
    [CTRL_TIMEOUT]="control_idle_timeout", [CTRL_PARSE]="control_parse",
    [CTRL_IO]="control_io", [CTRL_REQUESTED]="control_requested",
    [CTRL_RESPONSE_CLOSE]="control_response_close", [CTRL_SERVER_STOP]="control_server_stop",
    [TEARDOWN_FULL]="teardown_full", [TEARDOWN_110]="teardown_110",
    [TEARDOWN_96]="teardown_96", [TEARDOWN_BOTH]="teardown_96_110",
    [MIRROR_HEADER_FIN]="mirror_header_fin", [MIRROR_PAYLOAD_FIN]="mirror_payload_fin",
    [MIRROR_TCP_RESET]="mirror_tcp_reset", [MIRROR_IO]="mirror_io",
    [MIRROR_UNSUPPORTED]="mirror_unsupported_codec"
};
static enum media_event last_owner_close, last_other_close, last_teardown, last_mirror_io;
static unsigned media_session, ended_session;
static const char *end_callback = "none", *end_cause = "none";
static char end_path[PATH_MAX], end_tmp[PATH_MAX];
static const char name[] = "LuxMIPS Screen Mirroring";
static void on_stop(int sig) { stop_signal = sig; stop = 1; }
static void release_screen(int sig) { screen_released = 1; }

static const char *option(const char *key, const char *fallback)
{
    const char *value = getenv(key);
    return value && *value ? value : fallback;
}
static int path(char *dst, const char *dir, const char *file)
{
    return snprintf(dst, PATH_MAX, "%s/%s", dir, file) < PATH_MAX;
}
/* All callers own state_mu, except before creating threads. Never log this file. */
static void publish(enum phase next)
{
    static const char *const names[] = {"waiting","asking","starting","playing"};
    phase = next;
    if (next == DRAINING) return;  /* renderer still owns the VT */
    if (next == WAITING) memcpy(pin, session_pin, sizeof(pin));
    else if (next != ASKING) pin[0] = 0;
    if (next == WAITING) peer[0] = 0;
    int fd = open(temp_path, O_WRONLY|O_CLOEXEC|O_NOFOLLOW|O_CREAT|O_TRUNC, 0600);
    if (fd < 0) { stop = 1; return; }
    int ok = dprintf(fd, "state=%s\npin=%s\npeer=%s\n", names[next], pin, peer) >= 0;
    if (close(fd) || !ok || rename(temp_path, state_path)) stop = 1;
}
/* Fixed event names and counters only. Deliberately independent of UI state and credentials. */
static void diagnostics(int running)
{
    int fd = open(diag_tmp, O_WRONLY|O_CLOEXEC|O_NOFOLLOW|O_CREAT|O_TRUNC, 0600);
    if (fd < 0) return;
    FILE *fp = fdopen(fd, "w");
    if (!fp) { close(fd); return; }
    fprintf(fp, "running=%d\nlast=%s\n", running, last_event);
    fprintf(fp, "media_session=%u\nended_session=%u\nend_callback=%s\nend_cause=%s\n",
            media_session, ended_session, end_callback, end_cause);
    fprintf(fp, "owner_close=%s\nother_close=%s\nteardown=%s\nmirror_io=%s\n",
            media_names[last_owner_close], media_names[last_other_close],
            media_names[last_teardown], media_names[last_mirror_io]);
    for (int i=0; i<PIN_EVENTS; i++) fprintf(fp, "%s=%u\n", event_name[i], counters[i]);
    fprintf(fp, "aac_eld_44100_stereo=%u\naudio_format_rejected=%u\n", audio_accepted, audio_rejected);
    if (!fclose(fp)) rename(diag_tmp, diag_path);
}
static void observe_media(void *ctx, enum media_event event, bool owner)
{
    origin = MEDIA_NONE;
    if (event <= MEDIA_NONE || event >= MEDIA_EVENT_COUNT) return;
    pthread_mutex_lock(&state_mu);
    if (event <= CTRL_SERVER_STOP) {
        if (owner) { last_owner_close = event; origin = event; }
        else last_other_close = event;
    } else if (event <= TEARDOWN_BOTH) {
        last_teardown = origin = event;
    } else {
        last_mirror_io = event;
        if (event != MIRROR_HEADER_FIN) origin = event;
    }
    diagnostics(1);
    pthread_mutex_unlock(&state_mu);
}

/* Called with state_mu held. Keep the first terminating action per projected
 * session, including after a child respawn resets the live counters. */
static void record_end(const char *callback)
{
    if ((phase != STARTING && phase != PLAYING) || ended_session == media_session) return;
    ended_session = media_session;
    end_callback = callback;
    end_cause = origin == MEDIA_NONE ? callback : media_names[origin];
    switch (atomic_load(&local_end)) {
    case RENDERER_PIPE: end_cause = "renderer_pipe_closed"; break;
    case SCREEN_TIMEOUT: end_cause = "screen_release_timeout"; break;
    case RENDERER_FEEDBACK: end_cause = "renderer_feedback_closed"; break;
    case LOCAL_NONE:
        if (stop_signal) end_cause = "receiver_signal";
        break;
    }
    int fd = open(end_tmp, O_WRONLY|O_CLOEXEC|O_NOFOLLOW|O_CREAT|O_TRUNC, 0600);
    if (fd >= 0) {
        int ok = dprintf(fd, "ended_session=%u\nend_callback=%s\nend_cause=%s\n"
                         "owner_close=%s\nteardown=%s\nmirror_io=%s\n",
                         ended_session, callback, end_cause, media_names[last_owner_close],
                         media_names[last_teardown], media_names[last_mirror_io]) >= 0;
        if (close(fd) || !ok || rename(end_tmp, end_path)) unlink(end_tmp);
    }
    diagnostics(1);
}
static void pairing_event(void *ctx, const void *connection, enum pin_event event)
{
    pthread_mutex_lock(&state_mu);
    last_event = event_name[event];
    counters[event]++;
    if (event == PIN_START) pin_owner = NULL;
    if (event == PIN_CHALLENGE) pin_owner = connection;
    if (pin_owner == connection && (event == PIN_ENROLLED || event == PIN_REJECTED || event == PIN_CLOSED)) {
        pin_owner = NULL;
        if (phase == ASKING) publish(WAITING);
    }
    diagnostics(1);
    pthread_mutex_unlock(&state_mu);
}
static void show_pin(void *ctx, char *digits)
{
    pthread_mutex_lock(&state_mu);
    if (phase <= ASKING && strlen(digits) == 4 && strspn(digits, "0123456789") == 4) {
        memcpy(pin, digits, 5);
        publish(ASKING);
    }
    pthread_mutex_unlock(&state_mu);
}
static void client_request(void *ctx, char *device, char *model, char *client, bool *admit)
{
    pthread_mutex_lock(&state_mu);
    snprintf(peer, sizeof(peer), "%s", client && *client ? client : (model ? model : ""));
    for (unsigned char *p=(unsigned char *)peer; *p; ++p)
        if (*p < 32 || *p == 127) *p = ' ';
    if (phase == ASKING) publish(ASKING);
    pthread_mutex_unlock(&state_mu);
}
/* UxPlay invokes register_client only for a completed pairing. Persist the public identifier. */
static bool known(void *ctx, const char *pk)
{
    char line[96];
    FILE *fp = fopen(clients_path, "r");
    if (!fp) return false;
    bool found = false;
    while (fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strcmp(pk, line)) { found = true; break; }
    }
    fclose(fp);
    return found;
}
/* The UxPlay HTTP control thread enrolls only the authenticated public key.
 * Replace the register atomically so returning clients can read it during enrollment. */
static bool enroll(void *ctx, const char *pk)
{
    if (!pk || !*pk || strlen(pk) > 64 || strpbrk(pk, "\r\n")) return false;
    if (known(ctx, pk)) return true;
    FILE *old = fopen(clients_path, "r");
    if (!old && errno != ENOENT) return false;
    int fd = open(clients_tmp, O_WRONLY|O_CLOEXEC|O_NOFOLLOW|O_CREAT|O_TRUNC, 0600);
    FILE *out = fd < 0 ? NULL : fdopen(fd, "w");
    if (!out) {
        if (fd >= 0) close(fd);
        if (old) fclose(old);
        return false;
    }
    char buf[4096];
    size_t n;
    bool ok = true;
    while (old && (n = fread(buf, 1, sizeof(buf), old))) {
        if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
    }
    if (old) { if (ferror(old)) ok = false; fclose(old); }
    if (ok) ok = fprintf(out, "%s\n", pk) > 0 && !fflush(out) && !fsync(fd);
    if (fclose(out) || !ok || rename(clients_tmp, clients_path)) {
        unlink(clients_tmp);
        return false;
    }
    return true;
}
static void quiet_log(void *ctx, int level, const char *message) {}
/* The projector's system level applies after this per-stream attenuation. */
static double client_db;
static unsigned gain_q14 = 16384;
static bool eld_format, audio_sent;
static double client_volume(void *ctx)
{
    pthread_mutex_lock(&media_mu);
    double db = client_db;
    pthread_mutex_unlock(&media_mu);
    return db;
}
static void set_volume(void *ctx, float db)
{
    /* Q14 gain at 3 dB intervals. Interpolate in tenths of a dB. */
    static const unsigned short gains[] = {
        16384,11599,8211,5813,4115,2914,2063,1460,1034,732,518,367,260,184,130,92,
        65,46,33,23,16,12,8,6,4,3,2,1,1,1,1,0
    };
    if (db != db) return;
    pthread_mutex_lock(&media_mu);
    client_db = db < -144 ? -144 : (db > 0 ? 0 : db);
    int loss = (int)(-client_db * 10 + 0.5);
    if (loss >= 930) gain_q14 = 0;
    else {
        unsigned i = loss / 30, fraction = loss % 30;
        gain_q14 = (gains[i] * (30 - fraction) + gains[i+1] * fraction + 15) / 30;
    }
    pthread_mutex_unlock(&media_mu);
}
static void idle(void *ctx) {}
static void send_bytes(const void *data, size_t len)
{
    const char *p = data;
    while (len && !stop) {
        ssize_t n = write(media, p, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { local_stop(RENDERER_PIPE); return; }
        p += n;
        len -= n;
    }
}
static void media_record(uint32_t tag, const void *data, size_t len, uint64_t us)
{
    uint32_t header[] = {htonl(tag | len), htonl(us >> 32), htonl((uint32_t) us)};
    send_bytes(header, sizeof(header));
    send_bytes(data, len);
}
/* Untagged video and its zero-length end marker keep their original wire format.
 * Audio uses bit 31, Q14 gain in bits 30..16, and the raw AU size in bits 15..0. */
static void flush_audio_locked(void)
{
    if (audio_sent) media_record(0x80000000u, NULL, 0, 0);
    audio_sent = false;
}
static void audio_flush(void *ctx)
{
    pthread_mutex_lock(&media_mu);
    flush_audio_locked();
    pthread_mutex_unlock(&media_mu);
}
static void audio_format(void *ctx, unsigned char *ct, unsigned short *spf,
                         bool *using_screen, bool *is_media, uint64_t *format)
{
    pthread_mutex_lock(&media_mu);
    flush_audio_locked();
    eld_format = *using_screen && *ct == 8 && *spf == 480 && *format == 0x1000000;
    if (!eld_format) *ct = 0;
    pthread_mutex_lock(&state_mu);
    if (eld_format) audio_accepted++;
    else audio_rejected++;
    diagnostics(1);
    pthread_mutex_unlock(&state_mu);
    pthread_mutex_unlock(&media_mu);
}
static void audio(void *ctx, raop_ntp_t *clock, audio_decode_struct *data)
{
    if (data->ct != 8 || data->data_len <= 0 || data->data_len > 32768) return;
    pthread_mutex_lock(&media_mu);
    pthread_mutex_lock(&state_mu);
    bool active = phase == STARTING || phase == PLAYING;
    pthread_mutex_unlock(&state_mu);
    if (eld_format && active && screen_released && !stop) {
        media_record(0x80000000u | (gain_q14 << 16), data->data, data->data_len,
                     data->ntp_time_remote / 1000);
        audio_sent = true;
    }
    pthread_mutex_unlock(&media_mu);
}
static void video(void *ctx, raop_ntp_t *clock, video_decode_struct *data)
{
    if (data->is_h265 || data->data_len <= 0 || data->data_len > 0x200000-512) return;
    pthread_mutex_lock(&media_mu);
    pthread_mutex_lock(&state_mu);
    if (phase == DRAINING) {
        pthread_mutex_unlock(&state_mu);
        pthread_mutex_unlock(&media_mu);
        return;
    }
    if (phase <= ASKING) {
        screen_released = 0;
        ++media_session;
        last_owner_close = last_teardown = last_mirror_io = MEDIA_NONE;
        publish(STARTING);
        diagnostics(1);
    }
    pthread_mutex_unlock(&state_mu);
    /* Hold the first upstream AU (with SPS/PPS) while CAST releases the screen. */
    for (int i = 0; !screen_released && !stop && i < 1000; i++) usleep(10000);
    if (!screen_released && !stop) local_stop(SCREEN_TIMEOUT);
    if (!stop) media_record(0, data->data, data->data_len, data->ntp_time_remote / 1000);
    pthread_mutex_unlock(&media_mu);
}
static int video_format(void *ctx, video_codec_t codec, unsigned short sw, unsigned short sh,
                        unsigned short x, unsigned short y, unsigned short w, unsigned short h)
{
    return codec == VIDEO_CODEC_H264 ? 0 : -1;
}
static void finish_video(const char *callback)
{
    pthread_mutex_lock(&media_mu);
    pthread_mutex_lock(&state_mu);
    if (phase == STARTING || phase == PLAYING) {
        record_end(callback);
        publish(DRAINING);
        media_record(0, NULL, 0, 0);
        audio_sent = false;
    }
    pthread_mutex_unlock(&state_mu);
    pthread_mutex_unlock(&media_mu);
}
static void end_video(void *ctx) { finish_video("video_flush_owner"); }
static void reset_video(void *ctx, reset_type_t reason)
{
    switch (reason) {
    case RESET_TYPE_NOHOLD: finish_video("reset_nohold"); break;
    case RESET_TYPE_RTP_SHUTDOWN: finish_video("reset_rtp_shutdown"); break;
    case RESET_TYPE_HLS_SHUTDOWN: finish_video("reset_hls_shutdown"); break;
    case RESET_TYPE_HLS_EOS: finish_video("reset_hls_eos"); break;
    case RESET_TYPE_ON_VIDEO_PLAY: finish_video("reset_on_video_play"); break;
    case RESET_TYPE_RTP_TO_HLS_TEARDOWN: finish_video("reset_rtp_to_hls"); break;
    default: finish_video("reset_unknown"); break;
    }
}
static void reset_connection(void *ctx, int reason)
{
    finish_video(reason == 1 ? "conn_reset_mirror" : reason == 2 ? "conn_reset_hls" : "conn_reset_other");
}

static int start_renderer(void)
{
    int video_pipe[2], event_pipe[2];
    if (pipe2(video_pipe, O_CLOEXEC) || pipe2(event_pipe, O_CLOEXEC)) return -1;
    /* While the renderer opens the decoder and takes the screen (about a second) the default 64 KiB
     * pipe holds ~0.1 s of a 60 fps / 4 Mbit/s mirror; the receiver then stops reading the TCP
     * stream and the sender's write times out (the sender reports "writev ... i/o timeout" after 1.4 s).
     * 1 MiB holds ~2 s; pipe pages are only allocated while it is actually backed up. */
    if (fcntl(video_pipe[1], F_SETPIPE_SZ, 1 << 20) < 0)
        (void)fcntl(video_pipe[1], F_SETPIPE_SZ, 256 << 10);
    pid_t parent = getpid();
    renderer = fork();
    if (renderer < 0) return -1;
    if (!renderer) {
        if (prctl(PR_SET_PDEATHSIG, SIGTERM) || getppid() != parent ||
            dup2(video_pipe[0], 0)<0 || dup2(event_pipe[1], 1)<0) _exit(126);
        const char *exe = option("LUXMIRROR_RENDERER", "/usr/local/lib/luxairplay/luxairmirror-render");
        execl(exe, exe, (char *)NULL);
        _exit(127);
    }
    close(video_pipe[0]); close(event_pipe[1]);
    media = video_pipe[1]; feedback = event_pipe[0];
    return 0;
}
static int interface_id(const char *iface, unsigned char mac[6], char id[18])
{
    struct ifreq dev = {0};
    if (strlen(iface) >= sizeof(dev.ifr_name)) return -1;
    strcpy(dev.ifr_name, iface);
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    int ok = !ioctl(s, SIOCGIFADDR, &dev) && !ioctl(s, SIOCGIFHWADDR, &dev);
    close(s);
    if (!ok) return -1;
    /* Stable protocol-specific LAA. Shairport may use the physical address. */
    static const char domain[] = "LuxMIPS/airmirror/v1";
    unsigned char input[sizeof(domain)-1+6], digest[SHA256_DIGEST_LENGTH];
    memcpy(input, domain, sizeof(domain)-1);
    memcpy(input+sizeof(domain)-1, dev.ifr_hwaddr.sa_data, 6);
    if (!SHA256(input, sizeof(input), digest)) return -1;
    memcpy(mac, digest, 6);
    mac[0] = (mac[0] & 0xfc) | 0x02;
    if (!memcmp(mac, dev.ifr_hwaddr.sa_data, 6)) mac[5] ^= 1;
    snprintf(id, 18, "%02X:%02X:%02X:%02X:%02X:%02X",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    return 0;
}
/* The menu chooses one random PIN for the lifetime of its CAST view. */
static int read_session_pin(void)
{
    const char *fd_text = getenv("LUXAIR_PIN_FD");
    if (!fd_text) return 0;
    if (strcmp(fd_text, "3")) return -1;
    struct stat st;
    int fd = 3;
    int flags = fcntl(fd, F_GETFL);
    char input[6];
    size_t used = 0;
    if (flags < 0 || (flags & O_ACCMODE) != O_RDONLY || fstat(fd,&st) || !S_ISFIFO(st.st_mode))
        goto invalid;
    while (used < sizeof(input)) {
        struct pollfd wait = {.fd=fd, .events=POLLIN};
        if (poll(&wait,1,2000) <= 0) goto invalid;
        ssize_t n = read(fd,input+used,sizeof(input)-used);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) goto invalid;
        if (!n) break;
        used += (size_t)n;
    }
    if (used != 5 || input[4] != '\n') goto invalid;
    int value = 0;
    for (int i=0; i<4; i++) {
        if (input[i] < '0' || input[i] > '9') goto invalid;
        value = 10*value + input[i]-'0';
    }
    memcpy(session_pin,input,4);
    close(fd);
    unsetenv("LUXAIR_PIN_FD");
    return 10000 + value; /* upstream -pin N encoding, including 0000 */
invalid:
    close(fd);
    return -1;
}

int main(void)
{
    int configured_pin = read_session_pin();
    if (configured_pin < 0) return 1;
    const char *run = option("LUXMIRROR_RUN", "/run");
    const char *data = option("LUXMIRROR_DATA", "/var/lib/luxmips/airmirror");
    char key[PATH_MAX], lock_path[PATH_MAX], id[18];
    unsigned char mac[6];
    umask(0077);
    if (!path(key,data,"identity.pem") || !path(clients_path,data,"clients") ||
        !path(end_path,run,"luxairmirror.last-end") || !path(end_tmp,run,"luxairmirror.last-end.tmp") ||
        !path(diag_path,run,"luxairmirror.diag") || !path(diag_tmp,run,"luxairmirror.diag.tmp") ||
        !path(clients_tmp,data,"clients.tmp") || !path(state_path,run,"luxairmirror.state") || !path(temp_path,run,"luxairmirror.state.tmp") ||
        !path(lock_path,run,"luxairmirror.lock")) return 1;
    int lock = open(lock_path, O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
    if (lock < 0 || flock(lock, LOCK_EX|LOCK_NB)) return 1;
    unlink(state_path);
    diagnostics(1);
    if (mkdir(data,0700) && errno != EEXIST) return 1;
    if (interface_id(option("LUXMIRROR_IFACE","wlan0"),mac,id)) return 1;
    signal(SIGPIPE,SIG_IGN);
    signal(SIGTERM,on_stop); signal(SIGINT,on_stop); signal(SIGUSR1,release_screen);
    if (start_renderer()) return 1;
    ntp_global_init();
    int error = 0, published = 0, raop_published = 0;
    dnssd_t *dns = dnssd_init(name, strlen(name), (const char *)mac, 6, 1, &error);
    raop_t *server = NULL;
    if (!dns || error) goto out;
    /* Legacy senders use feature 21 to select 44.1 kHz stereo AAC-ELD. */
    const int disabled[] = {0,1,2,3,4,5,11,13,15,16,17,18,19,20,42};
    for (size_t i = 0; i < sizeof(disabled)/sizeof(*disabled); i++)
        dnssd_set_airplay_features(dns, disabled[i], 0);
    raop_callbacks_t cb = {
        .audio_set_client_volume = client_volume, .audio_set_volume = set_volume,
        .audio_get_format = audio_format, .audio_flush = audio_flush, .audio_process = audio,
        .video_process = video, .video_pause = idle,
        .video_resume = idle, .video_flush = end_video, .video_reset = reset_video,
        .conn_feedback = idle, .conn_reset = reset_connection, .display_pin = show_pin,
        .media_event = observe_media, .enroll_pin_key = enroll, .pin_event = pairing_event, .check_register = known, .report_client_request = client_request,
        .video_set_codec_and_size = video_format
    };
    server = raop_init(&cb);
    if (!server) goto out;
    /* Upstream info/debug logging can contain PINs and session data. */
    raop_set_log_callback(server, quiet_log, NULL);
    raop_set_log_level(server, LOGGER_ERR);
    if (raop_init2(server, 0, id, key)) goto out;
    raop_set_dnssd(server, dns);
    raop_set_plist(server,"width",1280); raop_set_plist(server,"height",720);
    raop_set_plist(server,"maxFPS",30); raop_set_plist(server,"pin",configured_pin);
    unsigned short port = 7100;
    if (raop_start_httpd(server,&port) <= 0 || port != 7100) goto out;
    raop_set_port(server,port);
    pthread_mutex_lock(&state_mu);
    raop_published = dnssd_register_raop(dns,port) == 0;
    published = raop_published && dnssd_register_airplay(dns,port) == 0;
    if (published) publish(WAITING);
    pthread_mutex_unlock(&state_mu);
    while (published && !stop) {
        struct pollfd p = {.fd=feedback,.events=POLLIN};
        int n = poll(&p,1,100);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 || (p.revents & (POLLERR|POLLHUP))) { local_stop(RENDERER_FEEDBACK); break; }
        if (n) {
            char event;
            if (read(feedback,&event,1) != 1) { local_stop(RENDERER_FEEDBACK); break; }
            pthread_mutex_lock(&state_mu);
            if (event == 'P' && phase == STARTING) publish(PLAYING);
            if (event == 'I' && phase == DRAINING) publish(WAITING);
            pthread_mutex_unlock(&state_mu);
        }
    }
out:
    pthread_mutex_lock(&state_mu);
    record_end("receiver_exit");
    pthread_mutex_unlock(&state_mu);
    stop = 1;
    if (published) dnssd_unregister_airplay(dns);
    if (raop_published) dnssd_unregister_raop(dns);
    if (server) raop_destroy(server);
    if (dns) dnssd_destroy(dns);
    close(media);
    while (waitpid(renderer,NULL,0)<0 && errno==EINTR) {}
    close(feedback);
    diagnostics(0);
    unlink(temp_path); unlink(state_path);
    return published ? 0 : 1;
}
