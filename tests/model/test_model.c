#include "model.h"
#include "persist.h"
#include "cmd.h"
#include "telemetry.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int checks;
static int failures;

static void check(int cond, const char *what)
{
    checks++;
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void test_address(void)
{
    param_addr_t a = param_make(3, PARAM_DOMAIN_ENG, 8);

    check(param_scope(a) == 3 && param_domain(a) == PARAM_DOMAIN_ENG &&
              param_index(a) == 8,
          "address packs scope/domain/index");
    a = param_make(PARAM_SCOPE_GLOBAL, PARAM_DOMAIN_FX, 0);
    check(param_scope(a) == 16 && param_domain(a) == PARAM_DOMAIN_FX,
          "global scope packs as 16");
}

static void test_descriptors(void)
{
    param_desc_t d;
    param_addr_t a;
    uint16_t n;
    float v;

    a = param_make(0, PARAM_DOMAIN_ENG, 15);  /* wavetable amp_attack */
    check(param_desc(a, 0, &d) == 0 && strcmp(d.name, "amp_attack") == 0,
          "engine descriptor wraps the vtable");
    check(d.curve == PARAM_CURVE_EXP && d.min > 0.0f,
          "amp_attack uses the exponential curve");
    n = param_to_norm(&d, 0.25f);
    v = param_from_norm(&d, n);
    check(fabsf(v - 0.25f) / 0.25f < 0.01f,
          "exponential normalisation round-trips");
    check(param_desc(param_make(0, PARAM_DOMAIN_FX, 0), 0, &d) == -1,
          "param_desc answers engine parameters only");
    check(param_desc(param_make(0, PARAM_DOMAIN_ENG, 250), 0, &d) == -1,
          "an id past the engine table is rejected");
}

static void render_note(engine_t *e, float *l, float *r, int blocks)
{
    int b;

    engine_note_on(e, 0, 60, 0.8f);
    engine_note_on(e, 1, 64, 0.7f);
    for (b = 0; b < blocks; b++)
        engine_render(e, l + b * 32, r + b * 32, 32);
}

static void test_project_file_roundtrip(void)
{
    static engine_t e1, e2;
    static uint8_t buf[1 << 20];
    static float wav1_l[2048], wav1_r[2048];
    static float wav2_l[2048], wav2_r[2048];
    proj_project_t *p = proj_get();
    engine_config_t ecfg;
    size_t n;

    proj_init(p);
    engine_config_defaults(&ecfg);
    ecfg.sample_rate = 44100.0f;
    ecfg.max_voices = 32;
    engine_init(&e1, &ecfg);
    engine_set_type(&e1, 0, 0);       /* wavetable */
    engine_set_type(&e1, 1, 1);       /* fm */
    engine_set_type(&e1, 2, 2);       /* drums2 */
    engine_set_type(&e1, 3, 3);       /* sample */
    engine_set_volume(&e1, 0, 0.7f);
    engine_set_volume(&e1, 1, 0.8f);
    engine_set_volume(&e1, 3, 0.75f);
    engine_set_pan(&e1, 0, -0.4f);
    engine_set_pan(&e1, 1, 0.4f);
    engine_param(&e1, 0, 15, 0.02f);  /* amp_attack */
    engine_param(&e1, 1, 6, 0.9f);    /* level1 */
    engine_param(&e1, 3, 2, -12.0f);  /* sample tune: -12 st */
    engine_flush_params(&e1);

    n = project_file_save(&e1, p, buf, sizeof buf);
    check(n > 0, "project_file_save succeeds");

    memset(&e2, 0, sizeof e2);
    engine_init(&e2, &ecfg);
    check(project_file_load(&e2, p, buf, n) > 0, "project_file_load succeeds");
    engine_flush_params(&e2);
    check(e2.tracks[1].type == 1 && e2.tracks[3].type == 3,
          "engine types restored");
    check(e2.tracks[3].volume_target == 0.75f, "volume target restored");
    check(e2.tracks[3].params_target[2] == -12.0f, "parameter target restored");

    render_note(&e1, wav1_l, wav1_r, 64);
    render_note(&e2, wav2_l, wav2_r, 64);
    check(memcmp(wav1_l, wav2_l, sizeof wav1_l) == 0,
          "reloaded project left channel is bit-identical");
    check(memcmp(wav1_r, wav2_r, sizeof wav1_r) == 0,
          "reloaded project right channel is bit-identical");

    buf[40] ^= 0xA5u;
    check(project_file_load(&e2, p, buf, n) == -1,
          "a corrupt project file is rejected");
}

_Static_assert(sizeof(cmd_t) == 16, "command is 16 bytes");
_Static_assert(sizeof(cmd_ring_t) + sizeof(telemetry_t) <= 5u * 1024u,
               "ring and telemetry fit in 5 KiB of SRAM");

int main(void)
{
    test_address();
    test_descriptors();
    test_project_file_roundtrip();
    printf("budget: cmd_ring %zu B, telemetry %zu B\n",
           sizeof(cmd_ring_t), sizeof(telemetry_t));
    printf("test_model: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
