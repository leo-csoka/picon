// packet layout, the same in both directions:
//   0..2   19 01 03 from the console, 19 81 03 from the joy-con
//   3      n, the total packet length is n + 5
//   4..10  seven bytes of command data
//   11     crc8 of bytes 4..10
//   12..   optional payload, byte 10 is then the crc8 of the payload
// format taken from github.com/dekuNukem/Nintendo_Switch_Reverse_Engineering
#include "joycon_wired_protocol.h"
#include "joycon_descriptor.h"
#include <string.h>

// ---------- constants ---------- //

#define HEADER_SIZE 12
#define LENGTH_OFFSET 3
#define COMMAND_OFFSET 4  // start of the seven command bytes
#define GROUP_OFFSET 5
#define COMMAND_ID_OFFSET 6
#define PAYLOAD_CRC_OFFSET 10
#define HEADER_CRC_OFFSET 11
#define CRC_POLYNOMIAL 0x8d

#define REPORT_PAYLOAD (JOYCON_REPORT_SIZE - 1) // a report without its 0xa1 hid header

// where a subcommand sits inside a tunnelled output report
#define SUBCOMMAND_OFFSET (HEADER_SIZE + 10)
#define SUBCOMMAND_SLEEP 0x06

enum command_group {
    GROUP_SETUP = 0x91,
    GROUP_REPORT = 0x92
};

enum setup_command {
    SETUP_MAC = 0x01,
    SETUP_CHARGER = 0x02,
    SETUP_UNKNOWN_10 = 0x10,
    SETUP_UNKNOWN_11 = 0x11,
    SETUP_UNKNOWN_12 = 0x12,
    SETUP_BAUD = 0x20
};

// this one packet does not follow the crc rule, so it is matched exactly
static const uint8_t handshake_request[] = {0x19, 0x01, 0x03, 0x07, 0x00, 0xa5,
                                            0x02, 0x01, 0x7e, 0x00, 0x00, 0x00};

// ---------- parser ---------- //

void wired_parser_reset(wired_parser *parser) {
    parser->length = 0;
}

bool wired_parser_feed(wired_parser *parser, uint8_t byte) {
    static const uint8_t sync[] = {0x19, 0x01, 0x03};

    if (parser->length < sizeof(sync)) {
        // hunting for the start, this also skips the a1 a2 a3 a4 preamble
        if (byte != sync[parser->length]) {
            parser->length = 0;
            if (byte != sync[0]) return false;
        }
        parser->data[parser->length++] = byte;
        return false;
    }

    parser->data[parser->length++] = byte;
    size_t total = (size_t)parser->data[LENGTH_OFFSET] + 5;
    if (total < HEADER_SIZE || total > WIRED_MAX_PACKET) {
        parser->length = 0;
        return false;
    }
    return parser->length == total;
}

// ---------- checks ---------- //

uint8_t wired_crc(const uint8_t *data, size_t length) {
    uint8_t crc = 0;
    for (size_t i = 0; i < length; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ CRC_POLYNOMIAL) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

static bool crc_is_good(const uint8_t *packet, size_t length) {
    if (length < HEADER_SIZE) return false;
    if (wired_crc(packet + COMMAND_OFFSET, 7) != packet[HEADER_CRC_OFFSET]) return false;
    if (length == HEADER_SIZE) return true;
    return wired_crc(packet + HEADER_SIZE, length - HEADER_SIZE) == packet[PAYLOAD_CRC_OFFSET];
}

bool wired_is_handshake(const uint8_t *packet, size_t length) {
    return length == sizeof(handshake_request) && memcmp(packet, handshake_request, length) == 0;
}

bool wired_is_sleep_request(const uint8_t *packet, size_t length) {
    return length > SUBCOMMAND_OFFSET + 1 &&
           packet[GROUP_OFFSET] == GROUP_REPORT &&
           packet[HEADER_SIZE] == JOYCON_OUTPUT_SUBCOMMAND &&
           packet[SUBCOMMAND_OFFSET] == SUBCOMMAND_SLEEP &&
           packet[SUBCOMMAND_OFFSET + 1] == 0x00;
}

// ---------- reply building ---------- //

static void write_sync(uint8_t *reply) {
    reply[0] = 0x19;
    reply[1] = 0x81;
    reply[2] = 0x03;
}

// six command bytes, then an optional payload, with both checksums filled in
static size_t build_reply(uint8_t *reply, const uint8_t command[6],
                          const uint8_t *payload, size_t payload_length) {
    write_sync(reply);
    reply[LENGTH_OFFSET] = (uint8_t)(HEADER_SIZE - 5 + payload_length);
    memcpy(reply + COMMAND_OFFSET, command, 6);
    reply[PAYLOAD_CRC_OFFSET] = payload_length ? wired_crc(payload, payload_length) : 0x00;
    reply[HEADER_CRC_OFFSET] = wired_crc(reply + COMMAND_OFFSET, 7);
    if (payload_length) memcpy(reply + HEADER_SIZE, payload, payload_length);
    return HEADER_SIZE + payload_length;
}

// replies with no payload, where all seven command bytes are given
static size_t build_short_reply(uint8_t *reply, const uint8_t command[7]) {
    write_sync(reply);
    reply[LENGTH_OFFSET] = HEADER_SIZE - 5;
    memcpy(reply + COMMAND_OFFSET, command, 7);
    reply[HEADER_CRC_OFFSET] = wired_crc(reply + COMMAND_OFFSET, 7);
    return HEADER_SIZE;
}

static size_t build_mac_reply(const Joycon *jc, uint8_t *reply) {
    static const uint8_t command[6] = {0x00, 0x94, SETUP_MAC, 0x08, 0x00, 0x00};
    uint8_t payload[8] = {(uint8_t)jc->side};
    for (int i = 0; i < 6; i++) payload[1 + i] = jc->address[5 - i]; // little endian
    return build_reply(reply, command, payload, sizeof(payload));
}

// the console polls with these, and puts its own hid output reports inside them
static size_t build_report_reply(Joycon *jc, const uint8_t *packet, size_t length, uint8_t *reply) {
    // subcommands and rumble, a plain poll is ignored by joycon
    joycon_handle_output(jc, packet[HEADER_SIZE], packet + HEADER_SIZE + 1,
                         (int)(length - HEADER_SIZE - 1));

    uint8_t report[JOYCON_REPORT_SIZE];
    joycon_next_report(jc, report);

    static const uint8_t command[6] = {0x00, GROUP_REPORT, 0x00, REPORT_PAYLOAD, 0x00, 0x00};
    return build_reply(reply, command, report + 1, REPORT_PAYLOAD);
}

// ---------- dispatch ---------- //

wired_event wired_handle_packet(Joycon *jc, const uint8_t *packet, size_t length,
                                uint8_t reply[WIRED_MAX_PACKET], size_t *reply_length) {
    *reply_length = 0;

    if (wired_is_handshake(packet, length)) {
        static const uint8_t command[7] = {0x00, 0xa5, 0x02, 0x02, 0x7d, 0x00, 0x00};
        *reply_length = build_short_reply(reply, command);
        return WIRED_HANDSHAKE;
    }

    if (!crc_is_good(packet, length)) return WIRED_BAD_CRC;

    uint8_t group = packet[GROUP_OFFSET];
    uint8_t id = packet[COMMAND_ID_OFFSET];

    if (group == GROUP_REPORT && length > HEADER_SIZE) {
        *reply_length = build_report_reply(jc, packet, length, reply);
        return WIRED_REPORT;
    }

    if (group != GROUP_SETUP) return WIRED_UNKNOWN;

    uint8_t command[7] = {0x00, 0x94, id, 0x00, 0x00, 0x00, 0x00};
    switch (id) {
        case SETUP_MAC:
            *reply_length = build_mac_reply(jc, reply);
            return WIRED_MAC;
        case SETUP_BAUD:
            *reply_length = build_short_reply(reply, command);
            return WIRED_BAUD;
        case SETUP_UNKNOWN_11:
            command[5] = 0x0f;
            *reply_length = build_short_reply(reply, command);
            return WIRED_SETUP;
        case SETUP_CHARGER: // charger settings from the console, accepted and ignored
        case SETUP_UNKNOWN_10:
        case SETUP_UNKNOWN_12:
            *reply_length = build_short_reply(reply, command);
            return WIRED_SETUP;
        default:
            return WIRED_UNKNOWN;
    }
}
