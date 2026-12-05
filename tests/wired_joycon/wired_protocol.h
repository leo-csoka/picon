// wired (rail) joy-con protocol: packet framing and replies, no hardware access
#ifndef WIRED_PROTOCOL_H
#define WIRED_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "joycon.h"

#define WIRED_MAX_PACKET 128

typedef enum {
    WIRED_BAD_CRC,      // damaged packet, nothing is sent back
    WIRED_UNKNOWN,      // valid framing but a command we do not know
    WIRED_HANDSHAKE,    // 19 .. a5, console found something on the rail
    WIRED_MAC,          // 91 01
    WIRED_BAUD,         // 91 20, console asks for the fast baud rate
    WIRED_SETUP,        // 91 10, 91 11, 91 12
    WIRED_CHARGER,      // 91 02, console writes charger settings
    WIRED_REPORT        // 92, tunnelled hid reports, same content as bluetooth
} wired_event;

typedef struct {
    uint8_t data[WIRED_MAX_PACKET];
    size_t length;
} wired_parser;

// when set, fields that differ from a captured joy-con report are made to look like it
extern bool wired_match_capture;

// experiments on status reports
extern bool wired_replay_capture;  // send a captured report instead of the joycon's state
extern int wired_charger_mode;     // reply to 91 02: 0 plain ack, 1 status 0x0f, 2 echo the settings
extern int wired_corrupt;          // 0 none, 1 damage the payload checksum, 2 the header checksum

// long term key handed to the console while pairing, fill with random bytes at boot
extern uint8_t wired_ltk[16];

uint8_t wired_crc(const uint8_t *data, size_t length);

void wired_parser_reset(wired_parser *parser);

// returns true when parser->data holds a complete packet of parser->length bytes.
// call wired_parser_reset after using it
bool wired_parser_feed(wired_parser *parser, uint8_t byte);

// builds the reply to a packet from the console, reply_length is 0 if nothing should be sent
wired_event wired_handle_packet(Joycon *jc, const uint8_t *packet, size_t length,
                                uint8_t reply[WIRED_MAX_PACKET], size_t *reply_length);

#endif
