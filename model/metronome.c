#include "model/metronome.h"

#include "engine/dsp.h"

void metro_init(metro_t *m, float sample_rate)
{
    if (!m) return;
    m->sr = (sample_rate > 1000.0f) ? sample_rate : 44100.0f;
    m->phase = 0.0f;
    m->inc = 0.0f;
    m->env = 0.0f;
    m->env_step = 0.0f;
    m->level = 0.6f;
    m->active = 0;
}

void metro_set_level(metro_t *m, float level01)
{
    if (!m) return;
    if (level01 < 0.0f) level01 = 0.0f;
    if (level01 > 1.0f) level01 = 1.0f;
    m->level = level01;
}

void metro_trigger(metro_t *m, int accent)
{
    if (!m) return;
    m->phase = 0.0f;
    m->inc = (accent ? 1760.0f : 1000.0f) / m->sr;
    m->env = accent ? 1.0f : 0.55f;
    /* 30 ms linear decay. */
    m->env_step = -m->env / (0.030f * m->sr);
    m->active = 1;
}

void metro_render(metro_t *m, float *left, float *right, uint32_t frames)
{
    uint32_t i;
    float phase, inc, env, step, level;

    if (!m || !m->active || !left || !right) return;
    phase = m->phase;
    inc = m->inc;
    env = m->env;
    step = m->env_step;
    level = m->level;
    for (i = 0; i < frames; i++) {
        float s = dsp_sine(phase) * env * level * 0.5f;

        left[i] += s;
        right[i] += s;
        phase += inc;
        if (phase >= 1.0f) phase -= 1.0f;
        env += step;
        if (!(env > 0.0f)) {
            env = 0.0f;
            m->active = 0;
            break;
        }
    }
    m->phase = phase;
    m->env = env;
}
