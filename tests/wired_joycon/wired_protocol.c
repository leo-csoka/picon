// packet layout, both directions:
//   0..2   19 01 03 from the console, 19 81 03 from the joy-con
//   3      n, the total packet length is n + 5
//   4..10  seven bytes of command data
//   11     crc8 of bytes 4..10
//   12..   optional payload, byte 10 is then the crc8 of the payload
// format taken from github.com/dekuNukem/Nintendo_Switch_Reverse_Engineering
#include "wired_protocol.h"
#include <string.h>

#define REPORT_PAYLOAD (JOYCON_REPORT_SIZE - 1) // the report without its 0xa1 header
#define HEADER_SIZE 12

bool wired_match_capture = false;
bool wired_replay_capture = false;
int wired_corrupt = 0;
int wired_charger_mode = 0;

// the first status report in the capture, exactly as the real joy-con sent it
static const uint8_t captured_report[REPORT_PAYLOAD] = {
    0x30, 0x65, 0x90, 0x00, 0x80, 0x00, 0x31, 0x87, 0x82, 0x00, 0x00, 0x00,
    0xa0, 0x32, 0x00, 0xfe, 0x08, 0x6f, 0x0c, 0x94, 0x01, 0xb2, 0xff, 0x27,
    0x01, 0x29, 0x00, 0x86, 0x08, 0xd5, 0x0c, 0x93, 0x01, 0x95, 0xff, 0xab,
    0x01, 0xbe, 0xfe, 0x25, 0x09, 0x2a, 0x0f, 0x19, 0x02, 0x3f, 0xff, 0x7a,
    0x01
};

#define TIMER_STEP 3        // the captured timer advances about 3 per 15 ms poll
#define VIBRATION_BYTE 0xa0
#define IMU_OFFSET 13       // within the payload of a 0x30 report

// motion samples from a captured report of a joy-con lying still-ish
static const uint8_t captured_imu[36] = {
    0x32, 0x00, 0xfe, 0x08, 0x6f, 0x0c, 0x94, 0x01, 0xb2, 0xff, 0x27, 0x01,
    0x29, 0x00, 0x86, 0x08, 0xd5, 0x0c, 0x93, 0x01, 0x95, 0xff, 0xab, 0x01,
    0xbe, 0xfe, 0x25, 0x09, 0x2a, 0x0f, 0x19, 0x02, 0x3f, 0xff, 0x7a, 0x01
};

// payload starts at the report id
static void match_capture(const Joycon *jc, uint8_t *payload) {
    static uint8_t timer;
    timer += TIMER_STEP;
    payload[1] = timer;
    // a left joy-con leaves the right stick empty and a right one the left stick
    memset(payload + (jc->side == JOYCON_LEFT ? 9 : 6), 0, 3);
    payload[12] = VIBRATION_BYTE;
    if (payload[0] == 0x30) memcpy(payload + IMU_OFFSET, captured_imu, sizeof(captured_imu));
}

uint8_t wired_ltk[16];

// offsets within the payload of a 0x21 subcommand reply
#define ACK_OFFSET 13
#define ECHO_OFFSET 14
#define REPLY_DATA_OFFSET 15
#define SUBCMD_PAIRING 0x01
#define PAIRING_NAME_SIZE 20

// pairing over the rail is three requests with three different answers. joycon.c gives the
// last one to all of them, so they are filled in here. format from dekuNukem's subcommand notes,
// apart from the device class and name after the address, which are our best guess
static void pairing_reply(const Joycon *jc, uint8_t step, uint8_t *payload) {
    uint8_t *data = payload + REPLY_DATA_OFFSET;
    memset(data, 0, REPORT_PAYLOAD - REPLY_DATA_OFFSET);
    payload[ACK_OFFSET] = 0x81;
    data[0] = step;

    if (step == 1) {
        for (int i = 0; i < 6; i++) data[1 + i] = jc->address[5 - i]; // little endian
        data[8] = 0x25; // bluetooth class of device, gamepad
        data[9] = 0x08;
        strncpy((char *)data + 10, jc->name, PAIRING_NAME_SIZE);
        data[31] = 0x68;
    } else if (step == 2) {
        for (int i = 0; i < 16; i++) data[1 + i] = wired_ltk[i] ^ 0xaa;
    }
}

// the one packet that does not follow the crc rule, so it is matched exactly
static const uint8_t handshake_request[] = {0x19, 0x01, 0x03, 0x07, 0x00, 0xa5,
                                            0x02, 0x01, 0x7e, 0x00, 0x00, 0x00};

uint8_t wired_crc(const uint8_t *data, size_t length) {
    uint8_t crc = 0;
    for (size_t i = 0; i < length; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x8d) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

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
    size_t total = (size_t)parser->data[3] + 5;
    if (total < HEADER_SIZE || total > WIRED_MAX_PACKET) {
        parser->length = 0;
        return false;
    }
    return parser->length == total;
}

// fills a reply: seven command bytes, then an optional payload, with both checksums
static size_t build_reply(uint8_t *reply, const uint8_t command[6],
                          const uint8_t *payload, size_t payload_length) {
    reply[0] = 0x19;
    reply[1] = 0x81;
    reply[2] = 0x03;
    reply[3] = (uint8_t)(HEADER_SIZE - 5 + payload_length);
    memcpy(reply + 4, command, 6);
    reply[10] = payload_length ? wired_crc(payload, payload_length) : 0x00;
    reply[11] = wired_crc(reply + 4, 7);
    if (payload_length) memcpy(reply + HEADER_SIZE, payload, payload_length);
    return HEADER_SIZE + payload_length;
}

// replies whose seventh data byte is fixed rather than a payload crc
static size_t build_short_reply(uint8_t *reply, const uint8_t data[7]) {
    reply[0] = 0x19;
    reply[1] = 0x81;
    reply[2] = 0x03;
    reply[3] = 0x07;
    memcpy(reply + 4, data, 7);
    reply[11] = wired_crc(reply + 4, 7);
    return HEADER_SIZE;
}

wired_event wired_handle_packet(Joycon *jc, const uint8_t *packet, size_t length,
                                uint8_t reply[WIRED_MAX_PACKET], size_t *reply_length) {
    *reply_length = 0;

    if (length == sizeof(handshake_request) && memcmp(packet, handshake_request, length) == 0) {
        static const uint8_t data[7] = {0x00, 0xa5, 0x02, 0x02, 0x7d, 0x00, 0x00};
        *reply_length = build_short_reply(reply, data);
        return WIRED_HANDSHAKE;
    }

    if (length < HEADER_SIZE || wired_crc(packet + 4, 7) != packet[11]) return WIRED_BAD_CRC;
    if (length > HEADER_SIZE && wired_crc(packet + HEADER_SIZE, length - HEADER_SIZE) != packet[10]) {
        return WIRED_BAD_CRC;
    }

    uint8_t group = packet[5];
    uint8_t command = packet[6];

    if (group == 0x91 && command == 0x01) {
        static const uint8_t data[6] = {0x00, 0x94, 0x01, 0x08, 0x00, 0x00};
        uint8_t payload[8] = {(uint8_t)jc->side};
        for (int i = 0; i < 6; i++) payload[1 + i] = jc->address[5 - i]; // little endian
        payload[7] = 0x00;
        *reply_length = build_reply(reply, data, payload, sizeof(payload));
        return WIRED_MAC;
    }

    if (group == 0x91 && (command == 0x20 || command == 0x10 || command == 0x11 || command == 0x12)) {
        uint8_t data[7] = {0x00, 0x94, command, 0x00, 0x00, 0x00, 0x00};
        if (command == 0x11) data[5] = 0x0f;
        *reply_length = build_short_reply(reply, data);
        return command == 0x20 ? WIRED_BAUD : WIRED_SETUP;
    }

    // write charger settings. not in the reference captures, so this reply is the plain
    // success acknowledgement that the other write commands get
    if (group == 0x91 && command == 0x02) {
        size_t settings = length - HEADER_SIZE;
        if (wired_charger_mode == 2 && settings) {
            const uint8_t data[6] = {0x00, 0x94, command, (uint8_t)settings, 0x00, 0x00};
            *reply_length = build_reply(reply, data, packet + HEADER_SIZE, settings);
        } else {
            const uint8_t status = wired_charger_mode == 1 ? 0x0f : 0x00;
            const uint8_t data[7] = {0x00, 0x94, command, 0x00, 0x00, status, 0x00};
            *reply_length = build_short_reply(reply, data);
        }
        return WIRED_CHARGER;
    }

    if (group == 0x92 && length > HEADER_SIZE) {
        uint8_t report_id = packet[HEADER_SIZE];
        // subcommands and rumble, anything else is a plain status poll and is ignored by joycon
        joycon_handle_output(jc, report_id, packet + HEADER_SIZE + 1,
                             (int)(length - HEADER_SIZE - 1));

        uint8_t report[JOYCON_REPORT_SIZE];
        joycon_next_report(jc, report);
        uint8_t *payload = report + 1;
        // a real joy-con on the rail reports that it is charging and sets the grip bit
        payload[2] = (uint8_t)((payload[2] & 0xf0) | 0x10);
        payload[4] |= 0x80;

        bool asked_to_pair = report_id == 0x01 && length > HEADER_SIZE + 11 &&
                             packet[HEADER_SIZE + 10] == SUBCMD_PAIRING;
        if (asked_to_pair && payload[0] == 0x21 && payload[ECHO_OFFSET] == SUBCMD_PAIRING) {
            uint8_t step = packet[HEADER_SIZE + 11];
            if (step >= 1 && step <= 3) pairing_reply(jc, step, payload);
        }
        if (wired_match_capture) match_capture(jc, payload);

        bool status = payload[0] == 0x30;
        if (status && wired_replay_capture) {
            static uint8_t timer;
            timer += TIMER_STEP;
            memcpy(payload, captured_report, REPORT_PAYLOAD);
            payload[1] = timer;
        }

        static const uint8_t data[6] = {0x00, 0x92, 0x00, REPORT_PAYLOAD, 0x00, 0x00};
        *reply_length = build_reply(reply, data, payload, REPORT_PAYLOAD);
        if (wired_corrupt == 1) {
            reply[10] ^= 0xff;
            reply[11] = wired_crc(reply + 4, 7); // the header stays valid
        } else if (wired_corrupt == 2) {
            reply[11] ^= 0xff;
        }
        return WIRED_REPORT;
    }

    return WIRED_UNKNOWN;
}
