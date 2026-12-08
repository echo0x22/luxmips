#define _POSIX_C_SOURCE 200809L
#include "vfnet.h"
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t stopped;
static void stop(int signal) { (void)signal; stopped = 1; }
static uint64_t now_ms(void)
{
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}
static void hex_string(const uint8_t *bytes, size_t length)
{
    putchar('"'); for (size_t i = 0; i < length; i++) printf("%02x", bytes[i]); putchar('"');
}
static void json_string(const char *text)
{
    putchar('"');
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p == '"' || *p == '\\') { putchar('\\'); putchar(*p); }
        else if (*p < 32 || *p > 126) printf("\\u%04x", *p);
        else putchar(*p);
    }
    putchar('"');
}
static void state(const struct vf_wifi_status *status)
{
    printf("{\"state\":\"%s\",\"network_id\":%d,\"scan_pending\":%s,\"ssid_hex\":",
           vf_wifi_state_name(status->state), status->network_id, status->scan_pending ? "true" : "false");
    hex_string(status->ssid, status->ssid_length);
    printf(",\"ip\":\"%s\",\"reason\":%d}\n", status->ip, status->reason);
    fflush(stdout);
}
static int parse_integer(const char *text, int minimum, int maximum)
{
    char *end; errno = 0;
    long value = strtol(text, &end, 10);
    if (errno || end == text || *end || value < minimum || value > maximum) return -1;
    return (int)value;
}
static int read_secret(int fd, char *secret)
{
    unsigned char buffer[67]; size_t size = 0;
    while (size < sizeof(buffer)) {
        ssize_t count = read(fd, buffer + size, sizeof(buffer) - size);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return -1;
        if (!count) break;
        size += (size_t)count;
    }
    if (size && buffer[size - 1] == '\n') size--;
    if (size && buffer[size - 1] == '\r') size--;
    int result = size > 64 || memchr(buffer, 0, size) ? -1 : 0;
    if (!result) { memcpy(secret, buffer, size); secret[size] = 0; }
    for (size_t i = 0; i < sizeof(buffer); i++) ((volatile unsigned char *)buffer)[i] = 0;
    return result;
}
static void usage(const char *name)
{
    fprintf(stderr, "Usage: %s --control PATH [options] status|scan|connect|disconnect|reconnect|watch\n"
        "  --timeout-ms N    Command deadline (default 1500, max 60000)\n"
        "  --wait-ms N       Scan/association deadline (default 15000)\n"
        "  --ssid TEXT       Network name for connect (1..32 bytes)\n"
        "  --mode open|psk|sae  Explicit authentication mode (default psk)\n"
        "  --secret-fd N     Read secret from this descriptor to EOF; never argv\n"
        "  --hidden          Probe the specified hidden SSID\n"
        "  --save            Explicitly SAVE_CONFIG after association\n"
        "Association success does not imply a DHCP lease or Internet access.\n", name);
}
int main(int argc, char **argv)
{
    const char *path = NULL, *ssid = NULL, *mode = "psk";
    int timeout = 1500, wait = 15000, secret_fd = -1, save = 0, hidden = 0;
    static const struct option options[] = {
        {"control", required_argument, NULL, 'c'}, {"timeout-ms", required_argument, NULL, 't'},
        {"wait-ms", required_argument, NULL, 'w'}, {"ssid", required_argument, NULL, 's'},
        {"mode", required_argument, NULL, 'm'}, {"secret-fd", required_argument, NULL, 'p'},
        {"save", no_argument, NULL, 'S'}, {"hidden", no_argument, NULL, 'H'},
        {"help", no_argument, NULL, 'h'}, {NULL, 0, NULL, 0}
    };
    int option;
    while ((option = getopt_long(argc, argv, "", options, NULL)) != -1) {
        switch (option) {
        case 'c': path = optarg; break;
        case 's': ssid = optarg; break;
        case 'm': mode = optarg; break;
        case 'p': secret_fd = parse_integer(optarg, 0, 1048575); if (secret_fd < 0) return 2; break;
        case 't': timeout = parse_integer(optarg, 1, 60000); if (timeout < 0) return 2; break;
        case 'w': wait = parse_integer(optarg, 1, 600000); if (wait < 0) return 2; break;
        case 'S': save = 1; break;
        case 'H': hidden = 1; break;
        case 'h': usage(argv[0]); return 0;
        default: usage(argv[0]); return 2;
        }
    }
    if (!path || optind + 1 != argc) { usage(argv[0]); return 2; }
    const char *action = argv[optind];
    int connecting = !strcmp(action, "connect");
    if ((!connecting && (ssid || secret_fd >= 0 || save || hidden)) ||
        (strcmp(action, "status") && strcmp(action, "scan") && !connecting && strcmp(action, "disconnect") && strcmp(action, "reconnect") && strcmp(action, "watch"))) {
        usage(argv[0]); return 2;
    }
    struct vf_wifi_profile profile = {0};
    if (connecting) {
        if (!ssid || !*ssid || strlen(ssid) > VF_WIFI_SSID_MAX ||
            (strcmp(mode, "open") && strcmp(mode, "psk") && strcmp(mode, "sae"))) { usage(argv[0]); return 2; }
        profile.security = !strcmp(mode, "open") ? VF_WIFI_OPEN : !strcmp(mode, "psk") ? VF_WIFI_PSK : VF_WIFI_SAE;
        profile.ssid_length = strlen(ssid); memcpy(profile.ssid, ssid, profile.ssid_length); profile.hidden = hidden;
        if ((profile.security == VF_WIFI_OPEN && secret_fd >= 0) ||
            (profile.security != VF_WIFI_OPEN && (secret_fd < 0 || read_secret(secret_fd, profile.secret)))) {
            fputs("Missing or invalid secret descriptor\n", stderr); return 2;
        }
    }
    char error[160];
    struct vf_wpa *control = vf_wpa_open(path, (unsigned)timeout, error, sizeof(error));
    int result = 0;
    if (!control) { fprintf(stderr, "%s\n", error); result = 1; goto done; }
    if (vf_wpa_status(control)) { result = 1; goto finish; }
    if (!strcmp(action, "scan")) {
        if (vf_wpa_scan(control)) { result = 1; goto finish; }
        uint64_t deadline = now_ms() + (unsigned)wait;
        while (vf_wpa_state(control)->scan_pending && now_ms() < deadline) {
            unsigned remaining = (unsigned)(deadline - now_ms());
            if (vf_wpa_poll(control, remaining > 100 ? 100 : remaining) < 0) { result = 1; break; }
        }
        if (vf_wpa_state(control)->scan_pending || vf_wpa_state(control)->scan_failed) {
            fputs("Wi-Fi scan failed or exceeded its deadline\n", stderr); result = 1;
        }
        struct vf_wifi_scan *scan = calloc(1, sizeof(*scan));
        if (!scan) result = 1;
        if (!result && vf_wpa_scan_results(control, scan)) result = 1;
        if (!result) {
            printf("{\"truncated\":%s,\"access_points\":[", scan->truncated ? "true" : "false");
            for (size_t i = 0; i < scan->count; i++) {
                struct vf_wifi_ap *ap = &scan->ap[i];
                printf("%s{\"bssid\":\"%s\",\"frequency\":%d,\"signal\":%d,\"flags\":", i ? "," : "", ap->bssid, ap->frequency, ap->signal);
                json_string(ap->flags); fputs(",\"ssid_hex\":", stdout); hex_string(ap->ssid, ap->ssid_length); putchar('}');
            }
            puts("]}");
        }
        free(scan);
    } else if (connecting) {
        int previous = vf_wpa_state(control)->network_id, id = -1;
        if (vf_wpa_connect(control, &profile, &id)) { result = 1; goto finish; }
        uint64_t deadline = now_ms() + (unsigned)wait, refresh = now_ms();
        int connected = 0;
        while (now_ms() < deadline) {
            if (vf_wpa_poll(control, 100) < 0) { result = 1; break; }
            const struct vf_wifi_status *status = vf_wpa_state(control);
            if (status->network_id == id && status->state == VF_WIFI_FAILED) break;
            if (now_ms() >= refresh || status->state == VF_WIFI_CONNECTED) {
                if (vf_wpa_status(control)) { result = 1; break; }
                refresh = now_ms() + 500;
            }
            if (status->network_id == id && status->state == VF_WIFI_CONNECTED) { connected = 1; break; }
        }
        if (!connected) {
            fputs("Association failed or exceeded its deadline\n", stderr); result = 1;
            int removed = vf_wpa_remove(control, id);
            int restored = previous >= 0 ? vf_wpa_select(control, previous) : 0;
            if (removed || restored) fputs("Temporary network rollback is incomplete\n", stderr);
        } else {
            if (save && vf_wpa_save(control)) result = 1;
            state(vf_wpa_state(control));
        }
    } else if (!strcmp(action, "watch")) {
        signal(SIGINT, stop); signal(SIGTERM, stop);
        state(vf_wpa_state(control));
        uint64_t refresh = now_ms() + 1000;
        while (!stopped) {
            int changed = vf_wpa_poll(control, 100);
            if (changed < 0) { result = 1; break; }
            if (now_ms() >= refresh) {
                struct vf_wifi_status before = *vf_wpa_state(control);
                if (vf_wpa_status(control)) { result = 1; break; }
                const struct vf_wifi_status *after = vf_wpa_state(control);
                changed |= before.state != after->state || before.network_id != after->network_id || strcmp(before.ip, after->ip);
                refresh = now_ms() + 1000;
            }
            if (changed) state(vf_wpa_state(control));
        }
    } else {
        if (!strcmp(action, "disconnect")) result = vf_wpa_disconnect(control) ? 1 : 0;
        else if (!strcmp(action, "reconnect")) result = vf_wpa_reconnect(control) ? 1 : 0;
        if (!result && strcmp(action, "status")) result = vf_wpa_status(control) ? 1 : 0;
        if (!result) state(vf_wpa_state(control));
    }
finish:
    if (result && *vf_wpa_error(control)) fprintf(stderr, "%s\n", vf_wpa_error(control));
    vf_wpa_close(control);
done:
    for (size_t i = 0; i < sizeof(profile.secret); i++) ((volatile char *)profile.secret)[i] = 0;
    return result;
}
