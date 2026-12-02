#include "script.h"
#include "dsp_filter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int parse_float(const char *s, float *out)
{
    char *end = NULL;
    float v = strtof(s, &end);
    if (end == s || *end != '\0') return -1;
    *out = v;
    return 0;
}

static int parse_long(const char *s, long *out)
{
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0') return -1;
    *out = v;
    return 0;
}

static int parse_track(const char *s, int *out)
{
    long v;
    if (parse_long(s, &v) != 0) return -1;
    if (v < 1 || v > ENGINE_MAX_TRACKS) return -1;
    *out = (int)(v - 1);
    return 0;
}

static int add_event(script_t *s, float time, int type, int track, int note,
                     int id, float velocity, float value)
{
    script_event_t *e;
    if (s->event_count >= SCRIPT_MAX_EVENTS) return -1;
    e = &s->events[s->event_count];
    e->time = time;
    e->order = (uint32_t)s->event_count;
    e->type = (uint8_t)type;
    e->track = (uint8_t)track;
    e->note = (uint8_t)note;
    e->id = (uint8_t)id;
    e->velocity = velocity;
    e->value = value;
    s->event_count++;
    return 0;
}

static void sort_events(script_t *s)
{
    int i;
    for (i = 1; i < s->event_count; i++) {
        script_event_t key = s->events[i];
        int j = i - 1;
        while (j >= 0 &&
               (s->events[j].time > key.time ||
                (s->events[j].time == key.time &&
                 s->events[j].order > key.order))) {
            s->events[j + 1] = s->events[j];
            j--;
        }
        s->events[j + 1] = key;
    }
}

int script_load(const char *path, script_t *s)
{
    FILE *f;
    char line[512];
    int lineno = 0;

    if (!path || !s) return -1;
    memset(s, 0, sizeof *s);
    engine_config_defaults(&s->cfg);
    s->duration = 4.0f;

    f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "script: cannot open %s\n", path);
        return -1;
    }

    while (fgets(line, sizeof line, f)) {
        char *tok[8];
        int nt = 0;
        char *p;
        char *hash;

        lineno++;
        hash = strchr(line, '#');
        if (hash) *hash = '\0';

        p = strtok(line, " \t\r\n");
        while (p && nt < 8) {
            tok[nt++] = p;
            p = strtok(NULL, " \t\r\n");
        }
        if (nt == 0) continue;

        if (strcmp(tok[0], "rate") == 0) {
            float v;
            if (nt < 2 || parse_float(tok[1], &v) != 0) goto bad;
            s->cfg.sample_rate = v;
        } else if (strcmp(tok[0], "duration") == 0) {
            float v;
            if (nt < 2 || parse_float(tok[1], &v) != 0 || v <= 0.0f) goto bad;
            s->duration = v;
        } else if (strcmp(tok[0], "seed") == 0) {
            long v;
            if (nt < 2 || parse_long(tok[1], &v) != 0 || v < 0) goto bad;
            s->cfg.seed = (uint32_t)v;
        } else if (strcmp(tok[0], "pool") == 0) {
            long v;
            if (nt < 2 || parse_long(tok[1], &v) != 0 ||
                v < 1 || v > ENGINE_MAX_VOICES) goto bad;
            s->cfg.max_voices = (uint16_t)v;
        } else if (strcmp(tok[0], "track") == 0) {
            int track;
            if (nt < 3 || parse_track(tok[1], &track) != 0) goto bad;
            if (strcmp(tok[2], "engine") == 0) {
                int type;
                if (nt < 4) goto bad;
                type = engine_type_find(tok[3]);
                if (type < 0) goto bad;
                s->cfg.track_type[track] = (uint8_t)type;
            } else if (strcmp(tok[2], "volume") == 0) {
                float v;
                if (nt < 4 || parse_float(tok[3], &v) != 0) goto bad;
                s->cfg.track_volume[track] = v;
            } else if (strcmp(tok[2], "pan") == 0) {
                float v;
                if (nt < 4 || parse_float(tok[3], &v) != 0) goto bad;
                s->cfg.track_pan[track] = v;
            } else if (strcmp(tok[2], "poly") == 0) {
                long v;
                if (nt < 4 || parse_long(tok[3], &v) != 0 ||
                    v < 0 || v > ENGINE_MAX_VOICES) goto bad;
                s->cfg.track_polyphony[track] = (uint8_t)v;
            } else if (strcmp(tok[2], "param") == 0) {
                long id;
                float v;
                if (nt < 5 || parse_long(tok[3], &id) != 0 ||
                    parse_float(tok[4], &v) != 0) goto bad;
                if (id < 0 || id >= ENGINE_MAX_PARAMS) goto bad;
                if (add_event(s, 0.0f, SCRIPT_PARAM, track, 0, (int)id,
                              0.0f, v) != 0) goto bad;
            } else {
                goto bad;
            }
        } else {
            float time;
            int track;
            if (parse_float(tok[0], &time) != 0 || time < 0.0f) goto bad;
            if (nt < 2) goto bad;
            if (strcmp(tok[1], "note_on") == 0) {
                long note, vel;
                if (nt < 5 || parse_track(tok[2], &track) != 0) goto bad;
                if (parse_long(tok[3], &note) != 0 ||
                    parse_long(tok[4], &vel) != 0) goto bad;
                if (note < 0 || note > 127 || vel < 0 || vel > 127) goto bad;
                if (add_event(s, time, SCRIPT_NOTE_ON, track, (int)note, 0,
                              (float)vel / 127.0f, 0.0f) != 0) goto bad;
            } else if (strcmp(tok[1], "note_off") == 0) {
                long note;
                if (nt < 4 || parse_track(tok[2], &track) != 0) goto bad;
                if (parse_long(tok[3], &note) != 0) goto bad;
                if (note < 0 || note > 127) goto bad;
                if (add_event(s, time, SCRIPT_NOTE_OFF, track, (int)note, 0,
                              0.0f, 0.0f) != 0) goto bad;
            } else if (strcmp(tok[1], "param") == 0) {
                long id;
                float v;
                if (nt < 5 || parse_track(tok[2], &track) != 0) goto bad;
                if (parse_long(tok[3], &id) != 0 ||
                    parse_float(tok[4], &v) != 0) goto bad;
                if (id < 0 || id >= ENGINE_MAX_PARAMS) goto bad;
                if (add_event(s, time, SCRIPT_PARAM, track, 0, (int)id,
                              0.0f, v) != 0) goto bad;
            } else if (strcmp(tok[1], "engine") == 0) {
                int type;
                if (nt < 4 || parse_track(tok[2], &track) != 0) goto bad;
                type = engine_type_find(tok[3]);
                if (type < 0) goto bad;
                if (add_event(s, time, SCRIPT_ENGINE, track, 0, 0,
                              0.0f, (float)type) != 0) goto bad;
            } else if (strcmp(tok[1], "volume") == 0) {
                float v;
                if (nt < 4 || parse_track(tok[2], &track) != 0) goto bad;
                if (parse_float(tok[3], &v) != 0) goto bad;
                if (add_event(s, time, SCRIPT_VOLUME, track, 0, 0,
                              0.0f, v) != 0) goto bad;
            } else if (strcmp(tok[1], "pan") == 0) {
                float v;
                if (nt < 4 || parse_track(tok[2], &track) != 0) goto bad;
                if (parse_float(tok[3], &v) != 0) goto bad;
                if (add_event(s, time, SCRIPT_PAN, track, 0, 0,
                              0.0f, v) != 0) goto bad;
            } else if (strcmp(tok[1], "lane_on") == 0 ||
                       strcmp(tok[1], "glide") == 0) {
                long lane, note, arg;
                int on = tok[1][0] == 'l';
                if (nt < 6 || parse_track(tok[2], &track) != 0) goto bad;
                if (parse_long(tok[3], &lane) != 0 ||
                    parse_long(tok[4], &note) != 0 ||
                    parse_long(tok[5], &arg) != 0) goto bad;
                if (lane < 0 || lane > 7 || note < 0 || note > 127 ||
                    arg < 0 || arg > 65535) goto bad;
                if (add_event(s, time, on ? SCRIPT_LANE_ON : SCRIPT_LANE_GLIDE,
                              track, (int)note, (int)lane,
                              on ? (float)arg / 127.0f : 0.0f,
                              on ? 0.0f : (float)arg) != 0) goto bad;
            } else if (strcmp(tok[1], "lane_off") == 0) {
                long lane;
                if (nt < 4 || parse_track(tok[2], &track) != 0) goto bad;
                if (parse_long(tok[3], &lane) != 0 || lane < 0 || lane > 7)
                    goto bad;
                if (add_event(s, time, SCRIPT_LANE_OFF, track, 0, (int)lane,
                              0.0f, 0.0f) != 0) goto bad;
            } else if (strcmp(tok[1], "filter") == 0) {
                long id;
                float v;
                if (nt < 5 || parse_track(tok[2], &track) != 0) goto bad;
                if (parse_long(tok[3], &id) != 0 ||
                    parse_float(tok[4], &v) != 0) goto bad;
                if (id < 0 || id >= DSP_FILTER_PARAMS) goto bad;
                if (add_event(s, time, SCRIPT_FILTER, track, 0, (int)id,
                              0.0f, v) != 0) goto bad;
            } else if (strcmp(tok[1], "poly") == 0) {
                long v;
                if (nt < 4 || parse_track(tok[2], &track) != 0) goto bad;
                if (parse_long(tok[3], &v) != 0 ||
                    v < 0 || v > ENGINE_MAX_VOICES) goto bad;
                if (add_event(s, time, SCRIPT_POLY, track, 0, 0,
                              0.0f, (float)v) != 0) goto bad;
            } else {
                goto bad;
            }
        }
        continue;
bad:
        fprintf(stderr, "script: %s:%d: bad line\n", path, lineno);
        fclose(f);
        return -1;
    }

    fclose(f);
    sort_events(s);
    return 0;
}

void script_apply_initial(const script_t *s, engine_config_t *cfg)
{
    if (s && cfg) *cfg = s->cfg;
}

size_t script_frames(const script_t *s)
{
    if (!s) return 0;
    if (s->duration <= 0.0f) return 0;
    return (size_t)(s->duration * s->cfg.sample_rate + 0.5f);
}

size_t script_event_sample(const script_event_t *ev, float sample_rate)
{
    if (!ev) return 0;
    if (ev->time <= 0.0f) return 0;
    return (size_t)(ev->time * sample_rate + 0.5f);
}
