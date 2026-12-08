#ifndef VFNET_H
#define VFNET_H
#include <stddef.h>
#include <stdint.h>

#define VF_WIFI_SSID_MAX 32
#define VF_WIFI_SCAN_MAX 256
#define VF_WPA_REPLY_MAX 32768

enum vf_wifi_state { VF_WIFI_OFFLINE, VF_WIFI_DISCONNECTED, VF_WIFI_ASSOCIATING,
                     VF_WIFI_AUTHENTICATING, VF_WIFI_CONNECTED, VF_WIFI_FAILED };
struct vf_wifi_status {
    enum vf_wifi_state state;
    int network_id, scan_pending, scan_failed, reason;
    unsigned generation;
    uint8_t ssid[VF_WIFI_SSID_MAX];
    size_t ssid_length;
    char ip[46];
};
enum vf_wifi_security { VF_WIFI_OPEN, VF_WIFI_PSK, VF_WIFI_SAE };
struct vf_wifi_profile {
    uint8_t ssid[VF_WIFI_SSID_MAX];
    size_t ssid_length;
    enum vf_wifi_security security;
    char secret[65];
    int hidden;
};
struct vf_wifi_ap {
    uint8_t ssid[VF_WIFI_SSID_MAX];
    size_t ssid_length;
    char bssid[18], flags[160];
    int frequency, signal;
};
struct vf_wifi_scan { struct vf_wifi_ap ap[VF_WIFI_SCAN_MAX]; size_t count; int truncated; };
void vf_wifi_status_init(struct vf_wifi_status *status);
const char *vf_wifi_state_name(enum vf_wifi_state state);
int vf_wifi_parse_status(struct vf_wifi_status *status, const char *data, size_t length);
int vf_wifi_event(struct vf_wifi_status *status, const char *data, size_t length);
int vf_wifi_parse_scan(struct vf_wifi_scan *scan, const char *data, size_t length);

struct vf_wpa;
struct vf_wpa *vf_wpa_open(const char *path, unsigned timeout_ms, char *error, size_t error_size);
void vf_wpa_close(struct vf_wpa *control);
const char *vf_wpa_error(const struct vf_wpa *control);
const struct vf_wifi_status *vf_wpa_state(const struct vf_wpa *control);
int vf_wpa_request(struct vf_wpa *control, const char *command, char *reply, size_t size);
int vf_wpa_status(struct vf_wpa *control);
int vf_wpa_poll(struct vf_wpa *control, unsigned timeout_ms);
int vf_wpa_scan(struct vf_wpa *control);
int vf_wpa_scan_results(struct vf_wpa *control, struct vf_wifi_scan *scan);
int vf_wpa_connect(struct vf_wpa *control, const struct vf_wifi_profile *profile, int *network_id);
int vf_wpa_remove(struct vf_wpa *control, int network_id);
int vf_wpa_select(struct vf_wpa *control, int network_id);
int vf_wpa_disconnect(struct vf_wpa *control);
int vf_wpa_reconnect(struct vf_wpa *control);
int vf_wpa_save(struct vf_wpa *control);
#endif
