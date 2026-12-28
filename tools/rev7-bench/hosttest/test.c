// host test for http_server.c + web_page.c with a fake lwip tcp layer
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fake_sdk.h"
#include "lwip/tcp.h"
#include "settings.h"
#include "settings_names.h"
#include "http_server.h"
#include "kvmd_api.h"
#include "pad.h"
#include "profiles.h"
#include "flash_map.h"
#include "wifi.h"
#include "util/run_mode.h"

// ---------------- stubs added since the test was written
int fake_lwip_locked;
uint64_t fake_now_us = 1000000;
char const ahp_build_stamp[] = "test";
char const ahp_version[] = "dev";
bool ota_trial(void) { return false; }
char const *ota_status(void) { return "idle"; }
bool rom_get_boot_info(boot_info_t *b) { b->partition = 1; b->tbyb_and_update_info = 0; b->boot_type = 0; return true; }
void pbuf_cat(struct pbuf *h, struct pbuf *t) { (void)h; (void)t; }

// ---------------- fake lwip
ip_addr_t ip_addr_any_fake;
static struct tcp_pcb listener;
static int pcb_count;
struct tcp_pcb *tcp_new_ip_type(u8_t type) { (void)type; return &listener; }
err_t tcp_bind(struct tcp_pcb *pcb, const ip_addr_t *ip, u16_t port) { (void)pcb; (void)ip; (void)port; return ERR_OK; }
struct tcp_pcb *tcp_listen_with_backlog(struct tcp_pcb *pcb, u8_t b) { (void)b; return pcb; }
void tcp_accept(struct tcp_pcb *pcb, tcp_accept_fn fn) { pcb->accept = fn; }
void tcp_arg(struct tcp_pcb *pcb, void *arg) { pcb->arg = arg; }
void tcp_recv(struct tcp_pcb *pcb, tcp_recv_fn fn) { pcb->recv = fn; }
void tcp_sent(struct tcp_pcb *pcb, tcp_sent_fn fn) { pcb->sent = fn; }
void tcp_err(struct tcp_pcb *pcb, tcp_err_fn fn) { pcb->errf = fn; }
void tcp_poll(struct tcp_pcb *pcb, tcp_poll_fn fn, u8_t i) { (void)i; pcb->poll = fn; }
void tcp_setprio(struct tcp_pcb *pcb, u8_t p) { (void)pcb; (void)p; }
err_t tcp_write(struct tcp_pcb *pcb, const void *d, u16_t len, u8_t f)
{
    assert(f & TCP_WRITE_FLAG_COPY);
    assert(!pcb->closed && !pcb->aborted);
    if (len > pcb->sndbuf) return ERR_MEM;
    memcpy(pcb->out + pcb->out_len, d, len);
    pcb->out_len += len;
    pcb->sndbuf -= len;
    return ERR_OK;
}
err_t tcp_output(struct tcp_pcb *pcb) { (void)pcb; return ERR_OK; }
err_t tcp_close(struct tcp_pcb *pcb) { pcb->closed = 1; return ERR_OK; }
void tcp_abort(struct tcp_pcb *pcb) { pcb->aborted = 1; }
void tcp_recved(struct tcp_pcb *pcb, u16_t len) { pcb->recved += len; }
u8_t pbuf_free(struct pbuf *p) { (void)p; return 1; }
char *ipaddr_ntoa(const ip_addr_t *a) { (void)a; return "192.168.4.16"; }
uint32_t get_rand_32(void) { static uint32_t n = 0x12345678u; return n += 0x9e3779b9u; }

// ---------------- stubs of the firmware around it
static settings_t current;
void settings_defaults(settings_t *s) { memset(s, 0, sizeof(*s)); s->ota_needs_boot = 1; s->bt_enabled = 1; s->watchdog = 2; }
settings_t const *settings_get(void) { return &current; }
bool settings_valid(settings_t const *s) { return s->mode < SETTINGS_MODE_COUNT && s->wifi_mode < SETTINGS_WIFI_COUNT; }
void ahprintf(const char *fmt, ...) { va_list a; va_start(a, fmt); printf("    log: "); vprintf(fmt, a); va_end(a); }
static int join_mode;
bool wifi_page_needs_password(void) { return join_mode && !current.page_open; }
char const *wifi_name(void) { return "ninepin-64f6"; }
char const *wifi_default_name(void) { return "ninepin-64f6"; }
bool settings_device_name_ok(char const *n)
{
    size_t l = strlen(n);
    if (l > 15) return false;
    for (size_t i = 0; i < l; i++)
        if (!((n[i] >= 'a' && n[i] <= 'z') || (n[i] >= '0' && n[i] <= '9') || (n[i] == '-' && i && i + 1 < l))) return false;
    return true;
}
static char new_password[32]; static int new_open = -1, password_submits;
bool wifi_page_password_submit(char const *p, bool open)
{
    snprintf(new_password, sizeof(new_password), "%s", p ? p : ""); new_open = open; password_submits++;
    // as the main loop would
    if (new_password[0]) strcpy(current.page_password, new_password);
    current.page_open = open;
    return true;
}

// the network-control api is not under test here: answer every call 404
void kvmd_api_handle(kvmd_request_t const *req, kvmd_response_t *resp)
{
    (void)req;
    resp->status = 404;
    resp->len = 0;
}

// ---------------- the management api (manage.c, settings_text.c) is under test: what it stands on
#include <setjmp.h>
#include "manage.h"
#include "profile_text.h"
size_t kvmd_api_error(char *out, size_t size, char const *error, char const *message)
{
    int n = snprintf(out, size, "{\"ok\": false, \"result\": {\"error\": \"%s\", \"error_msg\": \"%s\"}}", error, message);
    return (n > 0 && (size_t)n < size) ? (size_t)n : 0;
}
static settings_t stored; static int stores, saves; static bool stored_keep;
bool settings_save(settings_t const *s) { current = *s; saves++; return true; }
bool wifi_store(settings_t *s, bool keep, char *result, size_t size, char const *what)
{
    stored = *s; current = *s; stores++; stored_keep = keep;
    snprintf(result, size, "%sstored", what ? what : "");
    return true;
}
static int keeps; static bool kept;
void wifi_page_keep(bool keep) { keeps++; kept = keep; }
char const *wifi_trial_result(void) { return ""; }
char const *settings_source(void) { return "flash"; }
char const *reset_info_reason(void) { return "power \"on\""; }
uint32_t amiga_keyboard_missed_handshakes(void) { return 7; }
uint32_t amiga_keyboard_edge_handshakes(void) { return 3; }
bool disp_present(void) { return true; }
void disp_health(uint32_t *done, uint32_t *failed) { *done = 1234; *failed = 2; }
static int bt_forgets;
void bt_hid_forget_all(void) { bt_forgets++; }
bool ota_busy(void) { return false; }
bool ota_previous_available(void) { return true; }
void pico_get_unique_board_id_string(char *out, unsigned size) { snprintf(out, size, "E66118604B5F64F6"); }
size_t usb_device_console_history(char *out, size_t size) { return (size_t)snprintf(out, size, "[boot] one\n[wifi] two \"x\"\n"); }
static jmp_buf rebooted; static int reboots;
void watchdog_reboot(uint32_t pc, uint32_t sp, uint32_t delay_ms) { (void)pc; (void)sp; (void)delay_ms; reboots++; longjmp(rebooted, 1); }

// ota.c is not linked into this test
size_t ota_space(void) { return SIZE_MAX; }
bool ota_hold_window(void) { return false; }
char const *wifi_status(void) { return "access point ninepin-64f6, 1 client"; }
char const *wifi_page_result(void) { return "-"; }
static settings_t submitted; static int submits;
bool wifi_page_submit(settings_t const *s) { submitted = *s; submits++; return true; }

// a fake flash for profiles.c, and the main loop's part of a profile save, load, delete
uint8_t fake_flash[FAKE_FLASH_SIZE];
void flash_range_erase(uint32_t off, size_t len) { assert(off % 4096 == 0 && len % 4096 == 0); memset(fake_flash + off, 0xff, len); }
void flash_range_program(uint32_t off, uint8_t const *data, size_t len)
{
    assert(off % 256 == 0 && len % 256 == 0);
    for (size_t i = 0; i < len; i++) fake_flash[off + i] &= data[i];
}
int flash_safe_execute(void (*fn)(void *), void *param, uint32_t t) { (void)t; fn(param); return PICO_OK; }
bool settings_type_enabled(settings_t const *s) { return (s->type_text & 1u) != 0; }
uint8_t settings_type_layout(settings_t const *s, uint8_t mode) { unsigned p = s->type_text >> 1; for (uint8_t m = 0; m < mode; m++) p /= 5; return (uint8_t)(p % 5); }
void settings_type_set(settings_t *s, bool on, uint8_t mode, uint8_t layout)
{
    unsigned p = 0;
    for (int m = 2; m >= 0; m--) p = p * 5 + (((uint8_t)m == mode) ? layout : settings_type_layout(s, (uint8_t)m));
    s->type_text = (uint8_t)((p << 1) | (on ? 1u : 0u));
}
// the typer: what the page handed over, and what the page is told
static char typed_text[2100]; static size_t typed_len; static char typed_keymap[8]; static bool typing; static int type_stops;
bool kvmd_api_page_type(char const *t, size_t n, char const *k)
{
    if (typing || n > 2048) return false;
    memcpy(typed_text, t, n); typed_text[n] = 0; typed_len = n; snprintf(typed_keymap, sizeof(typed_keymap), "%s", k);
    return true;
}
bool kvmd_api_page_typing(void) { return typing; }
void kvmd_api_page_stop(void) { type_stops++; typing = false; }
bool kvmd_api_page_status(char *out, size_t size)
{
    if (typing) { snprintf(out, size, "Typing: 3 of 9 characters so far."); return true; }
    if (typed_len) { snprintf(out, size, "Typed %zu characters.", typed_len); return true; }
    out[0] = 0; return false;
}
static int selftests; static bool selftest_on; static char const *selftest_text = "";
bool selftest_start(void) { if (selftest_on) return false; selftests++; return true; }
bool selftest_running(void) { return selftest_on; }
char const *selftest_report(void) { return selftest_text; }
static int lag_resets;
size_t lag_report(char *out, size_t size) { return (size_t)snprintf(out, size, "bluetooth pad > de9 <12>\n"); }
void lag_reset(void) { lag_resets++; }
static int profile_ops;
bool wifi_page_profile_add(profile_t const *p) { profile_ops++; return profiles_put(p) >= 0; }
bool wifi_page_profile_submit(wifi_profile_op_t op, settings_t const *s, char const *name, unsigned slot)
{
    profile_ops++;
    if (op == WIFI_PROFILE_NONE) return wifi_page_submit(s);
    if (op == WIFI_PROFILE_SAVE) {
        profile_t p;
        int at;
        profiles_from_settings(&p, name, (uint8_t)slot, s);
        at = profiles_put(&p);
        assert(at >= 0);
        current = *s;
        current.pad_profile = (uint8_t)(at + 1);
    } else if (op == WIFI_PROFILE_LOAD) {
        profiles_to_settings(profiles_get(slot), &current);
        current.pad_profile = (uint8_t)(slot + 1);
    } else {
        assert(profiles_remove(slot));
        if (current.pad_profile == slot + 1) current.pad_profile = 0;
    }
    return true;
}
static pad_player_t players[2];
pad_player_t const *pads_player(uint8_t p) { return &players[p]; }
char const *bt_hid_status(void) { return "bt c0:scan le:scan"; }
char const *reset_info_detail(void) { return ""; }
bool reset_info_stalled(char *out, size_t size) { (void)out; (void)size; return false; }
bool net_update_quiet(void) { return true; }
static int net_checks, net_installs; static bool net_checking_now; static char const *net_latest = ""; static int net_newer;
bool net_update_check(void) { net_checks++; return true; }
bool net_update_install(void) { if (!net_latest[0]) return false; net_installs++; return true; }
bool net_update_busy(void) { return net_checking_now; }
bool net_update_checking(void) { return net_checking_now; }
char const *net_update_status(void) { return net_latest[0] ? "0.9.1 is available" : "not checked"; }
char const *net_update_latest(void) { return net_latest; }
int net_update_newer(void) { return net_newer; }
static bool page_busy_now;
bool wifi_page_busy(void) { return page_busy_now; }
settings_t const *wifi_page_storing(void) { return NULL; }
void reset_info_status(char *out, size_t size) { snprintf(out, size, "0:00:07 since: power on"); }
static int pair_windows;
void bt_hid_pair_window(void) { pair_windows++; }
run_mode_t run_mode_get(void) { return RUN_MODE_AMIGA; }
char const *run_mode_name(run_mode_t m) { (void)m; return "amiga"; }
char const *keyboard_map_amiga_name(uint8_t a) { (void)a; return "A<x>"; }
char const *keyboard_map_hid_name(uint8_t h) { (void)h; return "Caps & Lock"; }

// ---------------- ota hooks under test
static uint8_t *received; static size_t received_len; static int finishes; static int refuse_at = -1;
bool ota_receive(uint32_t offset, uint8_t const *data, size_t len)
{
    if (refuse_at >= 0 && offset >= (uint32_t)refuse_at) return false;
    assert(offset == received_len);
    memcpy(received + offset, data, len);
    received_len += len;
    return true;
}
bool ota_finish(char *message, size_t size) { finishes++; snprintf(message, size, "got %zu bytes", received_len); return refuse_at < 0; }

// ---------------- driving
static struct tcp_pcb *conn_new(void)
{
    struct tcp_pcb *p = calloc(1, sizeof(*p));
    p->sndbuf = 2920;
    pcb_count++;
    assert(listener.accept(NULL, p, ERR_OK) == ERR_OK);
    return p;
}

static void deliver(struct tcp_pcb *p, void const *data, size_t len, size_t chunk)
{
    size_t off = 0;
    while (off < len && !p->closed && !p->aborted) {
        size_t n = (len - off < chunk) ? len - off : chunk;
        struct pbuf b = { NULL, (void *)((char const *)data + off), (u16_t)n, (u16_t)n };
        err_t e = p->recv(p->arg, p, &b, ERR_OK);
        assert(e == ERR_OK || e == ERR_ABRT);
        off += n;
        // let the "network" drain the send buffer
        while (p->sent && !p->closed && !p->aborted && p->sndbuf < 2920) { p->sndbuf = 2920; p->sent(p->arg, p, 0); }
    }
    while (p->sent && !p->closed && !p->aborted && p->sndbuf < 2920) { p->sndbuf = 2920; p->sent(p->arg, p, 0); }
}

static void check_response(struct tcp_pcb *p, int status, char const *must)
{
    char head[32];
    char *body;
    long cl;
    p->out[p->out_len] = 0;
    snprintf(head, sizeof(head), "HTTP/1.1 %d ", status);
    if (strncmp(p->out, head, strlen(head)) != 0) { printf("FAIL want %d got: %.300s\n", status, p->out); exit(1); }
    body = strstr(p->out, "\r\n\r\n");
    assert(body);
    body += 4;
    cl = strtol(strstr(p->out, "Content-Length: ") + 16, NULL, 10);
    if ((size_t)cl != p->out_len - (size_t)(body - p->out)) { printf("FAIL content-length %ld vs %zu\n", cl, p->out_len - (size_t)(body - p->out)); exit(1); }
    if (must && !strstr(p->out, must)) { printf("FAIL missing '%s' in: %.2000s\n", must, p->out); exit(1); }
    assert(p->closed);
    printf("  ok %d (%zu bytes)%s%s\n", status, p->out_len, must ? ", has " : "", must ? must : "");
}

static char last_out[70000];
static void request(char const *req, size_t chunk, int status, char const *must)
{
    struct tcp_pcb *p = conn_new();
    deliver(p, req, strlen(req), chunk);
    check_response(p, status, must);
    memcpy(last_out, p->out, p->out_len + 1);
}

static void post(char const *path, char const *extra_head, char const *body, int status, char const *must)
{
    char r[4096];
    snprintf(r, sizeof(r), "POST %s HTTP/1.1\r\n%sContent-Type: application/x-www-form-urlencoded\r\nContent-Length: %zu\r\n\r\n%s",
        path, extra_head ? extra_head : "", strlen(body), body);
    request(r, 11, status, must);
}

// a profile file through the page's own multipart form, as a browser sends it
static void profile_add(char const *tok, bool replace, char const *file, int status, char const *must)
{
    static char r[4096], b[3000];
    size_t n = (size_t)snprintf(b, sizeof(b), "------WebKitFormBoundaryx1\r\nContent-Disposition: form-data; name=\"t\"\r\n\r\n%s\r\n", tok);
    if (replace)
        n += (size_t)snprintf(b + n, sizeof(b) - n, "------WebKitFormBoundaryx1\r\nContent-Disposition: form-data; name=\"replace\"\r\n\r\n1\r\n");
    snprintf(b + n, sizeof(b) - n, "------WebKitFormBoundaryx1\r\nContent-Disposition: form-data; name=\"file\"; filename=\"%s\"\r\n"
        "Content-Type: text/plain\r\n\r\n%s\r\n------WebKitFormBoundaryx1--\r\n", *file ? "p.txt" : "", file);
    snprintf(r, sizeof(r), "POST /profile-add HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=----WebKitFormBoundaryx1\r\n"
        "Content-Length: %zu\r\n\r\n%s", strlen(b), b);
    request(r, 37, status, must);
}

// a text through the type text section's multipart form
static void type_text(char const *tok, bool enter, char const *text, int status, char const *must)
{
    static char r[6000], b[5000];
    size_t n = (size_t)snprintf(b, sizeof(b), "--xYz\r\nContent-Disposition: form-data; name=\"t\"\r\n\r\n%s\r\n"
        "--xYz\r\nContent-Disposition: form-data; name=\"text\"\r\n\r\n%s\r\n", tok, text);
    if (enter)
        n += (size_t)snprintf(b + n, sizeof(b) - n, "--xYz\r\nContent-Disposition: form-data; name=\"enter\"\r\n\r\n1\r\n");
    snprintf(b + n, sizeof(b) - n, "--xYz--\r\n");
    snprintf(r, sizeof(r), "POST /type HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=xYz\r\n"
        "Content-Length: %zu\r\n\r\n%s", strlen(b), b);
    request(r, 53, status, must);
}

// a call of the management api; the main loop does what it asked for, and then it is answered
static struct tcp_pcb *api_send(char const *method, char const *path, char const *head, char const *body)
{
    static char r[24000];
    struct tcp_pcb *p = conn_new();
    size_t n = (size_t)snprintf(r, sizeof(r), "%s /api/ninepin/%s HTTP/1.1\r\n%s", method, path, head ? head : "");

    if (body)
        n += (size_t)snprintf(r + n, sizeof(r) - n, "Content-Length: %zu\r\n\r\n%s", strlen(body), body);
    else
        n += (size_t)snprintf(r + n, sizeof(r) - n, "\r\n");
    assert(n < sizeof(r));
    deliver(p, r, n, 1460);
    if (!p->closed && !p->aborted) {
        manage_task();
        while (p->sent && !p->closed && !p->aborted && p->sndbuf < 2920) { p->sndbuf = 2920; p->sent(p->arg, p, 0); }
    }
    return p;
}

static void api(char const *method, char const *path, char const *head, char const *body, int status, char const *must)
{
    struct tcp_pcb *p = api_send(method, path, head, body);

    check_response(p, status, must);
    memcpy(last_out, p->out, p->out_len + 1);
    // every answer of the api is json, bar the three that are text
    if (!strstr(p->out, "Content-Type: text/plain"))
        assert(strstr(p->out, "Content-Type: application/json") && strstr(p->out, status < 400 ? "{\"ok\": true" : "{\"ok\": false"));
}

static void api_quiet(char const *method, char const *path, char const *head)
{
    api_send(method, path, head, NULL);
}

// a settings file through the page's multipart form
static void config_restore(char const *tok, bool identity, bool keep, char const *file, int status, char const *must)
{
    static char r[4096], b[3000];
    size_t n = (size_t)snprintf(b, sizeof(b), "--xYz\r\nContent-Disposition: form-data; name=\"t\"\r\n\r\n%s\r\n", tok);
    n += (size_t)snprintf(b + n, sizeof(b) - n, "--xYz\r\nContent-Disposition: form-data; name=\"file\"; filename=\"%s\"\r\n"
        "Content-Type: text/plain\r\n\r\n%s\r\n", *file ? "s.txt" : "", file);
    if (identity)
        n += (size_t)snprintf(b + n, sizeof(b) - n, "--xYz\r\nContent-Disposition: form-data; name=\"identity\"\r\n\r\n1\r\n");
    if (keep)
        n += (size_t)snprintf(b + n, sizeof(b) - n, "--xYz\r\nContent-Disposition: form-data; name=\"keep\"\r\n\r\n1\r\n");
    snprintf(b + n, sizeof(b) - n, "--xYz--\r\n");
    snprintf(r, sizeof(r), "POST /config-restore HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=xYz\r\n"
        "Content-Length: %zu\r\n\r\n%s", strlen(b), b);
    request(r, 53, status, must);
}

// the session cookie of the last response, as a request header line
static char *cookie_line(void)
{
    static char line[128];
    char *c = strstr(last_out, "Set-Cookie: auth_token=");
    assert(c);
    snprintf(line, sizeof(line), "Cookie: a=b; auth_token=%.16s; z=1\r\n", c + 23);
    return line;
}

int main(void)
{
    char req[4096];
    char token[17];

    settings_defaults(&current);
    strcpy(current.page_password, "d37qtsp979");
    strcpy(current.wifi_ssid, "a<b>\"c");
    strcpy(players[0].name, "DualSense");
    players[0].active = true;
    players[0].input.buttons = (1u << 4) | (1u << 6);
    current.kb_remap[0].source = 4; current.kb_remap[0].target = 5;

    assert(http_server_start());
    strcpy(token, http_server_token());
    printf("token %s\n", token);

    printf("GET / (ap mode), various chunkings\n");
    request("GET / HTTP/1.1\r\nHost: x\r\n\r\n", 1, 200, "<select name=wifi_mode>");
    request("GET / HTTP/1.1\r\nHost: x\r\n\r\n", 7, 200, "a&lt;b&gt;&quot;c");
    request("GET /?x=1 HTTP/1.1\r\nHost: x\r\n\r\n", 1000, 200, "DualSense, holding button 5 7");
    request("GET /favicon.ico HTTP/1.1\r\n\r\n", 1000, 404, NULL);
    request("PUT / HTTP/1.1\r\nContent-Length: 3\r\n\r\nabc", 1000, 405, NULL);
    request("garbage\r\n\r\n", 1000, 400, NULL);
    {
        // print the page once to look at
        struct tcp_pcb *p = conn_new();
        char const *g = "GET / HTTP/1.1\r\n\r\n";
        FILE *f;
        deliver(p, g, strlen(g), 100);
        f = fopen("page.html", "w");
        fwrite(strstr(p->out, "\r\n\r\n") + 4, 1, p->out_len - (size_t)(strstr(p->out, "\r\n\r\n") + 4 - p->out), f);
        fclose(f);
    }

    printf("join mode: log-in form, sessions, basic auth\n");
    join_mode = 1;
    request("GET / HTTP/1.1\r\n\r\n", 1000, 303, "Location: /login");
    assert(!strstr(last_out, "WWW-Authenticate"));
    request("GET /login HTTP/1.1\r\n\r\n", 1000, 200, "autocomplete=current-password");
    // "x:d37qtsp979" -> eDpkMzdxdHNwOTc5
    request("GET / HTTP/1.1\r\nAuthorization: Basic eDpkMzdxdHNwOTc5\r\n\r\n", 1000, 200, "<h1>ninepin-64f6</h1>");
    // ":d37qtsp979" -> OmQzN3F0c3A5Nzk=
    request("GET / HTTP/1.1\r\nauthorization: basic OmQzN3F0c3A5Nzk=\r\n\r\n", 5, 200, NULL);
    // "x:d37qtsp97" -> eDpkMzdxdHNwOTc=
    request("GET / HTTP/1.1\r\nAuthorization: Basic eDpkMzdxdHNwOTc=\r\n\r\n", 1000, 303, NULL);
    // a post body behind a 401 is read first
    request("POST /settings HTTP/1.1\r\nContent-Length: 5\r\n\r\nabcde", 2, 401, NULL);
    request("GET /favicon.ico HTTP/1.1\r\n\r\n", 1000, 401, NULL);
    {
        char *cookie, r[512], body[256];

        post("/login", NULL, "username=ninepin-64f6&password=wrong", 403, "not the page password");
        post("/login", NULL, "username=ninepin-64f6", 403, "not the page password");
        post("/login", NULL, "username=ninepin-64f6&password=d37qtsp979", 303, "Location: /\r\n");
        cookie = cookie_line();
        assert(strstr(last_out, "HttpOnly; SameSite=Strict"));
        snprintf(r, sizeof(r), "GET / HTTP/1.1\r\n%s\r\n", cookie);
        request(r, 9, 200, "action=/logout");
        request("GET / HTTP/1.1\r\nCookie: auth_token=0000000000000000\r\n\r\n", 1000, 303, NULL);
        request("GET / HTTP/1.1\r\nCookie: auth_token=\r\n\r\n", 1000, 303, NULL);
        // logged in already: /login leads to the page
        snprintf(r, sizeof(r), "GET /login HTTP/1.1\r\n%s\r\n", cookie);
        request(r, 1000, 303, "Location: /\r\n");

        // the password form
        snprintf(body, sizeof(body), "t=%s&new=short&again=short&open=0", token);
        post("/password", cookie, body, 400, "8 to 16");
        snprintf(body, sizeof(body), "t=%s&new=longenough1&again=longenough2&open=0", token);
        post("/password", cookie, body, 400, "not the same");
        snprintf(body, sizeof(body), "t=%s&new=has+space+in&again=has+space+in&open=0", token);
        post("/password", cookie, body, 400, "without spaces");
        snprintf(body, sizeof(body), "t=%s&new=12345678901234567&again=12345678901234567&open=0", token);
        post("/password", cookie, body, 400, "8 to 16");
        snprintf(body, sizeof(body), "t=nope&new=longenough1&again=longenough1&open=0");
        post("/password", cookie, body, 400, "out of date");
        snprintf(body, sizeof(body), "t=%s&new=&again=&open=0", token);
        post("/password", cookie, body, 200, "Nothing to change");
        assert(password_submits == 0);
        snprintf(body, sizeof(body), "t=%s&new=longenough1&again=longenough1&open=0", token);
        post("/password", NULL, body, 401, NULL);
        assert(password_submits == 0);
        post("/password", cookie, body, 200, "Set-Cookie: auth_token=");
        assert(password_submits == 1 && !strcmp(new_password, "longenough1") && new_open == 0);
        // the old session is gone, the new one and the new password work
        snprintf(r, sizeof(r), "GET / HTTP/1.1\r\n%s\r\n", cookie);
        cookie = cookie_line();
        request(r, 1000, 303, NULL);
        snprintf(r, sizeof(r), "GET / HTTP/1.1\r\n%s\r\n", cookie);
        request(r, 1000, 200, NULL);
        post("/login", NULL, "password=d37qtsp979", 403, NULL);
        post("/login", NULL, "password=longenough1", 303, NULL);

        // the pair button: needs the log-in and the page's token
        snprintf(body, sizeof(body), "t=%s&mode=0", token);
        post("/bt-pair", NULL, body, 401, NULL);
        post("/bt-pair", cookie, "t=bad", 400, NULL);
        assert(pair_windows == 0);
        post("/bt-pair", cookie, body, 200, "Pairing open");
        assert(pair_windows == 1);
        snprintf(r, sizeof(r), "GET / HTTP/1.1\r\n%s\r\n", cookie);
        request(r, 1000, 200, "formaction=/bt-pair");

        // firmware from the internet: check, then the page offers what was found
        request(r, 1000, 200, "Latest release: <b>not looked for yet</b>");
        assert(!strstr(last_out, "formaction=/update-install"));
        post("/update-check", cookie, "t=bad", 400, NULL);
        post("/update-install", cookie, body, 409, "check first");
        assert(net_checks == 0 && net_installs == 0);
        post("/update-check", cookie, body, 303, "Location: /?saved=update#update");
        assert(net_checks == 1);
        net_latest = "0.9.1"; net_newer = 1;
        request(r, 1000, 200, "<button formaction=/update-install>Install 0.9.1</button>");
        net_newer = 0;
        request(r, 1000, 200, "Latest release: <b>0.9.1</b>");
        assert(!strstr(last_out, "formaction=/update-install"));
        net_newer = -1;
        request(r, 1000, 200, "Install release 0.9.1</button>");
        post("/update-install", cookie, body, 303, "Location: /?saved=update#update");
        assert(net_installs == 1);
        post("/update-install", NULL, body, 401, NULL);
        net_latest = ""; net_newer = 0;

        // log out
        snprintf(body, sizeof(body), "t=%s", token);
        post("/logout", cookie, "t=bad", 400, NULL);
        post("/logout", cookie, body, 303, "Location: /\r\n");
        request(r, 1000, 303, "Location: /login");

        // no password asked for: everything is open, and back
        post("/login", NULL, "password=longenough1", 303, NULL);
        cookie = cookie_line();
        snprintf(body, sizeof(body), "t=%s&new=&again=&open=1", token);
        post("/password", cookie, body, 200, "no longer asks");
        assert(password_submits == 2 && new_open == 1 && !strcmp(current.page_password, "longenough1"));
        request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "<option value=1 selected>no password");
        assert(!strstr(last_out, "action=/logout"));
        request("GET /login HTTP/1.1\r\n\r\n", 1000, 303, "Location: /\r\n");
        snprintf(body, sizeof(body), "t=%s&open=0", token);
        post("/password", NULL, body, 200, "asks for the page password");
        request("GET / HTTP/1.1\r\n\r\n", 1000, 303, NULL);

        // five wrong passwords lock the address out
        for (int i = 0; i < 5; i++)
            post("/login", NULL, "password=wrongwrong", 403, "not the page password");
        post("/login", NULL, "password=longenough1", 403, "Too many wrong");
        fake_now_us += 31000000ull;
        post("/login", NULL, "password=longenough1", 303, NULL);
    }
    strcpy(current.page_password, "d37qtsp979");
    join_mode = 0;

    printf("POST /settings\n");
    {
        char body[512];
        snprintf(body, sizeof(body), "t=%s&mode=2&amiga_port1=3&wifi_mode=2&wifi_ssid=My+Net%%21&wifi_password=secret%%26123&kb_help=4&ota_needs_boot=0", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 13, 200, "joins");
        assert(submits == 1);
        assert(submitted.mode == 2 && submitted.amiga_port[0] == 3 && submitted.wifi_mode == 2 && submitted.kb_help == 4);
        assert(strcmp(submitted.wifi_ssid, "My Net!") == 0);
        assert(strcmp(submitted.wifi_password, "secret&123") == 0);
        // the page may switch the BOOT press off (the owner's choice)
        assert(submitted.ota_needs_boot == 0);
        assert(strcmp(submitted.page_password, "d37qtsp979") == 0);

        // pad combos: the form carries them whole; a partial form leaves them be
        current.pad_combo[5].button = 9; current.pad_combo[5].key = 0x2c;
        snprintf(body, sizeof(body), "t=%s&mode=1", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 1000, 303, "Location: /?saved");
        request("GET /?saved HTTP/1.1\r\n\r\n", 1000, 200, "</h1><p><b>-</b>");
        // a group's own save button: back to that group, open, with the note in it
        snprintf(body, sizeof(body), "t=%s&g=display", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 1000, 303, "Location: /?saved=display#display");
        request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "<details id=display>");
        request("GET /?saved=display HTTP/1.1\r\n\r\n", 1000, 200, "<details open id=display>");
        assert(strstr(last_out, "<button name=g value=display>Save</button> <b>-</b>") && !strstr(last_out, "</h1><p><b>"));
        request("GET /?saved=save HTTP/1.1\r\n\r\n", 1000, 200, "<button name=g value=save>Save</button> <b>-</b>");
        // a name the page does not have: the note at the top; one that will not do: as no name
        request("GET /?saved=nosuch HTTP/1.1\r\n\r\n", 1000, 200, "</h1><p><b>-</b>");
        request("GET /?saved=%22%3E HTTP/1.1\r\n\r\n", 1000, 200, "</h1><p><b>-</b>");
        snprintf(body, sizeof(body), "t=%s&g=a%%0d%%0aX-Bad:1", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 1000, 303, "Location: /?saved\r\n");
        assert(!strstr(last_out, "X-Bad"));
        // the main loop still at it: a plain page is not held up (the held one is tried on the board)
        page_busy_now = true;
        request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "<h2>Settings</h2>");
        page_busy_now = false;
        assert(submitted.pad_combo[5].button == 9 && submitted.pad_combo[5].key == 0x2c);
        snprintf(body, sizeof(body), "t=%s&combos=1&c1b=6&c1d=1&c1f=1&c1k=&c2b=7&c2k=+Space&c3b=0&c3u=1&c3k=f1&c4b=16&c4k=0x64&c5b=1&c5k=Q", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 17, 303, NULL);
        assert(submitted.pad_combo[0].button == 6 && submitted.pad_combo[0].outputs == (2 | 16) && submitted.pad_combo[0].key == 0);
        assert(submitted.pad_combo[1].button == 7 && submitted.pad_combo[1].outputs == 0 && submitted.pad_combo[1].key == 0x2c);
        assert(submitted.pad_combo[2].button == 0 && submitted.pad_combo[2].outputs == 0 && submitted.pad_combo[2].key == 0);
        assert(submitted.pad_combo[3].button == 16 && submitted.pad_combo[3].key == 0x64);
        assert(submitted.pad_combo[4].button == 1 && submitted.pad_combo[4].key == 0x14);
        assert(submitted.pad_combo[5].button == 0 && submitted.pad_combo[5].key == 0);
        // the auto tick and the rate
        snprintf(body, sizeof(body), "t=%s&combos=1&c1b=6&c1f=1&c1a=1&pad_autofire=4", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        { settings_t keep = submitted;
        request(req, 1000, 303, "");
        assert(submitted.pad_combo[0].outputs == (0x10 | SETTINGS_PAD_COMBO_AUTO) && submitted.pad_autofire == SETTINGS_PAD_AUTOFIRE_20);
        submitted = keep; }
        snprintf(body, sizeof(body), "t=%s&combos=1&c1b=17", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 1000, 400, "no such pad button");
        snprintf(body, sizeof(body), "t=%s&combos=1&c1b=1&c1k=spce", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 1000, 400, "no such key");
        // the page shows them
        current.pad_combo[0] = submitted.pad_combo[0]; current.pad_combo[1] = submitted.pad_combo[1];
        request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "<option value=6 selected>6 R1");
        assert(strstr(last_out, "name=c1d value=1 checked") && strstr(last_out, "name=c1f value=1 checked"));
        assert(!strstr(last_out, "name=c1u value=1 checked") && strstr(last_out, "name=c2k size=7 maxlength=9 list=keys value=\"space\""));
        memset(current.pad_combo, 0, sizeof(current.pad_combo));

        // pad profiles: save the form's pad part under a name, load, delete
        memset(fake_flash, 0xff, sizeof(fake_flash));
        {
            // a record as the 16-slot firmware wrote it is carried over, for any machine
            uint8_t old[16 + 16 * 33 + 4]; uint32_t head[4] = { 0x50484141u, 1, 16 * 33, 7 }, crc = UINT32_MAX;
            profile_t fresh;
            memset(old, 0, sizeof(old)); memcpy(old, head, 16);
            strcpy((char *)old + 16 + 2 * 33, "Old one"); old[16 + 2 * 33 + 13] = 1; old[16 + 2 * 33 + 15] = 6; old[16 + 2 * 33 + 16] = 0x12;
            for (size_t k = 0; k < sizeof(old) - 4; k++) { crc ^= old[k]; for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0); }
            crc = ~crc; memcpy(old + sizeof(old) - 4, &crc, 4);
            memcpy(fake_flash + FLASH_MAP_PROFILES_OFFSET + 4096, old, sizeof(old));
            profiles_init();
            assert(profiles_count() == 1 && profiles_find("Old one") == 2 && profiles_get(2)->machine == PROFILE_FOR_ANY);
            assert(profiles_get(2)->pad_triangle == 1 && profiles_get(2)->combo[0].button == 6 && profiles_get(2)->combo[0].outputs == 0x12);
            profiles_from_settings(&fresh, "New one", PROFILE_FOR_C64, &current);
            assert(profiles_put(&fresh) == 0);
            profiles_init();
            assert(profiles_count() == 2 && profiles_find("Old one") == 2 && profiles_get(0)->machine == PROFILE_FOR_C64);
            // offered by machine: the c64 one not in amiga mode, both in c64 and usb mode
            assert(!profiles_shown(profiles_get(0), SETTINGS_MODE_AMIGA) && profiles_shown(profiles_get(0), SETTINGS_MODE_C64)
                && profiles_shown(profiles_get(0), SETTINGS_MODE_USB) && profiles_shown(profiles_get(2), SETTINGS_MODE_AMIGA));
            assert(profiles_count_shown(SETTINGS_MODE_AMIGA) == 1 && profiles_count_shown(SETTINGS_MODE_C64) == 2);
            {
                // each mode has its own: c64 with "New one", over to the amiga (none: the combos go), and back
                settings_t was = current, next;
                was.mode = SETTINGS_MODE_C64; was.pad_profile = 1; was.pad_combo[0].button = 3; memset(was.pad_profile_mode, 0, 3);
                next = was; next.mode = SETTINGS_MODE_AMIGA; profiles_follow_mode(&next, &was);
                assert(next.pad_profile == 0 && next.pad_combo[0].button == 0 && next.pad_profile_mode[SETTINGS_MODE_C64] == 1);
                was = next; next.mode = SETTINGS_MODE_C64; profiles_follow_mode(&next, &was);
                assert(next.pad_profile == 1 && next.pad_profile_mode[SETTINGS_MODE_AMIGA] == 0);
                // no profiles in play: a change of mode leaves the combos alone
                was = current; was.pad_profile = 0; was.pad_combo[0].button = 3; memset(was.pad_profile_mode, 0, 3);
                next = was; next.mode = (uint8_t)!was.mode; profiles_follow_mode(&next, &was);
                assert(next.pad_combo[0].button == 3 && next.pad_profile == 0);
                // the same mode: just noted
                was = current; next = was; next.pad_profile = 3; profiles_follow_mode(&next, &was);
                assert(next.pad_profile_mode[was.mode] == 3);
            }
            memset(fake_flash, 0xff, sizeof(fake_flash));
        }
        {
            // a record as the 32-slot firmware before the autofire rate wrote it: carried over, machine kept, 10 a second
            static uint8_t old[16 + 32 * 34 + 4]; uint32_t head[4] = { 0x50484141u, 2, 32 * 34, 9 }, crc = UINT32_MAX;
            memset(old, 0, sizeof(old)); memcpy(old, head, 16);
            strcpy((char *)old + 16 + 5 * 34, "Two"); old[16 + 5 * 34 + 13] = 1; old[16 + 5 * 34 + 15] = 6; old[16 + 5 * 34 + 16] = 0x12;
            old[16 + 5 * 34 + 33] = PROFILE_FOR_C64;
            for (size_t k = 0; k < sizeof(old) - 4; k++) { crc ^= old[k]; for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0); }
            crc = ~crc; memcpy(old + sizeof(old) - 4, &crc, 4);
            memcpy(fake_flash + FLASH_MAP_PROFILES_OFFSET, old, sizeof(old));
            profiles_init();
            assert(profiles_count() == 1 && profiles_find("Two") == 5 && profiles_get(5)->machine == PROFILE_FOR_C64);
            assert(profiles_get(5)->pad_triangle == 1 && profiles_get(5)->combo[0].outputs == 0x12
                && profiles_get(5)->pad_autofire == SETTINGS_PAD_AUTOFIRE_10);
            {
                // a profile carries the rate and the auto tick there and back
                settings_t with = current, back = current; profile_t fresh;
                with.pad_autofire = SETTINGS_PAD_AUTOFIRE_20; with.pad_combo[0] = (settings_combo_t){ 6, 0x90, 0 };
                profiles_from_settings(&fresh, "Fast", PROFILE_FOR_ANY, &with);
                assert(profiles_put(&fresh) == 0);
                profiles_init();
                assert(profiles_count() == 2 && profiles_find("Two") == 5);
                profiles_to_settings(profiles_get(0), &back);
                assert(back.pad_autofire == SETTINGS_PAD_AUTOFIRE_20 && back.pad_combo[0].outputs == 0x90 && profiles_matches(profiles_get(0), &with)
                    && !profiles_matches(profiles_get(0), &current));
            }
            memset(fake_flash, 0xff, sizeof(fake_flash));
        }
        profiles_init();
        assert(profiles_count() == 0);
        request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "Profile: none");
        assert(!strstr(last_out, "formaction=/profile-load") && strstr(last_out, "formaction=/profile-save"));
        snprintf(body, sizeof(body), "t=%s&pad_triangle=1&pad_directions=2&combos=1&c1b=6&c1d=1&c1f=1&c2b=7&c2k=space&profile_for=0&profile_name=Blue+Max", token);
        post("/profile-save", NULL, body, 303, "Location: /?saved=combos#combos");
        assert(profiles_count() == 1 && current.pad_profile == 1 && current.pad_triangle == 1 && current.pad_combo[1].key == 0x2c);
        snprintf(body, sizeof(body), "t=%s&pad_triangle=0&pad_directions=0&combos=1&c1b=5&c1u=1&profile_for=0&profile_name=jumper", token);
        post("/profile-save", NULL, body, 303, "Location: /?saved=combos#combos");
        assert(profiles_count() == 2 && current.pad_profile == 2 && current.pad_combo[0].button == 5 && current.pad_combo[1].button == 0);
        request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "Profile: <b>jumper</b><label>");
        assert(strstr(last_out, "<option value=1>Blue Max<option value=2 selected>jumper</select>"));
        // the same name again: saved over, not a third
        snprintf(body, sizeof(body), "t=%s&combos=1&c1b=5&c1u=1&c1f=1&profile_for=0&profile_name=jumper", token);
        post("/profile-save", NULL, body, 303, "Location: /?saved=combos#combos");
        assert(profiles_count() == 2 && profiles_get(1)->combo[0].outputs == (1 | 16));
        // edited without saving the profile: the page says so
        current.pad_combo[0].outputs = 1;
        request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "<b>jumper</b> (changed since)");
        // load the other one
        snprintf(body, sizeof(body), "t=%s&mode=2&profile=1&profile_for=0&profile_name=ignored", token);
        post("/profile-load", NULL, body, 303, "Location: /?saved=combos#combos");
        assert(current.pad_profile == 1 && current.pad_triangle == 1 && current.pad_directions == 2 && current.mode == 0);
        assert(current.pad_combo[0].button == 6 && current.pad_combo[0].outputs == (2 | 16) && current.pad_combo[1].key == 0x2c);
        // they survive a restart, in the flash
        profiles_init();
        assert(profiles_count() == 2 && !strcmp(profiles_get(0)->name, "Blue Max") && profiles_find("jumper") == 1);
        // refusals
        snprintf(body, sizeof(body), "t=%s&profile_for=0&profile_name=", token);
        post("/profile-save", NULL, body, 400, "1 to 12");
        snprintf(body, sizeof(body), "t=%s&profile_for=0&profile_name=thirteen-char", token);
        post("/profile-save", NULL, body, 400, "1 to 12");
        snprintf(body, sizeof(body), "t=%s&profile_for=0&profile_name=a%%3Cb", token);
        post("/profile-save", NULL, body, 400, "1 to 12");
        snprintf(body, sizeof(body), "t=%s&profile_name=nomachine", token);
        post("/profile-save", NULL, body, 400, "which machine");
        snprintf(body, sizeof(body), "t=%s&profile_for=3&profile_name=nomachine", token);
        post("/profile-save", NULL, body, 400, "which machine");
        snprintf(body, sizeof(body), "t=bad&profile_for=0&profile_name=x");
        post("/profile-save", NULL, body, 400, "out of date");
        snprintf(body, sizeof(body), "t=%s&profile=7", token);
        post("/profile-load", NULL, body, 400, "no such pad profile");
        snprintf(body, sizeof(body), "t=%s&profile=x", token);
        post("/profile-delete", NULL, body, 400, "no such pad profile");
        snprintf(body, sizeof(body), "t=bad&profile=1");
        post("/profile-delete", NULL, body, 400, "out of date");
        // delete the loaded one
        snprintf(body, sizeof(body), "t=%s&profile=1", token);
        post("/profile-delete", NULL, body, 303, "Location: /?saved=combos#combos");
        assert(profiles_count() == 1 && current.pad_profile == 0 && current.pad_combo[0].button == 6);
        {
            // a profile as a file to keep, and one put in from a file
            int slot = -1;
            for (unsigned i = 0; i < PROFILES_MAX; i++) if (profiles_get(i)) slot = (int)i;
            assert(slot >= 0);
            snprintf(body, sizeof(body), "t=%s&pad_swap=1&profile=%d", token, slot + 1);
            post("/profile-file", NULL, body, 200, "Content-Disposition: attachment; filename=\"");
            assert(strstr(last_out, "text/plain") && strstr(last_out, "\r\n\r\nninepin-ux pad profile\nname=") && strstr(last_out, "\ncombo="));
            snprintf(body, sizeof(body), "t=bad&profile=%d", slot + 1);
            post("/profile-file", NULL, body, 400, "out of date");
            snprintf(body, sizeof(body), "t=%s&profile=31", token);
            post("/profile-file", NULL, body, 400, "no such pad profile");

            profile_add(token, false, "ninepin-ux pad profile\r\nname=From file\r\nmachine=c64\r\ncombo=r1 down fire1 auto\r\ncombo=l2 key=space\r\n",
                303, "Location: /?saved=combos#combos");
            assert(profiles_count() == 2 && profiles_find("From file") >= 0);
            {
                profile_t const *got = profiles_get((unsigned)profiles_find("From file"));
                assert(got->machine == PROFILE_FOR_C64 && got->combo[0].button == 6 && got->combo[0].outputs == (0x02 | 0x10 | 0x80)
                    && got->combo[1].button == 7 && got->combo[1].key == 0x2c && got->pad_autofire == SETTINGS_PAD_AUTOFIRE_10);
            }
            // one of that name is there: only with the tick
            profile_add(token, false, "ninepin-ux pad profile\nname=From file\ncombo=l1 up\n", 400, "tick replace");
            assert(profiles_get((unsigned)profiles_find("From file"))->combo[0].button == 6);
            profile_add(token, true, "ninepin-ux pad profile\nname=From file\ncombo=l1 up\n", 303, "Location: /?saved=combos#combos");
            assert(profiles_count() == 2 && profiles_get((unsigned)profiles_find("From file"))->combo[0].button == 5);
            // not a profile, no file, a stale page
            profile_add(token, false, "hello\n", 400, "not a pad profile");
            profile_add(token, false, "ninepin-ux pad profile\nname=x\ncombo=r1 sideways\n", 400, "Line 3");
            profile_add(token, false, "", 400, "Choose a profile file");
            profile_add("bad", false, "ninepin-ux pad profile\nname=y\n", 400, "out of date");
            assert(profiles_count() == 2);
            // the page has the buttons, and the form the file goes by
            request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "formaction=/profile-file");
            assert(strstr(last_out, "<form id=padd method=post action=/profile-add enctype=multipart/form-data>")
                && strstr(last_out, "name=file form=padd"));
            assert(profiles_remove((unsigned)profiles_find("From file")));
        }
        // thirty-two fit, the next is refused, saving over one still goes
        for (int i = 0; i < 31; i++) {
            snprintf(body, sizeof(body), "t=%s&profile_for=0&profile_name=game+%d", token, i);
            post("/profile-save", NULL, body, 303, "Location: /?saved=combos#combos");
        }
        assert(profiles_count() == 32);
        snprintf(body, sizeof(body), "t=%s&profile_for=0&profile_name=one+too+many", token);
        post("/profile-save", NULL, body, 400, "slot is in use");
        snprintf(body, sizeof(body), "t=%s&profile_for=0&profile_name=game+3", token);
        post("/profile-save", NULL, body, 303, "Location: /?saved=combos#combos");
        request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "<b>game 3</b>");
        printf("  page with 32 profiles: %zu bytes\n", strlen(last_out));
        profiles_init();
        assert(profiles_count() == 32);
        memset(current.pad_combo, 0, sizeof(current.pad_combo));
        current.pad_profile = 0; current.pad_triangle = 0; current.pad_directions = 0;

        {
            // type text: off as it comes, its own switch and a layout for the mode the board is in
            settings_t kept = current;
            request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "<h2 id=type>Type text</h2>");
            assert(strstr(last_out, "<option value=0 selected>off<option value=1>on") && !strstr(last_out, "action=/type enctype"));
            type_text(token, true, "hello", 403, "switched off");
            current.mode = SETTINGS_MODE_C64;
            snprintf(body, sizeof(body), "t=%s&type_on=1&type_layout=2", token);
            post("/type-set", NULL, body, 303, "Location: /?saved=type#type");
            assert(settings_type_enabled(&submitted) && settings_type_layout(&submitted, SETTINGS_MODE_C64) == SETTINGS_TYPE_LAYOUT_NORDIC
                && settings_type_layout(&submitted, SETTINGS_MODE_AMIGA) == 0 && settings_type_layout(&submitted, SETTINGS_MODE_USB) == 0);
            current = submitted;
            current.mode = SETTINGS_MODE_USB;
            snprintf(body, sizeof(body), "t=%s&type_on=1&type_layout=4", token);
            post("/type-set", NULL, body, 303, "Location: /?saved=type#type");
            assert(settings_type_layout(&submitted, SETTINGS_MODE_C64) == SETTINGS_TYPE_LAYOUT_NORDIC
                && settings_type_layout(&submitted, SETTINGS_MODE_USB) == SETTINGS_TYPE_LAYOUT_FR && submitted.type_text <= SETTINGS_TYPE_TEXT_MAX);
            current = submitted;
            snprintf(body, sizeof(body), "t=%s&type_on=1&type_layout=5", token);
            post("/type-set", NULL, body, 400, "That was not this page");
            snprintf(body, sizeof(body), "t=bad&type_on=1&type_layout=0");
            post("/type-set", NULL, body, 400, "out of date");
            // on: the page has the text box, with the layout of the mode
            current.mode = SETTINGS_MODE_C64;
            request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "action=/type enctype=multipart/form-data");
            assert(strstr(last_out, "Layout in C64 mode") && strstr(last_out, "<option value=2 selected>Finnish / Swedish"));
            // a text: lines end in one Return each, and one more at the end when asked for
            type_text(token, true, "10 PRINT \"HI\"\r\n20 GOTO 10", 303, "Location: /?saved=typed#typed");
            assert(!strcmp(typed_text, "10 PRINT \"HI\"\n20 GOTO 10\n") && !strcmp(typed_keymap, "fi"));
            type_text(token, false, "run\r\n", 303, "Location: /?saved=typed#typed");
            assert(!strcmp(typed_text, "run\n"));
            type_text(token, true, "run\r\n", 303, "Location: /?saved=typed#typed");
            assert(!strcmp(typed_text, "run\n"));
            type_text(token, false, "x", 303, "Location: /?saved=typed#typed");
            assert(!strcmp(typed_text, "x") && typed_len == 1);
            request("GET /?saved=typed HTTP/1.1\r\n\r\n", 1000, 200, "<b>Typed 1 characters.</b>");
            assert(!strstr(last_out, "action=/type-stop"));
            // refused: nothing, a stale page, one still being typed (which the page shows, with its stop)
            type_text(token, false, "", 400, "no text");
            type_text("bad", false, "x", 400, "out of date");
            typing = true;
            type_text(token, false, "y", 503, "still being typed");
            request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "<b>Typing: 3 of 9 characters so far.</b>");
            assert(strstr(last_out, "action=/type-stop"));
            snprintf(body, sizeof(body), "t=bad");
            post("/type-stop", NULL, body, 400, "out of date");
            snprintf(body, sizeof(body), "t=%s", token);
            post("/type-stop", NULL, body, 303, "Location: /?saved=typed#typed");
            assert(type_stops == 1 && !typing);
            {
                // more than the board takes at once
                static char big[3300]; memset(big, 'a', sizeof(big) - 1);
                type_text(token, false, big, 413, "more than the board takes");
            }
            current = kept; typed_len = 0;
        }

        // the self-test: asked for with its tick, one at a time, its report on the page
        request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "<h2 id=selftest>Self-test</h2>");
        assert(strstr(last_out, "name=sure value=1 required") && !strstr(last_out, "<pre style=\"white-space:pre-wrap\">pass"));
        snprintf(body, sizeof(body), "t=%s", token);
        post("/selftest", NULL, body, 400, "Tick the box");
        snprintf(body, sizeof(body), "t=bad&sure=1");
        post("/selftest", NULL, body, 400, "out of date");
        assert(selftests == 0);
        snprintf(body, sizeof(body), "t=%s&sure=1", token);
        post("/selftest", NULL, body, 303, "Location: /?saved=selftest#selftest");
        assert(selftests == 1);
        selftest_on = true;
        post("/selftest", NULL, body, 503, "running already");
        selftest_on = false;
        selftest_text = "pass  flash: 16 MB\nFAIL  de9 ports: port 2 pin 1 <not> seen\n";
        request("GET /?saved=selftest HTTP/1.1\r\n\r\n", 1000, 200, "pass  flash: 16 MB\nFAIL  de9 ports: port 2 pin 1 &lt;not&gt; seen");
        selftest_text = "";

        // the lag figures: shown as text, cleared with the page's token
        request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "<h2 id=lag>Lag</h2>");
        request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "bluetooth pad &gt; de9 &lt;12&gt;");
        post("/lag-reset", NULL, "t=wrong", 400, "out of date");
        assert(lag_resets == 0);
        snprintf(body, sizeof(body), "t=%s", http_server_token());
        post("/lag-reset", NULL, body, 303, "Location: /?saved=lag#lag");
        assert(lag_resets == 1);

        // the device name
        snprintf(body, sizeof(body), "t=%s&wifi_mode=1&device_name=Amiga-4000", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 1000, 200, "access point amiga-4000");
        assert(!strcmp(submitted.device_name, "amiga-4000"));
        snprintf(body, sizeof(body), "t=%s&device_name=-bad", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 1000, 400, "device name");
        snprintf(body, sizeof(body), "t=%s&device_name=a+b", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 1000, 400, "device name");
        snprintf(body, sizeof(body), "t=%s&device_name=sixteen-chars-xx", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 1000, 400, "device name");
        submits = 1;
        profile_ops = 0;

        snprintf(body, sizeof(body), "t=%s&mode=9", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 1000, 400, "no such value");
        snprintf(body, sizeof(body), "t=bad&mode=1");
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 1000, 400, "out of date");
        snprintf(body, sizeof(body), "t=%s&wifi_password=short", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        request(req, 1000, 400, "8 to 63");
        snprintf(body, sizeof(body), "t=%s&wifi_open=1&wifi_password=ignoredxx", token);
        snprintf(req, sizeof(req), "POST /settings HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);
        strcpy(current.wifi_password, "oldpassword");
        request(req, 1000, 200, NULL);
        assert(submitted.wifi_password[0] == 0);
        current.wifi_password[0] = 0;
        assert(submits == 2);
    }

    printf("POST /update multipart, 2.5 MB\n");
    {
        size_t file_len = 2500000 + 17;
        uint8_t *file = malloc(file_len);
        char const *boundary = "----geckoformboundary1234567890abcdef";
        char head[512], tailstr[128];
        size_t hl, tl, total;
        uint8_t *all;
        size_t chunks[] = { 1460, 536, 1, 7, 4000 };
        for (size_t i = 0; i < file_len; i++) file[i] = (uint8_t)(rand() & 0xff);
        // put a decoy near the end: "\r\n--" without the full boundary
        memcpy(file + file_len - 10, "\r\n--abc", 7);
        received = malloc(file_len + 100);
        hl = (size_t)snprintf(head, sizeof(head), "--%s\r\nContent-Disposition: form-data; name=\"firmware\"; filename=\"a.uf2\"\r\nContent-Type: application/octet-stream\r\n\r\n", boundary);
        tl = (size_t)snprintf(tailstr, sizeof(tailstr), "\r\n--%s--\r\n", boundary);
        total = hl + file_len + tl;
        for (size_t k = 0; k < sizeof(chunks) / sizeof(chunks[0]); k++) {
            struct tcp_pcb *p = conn_new();
            size_t rl = (size_t)snprintf(req, sizeof(req), "POST /update?t=%s HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=%s\r\nContent-Length: %zu\r\n\r\n", token, boundary, total);
            all = malloc(rl + total);
            memcpy(all, req, rl); memcpy(all + rl, head, hl); memcpy(all + rl + hl, file, file_len); memcpy(all + rl + hl + file_len, tailstr, tl);
            received_len = 0; finishes = 0;
            deliver(p, all, rl + total, chunks[k]);
            check_response(p, 200, "got 2500017 bytes");
            assert(received_len == file_len && memcmp(received, file, file_len) == 0);
            assert(finishes == 1);
            assert(p->recved == rl + total);
            free(all);
        }
        // quoted boundary, no trailing crlf
        {
            struct tcp_pcb *p = conn_new();
            size_t rl;
            tl = (size_t)snprintf(tailstr, sizeof(tailstr), "\r\n--%s--", boundary);
            total = hl + 1000 + tl;
            rl = (size_t)snprintf(req, sizeof(req), "POST /update?t=%s HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=\"%s\"\r\nContent-Length: %zu\r\n\r\n", token, boundary, total);
            all = malloc(rl + total);
            memcpy(all, req, rl); memcpy(all + rl, head, hl); memcpy(all + rl + hl, file, 1000); memcpy(all + rl + hl + 1000, tailstr, tl);
            received_len = 0; finishes = 0;
            deliver(p, all, rl + total, 300);
            check_response(p, 200, "got 1000 bytes");
            assert(received_len == 1000 && memcmp(received, file, 1000) == 0);
            free(all);
        }
        // raw body
        {
            struct tcp_pcb *p = conn_new();
            size_t rl = (size_t)snprintf(req, sizeof(req), "POST /update?t=%s HTTP/1.1\r\nContent-Type: application/octet-stream\r\nContent-Length: %zu\r\n\r\n", token, file_len);
            all = malloc(rl + file_len);
            memcpy(all, req, rl); memcpy(all + rl, file, file_len);
            received_len = 0; finishes = 0;
            deliver(p, all, rl + file_len, 1460);
            check_response(p, 200, "got 2500017 bytes");
            assert(received_len == file_len && memcmp(received, file, file_len) == 0);
            free(all);
        }
        // refused part way: body drained, then the reason
        {
            struct tcp_pcb *p = conn_new();
            size_t rl = (size_t)snprintf(req, sizeof(req), "POST /update?t=%s HTTP/1.1\r\nContent-Length: %zu\r\n\r\n", token, file_len);
            all = malloc(rl + file_len);
            memcpy(all, req, rl); memcpy(all + rl, file, file_len);
            received_len = 0; finishes = 0; refuse_at = 10000;
            deliver(p, all, rl + file_len, 1460);
            check_response(p, 400, "Update not installed");
            assert(finishes == 1 && p->recved == rl + file_len);
            refuse_at = -1;
            free(all);
        }
        // bad token: drained, 403
        {
            struct tcp_pcb *p = conn_new();
            size_t rl = (size_t)snprintf(req, sizeof(req), "POST /update?t=nope HTTP/1.1\r\nContent-Length: %zu\r\n\r\n", (size_t)100000);
            all = calloc(1, rl + 100000);
            memcpy(all, req, rl);
            deliver(p, all, rl + 100000, 1460);
            check_response(p, 403, NULL);
            free(all);
        }
        // missing closing boundary
        {
            struct tcp_pcb *p = conn_new();
            size_t rl;
            total = hl + 1000;
            rl = (size_t)snprintf(req, sizeof(req), "POST /update?t=%s HTTP/1.1\r\nContent-Type: multipart/form-data; boundary=%s\r\nContent-Length: %zu\r\n\r\n", token, boundary, total);
            all = malloc(rl + total);
            memcpy(all, req, rl); memcpy(all + rl, head, hl); memcpy(all + rl + hl, file, 1000);
            finishes = 0; received_len = 0;
            deliver(p, all, rl + total, 512);
            check_response(p, 400, "ended early");
            assert(finishes == 0);
            free(all);
        }
        // no length
        request("POST /update HTTP/1.1\r\n\r\n", 1000, 411, NULL);
    }

    // ---------------- the management api
    printf("management api\n");
    {
        static char big[20000], r[24000];
        char const *KEY = "X-Ninepin-Key: abcdefgh23456789\r\n";
        size_t n;

        join_mode = 1;
        settings_defaults(&current);
        current.wifi_mode = SETTINGS_WIFI_JOIN;
        strcpy(current.wifi_ssid, "a<b>\"c");
        strcpy(current.device_name, "ninepint");
        strcpy(current.page_password, "d37qtsp979");
        assert(profiles_clear());

        // off: nothing answers, key or no key
        api("GET", "status", KEY, NULL, 503, "network management is off");
        current.net_manage = 1;
        api("GET", "status", KEY, NULL, 503, "network management is off");     // no key made yet
        strcpy(current.api_key, "abcdefgh23456789");
        api("GET", "status", NULL, NULL, 401, "api key is required");
        api("GET", "status", "X-Ninepin-Key: abcdefgh2345678\r\n", NULL, 403, "wrong api key");
        api("GET", "status", "X-Ninepin-Key: abcdefgh23456789x\r\n", NULL, 403, "wrong api key");
        api("GET", "status", "Authorization: Bearer abcdefgh23456789\r\n", NULL, 200, "\"amiga_unacked\": 7");
        api("GET", "status", KEY, NULL, 200, "\"started_by\": \"power \\\"on\\\"\"");
        assert(strstr(last_out, "\"display\": {\"found\": true, \"transfers\": 1234, \"failed\": 2}"));
        assert(strstr(last_out, "\"serial\": \"E66118604B5F64F6\"") && strstr(last_out, "\"name\": \"ninepin-64f6\""));
        assert(!strstr(last_out, "abcdefgh23456789") && !strstr(last_out, "d37qtsp979"));
        // the page password is not the key, and the access point has no management
        api("GET", "status", "X-KVMD-Passwd: d37qtsp979\r\n", NULL, 401, NULL);
        current.wifi_mode = SETTINGS_WIFI_AP;
        api("GET", "status", KEY, NULL, 503, NULL);
        current.wifi_mode = SETTINGS_WIFI_JOIN;
        api("GET", "nothing", KEY, NULL, 404, NULL);
        api("DELETE", "status", KEY, NULL, 405, NULL);

        // the log, as text
        api("GET", "log", KEY, NULL, 200, "[wifi] two \"x\"\n");
        assert(strstr(last_out, "Content-Type: text/plain"));

        // the settings by name
        api("GET", "settings", KEY, NULL, 200, "\"mode\": \"amiga\"");
        assert(strstr(last_out, "\"wifi_ssid\": \"a<b>\\\"c\"") && strstr(last_out, "\"device_name\": \"ninepint\""));
        assert(strstr(last_out, "\"wifi_password_set\": false") && strstr(last_out, "\"net_manage\": \"on\""));
        assert(strstr(last_out, "\"combo\": [], \"kb_remap\": [], \"ak_remap\": []"));
        assert(!strstr(last_out, "abcdefgh23456789") && !strstr(last_out, "d37qtsp979"));

        stores = 0;
        api("POST", "settings", KEY, "mode=c64&amiga_port1=cd32+pad&pad_autofire=20%20a%20second&mouse_speed=3", 200, "stored");
        assert(stores == 1 && stored.mode == SETTINGS_MODE_C64 && stored.amiga_port[0] == SETTINGS_AMIGA_PORT_CD32);
        assert(stored.pad_autofire == SETTINGS_PAD_AUTOFIRE_20 && stored.mouse_speed == 3 && !stored_keep);
        assert(stored.net_manage == 1 && !strcmp(stored.api_key, "abcdefgh23456789"));
        api("POST", "settings", KEY, "mode=amiga", 200, "stored");
        api("POST", "settings", KEY, "mode=amigaa", 400, "mode: no such value");
        api("POST", "settings", KEY, "mode=9", 400, "mode: no such value");
        api("POST", "settings", KEY, "moode=amiga", 400, "moode: no such setting");
        api("POST", "settings", KEY, "", 400, NULL);
        api("POST", "settings", KEY, "net_manage=off", 400, "on the board or its page only");
        api("POST", "settings", KEY, "api_key=aaaaaaaaaaaaaaaa", 400, "on the board or its page only");
        // a BOOT press for updates is switched off at the board only; on is anyone's
        api("POST", "settings", KEY, "ota_needs_boot=no", 400, "switched off on the board or its page only");
        current.ota_needs_boot = 0;
        api("POST", "settings", KEY, "ota_needs_boot=yes", 200, NULL);
        assert(stored.ota_needs_boot == 1);
        assert(stores == 3);

        // a network: tried unless told to keep it
        api("POST", "settings", KEY, "wifi_ssid=home+net&wifi_password=12345678&wifi_mode=join+network", 200, NULL);
        assert(!strcmp(stored.wifi_ssid, "home net") && !strcmp(stored.wifi_password, "12345678") && !stored_keep);
        api("POST", "settings?keep=1", KEY, "wifi_ssid=far&wifi_password=", 200, NULL);
        assert(!strcmp(stored.wifi_ssid, "far") && !stored.wifi_password[0] && stored_keep);
        api("POST", "settings", KEY, "wifi_password=short", 400, "8 to 63");
        api("POST", "settings", KEY, "device_name=Nine-Pin", 200, NULL);
        assert(!strcmp(stored.device_name, "nine-pin"));
        api("POST", "settings", KEY, "device_name=-x", 400, "device name");
        api("GET", "settings", KEY, NULL, 200, "\"wifi_password_set\": false");
        assert(!strstr(last_out, "12345678"));

        // the page password can be set, never read
        api("POST", "settings", KEY, "page_password=longenough1&page_password_asked=no", 200, NULL);
        assert(!strcmp(stored.page_password, "longenough1") && stored.page_open == 1);
        api("POST", "settings", KEY, "page_password=short", 400, NULL);
        api("POST", "settings", KEY, "page_password_asked=yes", 200, NULL);
        assert(stored.page_open == 0 && !strcmp(stored.page_password, "longenough1"));

        // combos, remaps, the type text layouts
        api("POST", "settings", KEY, "combo=l1+fire1&combo=r2+down+fire1+auto+key%3Dspace&kb_remap=capslock+0x63"
            "&kb_remap=f12+off&ak_remap=0x5f+f11&type_text=on&type_layout_c64=German", 200, NULL);
        assert(stored.pad_combo[0].button == 5 && stored.pad_combo[0].outputs == 0x10);
        assert(stored.pad_combo[1].button == 8 && stored.pad_combo[1].key == 0x2c && stored.pad_combo[1].outputs == 0x92);
        assert(!stored.pad_combo[2].button);
        assert(stored.kb_remap[0].source == 0x39 && stored.kb_remap[0].target == 0x63);
        assert(stored.kb_remap[1].source == 0x45 && stored.kb_remap[1].target == 0xff && !stored.kb_remap[2].source);
        assert(stored.ak_remap[0].source == 0x60 && stored.ak_remap[0].target == 0x44);
        assert(settings_type_enabled(&stored) && settings_type_layout(&stored, SETTINGS_MODE_C64) == 3);
        api("GET", "settings", KEY, NULL, 200, "\"combo\": [\"l1 fire1\", \"r2 down fire1 auto key=space\"]");
        assert(strstr(last_out, "\"kb_remap\": [\"capslock 0x63\", \"f12 off\"], \"ak_remap\": [\"0x5f f11\"]"));
        assert(strstr(last_out, "\"type_text\": \"on\"") && strstr(last_out, "\"type_layout_c64\": \"German\""));
        api("POST", "settings", KEY, "combo=none&kb_remap=none", 200, NULL);
        assert(!stored.pad_combo[0].button && !stored.kb_remap[0].source && stored.ak_remap[0].source == 0x60);
        api("POST", "settings", KEY, "combo=l9+fire1", 400, "combo");
        api("POST", "settings", KEY, "kb_remap=capslock", 400, "kb_remap");
        api("POST", "settings", KEY, "combo=l1&combo=l2&combo=r1&combo=r2&combo=l3&combo=r3&combo=home", 400, "more combos");

        // pad profiles
        api("GET", "profiles", KEY, NULL, 200, "\"profiles\": [");
        api("POST", "profiles", KEY, "ninepin-ux pad profile\nname=api one\nmachine=c64\ncombo=r1 down fire1\n", 200, "profile api one stored");
        assert(profiles_find("api one") >= 0);
        api("POST", "profiles", KEY, "name=nohead\n", 400, "not a pad profile");
        api("GET", "profiles", KEY, NULL, 200, "{\"name\": \"api one\", \"machine\": \"c64\", \"loaded\": false}");
        api("GET", "profiles/api%20one", KEY, NULL, 200, "name=api one\nmachine=c64\n");
        assert(strstr(last_out, "combo=r1 down fire1\n") && strstr(last_out, "Content-Type: text/plain"));
        api("POST", "profiles/api%20one/load", KEY, NULL, 200, "profile api one loaded, stored");
        assert(stored.pad_combo[0].button == 6 && stored.pad_profile == profiles_find("api one") + 1);
        api("GET", "profiles", KEY, NULL, 200, "\"loaded\": true");
        api("GET", "profiles/nobody", KEY, NULL, 404, NULL);
        api("POST", "profiles/nobody/load", KEY, NULL, 404, NULL);
        api("DELETE", "profiles/api%20one", KEY, NULL, 200, "profile api one deleted, stored");
        assert(profiles_find("api one") < 0 && stored.pad_profile == 0);
        api("DELETE", "profiles/api%20one", KEY, NULL, 404, NULL);

        // the whole board as a file, out and in again
        api("POST", "settings", KEY, "combo=l1+fire1&kb_remap=capslock+0x63&mode=amiga", 200, NULL);
        api("POST", "profiles", KEY, "ninepin-ux pad profile\nname=keep me\ncombo=l2 key=space\n", 200, NULL);
        api("GET", "config", KEY, NULL, 200, "ninepin-ux settings\n# ninepin-64f6, firmware dev\n");
        assert(strstr(last_out, "\nmode=amiga\n") && strstr(last_out, "\ndevice_name=nine-pin\nwifi_ssid=far\n"));
        assert(strstr(last_out, "\ncombo=l1 fire1\nkb_remap=capslock 0x63\nak_remap=0x5f f11\n"));
        assert(strstr(last_out, "\n\nninepin-ux pad profile\nname=keep me\n") && strstr(last_out, "page_password_asked=yes\n"));
        assert(!strstr(last_out, "longenough1") && !strstr(last_out, "abcdefgh23456789") && !strstr(last_out, "api_key"));
        snprintf(big, sizeof(big), "%s", strstr(last_out, "\r\n\r\n") + 4);

        // changed on the board, then the file brings it back; the name and the network stay
        settings_defaults(&current);
        current.wifi_mode = SETTINGS_WIFI_JOIN; current.net_manage = 1; current.ota_needs_boot = 1;
        strcpy(current.api_key, "abcdefgh23456789"); strcpy(current.device_name, "other"); strcpy(current.wifi_ssid, "here");
        assert(profiles_remove((unsigned)profiles_find("keep me")));
        stores = 0;
        api("POST", "config", KEY, big, 200, "stored; 1 profile; ");
        assert(stores == 1 && stored.pad_combo[0].button == 5 && stored.kb_remap[0].source == 0x39 && stored.ak_remap[0].source == 0x60);
        assert(!strcmp(stored.device_name, "other") && !strcmp(stored.wifi_ssid, "here") && profiles_find("keep me") >= 0);
        assert(settings_type_layout(&stored, SETTINGS_MODE_C64) == 3 && !settings_type_enabled(&stored));
        api("POST", "config?identity=1&keep=1", KEY, big, 200, "stored; 1 profile");
        assert(!strcmp(stored.device_name, "nine-pin") && !strcmp(stored.wifi_ssid, "far") && stored_keep);
        // the switches a file never moves
        api("POST", "config", KEY, "ninepin-ux settings\nnet_control=on\nota_needs_boot=no\nnet_manage=off\nmode=usb\n", 200, "3 lines left to the board");
        assert(stored.mode == SETTINGS_MODE_USB && !stored.net_control && stored.ota_needs_boot && stored.net_manage);
        api("POST", "config", KEY, "mode=usb\n", 400, "not a settings file");
        api("POST", "config", KEY, "ninepin-ux settings\nmode=usb\nmodem=1\n", 400, "Line 3: modem: no such setting.");
        api("POST", "config", KEY, "ninepin-ux settings\nninepin-ux pad profile\nname=a\nninepin-ux pad profile\nname=a\n", 400, "there twice");

        // one too big for the request buffer goes through the page buffer: a board full of profiles
        n = (size_t)snprintf(big, sizeof(big), "ninepin-ux settings\r\nmode=c64\r\n");
        for (unsigned i = 0; i < 31; i++)
            n += (size_t)snprintf(big + n, sizeof(big) - n, "\r\nninepin-ux pad profile\r\nname=bulk %u\r\nmachine=amiga\r\n"
                "directions=dpad\r\ntriangle=autofire\r\nautofire=15\r\ncombo=l1 up down left right fire1 fire2 fire3 auto key=backspace\r\n"
                "combo=r1 fire2 key=f10\r\ncombo=l2 fire3\r\ncombo=r2 key=enter\r\ncombo=home key=esc\r\ncombo=touchpad auto fire1\r\n", i);
        assert(n > 6000);
        api("POST", "config", KEY, big, 200, "stored; 31 profiles");
        assert(profiles_count() == 32 && stored.mode == SETTINGS_MODE_C64 && profiles_get((unsigned)profiles_find("bulk 30"))->combo[5].button == 14);
        api("GET", "config", KEY, NULL, 200, "name=bulk 30\n");
        api("GET", "profiles", KEY, NULL, 200, "\"free\": 0");
        api("POST", "profiles", KEY, "ninepin-ux pad profile\nname=one more\n", 409, "every pad profile slot");
        api("POST", "config", KEY, "ninepin-ux settings\nninepin-ux pad profile\nname=one more\n", 409, "do not all fit");
        // and the page still fits with every slot taken
        current.page_open = 1;
        request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "Network management");
        current.page_open = 0;
        snprintf(r, sizeof(r), "POST /api/ninepin/config HTTP/1.1\r\n%sContent-Length: 40000\r\n\r\n", KEY);
        {
            struct tcp_pcb *p = conn_new();
            char *all = calloc(1, strlen(r) + 40000);
            memcpy(all, r, strlen(r)); memset(all + strlen(r), 'x', 40000);
            deliver(p, all, strlen(r) + 40000, 1460);
            check_response(p, 413, "too large");
            free(all);
        }

        // the self-test, bluetooth, updates
        api("GET", "selftest", KEY, NULL, 200, "\"running\": false");
        selftests = 0;
        api("POST", "selftest", KEY, NULL, 400, "sure=1");
        api("POST", "selftest?sure=1", KEY, NULL, 200, NULL);
        assert(selftests == 1);
        pair_windows = 0; bt_forgets = 0;
        api("POST", "bt/pair", KEY, NULL, 200, "2 minutes");
        api("POST", "bt/forget", KEY, NULL, 400, "sure=1");
        api("POST", "bt/forget?sure=1", KEY, NULL, 200, "forgotten");
        assert(pair_windows == 1 && bt_forgets == 1);
        api("GET", "update", KEY, NULL, 200, "\"firmware\": \"dev\"");
        assert(strstr(last_out, "\"needs_boot\": true"));
        net_checks = 0;
        api("POST", "update/check", KEY, NULL, 200, NULL);
        assert(net_checks == 1);

        // a firmware over the api: the key lets it in, the update side decides the rest
        {
            size_t file_len = 300000;
            uint8_t *file = malloc(file_len), *all;
            struct tcp_pcb *p;
            size_t rl;

            for (size_t i = 0; i < file_len; i++) file[i] = (uint8_t)(rand() & 0xff);
            free(received); received = malloc(file_len + 100);
            for (int pass = 0; pass < 3; pass++) {
                rl = (size_t)snprintf(r, sizeof(r), "POST /api/ninepin/update/upload HTTP/1.1\r\n%sContent-Length: %zu\r\n\r\n",
                    (pass == 0) ? KEY : (pass == 1) ? "" : "X-Ninepin-Key: wrongwrongwrong12\r\n", file_len);
                all = malloc(rl + file_len);
                memcpy(all, r, rl); memcpy(all + rl, file, file_len);
                received_len = 0; finishes = 0;
                p = conn_new();
                deliver(p, all, rl + file_len, 1460);
                if (pass == 0) {
                    check_response(p, 200, "{\"ok\": true, \"result\": {\"note\": \"got 300000 bytes\"}}");
                    assert(received_len == file_len && !memcmp(received, file, file_len) && finishes == 1);
                } else {
                    check_response(p, (pass == 1) ? 401 : 403, "\"ok\": false");
                    assert(!received_len && !finishes);
                }
                assert(strstr(p->out, "Content-Type: application/json"));
                free(all);
            }
            free(file);
        }

        // the settings as new: the way in stays
        strcpy(current.device_name, "ninepint"); strcpy(current.wifi_ssid, "home"); strcpy(current.wifi_password, "12345678");
        strcpy(current.page_password, "d37qtsp979"); current.mode = SETTINGS_MODE_C64; current.pad_swap = 1;
        api("POST", "reset-settings", KEY, NULL, 400, "sure=1");
        api("POST", "reset-settings?sure=1", KEY, NULL, 200, "settings reset");
        assert(stored.mode == SETTINGS_MODE_AMIGA && !stored.pad_swap && !profiles_count() && stored_keep);
        assert(!strcmp(stored.device_name, "ninepint") && !strcmp(stored.wifi_ssid, "home") && !strcmp(stored.wifi_password, "12345678"));
        assert(stored.wifi_mode == SETTINGS_WIFI_JOIN && stored.net_manage && !strcmp(stored.api_key, "abcdefgh23456789"));
        assert(!strcmp(stored.page_password, "d37qtsp979"));
        api("GET", "status", KEY, NULL, 200, "\"last_request\": \"settings reset\"");

        // the page's own forms for the same
        current.page_open = 1;
        request("GET / HTTP/1.1\r\n\r\n", 1000, 200, "<code>abcdefgh23456789</code>");
        assert(strstr(last_out, "action=/config-restore") && strstr(last_out, "name=wifi_keep"));
        snprintf(req, sizeof(req), "t=%s&manage=0", token);
        post("/manage", NULL, req, 303, "Location: /?saved=manage#manage");
        manage_task();
        assert(!current.net_manage && !strcmp(current.api_key, "abcdefgh23456789"));
        api("GET", "status", KEY, NULL, 503, NULL);
        snprintf(req, sizeof(req), "t=%s&manage=1", token);
        post("/manage", NULL, req, 303, NULL);
        manage_task();
        assert(current.net_manage);
        snprintf(req, sizeof(req), "t=%s&manage=1&newkey=1", token);
        post("/manage", NULL, req, 303, NULL);
        manage_task();
        assert(strcmp(current.api_key, "abcdefgh23456789") && strlen(current.api_key) == 16);
        api("GET", "status", KEY, NULL, 403, NULL);
        strcpy(current.api_key, "abcdefgh23456789");
        post("/manage", NULL, "t=nope&manage=0", 400, NULL);
        request("GET /?saved=manage HTTP/1.1\r\n\r\n", 1000, 200, "<b>new api key stored</b>");

        snprintf(req, sizeof(req), "t=%s", token);
        post("/config-file", NULL, req, 200, "ninepin-ux settings\n");
        assert(strstr(last_out, "Content-Disposition: attachment; filename=\"ninepin-64f6-settings.txt\""));
        config_restore(token, true, false, "ninepin-ux settings\nmode=c64\ndevice_name=fromfile\n", 303, "Location: /?saved=config#config");
        manage_task();
        assert(stored.mode == SETTINGS_MODE_C64 && !strcmp(stored.device_name, "fromfile") && !stored_keep);
        config_restore(token, false, true, "ninepin-ux settings\nmode=usb\ndevice_name=again\n", 303, NULL);
        manage_task();
        assert(stored.mode == SETTINGS_MODE_USB && !strcmp(stored.device_name, "fromfile") && stored_keep);
        config_restore(token, false, false, "ninepin-ux settings\nmode=nope\n", 400, "Line 2: mode: no such value.");
        config_restore("nope", false, false, "ninepin-ux settings\nmode=c64\n", 400, "out of date");
        config_restore(token, false, false, "", 400, "Choose a settings file");

        // a new network from the page: on trial unless ticked
        keeps = 0;
        snprintf(req, sizeof(req), "t=%s&wifi_mode=2&wifi_ssid=n1&wifi_password=12345678", token);
        post("/settings", NULL, req, 200, "If it cannot join within 30 s it comes back as it was.");
        assert(keeps == 1 && !kept);
        snprintf(req, sizeof(req), "t=%s&wifi_mode=2&wifi_ssid=n2&wifi_password=12345678&wifi_keep=1", token);
        post("/settings", NULL, req, 200, "Find it again");
        assert(keeps == 2 && kept && !strstr(last_out, "within 30 s"));

        snprintf(req, sizeof(req), "t=%s&kind=settings", token);
        post("/reset", NULL, req, 400, "Tick the box");
        snprintf(req, sizeof(req), "t=%s&kind=settings&sure=1", token);
        post("/reset", NULL, req, 303, NULL);
        manage_task();
        assert(stored.mode == SETTINGS_MODE_AMIGA && stored.net_manage);
        current.page_open = 0;

        // too many wrong keys from one address: it has to wait
        for (int i = 0; i < 12; i++)
            api_quiet("GET", "status", "X-Ninepin-Key: wrongwrongwrong12\r\n");
        api("GET", "status", KEY, NULL, 403, "too many wrong keys");
        fake_now_us += 31u * 1000000u;
        api("GET", "status", KEY, NULL, 200, NULL);

        // a restart answers first, then goes
        reboots = 0;
        api("POST", "restart", KEY, NULL, 200, "restarting");
        manage_task();
        assert(!reboots);
        fake_now_us += 800000;
        if (!setjmp(rebooted))
            manage_task();
        assert(reboots == 1);

        // the factory's: the answer, then everything goes, the key with it
        stores = 0; bt_forgets = 0;
        api("POST", "factory-defaults?sure=1", KEY, NULL, 200, "factory defaults");
        assert(stores == 0);
        fake_now_us += 800000;
        manage_task();
        assert(stores == 1 && !stored.net_manage && !stored.api_key[0] && !stored.wifi_ssid[0] && !stored.device_name[0]);
        assert(stored.wifi_mode == SETTINGS_WIFI_OFF && bt_forgets == 1);
        api("GET", "status", KEY, NULL, 503, NULL);
    }
    printf("all passed\n");
    return 0;
}
