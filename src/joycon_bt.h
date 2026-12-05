#ifndef JOYCON_BT_H
#define JOYCON_BT_H

#include <stdbool.h>
#include <stdint.h>
#include "joycon.h"

// sets up bluetooth classic hid for this joycon, timers can be added after this
void joycon_bt_init(Joycon *jc);

// connect button: makes the joycon discoverable until a host connects, ignored while connected
void joycon_bt_pair(void);

// runs the btstack loop (does not return)
void joycon_bt_run(void);

// ---------- used by the link manager ---------- //

// true once the stack is up and the controller's address is known
bool joycon_bt_ready(void);

// drops the radio link and stays off the air while the rail is in use
void joycon_bt_suspend(void);

// comes back on the air, redialing the last console if there is one
void joycon_bt_resume(void);

// stores a pairing made elsewhere, so that console can be redialed without pairing again
void joycon_bt_set_host(const uint8_t address[6], const uint8_t key[16]);

// deletes the pairing with the current console and starts pairing mode
void joycon_bt_forget(void);

#endif
