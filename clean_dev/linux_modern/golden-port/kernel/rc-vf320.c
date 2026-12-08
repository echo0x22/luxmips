// SPDX-License-Identifier: GPL-2.0-or-later
/* VF320 NEC address 0x01 map, preserved from the project's earlier remote
 * capture in canonical SDK rc-hcdemo.c; not remeasured during this port. */
#include <linux/module.h>
#include <media/rc-map.h>

static struct rc_map_table vf320_keys[] = {
	{ 0x140, KEY_POWER },
	{ 0x116, KEY_UP },
	{ 0x11a, KEY_DOWN },
	{ 0x151, KEY_LEFT },
	{ 0x150, KEY_RIGHT },
	{ 0x113, KEY_OK },
	{ 0x110, KEY_MENU },
	{ 0x118, KEY_HOME },
	{ 0x115, KEY_PLAY },
	{ 0x119, KEY_EXIT },
	{ 0x14c, KEY_VOLUMEDOWN },
	{ 0x111, KEY_VOLUMEUP },
	{ 0x141, KEY_MUTE },
};

static struct rc_map_list vf320_map = {
	.map = {
		.scan = vf320_keys,
		.size = ARRAY_SIZE(vf320_keys),
		.rc_proto = RC_PROTO_NEC,
		.name = "rc-vf320",
	},
};

static int __init vf320_map_init(void) { return rc_map_register(&vf320_map); }
static void __exit vf320_map_exit(void) { rc_map_unregister(&vf320_map); }
module_init(vf320_map_init);
module_exit(vf320_map_exit);
MODULE_DESCRIPTION("VF320 projector NEC remote key map");
MODULE_LICENSE("GPL");
