// wired joy-con test: the real Joycon object driven over the rail instead of bluetooth
// wiring: rail P11 -> 1k -> GP1, 10k from P11 to GND, rail P1 -> GND
//         GP0 -> 1k -> (rail P6) -> 1k -> GND
//         rail P9 -> 1k -> GP2, flow control, only ever read
// core 1 talks to the console, core 0 reads serial commands and prints status
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/mutex.h"
#include "pico/unique_id.h"
#include "pico/rand.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"
#include "hardware/structs/io_bank0.h"
#include "joycon.h"
#include "wired_protocol.h"
#include "capture.h"
#include "selftest_data.h"

#define TX_PIN 0
#define RX_PIN 1
#define FLOW_PIN 2
#define FLOW_TIMEOUT_US 10000 // send anyway after this, so a bad wire cannot hang the link
#define SLOW_BAUD 1000000
// the console asks for 3000000. 3125000, as measured in the reference, stalls after 91 11
#define FAST_BAUD 3000000
#define FAST_BAUD_MIN 2900000
#define FAST_BAUD_MAX 3200000
#define LINK_TIMEOUT_US 2000000
#define PACKET_TIMEOUT_US 5000
#define STATUS_INTERVAL_MS 2000
#define CAPTURE_PAUSE_MS 60000 // leave a capture on screen
#define BUFFER_SIZE 128
#define SUBCMD_SLEEP 0x06 // "set connection state", value 0 tells the joy-con to disconnect
#define SWEEP_POLLS 200 // about 3 s of streaming without a subcommand means this variant failed
#define TRACE_SIZE 24
#define TRACE_BYTES 20
#define KIND_SIZE 6
#define KIND_BYTES 24
#define SUBCMD_LOG 48
#define REPLY_BYTES 26
#define MAX_REPLY_DELAY_US 10000
#define MAX_TOKENS 9
#define BUTTON_COUNT ((int)(sizeof(buttons) / sizeof(buttons[0])))

// same order as src/main.c, so tests/keyboard_demo.py works unchanged
static const char *buttons[] = {"DUP", "DDOWN", "DLEFT", "DRIGHT", "SR", "SL", "MINUS"};

typedef enum { LINK_WAITING, LINK_HANDSHAKE, LINK_MAC, LINK_BAUD, LINK_SETUP, LINK_STREAMING, LINK_STAGES } link_stage;
static const char *stage_names[LINK_STAGES] = {"waiting", "handshake", "mac", "baud", "setup", "streaming"};

static Joycon *jc;
auto_init_mutex(joycon_lock);

// written by core 1, read by core 0 for printing
static volatile link_stage stage;
static volatile link_stage best_stage;
static volatile uint32_t stage_count[LINK_STAGES];
static volatile uint32_t current_baud = SLOW_BAUD;
static volatile uint32_t bad_crc, unknown, line_errors, link_drops;
static uint8_t last_odd[16];
static volatile uint32_t last_odd_length;
static volatile uint32_t charger_writes;

// the commands of the latest attach attempt, in order, status polls left out
static struct {
    uint32_t ms;
    uint8_t length;
    bool answered;
    uint8_t bytes[TRACE_BYTES];
} trace[TRACE_SIZE];
static volatile uint32_t trace_count;
static uint32_t trace_start;
static volatile bool clear_requested;
static bool capture_requested;

// what the console sends once streaming, and what we answer
static volatile uint32_t polls, subcommands, rumbles;
static uint8_t subcommand_log[SUBCMD_LOG];
static uint8_t subcommand_value[SUBCMD_LOG];
static uint32_t subcommand_ms[SUBCMD_LOG]; // since the attempt's first handshake
static uint32_t subcommand_repeat[SUBCMD_LOG];
static volatile uint32_t subcommand_logged;
static struct {
    uint32_t count;
    uint16_t length;
    uint8_t bytes[KIND_BYTES];
} kinds[KIND_SIZE]; // distinct requests, told apart by length and report id
static volatile uint32_t kind_count;
static uint8_t last_reply[REPLY_BYTES];
static volatile uint32_t report_delay_us;

// flow control line, high means the console is ready for data
static volatile bool use_flow = false;

// experiments, set over serial
static volatile uint32_t fast_baud = FAST_BAUD;
static volatile bool mute_polls; // stop answering status polls, to see whether the console notices
static volatile uint32_t muted;
static volatile uint32_t flow_ready, flow_waited, flow_timeouts, flow_changes;
static volatile uint32_t flow_longest_us;

// serial input, so it can be told apart from the console ignoring us
// the sweep tries the parts of the setup that are our own invention
typedef struct {
    int mac;     // 0 locally administered, 1 nintendo prefix, 2 the captured joy-con's address
    int charger; // see wired_charger_mode
} setup_variant;
static const setup_variant sweep_variants[] = {{0, 0}, {1, 0}, {2, 0}, {1, 1}, {1, 2}, {2, 2}};
#define SWEEP_COUNT ((int)(sizeof(sweep_variants) / sizeof(sweep_variants[0])))
static const char *mac_names[] = {"own", "nintendo prefix", "captured"};
static const char *charger_names[] = {"plain ack", "status 0f", "echo settings"};
static uint8_t addresses[3][6];

static volatile bool sweep_requested, sweeping, sweep_found, attempt_active, force_drop;
static volatile int sweep_index;
static volatile uint32_t attempt_polls;
static volatile uint32_t sweep_polls[SWEEP_COUNT]; // polls seen, 0 means not tried yet

static volatile uint32_t input_lines;
static volatile uint32_t buttons_seen;
static const char *selftest_result = "not run";

// ---------- self test against captured traffic ---------- //

static bool replay(Joycon *test, const uint8_t *request, size_t request_length,
                   uint8_t *reply, size_t *reply_length, wired_event expected) {
    wired_parser parser;
    wired_parser_reset(&parser);
    for (size_t i = 0; i < request_length; i++) {
        if (wired_parser_feed(&parser, request[i])) {
            return wired_handle_packet(test, parser.data, parser.length, reply, reply_length) == expected;
        }
    }
    return false;
}

static const char *run_selftest(void) {
    static Joycon test;
    static const uint8_t address[6] = {0x7c, 0xbb, 0x8a, 0x9c, 0x67, 0x31};
    static const struct {
        const char *name;
        wired_event event;
        uint8_t request[20];
        uint8_t request_length;
        uint8_t reply[20];
        uint8_t reply_length;
    } cases[] = {
        {"FAIL: handshake", WIRED_HANDSHAKE,
         {0xa1, 0xa2, 0xa3, 0xa4, 0x19, 0x01, 0x03, 0x07, 0x00, 0xa5, 0x02, 0x01, 0x7e, 0x00, 0x00, 0x00}, 16,
         {0x19, 0x81, 0x03, 0x07, 0x00, 0xa5, 0x02, 0x02, 0x7d, 0x00, 0x00, 0x64}, 12},
        {"FAIL: mac", WIRED_MAC,
         {0x19, 0x01, 0x03, 0x07, 0x00, 0x91, 0x01, 0x00, 0x00, 0x00, 0x00, 0x24}, 12,
         {0x19, 0x81, 0x03, 0x0f, 0x00, 0x94, 0x01, 0x08, 0x00, 0x00, 0xfa, 0xe8, 0x01, 0x31, 0x67, 0x9c, 0x8a, 0xbb, 0x7c, 0x00}, 20},
        {"FAIL: baud", WIRED_BAUD,
         {0x19, 0x01, 0x03, 0x0f, 0x00, 0x91, 0x20, 0x08, 0x00, 0x00, 0xbd, 0xb1, 0xc0, 0xc6, 0x2d, 0x00, 0x00, 0x00, 0x00, 0x00}, 20,
         {0x19, 0x81, 0x03, 0x07, 0x00, 0x94, 0x20, 0x00, 0x00, 0x00, 0x00, 0xa8}, 12},
        {"FAIL: setup 11", WIRED_SETUP,
         {0x19, 0x01, 0x03, 0x07, 0x00, 0x91, 0x11, 0x00, 0x00, 0x00, 0x00, 0x0e}, 12,
         {0x19, 0x81, 0x03, 0x07, 0x00, 0x94, 0x11, 0x00, 0x00, 0x0f, 0x00, 0x33}, 12},
        {"FAIL: setup 10", WIRED_SETUP,
         {0x19, 0x01, 0x03, 0x07, 0x00, 0x91, 0x10, 0x00, 0x00, 0x00, 0x00, 0x3d}, 12,
         {0x19, 0x81, 0x03, 0x07, 0x00, 0x94, 0x10, 0x00, 0x00, 0x00, 0x00, 0xd6}, 12},
        {"FAIL: setup 12", WIRED_SETUP,
         {0x19, 0x01, 0x03, 0x0b, 0x00, 0x91, 0x12, 0x04, 0x00, 0x00, 0x12, 0xa6, 0x0f, 0x00, 0x00, 0x00}, 16,
         {0x19, 0x81, 0x03, 0x07, 0x00, 0x94, 0x12, 0x00, 0x00, 0x00, 0x00, 0xb0}, 12},
        {"FAIL: charger", WIRED_CHARGER,
         {0x19, 0x01, 0x03, 0x0b, 0x00, 0x91, 0x02, 0x04, 0x00, 0x00, 0x38, 0xe6, 0x14, 0x00, 0x00, 0x00}, 16,
         {0x19, 0x81, 0x03, 0x07, 0x00, 0x94, 0x02, 0x00, 0x00, 0x00, 0x00, 0x9a}, 12},
    };
    uint8_t reply[WIRED_MAX_PACKET];
    size_t reply_length = 0;

    joycon_init(&test, JOYCON_LEFT, JC_COLOR_GRAY);
    memcpy(test.address, address, sizeof(address));

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (!replay(&test, cases[i].request, cases[i].request_length, reply, &reply_length, cases[i].event) ||
            reply_length != cases[i].reply_length ||
            memcmp(reply, cases[i].reply, reply_length) != 0) {
            return cases[i].name;
        }
    }

    // tunnelled subcommand: the reply must be a 0x21 report answering subcommand 0x02
    if (!replay(&test, captured_device_info, sizeof(captured_device_info), reply, &reply_length, WIRED_REPORT) ||
        reply_length != 61 || reply[12] != 0x21 || reply[25] != 0x82 || reply[26] != 0x02 ||
        reply[11] != wired_crc(reply + 4, 7) || reply[10] != wired_crc(reply + 12, 49)) {
        return "FAIL: device info";
    }
    return "PASS";
}

// ---------- core 1: the console link ---------- //

static void set_baud(uint32_t baud) {
    uart_tx_wait_blocking(uart0);
    uart_set_baudrate(uart0, baud);
    current_baud = baud;
}

static void enter_stage(link_stage next) {
    stage = next;
    if (next > best_stage) best_stage = next;
    stage_count[next]++;
}

static void remember_odd_packet(const uint8_t *packet, size_t length) {
    if (length > sizeof(last_odd)) length = sizeof(last_odd);
    memcpy(last_odd, packet, length);
    last_odd_length = length;
}

static void add_trace(const uint8_t *packet, size_t length, bool answered) {
    if (trace_count >= TRACE_SIZE) return;
    size_t kept = length > TRACE_BYTES ? TRACE_BYTES : length;
    trace[trace_count].ms = (time_us_32() - trace_start) / 1000;
    trace[trace_count].length = (uint8_t)kept;
    trace[trace_count].answered = answered;
    memcpy(trace[trace_count].bytes, packet, kept);
    trace_count++;
}

static void record_request(const uint8_t *packet, size_t length) {
    if (length <= 12) return;
    uint8_t report_id = packet[12];
    if (report_id == 0x01) {
        subcommands++;
        // repeats of the previous one are counted rather than listed
        if (length > 23 && subcommand_logged && subcommand_log[subcommand_logged - 1] == packet[22] &&
            subcommand_value[subcommand_logged - 1] == packet[23]) {
            subcommand_repeat[subcommand_logged - 1]++;
        } else if (length > 23 && subcommand_logged < SUBCMD_LOG) {
            subcommand_repeat[subcommand_logged] = 1;
            subcommand_log[subcommand_logged] = packet[22];
            subcommand_value[subcommand_logged] = packet[23];
            subcommand_ms[subcommand_logged] = (time_us_32() - trace_start) / 1000;
            subcommand_logged++;
        }
    } else if (report_id == 0x10) {
        rumbles++;
    } else {
        polls++;
    }

    for (uint32_t i = 0; i < kind_count; i++) {
        if (kinds[i].length == length && kinds[i].bytes[12] == report_id) {
            kinds[i].count++;
            return;
        }
    }
    if (kind_count >= KIND_SIZE) return;
    kinds[kind_count].count = 1;
    kinds[kind_count].length = (uint16_t)length;
    memset(kinds[kind_count].bytes, 0, KIND_BYTES);
    memcpy(kinds[kind_count].bytes, packet, length < KIND_BYTES ? length : KIND_BYTES);
    kind_count++;
}

static void wait_for_console(void) {
    if (gpio_get(FLOW_PIN)) {
        flow_ready++;
        return;
    }
    uint32_t start = time_us_32();
    while (!gpio_get(FLOW_PIN)) {
        if (time_us_32() - start > FLOW_TIMEOUT_US) {
            flow_timeouts++;
            return;
        }
    }
    uint32_t waited = time_us_32() - start;
    if (waited > flow_longest_us) flow_longest_us = waited;
    flow_waited++;
}

// counts passes of the main loop that saw the line change, from the latched edge flags
static void watch_flow(void) {
    uint32_t mask = (uint32_t)(GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE) << (4 * (FLOW_PIN % 8));
    if (io_bank0_hw->intr[FLOW_PIN / 8] & mask) {
        flow_changes++;
        io_bank0_hw->intr[FLOW_PIN / 8] = mask;
    }
}

// called with the lock held, before the console asks for the address
static void start_attempt(void) {
    force_drop = false;
    attempt_polls = 0;
    attempt_active = sweeping && !sweep_found;
    if (!attempt_active) return;
    memcpy(jc->address, addresses[sweep_variants[sweep_index].mac], 6);
    wired_charger_mode = sweep_variants[sweep_index].charger;
}

static void sweep_report(const uint8_t *packet, size_t length) {
    if (!attempt_active) return;
    attempt_polls++;
    sweep_polls[sweep_index] = attempt_polls;
    // being told to sleep is not progress, anything else is
    if (length > 22 && packet[12] == 0x01 && packet[22] != SUBCMD_SLEEP) {
        // the console moved on, keep these settings
        sweep_found = true;
        sweeping = attempt_active = false;
    } else if (attempt_polls >= SWEEP_POLLS) {
        force_drop = true;
    }
}

static void end_attempt(void) {
    force_drop = false;
    if (!attempt_active) return;
    attempt_active = false;
    if (++sweep_index >= SWEEP_COUNT) {
        sweep_index = SWEEP_COUNT - 1;
        sweeping = false;
    }
}

static void handle(const uint8_t *packet, size_t length) {
    uint8_t reply[WIRED_MAX_PACKET];
    size_t reply_length;

    mutex_enter_blocking(&joycon_lock);
    if (length >= 12 && packet[5] == 0xa5) {
        joycon_connected(jc);
        if (stage == LINK_WAITING) start_attempt();
    }
    wired_event event = wired_handle_packet(jc, packet, length, reply, &reply_length);
    mutex_exit(&joycon_lock);

    // a handshake after silence starts a new attempt
    if (event == WIRED_HANDSHAKE && stage == LINK_WAITING) {
        trace_count = 0;
        trace_start = time_us_32();
    }

    if (event != WIRED_REPORT) add_trace(packet, length, reply_length != 0);
    if (event == WIRED_REPORT) {
        record_request(packet, length);
        busy_wait_us_32(report_delay_us);
    }
    if (event == WIRED_REPORT) sweep_report(packet, length);
    if (event == WIRED_REPORT && (mute_polls || force_drop)) {
        muted++;
        reply_length = 0;
    }
    if (reply_length) {
        if (use_flow) wait_for_console();
        uart_write_blocking(uart0, reply, reply_length);
    }
    if (event == WIRED_REPORT) memcpy(last_reply, reply, REPLY_BYTES);
    // acknowledge a sleep command, then go quiet like a real joy-con until the next handshake
    if (event == WIRED_REPORT && length > 23 && packet[12] == 0x01 && packet[22] == SUBCMD_SLEEP &&
        packet[23] == 0x00) {
        force_drop = true;
    }

    switch (event) {
        case WIRED_HANDSHAKE: enter_stage(LINK_HANDSHAKE); break;
        case WIRED_MAC: enter_stage(LINK_MAC); break;
        case WIRED_BAUD: set_baud(fast_baud); enter_stage(LINK_BAUD); break;
        case WIRED_SETUP: enter_stage(LINK_SETUP); break;
        case WIRED_CHARGER: charger_writes++; break;
        case WIRED_REPORT: enter_stage(LINK_STREAMING); break;
        case WIRED_BAD_CRC: bad_crc++; remember_odd_packet(packet, length); break;
        case WIRED_UNKNOWN: unknown++; remember_odd_packet(packet, length); break;
    }
}

static void link_core(void) {
    static wired_parser parser;
    uint32_t last_byte = time_us_32();
    uint32_t last_good = last_byte;

    while (true) {
        while (uart_is_readable(uart0)) {
            uint32_t value = uart_get_hw(uart0)->dr;
            last_byte = time_us_32();
            if (value & 0xf00) {
                line_errors++;
                wired_parser_reset(&parser);
                continue;
            }
            if (wired_parser_feed(&parser, value & 0xff)) {
                uint32_t before = bad_crc;
                handle(parser.data, parser.length);
                wired_parser_reset(&parser);
                if (bad_crc == before) last_good = time_us_32();
            }
        }

        watch_flow();
        if (sweep_requested) {
            sweep_requested = false;
            sweeping = true;
            sweep_found = attempt_active = false;
            sweep_index = 0;
            for (int i = 0; i < SWEEP_COUNT; i++) sweep_polls[i] = 0;
            force_drop = true; // end whatever is running, so the first variant starts clean
        }
        // a new rate applies to a live link straight away
        static uint32_t applied = FAST_BAUD;
        if (applied != fast_baud) {
            applied = fast_baud;
            if (current_baud != SLOW_BAUD) set_baud(applied);
        }

        uint32_t now = time_us_32();
        if (parser.length && now - last_byte > PACKET_TIMEOUT_US) wired_parser_reset(&parser);

        // the console went quiet (rail removed, asleep, or we lost sync), start over
        if ((stage != LINK_WAITING || current_baud != SLOW_BAUD) && now - last_good > LINK_TIMEOUT_US) {
            set_baud(SLOW_BAUD);
            wired_parser_reset(&parser);
            stage = LINK_WAITING;
            link_drops++;
            end_attempt();
            mutex_enter_blocking(&joycon_lock);
            joycon_disconnected(jc);
            mutex_exit(&joycon_lock);
        }

        if (clear_requested) {
            best_stage = stage;
            for (int i = 0; i < LINK_STAGES; i++) stage_count[i] = 0;
            bad_crc = unknown = line_errors = link_drops = charger_writes = 0;
            trace_count = 0;
            last_odd_length = 0;
            polls = subcommands = rumbles = 0;
            subcommand_logged = 0;
            kind_count = 0;
            flow_ready = flow_waited = flow_timeouts = flow_changes = flow_longest_us = 0;
            muted = 0;
            clear_requested = false;
        }
    }
}

// ---------- core 0: serial ---------- //

// presses the buttons a console might use to register a controller, one group at a time
#define PRESS_MS 1000
#define PRESS_STEPS 7
static const char *press_groups[PRESS_STEPS][3] = {
    {"L"}, {"ZL"}, {"L", "ZL"}, {"SL", "SR"}, {"MINUS"}, {"CAPTURE"}, {"DDOWN"},
};
static const char *press_names[PRESS_STEPS] = {"L", "ZL", "L+ZL", "SL+SR", "MINUS", "CAPTURE", "DDOWN"};
static int press_step = -1; // not running
static bool press_held;
static absolute_time_t press_next;
static uint32_t press_before;
static uint32_t press_result[PRESS_STEPS];
static bool press_done[PRESS_STEPS];

// alternates one second held and one second released, without blocking
static void run_presses(void) {
    if (press_step < 0 || !time_reached(press_next)) return;
    press_next = make_timeout_time_ms(PRESS_MS);

    if (!press_held && press_step >= PRESS_STEPS) {
        press_step = -1;
        return;
    }
    mutex_enter_blocking(&joycon_lock);
    if (!press_held) {
        press_before = subcommands;
        jc->btn_press_report(jc, press_groups[press_step], press_groups[press_step][1] ? 2 : 1);
        buttons_seen |= jc->buttons_held;
    } else {
        jc->btn_press_report(jc, NULL, 0);
        press_result[press_step] = subcommands - press_before;
        press_done[press_step] = true;
        press_step++;
    }
    mutex_exit(&joycon_lock);
    press_held = !press_held;
}

static void handle_line(char *line) {
    if (strcmp(line, "clear") == 0) {
        clear_requested = true;
        return;
    }

    if (strncmp(line, "delay ", 6) == 0) {
        long delay = atol(line + 6);
        if (delay >= 0 && delay <= MAX_REPLY_DELAY_US) report_delay_us = (uint32_t)delay;
        return;
    }

    if (strncmp(line, "match ", 6) == 0) {
        wired_match_capture = atoi(line + 6) != 0;
        return;
    }

    if (strncmp(line, "flow ", 5) == 0) {
        use_flow = atoi(line + 5) != 0;
        clear_requested = true;
        return;
    }

    if (strcmp(line, "capture") == 0) {
        capture_requested = true;
        return;
    }

    if (strncmp(line, "rate ", 5) == 0) {
        long rate = atol(line + 5);
        if (rate >= FAST_BAUD_MIN && rate <= FAST_BAUD_MAX) fast_baud = (uint32_t)rate;
        return;
    }
    if (strncmp(line, "mute ", 5) == 0) {
        mute_polls = atoi(line + 5) != 0;
        clear_requested = true;
        return;
    }

    if (strncmp(line, "replay ", 7) == 0) {
        wired_replay_capture = atoi(line + 7) != 0;
        clear_requested = true;
        return;
    }
    if (strncmp(line, "corrupt ", 8) == 0) {
        int mode = atoi(line + 8);
        if (mode >= 0 && mode <= 2) wired_corrupt = mode;
        clear_requested = true;
        return;
    }

    if (strcmp(line, "sweep") == 0) {
        sweep_requested = true;
        clear_requested = true;
        return;
    }

    if (strcmp(line, "press") == 0) {
        press_step = 0;
        press_held = false;
        press_next = get_absolute_time();
        for (int i = 0; i < PRESS_STEPS; i++) press_done[i] = false;
        return;
    }

    char *token = strtok(line, ",");
    char *values[MAX_TOKENS];
    int count = 0;
    while (token != NULL && count < MAX_TOKENS) {
        values[count++] = token;
        token = strtok(NULL, ",");
    }
    if (count < 2) return;
    input_lines++;

    mutex_enter_blocking(&joycon_lock);
    float sticks[4] = {(float)atof(values[0]), (float)atof(values[1]), 0.0f, 0.0f};
    jc->stick_update(jc, sticks);
    for (int i = 0; i < count - 2 && i < BUTTON_COUNT; i++) {
        if (atoi(values[i + 2])) {
            jc->press(jc, buttons[i]);
        } else {
            jc->release(jc, buttons[i]);
        }
    }
    buttons_seen |= jc->buttons_held;
    mutex_exit(&joycon_lock);
}

static void read_serial(void) {
    static char buffer[BUFFER_SIZE];
    static int index = 0;

    int c;
    while ((c = getchar_timeout_us(0)) != PICO_ERROR_TIMEOUT) {
        if (c == '\n' || c == '\r') {
            buffer[index] = '\0';
            if (index) handle_line(buffer);
            index = 0;
        } else if (index < BUFFER_SIZE - 1) {
            buffer[index++] = (char)c;
        }
    }
}

static void print_status(void) {
    printf("\n===== wired_joycon  selftest %s =====\n", selftest_result);
    printf("stage=%s  furthest=%s  baud=%lu\n", stage_names[stage], stage_names[best_stage],
           (unsigned long)current_baud);
    printf("packets: handshake=%lu mac=%lu baud=%lu setup=%lu reports=%lu\n",
           (unsigned long)stage_count[LINK_HANDSHAKE], (unsigned long)stage_count[LINK_MAC],
           (unsigned long)stage_count[LINK_BAUD], (unsigned long)stage_count[LINK_SETUP],
           (unsigned long)stage_count[LINK_STREAMING]);
    printf("problems: bad_crc=%lu unknown=%lu line_errors=%lu link_drops=%lu\n",
           (unsigned long)bad_crc, (unsigned long)unknown, (unsigned long)line_errors,
           (unsigned long)link_drops);
    printf("charger writes: %lu\n", (unsigned long)charger_writes);
    printf("streaming requests: polls=%lu subcommands=%lu rumble=%lu  reply delay=%lu us\n",
           (unsigned long)polls, (unsigned long)subcommands, (unsigned long)rumbles,
           (unsigned long)report_delay_us);
    printf("subcommands in order (id value @ms):");
    for (uint32_t i = 0; i < subcommand_logged; i++) {
        printf(" %02X %02X @%lu x%lu,", subcommand_log[i], subcommand_value[i], (unsigned long)subcommand_ms[i],
               (unsigned long)subcommand_repeat[i]);
    }
    printf("\n");
    for (uint32_t i = 0; i < kind_count; i++) {
        int shown = kinds[i].length < KIND_BYTES ? kinds[i].length : KIND_BYTES;
        printf("  request len=%u x%lu:", kinds[i].length, (unsigned long)kinds[i].count);
        for (int j = 0; j < shown; j++) printf(" %02X", kinds[i].bytes[j]);
        printf("\n");
    }
    printf("experiments: fast rate=%lu  mute %s (polls left unanswered=%lu)\n", (unsigned long)fast_baud,
           mute_polls ? "ON" : "off", (unsigned long)muted);
    printf("             replay captured report %s  corrupt=%d\n", wired_replay_capture ? "ON" : "off",
           wired_corrupt);
    printf("sweep: %s\n", sweep_found ? "FOUND, subcommands arrived with the variant marked >"
                          : sweeping    ? "running"
                                        : "not running");
    for (int i = 0; i < SWEEP_COUNT; i++) {
        printf("  %c mac=%-15s charger=%-13s polls=%lu\n", i == sweep_index ? '>' : ' ',
               mac_names[sweep_variants[i].mac], charger_names[sweep_variants[i].charger],
               (unsigned long)sweep_polls[i]);
    }
    printf("button presses: %s", press_step >= 0 ? "running " : "");
    for (int i = 0; i < PRESS_STEPS; i++) {
        if (press_done[i]) printf(" %s:%lu", press_names[i], (unsigned long)press_result[i]);
    }
    printf("  (number is subcommands received during that press)\n");
    printf("flow control %s: line is %s  changes=%lu  replies: ready=%lu waited=%lu timed out=%lu  longest wait=%lu us\n",
           use_flow ? "on" : "off", gpio_get(FLOW_PIN) ? "high" : "low", (unsigned long)flow_changes,
           (unsigned long)flow_ready, (unsigned long)flow_waited, (unsigned long)flow_timeouts,
           (unsigned long)flow_longest_us);
    printf("  report matching: %s\n", wired_match_capture ? "on" : "off");
    printf("  last reply:");
    for (int i = 0; i < REPLY_BYTES; i++) printf(" %02X", last_reply[i]);
    printf("\n");
    printf("serial input lines=%lu  buttons ever pressed=0x%05lx\n", (unsigned long)input_lines,
           (unsigned long)buttons_seen);
    printf("latest attempt (* = we replied):\n");
    for (uint32_t i = 0; i < trace_count; i++) {
        printf("  %5lu ms %c", (unsigned long)trace[i].ms, trace[i].answered ? '*' : ' ');
        for (int j = 0; j < trace[i].length; j++) printf(" %02X", trace[i].bytes[j]);
        printf("\n");
    }
    if (last_odd_length) {
        printf("last odd packet:");
        for (uint32_t i = 0; i < last_odd_length; i++) printf(" %02X", last_odd[i]);
        printf("\n");
    }
    printf("stick=%.2f,%.2f  buttons=0x%05lx  player_leds=0x%02x\n", jc->sticks[0], jc->sticks[1],
           (unsigned long)jc->buttons_held, jc->get_player_leds(jc));
    printf("type 'clear' to reset counters, 'delay 4000' to wait that many us before status replies, 'match 0' or 'match 1', 'flow 0' or 'flow 1', 'capture', 'rate 3050000', 'mute 1' or 'mute 0', 'replay 1', 'corrupt 1' or 'corrupt 2', 'sweep', 'press'\n");
}

int main(void) {
    stdio_init_all();

    jc = joycon_create(JOYCON_LEFT, JC_COLOR_NEON_BLUE);

    // locally administered address made from this board's id
    pico_unique_board_id_t id;
    pico_get_unique_board_id(&id);
    jc->address[0] = 0x02;
    memcpy(jc->address + 1, id.id + 3, 5);

    static const uint8_t captured_address[6] = {0x7c, 0xbb, 0x8a, 0x9c, 0x67, 0x31};
    memcpy(addresses[0], jc->address, 6);
    memcpy(addresses[1], captured_address, 3);
    memcpy(addresses[1] + 3, id.id + 5, 3);
    memcpy(addresses[2], captured_address, 6);

    selftest_result = run_selftest();

    for (int i = 0; i < 16; i += 4) {
        uint32_t random = get_rand_32();
        memcpy(wired_ltk + i, &random, 4);
    }

    uart_init(uart0, SLOW_BAUD);
    uart_set_format(uart0, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(uart0, true);
    gpio_set_function(RX_PIN, GPIO_FUNC_UART);
    gpio_disable_pulls(RX_PIN);
    gpio_init(FLOW_PIN); // input
    gpio_disable_pulls(FLOW_PIN);
    gpio_set_inover(RX_PIN, GPIO_OVERRIDE_INVERT); // console to joy-con line is inverted
    // only drive the console line if the protocol code checks out
    if (strcmp(selftest_result, "PASS") == 0) {
        gpio_set_function(TX_PIN, GPIO_FUNC_UART);
        multicore_launch_core1(link_core);
    }

    absolute_time_t next_status = make_timeout_time_ms(STATUS_INTERVAL_MS);
    while (true) {
        read_serial();
        run_presses();
        if (capture_requested) {
            capture_requested = false;
            capture_run();
            next_status = make_timeout_time_ms(CAPTURE_PAUSE_MS);
        }
        if (time_reached(next_status)) {
            print_status();
            next_status = make_timeout_time_ms(STATUS_INTERVAL_MS);
        }
        sleep_ms(1);
    }
}
