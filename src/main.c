#include "pico/stdlib.h"
#include "btstack.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "joycon.h"
#include "joycon_bt.h"
#include "joycon_link.h"
#include "joycon_uart.h"

// ---------- constants and state ---------- //

#define BUFFER_SIZE 128
#define MAX_TOKENS 9
#define SERIAL_TICK_MS 20
#define TAP_MS 500
#define MAX_TAP_BUTTONS 4
#define BUTTON_COUNT ((int)(sizeof(buttons) / sizeof(buttons[0])))

// order of the button columns in a comma separated input line
static const char *buttons[] = {"DUP", "DDOWN", "DLEFT", "DRIGHT", "SR", "SL", "MINUS"};

// indexed by the matching enums in joycon.h
static const char *pair_names[] = {"disconnected", "pairing", "connected"};
static const char *link_names[] = {"none", "bluetooth", "wired"};
static const char *hold_names[] = {"sideways", "vertical", "attached"};
#define HOLD_COUNT ((int)(sizeof(hold_names) / sizeof(hold_names[0])))

static Joycon *jc;
static btstack_timer_source_t serial_timer;

// buttons being held by the tap command
static char tapped[MAX_TAP_BUTTONS][8];
static int tapped_count;
static absolute_time_t tap_end;

// ---------- output ---------- //

// current state on request, so nothing is missed if the monitor opened late
static void print_status(void) {
    printf("pair=%s link=%s hold=%s leds=0x%02x rumble=%.2f reports=%lu\n",
           pair_names[jc->get_pair_state(jc)], link_names[jc->get_link(jc)],
           hold_names[jc->get_orientation(jc)], jc->get_player_leds(jc),
           jc->get_rumble_state(jc), (unsigned long)jc->reports_sent);
    printf("imu_enabled=%d vibration=%d pitch=%.1f roll=%.1f\n",
           jc->imu_enabled, jc->vibration_enabled, jc->imu[0], jc->imu[1]);
    printf("power=%d chargeable=%d charging=%d battery=%.2f\n",
           jc->get_power_available(jc), jc->get_chargeable(jc), jc->get_charging(jc), jc->battery);

    joycon_uart_stats wired;
    joycon_uart_get_stats(&wired);
    printf("rail: baud=%lu handshakes=%lu reports=%lu drops=%lu bad_crc=%lu unknown=%lu line_errors=%lu\n",
           (unsigned long)wired.baud, (unsigned long)wired.handshakes, (unsigned long)wired.reports,
           (unsigned long)wired.drops, (unsigned long)wired.bad_crc, (unsigned long)wired.unknown,
           (unsigned long)wired.line_errors);
}

static void print_help(void) {
    printf("status                         current state\n");
    printf("hold sideways|vertical         how the controller is held when wireless\n");
    printf("tap <button> [button...]       hold buttons for half a second, e.g. tap SL SR\n");
    printf("imu <pitch> <roll>             set the tilt in degrees\n");
    printf("pair                           enter bluetooth pairing mode\n");
    printf("forget                         delete the current bluetooth pairing and pair again\n");
    printf("<up>,<left>[,buttons...]       stick and buttons, as sent by keyboard_demo.py\n");
}

// ---------- commands ---------- //

static void set_hold(const char *name) {
    for (int i = 0; i < HOLD_COUNT; i++) {
        if (strcasecmp(name, hold_names[i]) == 0) {
            jc->set_orientation(jc, (joycon_orientation)i);
            printf("hold: %s\n", hold_names[jc->get_orientation(jc)]);
            return;
        }
    }
    printf("unknown hold '%s'\n", name);
}

static void release_tapped(void) {
    for (int i = 0; i < tapped_count; i++) jc->release(jc, tapped[i]);
    tapped_count = 0;
}

static void tap(char *names) {
    release_tapped();
    for (char *name = strtok(names, " "); name && tapped_count < MAX_TAP_BUTTONS; name = strtok(NULL, " ")) {
        if (!jc->press(jc, name)) {
            printf("unknown button '%s'\n", name);
            continue;
        }
        snprintf(tapped[tapped_count++], sizeof(tapped[0]), "%s", name);
    }
    tap_end = make_timeout_time_ms(TAP_MS);
}

// returns false if the line is not a command
static bool run_command(char *line) {
    float angles[2];

    if (strcmp(line, "help") == 0) {
        print_help();
    } else if (strcmp(line, "status") == 0) {
        print_status();
    } else if (strncmp(line, "hold ", 5) == 0) {
        set_hold(line + 5);
    } else if (strncmp(line, "tap ", 4) == 0) {
        tap(line + 4);
    } else if (sscanf(line, "imu %f %f", &angles[0], &angles[1]) == 2) {
        jc->imu_update(jc, angles);
        printf("imu set: %.1f %.1f\n", jc->imu[0], jc->imu[1]);
    } else if (strcmp(line, "pair") == 0) {
        joycon_bt_pair();
        printf("pairing mode requested\n");
    } else if (strcmp(line, "forget") == 0) {
        joycon_bt_forget();
        printf("pairing deleted\n");
    } else {
        return false;
    }
    return true;
}

// ---------- inputs ---------- //

// a line of comma separated values: stick up, stick left, then one 0/1 per button
static void apply_inputs(char *line) {
    char *values[MAX_TOKENS];
    int count = 0;

    for (char *token = strtok(line, ","); token && count < MAX_TOKENS; token = strtok(NULL, ",")) {
        values[count++] = token;
    }

    // skip empty/partial lines (e.g. the second half of a \r\n)
    if (count < 2 || jc->get_pair_state(jc) != JOYCON_CONNECTED) return;

    /* update stick position, relative to how the controller is held */
    jc->stick_held(jc, -(float)atof(values[1]), (float)atof(values[0]));

    /* update button states (tokens 3 to 9) */
    for (int i = 0; i < count - 2 && i < BUTTON_COUNT; i++) {
        if (atoi(values[i + 2])) {
            jc->press(jc, buttons[i]);
        } else {
            jc->release(jc, buttons[i]);
        }
    }
}

// ---------- serial ---------- //

static void read_serial(void) {
    static char buffer[BUFFER_SIZE];
    static int buffer_index = 0;

    while (true) {
        int c = getchar_timeout_us(0);
        if (c == PICO_ERROR_TIMEOUT) break;

        // per buffer line
        if (c == '\n' || c == '\r') {
            // mark end of line in buffer
            buffer[buffer_index] = '\0';
            if (buffer_index > 0 && !run_command(buffer)) apply_inputs(buffer);
            buffer_index = 0;
        } else if (buffer_index < BUFFER_SIZE - 1) {
            // add character to string buffer
            buffer[buffer_index++] = (char)c;
        }
    }
}

static void serial_tick(btstack_timer_source_t *timer) {
    read_serial();
    if (tapped_count && time_reached(tap_end)) release_tapped();

    btstack_run_loop_set_timer(timer, SERIAL_TICK_MS);
    btstack_run_loop_add_timer(timer);
}

// ---------- main ---------- //

int main(void) {
    /* build and initialize controller */
    stdio_init_all();

    jc = joycon_create(JOYCON_LEFT, JC_COLOR_NEON_BLUE);
    joycon_link_init(jc);

    btstack_run_loop_set_timer_handler(&serial_timer, serial_tick);
    btstack_run_loop_set_timer(&serial_timer, SERIAL_TICK_MS);
    btstack_run_loop_add_timer(&serial_timer);

    joycon_link_run();
    return 0;
}
