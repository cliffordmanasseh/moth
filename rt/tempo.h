#ifndef RT_TEMPO_H
#define RT_TEMPO_H

/* The one tempo range.  Every clamp, knob mapping and load-time check uses
 * these; nothing else may define its own tempo limits. */
#define MOTH_TEMPO_MIN 20.0f
#define MOTH_TEMPO_MAX 300.0f

static inline float moth_tempo_clamp(float bpm)
{
    if (!(bpm >= MOTH_TEMPO_MIN)) return MOTH_TEMPO_MIN;   /* NaN too */
    if (bpm > MOTH_TEMPO_MAX) return MOTH_TEMPO_MAX;
    return bpm;
}

static inline int moth_tempo_valid(float bpm)
{
    return bpm >= MOTH_TEMPO_MIN && bpm <= MOTH_TEMPO_MAX;
}

#endif
