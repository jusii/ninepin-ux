/**
 * this file is part of amigahid-pico, (c) 2021 just nine <nine@aphlor.org>
 * please locate the full source at https://github.com/borb/amigahid-pico
 *
 * released under the terms of the Eclipse Public License 2.0 (EPL-2.0).
 * please find the complete license text at https://spdx.org/licenses/EPL-2.0
 *
 * amiga keyboard serial interface.
 */

#include "hardware/structs/io_bank0.h"
#include "config.h"
#include "keyboard_serial_io.h"
#include "keyboard_map.h"
#include "keyboard.h"
#include "keyboard.pio.h" // generated at compile time
#include "usb_hid.h"
#include "util/output.h"
#include "util/debug_cons.h"
#include "util/status_led.h"

#include <stdint.h>
#include <stdbool.h>

#include "pico/stdlib.h"
#include "pico/util/queue.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"
#include "class/hid/hid.h"

enum _sync_state { IDLE, SYNC };
// don't optimise variables hit by the timer isr (timer callback?)
volatile enum _sync_state sync_state = IDLE;
volatile bool clock_timer_fired = false;

// caps lock will be read by the hid loop
bool caps_lock = false;
static bool ctrl = false;
static bool lamiga = false;
static bool ramiga = false;
static bool in_reset = false;
static bool local_reset_active = false;
static bool external_reset_active = false;
static bool reset_line_was_low = false;

// a real amiga keyboard tracks its own ctrl-lamiga-ramiga reset combo,
// independent of the usb/bt source, so the two cannot corrupt each other's
// modifier state at the merge point.
static bool rkb_ctrl = false;
static bool rkb_lamiga = false;
static bool rkb_ramiga = false;

// a real keyboard also demands a hard reset out of band, by holding its clock
// line low (see keyboard_recv.c). ownership of that reset is tracked apart from
// local_reset_active so the combo path and the hold path cannot release each
// other's reset; whichever got there first also holds it.
static bool kbdin_reset_active = false;

// whether there is an amiga on the other end to talk to. boards without an
// amiga-on sense input assume there always is (amiga_init()); boards with one
// start from amiga_init_io() and follow amiga_power_on() / amiga_power_off().
static bool amiga_powered = true;

// the initpower / termpower greeting, sent from amiga_service() on its own
// schedule after amiga_power_on() rather than blocking the main loop for it
enum _announce_stage { ANNOUNCE_NONE, ANNOUNCE_INITPOWER, ANNOUNCE_TERMPOWER };
static enum _announce_stage announce_stage = ANNOUNCE_NONE;
static uint32_t announce_due_ms;

// the same timings amiga_init() has always used
#define AMIGA_ANNOUNCE_DELAY_MS     1000    // power-on to initpower
#define AMIGA_ANNOUNCE_GAP_MS       200     // initpower to termpower

enum _keyboard_pin_state { LOW, HIGH };

#define AKB_EVENT_QUEUE_DEPTH 64

typedef enum
{
    AKB_EVENT_SEND = 0,
    AKB_EVENT_ASSERT_RESET,
    AKB_EVENT_RELEASE_RESET,
} amiga_keyboard_event_type_t;

typedef struct
{
    amiga_keyboard_event_type_t type;
    uint8_t keycode;
    bool up;
} amiga_keyboard_event_t;

static queue_t keyboard_event_queue;

// the amiga's acknowledgement of a key code (amiga_send_immediate())
#define AKB_HANDSHAKE_TIMEOUT_MS    143
#define AKB_NO_ACK_TIMEOUT_MS       5       // after AKB_NO_ACK_RUN misses: the old fixed wait
#define AKB_NO_ACK_RUN              3       // a board that cannot read KDAT back never sees an ack
#define AKB_AFTER_HANDSHAKE_US      200
#ifndef AKB_WAIT_HANDSHAKE
#  define AKB_WAIT_HANDSHAKE        1       // 0: the old fixed 5 ms (for comparison builds)
#endif
static uint8_t misses_in_row;
#define AKB_ACK_MIN_US              40
static volatile uint32_t handshake_missed;

static inline void amiga_reset_stateful_flags(void)
{
    if (caps_lock) {
        caps_lock = false;
        usb_hid_sync_keyboard_leds();
    }
}

static void amiga_clear_queued_events(void)
{
    amiga_keyboard_event_t event;

    while (queue_try_remove(&keyboard_event_queue, &event))
        ;
}

static bool amiga_queue_event(amiga_keyboard_event_t const *event, bool critical)
{
    /*
     * Every keyboard-side event bound for the amiga passes through here - usb,
     * bluetooth and the real keyboard alike - so this is where the activity
     * indicator gets its pulse. Callers are all on core0; the queue is drained
     * on core0 too, by amiga_service().
     */
    status_led_activity();

    if (queue_try_add(&keyboard_event_queue, event))
        return true;

    if (critical) {
        amiga_clear_queued_events();

        if (queue_try_add(&keyboard_event_queue, event))
            return true;
    }

    ahprintf("[akb] queue full, dropped event type %u\n", event->type);
    return false;
}

// @todo this is copy-pasta from quad_mouse; move to util/io.c
static inline void _keyboard_gpio_set(uint gpio, enum _keyboard_pin_state state)
{
    if (state == LOW) {
        gpio_put(gpio, 0);
        gpio_set_dir(gpio, GPIO_OUT);
        return;
    }

    // assume it's high otherwise
    gpio_set_dir(gpio, GPIO_IN);
}

/*
// _.-._.-._ @todo i've not been doing sync correctly for sooooooo long; fix/remove? -._.-._.-
int64_t sync_timer_cb(alarm_id_t id, void *user_data)
{
    clock_timer_fired = true;
    _keyboard_gpio_set(KBD_AMIGA_DAT, LOW);
    sync_state = SYNC;
}
*/

uint8_t get_modifier_from_hid(hid_keyboard_modifier_bm_t modifier)
{
    const hid_to_amiga_modifier_t *mapping;

    mapping = mapHidModToAmiga;
    while (mapping->hid_modifier != 0UL) {
        if (modifier == mapping->hid_modifier) {
            return mapping->amiga_keycode;
        }
        mapping++;
    }

    return 0;
}

// the amiga acknowledges a key code by pulling KDAT low for at least 85 us.
// a fast machine starts within microseconds of the last clock edge, while the
// last bit is still out, and can be done before a board held up by one
// interrupt looks. so the end of the last bit goes out with interrupts off,
// and any of three signs is the acknowledge:
//   - KDAT still low a moment after it is let go: the amiga holds it
//   - a falling edge in the pin's edge latch, cleared just after the last
//     clock edge: from then on only the amiga pulls the line low
//   - a low of AKB_ACK_MIN_US seen while watching
#define AKB_LAST_BIT_HOLD_US        20      // KDAT kept this long after the last clock edge
#define AKB_EDGE_CLEAR_US           3       // into that: the clock edge's own disturbance is over
#define AKB_RELEASE_SETTLE_US       15      // the pull-up has the line high by then
#define AKB_ACK_END_TIMEOUT_US      2000    // an acknowledge seen is waited out this long at most
static volatile uint32_t handshake_by_edge;

static inline void ack_edge_clear(void)
{
    gpio_acknowledge_irq(KBD_AMIGA_DAT, GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE);
}

static inline uint32_t ack_edges(void)
{
    return (io_bank0_hw->intr[KBD_AMIGA_DAT / 8] >> (4 * (KBD_AMIGA_DAT % 8)))
        & (GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE);
}

/**
 * @brief Watch KDAT for the acknowledge, until a time.
 * @return true if a low of AKB_ACK_MIN_US was seen, or one came and went
 *         unwatched and left its falling edge
 */
static bool ack_seen(absolute_time_t until)
{
    while (!time_reached(until)) {
        uint32_t low_since;

        if (gpio_get(KBD_AMIGA_DAT)) {
            if (ack_edges() & GPIO_IRQ_EDGE_FALL) {
                handshake_by_edge++;
                return true;
            }
            continue;
        }
        low_since = time_us_32();
        while (!gpio_get(KBD_AMIGA_DAT) && !time_reached(until)) {
            if ((uint32_t)(time_us_32() - low_since) >= AKB_ACK_MIN_US)
                return true;
        }
    }
    return false;
}

static void amiga_send_immediate(uint8_t keycode, bool up)
{
    uint8_t bit_position, bit_mask = 0x80, sendcode;
    uint32_t irq_state;
    bool held;

    // copy input code, roll left, move msb to lsb
    sendcode = keycode | (up ? 0x80 : 0x00);
    sendcode <<= 1;
    if (up || (keycode & 0x80))
        sendcode |= 1;

    for (bit_position = 0; bit_position < 8; bit_position++) {
        if (sendcode & bit_mask)
            _keyboard_gpio_set(KBD_AMIGA_DAT, LOW);
        else
            _keyboard_gpio_set(KBD_AMIGA_DAT, HIGH);

        // hold /dat for 20us before pulsing /clk, then wait 50us before next bit
        sleep_us(20);
        _keyboard_gpio_set(KBD_AMIGA_CLK, LOW);
        sleep_us(20);
        if (bit_position == 7)
            break;
        _keyboard_gpio_set(KBD_AMIGA_CLK, HIGH);
        sleep_us(50); // @todo should be 20?

        // shift the bit pattern for next iteration
        bit_mask >>= 1;
    }

    // the last clock edge, letting go of /dat and the first look at it, with
    // nothing in between
    irq_state = save_and_disable_interrupts();
    _keyboard_gpio_set(KBD_AMIGA_CLK, HIGH);
    busy_wait_us(AKB_EDGE_CLEAR_US);
    ack_edge_clear();
    busy_wait_us(AKB_LAST_BIT_HOLD_US - AKB_EDGE_CLEAR_US);
    _keyboard_gpio_set(KBD_AMIGA_DAT, HIGH);
    busy_wait_us(AKB_RELEASE_SETTLE_US);
    held = !gpio_get(KBD_AMIGA_DAT);
    restore_interrupts(irq_state);

#if !AKB_WAIT_HANDSHAKE
    (void)held;
    sleep_ms(5);
    return;
#endif
    {
        // a code sent before the acknowledge is over is lost (a busy amiga can
        // take milliseconds to start), so wait for it, as a real keyboard
        // does, giving up after its 143 ms.
        // where KDAT cannot be read back no ack ever shows: after a few misses
        // in a row wait only as long as the old fixed delay, still watching
        unsigned wait_ms = (misses_in_row >= AKB_NO_ACK_RUN) ? AKB_NO_ACK_TIMEOUT_MS : AKB_HANDSHAKE_TIMEOUT_MS;
        bool acked = held;

        if (!acked)
            acked = ack_seen(make_timeout_time_ms(wait_ms));
        if (acked) {
            // let it end
            absolute_time_t end = make_timeout_time_us(AKB_ACK_END_TIMEOUT_US);

            while (!gpio_get(KBD_AMIGA_DAT) && !time_reached(end))
                ;
            misses_in_row = 0;
        } else {
            // the first of a run goes to the log with what the line did
            if (misses_in_row == 0) {
                uint32_t edges = ack_edges();

                ahprintf("[akb] no ack: code %02x %s, kdat %s now,%s%s in %u ms\n", keycode & 0x7f,
                    (sendcode & 1) ? "up" : "down", gpio_get(KBD_AMIGA_DAT) ? "high" : "low",
                    (edges & GPIO_IRQ_EDGE_FALL) ? " fell" : " no fall", (edges & GPIO_IRQ_EDGE_RISE) ? ", rose" : "",
                    wait_ms);
            }
            handshake_missed++;
            if (misses_in_row < 255)
                misses_in_row++;
        }
    }
    // a little air before the next code
    sleep_us(AKB_AFTER_HANDSHAKE_US);
}

uint32_t amiga_keyboard_missed_handshakes(void)
{
    return handshake_missed;
}

uint32_t amiga_keyboard_edge_handshakes(void)
{
    return handshake_by_edge;
}

bool amiga_selftest_send(uint8_t code)
{
    uint32_t missed = handshake_missed;
    uint8_t run = misses_in_row;

    // every code is waited for in full, whatever went before; and the test's
    // misses are not the amiga's
    misses_in_row = 0;
    amiga_send_immediate(code & 0x7f, (code & 0x80) != 0);
    misses_in_row = run;
    if (handshake_missed == missed)
        return true;
    handshake_missed = missed;
    return false;
}

void amiga_selftest_data(bool low)
{
    _keyboard_gpio_set(KBD_AMIGA_DAT, low ? LOW : HIGH);
}

void amiga_init_io(void)
{
    // setup digital mode, direction and active high/low on /clk, /dat and /rst.
    gpio_init(KBD_AMIGA_DAT);
    gpio_init(KBD_AMIGA_CLK);
    gpio_init(KBD_AMIGA_RST);

    gpio_set_function(KBD_AMIGA_DAT, GPIO_FUNC_SIO);
    gpio_set_function(KBD_AMIGA_CLK, GPIO_FUNC_SIO);
    gpio_set_function(KBD_AMIGA_RST, GPIO_FUNC_SIO);
    gpio_pull_up(KBD_AMIGA_RST);

    // all pins are active low, meaning if /rst is current at 0, the amiga is held in reset.
    // rectify this by putting all pins in open drain. this should bring the amiga to boot.
    _keyboard_gpio_set(KBD_AMIGA_DAT, HIGH);
    _keyboard_gpio_set(KBD_AMIGA_CLK, HIGH);
    _keyboard_gpio_set(KBD_AMIGA_RST, HIGH);
    reset_line_was_low = gpio_get(KBD_AMIGA_RST) == 0;

    queue_init(&keyboard_event_queue, sizeof(amiga_keyboard_event_t), AKB_EVENT_QUEUE_DEPTH);

    // now the pins are setup, setup the timer callback to maintain keyboard comms in sync.
    // @todo add_alarm_in_ms() here
}

void amiga_init()
{
    amiga_init_io();

    // wait a full second then send initpower, pause 200ms and then termpower. unlike the amiga kbd 6502, we're
    // not doing anything during this time, so it's just so the computer is happy in the knowledge that we are
    // here.
    sleep_ms(AMIGA_ANNOUNCE_DELAY_MS);
    amiga_send_immediate(AMIGA_INITPOWER, false);
    sleep_ms(AMIGA_ANNOUNCE_GAP_MS);
    amiga_send_immediate(AMIGA_TERMPOWER, false);

    // fin.
}

void amiga_power_on(void)
{
    amiga_powered = true;

    // nothing typed whilst the amiga was off means anything to it now
    amiga_clear_queued_events();
    reset_line_was_low = gpio_get(KBD_AMIGA_RST) == 0;

    announce_stage = ANNOUNCE_INITPOWER;
    announce_due_ms = to_ms_since_boot(get_absolute_time()) + AMIGA_ANNOUNCE_DELAY_MS;
}

void amiga_power_off(void)
{
    amiga_powered = false;
    announce_stage = ANNOUNCE_NONE;
    amiga_clear_queued_events();

    // let go of the lines; with the amiga off the board's bus switches are open
    // and the pull-ups hold our side, but a reset we were driving must not be
    // waiting for the amiga when it comes back
    _keyboard_gpio_set(KBD_AMIGA_DAT, HIGH);
    _keyboard_gpio_set(KBD_AMIGA_CLK, HIGH);
    _keyboard_gpio_set(KBD_AMIGA_RST, HIGH);

    // a powered-down amiga holds no reset and no modifier state of ours
    in_reset = false;
    local_reset_active = false;
    external_reset_active = false;
    kbdin_reset_active = false;
    ctrl = lamiga = ramiga = false;
    rkb_ctrl = rkb_lamiga = rkb_ramiga = false;
    amiga_reset_stateful_flags();
}

bool amiga_powered_on(void)
{
    return amiga_powered;
}

/**
 * send the next step of a pending power-on greeting when it falls due.
 *
 * @return true whilst the greeting is still in progress
 */
static bool amiga_announce_task(void)
{
    uint32_t now;

    if (announce_stage == ANNOUNCE_NONE)
        return false;

    now = to_ms_since_boot(get_absolute_time());
    if ((int32_t)(now - announce_due_ms) < 0)
        return true;

    if (announce_stage == ANNOUNCE_INITPOWER) {
        amiga_send_immediate(AMIGA_INITPOWER, false);
        announce_stage = ANNOUNCE_TERMPOWER;
        announce_due_ms = now + AMIGA_ANNOUNCE_GAP_MS;
        return true;
    }

    amiga_send_immediate(AMIGA_TERMPOWER, false);
    announce_stage = ANNOUNCE_NONE;
    return false;
}

bool amiga_caps_lock()
{
    return caps_lock;
}

void amiga_hid_send(uint8_t hidcode, bool up)
{
    // the user's remaps, help/del keys, iso key and letter preset apply here
    uint8_t amiga = keyboard_map_key(hidcode);

    if (amiga == AMIGA_UNKNOWN) {
        // ahprintf("[akb] cowardly refusing to send $ff to the amiga\n");
        return;
    }

    dbgcons_amiga_key(hidcode, amiga, up ? "u" : "d");

    amiga_send(amiga, up);
}

void amiga_hid_modifier(hid_keyboard_modifier_bm_t modifier, bool up)
{
    uint8_t amiga_code;
    amiga_code = get_modifier_from_hid(modifier);

    // @todo indicate the modifier state in dbgcons, somehow
    dbgcons_amiga_key(0, amiga_code, up ? "u" : "d");

    amiga_send(amiga_code, up);
}

void amiga_send(uint8_t keycode, bool up)
{
    amiga_keyboard_event_t event = {
        .type = AKB_EVENT_SEND,
        .keycode = keycode,
        .up = up,
    };

    // we don't care about caps lock coming up; ignore it
    if ((keycode == AMIGA_CAPSLOCK) && up)
        return;

    // check for caps lock going down and toggle; rewrite the 'up' parameter
    if (keycode == AMIGA_CAPSLOCK) {
        // amiga caps lock is odd; when it's on, it sends down code but no up, and vice versa when it comes off
        up = caps_lock;
        caps_lock = !caps_lock;

        // ahprintf("[akb] caps lock %s\n", caps_lock ? "ON" : "OFF");
    }

    if (keycode == AMIGA_CTRL)
        ctrl = !up;
    if (keycode == AMIGA_LAMIGA)
        lamiga = !up;
    if (keycode == AMIGA_RAMIGA)
        ramiga = !up;

    if ((ctrl && lamiga && ramiga) && !in_reset) {
        in_reset = true;
        local_reset_active = true;
        external_reset_active = false;
        amiga_clear_queued_events();
        amiga_reset_stateful_flags();
        event.type = AKB_EVENT_ASSERT_RESET;
        event.keycode = 0;
        event.up = false;
        amiga_queue_event(&event, true);
        return;
    }

    if (local_reset_active && !(ctrl && lamiga && ramiga)) {
        local_reset_active = false;
        in_reset = false;
        event.type = AKB_EVENT_RELEASE_RESET;
        event.keycode = 0;
        event.up = false;
        amiga_queue_event(&event, true);
        event.type = AKB_EVENT_SEND;
        event.keycode = keycode;
        event.up = up;
    }

    /*
     * Queue the transmit work so the HID callback path can return to USB
     * servicing quickly. State transitions still happen immediately above.
     */
    if (!in_reset)
        amiga_queue_event(&event, false);

    // @todo we _should_ be checking that the amiga has acked the code by watching /dat
    // for a lwo pulse. according to adcd2.1, while the computer cannot detect
    // out-of-sync, the keyboard can by looking for the pulse, sending $f9 then the
    // repeated code.
}

void amiga_send_rawkey(uint8_t keycode, bool up)
{
    amiga_keyboard_event_t event = {
        .type = AKB_EVENT_SEND,
        .keycode = keycode,
        .up = up,
    };

    /*
     * Unlike the USB path, a real amiga keyboard already presents caps lock as
     * a native toggle: it sends caps DOWN when the lamp engages and caps UP
     * when it disengages. Forward those verbatim (the amiga interprets them
     * directly) and just mirror our shared caps_lock state so the USB keyboard
     * lamp and the OLED stay in agreement.
     */
    if (keycode == AMIGA_CAPSLOCK) {
        caps_lock = !up;
        usb_hid_sync_keyboard_leds();

        if (!in_reset)
            amiga_queue_event(&event, false);
        return;
    }

    if (keycode == AMIGA_CTRL)
        rkb_ctrl = !up;
    if (keycode == AMIGA_LAMIGA)
        rkb_lamiga = !up;
    if (keycode == AMIGA_RAMIGA)
        rkb_ramiga = !up;

    if ((rkb_ctrl && rkb_lamiga && rkb_ramiga) && !in_reset) {
        in_reset = true;
        local_reset_active = true;
        external_reset_active = false;
        amiga_clear_queued_events();
        amiga_reset_stateful_flags();
        event.type = AKB_EVENT_ASSERT_RESET;
        event.keycode = 0;
        event.up = false;
        amiga_queue_event(&event, true);
        return;
    }

    if (local_reset_active && !(rkb_ctrl && rkb_lamiga && rkb_ramiga)) {
        local_reset_active = false;
        in_reset = false;
        event.type = AKB_EVENT_RELEASE_RESET;
        event.keycode = 0;
        event.up = false;
        amiga_queue_event(&event, true);
        event.type = AKB_EVENT_SEND;
        event.keycode = keycode;
        event.up = up;
    }

    if (!in_reset)
        amiga_queue_event(&event, false);
}

bool amiga_keyboard_idle(void)
{
    return queue_is_empty(&keyboard_event_queue);
}

bool amiga_in_reset(void)
{
    return in_reset;
}

void amiga_kbdin_restarted(void)
{
    bool combo_held = rkb_ctrl && rkb_lamiga && rkb_ramiga;

    /*
     * The receiver has resynchronised, which only happens on the far side of a
     * hard reset: partial frames were discarded, and a real keyboard resets its
     * own mcu when it holds kclk low, coming back with an empty key state.
     * Either way our idea of which keys are down is no longer trustworthy.
     */
    rkb_ctrl = false;
    rkb_lamiga = false;
    rkb_ramiga = false;

    /*
     * A ctrl-amiga-amiga tracked from the real keyboard holds the reset until
     * the combo breaks, but a keyboard which has just restarted will never send
     * the up codes for the keys it forgot. Release here or the amiga stays in
     * reset - and with it every other input source - until the adapter is power
     * cycled.
     */
    if (!combo_held || !local_reset_active)
        return;

    local_reset_active = false;
    in_reset = false;

    amiga_keyboard_event_t event = {
        .type = AKB_EVENT_RELEASE_RESET,
        .keycode = 0,
        .up = false,
    };

    amiga_queue_event(&event, true);
}

void amiga_kbdin_reset(bool asserted)
{
    amiga_keyboard_event_t event = {
        .type = AKB_EVENT_ASSERT_RESET,
        .keycode = 0,
        .up = false,
    };

    if (asserted) {
        // somebody is already holding the amiga in reset - the combo tracking
        // above (a real keyboard signals both ways for ctrl-amiga-amiga), or
        // the amiga itself. one assert is enough; leave it to its owner. the
        // caller re-offers for as long as the keyboard holds its clock line, so
        // ownership still transfers here if that owner lets go first.
        if (in_reset)
            return;

        kbdin_reset_active = true;
        in_reset = true;
        amiga_clear_queued_events();
        amiga_reset_stateful_flags();
        amiga_queue_event(&event, true);
        return;
    }

    // only release what we asserted
    if (!kbdin_reset_active)
        return;

    kbdin_reset_active = false;
    in_reset = false;
    event.type = AKB_EVENT_RELEASE_RESET;
    amiga_queue_event(&event, true);
}

// when the reset currently held began; the release reports how long it was
static uint32_t reset_since_ms;

void amiga_assert_reset()
{
    reset_since_ms = to_ms_since_boot(get_absolute_time());
    // ahprintf("[akb] *** RESET BEING ASSERTED ***\n");
    _keyboard_gpio_set(KBD_AMIGA_RST, LOW);

    // this will hold clk low for 500ms, which is useful for a2000/3000/4000 and perhaps cdtv/cd32.
    // the pause is beneficial for ensuring the reset signal is picked up by the amiga.
    // (thanks @reinauer for submitting this in issue #31 and testing on your a3000)
    _keyboard_gpio_set(KBD_AMIGA_CLK, LOW);
    sleep_us(500000);
}

void amiga_release_reset()
{
    // ahprintf("[akb] *** RESET BEING RELEASED ***\n");
    _keyboard_gpio_set(KBD_AMIGA_RST, HIGH);
    _keyboard_gpio_set(KBD_AMIGA_CLK, HIGH);
    ahprintf("[akb] amiga reset released after %lu ms\n",
        (unsigned long)(to_ms_since_boot(get_absolute_time()) - reset_since_ms));
}

void amiga_service()
{
    bool reset_line_low;

    // nobody to talk to: input still arrives, but goes nowhere
    if (!amiga_powered) {
        amiga_clear_queued_events();
        return;
    }

    // keycodes wait in the queue until the amiga has been greeted
    if (amiga_announce_task())
        return;

    reset_line_low = gpio_get(KBD_AMIGA_RST) == 0;

    /*
     * On A500-style hookups the reset line can be observed from the Pico
     * side when the Amiga asserts a hard reset externally. Big-box systems
     * generally do not wire this line, so this path is best-effort only.
     * Skip it whilst we are driving the line ourselves, or we would mistake
     * our own assertion for the amiga's.
     */
    if (!local_reset_active && !kbdin_reset_active) {
        if (reset_line_low && !reset_line_was_low) {
            external_reset_active = true;
            in_reset = true;
            amiga_clear_queued_events();
            amiga_reset_stateful_flags();
        } else if (!reset_line_low && reset_line_was_low && external_reset_active) {
            external_reset_active = false;
            in_reset = false;
        }
    }

    reset_line_was_low = reset_line_low;

    if ((sync_state == SYNC) && clock_timer_fired) {
        // @todo THIS IS WRONG
        _keyboard_gpio_set(KBD_AMIGA_RST, HIGH);
        sync_state = IDLE;
        clock_timer_fired = false;
    }

    amiga_keyboard_event_t event;

    if (!queue_try_remove(&keyboard_event_queue, &event))
        return;

    switch (event.type) {
        case AKB_EVENT_SEND:
            amiga_send_immediate(event.keycode, event.up);
            break;

        case AKB_EVENT_ASSERT_RESET:
            amiga_assert_reset();
            break;

        case AKB_EVENT_RELEASE_RESET:
            amiga_release_reset();
            break;
    }
}
