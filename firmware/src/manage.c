/**
 * this file is part of ninepin-ux; released under the terms of the Eclipse
 * Public License 2.0 (EPL-2.0), https://spdx.org/licenses/EPL-2.0
 *
 * managing the board over the network; see manage.h.
 */

#include "manage.h"
#include "config.h"

#ifdef HAS_WIFI

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "pico/cyw43_arch.h"
#include "pico/rand.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"

#include "apply.h"
#include "bt_hid.h"
#include "build_stamp.h"
#include "display/disp_ssd.h"
#include "lag.h"
#include "net_update.h"
#include "ota.h"
#include "platform/amiga/keyboard_serial_io.h"
#include "profile_text.h"
#include "profiles.h"
#include "selftest.h"
#include "settings.h"
#include "settings_names.h"
#include "usb_device.h"
#include "util/debug_cons.h"
#include "util/output.h"
#include "util/reset_info.h"
#include "util/run_mode.h"
#include "web_auth.h"
#include "web_page.h"
#include "wifi.h"

#define KEY_RETRY_MS    10000
#define LEAVE_MS        700     // an answer gets this long to leave before the board restarts or drops wi-fi

// no 0/o, 1/l/i: read off a small oled
static char const key_alphabet[] = "abcdefghjkmnpqrstuvwxyz23456789";

typedef enum {
    OP_NONE = 0,
    OP_SETTINGS,        // staged: settings by name
    OP_RESTORE,         // staged: a settings file
    OP_PROFILE_PUT,
    OP_PROFILE_DELETE,
    OP_PROFILE_LOAD,
    OP_RESET,
    OP_FACTORY,
    OP_RESTART,
    OP_BT_FORGET,
    OP_ON,
    OP_OFF,
    OP_NEW_KEY,
} op_t;

// one thing at a time, handed from the network context to the main loop
static settings_text_t staged;
static profile_t staged_profile;
static char staged_name[PROFILE_NAME_LEN];
static bool staged_keep;
static uint32_t staged_wait;            // the api answer's ticket; 0: asked for by the page or menu
static op_t staged_op;
static volatile bool staged_ready;
static volatile bool busy;

static char result_text[112] = "";
static char answer[512];                // main loop only

// what waits for its answer to have left
static op_t later_op;
static uint32_t later_at;

static uint32_t key_attempt;
static bool key_tried;

static uint32_t now_ms(void)
{
    return to_ms_since_boot(get_absolute_time());
}

bool manage_busy(void)
{
    return busy;
}

char const *manage_result(void)
{
    return result_text;
}

static void result_set(char const *text)
{
    cyw43_arch_lwip_begin();
    snprintf(result_text, sizeof(result_text), "%s", text);
    cyw43_arch_lwip_end();
    ahprintf("[manage] %s\n", text);
}

//--------------------------------------------------------------------+
// the key
//--------------------------------------------------------------------+

bool manage_key_new(void)
{
    settings_t settings = *settings_get();
    unsigned const alphabet = sizeof(key_alphabet) - 1;
    // the largest multiple of the alphabet below 2^32: no bias
    uint32_t const limit = UINT32_MAX - (UINT32_MAX % alphabet);

    memset(settings.api_key, 0, sizeof(settings.api_key));
    for (unsigned i = 0; i < SETTINGS_API_KEY_LEN - 1; i++) {
        uint32_t r;

        do {
            r = get_rand_32();
        } while (r >= limit);
        settings.api_key[i] = key_alphabet[r % alphabet];
    }

    if (!settings_save(&settings)) {
        ahprintf("[manage] could not store a new api key\n");
        return false;
    }
    ahprintf("[manage] new api key stored\n");
    return true;
}

static bool key_matches(char const *given, size_t length)
{
    char const *key = settings_get()->api_key;
    size_t key_len = strlen(key);
    unsigned char differ = (unsigned char)(length != key_len);

    // every character looked at, whatever the outcome
    for (size_t i = 0; i < key_len; i++)
        differ |= (unsigned char)(key[i] ^ ((i < length) ? given[i] : 0));
    return key_len && !differ;
}

int manage_authenticate(kvmd_request_t const *req)
{
    settings_t const *s = settings_get();
    size_t length;
    char const *given;

    if (!s->net_manage || !s->api_key[0] || (s->wifi_mode == SETTINGS_WIFI_AP))
        return -2;

    given = req->header(req->ctx, "X-Ninepin-Key", &length);
    if (!given) {
        given = req->header(req->ctx, "Authorization", &length);
        if (!given)
            return 0;
        if ((length < 7) || (strncasecmp(given, "Bearer ", 7) != 0))
            return -1;
        given += 7;
        length -= 7;
    }
    while (length && (given[length - 1] == ' '))
        length--;
    return key_matches(given, length) ? 1 : -1;
}

//--------------------------------------------------------------------+
// answers
//--------------------------------------------------------------------+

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

static void put_string(writer_t *w, char const *text)
{
    size_t room;

    put(w, "\"");
    if (w->full)
        return;
    room = w->size - w->length;
    // escaped text is at most six times as long
    if (room < strlen(text) * 6u + 8u) {
        w->full = true;
        return;
    }
    w->length += settings_text_escape(w->out + w->length, room, text);
    put(w, "\"");
}

static void fail(kvmd_response_t *resp, int status, char const *error, char const *message)
{
    char escaped[200];

    settings_text_escape(escaped, sizeof(escaped), message);
    resp->status = status;
    resp->len = kvmd_api_error(resp->json, resp->size, error, escaped);
}

static void finish(kvmd_response_t *resp, writer_t *w)
{
    if (w->full) {
        fail(resp, 500, "ServerError", "the answer did not fit");
        return;
    }
    resp->status = 200;
    resp->len = w->length;
}

static void reply_note(kvmd_response_t *resp, char const *note)
{
    writer_t w = { resp->json, resp->size, 0, false };

    put(&w, "{\"ok\": true, \"result\": {\"note\": ");
    put_string(&w, note);
    put(&w, "}}");
    finish(resp, &w);
}

/**
 * main loop: the answer to a request that waited for it
 */
static void complete(uint32_t wait, bool ok, char const *note)
{
    writer_t w = { answer, sizeof(answer), 0, false };

    if (!wait)
        return;
    if (ok) {
        put(&w, "{\"ok\": true, \"result\": {\"note\": ");
        put_string(&w, note);
        put(&w, "}}");
    } else {
        char escaped[200];

        settings_text_escape(escaped, sizeof(escaped), note);
        w.length = kvmd_api_error(answer, sizeof(answer), "NotDoneError", escaped);
    }
    http_server_api_complete(wait, ok ? 200 : 409, answer);
}

//--------------------------------------------------------------------+
// parameters
//--------------------------------------------------------------------+

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/**
 * url decoding in place; '+' is a space in a query or form, not in a path
 */
static void url_decode(char *text, bool plus)
{
    char *out = text;

    for (char *in = text; *in; in++) {
        if (plus && (*in == '+')) {
            *out++ = ' ';
        } else if ((*in == '%') && (hex_value(in[1]) >= 0) && (hex_value(in[2]) >= 0)) {
            *out++ = (char)(hex_value(in[1]) * 16 + hex_value(in[2]));
            in += 2;
        } else {
            *out++ = *in;
        }
    }
    *out = 0;
}

static bool flag(char const *query, char const *name)
{
    char value[8];

    return query && web_page_field(query, name, value, sizeof(value))
        && ((strcmp(value, "1") == 0) || (strcasecmp(value, "yes") == 0) || (strcasecmp(value, "true") == 0));
}

//--------------------------------------------------------------------+
// handing over to the main loop
//--------------------------------------------------------------------+

static bool hand_over(op_t op, uint32_t wait)
{
    if (busy)
        return false;
    staged_op = op;
    staged_wait = wait;
    busy = true;
    __dmb();
    staged_ready = true;
    return true;
}

/**
 * hand over, and let the request wait for the main loop's answer
 */
static void defer(kvmd_request_t const *req, kvmd_response_t *resp, op_t op)
{
    if (!hand_over(op, req->wait_id)) {
        fail(resp, 503, "UnavailableError", "the board is still at the previous request; try again");
        return;
    }
    resp->deferred = true;
}

settings_text_t *manage_staging(void)
{
    return busy ? NULL : &staged;
}

bool manage_restore(bool keep)
{
    staged_keep = keep;
    return hand_over(OP_RESTORE, 0);
}

bool manage_ask(manage_ask_t what)
{
    static op_t const ops[] = { OP_ON, OP_OFF, OP_NEW_KEY, OP_RESET, OP_FACTORY };

    return hand_over(ops[what], 0);
}

//--------------------------------------------------------------------+
// the requests
//--------------------------------------------------------------------+

static void get_status(kvmd_response_t *resp)
{
    writer_t w = { resp->json, resp->size, 0, false };
    settings_t const *s = settings_get();
    char id[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    char line[96];
    uint32_t done = 0, failed = 0;

    pico_get_unique_board_id_string(id, sizeof(id));
    disp_health(&done, &failed);

    put(&w, "{\"ok\": true, \"result\": {\"name\": ");
    put_string(&w, wifi_name());
    put(&w, ", \"firmware\": \"%s\", \"built\": \"%s\", \"board\": \"%s\", \"serial\": \"%s\", \"slot\": \"%s\", "
        "\"on_trial\": %s, \"uptime_s\": %lu, \"started_by\": ", ahp_version, ahp_build_stamp, PICO_BOARD, id,
        web_page_boot_slot(), ota_trial() ? "true" : "false", (unsigned long)(now_ms() / 1000u));
    put_string(&w, reset_info_reason());
    put(&w, ", \"last_fault\": ");
    put_string(&w, reset_info_detail());
    put(&w, ", \"main_loop\": ");
    put_string(&w, reset_info_stalled(line, sizeof(line)) ? line : "running");
    put(&w, ", \"settings_from\": \"%s\", \"mode\": \"%s\", \"wifi\": ", settings_source(),
        run_mode_name(run_mode_get()));
    put_string(&w, wifi_status());
    put(&w, ", \"wifi_trial\": ");
    put_string(&w, wifi_trial_result());
    put(&w, ", \"bluetooth\": ");
    put_string(&w, bt_hid_status());
    put(&w, ", \"update\": ");
    put_string(&w, ota_status());
    put(&w, ", \"updates_need_boot\": %s, \"network_control\": %s, \"amiga_unacked\": %lu, \"amiga_acked_unwatched\": %lu, "
        "\"display\": {\"found\": %s, \"transfers\": %lu, \"failed\": %lu}, \"selftest_running\": %s, "
        "\"busy\": %s, \"last_request\": ",
        s->ota_needs_boot ? "true" : "false", s->net_control ? "true" : "false",
        (unsigned long)amiga_keyboard_missed_handshakes(), (unsigned long)amiga_keyboard_edge_handshakes(),
        disp_present() ? "true" : "false",
        (unsigned long)done, (unsigned long)failed, selftest_running() ? "true" : "false",
        busy ? "true" : "false");
    put_string(&w, result_text);
    put(&w, ", \"last_page_save\": ");
    put_string(&w, wifi_page_result());
    put(&w, "}}");
    finish(resp, &w);
}

static void get_settings(kvmd_response_t *resp)
{
    writer_t w = { resp->json, resp->size, 0, false };
    size_t n;

    put(&w, "{\"ok\": true, \"result\": {");
    n = w.full ? 0 : settings_text_json(w.out + w.length, w.size - w.length, settings_get());
    if (!n)
        w.full = true;
    else
        w.length += n;
    put(&w, "}}");
    finish(resp, &w);
}

/**
 * name=value pairs, as a form sends them, into the staging area
 */
static void post_settings(kvmd_request_t const *req, kvmd_response_t *resp)
{
    static char body[2048];         // lwip callbacks do not nest
    char why[112];
    char *pair = body;
    unsigned set = 0;

    if (busy) {
        fail(resp, 503, "UnavailableError", "the board is still at the previous request; try again");
        return;
    }
    if (req->body_len >= sizeof(body)) {
        fail(resp, 413, "TooBigError", "that is more than the board takes at once");
        return;
    }
    memcpy(body, req->body, req->body_len);
    body[req->body_len] = 0;

    settings_text_begin(&staged, settings_get(), 0);
    while (pair && *pair) {
        char *next = strpbrk(pair, "&\n");
        char *value;

        if (next)
            *next++ = 0;
        value = strchr(pair, '=');
        if (value) {
            size_t length;

            *value++ = 0;
            url_decode(pair, true);
            url_decode(value, true);
            length = strlen(value);
            if (length && (value[length - 1] == '\r'))
                value[length - 1] = 0;
            if (!settings_text_set(&staged, pair, value, why, sizeof(why))) {
                fail(resp, 400, "ValidationError", why);
                return;
            }
            set++;
        }
        pair = next;
    }
    if (!set) {
        fail(resp, 400, "ValidationError", "send name=value pairs, as a form does");
        return;
    }
    if (!settings_text_end(&staged, why, sizeof(why))) {
        fail(resp, 400, "ValidationError", why);
        return;
    }
    staged_keep = flag(req->query, "keep");
    defer(req, resp, OP_SETTINGS);
}

static void get_config(kvmd_response_t *resp)
{
    char title[64];
    size_t n;

    snprintf(title, sizeof(title), "%s, firmware %s", wifi_name(), ahp_version);
    n = settings_text_write(resp->json, resp->size, settings_get(), title);
    if (!n) {
        fail(resp, 500, "ServerError", "the settings did not fit");
        return;
    }
    resp->type = "text/plain; charset=utf-8";
    resp->status = 200;
    resp->len = n;
}

static void post_config(kvmd_request_t const *req, kvmd_response_t *resp)
{
    char why[112];

    if (busy) {
        fail(resp, 503, "UnavailableError", "the board is still at the previous request; try again");
        return;
    }
    settings_text_begin(&staged, settings_get(),
        SETTINGS_TEXT_FILE | (flag(req->query, "identity") ? SETTINGS_TEXT_IDENTITY : 0));
    if (!settings_text_read(&staged, req->body, req->body_len, why, sizeof(why))) {
        fail(resp, 400, "ValidationError", why);
        return;
    }
    staged_keep = flag(req->query, "keep");
    defer(req, resp, OP_RESTORE);
}

static void get_profiles(kvmd_response_t *resp)
{
    static char const *const machines[PROFILE_FOR_COUNT] = { "any", "amiga", "c64" };
    writer_t w = { resp->json, resp->size, 0, false };
    settings_t const *s = settings_get();
    bool any = false;

    put(&w, "{\"ok\": true, \"result\": {\"profiles\": [");
    for (unsigned slot = 0; slot < PROFILES_MAX; slot++) {
        profile_t const *profile = profiles_get(slot);

        if (!profile)
            continue;
        put(&w, "%s{\"name\": ", any ? ", " : "");
        put_string(&w, profile->name);
        put(&w, ", \"machine\": \"%s\", \"loaded\": %s}", machines[profile->machine % PROFILE_FOR_COUNT],
            (s->pad_profile == slot + 1) ? "true" : "false");
        any = true;
    }
    put(&w, "], \"free\": %u}}", PROFILES_MAX - profiles_count());
    finish(resp, &w);
}

/**
 * profiles/<name>, profiles/<name>/load
 */
static void profile_request(kvmd_request_t const *req, kvmd_response_t *resp, char const *rest)
{
    char name[64];
    char *load;
    int slot;
    bool get = strcmp(req->method, "GET") == 0;
    bool del = strcmp(req->method, "DELETE") == 0;
    bool post = (strcmp(req->method, "POST") == 0) || (strcmp(req->method, "PUT") == 0);

    if (!get && busy) {
        fail(resp, 503, "UnavailableError", "the board is still at the previous request; try again");
        return;
    }
    snprintf(name, sizeof(name), "%s", rest);
    load = strchr(name, '/');
    if (load)
        *load++ = 0;
    url_decode(name, false);

    // a profile as its text: stored under the name it carries
    if (!name[0] && post) {
        char why[112];

        if (!profile_text_read(req->body, req->body_len, &staged_profile, why, sizeof(why))) {
            fail(resp, 400, "ValidationError", why);
            return;
        }
        if ((profiles_find(staged_profile.name) < 0) && (profiles_count() >= PROFILES_MAX)) {
            fail(resp, 409, "NotDoneError", "every pad profile slot is in use: delete one first");
            return;
        }
        defer(req, resp, OP_PROFILE_PUT);
        return;
    }

    slot = name[0] ? profiles_find(name) : -1;
    if (slot < 0) {
        fail(resp, 404, "NotFoundError", "there is no such pad profile");
        return;
    }
    snprintf(staged_name, sizeof(staged_name), "%.*s", PROFILE_NAME_LEN - 1, name);

    if (load && (strcmp(load, "load") == 0) && post) {
        defer(req, resp, OP_PROFILE_LOAD);
    } else if (load) {
        fail(resp, 404, "NotFoundError", "a profile can be read, deleted, or loaded with POST .../load");
    } else if (get) {
        size_t n = profile_text_write(profiles_get((unsigned)slot), resp->json, resp->size);

        if (!n) {
            fail(resp, 500, "ServerError", "the profile did not fit");
            return;
        }
        resp->type = "text/plain; charset=utf-8";
        resp->status = 200;
        resp->len = n;
    } else if (del) {
        defer(req, resp, OP_PROFILE_DELETE);
    } else {
        fail(resp, 405, "MethodError", "GET or DELETE a profile, POST .../load");
    }
}

static void get_log(kvmd_response_t *resp)
{
    resp->type = "text/plain; charset=utf-8";
    resp->status = 200;
    resp->len = usb_device_console_history(resp->json, resp->size);
}

static void get_selftest(kvmd_response_t *resp)
{
    writer_t w = { resp->json, resp->size, 0, false };

    put(&w, "{\"ok\": true, \"result\": {\"running\": %s, \"report\": ", selftest_running() ? "true" : "false");
    put_string(&w, selftest_report());
    put(&w, "}}");
    finish(resp, &w);
}

static void get_update(kvmd_response_t *resp)
{
    writer_t w = { resp->json, resp->size, 0, false };

    put(&w, "{\"ok\": true, \"result\": {\"firmware\": \"%s\", \"latest\": ", ahp_version);
    put_string(&w, net_update_latest());
    put(&w, ", \"newer\": %d, \"busy\": %s, \"status\": ", net_update_newer(),
        (net_update_busy() || ota_busy()) ? "true" : "false");
    put_string(&w, net_update_status());
    put(&w, ", \"update\": ");
    put_string(&w, ota_status());
    put(&w, ", \"needs_boot\": %s, \"previous_available\": %s}}", settings_get()->ota_needs_boot ? "true" : "false",
        ota_previous_available() ? "true" : "false");
    finish(resp, &w);
}

void manage_api_handle(kvmd_request_t const *req, kvmd_response_t *resp)
{
    char const *path = req->path + sizeof(MANAGE_PATH) - 1;
    bool get = strcmp(req->method, "GET") == 0;
    bool post = strcmp(req->method, "POST") == 0;
    int auth;

    resp->status = 500;

    if (web_auth_locked_out(req->remote_ip)) {
        fail(resp, 403, "ForbiddenError", "too many wrong keys; try again in 30 s");
        return;
    }
    auth = manage_authenticate(req);
    if (auth == -2) {
        fail(resp, 503, "UnavailableError", "network management is off on the board");
        return;
    }
    if (auth != 1) {
        if (auth < 0)
            web_auth_result(req->remote_ip, false);
        fail(resp, (auth < 0) ? 403 : 401, (auth < 0) ? "ForbiddenError" : "UnauthorizedError",
            (auth < 0) ? "wrong api key" : "the api key is required (X-Ninepin-Key)");
        return;
    }
    web_auth_result(req->remote_ip, true);

    if (!strcmp(path, "status") && get) { get_status(resp); return; }
    if (!strcmp(path, "log") && get) { get_log(resp); return; }
    if (!strcmp(path, "settings") && get) { get_settings(resp); return; }
    if (!strcmp(path, "settings") && post) { post_settings(req, resp); return; }
    if (!strcmp(path, "config") && get) { get_config(resp); return; }
    if (!strcmp(path, "config") && post) { post_config(req, resp); return; }
    if (!strcmp(path, "profiles") && get) { get_profiles(resp); return; }
    if (!strcmp(path, "profiles")) { profile_request(req, resp, ""); return; }
    if (!strncmp(path, "profiles/", 9)) { profile_request(req, resp, path + 9); return; }
    if (!strcmp(path, "selftest") && get) { get_selftest(resp); return; }
    if (!strcmp(path, "update") && get) { get_update(resp); return; }

    if (!post) {
        fail(resp, get ? 404 : 405, get ? "NotFoundError" : "MethodError", "no such call (doc/api.md)");
        return;
    }

    if (!strcmp(path, "selftest")) {
        if (!flag(req->query, "sure"))
            fail(resp, 400, "ValidationError", "the test drives the DE9 and keyboard ports: only its cables may "
                "be on them. say so with ?sure=1");
        else if (!selftest_start())
            fail(resp, 409, "NotDoneError", "a self-test is running already");
        else
            reply_note(resp, "the board tests itself now: GET selftest for the report");
        return;
    }
    if (!strcmp(path, "update/check") || !strcmp(path, "update/install")) {
        bool install = path[7] == 'i';

        if (install ? !net_update_install() : !net_update_check())
            fail(resp, 409, "NotDoneError", install ? "the board is busy with a release already, or has not found "
                "one yet: check first" : "the board is busy with a release already, or has no network");
        else
            reply_note(resp, install ? "downloading: GET update for how it goes" : "checking: GET update for the answer");
        return;
    }
    if (!strcmp(path, "bt/pair")) {
#ifdef ENABLE_BLUETOOTH_HID
        if (!settings_get()->bt_enabled) {
            fail(resp, 409, "NotDoneError", "bluetooth is off");
            return;
        }
        bt_hid_pair_window();
        reply_note(resp, "the board searches for new bluetooth devices for 2 minutes");
#else
        fail(resp, 409, "NotDoneError", "this firmware has no bluetooth");
#endif
        return;
    }
    if (!strcmp(path, "bt/forget")) {
        if (!flag(req->query, "sure"))
            fail(resp, 400, "ValidationError", "every bluetooth bond goes: say so with ?sure=1");
        else
            defer(req, resp, OP_BT_FORGET);
        return;
    }
    if (!strcmp(path, "restart")) { defer(req, resp, OP_RESTART); return; }
    if (!strcmp(path, "reset-settings") || !strcmp(path, "factory-defaults")) {
        if (!flag(req->query, "sure"))
            fail(resp, 400, "ValidationError", "this cannot be undone: say so with ?sure=1");
        else
            defer(req, resp, (path[0] == 'r') ? OP_RESET : OP_FACTORY);
        return;
    }

    fail(resp, 404, "NotFoundError", "no such call (doc/api.md)");
}

//--------------------------------------------------------------------+
// main loop
//--------------------------------------------------------------------+

static void sessions_clear(void)
{
    cyw43_arch_lwip_begin();
    web_auth_sessions_clear();
    cyw43_arch_lwip_end();
}

/**
 * the settings as new; what reaches the board over the network stays unless
 * everything goes
 */
static bool reset(bool everything, char *result, size_t size)
{
    settings_t settings;
    settings_t const *current = settings_get();
    bool cleared;

    settings_defaults(&settings);
    if (!everything) {
        settings.wifi_mode = current->wifi_mode;
        memcpy(settings.wifi_ssid, current->wifi_ssid, sizeof(settings.wifi_ssid));
        memcpy(settings.wifi_password, current->wifi_password, sizeof(settings.wifi_password));
        memcpy(settings.device_name, current->device_name, sizeof(settings.device_name));
        memcpy(settings.page_password, current->page_password, sizeof(settings.page_password));
        settings.page_open = current->page_open;
        settings.net_manage = current->net_manage;
        memcpy(settings.api_key, current->api_key, sizeof(settings.api_key));
    }

    cyw43_arch_lwip_begin();
    cleared = profiles_clear();
    cyw43_arch_lwip_end();

    // nothing new to join: kept as given
    if (!wifi_store(&settings, true, result, size, NULL))
        return false;
    if (everything) {
#ifdef ENABLE_BLUETOOTH_HID
        bt_hid_forget_all();
#endif
        lag_reset();
        sessions_clear();
    }
    snprintf(result, size, everything ? "factory defaults stored%s" : "settings reset%s",
        cleared ? "" : "; the pad profiles were not cleared (the flash write failed)");
    return true;
}

static void work(void)
{
    settings_t settings = *settings_get();
    char result[sizeof(result_text)] = "";
    op_t op = staged_op;
    uint32_t wait = staged_wait;
    bool ok = true;

    switch (op) {
        case OP_SETTINGS:
        case OP_RESTORE: {
            int put_result = 0;

            settings = staged.settings;
            // the board's own, whatever was staged a moment ago
            settings.net_manage = settings_get()->net_manage;
            memcpy(settings.api_key, settings_get()->api_key, sizeof(settings.api_key));
            memcpy(settings.page_password, settings_get()->page_password, sizeof(settings.page_password));
            if (staged.page_password_set) {
                memset(settings.page_password, 0, sizeof(settings.page_password));
                strcpy(settings.page_password, staged.page_password);
            }

            if (staged.profile_count) {
                cyw43_arch_lwip_begin();
                put_result = profiles_put_many(staged.profiles, staged.profile_count);
                cyw43_arch_lwip_end();
            }
            if (put_result < 0) {
                snprintf(result, sizeof(result), (put_result == -1) ? "not stored: the pad profiles do not all fit "
                    "(delete some first)" : "not stored: the pad profiles could not be written");
                ok = false;
                break;
            }
            // a file's pad part is one of its profiles, if it is one at all
            if (op == OP_RESTORE) {
                settings.pad_profile = 0;
                for (unsigned slot = 0; slot < PROFILES_MAX; slot++) {
                    profile_t const *profile = profiles_get(slot);

                    if (profile && profiles_matches(profile, &settings)) {
                        settings.pad_profile = (uint8_t)(slot + 1);
                        break;
                    }
                }
            }
            ok = wifi_store(&settings, staged_keep, result, sizeof(result), NULL);
            if (ok && staged.page_password_set)
                sessions_clear();
            if (ok && (op == OP_RESTORE)) {
                size_t used = strlen(result);

                snprintf(result + used, sizeof(result) - used, "; %u profile%s", staged.profile_count,
                    (staged.profile_count == 1) ? "" : "s");
                used = strlen(result);
                if (staged.skipped)
                    snprintf(result + used, sizeof(result) - used, "; %u line%s left to the board", staged.skipped,
                        (staged.skipped == 1) ? "" : "s");
            }
            memset(staged.page_password, 0, sizeof(staged.page_password));
            break;
        }

        case OP_PROFILE_PUT: {
            int slot;

            cyw43_arch_lwip_begin();
            slot = profiles_put(&staged_profile);
            cyw43_arch_lwip_end();
            ok = slot >= 0;
            snprintf(result, sizeof(result), ok ? "profile %s stored" : (slot == -1)
                ? "profile %s not stored: every slot is in use" : "profile %s not stored: the flash write failed",
                staged_profile.name);
            break;
        }

        case OP_PROFILE_LOAD:
        case OP_PROFILE_DELETE: {
            int slot = profiles_find(staged_name);
            profile_t const *profile = (slot >= 0) ? profiles_get((unsigned)slot) : NULL;
            char what[40];

            if (!profile) {
                snprintf(result, sizeof(result), "there is no such pad profile");
                ok = false;
                break;
            }
            if (op == OP_PROFILE_LOAD) {
                profiles_to_settings(profile, &settings);
                settings.pad_profile = (uint8_t)(slot + 1);
                snprintf(what, sizeof(what), "profile %s loaded, ", staged_name);
            } else {
                bool removed;

                cyw43_arch_lwip_begin();
                removed = profiles_remove((unsigned)slot);
                cyw43_arch_lwip_end();
                if (!removed) {
                    snprintf(result, sizeof(result), "profile not deleted: the flash write failed");
                    ok = false;
                    break;
                }
                if (settings.pad_profile == slot + 1)
                    settings.pad_profile = 0;
                for (unsigned m = 0; m < SETTINGS_MODE_COUNT; m++)
                    if (settings.pad_profile_mode[m] == slot + 1)
                        settings.pad_profile_mode[m] = 0;
                snprintf(what, sizeof(what), "profile %s deleted, ", staged_name);
            }
            ok = wifi_store(&settings, true, result, sizeof(result), what);
            break;
        }

        case OP_RESET:
            ok = reset(false, result, sizeof(result));
            break;

        case OP_FACTORY:
        case OP_RESTART:
            // once the answer has left
            later_op = op;
            later_at = now_ms() + LEAVE_MS;
            snprintf(result, sizeof(result), (op == OP_RESTART) ? "restarting" : "factory defaults: wi-fi goes off, "
                "network management with it");
            break;

        case OP_BT_FORGET:
#ifdef ENABLE_BLUETOOTH_HID
            bt_hid_forget_all();
            snprintf(result, sizeof(result), "every bluetooth bond forgotten");
#else
            snprintf(result, sizeof(result), "this firmware has no bluetooth");
            ok = false;
#endif
            break;

        case OP_ON:
        case OP_OFF:
            settings.net_manage = (op == OP_ON) ? 1 : 0;
            ok = settings_save(&settings);
            snprintf(result, sizeof(result), !ok ? "not stored: the flash write failed"
                : (op == OP_ON) ? "network management on" : "network management off");
            break;

        case OP_NEW_KEY:
            ok = manage_key_new();
            snprintf(result, sizeof(result), ok ? "new api key stored" : "not stored: the flash write failed");
            break;

        default:
            break;
    }

    result_set(result);
    complete(wait, ok, result);
}

void manage_task(void)
{
    settings_t const *s = settings_get();
    uint32_t now = now_ms();

    if (staged_ready) {
        staged_ready = false;
        work();
        busy = false;
    }

    if (later_op && ((int32_t)(now - later_at) >= 0)) {
        op_t op = later_op;
        char result[sizeof(result_text)];

        later_op = OP_NONE;
        if (op == OP_FACTORY) {
            reset(true, result, sizeof(result));
            result_set(result);
        } else {
            ahprintf("[manage] restarting\n");
            sleep_ms(50);
            watchdog_reboot(0, 0, 0);
            for (;;)
                tight_loop_contents();
        }
    }

    // management switched on (the menu, the console) with no key yet
    if (s->net_manage && !s->api_key[0]
        && (!key_tried || ((uint32_t)(now - key_attempt) >= KEY_RETRY_MS))) {
        key_tried = true;
        key_attempt = now;
        manage_key_new();
    }
}

#endif // HAS_WIFI
