/* Count-in click count and the PLAY downbeat.
 *
 * Two defects: a 1-bar 4/4 count-in clicked 3 times (the last beat started
 * the transport instead of clicking), and a fresh PLAY never clicked beat 0
 * because the click only fired on a beat change.  These checks pin the exact
 * count for 1 and 2 bars in 4/4 and in 3/4 and 7/8, the accent positions,
 * and the downbeat click; the same algorithm inline produced the old counts,
 * so the mutation check (start at n-1 / no start edge) fails here.
 */

#include <stdio.h>
#include <string.h>

#include "rt/metro_sched.h"

static int fails;
static int checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

/* Drive a whole count-in and collect the accent pattern of every click.
 * Returns the click count; starts the transport on the tick after the last
 * click, exactly as app_knobs does.  `started` gets the tick index. */
static int run_count_in(uint8_t bars, uint8_t ts, char *accents, int cap,
                        int *started)
{
    metro_countin_t c;
    int accent = 0, clicks = 0, ret;

    metro_countin_reset(&c);
    if (started) *started = -1;
    if (metro_countin_start(&c, bars, ts, &accent) > 0u) {
        if (clicks < cap) accents[clicks++] = accent ? 'A' : '.';
    }
    for (int tick = 0; tick < 64; tick++) {
        ret = metro_countin_tick(&c, &accent);
        if (ret == 1) {
            if (clicks < cap) accents[clicks++] = accent ? 'A' : '.';
        } else if (ret == 0) {
            if (started) *started = tick;
            break;
        } else {
            break;
        }
    }
    if (clicks < cap) accents[clicks] = '\0';
    return clicks;
}

static void test_counts(void)
{
    char acc[40];
    int started = -1;

    CHECK(run_count_in(1, 4, acc, sizeof acc, &started) == 4,
          "1 bar of 4/4 clicks 4 times");
    CHECK(strcmp(acc, "A...") == 0, "1 bar of 4/4 accents the first beat");
    CHECK(started == 3, "the transport starts one beat after the 4th click");

    CHECK(run_count_in(2, 4, acc, sizeof acc, &started) == 8,
          "2 bars of 4/4 click 8 times");
    CHECK(strcmp(acc, "A...A...") == 0, "2 bars of 4/4 accent both bar starts");

    CHECK(run_count_in(1, 3, acc, sizeof acc, &started) == 3,
          "1 bar of 3/4 clicks 3 times");
    CHECK(strcmp(acc, "A..") == 0, "3/4 accents the first beat once");

    CHECK(run_count_in(2, 3, acc, sizeof acc, &started) == 6,
          "2 bars of 3/4 click 6 times");
    CHECK(strcmp(acc, "A..A..") == 0, "3/4 accents every third click");

    CHECK(run_count_in(2, 7, acc, sizeof acc, &started) == 14,
          "2 bars of 7/8 click 14 times");
    CHECK(acc[0] == 'A' && acc[7] == 'A' && acc[6] == '.' && acc[13] == '.',
          "7/8 accents only the two bar starts");

    CHECK(run_count_in(0, 4, acc, sizeof acc, &started) == 0,
          "count-in off clicks nothing");
    CHECK(metro_countin_active(NULL) == 0, "active is safe without state");
}

static void test_downbeat(void)
{
    metro_play_t p;
    int accent = -1;

    metro_play_init(&p);
    /* The stopped loop reports beat 0 for a while. */
    CHECK(metro_play_beat(&p, 1, 0, 0u, 4u, &accent) == 0,
          "a stopped transport never clicks");
    CHECK(metro_play_beat(&p, 1, 1, 0u, 4u, &accent) == 1,
          "a fresh PLAY clicks its first beat");
    CHECK(accent == 1, "the first beat of 4/4 is accented (downbeat)");
    CHECK(metro_play_beat(&p, 1, 1, 0u, 4u, &accent) == 0,
          "the same beat does not click twice");
    CHECK(metro_play_beat(&p, 1, 1, 1u, 4u, &accent) == 1 && accent == 0,
          "beat 1 clicks unaccented");
    CHECK(metro_play_beat(&p, 1, 1, 4u, 4u, &accent) == 1 && accent == 1,
          "beat 4 accents the next bar");
    /* Stop and start again at beat 0: the downbeat must sound again. */
    CHECK(metro_play_beat(&p, 1, 0, 0u, 4u, &accent) == 0, "stop is silent");
    CHECK(metro_play_beat(&p, 1, 1, 0u, 4u, &accent) == 1 && accent == 1,
          "the next PLAY clicks the downbeat again");
    /* The first enabled block while already playing still marks the beat. */
    metro_play_init(&p);
    CHECK(metro_play_beat(&p, 0, 1, 3u, 4u, &accent) == 0,
          "metro off while playing is silent");
    CHECK(metro_play_beat(&p, 1, 1, 3u, 4u, &accent) == 0,
          "turning the click on mid-beat waits for the next beat");
    CHECK(metro_play_beat(&p, 1, 1, 4u, 4u, &accent) == 1 && accent == 1,
          "and clicks the next bar start");
    CHECK(metro_play_beat(&p, 1, 1, 5u, 0u, &accent) == 1 && accent == 0,
          "a zero bar length falls back to 4");
}

int main(void)
{
    test_counts();
    test_downbeat();
    printf("test_metro_sched: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
