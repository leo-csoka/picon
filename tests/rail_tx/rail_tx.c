// stage 2: answer the first wired handshake packet and log what the console does next
// wiring: rail P11 -> 1k -> GP1, 10k from P11 to GND, rail P1 -> GND
//         GP0 -> 1k -> (rail P6) -> 1k -> GND, the divider brings 3.3v down to about 1.65v
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/uart.h"
#include "hardware/irq.h"
#include "hardware/gpio.h"

#define TX_PIN 0
#define RX_PIN 1
#define BAUD 1000000
#define CAPTURE_SIZE 8192
#define PACKET_GAP_US 2000
#define PRINT_INTERVAL_MS 3000
#define MAX_PACKET 64
#define MAX_LINES 60

// the console's first request, without the a1 a2 a3 a4 preamble
static const uint8_t handshake[] = {0x19, 0x01, 0x03, 0x07, 0x00, 0xa5,
                                    0x02, 0x01, 0x7e, 0x00, 0x00, 0x00};
static const uint8_t handshake_reply[] = {0x19, 0x81, 0x03, 0x07, 0x00, 0xa5,
                                          0x02, 0x02, 0x7d, 0x00, 0x00, 0x64};
// what the console should send once it accepts the reply
static const uint8_t mac_request[] = {0x19, 0x01, 0x03, 0x07, 0x00, 0x91,
                                      0x01, 0x00, 0x00, 0x00, 0x00, 0x24};

#define MATCH_SIZE 12

// each entry is the raw uart data register: byte in bits 0-7, error flags in bits 8-11
static uint16_t capture[CAPTURE_SIZE];
static uint32_t stamp[CAPTURE_SIZE];
static volatile uint32_t captured;
static volatile uint32_t dropped;
static volatile uint32_t handshakes;
static volatile uint32_t replies;
static volatile uint32_t mac_requests;
static volatile bool reply_enabled = true;

static uint8_t window[MATCH_SIZE]; // the most recent bytes received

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

        memmove(window, window + 1, MATCH_SIZE - 1);
        window[MATCH_SIZE - 1] = value & 0xff;

        if (memcmp(window, handshake, MATCH_SIZE) == 0) {
            handshakes++;
            if (reply_enabled) {
                // 12 bytes fit in the tx fifo, so this does not stall the interrupt
                uart_write_blocking(uart0, handshake_reply, sizeof(handshake_reply));
                replies++;
            }
        } else if (memcmp(window, mac_request, MATCH_SIZE) == 0) {
            mac_requests++;
        }
    }
}

static void clear_capture(void) {
    irq_set_enabled(UART0_IRQ, false);
    while (uart_is_readable(uart0)) (void)uart_get_hw(uart0)->dr;
    captured = 0;
    dropped = 0;
    handshakes = 0;
    replies = 0;
    mac_requests = 0;
    memset(window, 0, sizeof(window));
    irq_set_enabled(UART0_IRQ, true);
}

static void print_packet(const uint8_t *bytes, int length, int errors, int repeats, uint32_t at_ms) {
    printf("  t=%lu ms  x%d  len=%d  errors=%d :", (unsigned long)at_ms, repeats, length, errors);
    for (int i = 0; i < length; i++) printf(" %02X", bytes[i]);
    printf("\n");
}

// split on gaps in time and collapse identical back to back packets
static void print_packets(uint32_t count) {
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

static void print_report(void) {
    uint32_t count = captured;

    printf("\n===== rail_tx  %d baud 8N1  replies %s =====\n", BAUD, reply_enabled ? "ON" : "OFF");
    printf("bytes=%lu dropped=%lu\n", (unsigned long)count, (unsigned long)dropped);
    printf("handshakes seen: %lu  replies sent: %lu  MAC requests seen: %lu\n",
           (unsigned long)handshakes, (unsigned long)replies, (unsigned long)mac_requests);
    if (mac_requests > 0) printf("*** the console accepted our reply ***\n");

    if (count == 0) {
        printf("nothing captured yet, slide the rail on\n");
    } else {
        print_packets(count);
    }
    printf("keys: c = clear capture, r = toggle replies (also clears)\n");
}

int main(void) {
    stdio_init_all();

    uart_init(uart0, BAUD);
    uart_set_format(uart0, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(uart0, true);

    gpio_set_function(RX_PIN, GPIO_FUNC_UART);
    gpio_disable_pulls(RX_PIN);
    gpio_set_inover(RX_PIN, GPIO_OVERRIDE_INVERT); // console to joy-con line is inverted
    gpio_set_function(TX_PIN, GPIO_FUNC_UART);     // joy-con to console line is not, idles high

    irq_set_exclusive_handler(UART0_IRQ, on_uart_rx);
    irq_set_priority(UART0_IRQ, 0);
    clear_capture();
    uart_set_irq_enables(uart0, true, false);

    absolute_time_t next_print = make_timeout_time_ms(PRINT_INTERVAL_MS);
    while (true) {
        int key = getchar_timeout_us(0);
        if (key == 'c') {
            clear_capture();
        } else if (key == 'r') {
            reply_enabled = !reply_enabled;
            clear_capture();
        }

        if (time_reached(next_print)) {
            print_report();
            next_print = make_timeout_time_ms(PRINT_INTERVAL_MS);
        }
        sleep_ms(1);
    }
}
