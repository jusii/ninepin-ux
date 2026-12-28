/**
 * this file is part of ninepin-ux; released under the terms of the Eclipse
 * Public License 2.0 (EPL-2.0), https://spdx.org/licenses/EPL-2.0
 *
 * the settings by name, as text: what the management api reads and writes
 * (manage.h) and what a settings file holds.
 *
 *     ninepin-ux settings
 *     mode=amiga                  a choice by the page's word for it (or its
 *     amiga_port1=mouse           number); names as the page's fields
 *     device_name=ninepint
 *     wifi_ssid=home
 *     type_text=off
 *     type_layout_amiga=US
 *     combo=l1 fire1 key=space    as in a pad profile; one line and they are
 *                                 all replaced
 *     kb_remap=capslock 0x63      a pc key to an amiga key code (or off)
 *     ak_remap=0x5f f12           an amiga key code to a pc key (or off)
 *
 *     ninepin-ux pad profile      and the pad profiles, each as its own file
 *     name=...
 *
 * what a line leaves out stays as the board has it. passwords and the api key
 * are never written; wifi_password and page_password can be set.
 */

#ifndef _SETTINGS_TEXT_H
#define _SETTINGS_TEXT_H

#include <stdbool.h>
#include <stddef.h>

#include "profiles.h"
#include "settings.h"

#define SETTINGS_TEXT_HEAD  "ninepin-ux settings"

// who is setting, and so what may be set
#define SETTINGS_TEXT_FILE      0x01u   // a settings file: the network switches stay the board's
#define SETTINGS_TEXT_IDENTITY  0x02u   // a file's device name and wi-fi network count too

typedef struct {
    settings_t settings;                // the board's, with what was set
    unsigned flags;
    bool combos_seen, kb_remaps_seen, ak_remaps_seen;
    unsigned combos, kb_remaps, ak_remaps;
    bool wifi_set;                      // the wi-fi mode, network or password was named
    char page_password[SETTINGS_PAGE_PASSWORD_LEN];
    bool page_password_set;
    unsigned skipped;                   // lines left to the board (SETTINGS_TEXT_FILE)
    profile_t profiles[PROFILES_MAX];
    unsigned profile_count;
} settings_text_t;

/**
 * @brief Start from the settings in effect.
 */
void settings_text_begin(settings_text_t *t, settings_t const *current, unsigned flags);

/**
 * @brief One name and its value (the value may be taken apart in place).
 *
 * @return false, with error filled in, if there is no such name or value, or
 *         it may not be set this way
 */
bool settings_text_set(settings_text_t *t, char const *name, char *value, char *error, size_t error_size);

/**
 * @brief A settings file (lf or cr lf lines, not nul terminated), profiles
 *        and all.
 *
 * @return false, with error filled in and nothing to be used
 */
bool settings_text_read(settings_text_t *t, char const *text, size_t length, char *error, size_t error_size);

/**
 * @brief Everything was set: check that it goes together.
 */
bool settings_text_end(settings_text_t *t, char *error, size_t error_size);

/**
 * @brief The settings as a file, and the pad profiles after them.
 *
 * @param title     a comment for its second line (the board's name), or NULL
 * @return its length, 0 if it did not fit
 */
size_t settings_text_write(char *out, size_t size, settings_t const *settings, char const *title);

/**
 * @brief The settings as the members of a json object (no braces).
 *
 * @return its length, 0 if it did not fit
 */
size_t settings_text_json(char *out, size_t size, settings_t const *settings);

/**
 * @brief Text as a json string's inside: quotes, backslashes and control
 *        characters escaped.
 *
 * @return its length (cut short if it did not fit)
 */
size_t settings_text_escape(char *out, size_t size, char const *text);

#endif // _SETTINGS_TEXT_H
