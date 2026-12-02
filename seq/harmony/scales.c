#include "scales.h"

#include <string.h>

typedef struct {
    const char *name;
    uint16_t mask;
    uint8_t nnotes;
} scale_def_t;

/* 25 scales.  Masks are bit i = semitone i above the root. */
static const scale_def_t scales[] = {
    { "major",          0x0AB5u, 7 },
    { "natural minor",  0x05ADu, 7 },
    { "harmonic minor", 0x09ADu, 7 },
    { "melodic minor",  0x0AADu, 7 },
    { "dorian",         0x06ADu, 7 },
    { "phrygian",       0x05ABu, 7 },
    { "lydian",         0x0AD5u, 7 },
    { "mixolydian",     0x06B5u, 7 },
    { "locrian",        0x056Bu, 7 },
    { "pentatonic maj", 0x0295u, 5 },
    { "pentatonic min", 0x04A9u, 5 },
    { "blues min",      0x04E9u, 6 },
    { "blues maj",      0x029Du, 6 },
    { "whole tone",     0x0555u, 6 },
    { "dim whole-half", 0x0B6Du, 8 },
    { "dim half-whole", 0x06DBu, 8 },
    { "hungarian min",  0x09CDu, 7 },
    { "hirajoshi",      0x018Du, 5 },
    { "pelog",          0x018Bu, 5 },
    { "miyako-bushi",   0x01A3u, 5 },
    { "egyptian",       0x04A5u, 5 },
    { "gypsy",          0x06CDu, 7 },
    { "arabian",        0x0575u, 7 },
    { "enigmatic",      0x0D53u, 7 },
    { "chromatic",      0x0FFFu, 12 },
    { "harmonic major", 0x09B5u, 7 },
    { "dorian b2",      0x06ABu, 7 },
    { "lydian aug",     0x0B55u, 7 },
    { "lydian dom",     0x06D5u, 7 },
    { "mixolydian b6",  0x05B5u, 7 },
    { "locrian 2",      0x056Du, 7 },
    { "altered",        0x055Bu, 7 },
    { "augmented",      0x0999u, 6 },
    { "tritone",        0x04D3u, 6 },
    { "two-semitone",   0x01C7u, 6 },
    { "iwato",          0x0463u, 5 },
    { "kumoi",          0x028Du, 5 },
    { "yo",             0x02A5u, 5 },
    { "persian",        0x0973u, 7 },
    { "byzantine",      0x09B3u, 7 },
    { "neapolitan min", 0x09ABu, 7 },
    { "neapolitan maj", 0x0AABu, 7 },
    { "hungarian maj",  0x09D5u, 7 },
    { "scriabin",       0x0A55u, 6 },
};

#define NSCALES ((int)(sizeof scales / sizeof scales[0]))

typedef struct {
    int8_t interval[4];
    uint8_t count;
} chord_def_t;

static const chord_def_t chords[] = {
    { { 0, 4, 7, 0 },  3 }, /* major */
    { { 0, 3, 7, 0 },  3 }, /* minor */
    { { 0, 3, 6, 0 },  3 }, /* dim */
    { { 0, 4, 8, 0 },  3 }, /* aug */
    { { 0, 2, 7, 0 },  3 }, /* sus2 */
    { { 0, 5, 7, 0 },  3 }, /* sus4 */
    { { 0, 4, 7, 11 }, 4 }, /* maj7 */
    { { 0, 3, 7, 10 }, 4 }, /* min7 */
    { { 0, 4, 7, 10 }, 4 }, /* dom7 */
    { { 0, 3, 6, 10 }, 4 }, /* min7b5 */
    { { 0, 4, 7, 14 }, 4 }, /* add9 */
};

#define NCHORDS ((int)(sizeof chords / sizeof chords[0]))

static int popcount16(uint16_t v)
{
    int n = 0;

    while (v) {
        n += (int)(v & 1u);
        v >>= 1;
    }
    return n;
}

int seq_scale_type_count(void)
{
    return NSCALES;
}

const char *seq_scale_type_name(int type)
{
    if (type < 0 || type >= NSCALES) return "?";
    return scales[type].name;
}

int seq_scale_type_find(const char *name)
{
    int i;

    if (!name) return -1;
    for (i = 0; i < NSCALES; i++)
        if (strcmp(scales[i].name, name) == 0) return i;
    return -1;
}

void seq_scale_init(seq_scale_t *s, int root, int type)
{
    if (!s) return;
    if (type < 0 || type >= NSCALES) type = 0;
    s->root = (uint8_t)(((root % 12) + 12) % 12);
    s->mask = scales[type].mask;
    s->nnotes = scales[type].nnotes;
    s->chord = 0;
    s->inversion = 0;
}

void seq_scale_sanitize(seq_scale_t *s)
{
    if (!s) return;
    s->root %= 12u;
    s->mask &= 0x0FFFu;
    if (!s->mask) s->mask = 0x0AB5u;
    s->nnotes = (uint8_t)popcount16(s->mask);
    if (s->nnotes == 0 || s->nnotes > 12) s->nnotes = 7;
    if (s->chord >= (uint8_t)seq_scale_chord_count()) s->chord = 0;
    if (s->inversion > 3) s->inversion = 0;
}

int seq_scale_degree(const seq_scale_t *s, int degree)
{
    int oct, idx, semitone, i, seen;

    if (!s || s->nnotes == 0) return 60;
    if (degree < -256) degree = -256;
    if (degree > 256) degree = 256;
    oct = degree / (int)s->nnotes;
    idx = degree % (int)s->nnotes;
    if (idx < 0) {
        idx += s->nnotes;
        oct--;
    }
    seen = 0;
    semitone = 0;
    for (i = 0; i < 12; i++) {
        if (s->mask & (uint16_t)(1u << i)) {
            if (seen == idx) {
                semitone = i;
                break;
            }
            seen++;
        }
    }
    return 12 * oct + (int)s->root + semitone;
}

int seq_scale_is_note(const seq_scale_t *s, int note)
{
    int pc;

    if (!s) return 1;
    pc = ((note - (int)s->root) % 12 + 12) % 12;
    return (s->mask & (uint16_t)(1u << pc)) != 0;
}

int seq_scale_quantise(const seq_scale_t *s, int note)
{
    int i;

    if (!s || s->nnotes == 0) return note;
    for (i = 0; i <= 6; i++) {
        if (seq_scale_is_note(s, note + i)) return note + i;
        if (seq_scale_is_note(s, note - i)) return note - i;
    }
    return note;
}

int seq_scale_chord_count(void)
{
    return NCHORDS;
}

int seq_scale_chord_notes(int chord)
{
    if (chord < 0 || chord >= NCHORDS) return 3;
    return chords[chord].count;
}

int seq_scale_chord_interval(int chord, int index)
{
    const chord_def_t *cd;

    if (chord < 0 || chord >= NCHORDS) chord = 0;
    cd = &chords[chord];
    if (index < 0) index = 0;
    index %= cd->count;
    return cd->interval[index];
}
