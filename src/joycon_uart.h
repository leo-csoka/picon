// wired (rail) link to the console, runs on the second core
#ifndef JOYCON_UART_H
#define JOYCON_UART_H

#include <stdbool.h>
#include <stdint.h>
#include "joycon.h"

// ---------- pins ---------- //

#define WIRED_TX_PIN 0 // to rail P6, through a divider
#define WIRED_RX_PIN 1 // from rail P11, through a series resistor

// ---------- types ---------- //

// counters for the status command
typedef struct {
    uint32_t baud;
    uint32_t handshakes;
    uint32_t reports;
    uint32_t drops;
    uint32_t bad_crc;
    uint32_t unknown;
    uint32_t line_errors;
} joycon_uart_stats;

// ---------- functions ---------- //

// sets up the uart and starts the second core. nothing is answered until joycon_uart_enable
void joycon_uart_init(Joycon *jc);

// call once the controller's address is known, the console asks for it early on
void joycon_uart_enable(void);

// true from the console's handshake until the rail goes quiet
bool joycon_uart_active(void);

void joycon_uart_get_stats(joycon_uart_stats *stats);

#endif
