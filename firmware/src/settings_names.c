/**
 * this file is part of amigahid-pico, (c) 2021 just nine <nine@aphlor.org>
 * please locate the full source at https://github.com/borb/amigahid-pico
 *
 * released under the terms of the Eclipse Public License 2.0 (EPL-2.0).
 * please find the complete license text at https://spdx.org/licenses/EPL-2.0
 *
 * the names of the settings' values; see settings_names.h. the counts are
 * checked against settings.h, so a value added there needs its name here.
 */

#include "settings_names.h"

#include <stddef.h>

#include "settings.h"

#define NAMES(id, expected, ...) \
    static char const *const id##_list[] = { __VA_ARGS__ }; \
    _Static_assert(sizeof(id##_list) / sizeof(id##_list[0]) == (expected), #id " does not match settings.h"); \
    const settings_names_t settings_names_##id = { id##_list, (uint8_t)(expected) }

NAMES(mode,         SETTINGS_MODE_COUNT,        "amiga", "c64", "usb");
NAMES(amiga_port,   SETTINGS_AMIGA_PORT_COUNT,  "mouse", "joystick", "cd32 pad", "off");
NAMES(c64_port,     SETTINGS_C64_PORT_COUNT,    "joystick", "1351 mouse", "off", "paddles");
NAMES(no_yes,       2,                          "no", "yes");
NAMES(off_on,       2,                          "off", "on");
NAMES(deadzone,     SETTINGS_DEADZONE_COUNT,    "25%", "50%", "75%");
NAMES(directions,   SETTINGS_PAD_DIR_COUNT,     "d-pad + stick", "d-pad", "stick");
NAMES(triangle,     SETTINGS_PAD_TRIANGLE_COUNT, "up (jump)", "autofire", "off");
NAMES(autofire,     SETTINGS_PAD_AUTOFIRE_COUNT, "5 a second", "8 a second", "10 a second", "15 a second", "20 a second");
NAMES(pad_names,    SETTINGS_PAD_NAMES_COUNT,   "automatic", "PlayStation", "Xbox", "Switch", "numbers");
NAMES(type_layout,  SETTINGS_TYPE_LAYOUT_COUNT, "US", "UK", "Finnish / Swedish", "German", "French");
NAMES(wheel_dir,    2,                          "normal", "reversed");
NAMES(page_open,    2,                          "asked for", "off");
NAMES(mouse_speed,  SETTINGS_MOUSE_SPEED_COUNT, "300 us", "200 us", "150 us", "100 us");
NAMES(display,      SETTINGS_DISPLAY_COUNT,     "status", "hid diag", "mouse diag", "off");
NAMES(watchdog,     SETTINGS_WATCHDOG_COUNT,    "off", "2 s", "5 s");
NAMES(bt_pairing,   SETTINGS_BT_PAIRING_COUNT,  "automatic", "paired only");
NAMES(wifi,         SETTINGS_WIFI_COUNT,        "off", "access point", "join network");
NAMES(net_screen,   SETTINGS_NET_SCREEN_COUNT,  "640x256", "640x512", "640x200", "640x400",
                                                "800x600", "1024x768", "1280x1024", "1920x1080");
NAMES(net_scale,    SETTINGS_NET_SCALE_COUNT,   "50%", "75%", "100%", "150%", "200%");
NAMES(kb_preset,    SETTINGS_KB_PRESET_COUNT,   "original", "Y<->Z", "A<->Q W<->Z");
NAMES(kb_help,      SETTINGS_KB_HELP_COUNT,     "insert", "home", "page up", "F11", "none");
NAMES(kb_delete,    SETTINGS_KB_DELETE_COUNT,   "delete", "backspace", "none");
NAMES(kb_iso,       SETTINGS_KB_ISO_COUNT,      "backslash", "amiga iso key");
NAMES(ak_parens,    SETTINGS_AK_PARENS_COUNT,   "keypad keys", "US/UK", "Nordic/DE", "French");
NAMES(ak_cad,       2,                          "nothing", "ctrl-alt-del");

//--------------------------------------------------------------------+
// the choices, in page order
//--------------------------------------------------------------------+

#define CHOICE(group, key, label, field, names) \
    { group, key, label, offsetof(settings_t, field), &settings_names_##names }

const settings_choice_t settings_choices[] = {
    CHOICE("Mode", "mode", "Mode", mode, mode),
    CHOICE("Ports in Amiga mode", "amiga_port1", "Port 1", amiga_port[0], amiga_port),
    CHOICE(NULL, "amiga_port2", "Port 2", amiga_port[1], amiga_port),
    CHOICE("Ports in C64 mode", "c64_port1", "Port 1", c64_port[0], c64_port),
    CHOICE(NULL, "c64_port2", "Port 2", c64_port[1], c64_port),
    CHOICE("Pads", "pad_swap", "Swap players", pad_swap, no_yes),
    CHOICE(NULL, "pad_merge", "Merge all pads", pad_merge, no_yes),
    CHOICE(NULL, "pad_directions", "Pad directions", pad_directions, directions),
    CHOICE(NULL, "pad_deadzone", "Stick deadzone", pad_deadzone, deadzone),
    CHOICE(NULL, "pad_triangle", "Triangle button", pad_triangle, triangle),
    CHOICE(NULL, "pad_autofire", "Autofire rate", pad_autofire, autofire),
    CHOICE(NULL, "pad_touchpad", "Touchpad mouse", pad_touchpad, off_on),
    CHOICE(NULL, "pad_names", "Pad names", pad_names, pad_names),
    CHOICE("Mouse", "wheel_enabled", "Mouse wheel", wheel_enabled, off_on),
    CHOICE(NULL, "wheel_reverse", "Wheel direction", wheel_reverse, wheel_dir),
    CHOICE(NULL, "mouse_speed", "Mouse speed", mouse_speed, mouse_speed),
    CHOICE("PC keyboard to the Amiga", "kb_preset", "Keyboard preset", kb_preset, kb_preset),
    CHOICE(NULL, "kb_help", "Help key", kb_help, kb_help),
    CHOICE(NULL, "kb_delete", "Del key", kb_delete, kb_delete),
    CHOICE(NULL, "kb_iso", "ISO key", kb_iso, kb_iso),
    CHOICE("Amiga keyboard to USB", "ak_parens", "Numpad ( )", ak_parens, ak_parens),
    CHOICE(NULL, "ak_cad", "Ctrl-Amiga-Amiga", ak_cad, ak_cad),
    CHOICE("Bluetooth", "bt_enabled", "Bluetooth", bt_enabled, off_on),
    CHOICE(NULL, "bt_pairing", "Pairing", bt_pairing, bt_pairing),
    CHOICE("Board", "display", "Display", display, display),
    CHOICE(NULL, "watchdog", "Watchdog", watchdog, watchdog),
    CHOICE(NULL, "ota_needs_boot", "Updates need a BOOT press", ota_needs_boot, no_yes),
    CHOICE("Wi-Fi", "wifi_mode", "Wi-Fi", wifi_mode, wifi),
    CHOICE("Network control", "net_control", "Network control", net_control, off_on),
    CHOICE(NULL, "net_screen", "Target screen (DE9 mouse)", net_screen, net_screen),
    CHOICE(NULL, "net_scale", "Mouse counts per pixel", net_scale, net_scale),
};

const unsigned settings_choice_count = sizeof(settings_choices) / sizeof(settings_choices[0]);
