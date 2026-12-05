// receive-only sniffer for the joy-con rail, console -> joy-con data line
// wiring: rail P11 -> 1k -> GP1, 10k from P11 to GND, rail P1 -> GND
// this program never drives a pin that is wired to the rail
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/uart.h"
#include "hardware/irq.h"
#include "hardware/gpio.h"
#include "hardware/structs/io_bank0.h"

#define RX_PIN 1
#define BAUD 1000000
#define CAPTURE_SIZE 4096
#define PACKET_GAP_US 2000
#define PRINT_INTERVAL_MS 3000
#define MAX_PACKET 64
#define MAX_LINES 60

// each entry is the raw uart data register: byte in bits 0-7, error flags in bits 8-11
static uint16_t capture[CAPTURE_SIZE];
static uint32_t stamp[CAPTURE_SIZE];
static volatile uint32_t captured;
static volatile uint32_t dropped;

static bool even_parity;
static uint32_t edge_polls; // how many main loop passes saw an edge on the pin

static const uint8_t expected[] = {0xa1, 0xa2, 0xa3, 0xa4, 0x19, 0x01, 0x03, 0x07,
                                   0x00, 0xa5, 0x02, 0x01, 0x7e, 0x00, 0x00, 0x00};

static void on_uart_rx(void) {
    while (uart_is_readable(uart0)) {
        uint16_t value = (uint16_t)uart_get_hw(uart0)->dr;
        if (captured < CAPTURE_SIZE) {
            capture[captured] = value;
            stamp[captured] = time_us_32();
            captured++;
        } else {
            dropped++;
        }
    }
}

static void clear_capture(void) {
    irq_set_enabled(UART0_IRQ, false);
    while (uart_is_readable(uart0)) (void)uart_get_hw(uart0)->dr;
    captured = 0;
    dropped = 0;
    edge_polls = 0;
    irq_set_enabled(UART0_IRQ, true);
}

static void apply_format(void) {
    uart_set_format(uart0, 8, 1, even_parity ? UART_PARITY_EVEN : UART_PARITY_NONE);
}

// edge events latch in the raw interrupt register even with the interrupt disabled
static void poll_edges(void) {
    uint32_t mask = (uint32_t)(GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE) << (4 * (RX_PIN % 8));
    if (io_bank0_hw->intr[RX_PIN / 8] & mask) {
        edge_polls++;
        io_bank0_hw->intr[RX_PIN / 8] = mask;
    }
}

static void print_packet(const uint8_t *bytes, int length, int errors, int repeats, uint32_t at_ms) {
    printf("  t=%lu ms  x%d  len=%d  errors=%d :", (unsigned long)at_ms, repeats, length, errors);
    for (int i = 0; i < length; i++) printf(" %02X", bytes[i]);
    printf("\n");
}

static void print_report(void) {
    uint32_t count = captured;
    uint32_t framing = 0, parity = 0, breaks = 0, overrun = 0, matches = 0;

    for (uint32_t i = 0; i < count; i++) {
        if (capture[i] & 0x100) framing++;
        if (capture[i] & 0x200) parity++;
        if (capture[i] & 0x400) breaks++;
        if (capture[i] & 0x800) overrun++;
    }
    for (uint32_t i = 0; i + sizeof(expected) <= count; i++) {
        size_t j = 0;
        while (j < sizeof(expected) && (capture[i + j] & 0xff) == expected[j]) j++;
        if (j == sizeof(expected)) matches++;
    }

    printf("\n===== rail_rx  %d baud 8%c1 =====\n", BAUD, even_parity ? 'E' : 'N');
    printf("bytes=%lu dropped=%lu  framing=%lu parity=%lu break=%lu overrun=%lu  edge_activity=%lu\n",
           (unsigned long)count, (unsigned long)dropped, (unsigned long)framing,
           (unsigned long)parity, (unsigned long)breaks, (unsigned long)overrun,
           (unsigned long)edge_polls);
    printf("handshake matches: %lu\n", (unsigned long)matches);

    if (count == 0) {
        printf("nothing captured yet, slide the rail on\n");
    } else {
        // split on gaps in time and collapse identical back to back packets
        uint8_t current[MAX_PACKET], previous[MAX_PACKET];
        int length = 0, errors = 0, previous_length = 0, previous_errors = 0, repeats = 0, lines = 0;
        uint32_t start = stamp[0], previous_start = 0;

        for (uint32_t i = 0; i < count && lines < MAX_LINES; i++) {
            if (length == 0) start = stamp[i];
            current[length++] = capture[i] & 0xff;
            if (capture[i] & 0xf00) errors++;

            bool end = i + 1 == count || length == MAX_PACKET || stamp[i + 1] - stamp[i] > PACKET_GAP_US;
            if (!end) continue;

            if (repeats && length == previous_length && errors == previous_errors &&
                memcmp(current, previous, length) == 0) {
                repeats++;
            } else {
                if (repeats) {
                    print_packet(previous, previous_length, previous_errors, repeats,
                                 (previous_start - stamp[0]) / 1000);
                    lines++;
                }
                memcpy(previous, current, length);
                previous_length = length;
                previous_errors = errors;
                previous_start = start;
                repeats = 1;
            }
            length = 0;
            errors = 0;
        }
        if (repeats && lines < MAX_LINES) {
            print_packet(previous, previous_length, previous_errors, repeats,
                         (previous_start - stamp[0]) / 1000);
        }
    }
    printf("keys: c = clear capture, p = toggle parity (also clears)\n");
}

int main(void) {
    stdio_init_all();

    uart_init(uart0, BAUD);
    gpio_set_function(RX_PIN, GPIO_FUNC_UART);
    gpio_disable_pulls(RX_PIN);
    gpio_set_inover(RX_PIN, GPIO_OVERRIDE_INVERT); // the line idles low
    apply_format();
    uart_set_fifo_enabled(uart0, true);

    irq_set_exclusive_handler(UART0_IRQ, on_uart_rx);
    irq_set_priority(UART0_IRQ, 0);
    clear_capture();
    uart_set_irq_enables(uart0, true, false);

    absolute_time_t next_print = make_timeout_time_ms(PRINT_INTERVAL_MS);
    while (true) {
        poll_edges();

        int key = getchar_timeout_us(0);
        if (key == 'c') {
            clear_capture();
        } else if (key == 'p') {
            even_parity = !even_parity;
            apply_format();
            clear_capture();
        }

        if (time_reached(next_print)) {
            print_report();
            next_print = make_timeout_time_ms(PRINT_INTERVAL_MS);
        }
    }
}
