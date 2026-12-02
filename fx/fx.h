#ifndef FX_H
#define FX_H

#include "fx/fx_types.h"
#include "fx/fx_math.h"
#include "fx/fx_comp.h"
#include "fx/fx_sends.h"
#include "fx/fx_reverb.h"
#include "fx/fx_delay.h"
#include "fx/fx_insert.h"
#include "fx/fx_params.h"
#include "fx/fx_tail.h"

typedef struct {
    fx_reverb_lines_t reverb;
    fx_delay_lines_t delay;
} fx_lines_t;

/* Ducker on the reverb return (W-15): a note-on on the key track pulls the wet
 * signal down by `depth` and it recovers over `rel_ms`. */
typedef struct {
    uint8_t on;
    uint8_t key;        /* key track 0..15 */
    volatile uint8_t trig;
    uint8_t pad;
    float depth;        /* 0..1 */
    float rel_ms;
    float rel_coef;     /* per-block decay of the envelope */
    float env;          /* 1 right after a trigger, decays to 0 */
    float gain;         /* the gain applied at the end of the last block */
} fx_rev_duck_t;

typedef struct fx {
    /* 16 Track effects */
    fx_track_comp_t trk_comp[FX_MAX_TRACKS];
    fx_track_insert_t trk_ins[FX_MAX_TRACKS];
    fx_track_sends_t trk_sends[FX_MAX_TRACKS];

    /* Send buses (32-frame blocks) */
    float send_a_l[FX_BLOCK_FRAMES];
    float send_a_r[FX_BLOCK_FRAMES];
    float send_b_l[FX_BLOCK_FRAMES];
    float send_b_r[FX_BLOCK_FRAMES];

    /* Master effects */
    fx_reverb_t reverb;
    fx_delay_t delay;
    fx_rev_duck_t rev_duck;

    /* Deck-handoff tail: RING is a no-op, CUT fades and flushes the wet
     * returns (fx/fx_tail.h). */
    fx_tail_t tail;

    /* Silence wake/sleep state for reverb (send A) and delay (send B). */
    uint8_t rev_awake;
    uint8_t del_awake;
    uint8_t sends_dirty;
    uint16_t rev_silent;
    uint16_t del_silent;

    /* Reverb & delay return buffers */
    float rev_out_l[FX_BLOCK_FRAMES];
    float rev_out_r[FX_BLOCK_FRAMES];
    float del_out_l[FX_BLOCK_FRAMES];
    float del_out_r[FX_BLOCK_FRAMES];
} fx_t;

void fx_init(fx_t *fx);
void fx_attach_lines(fx_t *fx, fx_lines_t *lines);
void fx_block_start(fx_t *fx);

void fx_sends_accumulate_track(fx_t *fx, int track,
                              const float *bus_pre, const float *bus_post,
                              uint32_t frames);

void fx_mix_returns(fx_t *fx, float *restrict l, float *restrict r,
                    uint32_t frames);
void fx_master_process(fx_t *fx, float *restrict l, float *restrict r,
                       uint32_t frames);
void fx_duck_notify_note_on(fx_t *fx, uint8_t src_track,
                            uint32_t offset_in_block);

/* Unit cycle weights (ARM instructions * 2) for engine budget allocation */
#ifndef PLAY
#define PLAY 0
#endif


#define FX_WEIGHT_TRACK_COMP_PEAK    33  /* Track Compressor (peak, no HPF) */
#define FX_WEIGHT_TRACK_COMP_HPF     40  /* Track Compressor (peak + HPF) */
#define FX_WEIGHT_TRACK_DUCK          8  /* Track Ducker (Renode: 7.69 cyc/smp) */
#define FX_WEIGHT_INS_RESO           20  /* Insert Resonator (Renode: 19.12 cyc/smp) */
#define FX_WEIGHT_INS_SLAP           17  /* Insert Slap delay (Renode: 16.86 cyc/smp) */
#define FX_WEIGHT_INS_LIQUID        273  /* Insert Liquid (worst-case send weight) */
#define FX_WEIGHT_INS_SHATTER       320  /* Insert Shatter (worst-case send weight) */
#define FX_WEIGHT_INS_CHORUS         81  /* Insert Chorus (2 taps + LFO) */
#define FX_WEIGHT_INS_WAVEFOLD      145  /* Insert Wavefolder (4 stages, worst) */
#define FX_WEIGHT_INS_BITCRUSH       26  /* Insert Bitcrush */
#define FX_WEIGHT_INS_OVERDRIVE      34  /* Insert Overdrive (Pade + 2 1-poles) */
#define FX_WEIGHT_INS_PHASER         60  /* Insert Phaser (6 allpass stages) */
#define FX_WEIGHT_INS_RINGMOD        81  /* Insert Ring Mod (2 carriers) */
#define FX_WEIGHT_INS_FREQSHIFT     106  /* Insert Freq Shift (8 allpass poles) */
#define FX_WEIGHT_INS_FORMANT        93  /* Insert Formant (3 TPT SVFs) */
#define FX_WEIGHT_INS_MELT           25  /* Insert Melt (slew + 2 1-poles) */
#define FX_WEIGHT_INS_DROPOUT        48  /* Insert Dropout */
#define FX_WEIGHT_INS_RECTIFIER      41  /* Insert Rectifier */
#define FX_WEIGHT_TRACK_SENDS        31  /* Board-measured: one sending track */
#define FX_WEIGHT_REVERB            400  /* Board-measured reverb row */
#define FX_WEIGHT_DELAY             190  /* was 290; target <=180 + margin */
#define FX_WEIGHT_MIX                23  /* Board-measured mix row */

uint16_t fx_reverb_weight(const fx_reverb_t *rev);
uint32_t fx_active_weight(const fx_t *fx);

#endif /* FX_H */
