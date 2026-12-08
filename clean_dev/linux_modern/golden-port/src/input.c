#include "vfport.h"
#include <linux/input-event-codes.h>
#include <string.h>

/* Golden 0x8001cc94 handles Linux input codes: 0x71 mute, 0x72/73 volume,
 * 0x67/69/6a/6c directions, 0x160 OK, 0xae exit, 0x66 home. The old global
 * callback also performs blocking audio operations; those belong to a backend. */
enum vf_action vf_input_action(unsigned type, unsigned code, int value)
{
    enum vf_action action;
    if (type != EV_KEY || (value != 1 && value != 2)) return VF_NONE;
    switch (code) {
    case KEY_UP: action = VF_UP; break;
    case KEY_DOWN: action = VF_DOWN; break;
    case KEY_LEFT: action = VF_LEFT; break;
    case KEY_RIGHT: action = VF_RIGHT; break;
    case KEY_ENTER: case KEY_OK: action = VF_ENTER; break;
    case KEY_ESC: case KEY_EXIT: case KEY_BACK: action = VF_BACK; break;
    case KEY_HOME: case KEY_HOMEPAGE: action = VF_HOME; break;
    case KEY_MENU: case KEY_EPG: action = VF_MENU; break;
    case KEY_VOLUMEUP: action = VF_VOLUME_UP; break;
    case KEY_VOLUMEDOWN: action = VF_VOLUME_DOWN; break;
    case KEY_MUTE: action = VF_MUTE; break;
    case KEY_POWER: action = VF_POWER; break;
    case KEY_PLAY: case KEY_PAUSE: case KEY_PLAYPAUSE: action = VF_PLAY_PAUSE; break;
    case KEY_STOP: action = VF_STOP; break;
    case KEY_NEXTSONG: action = VF_NEXT; break;
    case KEY_PREVIOUSSONG: action = VF_PREVIOUS; break;
    default: return VF_NONE;
    }
    if (value == 2 && action != VF_UP && action != VF_DOWN && action != VF_LEFT &&
        action != VF_RIGHT && action != VF_VOLUME_UP && action != VF_VOLUME_DOWN) return VF_NONE;
    return action;
}

enum vf_action vf_input_name(const char *name)
{
    static const char *const names[] = { "none", "up", "down", "left", "right", "enter", "back",
        "home", "menu", "volume-up", "volume-down", "mute", "power", "play", "stop", "next", "previous" };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!strcmp(name, names[i])) return (enum vf_action)i;
    return VF_NONE;
}
