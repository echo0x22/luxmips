/* SPDX-License-Identifier: MIT */
/* One embedded Avahi server on wlan0 per process (see announcement.h). A name collision or server
 * failure ends the process with SIGTERM, so its supervisor sees the publication fail. */
#include "announcement.h"
#include <avahi-common/defs.h>
#include <avahi-common/error.h>
#include <avahi-common/malloc.h>
#include <avahi-common/strlst.h>
#include <avahi-common/thread-watch.h>
#include <avahi-core/core.h>
#include <avahi-core/publish.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static AvahiThreadedPoll *loop;
static AvahiServer *server;
static int running;

static void server_state(AvahiServer *s, AvahiServerState state, void *userdata)
{
    (void)userdata;
    if (state == AVAHI_SERVER_COLLISION || state == AVAHI_SERVER_FAILURE) {
        fprintf(stderr, "AirPlay mDNS host registration failed (%d): %s\n",
                state, avahi_strerror(avahi_server_errno(s)));
        kill(getpid(), SIGTERM);
    }
}

static void group_state(AvahiServer *s, AvahiSEntryGroup *g, AvahiEntryGroupState state, void *userdata)
{
    (void)g;
    (void)userdata;
    if (state == AVAHI_ENTRY_GROUP_COLLISION || state == AVAHI_ENTRY_GROUP_FAILURE) {
        fprintf(stderr, "AirPlay mDNS service registration failed (%d): %s\n",
                state, avahi_strerror(avahi_server_errno(s)));
        kill(getpid(), SIGTERM);
    }
}

void announce_stop(void)
{
    if (running)
        avahi_threaded_poll_stop(loop);
    /* avahi_server_free withdraws the records and flushes interface goodbyes. */
    if (server)
        avahi_server_free(server);
    if (loop)
        avahi_threaded_poll_free(loop);
    server = NULL;
    loop = NULL;
    running = 0;
}

int announce_start(const char *instance, const char *type, const char *host, uint16_t port,
                   const char **txt, const char *address, unsigned ifindex)
{
    AvahiServerConfig cfg;
    AvahiAddress fixed;
    AvahiIfIndex iface = ifindex ? (AvahiIfIndex)ifindex : AVAHI_IF_UNSPEC;
    if (address && (!ifindex || !avahi_address_parse(address, AVAHI_PROTO_INET, &fixed)))
        return -1;
    loop = avahi_threaded_poll_new();
    if (!loop)
        return -1;
    avahi_server_config_init(&cfg);
    avahi_free(cfg.host_name);
    cfg.host_name = avahi_strdup(host);
    cfg.allow_interfaces = avahi_string_list_new("wlan0", NULL);
    cfg.use_ipv6 = cfg.publish_aaaa_on_ipv4 = 0;
    cfg.publish_hinfo = cfg.publish_workstation = cfg.publish_domain = cfg.add_service_cookie = 0;
    cfg.enable_wide_area = cfg.enable_reflector = cfg.disallow_other_stacks = 0;
    cfg.publish_addresses = !address;
    int error = AVAHI_ERR_NO_MEMORY;
    if (cfg.host_name && cfg.allow_interfaces)
        server = avahi_server_new(avahi_threaded_poll_get(loop), &cfg, server_state, NULL, &error);
    avahi_server_config_free(&cfg);
    if (!server)
        goto fail;

    AvahiSEntryGroup *group = avahi_s_entry_group_new(server, group_state, NULL);
    if (!group) {
        error = avahi_server_errno(server);
        goto fail;
    }
    const char *fqdn = avahi_server_get_host_name_fqdn(server);
    if (address) {
        error = avahi_server_add_address(server, group, iface, AVAHI_PROTO_INET,
                                         AVAHI_PUBLISH_NO_REVERSE, fqdn, &fixed);
        if (error < 0)
            goto fail;
    }
    AvahiStringList *props = avahi_string_list_new_from_array(txt, -1);
    if (!props) {
        error = AVAHI_ERR_NO_MEMORY;
        goto fail;
    }
    error = avahi_server_add_service_strlst(server, group, iface, AVAHI_PROTO_INET, 0,
                                            instance, type, "local", fqdn, port, props);
    avahi_string_list_free(props);
    if (error < 0 || (error = avahi_s_entry_group_commit(group)) < 0)
        goto fail;
    if (avahi_threaded_poll_start(loop) < 0) {
        error = AVAHI_ERR_FAILURE;
        goto fail;
    }
    running = 1;
    return 0;
fail:
    fprintf(stderr, "AirPlay mDNS: %s\n", avahi_strerror(error));
    announce_stop();
    return -1;
}
