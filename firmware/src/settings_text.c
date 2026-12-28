/**
 * this file is part of ninepin-ux; released under the terms of the Eclipse
 * Public License 2.0 (EPL-2.0), https://spdx.org/licenses/EPL-2.0
 *
 * the settings by name, as text; see settings_text.h.
 */

#include "settings_text.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "keyboard_map.h"
#include "profile_text.h"
#include "settings_names.h"
#include "web_auth.h"
#include "web_page.h"

static char const *const modes[SETTINGS_MODE_COUNT] = { "amiga", "c64", "usb" };

typedef struct {
    char *out;
    size_t size, length;
    bool full;
} writer_t;

static void put(writer_t *w, char const *format, ...) __attribute__((format(printf, 2, 3)));

static void put(writer_t *w, char const *format, ...)
{
    va_list args;
    int n;

    if (w->full)
        return;
    va_start(args, format);
    n = vsnprintf(w->out + w->length, w->size - w->length, format, args);
    va_end(args);
    if ((n < 0) || ((size_t)n >= w->size - w->length))
        w->full = true;
    else
        w->length += (size_t)n;
}

size_t settings_text_escape(char *out, size_t size, char const *text)
{
    size_t n = 0;

    if (!size)
        return 0;
    for (; *text && (n + 7 < size); text++) {
        unsigned char c = (unsigned char)*text;

        if ((c == '"') || (c == '\\')) {
            out[n++] = '\\';
            out[n++] = (char)c;
        } else if (c == '\n') {
            out[n++] = '\\';
            out[n++] = 'n';
        } else if (c == '\r') {
            // left out: the line ends are \n
        } else if (c == '\t') {
            out[n++] = '\\';
            out[n++] = 't';
        } else if (c < 0x20) {
            n += (size_t)snprintf(out + n, 7, "\\u%04x", c);
        } else {
            out[n++] = (char)c;
        }
    }
    out[n] = 0;
    return n;
}

static void put_string(writer_t *w, char const *text)
{
    char escaped[160];

    settings_text_escape(escaped, sizeof(escaped), text);
    put(w, "\"%s\"", escaped);
}

static bool fail(char *error, size_t size, char const *format, ...) __attribute__((format(printf, 3, 4)));

static bool fail(char *error, size_t size, char const *format, ...)
{
    va_list args;

    va_start(args, format);
    vsnprintf(error, size, format, args);
    va_end(args);
    return false;
}

//--------------------------------------------------------------------+
// values
//--------------------------------------------------------------------+

static int lookup(char const *word, char const *const *list, unsigned count)
{
    for (unsigned i = 0; i < count; i++)
        if (strcasecmp(word, list[i]) == 0)
            return (int)i;
    return -1;
}

/**
 * @return a choice's value by its name or number, -1 if there is none
 */
static int choice_value(settings_names_t const *names, char const *value)
{
    int found = lookup(value, names->names, names->count);
    char *end;
    unsigned long number;

    if (found >= 0)
        return found;
    if (!isdigit((unsigned char)value[0]))
        return -1;
    number = strtoul(value, &end, 10);
    return (!*end && (number < names->count)) ? (int)number : -1;
}

static int on_off(char const *value)
{
    static char const *const off[] = { "off", "no", "0", "false" };
    static char const *const on[] = { "on", "yes", "1", "true" };

    if (lookup(value, off, 4) >= 0)
        return 0;
    return (lookup(value, on, 4) >= 0) ? 1 : -1;
}

/**
 * an amiga key code: 0xNN, a plain number, or (as a target) off
 */
static int amiga_code(char const *word, bool may_be_off)
{
    char *end;
    unsigned long number;

    if (may_be_off && (strcasecmp(word, "off") == 0))
        return KEYBOARD_MAP_DISABLED;
    if (!isdigit((unsigned char)word[0]))
        return -1;
    number = strtoul(word, &end, 0);
    return (!*end && (number <= 0x7f)) ? (int)number : -1;
}

static int hid_key(char const *word, bool may_be_off)
{
    int usage;

    if (may_be_off && (strcasecmp(word, "off") == 0))
        return KEYBOARD_MAP_DISABLED;
    usage = web_page_key_usage(word);
    return (usage > 0) ? usage : -1;
}

static bool read_remap(char *value, bool from_amiga, settings_remap_t *remap)
{
    char *save = NULL;
    char *first = strtok_r(value, " \t", &save);
    char *second = first ? strtok_r(NULL, " \t", &save) : NULL;
    int source, target;

    if (!second || strtok_r(NULL, " \t", &save))
        return false;
    if (from_amiga) {
        source = amiga_code(first, false);
        target = hid_key(second, true);
        // an amiga source is stored one up: 0 is the unused slot
        if (source >= 0)
            source++;
    } else {
        source = hid_key(first, false);
        target = amiga_code(second, true);
    }
    if ((source <= 0) || (target < 0))
        return false;
    remap->source = (uint8_t)source;
    remap->target = (uint8_t)target;
    return true;
}

static void write_remap(settings_remap_t const *remap, bool from_amiga, char *out, size_t size)
{
    char key[8];

    if (from_amiga) {
        if (remap->target == KEYBOARD_MAP_DISABLED)
            snprintf(out, size, "0x%02x off", remap->source - 1);
        else
            snprintf(out, size, "0x%02x %s", remap->source - 1, web_page_key_name(remap->target, key));
    } else {
        if (remap->target == KEYBOARD_MAP_DISABLED)
            snprintf(out, size, "%s off", web_page_key_name(remap->source, key));
        else
            snprintf(out, size, "%s 0x%02x", web_page_key_name(remap->source, key), remap->target);
    }
}

//--------------------------------------------------------------------+
// setting
//--------------------------------------------------------------------+

void settings_text_begin(settings_text_t *t, settings_t const *current, unsigned flags)
{
    memset(t, 0, sizeof(*t));
    t->settings = *current;
    t->flags = flags;
}

bool settings_text_set(settings_text_t *t, char const *name, char *value, char *error, size_t error_size)
{
    settings_t *s = &t->settings;
    bool file = (t->flags & SETTINGS_TEXT_FILE) != 0;
    bool identity = !file || ((t->flags & SETTINGS_TEXT_IDENTITY) != 0);
    int found;

    // the board's own: never from the network
    if ((strcasecmp(name, "net_manage") == 0) || (strcasecmp(name, "api_key") == 0)) {
        if (file) {
            t->skipped++;
            return true;
        }
        return fail(error, error_size, "%s is set on the board or its page only", name);
    }

    if (strcasecmp(name, "device_name") == 0) {
        if (!identity) {
            t->skipped++;
            return true;
        }
        for (char *c = value; *c; c++)
            *c = (char)tolower((unsigned char)*c);
        if (!settings_device_name_ok(value))
            return fail(error, error_size, "a device name has up to 15 letters, digits and -, and no - at either end");
        memset(s->device_name, 0, sizeof(s->device_name));
        strcpy(s->device_name, value);
        return true;
    }
    if (strcasecmp(name, "wifi_ssid") == 0) {
        if (!identity) {
            t->skipped++;
            return true;
        }
        if (strlen(value) >= sizeof(s->wifi_ssid))
            return fail(error, error_size, "a network name has up to 32 characters");
        memset(s->wifi_ssid, 0, sizeof(s->wifi_ssid));
        strcpy(s->wifi_ssid, value);
        t->wifi_set = true;
        return true;
    }
    if (strcasecmp(name, "wifi_password") == 0) {
        size_t length = strlen(value);

        if (!identity) {
            t->skipped++;
            return true;
        }
        // empty: an open network
        if (length && ((length < 8) || (length >= sizeof(s->wifi_password))))
            return fail(error, error_size, "a wi-fi password has 8 to 63 characters (empty: an open network)");
        memset(s->wifi_password, 0, sizeof(s->wifi_password));
        strcpy(s->wifi_password, value);
        t->wifi_set = true;
        return true;
    }
    if (strcasecmp(name, "page_password") == 0) {
        char const *fault = web_auth_password_fault(value);

        if (file) {
            t->skipped++;
            return true;
        }
        if (fault)
            return fail(error, error_size, "%s", fault);
        snprintf(t->page_password, sizeof(t->page_password), "%s", value);
        t->page_password_set = true;
        return true;
    }
    if (strcasecmp(name, "page_password_asked") == 0) {
        if ((found = on_off(value)) < 0)
            return fail(error, error_size, "page_password_asked is yes or no");
        // a file does not open the page to the network
        if (file && !found) {
            t->skipped++;
            return true;
        }
        s->page_open = found ? 0 : 1;
        return true;
    }
    if (strcasecmp(name, "type_text") == 0) {
        if ((found = on_off(value)) < 0)
            return fail(error, error_size, "type_text is off or on");
        if (file && found && !settings_type_enabled(s)) {
            t->skipped++;
            return true;
        }
        settings_type_set(s, found != 0, s->mode, settings_type_layout(s, s->mode));
        return true;
    }
    if (strncasecmp(name, "type_layout_", 12) == 0) {
        int mode = lookup(name + 12, modes, SETTINGS_MODE_COUNT);

        found = choice_value(&settings_names_type_layout, value);
        if ((mode < 0) || (found < 0))
            return fail(error, error_size, "%s: no such layout", name);
        settings_type_set(s, settings_type_enabled(s), (uint8_t)mode, (uint8_t)found);
        return true;
    }
    if (strcasecmp(name, "combo") == 0) {
        if (!t->combos_seen) {
            // the first one named: they are given whole
            memset(s->pad_combo, 0, sizeof(s->pad_combo));
            t->combos_seen = true;
        }
        if (!*value || (strcasecmp(value, "none") == 0))
            return true;
        if (t->combos >= SETTINGS_PAD_COMBOS)
            return fail(error, error_size, "more combos than the board holds (%u)", SETTINGS_PAD_COMBOS);
        if (!profile_text_combo_read(value, &s->pad_combo[t->combos]))
            return fail(error, error_size, "combo: no such button, output or key");
        t->combos++;
        return true;
    }
    if ((strcasecmp(name, "kb_remap") == 0) || (strcasecmp(name, "ak_remap") == 0)) {
        bool from_amiga = tolower((unsigned char)name[0]) == 'a';
        settings_remap_t *remap = from_amiga ? s->ak_remap : s->kb_remap;
        bool *seen = from_amiga ? &t->ak_remaps_seen : &t->kb_remaps_seen;
        unsigned *count = from_amiga ? &t->ak_remaps : &t->kb_remaps;

        if (!*seen) {
            memset(remap, 0, SETTINGS_REMAP_SLOTS * sizeof(*remap));
            *seen = true;
        }
        if (!*value || (strcasecmp(value, "none") == 0))
            return true;
        if (*count >= SETTINGS_REMAP_SLOTS)
            return fail(error, error_size, "more remaps than the board holds (%u)", SETTINGS_REMAP_SLOTS);
        if (!read_remap(value, from_amiga, &remap[*count]))
            return fail(error, error_size, from_amiga ? "ak_remap is an amiga key code (0x00..0x7f), then a pc key or off"
                : "kb_remap is a pc key, then an amiga key code (0x00..0x7f) or off");
        (*count)++;
        return true;
    }

    for (unsigned i = 0; i < settings_choice_count; i++) {
        settings_choice_t const *c = &settings_choices[i];
        uint8_t *field = (uint8_t *)s + c->offset;

        if (strcasecmp(name, c->key) != 0)
            continue;
        if ((found = choice_value(c->names, value)) < 0)
            return fail(error, error_size, "%s: no such value", c->key);

        // a board that asks for a BOOT press goes on asking, unless someone
        // at the board or its page says otherwise
        if ((c->offset == offsetof(settings_t, ota_needs_boot)) && !found && *field) {
            if (file) {
                t->skipped++;
                return true;
            }
            return fail(error, error_size, "ota_needs_boot is switched off on the board or its page only");
        }
        if (file && (c->offset == offsetof(settings_t, net_control)) && (*field != (uint8_t)found)) {
            t->skipped++;
            return true;
        }
        if (c->offset == offsetof(settings_t, wifi_mode)) {
            if (!identity) {
                t->skipped++;
                return true;
            }
            t->wifi_set = true;
        }
        *field = (uint8_t)found;
        return true;
    }

    return fail(error, error_size, "%.24s: no such setting", name);
}

bool settings_text_end(settings_text_t *t, char *error, size_t error_size)
{
    if (!settings_valid(&t->settings))
        return fail(error, error_size, "those settings do not go together (the same key remapped twice?)");
    return true;
}

bool settings_text_read(settings_text_t *t, char const *text, size_t length, char *error, size_t error_size)
{
    unsigned line_number = 0;
    bool headed = false;
    size_t at = 0;

    if ((length >= 3) && (memcmp(text, "\xef\xbb\xbf", 3) == 0))
        at = 3;

    while (at < length) {
        char line[128], why[96];
        size_t start = at, end = at, used;
        char *value;

        while ((end < length) && (text[end] != '\n'))
            end++;
        used = end - at;
        line_number++;
        at = end + 1;
        if (used >= sizeof(line))
            return fail(error, error_size, "Line %u: too long.", line_number);
        memcpy(line, text + start, used);
        while (used && ((line[used - 1] == '\r') || (line[used - 1] == ' ') || (line[used - 1] == '\t')))
            used--;
        line[used] = 0;
        if (!used || (line[0] == '#'))
            continue;

        // a pad profile: its own lines, up to the next one's head
        if (strcasecmp(line, PROFILE_TEXT_HEAD) == 0) {
            size_t stop = at;
            unsigned lines = 0;

            while (stop < length) {
                size_t next = stop;

                while ((next < length) && (text[next] != '\n'))
                    next++;
                if ((next - stop >= sizeof(PROFILE_TEXT_HEAD) - 1)
                    && (strncasecmp(text + stop, PROFILE_TEXT_HEAD, sizeof(PROFILE_TEXT_HEAD) - 1) == 0))
                    break;
                stop = next + 1;
                lines++;
            }
            if (stop > length)
                stop = length;
            if (t->profile_count >= PROFILES_MAX)
                return fail(error, error_size, "Line %u: more pad profiles than the board holds.", line_number);
            if (!profile_text_read(text + start, stop - start, &t->profiles[t->profile_count], why, sizeof(why)))
                return fail(error, error_size, "The pad profile at line %u: %s", line_number, why);
            for (unsigned i = 0; i < t->profile_count; i++)
                if (strcmp(t->profiles[i].name, t->profiles[t->profile_count].name) == 0)
                    return fail(error, error_size, "Line %u: the pad profile %s is there twice.", line_number,
                        t->profiles[i].name);
            t->profile_count++;
            headed = true;
            line_number += lines;
            at = stop;
            continue;
        }

        if (!headed) {
            if (strcasecmp(line, SETTINGS_TEXT_HEAD) != 0)
                return fail(error, error_size, "Line %u: not a settings file (the first line says \"" SETTINGS_TEXT_HEAD
                    "\").", line_number);
            headed = true;
            continue;
        }

        value = strchr(line, '=');
        if (!value)
            return fail(error, error_size, "Line %u: not understood.", line_number);
        *value++ = 0;
        if (!settings_text_set(t, line, value, why, sizeof(why)))
            return fail(error, error_size, "Line %u: %s.", line_number, why);
    }

    if (!headed)
        return fail(error, error_size, "That is not a settings file.");
    if (!settings_text_end(t, error, error_size))
        return false;
    return true;
}

//--------------------------------------------------------------------+
// writing
//--------------------------------------------------------------------+

size_t settings_text_write(char *out, size_t size, settings_t const *s, char const *title)
{
    writer_t w = { out, size, 0, size == 0 };
    char line[PROFILE_TEXT_COMBO_MAX];
    bool any;

    put(&w, SETTINGS_TEXT_HEAD "\n");
    if (title)
        put(&w, "# %s\n", title);
    put(&w, "# passwords and the api key are not in this file. restoring it leaves the board's name,\n"
        "# network and network switches alone unless asked to take the name and network too\n\n");

    for (unsigned i = 0; i < settings_choice_count; i++) {
        settings_choice_t const *c = &settings_choices[i];
        uint8_t value = *((uint8_t const *)s + c->offset);

        put(&w, "%s=%s\n", c->key, c->names->names[value % c->names->count]);
        if (c->offset == offsetof(settings_t, wifi_mode))
            put(&w, "device_name=%s\nwifi_ssid=%s\n", s->device_name, s->wifi_ssid);
    }
    put(&w, "page_password_asked=%s\n", s->page_open ? "no" : "yes");
    put(&w, "type_text=%s\n", settings_type_enabled(s) ? "on" : "off");
    for (uint8_t m = 0; m < SETTINGS_MODE_COUNT; m++)
        put(&w, "type_layout_%s=%s\n", modes[m], settings_names_type_layout.names[settings_type_layout(s, m)]);

    any = false;
    for (unsigned i = 0; i < SETTINGS_PAD_COMBOS; i++) {
        if (profile_text_combo_write(&s->pad_combo[i], line, sizeof(line))) {
            put(&w, "combo=%s\n", line);
            any = true;
        }
    }
    if (!any)
        put(&w, "combo=none\n");

    for (unsigned from_amiga = 0; from_amiga < 2; from_amiga++) {
        settings_remap_t const *remap = from_amiga ? s->ak_remap : s->kb_remap;

        any = false;
        for (unsigned i = 0; i < SETTINGS_REMAP_SLOTS; i++) {
            if (!remap[i].source)
                continue;
            write_remap(&remap[i], from_amiga != 0, line, sizeof(line));
            put(&w, "%s=%s\n", from_amiga ? "ak_remap" : "kb_remap", line);
            any = true;
        }
        if (!any)
            put(&w, "%s=none\n", from_amiga ? "ak_remap" : "kb_remap");
    }

    for (unsigned slot = 0; slot < PROFILES_MAX; slot++) {
        profile_t const *profile = profiles_get(slot);
        size_t n;

        if (!profile)
            continue;
        put(&w, "\n");
        if (w.full)
            break;
        n = profile_text_write(profile, w.out + w.length, w.size - w.length);
        if (!n)
            w.full = true;
        else
            w.length += n;
    }
    return w.full ? 0 : w.length;
}

size_t settings_text_json(char *out, size_t size, settings_t const *s)
{
    writer_t w = { out, size, 0, size == 0 };
    char line[PROFILE_TEXT_COMBO_MAX];
    profile_t const *profile = s->pad_profile ? profiles_get(s->pad_profile - 1u) : NULL;
    bool any;

    for (unsigned i = 0; i < settings_choice_count; i++) {
        settings_choice_t const *c = &settings_choices[i];
        uint8_t value = *((uint8_t const *)s + c->offset);

        put(&w, "%s\"%s\": ", i ? ", " : "", c->key);
        put_string(&w, c->names->names[value % c->names->count]);
    }
    put(&w, ", \"device_name\": ");
    put_string(&w, s->device_name);
    put(&w, ", \"wifi_ssid\": ");
    put_string(&w, s->wifi_ssid);
    put(&w, ", \"wifi_password_set\": %s, \"page_password_asked\": %s, \"type_text\": \"%s\"",
        s->wifi_password[0] ? "true" : "false", s->page_open ? "false" : "true",
        settings_type_enabled(s) ? "on" : "off");
    for (uint8_t m = 0; m < SETTINGS_MODE_COUNT; m++) {
        put(&w, ", \"type_layout_%s\": ", modes[m]);
        put_string(&w, settings_names_type_layout.names[settings_type_layout(s, m)]);
    }
    put(&w, ", \"net_manage\": \"%s\", \"pad_profile\": ", s->net_manage ? "on" : "off");
    if (profile)
        put_string(&w, profile->name);
    else
        put(&w, "null");

    put(&w, ", \"combo\": [");
    any = false;
    for (unsigned i = 0; i < SETTINGS_PAD_COMBOS; i++) {
        if (!profile_text_combo_write(&s->pad_combo[i], line, sizeof(line)))
            continue;
        put(&w, "%s", any ? ", " : "");
        put_string(&w, line);
        any = true;
    }
    for (unsigned from_amiga = 0; from_amiga < 2; from_amiga++) {
        settings_remap_t const *remap = from_amiga ? s->ak_remap : s->kb_remap;

        put(&w, "], \"%s\": [", from_amiga ? "ak_remap" : "kb_remap");
        any = false;
        for (unsigned i = 0; i < SETTINGS_REMAP_SLOTS; i++) {
            if (!remap[i].source)
                continue;
            write_remap(&remap[i], from_amiga != 0, line, sizeof(line));
            put(&w, "%s", any ? ", " : "");
            put_string(&w, line);
            any = true;
        }
    }
    put(&w, "]");
    return w.full ? 0 : w.length;
}
