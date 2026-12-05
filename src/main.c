#include "pico/stdlib.h"
#include "btstack.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "joycon.h"
#include "joycon_bt.h"

// constants
#define BUFFER_SIZE 128
#define MAX_TOKENS 9
#define BUTTON_COUNT ((int)(sizeof(buttons) / sizeof(buttons[0])))
static const char *buttons[] = {"DUP", "DDOWN", "DLEFT", "DRIGHT", "SR", "SL", "MINUS"};

static Joycon *jc;
static btstack_timer_source_t serial_timer;


static void report_changes(void) {
    static uint8_t last_leds;
    static bool last_rumbling, last_imu;

    uint8_t leds = jc->get_player_leds(jc);
    bool rumbling = jc->get_rumble_state(jc) > 0.0f;

    if (leds != last_leds) printf("player leds: 0x%02x\n", leds);
    if (rumbling != last_rumbling) {
        printf("rumble %s (%.2f)\n", rumbling ? "on" : "off", jc->get_rumble_state(jc));
    }
    if (jc->imu_enabled != last_imu) printf("imu %s\n", jc->imu_enabled ? "enabled" : "disabled");

    last_leds = leds;
    last_rumbling = rumbling;
    last_imu = jc->imu_enabled;
}

// current state on request, so nothing is missed if the monitor opened late
static void print_status(void) {
    printf("pair=%d leds=0x%02x rumble=%.2f imu_enabled=%d vibration=%d pitch=%.1f roll=%.1f reports=%lu link=%d\n",
           jc->get_pair_state(jc), jc->get_player_leds(jc), jc->get_rumble_state(jc),
           jc->imu_enabled, jc->vibration_enabled, jc->imu[0], jc->imu[1],
           (unsigned long)jc->reports_sent, jc->get_link(jc));
}

static void serial_tick(btstack_timer_source_t *timer) {
    static char buffer[BUFFER_SIZE];
    static int buffer_index = 0;

    while (true) {
        int c = getchar_timeout_us(0);
        if (c == PICO_ERROR_TIMEOUT) break;

        // per buffer line
        if (c == '\n' || c == '\r') {
            // mark end of line in buffer
            buffer[buffer_index] = '\0';

            // toggle the setup message log
            if (strcmp(buffer, "verbose") == 0) {
                jc->verbose = !jc->verbose;
                printf("verbose %s\n", jc->verbose ? "on" : "off");
                buffer[0] = '\0';
            }

            if (strcmp(buffer, "status") == 0) {
                print_status();
                buffer[0] = '\0';
            }

            // imu <pitch> <roll> in deg
            float angles[2];
            if (sscanf(buffer, "imu %f %f", &angles[0], &angles[1]) == 2) {
                jc->imu_update(jc, angles);
                printf("imu set: %.1f %.1f\n", jc->imu[0], jc->imu[1]);
                buffer[0] = '\0'; // comma parser skips
            }

            // tokenize the buffer for each comma separated input
            char *token = strtok(buffer, ",");
            char *values[MAX_TOKENS];
            int count = 0;

            while (token != NULL && count < MAX_TOKENS) {
                values[count++] = token;
                token = strtok(NULL, ",");
            }

            // skip empty/partial lines (e.g. the second half of a \r\n)
            if (count >= 2 && jc->get_pair_state(jc) == JOYCON_CONNECTED) {
                
                /* update stick positions */
                float sticks[4] = {(float)atof(values[0]), (float)atof(values[1]), 0.0f, 0.0f};
                jc->stick_update(jc, sticks);

                /* update button states (tokens 3 to 9) */
                for (int i = 0; i < count - 2 && i < BUTTON_COUNT; i++) {
                    if (atoi(values[i + 2])) {
                        jc->press(jc, buttons[i]);
                    } else {
                        jc->release(jc, buttons[i]);
                    }
                }
            }

            buffer_index = 0;
        } else if (buffer_index < BUFFER_SIZE - 1) {
            // add character to string buffer
            buffer[buffer_index++] = (char)c;
        }
    }

    report_changes();
    btstack_run_loop_set_timer(timer, 20);
    btstack_run_loop_add_timer(timer);
}


int main(void) {
    /* build and initialize controller */
    stdio_init_all();

    jc = joycon_create(JOYCON_LEFT, JC_COLOR_NEON_BLUE);
    joycon_bt_init(jc);

    btstack_run_loop_set_timer_handler(&serial_timer, serial_tick);
    btstack_run_loop_set_timer(&serial_timer, 20);
    btstack_run_loop_add_timer(&serial_timer);

    joycon_bt_run();
    return 0;
}
