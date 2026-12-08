#define _POSIX_C_SOURCE 200809L
#include "vfnet.h"
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

struct vf_wpa {
    int command_fd, monitor_fd;
    unsigned timeout_ms;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)], error[160];
    struct vf_wifi_status status;
};
static uint64_t now_ms(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (uint64_t)time.tv_sec * 1000 + (uint64_t)time.tv_nsec / 1000000;
}
static int fail(struct vf_wpa *control, const char *message)
{
    snprintf(control->error, sizeof(control->error), "%s", message);
    return -1;
}
static void invalidate(struct vf_wpa *control)
{
    if (control->command_fd >= 0) close(control->command_fd);
    if (control->monitor_fd >= 0) close(control->monitor_fd);
    control->command_fd = control->monitor_fd = -1;
    control->status.state = VF_WIFI_OFFLINE; control->status.ip[0] = 0;
}
static int connect_socket(const char *path)
{
    static unsigned serial;
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    struct sockaddr_un local = {.sun_family = AF_UNIX}, remote = {.sun_family = AF_UNIX};
    /* Linux abstract local sockets need no filesystem cleanup and cannot follow
     * a caller-created symlink. Every request epoch gets a new endpoint. */
    int size = snprintf(local.sun_path + 1, sizeof(local.sun_path) - 1, "vf320-%ld-%u", (long)getpid(), serial++);
    if (size < 0 || (size_t)size >= sizeof(local.sun_path) - 1 ||
        bind(fd, (struct sockaddr *)&local, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + size))) goto failure;
    memcpy(remote.sun_path, path, strlen(path) + 1);
    if (connect(fd, (struct sockaddr *)&remote, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + strlen(path) + 1))) goto failure;
    return fd;
failure:
    close(fd); return -1;
}
static int wait_fd(int fd, short events, uint64_t deadline)
{
    for (;;) {
        uint64_t now = now_ms();
        if (now >= deadline) return 0;
        uint64_t remaining = deadline - now;
        struct pollfd pollfd = {.fd = fd, .events = events};
        int result = poll(&pollfd, 1, remaining > INT_MAX ? INT_MAX : (int)remaining);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) return result;
        if (pollfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;
        if (pollfd.revents & events) return 1;
    }
}
static int receive(int fd, char *data, size_t size)
{
    ssize_t received = recv(fd, data, size - 1, MSG_TRUNC);
    if (received < 0) return -1;
    if (!received || (size_t)received >= size || memchr(data, 0, (size_t)received)) { errno = EMSGSIZE; return -1; }
    data[received] = 0;
    return (int)received;
}
static int exchange(struct vf_wpa *control, int fd, const char *command, char *reply, size_t size)
{
    uint64_t deadline = now_ms() + control->timeout_ms;
    size_t length = strlen(command);
    for (;;) {
        ssize_t sent = send(fd, command, length, 0);
        if (sent == (ssize_t)length) break;
        if (sent < 0 && errno == EINTR) continue;
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && wait_fd(fd, POLLOUT, deadline) == 1) continue;
        return fail(control, "Supplicant command transport failed");
    }
    for (;;) {
        int ready = wait_fd(fd, POLLIN, deadline);
        if (!ready) return fail(control, "Supplicant command deadline expired");
        if (ready < 0) return fail(control, "Supplicant reply transport failed");
        int length = receive(fd, reply, size);
        if (length < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (length < 0) return fail(control, "Supplicant reply is truncated or invalid");
        /* Even a misconfigured daemon's unsolicited event cannot satisfy a
         * command. The normal event stream has its own attached socket. */
        if (reply[0] == '<' || !strncmp(reply, "IFNAME=", 7)) continue;
        return length;
    }
}
static int ready(struct vf_wpa *control)
{
    if (control->command_fd < 0) control->command_fd = connect_socket(control->path);
    if (control->command_fd < 0) return fail(control, "Cannot connect to supplicant control socket");
    if (control->monitor_fd < 0) {
        control->monitor_fd = connect_socket(control->path);
        char reply[64];
        if (control->monitor_fd < 0 || exchange(control, control->monitor_fd, "ATTACH", reply, sizeof(reply)) < 0 || strcmp(reply, "OK\n")) {
            invalidate(control); return fail(control, "Cannot attach supplicant event socket");
        }
    }
    return 0;
}
struct vf_wpa *vf_wpa_open(const char *path, unsigned timeout_ms, char *error, size_t error_size)
{
    if (!path || !*path || strlen(path) >= sizeof(((struct sockaddr_un *)0)->sun_path) || !timeout_ms || timeout_ms > 60000) {
        snprintf(error, error_size, "Invalid control socket path or timeout"); return NULL;
    }
    struct vf_wpa *control = calloc(1, sizeof(*control));
    if (!control) { snprintf(error, error_size, "Cannot allocate network control"); return NULL; }
    control->command_fd = control->monitor_fd = -1;
    control->timeout_ms = timeout_ms;
    memcpy(control->path, path, strlen(path) + 1);
    vf_wifi_status_init(&control->status);
    if (ready(control)) {
        snprintf(error, error_size, "%s", control->error); vf_wpa_close(control); return NULL;
    }
    return control;
}
void vf_wpa_close(struct vf_wpa *control)
{
    if (!control) return;
    /* DETACH is best effort: shutdown cannot block on a stopped daemon. */
    if (control->monitor_fd >= 0) (void)send(control->monitor_fd, "DETACH", 6, MSG_DONTWAIT);
    invalidate(control); free(control);
}
const char *vf_wpa_error(const struct vf_wpa *control) { return control->error; }
const struct vf_wifi_status *vf_wpa_state(const struct vf_wpa *control) { return &control->status; }
int vf_wpa_request(struct vf_wpa *control, const char *command, char *reply, size_t size)
{
    if (!command || !*command || strlen(command) > 4096 || strchr(command, '\n') || strchr(command, '\r') || size < 2 || size > VF_WPA_REPLY_MAX + 1)
        return fail(control, "Invalid supplicant request bounds");
    if (ready(control)) return -1;
    int result = exchange(control, control->command_fd, command, reply, size);
    if (result < 0) invalidate(control);
    else control->error[0] = 0;
    return result;
}
static int acknowledged(struct vf_wpa *control, const char *command)
{
    char reply[128];
    if (vf_wpa_request(control, command, reply, sizeof(reply)) < 0) return -1;
    return !strcmp(reply, "OK\n") ? 0 : fail(control, "Supplicant rejected the requested operation");
}
int vf_wpa_status(struct vf_wpa *control)
{
    char reply[4096];
    int size = vf_wpa_request(control, "STATUS", reply, sizeof(reply));
    if (size < 0) return -1;
    return vf_wifi_parse_status(&control->status, reply, (size_t)size) ? fail(control, "Supplicant returned invalid status") : 0;
}
int vf_wpa_poll(struct vf_wpa *control, unsigned timeout_ms)
{
    if (timeout_ms > 60000) return fail(control, "Invalid event timeout");
    if (ready(control)) return -1;
    struct pollfd event = {.fd = control->monitor_fd, .events = POLLIN};
    int result;
    do { result = poll(&event, 1, (int)timeout_ms); } while (result < 0 && errno == EINTR);
    if (!result) return 0;
    if (result < 0 || (event.revents & (POLLERR | POLLHUP | POLLNVAL))) {
        invalidate(control); return fail(control, "Supplicant event transport failed");
    }
    char data[4096];
    int size = receive(control->monitor_fd, data, sizeof(data));
    if (size < 0) { invalidate(control); return fail(control, "Supplicant event is truncated or invalid"); }
    result = vf_wifi_event(&control->status, data, (size_t)size);
    if (result < 0) return fail(control, "Supplicant event format is invalid");
    return result;
}
int vf_wpa_scan(struct vf_wpa *control)
{
    if (acknowledged(control, "SCAN")) return -1;
    control->status.scan_pending = 1; control->status.scan_failed = 0; return 0;
}
int vf_wpa_scan_results(struct vf_wpa *control, struct vf_wifi_scan *scan)
{
    char *reply = malloc(VF_WPA_REPLY_MAX + 1);
    if (!reply) return fail(control, "Cannot allocate scan reply");
    int length = vf_wpa_request(control, "SCAN_RESULTS", reply, VF_WPA_REPLY_MAX + 1);
    int result = length < 0 ? -1 : vf_wifi_parse_scan(scan, reply, (size_t)length);
    free(reply);
    return result < 0 && length >= 0 ? fail(control, "Supplicant scan result is invalid") : result;
}
static int network_command(struct vf_wpa *control, const char *verb, int id)
{
    if (id < 0) return fail(control, "Invalid network identifier");
    char command[64]; snprintf(command, sizeof(command), "%s %d", verb, id);
    return acknowledged(control, command);
}
int vf_wpa_remove(struct vf_wpa *control, int id) { return network_command(control, "REMOVE_NETWORK", id); }
int vf_wpa_select(struct vf_wpa *control, int id)
{
    if (network_command(control, "SELECT_NETWORK", id)) return -1;
    control->status.state = VF_WIFI_ASSOCIATING; control->status.network_id = id; control->status.ip[0] = 0;
    return 0;
}
int vf_wpa_disconnect(struct vf_wpa *control) { return acknowledged(control, "DISCONNECT"); }
int vf_wpa_reconnect(struct vf_wpa *control) { return acknowledged(control, "RECONNECT"); }
int vf_wpa_save(struct vf_wpa *control) { return acknowledged(control, "SAVE_CONFIG"); }
static int set_network(struct vf_wpa *control, int id, const char *field, const char *value)
{
    char command[256];
    int length = snprintf(command, sizeof(command), "SET_NETWORK %d %s %s", id, field, value);
    if (length < 0 || (size_t)length >= sizeof(command)) return fail(control, "Network parameter is too long");
    int result = acknowledged(control, command);
    volatile char *erase = command;
    for (size_t i = 0; i < sizeof(command); i++) erase[i] = 0;
    return result;
}
int vf_wpa_connect(struct vf_wpa *control, const struct vf_wifi_profile *profile, int *network_id)
{
    if (network_id) *network_id = -1;
    size_t secret_size = strnlen(profile->secret, sizeof(profile->secret));
    if (!profile->ssid_length || profile->ssid_length > VF_WIFI_SSID_MAX || profile->hidden < 0 || profile->hidden > 1 ||
        (profile->security != VF_WIFI_OPEN && profile->security != VF_WIFI_PSK && profile->security != VF_WIFI_SAE) ||
        (profile->security == VF_WIFI_OPEN && secret_size) ||
        (profile->security == VF_WIFI_PSK && (secret_size < 8 || secret_size > 64)) ||
        (profile->security == VF_WIFI_SAE && (!secret_size || secret_size > 63))) return fail(control, "Invalid network profile");
    int raw_psk = secret_size == 64;
    char quoted[132]; size_t used = 0;
    /* SET_NETWORK receives a datagram. Its quoted strings use literal bytes
     * up to the final quote, including backslashes and embedded quotes. */
    if (!raw_psk) quoted[used++] = '"';
    for (size_t i = 0; i < secret_size; i++) {
        unsigned char value = (unsigned char)profile->secret[i];
        if (value < 32 || value == 127 || (raw_psk && !((value >= '0' && value <= '9') || (value >= 'a' && value <= 'f') || (value >= 'A' && value <= 'F'))))
            return fail(control, "Invalid network secret encoding");
        quoted[used++] = (char)value;
    }
    if (!raw_psk) quoted[used++] = '"';
    quoted[used] = 0;
    char reply[64], *end;
    int result = vf_wpa_request(control, "ADD_NETWORK", reply, sizeof(reply));
    if (result < 0) goto erase;
    errno = 0;
    long identifier = strtol(reply, &end, 10);
    if (errno || end == reply || strcmp(end, "\n") || identifier < 0 || identifier > INT_MAX) {
        result = fail(control, "Supplicant returned invalid new network identifier"); goto erase;
    }
    int id = (int)identifier;
    char ssid[VF_WIFI_SSID_MAX * 2 + 1];
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < profile->ssid_length; i++) { ssid[2 * i] = digits[profile->ssid[i] >> 4]; ssid[2 * i + 1] = digits[profile->ssid[i] & 15]; }
    ssid[profile->ssid_length * 2] = 0;
    result = set_network(control, id, "ssid", ssid);
    if (!result) result = set_network(control, id, "key_mgmt", profile->security == VF_WIFI_OPEN ? "NONE" : profile->security == VF_WIFI_PSK ? "WPA-PSK" : "SAE");
    if (!result && profile->security != VF_WIFI_OPEN) result = set_network(control, id, profile->security == VF_WIFI_PSK ? "psk" : "sae_password", quoted);
    if (!result && profile->security == VF_WIFI_SAE) result = set_network(control, id, "ieee80211w", "2");
    if (!result && profile->hidden) result = set_network(control, id, "scan_ssid", "1");
    int previous_id = control->status.network_id;
    int selection_attempted = !result;
    if (!result) result = vf_wpa_select(control, id);
    if (result) {
        char error[sizeof(control->error)]; memcpy(error, control->error, sizeof(error));
        int removed = vf_wpa_remove(control, id);
        int restored = selection_attempted && previous_id >= 0 ? vf_wpa_select(control, previous_id) : 0;
        if (removed || restored) snprintf(control->error, sizeof(control->error), "Network configuration failed; temporary profile rollback is incomplete");
        else memcpy(control->error, error, sizeof(error));
    } else if (network_id) *network_id = id;
erase:
    for (size_t i = 0; i < sizeof(quoted); i++) ((volatile char *)quoted)[i] = 0;
    return result;
}
