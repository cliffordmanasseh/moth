#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "engine.h"
#include "fx.h"
#include "fx_global.h"

static uint32_t s_rng = 0x9E3779B9u;

static uint32_t rng_u32(void)
{
    uint32_t x = s_rng ? s_rng : 0x6D2B79F5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s_rng = x;
    return x;
}

static float rng_f01(void)
{
    return (float)(rng_u32() >> 8) * (1.0f / 16777216.0f);
}

int main(int argc, char **argv)
{
    static engine_t eng;
    static fx_t fx;
    float l[128], r[128];
    int iters = 2000;
    int nt = engine_type_count();

    if (argc > 1) {
        int v = atoi(argv[1]);
        if (v > 0) iters = v;
    }

    engine_config_t cfg;
    engine_config_defaults(&cfg);
    engine_init(&eng, &cfg);
    fx_track_control_init();
    fx_init(&fx);

    for (int it = 0; it < iters; it++) {
        int trk = (int)(rng_u32() % 4u);
        int type = (int)(rng_u32() % (uint32_t)nt);
        const engine_vtable_t *vt = engine_type(type);
        size_t frames = 1u + (rng_u32() % 128u);

        if ((rng_u32() & 7u) == 0u)
            engine_set_type(&eng, trk, type);
        if ((rng_u32() & 15u) == 0u && FX_INS_COUNT > 1) {
            int ins = 1 + (int)(rng_u32() % (uint32_t)(FX_INS_COUNT - 1));
            float ip[FX_INS_PARAM_MAX];
            for (int k = 0; k < FX_INS_PARAM_MAX; k++) ip[k] = rng_f01();
            if (fx_insert_control_prepare_track(0, ins, ip, FX_INS_PARAM_MAX, 0) == FX_INS_OK)
                fx_insert_audio_sync(&fx);
        }
        if (vt && vt->param_count > 0) {
            int p = (int)(rng_u32() % vt->param_count);
            const engine_param_info_t *pi = &vt->param_info[p];
            float val = pi->min + (pi->max - pi->min) * rng_f01();
            engine_param(&eng, trk, p, val);
        }
        if ((rng_u32() & 1u) == 0u)
            engine_note_on(&eng, trk, (uint8_t)(24u + (rng_u32() % 72u)),
                           (uint8_t)(1u + (rng_u32() % 127u)));
        else
            engine_note_off(&eng, trk, (uint8_t)(24u + (rng_u32() % 72u)));

        engine_render(&eng, l, r, frames);
        for (size_t off = 0; off < frames; off += FX_BLOCK_FRAMES) {
            size_t chunk = (frames - off > FX_BLOCK_FRAMES)
                ? FX_BLOCK_FRAMES : (frames - off);
            if (fx.trk_ins[0].type != 0u)
                fx_insert_process_track(&fx.trk_ins[0], l + off, (uint32_t)chunk);
            fx_master_process(&fx, l + off, r + off, (uint32_t)chunk);
        }
        for (size_t i = 0; i < frames; i++) {
            if (!isfinite(l[i]) || !isfinite(r[i])) {
                fprintf(stderr, "fuzz_dsp: non-finite sample at iter %d\n", it);
                return 1;
            }
        }
    }
    free(fx.delay.lines);
    free(fx.reverb.lines);
    free(fx.reverb.tk);
    printf("fuzz_dsp: %d iterations PASS\n", iters);
    return 0;
}
