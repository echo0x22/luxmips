#include "vfnet.h"
#include <assert.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    char error[160];
    struct vf_wpa *control = vf_wpa_open(argv[1], 100, error, sizeof(error));
    assert(control);
    assert(vf_wpa_status(control) < 0);
    assert(!vf_wpa_status(control));
    assert(vf_wpa_state(control)->state == VF_WIFI_CONNECTED);
    assert(vf_wpa_state(control)->network_id == 9);
    vf_wpa_close(control);
    puts("timeout epoch: stale response cannot satisfy next request");
    return 0;
}
