/* SPDX-License-Identifier: GPL-2.0-only */
/* The Wi-Fi worker (wifi.c): each *_start() hands one job to its thread (1 = started, 0 =
 * busy or refused); the menu polls wifi_collect(), which publishes the finished result. */
#ifndef LUXMENU_WIFI_H
#define LUXMENU_WIFI_H
#include <stdint.h>
#include "vfnet.h"
enum wifi_job { WIFI_IDLE, WIFI_SCAN, WIFI_JOIN, WIFI_FORGET, WIFI_DISCONNECT };
enum { WIFI_OTHER = 3 };
struct wifi_network {
	unsigned char ssid[32];
	char name[129];
	int length, security, signal, saved_id, connected;
};
struct wifi_list {
	struct wifi_network ap[VF_WIFI_SCAN_MAX];
	int n;
};
/* Only the menu thread reads these. The worker publishes a complete result in wifi_collect(). */
extern struct wifi_list wifi_list;
extern enum wifi_job wifi_busy;
extern char wifi_message[256];	/* the last Wi-Fi notice, in the current language */
extern int wifi_message_warn;	/* 1: it says something failed */
extern char wifi_target_name[64];
extern uint32_t wifi_last_scan_ms;
int wifi_scan_start(void);
int wifi_join_start(int index, const char *password, int replace_saved);
int wifi_forget_start(int index);
int wifi_disconnect_start(void);
void wifi_cancel(void);
int wifi_collect(void);
#endif
