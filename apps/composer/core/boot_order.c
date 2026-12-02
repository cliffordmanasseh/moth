/* Boot order: see boot_order.h.  Pure integer state, no I/O. */

#include "boot_order.h"

static uint32_t s_seen[BOOT_COUNT];
static uint32_t s_order[BOOT_COUNT];    /* first time each step was seen */
static uint32_t s_n;
static uint32_t s_audio_count;

typedef struct {
    uint8_t before;
    uint8_t after;
} boot_rule_t;

/* Required order.  Every rule below is a real dependency of the audio path:
 *   - the lane page pool must exist before proj_init defaults the lane
 *     blocks, which call seq_lane_pattern_release();
 *   - the SDRAM pools must be cleared before anything writes them (they are
 *     NOLOAD: libplay's startup zeroes .sdram_bss only);
 *   - the engine (and its init-time sine table) before the first voice;
 *   - the project loaded before the lookahead pump prepares its events;
 *   - the pump before the DMA callback drains the FIFO;
 *   - audio last: the ISR may fire the instant hal_audio_start returns. */
static const boot_rule_t s_rules[] = {
    { BOOT_CLOCK,        BOOT_SDRAM },
    { BOOT_SDRAM,        BOOT_POOLS },
    { BOOT_POOLS,        BOOT_LANE_POOL },
    { BOOT_POOLS,        BOOT_PROJECT },
    { BOOT_LANE_POOL,    BOOT_PROJECT },
    { BOOT_PROJECT,      BOOT_LANE_STORE },
    { BOOT_PROJECT,      BOOT_SESSION },
    { BOOT_SESSION,      BOOT_GEN_BOARD },
    { BOOT_GEN_BOARD,    BOOT_PROJECT_LOAD },
    { BOOT_PROJECT_LOAD, BOOT_PUMP },
    { BOOT_ENGINE,       BOOT_AUDIO },
    { BOOT_LANE_STORE,   BOOT_AUDIO },
    { BOOT_PUMP,         BOOT_AUDIO },
};

#define BOOT_RULE_COUNT (sizeof s_rules / sizeof s_rules[0])

void boot_order_reset(void)
{
    uint32_t i;

    for (i = 0; i < BOOT_COUNT; i++) {
        s_seen[i] = 0;
        s_order[i] = 0;
    }
    s_n = 0;
    s_audio_count = 0;
}

void boot_order_record(uint32_t id)
{
    if (id >= BOOT_COUNT) return;
    if (!s_seen[id]) {
        s_seen[id] = 1;
        s_order[id] = ++s_n;
    }
    if (id == BOOT_AUDIO) s_audio_count++;
}

int boot_order_seen(uint32_t id)
{
    return id < BOOT_COUNT ? (int)s_seen[id] : 0;
}

int boot_order_check(void)
{
    uint32_t i;

    for (i = 0; i < BOOT_RULE_COUNT; i++) {
        const boot_rule_t *r = &s_rules[i];

        if (!s_seen[r->before] || !s_seen[r->after]) return r->after;
        if (s_order[r->before] > s_order[r->after]) return r->after;
    }
    if (s_audio_count != 1u) return BOOT_AUDIO;
    return 0;
}

uint32_t boot_order_audio_count(void)
{
    return s_audio_count;
}
