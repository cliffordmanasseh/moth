#include <stdio.h>
#include <string.h>

#include "engine/engines/sample.h"
#include "model/sample_edit.h"

static int fails;
static int checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

static void test_edits(void)
{
    int16_t pcm[64];
    sample_entry_t *e;
    uint32_t starts[4] = { 0, 16, 32, 48 };
    int id;
    int i;

    sample_pool_reset();
    for (i = 0; i < 64; i++) pcm[i] = (int16_t)(i * 100 - 3000);
    id = sample_pool_add(pcm, 64, 1, 44100.0f, 60);
    CHECK(id == 0, "sample added");
    e = sample_pool_get_mut(id);
    CHECK(e && e->frames == 64, "sample entry");

    CHECK(sample_edit_normalize(id, 0.5f) == 0, "normalize");
    {
        int16_t maxv = 0;

        for (i = 0; i < 64; i++) {
            int16_t v = e->pcm[i] < 0 ? (int16_t)-e->pcm[i] : e->pcm[i];
            if (v > maxv) maxv = v;
        }
        CHECK(maxv > 16000 && maxv <= 16500, "normalize peaks near 0.5 FS");
    }

    for (i = 0; i < 4; i++) pcm[i] = (int16_t)(i + 1);
    sample_pool_reset();
    id = sample_pool_add(pcm, 4, 1, 44100.0f, 60);
    e = sample_pool_get_mut(id);
    CHECK(sample_edit_reverse(id) == 0, "reverse");
    CHECK(e->pcm[0] == 4 && e->pcm[3] == 1, "reverse swaps frames");


    sample_pool_reset();
    for (i = 0; i < 64; i++) pcm[i] = 10000;
    id = sample_pool_add(pcm, 64, 1, 44100.0f, 60);
    e = sample_pool_get_mut(id);
    CHECK(sample_edit_slice_equal(id, 4) == 0, "equal slices");
    e = sample_pool_get_mut(id);
    CHECK(e->slices[0].start == 0 && e->slices[0].end == 16 &&
          e->slices[3].end == 64, "equal slice markers");

    CHECK(sample_edit_slice_manual(id, starts, 4) == 0, "manual slices");
    e = sample_pool_get_mut(id);
    CHECK(e->slices[1].start == 16 && e->slices[1].end == 32,
          "manual slice markers");
    CHECK(sample_edit_slice_clear(id) == 0 && e->slice_count == 1 &&
          e->slices[0].start == 0 && e->slices[0].end == 64,
          "clear leaves one whole-sample slice");
    CHECK(sample_edit_slice_add(id, 20) == 0 && e->slice_count == 2 &&
          e->slices[1].start == 20 && e->slices[1].end == 64,
          "manual marker added at a frame");
    CHECK(sample_edit_slice_add(id, 999) == -1,
          "marker outside the sample rejected");
    starts[1] = 32;
    CHECK(sample_edit_slice_manual(id, starts, 4) == -1,
          "unsorted manual markers rejected");
}

static void test_transient(void)
{
    int16_t pcm[4096];
    sample_entry_t *e;
    int id;
    int i;

    sample_pool_reset();
    memset(pcm, 0, sizeof pcm);
    for (i = 2048; i < 4096; i++) pcm[i] = (int16_t)20000;
    id = sample_pool_add(pcm, 4096, 1, 44100.0f, 60);
    CHECK(id == 0, "transient sample added");
    CHECK(sample_edit_slice_transient(id, 8, 0.5f) == 0, "transient slices");
    e = sample_pool_get_mut(id);
    CHECK(e->slices[1].start > 1500 && e->slices[1].start < 2300,
          "transient onset lands near the burst");

}

int main(void)
{
    test_edits();
    test_transient();

    printf("test_sample_edit: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
