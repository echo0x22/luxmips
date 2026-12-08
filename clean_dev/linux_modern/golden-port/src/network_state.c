#include "vfnet.h"
#include <arpa/inet.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

struct span { const char *data; size_t size; };
static int equal(struct span span, const char *text) { return span.size == strlen(text) && !memcmp(span.data, text, span.size); }
static int number(struct span span, int minimum, int maximum, int *value)
{
    char text[24], *end;
    if (!span.size || span.size >= sizeof(text)) return -1;
    memcpy(text, span.data, span.size); text[span.size] = 0;
    size_t start = text[0] == '-' ? 1 : 0;
    if (start == span.size) return -1;
    for (size_t i = start; i < span.size; i++) if (text[i] < '0' || text[i] > '9') return -1;
    long long result = strtoll(text, &end, 10);
    if (*end || result < minimum || result > maximum) return -1;
    *value = (int)result;
    return 0;
}
static int hex(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static int decode_ssid(struct span span, uint8_t *ssid, size_t *length)
{
    size_t count = 0;
    for (size_t i = 0; i < span.size; i++) {
        unsigned char value = (unsigned char)span.data[i];
        if (value == '\\') {
            if (++i >= span.size) return -1;
            value = (unsigned char)span.data[i];
            if (value == 'x') {
                if (i + 2 >= span.size || hex(span.data[i + 1]) < 0 || hex(span.data[i + 2]) < 0) return -1;
                value = (unsigned char)(hex(span.data[i + 1]) * 16 + hex(span.data[i + 2])); i += 2;
            } else if (value == 'n') value = '\n';
            else if (value == 'r') value = '\r';
            else if (value == 't') value = '\t';
            else if (value == 'e') value = 27;
            else if (value != '\\' && value != '"') return -1;
        }
        if (count == VF_WIFI_SSID_MAX) return -1;
        ssid[count++] = value;
    }
    *length = count;
    return 0;
}
static int next_line(const char **cursor, const char *end, struct span *line)
{
    if (*cursor >= end) return 0;
    const char *newline = memchr(*cursor, '\n', (size_t)(end - *cursor));
    line->data = *cursor; line->size = (size_t)((newline ? newline : end) - *cursor);
    *cursor = newline ? newline + 1 : end;
    if (line->size && line->data[line->size - 1] == '\r') line->size--;
    return 1;
}
void vf_wifi_status_init(struct vf_wifi_status *status)
{
    memset(status, 0, sizeof(*status)); status->state = VF_WIFI_OFFLINE; status->network_id = -1;
}
const char *vf_wifi_state_name(enum vf_wifi_state state)
{
    static const char *const names[] = { "offline", "disconnected", "associating", "authenticating", "connected", "failed" };
    return (unsigned)state < sizeof(names) / sizeof(names[0]) ? names[state] : "unknown";
}
int vf_wifi_parse_status(struct vf_wifi_status *status, const char *data, size_t length)
{
    if (!data || !length || length > VF_WPA_REPLY_MAX || memchr(data, 0, length)) return -1;
    struct vf_wifi_status candidate;
    vf_wifi_status_init(&candidate);
    candidate.generation = status->generation + 1;
    candidate.scan_pending = status->scan_pending;
    candidate.scan_failed = status->scan_failed;
    const char *cursor = data, *end = data + length;
    unsigned seen = 0;
    struct span line;
    while (next_line(&cursor, end, &line)) {
        if (!line.size) continue;
        const char *equals = memchr(line.data, '=', line.size);
        if (!equals) return -1;
        struct span key = {line.data, (size_t)(equals - line.data)};
        struct span value = {equals + 1, line.size - key.size - 1};
        unsigned bit = equal(key, "wpa_state") ? 1 : equal(key, "id") ? 2 : equal(key, "ssid") ? 4 : equal(key, "ip_address") ? 8 : 0;
        if (bit && (seen & bit)) return -1;
        seen |= bit;
        if (bit == 1) {
            if (equal(value, "COMPLETED")) candidate.state = VF_WIFI_CONNECTED;
            else if (equal(value, "ASSOCIATING") || equal(value, "ASSOCIATED")) candidate.state = VF_WIFI_ASSOCIATING;
            else if (equal(value, "AUTHENTICATING") || equal(value, "4WAY_HANDSHAKE") || equal(value, "GROUP_HANDSHAKE")) candidate.state = VF_WIFI_AUTHENTICATING;
            else if (equal(value, "DISCONNECTED") || equal(value, "INACTIVE")) candidate.state = VF_WIFI_DISCONNECTED;
            else if (equal(value, "SCANNING")) { candidate.state = VF_WIFI_DISCONNECTED; candidate.scan_pending = 1; }
            else if (equal(value, "INTERFACE_DISABLED")) candidate.state = VF_WIFI_OFFLINE;
            else return -1;
        } else if (bit == 2) {
            if (number(value, 0, INT_MAX, &candidate.network_id)) return -1;
        } else if (bit == 4) {
            if (decode_ssid(value, candidate.ssid, &candidate.ssid_length)) return -1;
        } else if (bit == 8 && value.size) {
            if (value.size >= sizeof(candidate.ip)) return -1;
            memcpy(candidate.ip, value.data, value.size); candidate.ip[value.size] = 0;
            uint8_t address[16];
            if (inet_pton(AF_INET, candidate.ip, address) != 1 && inet_pton(AF_INET6, candidate.ip, address) != 1) return -1;
        }
    }
    if (!(seen & 1)) return -1;
    if (candidate.state != VF_WIFI_CONNECTED) candidate.ip[0] = 0;
    *status = candidate;
    return 0;
}
static int starts_event(struct span span, const char *event)
{
    size_t size = strlen(event);
    return span.size >= size && !memcmp(span.data, event, size) && (span.size == size || span.data[size] == ' ' || span.data[size] == '\n');
}
static int event_integer(struct span span, const char *name, int fallback)
{
    size_t size = strlen(name);
    for (size_t i = 0; i + size < span.size; i++) {
        if (i && span.data[i - 1] != ' ' && span.data[i - 1] != '[') continue;
        if (memcmp(span.data + i, name, size) || span.data[i + size] != '=') continue;
        size_t start = i + size + 1, end = start;
        while (end < span.size && span.data[end] != ' ' && span.data[end] != ']' && span.data[end] != '\n') end++;
        int value;
        return number((struct span){span.data + start, end - start}, 0, INT_MAX, &value) ? fallback : value;
    }
    return fallback;
}
int vf_wifi_event(struct vf_wifi_status *status, const char *data, size_t length)
{
    if (!data || !length || length > VF_WPA_REPLY_MAX || memchr(data, 0, length)) return -1;
    struct span event = {data, length};
    if (event.size >= 7 && !memcmp(event.data, "IFNAME=", 7)) {
        const char *space = memchr(event.data, ' ', event.size);
        if (!space || space == event.data + 7) return -1;
        event.size -= (size_t)(space + 1 - event.data); event.data = space + 1;
    }
    if (event.size && event.data[0] == '<') {
        const char *close = memchr(event.data, '>', event.size);
        int priority;
        if (!close || number((struct span){event.data + 1, (size_t)(close - event.data - 1)}, 0, 7, &priority)) return -1;
        event.size -= (size_t)(close + 1 - event.data); event.data = close + 1;
    }
    struct vf_wifi_status candidate = *status;
    if (starts_event(event, "CTRL-EVENT-SCAN-STARTED")) { candidate.scan_pending = 1; candidate.scan_failed = 0; }
    else if (starts_event(event, "CTRL-EVENT-SCAN-RESULTS")) { candidate.scan_pending = 0; candidate.scan_failed = 0; }
    else if (starts_event(event, "CTRL-EVENT-SCAN-FAILED")) { candidate.scan_pending = 0; candidate.scan_failed = 1; }
    else if (starts_event(event, "CTRL-EVENT-CONNECTED")) {
        candidate.state = VF_WIFI_CONNECTED; candidate.network_id = event_integer(event, "id", -1); candidate.reason = 0; candidate.ip[0] = 0;
    } else if (starts_event(event, "CTRL-EVENT-DISCONNECTED")) {
        candidate.state = VF_WIFI_DISCONNECTED; candidate.network_id = -1;
        candidate.reason = event_integer(event, "reason", 0); candidate.ip[0] = 0;
    } else if (starts_event(event, "CTRL-EVENT-ASSOC-REJECT") || starts_event(event, "CTRL-EVENT-AUTH-REJECT") ||
               starts_event(event, "CTRL-EVENT-SSID-TEMP-DISABLED")) {
        candidate.state = VF_WIFI_FAILED; candidate.ip[0] = 0;
        candidate.network_id = event_integer(event, "id", candidate.network_id);
        candidate.reason = event_integer(event, "status_code", 0);
    } else if (starts_event(event, "CTRL-EVENT-TERMINATING")) {
        vf_wifi_status_init(&candidate);
    } else return 0;
    candidate.generation = status->generation + 1;
    *status = candidate;
    return 1;
}
int vf_wifi_parse_scan(struct vf_wifi_scan *scan, const char *data, size_t length)
{
    if (!data || !length || length > VF_WPA_REPLY_MAX || memchr(data, 0, length)) return -1;
    const char *cursor = data, *end = data + length;
    struct span line;
    if (!next_line(&cursor, end, &line) || !equal(line, "bssid / frequency / signal level / flags / ssid")) return -1;
    struct vf_wifi_scan *candidate = calloc(1, sizeof(*candidate));
    if (!candidate) return -1;
    size_t skipped = 0;
    while (next_line(&cursor, end, &line)) {
        if (!line.size) continue;
        struct span fields[5];
        const char *start = line.data;
        for (size_t i = 0; i < 4; i++) {
            const char *tab = memchr(start, '\t', (size_t)(line.data + line.size - start));
            if (!tab) goto skip;
            fields[i] = (struct span){start, (size_t)(tab - start)}; start = tab + 1;
        }
        fields[4] = (struct span){start, (size_t)(line.data + line.size - start)};
        struct vf_wifi_ap ap = {0};
        if (fields[0].size != 17) goto skip;
        for (size_t i = 0; i < 17; i++) if (i % 3 == 2 ? fields[0].data[i] != ':' : hex(fields[0].data[i]) < 0) goto skip;
        memcpy(ap.bssid, fields[0].data, 17);
        if (number(fields[1], 1, 100000, &ap.frequency) || number(fields[2], -200, 100, &ap.signal) ||
            fields[3].size >= sizeof(ap.flags) || decode_ssid(fields[4], ap.ssid, &ap.ssid_length)) goto skip;
        memcpy(ap.flags, fields[3].data, fields[3].size);
        if (candidate->count == VF_WIFI_SCAN_MAX) candidate->truncated = 1;
        else candidate->ap[candidate->count++] = ap;
        continue;
skip:
        /* An access point controls its own line (its flags can exceed the field). An unusable
         * line costs that entry only, never a partial one; the list is reported as incomplete. */
        skipped++; candidate->truncated = 1;
    }
    if (skipped && !candidate->count) goto invalid; /* nothing usable: the reply itself is wrong */
    *scan = *candidate; free(candidate); return 0;
invalid:
    free(candidate); return -1;
}
