// wired (rail) joy-con protocol: finds packets and builds replies, never touches hardware
#ifndef JOYCON_WIRED_PROTOCOL_H
#define JOYCON_WIRED_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "joycon.h"

#define WIRED_MAX_PACKET 128

// ---------- types ---------- //

typedef enum {
    WIRED_BAD_CRC,   // damaged packet, nothing is sent back
    WIRED_UNKNOWN,   // valid packet with a command we do not know
    WIRED_HANDSHAKE, // the console found something on the rail
    WIRED_MAC,       // console asks for our address and side
    WIRED_BAUD,      // console asks for the fast baud rate, switch after replying
    WIRED_SETUP,     // other setup commands that only need an acknowledgement
    WIRED_REPORT     // tunnelled hid reports, same content as over bluetooth
} wired_event;

// collects bytes until they make up a whole packet
typedef struct {
    uint8_t data[WIRED_MAX_PACKET];
    size_t length;
} wired_parser;

// ---------- parser ---------- //

void wired_parser_reset(wired_parser *parser);

// returns true when parser->data holds a complete packet of parser->length bytes.
// call wired_parser_reset after using it
bool wired_parser_feed(wired_parser *parser, uint8_t byte);

// ---------- packets ---------- //

uint8_t wired_crc(const uint8_t *data, size_t length);

// the first packet of every connection
bool wired_is_handshake(const uint8_t *packet, size_t length);

// true if the packet carries the "go to sleep" subcommand
bool wired_is_sleep_request(const uint8_t *packet, size_t length);

// builds the reply to a packet from the console, reply_length is 0 if nothing should be sent
wired_event wired_handle_packet(Joycon *jc, const uint8_t *packet, size_t length,
                                uint8_t reply[WIRED_MAX_PACKET], size_t *reply_length);

#endif
