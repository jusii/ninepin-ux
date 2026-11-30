// host test for network control (kvmd_api.c): the joystick call, what the
// board says about itself, the lag figures, and letting go
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "fake_sdk.h"
#include "tusb.h"
#include "kvmd_api.h"
#include "lag.h"
#include "pad.h"
#include "settings.h"
#include "wifi.h"
#include "util/run_mode.h"

uint64_t fake_now_us = 1000000;
static settings_t s;
settings_t const *settings_get(void) { return &s; }
bool settings_type_enabled(settings_t const *x) { (void)x; return false; }
void ahprintf(const char *f, ...) { (void)f; }
char const ahp_build_stamp[] = "test";
static bool menu_open;
bool menu_is_open(void) { return menu_open; }
static run_mode_t mode = RUN_MODE_AMIGA;
run_mode_t run_mode_get(void) { return mode; }
bool run_mode_keyboard_usb(run_mode_t m) { return m != RUN_MODE_AMIGA; }
bool run_mode_mouse_usb(run_mode_t m) { return m == RUN_MODE_USB; }
bool run_mode_pads_usb(run_mode_t m) { return m == RUN_MODE_USB; }
char const *run_mode_name(run_mode_t m) { return m == RUN_MODE_AMIGA ? "amiga" : m == RUN_MODE_C64 ? "c64" : "usb"; }
bool amiga_caps_lock(void) { return false; }
bool amiga_keyboard_idle(void) { return true; }
bool amiga_quad_mouse_idle(void) { return true; }
bool usb_device_keyboard_idle(void) { return true; }
void usb_device_mouse_abs(uint8_t b, uint16_t x, uint16_t y) { (void)b; (void)x; (void)y; }
void dbgcons_net(bool active) { (void)active; }
char const *de9_port_role(unsigned port) { return port ? "joystick" : "mouse"; }
void http_server_api_complete(uint32_t id, int status, char const *json) { (void)id; (void)status; (void)json; }
static uint8_t kb_mod, kb_keys[6];
void input_bridge_handle_keyboard_boot(uint8_t slot, uint8_t m, uint8_t const k[6]) { (void)slot; kb_mod = m; memcpy(kb_keys, k, 6); }
void input_bridge_handle_mouse_boot(uint8_t slot, uint8_t b, int8_t x, int8_t y, int8_t w) { (void)slot; (void)b; (void)x; (void)y; (void)w; }
bool web_auth_locked_out(uint32_t ip) { (void)ip; return false; }
bool web_auth_password(char const *g, size_t n) { (void)g; (void)n; return false; }
void web_auth_result(uint32_t ip, bool ok) { (void)ip; (void)ok; }
bool web_auth_session(char const *c, size_t n) { (void)c; (void)n; return false; }
void web_auth_session_close(char const *c, size_t n) { (void)c; (void)n; }
char const *web_auth_session_open(void) { return "token"; }
char const *wifi_name(void) { return "ninepin-test"; }
bool wifi_page_needs_password(void) { return false; }

// the pads: what network control holds, and who the players are
static uint16_t net[2]; static int net_calls;
void pads_net(uint8_t p, uint16_t st) { assert(p < 2); net[p] = st; net_calls++; }
static pad_player_t players[2];
pad_player_t const *pads_player(uint8_t p) { return &players[p]; }

// the lag report: as long as asked for
static size_t lag_lines = 3; static int lag_resets;
void lag_reset(void) { lag_resets++; }
size_t lag_report(char *out, size_t size)
{
    size_t n = 0;

    for (size_t i = 0; i < lag_lines; i++) {
        int w = snprintf(out + n, size - n, "line %zu: \"bluetooth pad > de9\" 0.53 0.63 0.89 and some more\n", i);

        if ((w < 0) || ((size_t)w >= size - n))
            break;
        n += (size_t)w;
    }
    return n;
}

static char const *no_header(void *ctx, char const *name, size_t *length) { (void)ctx; (void)name; (void)length; return NULL; }

static char json[1728];
static int call(char const *method, char const *path, char const *query)
{
    kvmd_request_t req;
    kvmd_response_t resp;

    memset(&req, 0, sizeof(req));
    req.method = method; req.path = path; req.query = query; req.body = ""; req.header = no_header;
    memset(&resp, 0, sizeof(resp));
    memset(json, 0, sizeof(json));
    resp.json = json; resp.size = sizeof(json);
    kvmd_api_handle(&req, &resp);
    assert(resp.len == strlen(json) && resp.len > 0);
    return resp.status;
}

static int joy(char const *query) { return call("POST", "/api/hid/events/send_joystick", query); }
static int key(char const *query) { return call("POST", "/api/hid/events/send_key", query); }
static void run(unsigned ms) { for (unsigned i = 0; i < ms; i++) { fake_now_us += 1000; kvmd_api_task(); } }

// brackets and quotes pair up
static bool balanced(char const *t)
{
    char stack[32];
    int depth = 0;
    bool in = false;

    for (; *t; t++) {
        if (in) {
            if (*t == '\\' && t[1]) t++;
            else if (*t == '"') in = false;
        } else if (*t == '"') {
            in = true;
        } else if (*t == '{' || *t == '[') {
            assert(depth < 32);
            stack[depth++] = *t;
        } else if (*t == '}' || *t == ']') {
            if (!depth || stack[--depth] != (*t == '}' ? '{' : '['))
                return false;
        }
    }
    return !in && !depth;
}

int main(void)
{
    s.net_control = 1;
    s.wifi_mode = SETTINGS_WIFI_JOIN;

    // nothing held to start with; a port is the de9 port, player 1 on port 2
    assert(call("GET", "/api/hid", NULL) == 200 && balanced(json));
    assert(strstr(json, "\"joystick\": [{\"player\": 1, \"port\": 2, \"held\": []}, {\"player\": 2, \"port\": 1, \"held\": []}]"));

    // the whole state in a call; what is not named is let go
    assert(joy("port=2&up=1&fire=1") == 200); run(2);
    assert(net[0] == (PAD_UP | PAD_FIRE) && net[1] == 0);
    assert(call("GET", "/api/hid", NULL) == 200 && balanced(json));
    assert(strstr(json, "{\"player\": 1, \"port\": 2, \"held\": [\"up\", \"fire\"]}"));
    assert(joy("port=2&down=true&fire2=1&up=0") == 200); run(2);
    assert(net[0] == (PAD_DOWN | PAD_FIRE2));
    assert(joy("port=1&left=1&right=1&fire3=1&fire4=1&l=1&r=1&play=1") == 200); run(2);
    assert(net[1] == (PAD_LEFT | PAD_RIGHT | PAD_FIRE3 | PAD_FIRE4 | PAD_L | PAD_R | PAD_PLAY) && net[0] == (PAD_DOWN | PAD_FIRE2));
    assert(joy("player=1") == 200 && joy("player=2") == 200); run(2);
    assert(net[0] == 0 && net[1] == 0);
    assert(joy("player=2&fire=1") == 200); run(2); assert(net[1] == PAD_FIRE && net[0] == 0);
    assert(joy("port=1") == 200); run(2); assert(net[1] == 0);

    // which one has to be said, once, and exist
    { int calls = net_calls;
    assert(joy("up=1") == 400 && joy(NULL) == 400 && joy("port=3&up=1") == 400 && joy("port=0") == 400);
    assert(joy("player=3") == 400 && joy("port=2&player=1&up=1") == 400 && joy("port=x") == 400);
    run(5); assert(net_calls == calls); }

    // finish: pressed for 100 ms, then let go; hold_ms says how long
    assert(joy("port=2&fire=1&finish=true") == 200);
    run(2); assert(net[0] == PAD_FIRE);
    run(90); assert(net[0] == PAD_FIRE);
    run(12); assert(net[0] == 0);
    assert(joy("port=2&up=1&hold_ms=300") == 200);
    run(295); assert(net[0] == PAD_UP);
    run(10); assert(net[0] == 0);
    // a second press waits for the first to end: two taps stay two taps
    assert(joy("port=2&fire=1&finish=1") == 200 && joy("port=2&fire=1&finish=1") == 200);
    run(50); assert(net[0] == PAD_FIRE);
    run(55); assert(net[0] == 0 || net[0] == PAD_FIRE);
    { int calls = net_calls; run(200); assert(net[0] == 0 && net_calls >= calls + 1); }
    // the hold is bounded
    assert(joy("port=2&fire=1&hold_ms=999999") == 200); run(4990); assert(net[0] == PAD_FIRE); run(20); assert(net[0] == 0);

    // a client that went away: 60 s without a request and the lines are let go
    assert(joy("port=2&up=1&fire=1") == 200 && joy("port=1&down=1") == 200); run(2);
    run(59000); assert(net[0] == (PAD_UP | PAD_FIRE) && net[1] == PAD_DOWN);
    run(1100); assert(net[0] == 0 && net[1] == 0);
    assert(call("GET", "/api/hid", NULL) == 200 && strstr(json, "\"held\": []}, {\"player\": 2, \"port\": 1, \"held\": []}"));
    // any request keeps them
    assert(joy("port=2&up=1") == 200); run(40000);
    assert(call("GET", "/api/hid", NULL) == 200); run(40000); assert(net[0] == PAD_UP);

    // hid/reset lets go
    assert(call("POST", "/api/hid/reset", NULL) == 200); run(2); assert(net[0] == 0);

    // the menu: refused whilst open, and opening it lets go
    assert(joy("port=2&fire=1") == 200); run(2); assert(net[0] == PAD_FIRE);
    menu_open = true; run(2); assert(net[0] == 0);
    assert(joy("port=2&fire=1") == 503); run(5); assert(net[0] == 0);
    menu_open = false; run(5); assert(net[0] == 0);

    // switched off on the board: let go, and refused
    assert(joy("port=2&fire=1") == 200); run(2); assert(net[0] == PAD_FIRE);
    s.net_control = 0; run(2); assert(net[0] == 0);
    assert(joy("port=2&fire=1") == 503);
    s.net_control = 1;

    // keys held anywhere are let go after the 60 s too, not only the first one
    assert(key("key=KeyA&state=true") == 200); run(30);
    assert(key("key=KeyB&state=true") == 200); run(30);
    assert(key("key=KeyA&state=false") == 200); run(30);
    assert(kb_keys[0] == 0x05 || kb_keys[1] == 0x05);
    run(61000); assert(!kb_keys[0] && !kb_keys[1] && !kb_mod);

    // the board about itself
    snprintf(players[0].name, sizeof(players[0].name), "Dual\"Sense\\");
    players[0].active = true; players[0].battery = 65; players[0].charging = true;
    assert(call("GET", "/api/info", NULL) == 200 && balanced(json));
    assert(strstr(json, "\"version\": \"ninepin-ux test\""));
    assert(strstr(json, "\"ninepin\": {\"mode\": \"amiga\", \"keyboard_to\": \"amiga\", \"mouse_to\": \"de9\", \"pads_to\": \"de9\", \"menu_open\": false"));
    assert(strstr(json, "{\"player\": 1, \"port\": 2, \"pad\": \"Dual\\\"Sense\\\\\", \"battery\": 65, \"charging\": true, \"port_is\": \"joystick\"}"));
    assert(strstr(json, "{\"player\": 2, \"port\": 1, \"pad\": null, \"battery\": 0, \"charging\": false, \"port_is\": \"mouse\"}"));
    mode = RUN_MODE_USB;
    assert(call("GET", "/api/info", NULL) == 200 && balanced(json));
    assert(strstr(json, "\"mode\": \"usb\", \"keyboard_to\": \"usb\", \"mouse_to\": \"usb\", \"pads_to\": \"usb\""));
    assert(strstr(json, "\"port_is\": \"usb gamepad\""));
    mode = RUN_MODE_AMIGA;

    // the lag figures, a line each; a report too long for the answer is cut at a line and says so
    assert(call("GET", "/api/lag", NULL) == 200 && balanced(json));
    assert(strstr(json, "{\"lines\": [\"line 0: \\\"bluetooth pad > de9\\\" 0.53 0.63 0.89 and some more\", \"line 1: "));
    assert(strstr(json, "and some more\"], \"complete\": true}}"));
    lag_lines = 0;
    assert(call("GET", "/api/lag", NULL) == 200 && strstr(json, "{\"lines\": [], \"complete\": true}"));
    lag_lines = 200;
    assert(call("GET", "/api/lag", NULL) == 200 && balanced(json));
    assert(strstr(json, "and some more\"], \"complete\": false}}") && strlen(json) > 1400);
    assert(call("GET", "/api/lag/reset", NULL) == 405 && lag_resets == 0);
    assert(call("POST", "/api/lag/reset", NULL) == 200 && lag_resets == 1);

    printf("kvmd: all passed\n");
    return 0;
}
