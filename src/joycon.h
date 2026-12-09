#ifndef JOYCON_H
#define JOYCON_H

#include <stdbool.h>
#include <stdint.h>
#include "pico/critical_section.h"


#define JOYCON_REPORT_SIZE 50

// ---------- enums ---------- //

typedef enum {
    JOYCON_LEFT = 1,
    JOYCON_RIGHT = 2
} joycon_side;

// logical buttons, one bit each. sl/sr are mapped to the right byte based on side
typedef enum {
    JC_BTN_Y       = 1u << 0,
    JC_BTN_X       = 1u << 1,
    JC_BTN_B       = 1u << 2,
    JC_BTN_A       = 1u << 3,
    JC_BTN_R       = 1u << 4,
    JC_BTN_ZR      = 1u << 5,
    JC_BTN_MINUS   = 1u << 6,
    JC_BTN_PLUS    = 1u << 7,
    JC_BTN_LSTICK  = 1u << 8,
    JC_BTN_RSTICK  = 1u << 9,
    JC_BTN_HOME    = 1u << 10,
    JC_BTN_CAPTURE = 1u << 11,
    JC_BTN_DDOWN   = 1u << 12,
    JC_BTN_DUP     = 1u << 13,
    JC_BTN_DRIGHT  = 1u << 14,
    JC_BTN_DLEFT   = 1u << 15,
    JC_BTN_L       = 1u << 16,
    JC_BTN_ZL      = 1u << 17,
    JC_BTN_SL      = 1u << 18,
    JC_BTN_SR      = 1u << 19
} joycon_button;

// named colors, each one sets both the body and the button color
typedef enum {
    JC_COLOR_GRAY,
    JC_COLOR_NEON_RED,
    JC_COLOR_NEON_BLUE,
    JC_COLOR_NEON_YELLOW,
    JC_COLOR_NEON_GREEN,
    JC_COLOR_NEON_PINK,
    JC_COLOR_NEON_PURPLE,
    JC_COLOR_NEON_ORANGE,
    JC_COLOR_COUNT
} joycon_color;

typedef enum {
    JOYCON_DISCONNECTED = 0, // idle, no host
    JOYCON_PAIRING = 1,      // connect button pressed, discoverable and waiting for a host
    JOYCON_CONNECTED = 2     // host connected
} joycon_pair_state;

typedef enum {
    JOYCON_LINK_NONE = 0,
    JOYCON_LINK_BLUETOOTH,
    JOYCON_LINK_WIRED
} joycon_link_type;

// ---------- struct ---------- //

typedef struct Joycon Joycon;

struct Joycon {
    // guards below state, cores and interrupts can safely access it
    critical_section_t lock;

    // identity
    char name[24];
    joycon_side side;
    uint8_t tx_pin;          // uart pins of the wired link, see joycon_create
    uint8_t rx_pin;
    uint8_t body_color[3];   // r, g, b
    uint8_t button_color[3]; // r, g, b

    // input state, only changes when a setter is called
    uint32_t buttons_held;
    float sticks[4];         // lx, ly, rx, ry in -1.0 to 1.0
    float imu[2];            // pitch, roll in degrees
    float battery;           // 0.0 to 1.0

    // state reported back from the switch
    joycon_pair_state pair_state;
    joycon_link_type link;   // which transport currently owns the controller
    uint8_t player_leds;
    float rumble;
    bool imu_enabled;
    bool vibration_enabled;

    // protocol internals, the transport layers should not touch these
    uint8_t address[6];
    uint8_t pairing_key[16]; // long term key handed to switch
    uint8_t host_address[6]; // console address, learned while pairing over the rail
    bool host_known;
    bool pairing_ready;      // a finished pairing is waiting to be collected
    uint8_t input_timer;
    uint32_t reports_sent;
    bool reply_pending;
    uint8_t pending_command;
    uint8_t pending_data[38];
    uint8_t pending_size;

    // methods, set by joycon_init so they can be called like jc->press(jc, "A")
    bool (*press)(Joycon *jc, const char *button);
    bool (*release)(Joycon *jc, const char *button);
    void (*btn_press_report)(Joycon *jc, const char *buttons[], int count);
    void (*imu_update)(Joycon *jc, const float positions[2]);
    void (*stick_update)(Joycon *jc, const float sticks[4]);
    void (*battery_update)(Joycon *jc, float level);
    void (*start)(Joycon *jc);  // brings up bluetooth and the rail, then returns
    void (*run)(Joycon *jc);    // runs the controller (does not return)
    joycon_pair_state (*get_pair_state)(const Joycon *jc);
    float (*get_rumble_state)(const Joycon *jc);
    uint8_t (*get_player_leds)(const Joycon *jc);
};

// ---------- constructor ---------- //

// tx_pin and rx_pin are the uart pins of the wired link to the console (gp0 and gp1)
void joycon_init(Joycon *jc, joycon_side side, joycon_color color, uint8_t tx_pin, uint8_t rx_pin);
Joycon *joycon_create(joycon_side side, joycon_color color, uint8_t tx_pin, uint8_t rx_pin);

// ---------- helpers ---------- //

// "A", "ZL", "DUP", "LSTICK" etc (case insensitive), returns 0 if unknown
uint32_t joycon_button_from_name(const char *name);

// 'R', 'B', 'Y', 'G', 'P', 'U', 'O', 'N' (gray), returns false if unknown
bool joycon_color_from_char(char letter, joycon_color *color);

// ---------- link functions ---------- //

void joycon_pairing(Joycon *jc);
void joycon_connected(Joycon *jc, joycon_link_type link);
void joycon_disconnected(Joycon *jc, joycon_link_type link);

// ---------- protocol, called by the transport layers ---------- //

// data starts at the timer byte, right after the report id
void joycon_handle_output(Joycon *jc, uint8_t report_id, const uint8_t *data, int size);

// fills the next report to send, either a subcommand reply or a standard input report
void joycon_next_report(Joycon *jc, uint8_t report[JOYCON_REPORT_SIZE]);

// ---------- events, collected by the first core ---------- //

// true once after the console finished pairing over the rail
bool joycon_take_pairing(Joycon *jc, uint8_t host[6], uint8_t key[16]);

#endif
