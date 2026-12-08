#include "vfnet.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int event(struct vf_wifi_status *s, const char *text) { return vf_wifi_event(s, text, strlen(text)); }
int main(void)
{
    struct vf_wifi_status status;
    vf_wifi_status_init(&status);
    const char *reply = "wpa_state=COMPLETED\nid=7\nssid=A\\x00B\\\\C\nip_address=192.0.2.9\n";
    assert(!vf_wifi_parse_status(&status, reply, strlen(reply)));
    assert(status.state == VF_WIFI_CONNECTED && status.network_id == 7);
    assert(status.ssid_length == 5 && status.ssid[1] == 0 && status.ssid[3] == '\\');
    struct vf_wifi_status previous = status;
    const char *bad = "wpa_state=COMPLETED\nwpa_state=DISCONNECTED\n";
    assert(vf_wifi_parse_status(&status, bad, strlen(bad)) < 0 && !memcmp(&status, &previous, sizeof(status)));
    assert(event(&status, "IFNAME=wlan0 <3>CTRL-EVENT-SCAN-STARTED ") == 1);
    assert(status.state == VF_WIFI_CONNECTED && status.scan_pending);
    assert(event(&status, "<3>CTRL-EVENT-SCAN-RESULTS ") == 1 && !status.scan_pending);
    assert(event(&status, "<3>CTRL-EVENT-DISCONNECTED bssid=00:11:22:33:44:55 reason=4 locally_generated=0") == 1);
    assert(status.state == VF_WIFI_DISCONNECTED && !*status.ip && status.reason == 4);
    assert(event(&status, "<3>CTRL-EVENT-CONNECTED - Connection to 00:11:22:33:44:55 completed [id=3 id_str=]") == 1);
    assert(status.state == VF_WIFI_CONNECTED && status.network_id == 3);
    assert(event(&status, "<3>CTRL-EVENT-CONNECTED-extra") == 0);
    assert(event(&status, "<3>CTRL-EVENT-SSID-TEMP-DISABLED id=3 reason=WRONG_KEY") == 1);
    assert(status.state == VF_WIFI_FAILED);
    assert(event(&status, "<3>CTRL-EVENT-TERMINATING - signal 15 received") == 1 && status.state == VF_WIFI_OFFLINE);
    assert(event(&status, "<bad>CTRL-EVENT-CONNECTED") < 0);
    const char *aps = "bssid / frequency / signal level / flags / ssid\n"
                      "00:11:22:33:44:55\t2412\t-42\t[WPA2-PSK-CCMP][ESS]\tA\\x00B\n"
                      "aa:bb:cc:dd:ee:ff\t5180\t-70\t[ESS]\t\n";
    struct vf_wifi_scan scan;
    assert(!vf_wifi_parse_scan(&scan, aps, strlen(aps)) && scan.count == 2);
    assert(scan.ap[0].ssid_length == 3 && scan.ap[0].ssid[1] == 0);
    assert(scan.ap[1].ssid_length == 0 && scan.ap[1].frequency == 5180);
    assert(vf_wifi_parse_scan(&scan, "FAIL\n", 5) < 0);
    /* One access point with oversized flags, a damaged address or a damaged SSID loses its own
     * entry; its neighbours stay and the list is marked incomplete. */
    char mixed[1024], flags[201];
    memset(flags, 'F', sizeof(flags) - 1); flags[0] = '['; flags[sizeof(flags) - 2] = ']'; flags[sizeof(flags) - 1] = 0;
    int size = snprintf(mixed, sizeof(mixed), "bssid / frequency / signal level / flags / ssid\n"
                        "00:11:22:33:44:55\t2412\t-42\t[WPA2-PSK-CCMP][ESS]\tFirst\n"
                        "02:00:00:00:00:01\t2437\t-30\t%s\tHostile\n"
                        "0g:00:00:00:00:02\t2437\t-30\t[ESS]\tBadAddress\n"
                        "02:00:00:00:00:03\t2437\t-30\t[ESS]\tBad\\xZZ\n"
                        "02:00:00:00:00:04\t2437\t[ESS]\tMissingField\n"
                        "aa:bb:cc:dd:ee:ff\t5180\t-70\t[ESS]\tLast\n", flags);
    assert(size > 0 && (size_t)size < sizeof(mixed));
    assert(!vf_wifi_parse_scan(&scan, mixed, (size_t)size) && scan.count == 2 && scan.truncated);
    assert(!strcmp(scan.ap[0].bssid, "00:11:22:33:44:55") && scan.ap[0].ssid_length == 5 && !memcmp(scan.ap[0].ssid, "First", 5));
    assert(!strcmp(scan.ap[1].bssid, "aa:bb:cc:dd:ee:ff") && scan.ap[1].frequency == 5180 && !memcmp(scan.ap[1].ssid, "Last", 4));
    flags[159] = 0; flags[158] = ']'; /* the longest flags the field holds */
    size = snprintf(mixed, sizeof(mixed), "bssid / frequency / signal level / flags / ssid\n"
                    "02:00:00:00:00:01\t2437\t-30\t%s\tFits\n", flags);
    assert(!vf_wifi_parse_scan(&scan, mixed, (size_t)size) && scan.count == 1 && !scan.truncated && strlen(scan.ap[0].flags) == 159);
    struct vf_wifi_scan before = scan;
    const char *useless = "bssid / frequency / signal level / flags / ssid\nnot a scan line\n";
    assert(vf_wifi_parse_scan(&scan, useless, strlen(useless)) < 0 && !memcmp(&scan, &before, sizeof(scan)));
    puts("network state: atomic status, binary SSIDs, scan while connected, events and malformed input passed");
    return 0;
}
