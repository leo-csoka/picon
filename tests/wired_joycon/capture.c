// pio and dma sample gp0..gp3 without involving either core, so the link keeps running
#include "capture.h"
#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/pio_instructions.h"
#include "hardware/dma.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"

#define CLOCK_DIVIDER 8
#define CAPTURE_WORDS 25600
#define SAMPLES (CAPTURE_WORDS * 8)
#define CHANNEL_TX 0
#define CHANNEL_RX 1
#define CHANNEL_FLOW 2
#define IDLE_BEFORE_US 2000
#define BURST_GAP_US 8.0f
#define MAX_BURSTS 12
#define MAX_FLOW_EDGES 80
#define SHOWN_BYTES 24

static uint32_t words[CAPTURE_WORDS];

typedef struct {
    int channel;
    int start, end; // sample numbers of the first and last edge
} burst;

// whether pio and gpio_get see rx idle low, measured rather than assumed
static int rx_flip;

// anything before the capture counts as idle, so the first start bit is still an edge
static inline int level(int sample, int channel) {
    if (sample < 0) return 1;
    int bit = (words[sample / 8] >> ((sample % 8) * 4 + channel)) & 1;
    return channel == CHANNEL_RX ? bit ^ rx_flip : bit;
}

// the line is idle nearly all the time, so its usual level is the idle level
static bool rx_idle_level(void) {
    uint32_t high = 0, total = 0;
    uint32_t start = time_us_32();
    while (time_us_32() - start < 40000) {
        high += gpio_get(CHANNEL_RX);
        total++;
    }
    return high > total / 2;
}

// the line must have been idle for a while, so the capture begins at the start of a packet
static bool wait_for_idle(bool idle) {
    uint32_t start = time_us_32();
    uint32_t quiet_since = start;
    while (time_us_32() - start < 200000) {
        if (gpio_get(CHANNEL_RX) != idle) quiet_since = time_us_32();
        if (time_us_32() - quiet_since > IDLE_BEFORE_US) return true;
    }
    return false;
}

static bool record(void) {
    PIO pio = pio0;
    bool idle = rx_idle_level();
    rx_flip = !idle;
    // wait for idle then a change (a start bit), then sample forever
    uint16_t instructions[] = {
        pio_encode_wait_pin(idle, CHANNEL_RX),
        pio_encode_wait_pin(!idle, CHANNEL_RX),
        pio_encode_in(pio_pins, 4),
    };
    const pio_program_t program = {.instructions = instructions, .length = 3, .origin = -1};
    uint offset = pio_add_program(pio, &program);
    uint sm = pio_claim_unused_sm(pio, true);

    pio_sm_config config = pio_get_default_sm_config();
    sm_config_set_in_pins(&config, 0);
    sm_config_set_in_shift(&config, true, true, 32);
    sm_config_set_fifo_join(&config, PIO_FIFO_JOIN_RX);
    sm_config_set_wrap(&config, offset + 2, offset + 2);
    sm_config_set_clkdiv(&config, CLOCK_DIVIDER);
    pio_sm_init(pio, sm, offset, &config);

    int channel = dma_claim_unused_channel(true);
    dma_channel_config dma = dma_channel_get_default_config(channel);
    channel_config_set_read_increment(&dma, false);
    channel_config_set_write_increment(&dma, true);
    channel_config_set_dreq(&dma, pio_get_dreq(pio, sm, false));

    bool done = false;
    if (wait_for_idle(idle)) {
        dma_channel_configure(channel, &dma, words, &pio->rxf[sm], CAPTURE_WORDS, true);
        pio_sm_set_enabled(pio, sm, true);
        uint32_t start = time_us_32();
        while (dma_channel_is_busy(channel) && time_us_32() - start < 200000) tight_loop_contents();
        done = !dma_channel_is_busy(channel);
    }

    pio_sm_set_enabled(pio, sm, false);
    dma_channel_abort(channel);
    dma_channel_unclaim(channel);
    pio_sm_unclaim(pio, sm);
    pio_remove_program(pio, &program, offset);
    return done;
}

// groups the edges of one channel into bursts separated by idle time
static int find_bursts(int channel, float samples_per_us, burst *bursts, int capacity) {
    int count = 0;
    int gap = (int)(BURST_GAP_US * samples_per_us);
    for (int i = 0; i < SAMPLES; i++) {
        if (level(i, channel) == level(i - 1, channel)) continue;
        if (count && i - bursts[count - 1].end <= gap) {
            bursts[count - 1].end = i;
        } else if (count < capacity) {
            bursts[count++] = (burst){channel, i, i};
        } else {
            break;
        }
    }
    return count;
}

// least squares fit of the bit time, using every edge inside each byte
static float fit_bit_samples(const burst *b, float guess) {
    float sum_product = 0, sum_square = 0;
    int start = -1;
    for (int i = b->start; i <= b->end; i++) {
        int now = level(i, b->channel), before = level(i - 1, b->channel);
        if (now == before) continue;
        if (start < 0 || i - start > guess * 9.5f) {
            if (!now) start = i; // falling edge, the next start bit
            continue;
        }
        int bits = (int)((i - start) / guess + 0.5f);
        sum_product += (float)(i - start) * bits;
        sum_square += (float)bits * bits;
    }
    return sum_square > 0 ? sum_product / sum_square : 0;
}

static void print_bytes(const burst *b, float bit) {
    int i = b->start;
    int shown = 0;
    while (i <= b->end && shown < SHOWN_BYTES) {
        if (!(level(i - 1, b->channel) && !level(i, b->channel))) {
            i++;
            continue;
        }
        int value = 0;
        for (int n = 0; n < 8; n++) {
            int at = i + (int)(bit * (1.5f + n));
            if (at < SAMPLES) value |= level(at, b->channel) << n;
        }
        int stop = i + (int)(bit * 9.5f);
        printf(" %02X%s", value, stop < SAMPLES && !level(stop, b->channel) ? "!" : "");
        shown++;
        i = stop > i ? stop : i + 1;
    }
    if (i <= b->end) printf(" ...");
}

void capture_run(void) {
    float rate = (float)clock_get_hz(clk_sys) / CLOCK_DIVIDER;
    float per_us = rate / 1e6f;
    float guess = rate / 3000000.0f;

    printf("\ncapturing...\n");
    if (!record()) {
        printf("capture failed, is the link streaming?\n");
        return;
    }

    static burst bursts[2 * MAX_BURSTS];
    int rx = find_bursts(CHANNEL_RX, per_us, bursts, MAX_BURSTS);
    int total = rx + find_bursts(CHANNEL_TX, per_us, bursts + rx, MAX_BURSTS);

    printf("===== capture, times in us from the first console edge =====\n");
    printf("flow control starts %s\n", level(0, CHANNEL_FLOW) ? "high" : "low");

    // data bursts and flow control edges, merged in time order
    int printed[2 * MAX_BURSTS] = {0};
    int flow_edges = 0;
    for (int i = 0; i < SAMPLES; i++) {
        for (int b = 0; b < total; b++) {
            if (printed[b] || bursts[b].start > i) continue;
            printed[b] = 1;
            float bit = fit_bit_samples(&bursts[b], guess);
            printf("%9.2f to %9.2f  %s", bursts[b].start / per_us, bursts[b].end / per_us,
                   bursts[b].channel == CHANNEL_RX ? "console" : "us     ");
            if (bit > 0) printf("  %7.0f baud", rate / bit);
            printf(" :");
            print_bytes(&bursts[b], bit > 0 ? bit : guess);
            printf("\n");
        }
        if (i && level(i, CHANNEL_FLOW) != level(i - 1, CHANNEL_FLOW) && flow_edges++ < MAX_FLOW_EDGES) {
            printf("%9.2f               flow goes %s\n", i / per_us, level(i, CHANNEL_FLOW) ? "high" : "low");
        }
    }

    // was the console ready while we were sending
    for (int b = rx; b < total; b++) {
        int low = 0;
        for (int i = bursts[b].start; i <= bursts[b].end; i++) low += !level(i, CHANNEL_FLOW);
        printf("during our reply %d: flow was low for %d%% of the time\n", b - rx + 1,
               100 * low / (bursts[b].end - bursts[b].start + 1));
    }
    printf("flow edges in total: %d\n===== end of capture =====\n", flow_edges);
}
