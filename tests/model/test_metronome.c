#include <stdio.h>
#include <string.h>
#include <math.h>

#include "model/metronome.h"

static int fails;
static int checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

static float peak(const float *a, int n)
{
    float p = 0.0f;

    for (int i = 0; i < n; i++) {
        float v = fabsf(a[i]);

        if (v > p) p = v;
    }
    return p;
}

static void test_click(void)
{
    metro_t m;
    float l[512], r[512];
    float normal, accent;
    int i;

    metro_init(&m, 44100.0f);
    metro_set_level(&m, 1.0f);
    memset(l, 0, sizeof l);
    memset(r, 0, sizeof r);
    metro_trigger(&m, 0);
    metro_render(&m, l, r, 512);
    normal = peak(l, 512);
    CHECK(normal > 0.05f, "normal click is audible");
    CHECK(normal <= 0.5f, "normal click stays in range");
    CHECK(memcmp(l, r, sizeof l) == 0, "click is centered");
    for (i = 0; i < 512; i++)
        CHECK(l[i] == l[i] && l[i] > -1.0f && l[i] < 1.0f,
              "click is finite");

    metro_init(&m, 44100.0f);
    metro_set_level(&m, 1.0f);
    memset(l, 0, sizeof l);
    memset(r, 0, sizeof r);
    metro_trigger(&m, 1);
    metro_render(&m, l, r, 512);
    accent = peak(l, 512);
    CHECK(accent > normal, "accent click is louder");

    /* 30 ms decay ends the click. */
    metro_init(&m, 44100.0f);
    metro_set_level(&m, 1.0f);
    metro_trigger(&m, 0);
    memset(l, 0, sizeof l);
    memset(r, 0, sizeof r);
    for (i = 0; i < 4; i++) metro_render(&m, l, r, 512);
    CHECK(!m.active, "click ends after the decay");

    /* Level 0 is silent. */
    metro_init(&m, 44100.0f);
    metro_set_level(&m, 0.0f);
    memset(l, 0, sizeof l);
    memset(r, 0, sizeof r);
    metro_trigger(&m, 1);
    metro_render(&m, l, r, 512);
    CHECK(peak(l, 512) == 0.0f, "level 0 is silent");
}

int main(void)
{
    test_click();
    printf("metronome: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
