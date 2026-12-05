// link manager: the rail wins whenever the console talks on it, bluetooth covers the rest
// runs on core 0 as a btstack timer, so it is safe to call into bluetooth from here
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "btstack.h"
#include "joycon_link.h"
#include "joycon_bt.h"
#include "joycon_uart.h"

// ---------- constants and state ---------- //

#define LINK_TICK_MS 10
// gpio that reads high while external power is present (rail 5v through a divider).
// -1 means nothing is wired, power is then assumed whenever the rail link is up
#define POWER_SENSE_PIN -1

static Joycon *managed_joycon;
static btstack_timer_source_t link_timer;
static bool uart_enabled;
static bool was_wired;

// pairing handed over the rail, saved for bluetooth once the rail is gone
static uint8_t pending_host[6];
static uint8_t pending_key[16];
static bool pairing_pending;

// ---------- power ---------- //

static void update_power(bool wired) {
#if POWER_SENSE_PIN >= 0
    (void)wired;
    bool present = gpio_get(POWER_SENSE_PIN);
#else
    bool present = wired;
#endif
    // no charger chip is connected yet, so nothing is ever reported as charging
    managed_joycon->power_update(managed_joycon, present, false);
}

// ---------- transitions ---------- //

static void switch_to_wired(void) {
    printf("wired link up, pausing bluetooth\n");
    joycon_bt_suspend();
}

static void switch_to_bluetooth(void) {
    printf("wired link down, resuming bluetooth\n");

    // saving writes flash, which pauses the wired core, so it waits until now
    if (pairing_pending) {
        joycon_bt_set_host(pending_host, pending_key);
        pairing_pending = false;
        printf("saved the pairing made over the rail\n");
    }
    joycon_bt_resume();
}

static void link_tick(btstack_timer_source_t *timer) {
    // the console asks for our address, which is only known once bluetooth is up
    if (!uart_enabled && joycon_bt_ready()) {
        joycon_uart_enable();
        uart_enabled = true;
    }

    if (joycon_take_pairing(managed_joycon, pending_host, pending_key)) pairing_pending = true;

    bool wired = joycon_uart_active();
    if (wired != was_wired) {
        if (wired) switch_to_wired();
        else switch_to_bluetooth();
        was_wired = wired;
    }

    update_power(wired);

    btstack_run_loop_set_timer(timer, LINK_TICK_MS);
    btstack_run_loop_add_timer(timer);
}

// ---------- setup ---------- //

void joycon_link_init(Joycon *jc) {
    managed_joycon = jc;

#if POWER_SENSE_PIN >= 0
    gpio_init(POWER_SENSE_PIN);
    gpio_disable_pulls(POWER_SENSE_PIN);
#endif

    // the second core goes first, so it can already be paused if bluetooth writes flash at startup
    joycon_uart_init(jc);
    joycon_bt_init(jc);

    btstack_run_loop_set_timer_handler(&link_timer, link_tick);
    btstack_run_loop_set_timer(&link_timer, LINK_TICK_MS);
    btstack_run_loop_add_timer(&link_timer);
}

void joycon_link_run(void) {
    joycon_bt_run();
}
