#ifndef COMPOSER_BOOT_ORDER_H
#define COMPOSER_BOOT_ORDER_H

/* Boot order: the one sequence the audio path depends on.
 *
 * Earlier "no sound" images ran their audio DMA and callback while the
 * note source stayed empty, and the SDRAM state the sequencer reads sits in
 * NOLOAD windows that startup does not clear.  The order below is the
 * contract the app must keep; main() records each step and checks it once,
 * just after the audio path starts.  Any violation is stored in the 0x47
 * blob (boot_order_error) and shown on the boot screen.
 *
 * Plain C, no libplay: the same file builds for the board and the host test.
 */

#include <stdint.h>

enum {
    BOOT_RAMFUNC = 0,   /* SRAM_L windows copied */
    BOOT_CLOCK,         /* clocks up */
    BOOT_SDRAM,         /* SDRAM controller up */
    BOOT_POOLS,         /* .project_bss / .sample_bss cleared */
    BOOT_DISPLAY,
    BOOT_INPUT,
    BOOT_ENGINE,        /* engine_init: sine table rebuilt */
    BOOT_LANE_POOL,     /* the 224 KiB lane page pool */
    BOOT_PROJECT,       /* proj_init: lane blocks defaulted */
    BOOT_LANE_STORE,    /* step_lane_init */
    BOOT_SESSION,       /* ses_init: SONG A/B descriptors */
    BOOT_GEN_BOARD,
    BOOT_PROJECT_LOAD,  /* SD project applied over the defaults */
    BOOT_PUMP,          /* first lookahead pump */
    BOOT_AUDIO,         /* hal_audio_start: must be last */
    BOOT_COUNT
};

void boot_order_reset(void);
void boot_order_record(uint32_t id);
int boot_order_seen(uint32_t id);
/* 0 when every requirement holds, else the id of the step that broke it. */
int boot_order_check(void);
/* Number of times BOOT_AUDIO was recorded (one at boot, plus watchdog
 * restarts). */
uint32_t boot_order_audio_count(void);

#endif /* COMPOSER_BOOT_ORDER_H */
