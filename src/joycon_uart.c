// uart glue between the rail and a Joycon object, the wired counterpart of joycon_bt.c
// everything in the link loop runs on the second core: it never prints or writes flash
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/flash.h"
#include "hardware/uart.h"
#include "hardware/gpio.h"
#include "joycon_uart.h"
#include "joycon_wired_protocol.h"

// ---------- constants and state ---------- //

#define RAIL_UART uart0
#define SLOW_BAUD 1000000
#define FAST_BAUD 3000000         // 3125000, as measured by others, stalls on our console
#define LINK_TIMEOUT_US 2000000   // this long without a good packet means the rail is gone
#define PACKET_TIMEOUT_US 5000    // a packet that stops halfway is thrown away
#define UART_ERROR_BITS 0xf00     // framing, parity, break and overrun flags

static Joycon *wired_joycon;
static wired_parser parser;
static uint32_t last_good_us;

// shared between the cores
static volatile bool core_ready;
static volatile bool enabled;
static volatile bool active;
static volatile joycon_uart_stats counters;

// ---------- link control ---------- //

static void set_baud(uint32_t baud) {
    uart_tx_wait_blocking(RAIL_UART); // the last reply has to leave at the old rate
    uart_set_baudrate(RAIL_UART, baud);
    counters.baud = baud;
}

static void start_link(void) {
    joycon_connected(wired_joycon, JOYCON_LINK_WIRED);
    active = true;
    counters.handshakes++;
}

static void end_link(void) {
    if (counters.baud != SLOW_BAUD) set_baud(SLOW_BAUD); // every connection starts slow
    wired_parser_reset(&parser);
    if (!active) return;
    joycon_disconnected(wired_joycon, JOYCON_LINK_WIRED);
    active = false;
    counters.drops++;
}

// ---------- packets ---------- //

static void handle_packet(const uint8_t *packet, size_t length) {
    if (!enabled) return;

    // a handshake opens the link, nothing else is answered without one
    if (wired_is_handshake(packet, length)) {
        start_link();
    } else if (!active) {
        return;
    }

    uint8_t reply[WIRED_MAX_PACKET];
    size_t reply_length;
    wired_event event = wired_handle_packet(wired_joycon, packet, length, reply, &reply_length);

    if (reply_length) uart_write_blocking(RAIL_UART, reply, reply_length);

    switch (event) {
        case WIRED_BAD_CRC: counters.bad_crc++; return; // does not count as a sign of life
        case WIRED_UNKNOWN: counters.unknown++; break;
        case WIRED_BAUD: set_baud(FAST_BAUD); break;
        case WIRED_REPORT: counters.reports++; break;
        default: break;
    }
    last_good_us = time_us_32();

    // acknowledged above, now go quiet until the next handshake
    if (wired_is_sleep_request(packet, length)) end_link();
}

// ---------- core 1 ---------- //

static void link_core(void) {
    // lets core 0 pause this core while bluetooth writes pairing keys to flash
    flash_safe_execute_core_init();
    core_ready = true;

    uint32_t last_byte_us = time_us_32();

    while (true) {
        while (uart_is_readable(RAIL_UART)) {
            uint32_t value = uart_get_hw(RAIL_UART)->dr;
            last_byte_us = time_us_32();

            if (value & UART_ERROR_BITS) {
                counters.line_errors++;
                wired_parser_reset(&parser);
            } else if (wired_parser_feed(&parser, (uint8_t)value)) {
                handle_packet(parser.data, parser.length);
                wired_parser_reset(&parser);
            }
        }

        uint32_t now = time_us_32();
        if (parser.length && now - last_byte_us > PACKET_TIMEOUT_US) wired_parser_reset(&parser);

        // the console went quiet: rail removed, asleep, or we lost sync
        if ((active || counters.baud != SLOW_BAUD) && now - last_good_us > LINK_TIMEOUT_US) {
            end_link();
        }
    }
}

// ---------- setup ---------- //

void joycon_uart_init(Joycon *jc) {
    wired_joycon = jc;
    counters.baud = SLOW_BAUD;

    uart_init(RAIL_UART, SLOW_BAUD);
    uart_set_format(RAIL_UART, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(RAIL_UART, true);

    gpio_set_function(WIRED_RX_PIN, GPIO_FUNC_UART);
    gpio_disable_pulls(WIRED_RX_PIN);
    gpio_set_inover(WIRED_RX_PIN, GPIO_OVERRIDE_INVERT); // console to joy-con line is inverted
    gpio_set_function(WIRED_TX_PIN, GPIO_FUNC_UART);

    multicore_launch_core1(link_core);
    while (!core_ready) tight_loop_contents();
}

void joycon_uart_enable(void) {
    enabled = true;
}

bool joycon_uart_active(void) {
    return active;
}

void joycon_uart_get_stats(joycon_uart_stats *stats) {
    stats->baud = counters.baud;
    stats->handshakes = counters.handshakes;
    stats->reports = counters.reports;
    stats->drops = counters.drops;
    stats->bad_crc = counters.bad_crc;
    stats->unknown = counters.unknown;
    stats->line_errors = counters.line_errors;
}
