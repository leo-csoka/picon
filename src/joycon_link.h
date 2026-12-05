// link manager: decides whether bluetooth or the rail owns the controller
#ifndef JOYCON_LINK_H
#define JOYCON_LINK_H

#include "joycon.h"

// sets up both transports, btstack timers can be added after this
void joycon_link_init(Joycon *jc);

// runs the main loop on this core (does not return)
void joycon_link_run(void);

#endif
