// wired (rail) link to the console, runs on the second core
#ifndef JOYCON_UART_H
#define JOYCON_UART_H

#include <stdbool.h>
#include "joycon.h"

// sets up the uart on the pins stored in the joycon (uart0 pins, gp0 and gp1) and starts the
// second core. nothing is answered until joycon_uart_enable
void joycon_uart_init(Joycon *jc);

// call once the controller's address is known, the console asks for it early on
void joycon_uart_enable(void);

// true from the console's handshake until the rail goes quiet
bool joycon_uart_active(void);

#endif
